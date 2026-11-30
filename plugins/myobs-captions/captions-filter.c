/* "Live Captions (myobs)" audio filter: feeds the engine, sends results to the bus, a text source, the stream
 * (CEA-608 via obs_output_output_caption_text2) and the recording .srt */

#include "captions.h"

#include <obs-frontend-api.h>
#include <util/platform.h>
#include <util/util_uint64.h>

#include <math.h>
#include <string.h>

#define S_MODEL "model_path"
#define S_LANG "language"
#define S_TRANSLATE "translate"
#define S_TEXT_SOURCE "text_source"
#define S_PARTIAL "partial"
#define S_PROFANITY "profanity"
#define S_SRT "srt"
#define S_STREAM "stream_captions"
#define S_STEP "step_ms"
#define S_MAXSEG "max_segment_s"
#define S_SILENCE "silence_ms"
#define S_VAD "vad_db"
#define S_THREADS "threads"

struct cap_filter {
	obs_source_t *self;
	struct cap_engine *engine;

	pthread_mutex_t mutex; /* guards the options below (worker reads them) */
	char *text_source;
	bool partial, profanity, srt, stream;

	float *mono;
	size_t mono_cap;
};

static const char *languages[][2] = {
	{"auto", "Lang.auto"}, {"en", "Lang.en"}, {"de", "Lang.de"}, {"fr", "Lang.fr"}, {"es", "Lang.es"},
	{"it", "Lang.it"},     {"pt", "Lang.pt"}, {"nl", "Lang.nl"}, {"pl", "Lang.pl"}, {"cs", "Lang.cs"},
	{"sv", "Lang.sv"},     {"da", "Lang.da"}, {"no", "Lang.no"}, {"fi", "Lang.fi"}, {"ru", "Lang.ru"},
	{"uk", "Lang.uk"},     {"tr", "Lang.tr"}, {"ar", "Lang.ar"}, {"hi", "Lang.hi"}, {"ja", "Lang.ja"},
	{"ko", "Lang.ko"},     {"zh", "Lang.zh"},
};

static char *default_model(void)
{
	return obs_module_file("models/ggml-base-q8_0.bin");
}

static const char *cap_filter_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Captions.Filter");
}

static void on_result(void *param, const char *text, bool final, uint64_t start_ns, uint64_t end_ns)
{
	struct cap_filter *f = param;
	pthread_mutex_lock(&f->mutex);
	const bool partial = f->partial, profanity = f->profanity, srt = f->srt, stream = f->stream;
	char *target = bstrdup(f->text_source ? f->text_source : "");
	pthread_mutex_unlock(&f->mutex);

	if (!final && !partial) {
		bfree(target);
		return;
	}
	struct dstr t = {0};
	dstr_copy(&t, text);
	if (profanity)
		cap_censor(&t);

	obs_source_t *parent = obs_filter_get_parent(f->self);
	cap_bus_publish(parent ? obs_source_get_name(parent) : "", t.array, final);

	if (*target) {
		obs_source_t *ts = obs_get_source_by_name(target);
		if (ts) {
			obs_data_t *d = obs_data_create();
			obs_data_set_string(d, "text", t.array);
			obs_source_update(ts, d);
			obs_data_release(d);
			obs_source_release(ts);
		}
	}
	if (final) {
		if (srt)
			cap_srt_add(t.array, start_ns, end_ns);
		if (stream) {
			obs_output_t *out = obs_frontend_get_streaming_output();
			if (out && obs_output_active(out)) {
				double dur = (double)(end_ns - start_ns) / 1e9;
				if (dur < 2.0)
					dur = 2.0;
				obs_output_output_caption_text2(out, t.array, dur);
			}
			obs_output_release(out);
		}
	}
	dstr_free(&t);
	bfree(target);
}

static void read_params(obs_data_t *s, struct cap_engine_params *p)
{
	memset(p, 0, sizeof(*p));
	const char *model = obs_data_get_string(s, S_MODEL);
	if (model && *model) {
		p->model_path = bstrdup(model);
	} else {
		p->model_path = default_model();
	}
	const char *lang = obs_data_get_string(s, S_LANG);
	strncpy(p->language, lang && *lang ? lang : "auto", sizeof(p->language) - 1);
	p->translate = obs_data_get_bool(s, S_TRANSLATE);
	p->step_ms = (int)obs_data_get_int(s, S_STEP);
	p->max_segment_ms = (int)(obs_data_get_double(s, S_MAXSEG) * 1000.0);
	p->silence_ms = (int)obs_data_get_int(s, S_SILENCE);
	p->vad_threshold = powf(10.0f, (float)obs_data_get_double(s, S_VAD) / 20.0f);
	p->threads = (int)obs_data_get_int(s, S_THREADS);
}

static void cap_filter_update(void *data, obs_data_t *s)
{
	struct cap_filter *f = data;
	pthread_mutex_lock(&f->mutex);
	bfree(f->text_source);
	f->text_source = bstrdup(obs_data_get_string(s, S_TEXT_SOURCE));
	f->partial = obs_data_get_bool(s, S_PARTIAL);
	f->profanity = obs_data_get_bool(s, S_PROFANITY);
	f->srt = obs_data_get_bool(s, S_SRT);
	f->stream = obs_data_get_bool(s, S_STREAM);
	pthread_mutex_unlock(&f->mutex);

	struct cap_engine_params p;
	read_params(s, &p);
	if (f->engine)
		cap_engine_update(f->engine, &p);
	else
		f->engine = cap_engine_create(&p, on_result, f);
	bfree(p.model_path);
}

static void *cap_filter_create(obs_data_t *settings, obs_source_t *source)
{
	struct cap_filter *f = bzalloc(sizeof(*f));
	f->self = source;
	pthread_mutex_init(&f->mutex, NULL);
	cap_filter_update(f, settings);
	return f;
}

static void cap_filter_destroy(void *data)
{
	struct cap_filter *f = data;
	cap_engine_destroy(f->engine); /* joins the worker, no more callbacks after this */
	pthread_mutex_destroy(&f->mutex);
	bfree(f->text_source);
	bfree(f->mono);
	bfree(f);
}

static struct obs_audio_data *cap_filter_audio(void *data, struct obs_audio_data *audio)
{
	struct cap_filter *f = data;
	if (!f->engine || !audio->frames)
		return audio;
	audio_t *ao = obs_get_audio();
	const size_t ch = audio_output_get_channels(ao);
	const uint32_t rate = audio_output_get_sample_rate(ao);
	if (!ch)
		return audio;
	if (f->mono_cap < audio->frames) {
		f->mono = brealloc(f->mono, audio->frames * sizeof(float));
		f->mono_cap = audio->frames;
	}
	size_t used = 0;
	for (size_t c = 0; c < ch && c < MAX_AV_PLANES; c++)
		if (audio->data[c])
			used++;
	if (!used)
		return audio;
	const float k = 1.0f / (float)used;
	for (uint32_t i = 0; i < audio->frames; i++) {
		float s = 0.0f;
		for (size_t c = 0; c < ch && c < MAX_AV_PLANES; c++)
			if (audio->data[c])
				s += ((const float *)audio->data[c])[i];
		f->mono[i] = s * k;
	}
	/* wall clock, not audio->timestamp: media sources use their own timeline, and the .srt and stream
	 * captions need times on the same clock as the recording */
	const uint64_t now = os_gettime_ns();
	cap_engine_push(f->engine, f->mono, audio->frames, rate,
			now - util_mul_div64(audio->frames, 1000000000ULL, rate));
	return audio;
}

static bool add_text_source(void *param, obs_source_t *src)
{
	obs_property_t *list = param;
	const char *id = obs_source_get_unversioned_id(src);
	if (id && (strcmp(id, "text_gdiplus") == 0 || strcmp(id, "text_ft2_source") == 0)) {
		const char *name = obs_source_get_name(src);
		obs_property_list_add_string(list, name, name);
	}
	return true;
}

static obs_properties_t *cap_filter_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();

	char *def = default_model();
	struct dstr models_dir = {0};
	if (def) {
		dstr_copy(&models_dir, def);
		char *slash = strrchr(models_dir.array, '/');
		if (slash)
			dstr_resize(&models_dir, (size_t)(slash - models_dir.array));
	}
	obs_properties_add_path(props, S_MODEL, obs_module_text("Captions.Model"), OBS_PATH_FILE,
				"Whisper models (*.bin)", models_dir.array);
	dstr_free(&models_dir);
	bfree(def);

	obs_property_t *lang = obs_properties_add_list(props, S_LANG, obs_module_text("Captions.Language"),
						       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (size_t i = 0; i < sizeof(languages) / sizeof(languages[0]); i++)
		obs_property_list_add_string(lang, obs_module_text(languages[i][1]), languages[i][0]);
	obs_properties_add_bool(props, S_TRANSLATE, obs_module_text("Captions.Translate"));

	obs_property_t *ts = obs_properties_add_list(props, S_TEXT_SOURCE, obs_module_text("Captions.TextSource"),
						     OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(ts, obs_module_text("Captions.None"), "");
	obs_enum_sources(add_text_source, ts);
	obs_property_set_long_description(ts, obs_module_text("Captions.TextSource.Help"));

	obs_properties_add_bool(props, S_PARTIAL, obs_module_text("Captions.Partial"));
	obs_properties_add_bool(props, S_PROFANITY, obs_module_text("Captions.Profanity"));
	obs_properties_add_bool(props, S_SRT, obs_module_text("Captions.Srt"));
	obs_properties_add_bool(props, S_STREAM, obs_module_text("Captions.Stream"));

	obs_properties_t *adv = obs_properties_create();
	obs_property_t *p = obs_properties_add_int_slider(adv, S_STEP, obs_module_text("Captions.Step"), 250, 3000, 50);
	obs_property_int_set_suffix(p, " ms");
	p = obs_properties_add_float_slider(adv, S_MAXSEG, obs_module_text("Captions.MaxSegment"), 3.0, 25.0, 0.5);
	obs_property_float_set_suffix(p, " s");
	p = obs_properties_add_int_slider(adv, S_SILENCE, obs_module_text("Captions.Silence"), 200, 2000, 50);
	obs_property_int_set_suffix(p, " ms");
	p = obs_properties_add_float_slider(adv, S_VAD, obs_module_text("Captions.Vad"), -70.0, -10.0, 1.0);
	obs_property_float_set_suffix(p, " dB");
	obs_properties_add_int_slider(adv, S_THREADS, obs_module_text("Captions.Threads"), 1, 16, 1);
	obs_properties_add_group(props, "advanced", obs_module_text("Captions.Advanced"), OBS_GROUP_NORMAL, adv);
	return props;
}

static void cap_filter_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, S_MODEL, "");
	obs_data_set_default_string(s, S_LANG, "auto");
	obs_data_set_default_bool(s, S_TRANSLATE, false);
	obs_data_set_default_string(s, S_TEXT_SOURCE, "");
	obs_data_set_default_bool(s, S_PARTIAL, true);
	obs_data_set_default_bool(s, S_PROFANITY, false);
	obs_data_set_default_bool(s, S_SRT, true);
	obs_data_set_default_bool(s, S_STREAM, false);
	obs_data_set_default_int(s, S_STEP, 1000);
	obs_data_set_default_double(s, S_MAXSEG, 10.0);
	obs_data_set_default_int(s, S_SILENCE, 600);
	obs_data_set_default_double(s, S_VAD, -45.0);
	/* half the physical cores, 2 to 8: leaves room for the encoder and games */
	int threads = os_get_physical_cores() / 2;
	if (threads < 2)
		threads = 2;
	if (threads > 8)
		threads = 8;
	obs_data_set_default_int(s, S_THREADS, threads);
}

struct obs_source_info cap_filter_info = {
	.id = "myobs_captions_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = cap_filter_name,
	.create = cap_filter_create,
	.destroy = cap_filter_destroy,
	.update = cap_filter_update,
	.get_properties = cap_filter_properties,
	.get_defaults = cap_filter_defaults,
	.filter_audio = cap_filter_audio,
};
