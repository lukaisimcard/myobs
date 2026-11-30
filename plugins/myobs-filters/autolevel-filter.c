/*
 * myobs Auto Level audio filter
 *
 * Fixes "my mic is too quiet / too loud": automatic gain control towards a
 * target loudness (default -16 LUFS short-term, K-weighted), with max boost /
 * cut, a gate so silence and room noise are never boosted, attack / release
 * and a built-in brickwall limiter. The DSP lives in autolevel-dsp.h.
 */

#include <obs-module.h>
#include <media-io/audio-io.h>
#include <util/threading.h>
#include "autolevel-dsp.h"

#define S_TARGET "target"
#define S_MAX_GAIN "max_gain"
#define S_MAX_CUT "max_cut"
#define S_GATE "gate"
#define S_ATTACK "attack"
#define S_RELEASE "release"
#define S_LIMITER "limiter"
#define S_CEILING "ceiling"
#define S_LOG "log"

struct autolevel_filter {
	obs_source_t *context;
	pthread_mutex_t mutex;
	struct autolevel_params pending;
	bool params_dirty;
	struct autolevel_state state;
	uint64_t last_log_ns;
	bool log;
};

static const char *autolevel_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("AutoLevel");
}

static void autolevel_update(void *data, obs_data_t *settings)
{
	struct autolevel_filter *f = data;
	struct autolevel_params p;
	p.target_lufs = (float)obs_data_get_double(settings, S_TARGET);
	p.max_gain_db = (float)obs_data_get_double(settings, S_MAX_GAIN);
	p.max_cut_db = (float)obs_data_get_double(settings, S_MAX_CUT);
	p.gate_lufs = (float)obs_data_get_double(settings, S_GATE);
	p.attack_ms = (float)obs_data_get_int(settings, S_ATTACK);
	p.release_ms = (float)obs_data_get_int(settings, S_RELEASE);
	p.limiter = obs_data_get_bool(settings, S_LIMITER);
	p.ceiling_db = (float)obs_data_get_double(settings, S_CEILING);
	f->log = obs_data_get_bool(settings, S_LOG);

	pthread_mutex_lock(&f->mutex);
	f->pending = p;
	f->params_dirty = true;
	pthread_mutex_unlock(&f->mutex);
}

static void *autolevel_create(obs_data_t *settings, obs_source_t *context)
{
	struct autolevel_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	pthread_mutex_init(&f->mutex, NULL);
	autolevel_update(f, settings);

	audio_t *audio = obs_get_audio();
	autolevel_init(&f->state, audio_output_get_sample_rate(audio), audio_output_get_channels(audio), &f->pending);
	f->params_dirty = false;
	return f;
}

static void autolevel_destroy(void *data)
{
	struct autolevel_filter *f = data;
	pthread_mutex_destroy(&f->mutex);
	bfree(f);
}

static struct obs_audio_data *autolevel_filter_audio(void *data, struct obs_audio_data *audio)
{
	struct autolevel_filter *f = data;

	if (f->params_dirty) {
		pthread_mutex_lock(&f->mutex);
		autolevel_set_params(&f->state, &f->pending);
		f->params_dirty = false;
		pthread_mutex_unlock(&f->mutex);
	}

	float *planes[AUTOLEVEL_MAX_CH] = {0};
	for (size_t c = 0; c < f->state.channels && c < MAX_AV_PLANES; c++)
		planes[c] = (float *)audio->data[c];
	autolevel_process(&f->state, planes, audio->frames);

	/* optional status line every 5 s so the behaviour can be checked in the log */
	if (f->log && audio->timestamp - f->last_log_ns >= 5000000000ULL) {
		f->last_log_ns = audio->timestamp;
		blog(LOG_INFO, "[myobs Auto Level] '%s': input %.1f LUFS (short-term %.1f), gain %+.1f dB%s",
		     obs_source_get_name(obs_filter_get_parent(f->context)), f->state.last_block_lufs,
		     f->state.shortterm_lufs, f->state.gain_db, f->state.gated ? " (gated)" : "");
	}
	return audio;
}

static obs_properties_t *autolevel_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_float_slider(props, S_TARGET, obs_module_text("AutoLevel.Target"), -36.0, -6.0, 0.5);
	obs_property_float_set_suffix(p, " LUFS");
	p = obs_properties_add_float_slider(props, S_MAX_GAIN, obs_module_text("AutoLevel.MaxGain"), 0.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, " dB");
	p = obs_properties_add_float_slider(props, S_MAX_CUT, obs_module_text("AutoLevel.MaxCut"), 0.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, " dB");
	p = obs_properties_add_float_slider(props, S_GATE, obs_module_text("AutoLevel.Gate"), -80.0, -20.0, 1.0);
	obs_property_float_set_suffix(p, " LUFS");
	obs_property_set_long_description(p, obs_module_text("AutoLevel.Gate.Help"));
	p = obs_properties_add_int_slider(props, S_ATTACK, obs_module_text("AutoLevel.Attack"), 10, 5000, 10);
	obs_property_int_set_suffix(p, " ms");
	p = obs_properties_add_int_slider(props, S_RELEASE, obs_module_text("AutoLevel.Release"), 50, 10000, 50);
	obs_property_int_set_suffix(p, " ms");
	obs_properties_add_bool(props, S_LIMITER, obs_module_text("AutoLevel.Limiter"));
	p = obs_properties_add_float_slider(props, S_CEILING, obs_module_text("AutoLevel.Ceiling"), -12.0, 0.0, 0.1);
	obs_property_float_set_suffix(p, " dBFS");
	obs_properties_add_bool(props, S_LOG, obs_module_text("AutoLevel.Log"));
	return props;
}

static void autolevel_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, S_TARGET, -16.0);
	obs_data_set_default_double(settings, S_MAX_GAIN, 20.0);
	obs_data_set_default_double(settings, S_MAX_CUT, 20.0);
	obs_data_set_default_double(settings, S_GATE, -50.0);
	obs_data_set_default_int(settings, S_ATTACK, 300);
	obs_data_set_default_int(settings, S_RELEASE, 1500);
	obs_data_set_default_bool(settings, S_LIMITER, true);
	obs_data_set_default_double(settings, S_CEILING, -1.0);
}

struct obs_source_info myobs_autolevel_filter = {
	.id = "myobs_autolevel_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = autolevel_get_name,
	.create = autolevel_create,
	.destroy = autolevel_destroy,
	.update = autolevel_update,
	.filter_audio = autolevel_filter_audio,
	.get_properties = autolevel_properties,
	.get_defaults = autolevel_defaults,
};
