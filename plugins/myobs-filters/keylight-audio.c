#include "keylight-audio.h"

#define BASS_HZ 150.0f
#define TREBLE_HZ 3000.0f
#define MIN_BEAT_GAP 0.12f

static void audio_cb(void *param, obs_source_t *source, const struct audio_data *audio, bool muted)
{
	struct kl_audio *a = param;
	/* react to what the mixer lets through: the fader scales the signal (mute is handled below) */
	const float fader = fmaxf(obs_source_get_volume(source), 0.0f);
	const struct audio_output_info *aoi = audio_output_get_info(obs_get_audio());
	const uint32_t frames = audio->frames;
	if (!aoi || !frames)
		return;

	const float sr = (float)aoi->samples_per_sec;
	const size_t channels = get_audio_channels(aoi->speakers);
	const float *ch0 = (const float *)audio->data[0];
	const float *ch1 = channels > 1 ? (const float *)audio->data[1] : NULL;

	const float lp = 1.0f - expf(-2.0f * (float)M_PI * BASS_HZ / sr);
	const float hp = 1.0f / (1.0f + 2.0f * (float)M_PI * TREBLE_HZ / sr);

	pthread_mutex_lock(&a->mutex);
	double sum[3] = {0.0, 0.0, 0.0};
	for (uint32_t i = 0; i < frames; i++) {
		float x = 0.0f;
		if (!muted && ch0)
			x = (ch1 ? 0.5f * (ch0[i] + ch1[i]) : ch0[i]) * fader;
		a->lp1 += lp * (x - a->lp1);
		a->lp2 += lp * (a->lp1 - a->lp2);
		const float h = hp * (a->hp_prev_out + x - a->hp_prev_in);
		a->hp_prev_in = x;
		a->hp_prev_out = h;
		sum[KL_AUDIO_FULL] += (double)x * x;
		sum[KL_AUDIO_BASS] += (double)a->lp2 * a->lp2;
		sum[KL_AUDIO_TREBLE] += (double)h * h;
	}

	const float block_s = (float)frames / sr;
	for (int b = 0; b < 3; b++) {
		const float r = sqrtf((float)(sum[b] / frames));
		a->rms[b] = r;
		const float e = r * r;
		/* beat: energy jumps well above its ~0.5 s average and is above the floor */
		if (b == a->band) {
			const float ratio = 1.15f + (1.0f - a->beat_sens) * 2.0f;
			const float db = 20.0f * log10f(r + 1e-9f) + a->gain_db;
			a->since_beat += block_s;
			if (e > a->avg[b] * ratio && db > a->floor_db && a->since_beat >= MIN_BEAT_GAP) {
				a->beats++;
				a->since_beat = 0.0f;
			}
		}
		const float k = 1.0f - expf(-block_s / 0.5f);
		a->avg[b] += k * (e - a->avg[b]);
	}
	pthread_mutex_unlock(&a->mutex);
}

static void detach(struct kl_audio *a)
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

static void attach(struct kl_audio *a)
{
	if (a->src || !a->enabled || !a->name || !*a->name)
		return;
	obs_source_t *src = obs_get_source_by_name(a->name);
	if (!src)
		return;
	a->src = obs_source_get_weak_source(src);
	obs_source_add_audio_capture_callback(src, audio_cb, a);
	obs_source_release(src);
}

void kl_audio_init(struct kl_audio *a)
{
	memset(a, 0, sizeof(*a));
	pthread_mutex_init(&a->mutex, NULL);
	pthread_mutex_init(&a->src_mutex, NULL);
}

void kl_audio_free(struct kl_audio *a)
{
	detach(a);
	bfree(a->name);
	a->name = NULL;
	pthread_mutex_destroy(&a->mutex);
	pthread_mutex_destroy(&a->src_mutex);
}

void kl_audio_update(struct kl_audio *a, obs_data_t *s)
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
	a->band = (int)obs_data_get_int(s, "ar_band");
	a->response = (int)obs_data_get_int(s, "ar_response");
	a->gain_db = (float)obs_data_get_double(s, "ar_gain");
	a->floor_db = (float)obs_data_get_double(s, "ar_floor");
	a->smooth = (float)obs_data_get_double(s, "ar_smooth") / 1000.0f;
	a->beat_sens = (float)obs_data_get_double(s, "ar_beat_sens") / 100.0f;
	pthread_mutex_unlock(&a->mutex);

	attach(a);
	pthread_mutex_unlock(&a->src_mutex);
}

void kl_audio_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "ar_enabled", false);
	obs_data_set_default_string(s, "ar_source", "Desktop Audio");
	obs_data_set_default_int(s, "ar_band", KL_AUDIO_BASS);
	obs_data_set_default_int(s, "ar_response", KL_AUDIO_BEAT);
	obs_data_set_default_double(s, "ar_gain", 0.0);
	obs_data_set_default_double(s, "ar_floor", -40.0);
	obs_data_set_default_double(s, "ar_smooth", 180.0);
	obs_data_set_default_double(s, "ar_beat_sens", 60.0);
}

bool kl_audio_tick(struct kl_audio *a, float seconds, float *value)
{
	*value = 0.0f;
	if (!a->enabled) {
		a->value = a->kick = 0.0f;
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

	pthread_mutex_lock(&a->mutex);
	const float rms = a->rms[a->band < 0 || a->band > 2 ? 0 : a->band];
	const uint32_t beats = a->beats;
	const float gain = a->gain_db, floor_db = a->floor_db, smooth = fmaxf(a->smooth, 0.01f);
	const int response = a->response;
	pthread_mutex_unlock(&a->mutex);

	const bool beat = beats != a->seen_beats;
	a->seen_beats = beats;

	/* test hook: MYOBS_KL_AUDIO_LOG=1 logs beats and the level once a second */
	static int log_on = -1;
	if (log_on < 0)
		log_on = getenv("MYOBS_KL_AUDIO_LOG") != NULL;
	if (log_on) {
		a->log_t += seconds;
		if (beat)
			blog(LOG_INFO, "[myobs keylight] audio '%s': beat %u", a->name, beats);
		if (a->log_t >= 1.0f) {
			a->log_t = 0.0f;
			blog(LOG_INFO, "[myobs keylight] audio '%s': rms %.4f value %.2f attached %d", a->name, rms,
			     a->value > a->kick ? a->value : a->kick, a->src != NULL);
		}
	}

	const float release = expf(-seconds / smooth);
	if (response == KL_AUDIO_BEAT) {
		a->kick *= release;
		if (beat)
			a->kick = 1.0f;
		*value = a->kick;
	} else {
		const float db = 20.0f * log10f(rms + 1e-9f) + gain;
		const float target = kl_clamp01((db - floor_db) / fmaxf(-floor_db, 1.0f));
		if (target > a->value)
			a->value += (target - a->value) * (1.0f - expf(-seconds / 0.02f));
		else
			a->value = target + (a->value - target) * release;
		*value = a->value;
	}
	return beat;
}

static bool add_audio_source(void *param, obs_source_t *src)
{
	if (obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO) {
		const char *n = obs_source_get_name(src);
		if (n && *n)
			obs_property_list_add_string(param, n, n);
	}
	return true;
}

void kl_audio_add_properties(obs_properties_t *props, void (*extra)(obs_properties_t *group))
{
	obs_properties_t *g = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(g, "ar_source", obs_module_text("KeyLight.AR.Source"), OBS_COMBO_TYPE_EDITABLE,
				    OBS_COMBO_FORMAT_STRING);
	obs_enum_sources(add_audio_source, p);
	obs_property_set_long_description(p, obs_module_text("KeyLight.AR.Source.Tip"));

	p = obs_properties_add_list(g, "ar_band", obs_module_text("KeyLight.AR.Band"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("KeyLight.AR.Band.Bass"), KL_AUDIO_BASS);
	obs_property_list_add_int(p, obs_module_text("KeyLight.AR.Band.Full"), KL_AUDIO_FULL);
	obs_property_list_add_int(p, obs_module_text("KeyLight.AR.Band.Treble"), KL_AUDIO_TREBLE);

	p = obs_properties_add_list(g, "ar_response", obs_module_text("KeyLight.AR.Response"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("KeyLight.AR.Response.Beat"), KL_AUDIO_BEAT);
	obs_property_list_add_int(p, obs_module_text("KeyLight.AR.Response.Level"), KL_AUDIO_LEVEL);

	p = obs_properties_add_float_slider(g, "ar_beat_sens", obs_module_text("KeyLight.AR.BeatSens"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "ar_gain", obs_module_text("KeyLight.AR.Gain"), -20.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, " dB");
	p = obs_properties_add_float_slider(g, "ar_floor", obs_module_text("KeyLight.AR.Floor"), -80.0, -6.0, 1.0);
	obs_property_float_set_suffix(p, " dB");
	p = obs_properties_add_float_slider(g, "ar_smooth", obs_module_text("KeyLight.AR.Smooth"), 20.0, 1500.0, 10.0);
	obs_property_float_set_suffix(p, " ms");

	if (extra)
		extra(g);

	obs_properties_add_group(props, "ar_enabled", obs_module_text("KeyLight.AR.Group"), OBS_GROUP_CHECKABLE, g);
}
