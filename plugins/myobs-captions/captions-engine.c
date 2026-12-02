/*
 * Captions engine: audio comes in from the filter (audio thread, short copy under a lock), the worker thread
 * resamples to 16 kHz mono, finds speech with a simple energy VAD and runs whisper.cpp on the growing segment
 * every step (partial results). A segment ends after trailing silence or at the maximum length (final result).
 */

#include "captions.h"

#include <util/platform.h>
#include <util/bmem.h>
#include <media-io/audio-resampler.h>

#include <whisper.h>

#include <math.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define IN_MAX_SECONDS 30
#define VAD_FRAME_MS 20
/* no speech for this long: the model (hundreds of MB) is unloaded, it loads again with the next speech */
#define IDLE_UNLOAD_NS (300ULL * 1000000000ULL)

struct fbuf {
	float *data;
	size_t len, cap;
};

static void fbuf_append(struct fbuf *b, const float *src, size_t n)
{
	if (b->len + n > b->cap) {
		size_t cap = b->cap ? b->cap : 16000;
		while (cap < b->len + n)
			cap *= 2;
		b->data = brealloc(b->data, cap * sizeof(float));
		b->cap = cap;
	}
	memcpy(b->data + b->len, src, n * sizeof(float));
	b->len += n;
}

static void fbuf_drop_front(struct fbuf *b, size_t n)
{
	if (n >= b->len) {
		b->len = 0;
		return;
	}
	memmove(b->data, b->data + n, (b->len - n) * sizeof(float));
	b->len -= n;
}

struct cap_engine {
	pthread_t thread;
	bool thread_ok;
	os_event_t *stop_event;

	pthread_mutex_t mutex;
	/* guarded by mutex */
	struct fbuf in;
	uint32_t in_rate;
	uint64_t in_end_ns;
	bool reset_req;
	struct cap_engine_params params;
	bool params_dirty;

	cap_result_cb cb;
	void *cb_param;

	/* worker only */
	struct cap_engine_params wp;
	struct whisper_context *ctx;
	char *loaded_path;
	bool load_failed;
	audio_resampler_t *rs;
	uint32_t rs_rate;
	struct fbuf seg;
	uint64_t seg_start_ns, seg_end_ns;
	size_t seg_len_last_run;
	int stale_runs;
	struct dstr last_partial;
	uint64_t last_voice_ns;

	volatile bool ready;
};

static void copy_params(struct cap_engine_params *dst, const struct cap_engine_params *src)
{
	char *old = dst->model_path;
	*dst = *src;
	dst->model_path = bstrdup(src->model_path ? src->model_path : "");
	bfree(old);
	if (dst->step_ms < 200)
		dst->step_ms = 200;
	if (dst->max_segment_ms < 2000)
		dst->max_segment_ms = 2000;
	if (dst->silence_ms < 100)
		dst->silence_ms = 100;
	if (dst->threads < 1)
		dst->threads = 1;
}

static void whisper_log(enum ggml_log_level level, const char *text, void *user)
{
	UNUSED_PARAMETER(user);
	if (level == GGML_LOG_LEVEL_ERROR)
		blog(LOG_WARNING, "[myobs-captions] whisper: %s", text);
}

static void ensure_model(struct cap_engine *e)
{
	const char *path = e->wp.model_path ? e->wp.model_path : "";
	if (e->ctx && e->loaded_path && strcmp(e->loaded_path, path) == 0)
		return;
	if (e->load_failed && e->loaded_path && strcmp(e->loaded_path, path) == 0)
		return;
	if (e->ctx) {
		whisper_free(e->ctx);
		e->ctx = NULL;
	}
	e->ready = false;
	bfree(e->loaded_path);
	e->loaded_path = bstrdup(path);
	e->load_failed = false;
	if (!*path || !os_file_exists(path)) {
		blog(LOG_WARNING, "[myobs-captions] model not found: '%s'", path);
		e->load_failed = true;
		return;
	}
	const uint64_t t0 = os_gettime_ns();
	struct whisper_context_params cp = whisper_context_default_params();
	cp.use_gpu = false;
	cp.flash_attn = false;
	e->ctx = whisper_init_from_file_with_params(path, cp);
	if (!e->ctx) {
		blog(LOG_WARNING, "[myobs-captions] could not load model '%s'", path);
		e->load_failed = true;
		return;
	}
	blog(LOG_INFO, "[myobs-captions] model loaded in %.0f ms: %s (multilingual: %s)",
	     (os_gettime_ns() - t0) / 1e6, path, whisper_is_multilingual(e->ctx) ? "yes" : "no");
	e->ready = true;
}

static void resample_into_seg(struct cap_engine *e, const float *src, size_t n, uint32_t rate)
{
	if (!n)
		return;
	if (rate == CAP_SAMPLE_RATE) {
		fbuf_append(&e->seg, src, n);
		return;
	}
	if (!e->rs || e->rs_rate != rate) {
		audio_resampler_destroy(e->rs);
		struct resample_info from = {.samples_per_sec = rate, .format = AUDIO_FORMAT_FLOAT,
					     .speakers = SPEAKERS_MONO};
		struct resample_info to = {.samples_per_sec = CAP_SAMPLE_RATE, .format = AUDIO_FORMAT_FLOAT,
					   .speakers = SPEAKERS_MONO};
		e->rs = audio_resampler_create(&to, &from);
		e->rs_rate = rate;
		if (!e->rs)
			return;
	}
	/* in chunks so the resampler's internal buffer stays small */
	const size_t chunk = rate / 10;
	for (size_t off = 0; off < n; off += chunk) {
		const size_t len = n - off < chunk ? n - off : chunk;
		const uint8_t *in[MAX_AV_PLANES] = {(const uint8_t *)(src + off)};
		uint8_t *out[MAX_AV_PLANES] = {0};
		uint32_t out_frames = 0;
		uint64_t delay = 0;
		if (audio_resampler_resample(e->rs, out, &out_frames, &delay, in, (uint32_t)len) && out_frames)
			fbuf_append(&e->seg, (const float *)out[0], out_frames);
	}
}

static float frame_rms(const float *p, size_t n)
{
	double s = 0.0;
	for (size_t i = 0; i < n; i++)
		s += (double)p[i] * p[i];
	return n ? (float)sqrt(s / (double)n) : 0.0f;
}

static bool has_voice(const float *p, size_t n, uint32_t rate, float th)
{
	const size_t frame = (size_t)rate * VAD_FRAME_MS / 1000;
	if (!frame)
		return false;
	for (size_t off = 0; off + frame <= n; off += frame)
		if (frame_rms(p + off, frame) > th)
			return true;
	return false;
}

static void unload_model(struct cap_engine *e)
{
	whisper_free(e->ctx);
	e->ctx = NULL;
	e->ready = false;
	bfree(e->seg.data);
	e->seg.data = NULL;
	e->seg.len = e->seg.cap = 0;
	e->seg_len_last_run = 0;
	e->stale_runs = 0;
	blog(LOG_INFO, "[myobs-captions] no speech for %d s, model unloaded", (int)(IDLE_UNLOAD_NS / 1000000000ULL));
}

static void run_whisper(struct cap_engine *e, struct dstr *out)
{
	dstr_free(out);
	const size_t min_len = CAP_SAMPLE_RATE + CAP_SAMPLE_RATE / 20; /* whisper wants more than 1 s */
	float *pcm = e->seg.data;
	size_t len = e->seg.len;
	float *padded = NULL;
	if (len < min_len) {
		padded = bzalloc(min_len * sizeof(float));
		memcpy(padded, pcm, len * sizeof(float));
		pcm = padded;
		len = min_len;
	}
	struct whisper_full_params wp = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
	wp.n_threads = e->wp.threads;
	wp.translate = e->wp.translate;
	wp.language = e->wp.language[0] ? e->wp.language : "auto";
	wp.detect_language = false;
	wp.no_context = true;
	wp.single_segment = true;
	wp.no_timestamps = true;
	wp.print_special = false;
	wp.print_progress = false;
	wp.print_realtime = false;
	wp.print_timestamps = false;
	wp.suppress_blank = true;
	wp.suppress_nst = true;
	wp.temperature = 0.0f;
	wp.temperature_inc = 0.0f; /* no fallback re-decoding, keep latency flat */
	wp.no_speech_thold = 0.6f;
	if (whisper_full(e->ctx, wp, pcm, (int)len) == 0) {
		const int n = whisper_full_n_segments(e->ctx);
		for (int i = 0; i < n; i++) {
			const char *t = whisper_full_get_segment_text(e->ctx, i);
			if (t)
				dstr_cat(out, t);
		}
	}
	bfree(padded);
	if (out->array)
		cap_clean(out);
}

/* what whisper says for noise or a lone syllable; only dropped for short segments */
static bool is_hallucination(const char *t)
{
	static const char *list[] = {"you", "thank you", "thanks for watching", "thank you for watching", "bye",
				     "okay", "so", "uh", "um", "hmm"};
	if (!t || !*t)
		return false;
	char low[48];
	size_t n = 0;
	for (const char *p = t; *p && n < sizeof(low) - 1; p++) {
		if (*p == '.' || *p == '!' || *p == '?' || *p == ',')
			continue;
		low[n++] = (char)((*p >= 'A' && *p <= 'Z') ? *p + 32 : *p);
	}
	low[n] = 0;
	for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++)
		if (strcmp(low, list[i]) == 0)
			return true;
	return false;
}

static void process(struct cap_engine *e)
{
	const size_t frame = CAP_SAMPLE_RATE * VAD_FRAME_MS / 1000;
	const size_t nframes = e->seg.len / frame;
	if (!nframes)
		return;

	const float th = e->wp.vad_threshold;
	size_t first_voiced = SIZE_MAX, last_voiced = 0;
	for (size_t i = 0; i < nframes; i++) {
		if (frame_rms(e->seg.data + i * frame, frame) > th) {
			if (first_voiced == SIZE_MAX)
				first_voiced = i;
			last_voiced = i;
		}
	}
	const uint64_t ns_per_sample = 1000000000ULL / CAP_SAMPLE_RATE;

	if (first_voiced == SIZE_MAX) {
		/* silence only: finish a pending partial, keep 300 ms of tail as lead-in */
		if (e->last_partial.len) {
			e->cb(e->cb_param, e->last_partial.array, true, e->seg_start_ns, e->seg_end_ns);
			dstr_free(&e->last_partial);
		}
		const size_t keep = CAP_SAMPLE_RATE * 3 / 10;
		if (e->seg.len > keep) {
			const size_t drop = e->seg.len - keep;
			fbuf_drop_front(&e->seg, drop);
			e->seg_start_ns += drop * ns_per_sample;
		}
		e->seg_len_last_run = e->seg.len;
		return;
	}

	/* trim leading silence down to 300 ms before the speech */
	const size_t lead = 15; /* frames */
	if (first_voiced > lead) {
		const size_t drop = (first_voiced - lead) * frame;
		fbuf_drop_front(&e->seg, drop);
		e->seg_start_ns += drop * ns_per_sample;
		last_voiced -= first_voiced - lead;
	}

	const size_t seg_ms = e->seg.len * 1000 / CAP_SAMPLE_RATE;
	const size_t tail_ms = (e->seg.len / frame - 1 - last_voiced) * VAD_FRAME_MS;
	const bool grew = e->seg.len != e->seg_len_last_run;
	if (!grew)
		e->stale_runs++;
	else
		e->stale_runs = 0;
	const bool final = tail_ms >= (size_t)e->wp.silence_ms || seg_ms >= (size_t)e->wp.max_segment_ms ||
			   e->stale_runs >= 2;
	if (!final && !grew)
		return;
	/* too little speech yet for a useful partial (whisper invents "you" for a syllable) */
	const size_t voiced_ms = (last_voiced + 1 - (first_voiced > lead ? lead : first_voiced)) * VAD_FRAME_MS;
	if (!final && voiced_ms < 700)
		return;
	if (final && voiced_ms < 300 && !e->last_partial.len) {
		e->seg.len = 0;
		e->seg_len_last_run = 0;
		e->stale_runs = 0;
		return;
	}

	struct dstr text = {0};
	const uint64_t t0 = os_gettime_ns();
	run_whisper(e, &text);
	const double ms = (os_gettime_ns() - t0) / 1e6;
	e->seg_len_last_run = e->seg.len;
	if (seg_ms < 2500 && is_hallucination(text.array))
		dstr_free(&text);

	if (final) {
		const char *t = text.len ? text.array : e->last_partial.array;
		if (t && *t) {
			blog(cap_test_mode ? LOG_INFO : LOG_DEBUG, "[myobs-captions] final (%.1f s audio, %.0f ms): %s",
			     seg_ms / 1000.0, ms, t);
			e->cb(e->cb_param, t, true, e->seg_start_ns, e->seg_end_ns);
		}
		e->seg.len = 0;
		e->seg_len_last_run = 0;
		e->stale_runs = 0;
		dstr_free(&e->last_partial);
	} else if (text.len && (!e->last_partial.array || strcmp(text.array, e->last_partial.array) != 0)) {
		if (cap_test_mode)
			blog(LOG_INFO, "[myobs-captions] partial (%.1f s audio, %.0f ms): %s", seg_ms / 1000.0, ms,
			     text.array);
		dstr_copy_dstr(&e->last_partial, &text);
		e->cb(e->cb_param, text.array, false, e->seg_start_ns, e->seg_end_ns);
	}
	dstr_free(&text);
}

static void *worker(void *data)
{
	struct cap_engine *e = data;
	os_set_thread_name("myobs-captions");
#ifdef _WIN32
	/* speech recognition is background work: a game (or the encoder) goes first */
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
	struct fbuf local = {0};

	for (;;) {
		pthread_mutex_lock(&e->mutex);
		if (e->params_dirty) {
			copy_params(&e->wp, &e->params);
			e->params_dirty = false;
		}
		const int step = e->wp.step_ms ? e->wp.step_ms : 1000;
		pthread_mutex_unlock(&e->mutex);

		if (os_event_timedwait(e->stop_event, (unsigned long)step) == 0)
			break;

		pthread_mutex_lock(&e->mutex);
		const bool reset = e->reset_req;
		e->reset_req = false;
		local.len = 0;
		if (e->in.len)
			fbuf_append(&local, e->in.data, e->in.len);
		e->in.len = 0;
		const uint32_t rate = e->in_rate;
		const uint64_t end_ns = e->in_end_ns;
		pthread_mutex_unlock(&e->mutex);

		/* the model (hundreds of MB) loads with the first speech, not while the source is silent or idle */
		const uint64_t now = os_gettime_ns();
		if (local.len && rate && has_voice(local.data, local.len, rate, e->wp.vad_threshold))
			e->last_voice_ns = now;
		if (e->last_voice_ns && now - e->last_voice_ns < IDLE_UNLOAD_NS)
			ensure_model(e);
		else if (e->ctx && !e->last_partial.len)
			unload_model(e);
		if (reset) {
			e->seg.len = 0;
			e->seg_len_last_run = 0;
			dstr_free(&e->last_partial);
		}
		if (local.len && rate) {
			if (!e->seg.len)
				e->seg_start_ns = end_ns - (uint64_t)local.len * 1000000000ULL / rate;
			resample_into_seg(e, local.data, local.len, rate);
			e->seg_end_ns = end_ns;
		}
		if (e->ctx && e->seg.len)
			process(e);
		else if (!e->ctx) {
			/* no model (silent, or it could not load): keep a short lead-in, not all the audio */
			const size_t keep = CAP_SAMPLE_RATE;
			if (e->seg.len > keep) {
				const size_t drop = e->seg.len - keep;
				fbuf_drop_front(&e->seg, drop);
				e->seg_start_ns += drop * (1000000000ULL / CAP_SAMPLE_RATE);
			}
		}
		/* a long input burst (model loading) grew the local copy: do not keep it */
		if (local.cap > (size_t)CAP_SAMPLE_RATE * 4 && local.len < local.cap / 4) {
			bfree(local.data);
			local.data = NULL;
			local.len = local.cap = 0;
		}
	}

	bfree(local.data);
	return NULL;
}

struct cap_engine *cap_engine_create(const struct cap_engine_params *p, cap_result_cb cb, void *param)
{
	static bool log_set = false;
	if (!log_set) {
		whisper_log_set(whisper_log, NULL);
		log_set = true;
	}
	struct cap_engine *e = bzalloc(sizeof(*e));
	e->cb = cb;
	e->cb_param = param;
	pthread_mutex_init(&e->mutex, NULL);
	os_event_init(&e->stop_event, OS_EVENT_TYPE_MANUAL);
	copy_params(&e->params, p);
	e->params_dirty = true;
	e->thread_ok = pthread_create(&e->thread, NULL, worker, e) == 0;
	return e;
}

void cap_engine_destroy(struct cap_engine *e)
{
	if (!e)
		return;
	os_event_signal(e->stop_event);
	if (e->thread_ok)
		pthread_join(e->thread, NULL);
	os_event_destroy(e->stop_event);
	pthread_mutex_destroy(&e->mutex);
	if (e->ctx)
		whisper_free(e->ctx);
	audio_resampler_destroy(e->rs);
	bfree(e->in.data);
	bfree(e->seg.data);
	bfree(e->loaded_path);
	bfree(e->params.model_path);
	bfree(e->wp.model_path);
	dstr_free(&e->last_partial);
	bfree(e);
}

void cap_engine_update(struct cap_engine *e, const struct cap_engine_params *p)
{
	pthread_mutex_lock(&e->mutex);
	copy_params(&e->params, p);
	e->params_dirty = true;
	pthread_mutex_unlock(&e->mutex);
}

void cap_engine_push(struct cap_engine *e, const float *mono, size_t frames, uint32_t rate, uint64_t timestamp)
{
	if (!frames || !rate)
		return;
	pthread_mutex_lock(&e->mutex);
	if (rate != e->in_rate) {
		e->in.len = 0;
		e->in_rate = rate;
	}
	const size_t max = (size_t)rate * IN_MAX_SECONDS;
	if (e->in.len + frames > max) /* worker is far behind (model loading), drop the oldest */
		fbuf_drop_front(&e->in, e->in.len + frames - max);
	fbuf_append(&e->in, mono, frames);
	e->in_end_ns = timestamp + (uint64_t)frames * 1000000000ULL / rate;
	pthread_mutex_unlock(&e->mutex);
}

void cap_engine_reset(struct cap_engine *e)
{
	pthread_mutex_lock(&e->mutex);
	e->in.len = 0;
	e->reset_req = true;
	pthread_mutex_unlock(&e->mutex);
}

bool cap_engine_ready(struct cap_engine *e)
{
	return e && e->ready;
}
