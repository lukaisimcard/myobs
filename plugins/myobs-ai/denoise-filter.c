/* AI Noise Removal (myobs): DeepFilterNet 3 (MIT / Apache-2.0) speech enhancement, full band 48 kHz.
 * The model is the single-graph streaming export from torchDF (STFT, ERB features, deep filtering and iSTFT inside
 * the graph): one 10 ms hop (480 samples) in, one hop out, with the recurrent state carried between calls. It runs on
 * the CPU with one thread (~2-4 ms per 10 ms hop on a desktop CPU), so it is processed in the audio callback like
 * the built-in noise suppression. Latency: 20 ms (one hop of buffering + one hop of model look-behind).
 * Other sample rates are resampled to 48 kHz and back. Channels are mixed to mono for the model (one instance)
 * unless "each channel" is chosen. */

#include <obs-module.h>
#include <media-io/audio-resampler.h>
#include <util/deque.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <math.h>
#include <string.h>

#include "ai-ort.h"

char *myobs_ai_find_model(const char *file);

#define DN_HOP 480
#define DN_RATE 48000
#define DN_MAX_CH 8
#define LOG_INTERVAL_NS 10000000000ULL

struct dn_stream {
	float *state;
	struct deque in48, out48, out;
	audio_resampler_t *up, *down;
};

struct dn_filter {
	obs_source_t *context;
	pthread_mutex_t mutex;

	struct ai_session *session;
	bool session_failed;
	size_t state_len;
	int in_frame, in_state, in_atten, out_frame, out_state, out_lsnr;

	uint32_t rate;
	size_t channels;
	bool per_channel, log_timing;
	float atten_db;
	size_t n_streams;
	struct dn_stream st[DN_MAX_CH];
	float *mono, *tmp;
	size_t mono_cap, tmp_cap;
	bool configured;

	/* stats */
	uint64_t st_ns, st_hops, st_last, st_underruns;
	double st_in2, st_out2, st_lsnr;
	uint64_t st_samples;
	/* noise floor estimate: quietest 100 ms block of the input, and of the output */
	double blk_in2, blk_out2, floor_in, floor_out;
	uint64_t blk_n;
	double last_ms;
	char device[160];
};

static const char *dn_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("AIDN.Name");
}

static void stream_free(struct dn_stream *s)
{
	bfree(s->state);
	deque_free(&s->in48);
	deque_free(&s->out48);
	deque_free(&s->out);
	if (s->up)
		audio_resampler_destroy(s->up);
	if (s->down)
		audio_resampler_destroy(s->down);
	memset(s, 0, sizeof(*s));
}

static void dn_teardown(struct dn_filter *f)
{
	for (size_t i = 0; i < DN_MAX_CH; i++)
		stream_free(&f->st[i]);
	f->n_streams = 0;
	f->configured = false;
}

static bool dn_load(struct dn_filter *f)
{
	if (f->session)
		return true;
	if (f->session_failed)
		return false;
	f->session_failed = true;
	char *path = myobs_ai_find_model("deepfilternet3_streaming.onnx");
	if (!path || !ai_ort_available()) {
		bfree(path);
		snprintf(f->device, sizeof(f->device), "%s",
			 obs_module_text(ai_ort_available() ? "AI.Status.NoModel" : "AI.Status.NoRuntime"));
		return false;
	}
	uint64_t t0 = os_gettime_ns();
	f->session = ai_session_create(path, false, 0, 1);
	bfree(path);
	if (!f->session) {
		snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Failed"));
		return false;
	}
	f->in_frame = ai_session_input_index(f->session, "input_frame");
	f->in_state = ai_session_input_index(f->session, "states");
	f->in_atten = ai_session_input_index(f->session, "atten_lim_db");
	f->out_frame = ai_session_output_index(f->session, "enhanced_audio_frame");
	f->out_state = ai_session_output_index(f->session, "new_states");
	f->out_lsnr = ai_session_output_index(f->session, "lsnr");
	if (f->in_frame < 0 || f->in_state < 0 || f->in_atten < 0 || f->out_frame < 0 || f->out_state < 0 ||
	    f->session->in_ndim[f->in_state] != 1 || f->session->in_shape[f->in_state][0] <= 0) {
		blog(LOG_WARNING, "[myobs-ai] DeepFilterNet model has unexpected inputs/outputs");
		ai_session_destroy(f->session);
		f->session = NULL;
		snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Failed"));
		return false;
	}
	f->state_len = (size_t)f->session->in_shape[f->in_state][0];
	f->session_failed = false;
	snprintf(f->device, sizeof(f->device), "%s", f->session->device);
	blog(LOG_INFO, "[myobs-ai] '%s': DeepFilterNet 3 on %s (loaded in %.0f ms, state %zu floats)",
	     obs_source_get_name(f->context), f->session->device, (double)(os_gettime_ns() - t0) / 1e6, f->state_len);
	return true;
}

static void dn_configure(struct dn_filter *f)
{
	dn_teardown(f);
	f->rate = audio_output_get_sample_rate(obs_get_audio());
	f->channels = audio_output_get_channels(obs_get_audio());
	if (f->channels > DN_MAX_CH)
		f->channels = DN_MAX_CH;
	f->n_streams = f->per_channel ? f->channels : 1;
	for (size_t i = 0; i < f->n_streams; i++) {
		struct dn_stream *s = &f->st[i];
		s->state = bzalloc(f->state_len * sizeof(float));
		if (f->rate != DN_RATE) {
			struct resample_info native = {f->rate, AUDIO_FORMAT_FLOAT_PLANAR, SPEAKERS_MONO};
			struct resample_info model = {DN_RATE, AUDIO_FORMAT_FLOAT_PLANAR, SPEAKERS_MONO};
			s->up = audio_resampler_create(&model, &native);
			s->down = audio_resampler_create(&native, &model);
		}
		/* fixed latency: one hop of buffering (plus resampler slack when resampling) */
		size_t pre = f->rate == DN_RATE ? DN_HOP : (size_t)DN_HOP * f->rate / DN_RATE + 256;
		deque_push_back_zero(&s->out, pre * sizeof(float));
	}
	f->configured = true;
}

static void run_hop(struct dn_filter *f, struct dn_stream *s, float *frame, float *out)
{
	int64_t fshape[1] = {DN_HOP}, sshape[1] = {(int64_t)f->state_len};
	float atten = f->atten_db >= 100.0f ? 0.0f : f->atten_db;
	OrtValue *in[3] = {NULL, NULL, NULL};
	in[0] = ai_tensor_wrap(frame, fshape, 1);
	in[1] = ai_tensor_wrap(s->state, sshape, 1);
	in[2] = ai_tensor_wrap(&atten, NULL, 0);
	const char *in_names[3] = {f->session->in_names[f->in_frame], f->session->in_names[f->in_state],
				   f->session->in_names[f->in_atten]};
	const char *out_names[3] = {f->session->out_names[f->out_frame], f->session->out_names[f->out_state],
				    f->out_lsnr >= 0 ? f->session->out_names[f->out_lsnr] : NULL};
	size_t n_out = f->out_lsnr >= 0 ? 3 : 2;
	OrtValue *outs[3] = {NULL, NULL, NULL};
	bool ok = in[0] && in[1] && in[2] && ai_session_run(f->session, 3, in_names, in, n_out, out_names, outs);
	for (int i = 0; i < 3; i++)
		ai_value_free(in[i]);
	const float *y = ok ? ai_tensor_data(outs[0], NULL, NULL) : NULL;
	const float *ns = ok ? ai_tensor_data(outs[1], NULL, NULL) : NULL;
	if (y && ns) {
		memcpy(out, y, DN_HOP * sizeof(float));
		memcpy(s->state, ns, f->state_len * sizeof(float));
		if (n_out == 3) {
			const float *l = ai_tensor_data(outs[2], NULL, NULL);
			if (l)
				f->st_lsnr += l[0];
		}
	} else {
		memcpy(out, frame, DN_HOP * sizeof(float));
	}
	for (int i = 0; i < 3; i++)
		ai_value_free(outs[i]);
}

static void ensure(float **p, size_t *cap, size_t n)
{
	if (*cap < n) {
		bfree(*p);
		*p = bmalloc(n * sizeof(float));
		*cap = n;
	}
}

/* push native-rate samples, run all complete hops, return frames of output at the native rate */
static void process_stream(struct dn_filter *f, struct dn_stream *s, const float *x, uint32_t frames, float *y)
{
	if (s->up) {
		uint8_t *out[MAX_AV_PLANES] = {0};
		uint32_t out_frames = 0;
		uint64_t off = 0;
		const uint8_t *in[MAX_AV_PLANES] = {(const uint8_t *)x};
		if (audio_resampler_resample(s->up, out, &out_frames, &off, in, frames) && out_frames)
			deque_push_back(&s->in48, out[0], out_frames * sizeof(float));
	} else {
		deque_push_back(&s->in48, x, frames * sizeof(float));
	}

	float frame[DN_HOP], enh[DN_HOP];
	while (s->in48.size >= DN_HOP * sizeof(float)) {
		deque_pop_front(&s->in48, frame, sizeof(frame));
		uint64_t t0 = os_gettime_ns();
		run_hop(f, s, frame, enh);
		f->st_ns += os_gettime_ns() - t0;
		f->st_hops++;
		deque_push_back(&s->out48, enh, sizeof(enh));
	}

	if (s->down) {
		size_t n = s->out48.size / sizeof(float);
		if (n) {
			ensure(&f->tmp, &f->tmp_cap, n);
			deque_pop_front(&s->out48, f->tmp, n * sizeof(float));
			uint8_t *out[MAX_AV_PLANES] = {0};
			uint32_t out_frames = 0;
			uint64_t off = 0;
			const uint8_t *in[MAX_AV_PLANES] = {(const uint8_t *)f->tmp};
			if (audio_resampler_resample(s->down, out, &out_frames, &off, in, (uint32_t)n) && out_frames)
				deque_push_back(&s->out, out[0], out_frames * sizeof(float));
		}
	} else if (s->out48.size) {
		size_t n = s->out48.size;
		ensure(&f->tmp, &f->tmp_cap, n / sizeof(float));
		deque_pop_front(&s->out48, f->tmp, n);
		deque_push_back(&s->out, f->tmp, n);
	}

	size_t have = s->out.size / sizeof(float);
	if (have >= frames) {
		deque_pop_front(&s->out, y, frames * sizeof(float));
	} else {
		/* underrun (only possible right after a format change): pad the front with silence */
		size_t pad = frames - have;
		memset(y, 0, pad * sizeof(float));
		if (have)
			deque_pop_front(&s->out, y + pad, have * sizeof(float));
		f->st_underruns++;
	}
}

static struct obs_audio_data *dn_filter_audio(void *data, struct obs_audio_data *audio)
{
	struct dn_filter *f = data;
	if (!audio || !audio->frames)
		return audio;
	pthread_mutex_lock(&f->mutex);
	if (!f->session) {
		pthread_mutex_unlock(&f->mutex);
		return audio;
	}
	if (!f->configured || f->rate != audio_output_get_sample_rate(obs_get_audio()) ||
	    f->channels != audio_output_get_channels(obs_get_audio()))
		dn_configure(f);

	const uint32_t frames = audio->frames;
	size_t nch = 0;
	for (size_t c = 0; c < f->channels; c++)
		if (audio->data[c])
			nch = c + 1;
	if (!nch) {
		pthread_mutex_unlock(&f->mutex);
		return audio;
	}

	double in2 = 0.0, out2 = 0.0;
	for (size_t c = 0; c < nch; c++) {
		const float *x = (const float *)audio->data[c];
		for (uint32_t i = 0; i < frames; i++)
			in2 += (double)x[i] * x[i];
	}

	if (f->per_channel) {
		ensure(&f->mono, &f->mono_cap, frames);
		for (size_t c = 0; c < nch && c < f->n_streams; c++) {
			float *x = (float *)audio->data[c];
			memcpy(f->mono, x, frames * sizeof(float));
			process_stream(f, &f->st[c], f->mono, frames, x);
		}
	} else {
		ensure(&f->mono, &f->mono_cap, frames);
		const float k = 1.0f / (float)nch;
		for (uint32_t i = 0; i < frames; i++) {
			float acc = 0.0f;
			for (size_t c = 0; c < nch; c++)
				acc += ((const float *)audio->data[c])[i];
			f->mono[i] = acc * k;
		}
		float *y = (float *)audio->data[0];
		process_stream(f, &f->st[0], f->mono, frames, y);
		for (size_t c = 1; c < nch; c++)
			memcpy(audio->data[c], y, frames * sizeof(float));
	}

	for (size_t c = 0; c < nch; c++) {
		const float *y = (const float *)audio->data[c];
		for (uint32_t i = 0; i < frames; i++)
			out2 += (double)y[i] * y[i];
	}
	f->st_in2 += in2;
	f->st_out2 += out2;
	f->st_samples += (uint64_t)frames * nch;
	f->blk_in2 += in2;
	f->blk_out2 += out2;
	f->blk_n += (uint64_t)frames * nch;
	if (f->blk_n >= (uint64_t)f->rate / 10 * nch) {
		double bi = f->blk_in2 / (double)f->blk_n, bo = f->blk_out2 / (double)f->blk_n;
		if (f->floor_in < 0.0 || bi < f->floor_in)
			f->floor_in = bi;
		if (f->floor_out < 0.0 || bo < f->floor_out)
			f->floor_out = bo;
		f->blk_in2 = f->blk_out2 = 0.0;
		f->blk_n = 0;
	}

	uint64_t now = os_gettime_ns();
	if (!f->st_last)
		f->st_last = now;
	if (now - f->st_last >= LOG_INTERVAL_NS && f->st_hops) {
		double ms = (double)f->st_ns / (double)f->st_hops / 1e6;
		f->last_ms = ms;
		if (f->log_timing) {
			double n = (double)(f->st_samples ? f->st_samples : 1);
			blog(LOG_INFO,
			     "[myobs-ai] '%s': noise removal on %s, %u Hz, %zu stream(s): %.3f ms per 10 ms hop (%.1f%% of real time), level in %.1f dBFS out %.1f dBFS, noise floor (quietest 100 ms) in %.1f dBFS out %.1f dBFS, lsnr %.1f dB, %llu hops, %llu underruns",
			     obs_source_get_name(f->context), f->session->device, f->rate, f->n_streams, ms, ms * 10.0,
			     10.0 * log10(f->st_in2 / n + 1e-12), 10.0 * log10(f->st_out2 / n + 1e-12),
			     10.0 * log10(f->floor_in + 1e-12), 10.0 * log10(f->floor_out + 1e-12),
			     f->st_lsnr / (double)f->st_hops, (unsigned long long)f->st_hops,
			     (unsigned long long)f->st_underruns);
		}
		f->st_ns = f->st_hops = f->st_underruns = f->st_samples = 0;
		f->st_in2 = f->st_out2 = f->st_lsnr = 0.0;
		f->floor_in = f->floor_out = -1.0;
		f->st_last = now;
	}
	pthread_mutex_unlock(&f->mutex);
	return audio;
}

static void dn_update(void *data, obs_data_t *settings)
{
	struct dn_filter *f = data;
	pthread_mutex_lock(&f->mutex);
	bool per = obs_data_get_int(settings, "channels") == 1;
	if (per != f->per_channel)
		f->configured = false;
	f->per_channel = per;
	f->atten_db = (float)obs_data_get_double(settings, "suppression");
	f->log_timing = obs_data_get_bool(settings, "log_timing");
	pthread_mutex_unlock(&f->mutex);
}

static void *dn_create(obs_data_t *settings, obs_source_t *source)
{
	struct dn_filter *f = bzalloc(sizeof(*f));
	f->context = source;
	pthread_mutex_init_value(&f->mutex);
	if (pthread_mutex_init(&f->mutex, NULL) != 0) {
		bfree(f);
		return NULL;
	}
	snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Starting"));
	f->floor_in = f->floor_out = -1.0;
	dn_update(f, settings);
	dn_load(f);
	return f;
}

static void dn_destroy(void *data)
{
	struct dn_filter *f = data;
	dn_teardown(f);
	ai_session_destroy(f->session);
	pthread_mutex_destroy(&f->mutex);
	bfree(f->mono);
	bfree(f->tmp);
	bfree(f);
}

static obs_properties_t *dn_properties(void *data)
{
	struct dn_filter *f = data;
	obs_properties_t *props = obs_properties_create();
	if (f) {
		struct dstr st = {0};
		pthread_mutex_lock(&f->mutex);
		dstr_printf(&st, "%s: %s", obs_module_text("AI.Status"), f->device);
		if (f->last_ms > 0.0)
			dstr_catf(&st, ", %.2f ms per 10 ms (%.0f%% of one core)", f->last_ms, f->last_ms * 10.0);
		dstr_cat(&st, ", latency 20 ms");
		pthread_mutex_unlock(&f->mutex);
		obs_properties_add_text(props, "status", st.array, OBS_TEXT_INFO);
		dstr_free(&st);
	}
	obs_property_t *p = obs_properties_add_float_slider(props, "suppression", obs_module_text("AIDN.Suppression"),
							    6.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, " dB");
	p = obs_properties_add_list(props, "channels", obs_module_text("AIDN.Channels"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AIDN.Channels.Mono"), 0);
	obs_property_list_add_int(p, obs_module_text("AIDN.Channels.Each"), 1);
	obs_properties_add_bool(props, "log_timing", obs_module_text("AI.LogTiming"));
	return props;
}

static void dn_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, "suppression", 100.0);
	obs_data_set_default_int(settings, "channels", 0);
	obs_data_set_default_bool(settings, "log_timing", false);
}

struct obs_source_info myobs_ai_denoise_filter = {
	.id = "myobs_ai_denoise_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = dn_get_name,
	.create = dn_create,
	.destroy = dn_destroy,
	.update = dn_update,
	.get_defaults = dn_defaults,
	.get_properties = dn_properties,
	.filter_audio = dn_filter_audio,
};
