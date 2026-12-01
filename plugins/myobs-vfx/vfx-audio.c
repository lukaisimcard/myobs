#include "vfx-audio.h"

#define TREBLE_HZ 3000.0f
#define HOP 32                 /* samples per onset-function step (~0.7 ms at 48 kHz) */
#define LAG_S 0.010f           /* level before a hit: this long before the jump */
#define LAG_SHORT_MIN_S 0.004f /* the jump itself must happen within ~4 ms (2x attack) */
#define DET_RELEASE_S 0.060f   /* release of the detection envelope */
#define MEASURE_S 0.015f       /* strength = envelope peak within this time after the onset */
#define REFRACT_S 0.100f       /* min time between kicks */
#define AGC_HOLD_S 6.0f        /* the loudest hit is held this long, */
#define AGC_TAU_S 10.0f        /* then forgotten over ~10 s */
#define SHARPNESS 1.4f         /* envelope must grow by this ratio over LAG_S (bass notes do not) */
#define STALE_NS 300000000LL   /* drop queued kicks older than this */

/* Kick confirmation: a kick has a beater click / attack transient, a bass note does not. The
 * click band (300-1500 Hz) is above the bass and below the hi-hats. A low-band onset counts as a
 * kick if a click (the click band at least doubles within 4 ms) of at least CLICK_CONFIRM x the
 * recent loudest kick click happened within CLICK_HOLD_S, or if the low band jumps by more than
 * STRONG_RISE x the loudest kick on its own (808s without a click). The click also gives the
 * most precise onset time. */
#define CLICK_LOW_HZ 300.0f
#define CLICK_HIGH_HZ 1500.0f
#define CLICK_WIN_S 0.004f
#define CLICK_HOLD_S 0.030f
#define CLICK_CONFIRM 0.15f
#define STRONG_RISE 0.5f
#define TENTATIVE_S 0.025f /* an early click trigger must be confirmed by the low band within this */

/* ------------------------------------------------------------------------- */
/* audio thread                                                              */

static void biquad_set(struct vfx_audio_biquad *q, bool high, float hz, float sr)
{
	const float w = 2.0f * (float)M_PI * fminf(hz, sr * 0.45f) / sr;
	const float c = cosf(w), alpha = sinf(w) / (2.0f * 0.70710678f);
	const float a0 = 1.0f + alpha;
	if (high) {
		q->b0 = (1.0f + c) * 0.5f / a0;
		q->b1 = -(1.0f + c) / a0;
	} else {
		q->b0 = (1.0f - c) * 0.5f / a0;
		q->b1 = (1.0f - c) / a0;
	}
	q->b2 = q->b0;
	q->a1 = -2.0f * c / a0;
	q->a2 = (1.0f - alpha) / a0;
}

static inline float biquad_run(struct vfx_audio_biquad *q, float x)
{
	const float y = q->b0 * x + q->z1;
	q->z1 = q->b1 * x - q->a1 * y + q->z2;
	q->z2 = q->b2 * x - q->a2 * y;
	return y;
}

static void reset_analysis(struct vfx_audio *a)
{
	a->hp.z1 = a->hp.z2 = a->lp.z1 = a->lp.z2 = 0.0f;
	a->chp.z1 = a->chp.z2 = a->clp.z1 = a->clp.z2 = 0.0f;
	a->env = a->lvl = a->cenv = 0.0f;
	memset(a->hist, 0, sizeof(a->hist));
	memset(a->chist, 0, sizeof(a->chist));
	a->measuring = false;
	a->refract_until = 0;
	a->clk_val = 0.0f;
}

static void write_event(struct vfx_audio *a, float sr, float strength, bool refine)
{
	struct vfx_audio_event *e = &a->events[a->ev_write % VFX_AUDIO_MAX_EVENTS];
	const double off_s = ((double)a->onset_sample - (double)a->blk_sample) / sr;
	e->ts = (uint64_t)((int64_t)a->blk_ts + (int64_t)(off_s * 1e9));
	e->stream_s = (double)a->onset_sample / sr;
	e->strength = vfx_clamp01(strength);
	e->refine = refine;
	a->ev_write++;
	if (a->log_on)
		blog(LOG_INFO,
		     "[myobs-vfx] audio react '%s': emit %s at %.4f s (block %.4f s +%u, tentative %d) strength %.3f",
		     a->name ? a->name : "", refine ? "refine" : "kick", e->stream_s, (double)a->blk_sample / sr,
		     a->blk_frames, a->tentative, strength);
}

/* end of the measuring window: final strength (or a refinement of the provisional one) */
static void finish_event(struct vfx_audio *a, float sr, uint64_t refract)
{
	if (a->tentative && !a->confirmed) {
		/* the click was not a kick after all: cancel what was shown */
		if (a->provisional)
			write_event(a, sr, 0.0f, true);
		a->refract_until = a->onset_sample + refract / 3;
		a->measuring = a->provisional = a->tentative = false;
		return;
	}
	if (a->tentative)
		a->cagc = fmaxf(a->cagc, a->clk_val);
	a->tentative = false;
	const float rise = fmaxf(a->onset_peak - a->onset_pre, 0.0f);
	if (rise >= a->agc * 0.9f)
		a->agc_hold_until = a->samples + (uint64_t)(AGC_HOLD_S * sr);
	a->agc = fmaxf(a->agc, rise);
	write_event(a, sr, rise / fmaxf(a->agc, 1e-6f), a->provisional);
	a->measuring = false;
	a->provisional = false;
}

static void audio_cb(void *param, obs_source_t *source, const struct audio_data *audio, bool muted)
{
	struct vfx_audio *a = param;
	if (a->idle) {
		a->hop_n = UINT32_MAX; /* reset on wake up */
		return;
	}
	const struct audio_output_info *aoi = audio_output_get_info(obs_get_audio());
	const uint32_t frames = audio->frames;
	if (!aoi || !frames)
		return;

	const float sr = (float)aoi->samples_per_sec;
	const size_t channels = get_audio_channels(aoi->speakers);
	const float *ch0 = (const float *)audio->data[0];
	const float *ch1 = channels > 1 ? (const float *)audio->data[1] : NULL;

	/* block timestamp on the os_gettime_ns clock (the video frame clock). Sources with their own
	 * clock (media files) are mapped the way libobs does it: a fixed offset taken from the first
	 * block, re-taken on jumps. The source's sync offset delays its audio in OBS. */
	const uint64_t now = os_gettime_ns();
	const uint64_t raw = audio->timestamp;
	uint64_t ts = raw;
	const int64_t d = (int64_t)(now - raw);
	if (!raw || d > 1000000000LL || d < -1000000000LL) {
		const int64_t e = (int64_t)(now - (raw + (uint64_t)a->ts_adjust));
		if (!a->ts_adjust || e > 1000000000LL || e < -1000000000LL)
			a->ts_adjust = (int64_t)(now - raw);
		ts = raw + (uint64_t)a->ts_adjust;
	}
	ts += (uint64_t)obs_source_get_sync_offset(source);

	const float hp_t = 1.0f / (1.0f + 2.0f * (float)M_PI * TREBLE_HZ / sr);
	/* mixer fader / mute: the analysis runs on the pre-fader signal (so the kick AGC stays stable),
	 * the gate and every output are scaled by it, so turning the source down in the mixer weakens
	 * the reaction and muting it stops it */
	const float fader = muted ? 0.0f : fmaxf(obs_source_get_volume(source), 0.0f);

	pthread_mutex_lock(&a->mutex);
	a->fader = fader;
	if (a->hop_n == UINT32_MAX) {
		reset_analysis(a);
		a->hop_n = 0;
	}
	if (a->coef_sr != (uint32_t)sr || a->coef_low != a->low_hz || a->coef_high != a->high_hz) {
		a->coef_sr = (uint32_t)sr;
		a->coef_low = a->low_hz;
		a->coef_high = a->high_hz;
		biquad_set(&a->hp, true, a->low_hz, sr);
		biquad_set(&a->lp, false, a->high_hz, sr);
		biquad_set(&a->chp, true, CLICK_LOW_HZ, sr);
		biquad_set(&a->clp, false, CLICK_HIGH_HZ, sr);
	}
	a->blk_sample = a->samples;
	a->blk_frames = frames;
	a->blk_ts = ts;
	a->arrive_ns = (int64_t)(now - ts);
	if (!a->logged_first) {
		a->logged_first = true;
		a->log_on = getenv("MYOBS_VFX_AUDIO_LOG") != NULL;
		if (a->log_on)
			blog(LOG_INFO,
			     "[myobs-vfx] audio react '%s': first block raw ts %llu adjust %lld arrive %+.1f ms sr %.0f",
			     a->name ? a->name : "", (unsigned long long)raw, (long long)a->ts_adjust,
			     (double)a->arrive_ns / 1e6, sr);
	}

	const float k_att = 1.0f - expf(-1.0f / (fmaxf(a->attack, 0.0002f) * sr));
	const float k_rel = 1.0f - expf(-1.0f / (DET_RELEASE_S * sr));
	const float k_lvl = 1.0f - expf(-1.0f / (fmaxf(a->smooth, 0.01f) * sr));
	const float kc_att = 1.0f - expf(-1.0f / (0.001f * sr));
	const float kc_rel = 1.0f - expf(-1.0f / (0.030f * sr));
	/* short lag: how fast the envelope must jump (a kick is there within a few ms, a bass note
	 * fades in over tens of ms); long lag: the level before the hit */
	const float lag_s_s = fminf(fmaxf(2.0f * a->attack, LAG_SHORT_MIN_S), 0.02f);
	const uint32_t lag_s = (uint32_t)fminf(fmaxf(lag_s_s * sr / HOP + 0.5f, 2.0f), VFX_AUDIO_HIST / 2);
	const uint32_t lag = (uint32_t)fminf((LAG_S + lag_s_s) * sr / HOP + 0.5f, VFX_AUDIO_HIST - 2);
	const uint32_t cwin = (uint32_t)fminf(fmaxf(CLICK_WIN_S * sr / HOP + 0.5f, 2.0f), VFX_AUDIO_HIST / 4);
	const uint64_t chold = (uint64_t)(CLICK_HOLD_S * sr / HOP + 0.5f);
	const float hop_s = (float)HOP / sr;
	const float agc_decay = expf(-hop_s / AGC_TAU_S);
	const float stat_a = 1.0f - expf(-hop_s / 1.0f);
	const float gate_raw = powf(10.0f, (a->floor_db - a->gain_db) / 20.0f);
	const float gate = gate_raw / fmaxf(fader, 1e-6f); /* trigger gate on the post-fader level */
	/* sensitivity 0..100% -> k of mean + k * stddev (6 .. 1.5) */
	const float kk = 6.0f - 4.5f * vfx_clamp01(a->beat_sens);
	const uint64_t refract = (uint64_t)(REFRACT_S * sr);
	const uint64_t measure = (uint64_t)(MEASURE_S * sr);
	const float flt_delay = 1.41421356f / (2.0f * (float)M_PI * a->high_hz); /* low band envelope */

	double sum[3] = {0.0, 0.0, 0.0};
	for (uint32_t i = 0; i < frames; i++) {
		float x = 0.0f;
		if (!muted && ch0)
			x = ch1 ? 0.5f * (ch0[i] + ch1[i]) : ch0[i];
		const float y = biquad_run(&a->lp, biquad_run(&a->hp, x));
		const float c = biquad_run(&a->clp, biquad_run(&a->chp, x));
		const float h = hp_t * (a->hp_prev_out + x - a->hp_prev_in);
		a->hp_prev_in = x;
		a->hp_prev_out = h;
		sum[VFX_AUDIO_FULL] += (double)x * x;
		sum[VFX_AUDIO_BASS] += (double)y * y;
		sum[VFX_AUDIO_TREBLE] += (double)h * h;

		const float r = fabsf(y);
		a->env += (r > a->env ? k_att : k_rel) * (r - a->env);
		const float rc = fabsf(c);
		a->cenv += (rc > a->cenv ? kc_att : kc_rel) * (rc - a->cenv);
		if (a->env > a->lvl)
			a->lvl = a->env;
		else
			a->lvl += k_lvl * (a->env - a->lvl);
		a->samples++;
		if (a->measuring && a->env > a->onset_peak)
			a->onset_peak = a->env;

		if (++a->hop_n < HOP)
			continue;
		a->hop_n = 0;

		/* one onset-function step */
		a->hops++;
		const uint32_t pos = a->hist_pos = (a->hist_pos + 1) % VFX_AUDIO_HIST;
#define HIST(arr, back) (arr)[(pos + VFX_AUDIO_HIST - (back)) % VFX_AUDIO_HIST]
		a->hist[pos] = a->env;
		a->chist[pos] = a->cenv;
		const float pre = HIST(a->hist, lag);
		const bool decay = a->samples > a->agc_hold_until;
		a->agc = fmaxf(decay ? a->agc * agc_decay : a->agc, gate_raw * 2.0f);
		a->cagc = fmaxf(decay ? a->cagc * agc_decay : a->cagc, 1e-4f);
		a->lvl_agc = fmaxf(a->lvl_agc * agc_decay, fmaxf(a->lvl, gate_raw * 2.0f));

		/* click register: the biggest recent jump of the click band that doubles it */
		if (a->hops - a->clk_hop > chold)
			a->clk_val = 0.0f;
		const float cpre = HIST(a->chist, cwin);
		const float dm = a->cenv - cpre;
		if (dm > cpre && dm > a->clk_val) {
			const float lim = cpre + 0.1f * dm;
			uint32_t k = 0;
			while (k < cwin + 1 && HIST(a->chist, k + 1) > lim)
				k++;
			a->clk_val = dm;
			a->clk_hop = a->hops - k;
		}

		const float o = fmaxf(a->env - HIST(a->hist, lag_s), 0.0f) / a->agc;
		const float sd = sqrtf(fmaxf(a->o_var, 0.0f));
		const float thr = fmaxf(a->o_mean + kk * sd, a->threshold);
		if (a->measuring) {
			/* an early (click) trigger still needs the low band to really jump */
			if (a->tentative && !a->confirmed && (a->env - a->onset_pre) / a->agc > thr &&
			    a->env > a->onset_pre * SHARPNESS) {
				a->confirmed = true;
				/* measure the rise like a normal detection would (same reference level) */
				a->onset_pre = fmaxf(a->onset_pre, pre);
				a->measure_until = a->onset_sample + measure;
			}
			if (a->samples >= a->measure_until)
				finish_event(a, sr, refract);
			continue;
		}
		if (a->samples < a->refract_until)
			continue; /* keep hits out of the statistics */
		if (o > thr && a->env > pre * SHARPNESS && a->env > gate) {
			const bool click = a->clk_val > CLICK_CONFIRM * a->cagc;
			if (!click && o < STRONG_RISE) {
				/* a bass note, not a kick */
				a->refract_until = a->samples + refract / 3;
				continue;
			}
			uint64_t onset;
			if (click) {
				a->cagc = fmaxf(a->cagc, a->clk_val);
				onset = (a->hops - a->clk_hop) * HOP + HOP / 2;
			} else {
				/* no click: the first step of this rise that got above 10% of it */
				const float lim = pre + 0.1f * (a->env - pre);
				uint32_t back = 0;
				while (back + 1 < lag && HIST(a->hist, back + 1) > lim)
					back++;
				onset = (uint64_t)back * HOP + HOP / 2 + (uint64_t)(flt_delay * sr);
			}
			a->onset_sample = a->samples > onset ? a->samples - onset : 0;
			a->onset_pre = pre;
			a->onset_peak = a->env;
			a->measuring = true;
			a->provisional = false;
			a->tentative = false;
			a->measure_until = a->onset_sample + measure;
			a->refract_until = a->onset_sample + refract;
		} else {
			const float dv = o - a->o_mean;
			a->o_mean += stat_a * dv;
			a->o_var += stat_a * (dv * dv - a->o_var);
		}
#undef HIST
	}
	/* A click with the low band starting to rise at the very end of the block: the low band jump
	 * that confirms a kick would only be seen in the next block (~20 ms later, a frame or two
	 * late). Trigger now, tentatively; it is cancelled if the low band does not follow. */
	if (!a->measuring && a->samples >= a->refract_until && a->clk_val > CLICK_CONFIRM * a->cagc &&
	    a->hops - a->clk_hop <= 3 * (uint64_t)cwin) {
		const uint32_t pos = a->hist_pos;
		const uint32_t back = (uint32_t)(a->hops - a->clk_hop);
		const float base = a->hist[(pos + VFX_AUDIO_HIST - (back + 2)) % VFX_AUDIO_HIST];
		/* the low band lags the click by up to a cycle of the kick fundamental: do not require
		 * it to have moved yet, the confirmation below catches clicks that were not kicks */
		if (a->env > base * 0.95f && a->env > gate) {
			const uint64_t onset = (uint64_t)back * HOP + HOP / 2;
			a->onset_sample = a->samples > onset ? a->samples - onset : 0;
			a->onset_pre = base;
			a->onset_peak = a->env;
			a->measuring = true;
			a->provisional = false;
			a->tentative = true;
			a->confirmed = false;
			a->measure_until = a->onset_sample + (uint64_t)(TENTATIVE_S * sr);
			a->refract_until = a->onset_sample + refract;
		}
	}
	/* a kick still being measured: publish it now (strength so far) so the video thread can show
	 * it on its frame instead of waiting for the next audio block; refined when measured */
	if (a->measuring && !a->provisional) {
		const float rise = fmaxf(a->onset_peak - a->onset_pre, 0.0f);
		write_event(a, sr, rise / fmaxf(fmaxf(a->agc, rise), 1e-6f), false);
		a->provisional = true;
	}
	for (int b = 0; b < 3; b++)
		a->rms[b] = sqrtf((float)(sum[b] / frames));
	pthread_mutex_unlock(&a->mutex);
}

/* ------------------------------------------------------------------------- */
/* setup                                                                     */

static void detach(struct vfx_audio *a)
{
	if (!a->src)
		return;
	obs_source_t *src = obs_weak_source_get_source(a->src);
	if (src) {
		obs_source_remove_audio_capture_callback(src, audio_cb, a);
		obs_source_release(src);
	}
	obs_weak_source_release(a->src);
	a->src = NULL;
}

static void attach(struct vfx_audio *a)
{
	if (a->src || !a->enabled || !a->name || !*a->name)
		return;
	obs_source_t *src = obs_get_source_by_name(a->name);
	if (!src)
		return;
	pthread_mutex_lock(&a->mutex);
	reset_analysis(a);
	a->samples = 0;
	a->logged_first = false;
	a->agc = a->lvl_agc = a->cagc = 0.0f;
	a->agc_hold_until = 0;
	a->fader = 1.0f;
	a->ts_adjust = 0;
	a->hops = a->clk_hop = 0;
	a->provisional = false;
	a->o_mean = a->o_var = 0.0f;
	pthread_mutex_unlock(&a->mutex);
	a->src = obs_source_get_weak_source(src);
	obs_source_add_audio_capture_callback(src, audio_cb, a);
	obs_source_release(src);
}

void vfx_audio_init(struct vfx_audio *a)
{
	memset(a, 0, sizeof(*a));
	a->fader = 1.0f;
	pthread_mutex_init(&a->mutex, NULL);
	pthread_mutex_init(&a->src_mutex, NULL);
}

void vfx_audio_free(struct vfx_audio *a)
{
	detach(a);
	bfree(a->name);
	a->name = NULL;
	pthread_mutex_destroy(&a->mutex);
	pthread_mutex_destroy(&a->src_mutex);
}

static int react_from_settings(obs_data_t *s)
{
	/* old saves: "Listen to" + "Response" */
	if (!obs_data_has_user_value(s, "ar_react") &&
	    (obs_data_has_user_value(s, "ar_band") || obs_data_has_user_value(s, "ar_response"))) {
		const int band = (int)obs_data_get_int(s, "ar_band");
		if (obs_data_get_int(s, "ar_response") == VFX_AUDIO_BEAT)
			return VFX_REACT_KICK;
		return band == VFX_AUDIO_BASS ? VFX_REACT_BASS : band == VFX_AUDIO_TREBLE ? VFX_REACT_TREBLE : VFX_REACT_FULL;
	}
	return (int)obs_data_get_int(s, "ar_react");
}

void vfx_audio_update(struct vfx_audio *a, obs_data_t *s)
{
	const char *name = obs_data_get_string(s, "ar_source");
	const bool enabled = obs_data_get_bool(s, "ar_enabled");
	pthread_mutex_lock(&a->src_mutex);
	if (enabled != a->enabled || !a->name || strcmp(a->name, name) != 0) {
		detach(a);
		bfree(a->name);
		a->name = bstrdup(name);
	}

	pthread_mutex_lock(&a->mutex);
	a->enabled = enabled;
	a->react = react_from_settings(s);
	a->gain_db = (float)obs_data_get_double(s, "ar_gain");
	a->floor_db = (float)obs_data_get_double(s, "ar_floor");
	a->smooth = (float)obs_data_get_double(s, "ar_smooth") / 1000.0f;
	a->beat_sens = (float)obs_data_get_double(s, "ar_beat_sens") / 100.0f;
	a->threshold = (float)obs_data_get_double(s, "ar_threshold") / 100.0f;
	a->attack = (float)obs_data_get_double(s, "ar_attack") / 1000.0f;
	a->low_hz = fmaxf((float)obs_data_get_double(s, "ar_low_hz"), 10.0f);
	a->high_hz = fmaxf((float)obs_data_get_double(s, "ar_high_hz"), a->low_hz + 10.0f);
	a->sync_ms = (float)obs_data_get_double(s, "ar_sync");
	pthread_mutex_unlock(&a->mutex);

	attach(a);
	pthread_mutex_unlock(&a->src_mutex);
}

void vfx_audio_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "ar_enabled", false);
	obs_data_set_default_string(s, "ar_source", "Desktop Audio");
	obs_data_set_default_int(s, "ar_react", VFX_REACT_KICK);
	obs_data_set_default_int(s, "ar_band", VFX_AUDIO_BASS);
	obs_data_set_default_int(s, "ar_response", VFX_AUDIO_BEAT);
	obs_data_set_default_int(s, "ar_preset", 0);
	obs_data_set_default_double(s, "ar_gain", 0.0);
	obs_data_set_default_double(s, "ar_floor", -50.0);
	obs_data_set_default_double(s, "ar_smooth", 180.0);
	obs_data_set_default_double(s, "ar_beat_sens", 60.0);
	obs_data_set_default_double(s, "ar_threshold", 15.0);
	obs_data_set_default_double(s, "ar_attack", 2.0);
	obs_data_set_default_double(s, "ar_low_hz", 40.0);
	obs_data_set_default_double(s, "ar_high_hz", 150.0);
	obs_data_set_default_double(s, "ar_sync", 0.0);
}

/* ------------------------------------------------------------------------- */
/* video thread                                                              */

static bool owner_idle(struct vfx_audio *a)
{
	if (!a->owner)
		return false;
	if (!obs_source_enabled(a->owner))
		return true;
	obs_source_t *parent = obs_filter_get_parent(a->owner);
	return parent && !obs_source_showing(parent);
}

static float kick_curve(float peak, float age, float decay)
{
	const float x = age / fmaxf(decay, 0.02f);
	if (x >= 1.0f)
		return 0.0f;
	const float r = 1.0f - x;
	return peak * r * r * r; /* ease-out: drops fast right after the hit, then settles */
}

bool vfx_audio_tick(struct vfx_audio *a, float seconds, float *value)
{
	*value = 0.0f;
	a->hits = 0;
	a->refined = false;
	if (!a->enabled) {
		a->value = a->peak = a->level = 0.0f;
		a->hit_age = 1e6f;
		return false;
	}

	/* (re)attach when the source appears later or was removed and re-added */
	pthread_mutex_lock(&a->src_mutex);
	if (a->src) {
		obs_source_t *src = obs_weak_source_get_source(a->src);
		if (src)
			obs_source_release(src);
		else
			detach(a);
	}
	if (!a->src) {
		a->retry -= seconds;
		if (a->retry <= 0.0f) {
			a->retry = 1.0f;
			attach(a);
		}
	}
	pthread_mutex_unlock(&a->src_mutex);

	a->idle = owner_idle(a);

	/* the frame being rendered; kicks land on the frame nearest to their onset */
	const uint64_t now = obs_get_video_frame_time();
	const uint64_t half = obs_get_frame_interval_ns() / 2;

	static int log_on = -1;
	if (log_on < 0)
		log_on = getenv("MYOBS_VFX_AUDIO_LOG") != NULL;

	pthread_mutex_lock(&a->mutex);
	const int react = a->react;
	const int band = react == VFX_REACT_TREBLE ? VFX_AUDIO_TREBLE : VFX_AUDIO_FULL;
	const float fader = a->fader;
	const float rms = a->rms[band] * fader;
	const float bass = a->lvl / fmaxf(a->lvl_agc, 1e-6f) * fader;
	const float gain = a->gain_db, floor_db = a->floor_db, smooth = fmaxf(a->smooth, 0.01f);
	const int64_t sync = (int64_t)(a->sync_ms * 1e6f);
	const int64_t arrive = a->arrive_ns;
	if (a->ev_write - a->ev_read > VFX_AUDIO_MAX_EVENTS)
		a->ev_read = a->ev_write - VFX_AUDIO_MAX_EVENTS;
	while (a->ev_read != a->ev_write) {
		const struct vfx_audio_event e = a->events[a->ev_read % VFX_AUDIO_MAX_EVENTS];
		const uint64_t t = (uint64_t)((int64_t)e.ts + sync);
		if (e.refine) {
			/* final strength of a kick already shown with its provisional strength */
			a->ev_read++;
			if (a->hit_ts && llabs((long long)(t - a->hit_ts)) < 2000000) {
				a->hit_raw = e.strength;
				/* strength 0 cancels a tentative kick that turned out not to be one */
				a->peak = e.strength > 0.0f ? fmaxf(a->peak, e.strength) : 0.0f;
				a->refined = true;
			}
			if (log_on)
				blog(LOG_INFO, "[myobs-vfx] audio react '%s': kick refine at %.4f s strength %.3f",
				     a->owner ? obs_source_get_name(a->owner) : a->name, e.stream_s, e.strength);
			continue;
		}
		if (t > now + half)
			break; /* not yet: wait for its frame */
		a->ev_read++;
		const int64_t late = (int64_t)(now - t);
		if (late > STALE_NS)
			continue;
		const float cur = a->hit_ts ? kick_curve(a->peak, (float)((int64_t)(now - a->hit_ts)) / 1e9f, smooth)
					    : 0.0f;
		a->peak = fmaxf(e.strength, cur);
		a->hit_ts = t;
		a->hit_raw = e.strength;
		a->hits++;
		if (log_on)
			blog(LOG_INFO,
			     "[myobs-vfx] audio react '%s': kick at %.4f s strength %.3f frame-onset %+.2f ms arrive %+.1f ms",
			     a->owner ? obs_source_get_name(a->owner) : a->name, e.stream_s, e.strength, (double)late / 1e6,
			     (double)arrive / 1e6);
	}
	pthread_mutex_unlock(&a->mutex);

	a->hit_strength = a->hit_raw * fader;
	a->hit_age = a->hit_ts ? fmaxf((float)((int64_t)(now - a->hit_ts)) / 1e9f, 0.0f) : 1e6f;
	const float kick = a->hit_ts ? kick_curve(a->peak, a->hit_age, smooth) * fader : 0.0f;

	if (react == VFX_REACT_KICK) {
		a->value = kick;
	} else {
		float target;
		if (react == VFX_REACT_BASS) {
			target = vfx_clamp01(bass);
		} else {
			const float db = 20.0f * log10f(rms + 1e-9f) + gain;
			target = vfx_clamp01((db - floor_db) / fmaxf(-floor_db, 1.0f));
		}
		if (target > a->value)
			a->value += (target - a->value) * (1.0f - expf(-seconds / 0.015f));
		else
			a->value = target + (a->value - target) * expf(-seconds / smooth);
	}
	*value = a->value;

	if (log_on) {
		a->log_t += seconds;
		if (a->log_t >= 1.0f) {
			a->log_t = 0.0f;
			blog(LOG_INFO, "[myobs-vfx] audio react '%s': rms %.4f value %.2f attached %d idle %d", a->name,
			     rms, a->value, a->src != NULL, a->idle);
		}
	}
	return a->hits > 0;
}

/* ------------------------------------------------------------------------- */
/* properties                                                                */

static bool add_audio_source(void *param, obs_source_t *src)
{
	if (obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO) {
		const char *n = obs_source_get_name(src);
		if (n && *n)
			obs_property_list_add_string(param, n, n);
	}
	return true;
}

enum { PRESET_CUSTOM, PRESET_SUBTLE, PRESET_PUNCHY, PRESET_HEAVY };

struct ar_preset {
	double sens, threshold, attack, release;
	double shake_px, shake_rot, shake_dur, punch_pct, punch_decay, amount; /* Shake filter */
	double max_scale;                                                       /* Scale to Sound */
};

static const struct ar_preset presets[] = {
	[PRESET_SUBTLE] = {45.0, 25.0, 5.0, 260.0, 12.0, 0.4, 0.35, 6.0, 0.30, 70.0, 106.0},
	[PRESET_PUNCHY] = {60.0, 15.0, 2.0, 180.0, 30.0, 1.2, 0.45, 14.0, 0.25, 100.0, 115.0},
	[PRESET_HEAVY] = {72.0, 10.0, 1.0, 320.0, 70.0, 3.5, 0.70, 28.0, 0.40, 150.0, 130.0},
};

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int id = (int)obs_data_get_int(s, "ar_preset");
	/* also called when the dialog opens: apply only when the choice changes */
	if (id == (int)obs_data_get_int(s, "ar_preset_applied"))
		return false;
	obs_data_set_int(s, "ar_preset_applied", id);
	if (id <= PRESET_CUSTOM || id > PRESET_HEAVY)
		return false;
	const struct ar_preset *v = &presets[id];
	obs_data_set_int(s, "ar_react", VFX_REACT_KICK);
	obs_data_set_double(s, "ar_beat_sens", v->sens);
	obs_data_set_double(s, "ar_threshold", v->threshold);
	obs_data_set_double(s, "ar_attack", v->attack);
	obs_data_set_double(s, "ar_smooth", v->release);
	obs_data_set_double(s, "ar_low_hz", 40.0);
	obs_data_set_double(s, "ar_high_hz", 150.0);
	if (obs_properties_get(props, "ar_beat_shake")) {
		obs_data_set_double(s, "strength", v->shake_px);
		obs_data_set_double(s, "rotation", v->shake_rot);
		obs_data_set_double(s, "duration", v->shake_dur);
		obs_data_set_double(s, "zoom", v->punch_pct);
		obs_data_set_double(s, "zoom_duration", v->punch_decay);
		obs_data_set_double(s, "ar_amount", v->amount);
	}
	if (obs_properties_get(props, "max_scale"))
		obs_data_set_double(s, "max_scale", v->max_scale);
	return true;
}

static bool react_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int r = react_from_settings(s);
	const bool kick = r == VFX_REACT_KICK, band = kick || r == VFX_REACT_BASS;
	obs_property_set_visible(obs_properties_get(props, "ar_beat_sens"), kick);
	obs_property_set_visible(obs_properties_get(props, "ar_threshold"), kick);
	obs_property_set_visible(obs_properties_get(props, "ar_low_hz"), band);
	obs_property_set_visible(obs_properties_get(props, "ar_high_hz"), band);
	obs_property_set_visible(obs_properties_get(props, "ar_attack"), band);
	obs_property_set_visible(obs_properties_get(props, "ar_gain"), !band);
	return true;
}

void vfx_audio_add_properties(obs_properties_t *props, void (*extra)(obs_properties_t *group))
{
	obs_properties_t *g = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(g, "ar_source", obs_module_text("AudioReact.Source"), OBS_COMBO_TYPE_EDITABLE,
				    OBS_COMBO_FORMAT_STRING);
	obs_enum_sources(add_audio_source, p);
	obs_property_set_long_description(p, obs_module_text("AudioReact.Source.Tip"));

	p = obs_properties_add_list(g, "ar_preset", obs_module_text("AudioReact.Preset"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AudioReact.Preset.Custom"), PRESET_CUSTOM);
	obs_property_list_add_int(p, obs_module_text("AudioReact.Preset.Subtle"), PRESET_SUBTLE);
	obs_property_list_add_int(p, obs_module_text("AudioReact.Preset.Punchy"), PRESET_PUNCHY);
	obs_property_list_add_int(p, obs_module_text("AudioReact.Preset.Heavy"), PRESET_HEAVY);
	obs_property_set_modified_callback(p, preset_modified);

	p = obs_properties_add_list(g, "ar_react", obs_module_text("AudioReact.React"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AudioReact.React.Kick"), VFX_REACT_KICK);
	obs_property_list_add_int(p, obs_module_text("AudioReact.React.Bass"), VFX_REACT_BASS);
	obs_property_list_add_int(p, obs_module_text("AudioReact.React.Full"), VFX_REACT_FULL);
	obs_property_list_add_int(p, obs_module_text("AudioReact.React.Treble"), VFX_REACT_TREBLE);
	obs_property_set_modified_callback(p, react_modified);

	p = obs_properties_add_float_slider(g, "ar_beat_sens", obs_module_text("AudioReact.BeatSens"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "ar_threshold", obs_module_text("AudioReact.Threshold"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, obs_module_text("AudioReact.Threshold.Tip"));
	p = obs_properties_add_float_slider(g, "ar_low_hz", obs_module_text("AudioReact.LowHz"), 20.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, " Hz");
	p = obs_properties_add_float_slider(g, "ar_high_hz", obs_module_text("AudioReact.HighHz"), 60.0, 1000.0, 1.0);
	obs_property_float_set_suffix(p, " Hz");
	p = obs_properties_add_float_slider(g, "ar_attack", obs_module_text("AudioReact.Attack"), 0.5, 20.0, 0.5);
	obs_property_float_set_suffix(p, " ms");
	p = obs_properties_add_float_slider(g, "ar_smooth", obs_module_text("AudioReact.Smooth"), 20.0, 1500.0, 10.0);
	obs_property_float_set_suffix(p, " ms");
	p = obs_properties_add_float_slider(g, "ar_sync", obs_module_text("AudioReact.Sync"), -200.0, 500.0, 1.0);
	obs_property_float_set_suffix(p, " ms");
	obs_property_set_long_description(p, obs_module_text("AudioReact.Sync.Tip"));
	p = obs_properties_add_float_slider(g, "ar_gain", obs_module_text("AudioReact.Gain"), -20.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, " dB");
	p = obs_properties_add_float_slider(g, "ar_floor", obs_module_text("AudioReact.Floor"), -80.0, -6.0, 1.0);
	obs_property_float_set_suffix(p, " dB");

	if (extra)
		extra(g);

	obs_properties_add_group(props, "ar_enabled", obs_module_text("AudioReact.Group"), OBS_GROUP_CHECKABLE, g);
}
