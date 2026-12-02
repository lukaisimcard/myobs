/*
 * myobs retro / glitch filters: Glitch, VHS / CRT and Pixelate.
 * All three share retro.effect and are animated with the time from video_tick.
 * React to audio: the beat or level of an audio source boosts the effect (glitch bursts,
 * VHS tracking hits, pixel size jumps).
 */

#include "vfx-common.h"
#include "vfx-audio.h"

enum retro_kind { RETRO_GLITCH, RETRO_VHS, RETRO_PIXELATE };

struct retro_filter {
	obs_source_t *context;
	enum retro_kind kind;
	gs_effect_t *effect;
	float time;
	float seed;
	bool animate;

	/* glitch */
	float strength, rgb_split, block_size, frequency, speed;
	/* vhs */
	float curvature, scanlines, aberration, noise, vignette, jitter, bleed;
	/* pixelate */
	float pixel_size, gap;

	/* audio react */
	struct vfx_audio audio;
	float ar_amount, ar_value;
};

static const char *glitch_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("Glitch");
}

static const char *vhs_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("VHS");
}

static const char *pixelate_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("Pixelate");
}

static float getf(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k);
}

static void retro_update(void *data, obs_data_t *s)
{
	struct retro_filter *f = data;
	f->ar_amount = getf(s, "ar_amount") / 100.0f;
	vfx_audio_update(&f->audio, s);
	switch (f->kind) {
	case RETRO_GLITCH:
		f->strength = getf(s, "strength") / 100.0f;
		f->rgb_split = getf(s, "rgb_split");
		f->block_size = getf(s, "block_size");
		f->frequency = getf(s, "frequency") / 100.0f;
		f->speed = getf(s, "speed");
		f->animate = true;
		break;
	case RETRO_VHS:
		f->curvature = getf(s, "curvature") / 100.0f;
		f->scanlines = getf(s, "scanlines") / 100.0f;
		f->aberration = getf(s, "aberration");
		f->noise = getf(s, "noise") / 100.0f;
		f->vignette = getf(s, "vignette") / 100.0f;
		f->jitter = getf(s, "jitter") / 100.0f;
		f->bleed = getf(s, "bleed") / 100.0f;
		f->animate = true;
		break;
	case RETRO_PIXELATE:
		f->pixel_size = getf(s, "pixel_size");
		f->gap = getf(s, "gap") / 100.0f;
		f->animate = false;
		break;
	}
}

static void retro_destroy(void *data)
{
	struct retro_filter *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void *retro_create(enum retro_kind kind, obs_data_t *settings, obs_source_t *context)
{
	struct retro_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	f->kind = kind;
	f->seed = (float)(rand() % 1000) / 10.0f;
	vfx_audio_init(&f->audio);

	obs_enter_graphics();
	f->effect = vfx_load_effect("retro.effect");
	obs_leave_graphics();

	if (!f->effect) {
		retro_destroy(f);
		return NULL;
	}
	retro_update(f, settings);
	return f;
}

static void *glitch_create(obs_data_t *s, obs_source_t *c)
{
	return retro_create(RETRO_GLITCH, s, c);
}

static void *vhs_create(obs_data_t *s, obs_source_t *c)
{
	return retro_create(RETRO_VHS, s, c);
}

static void *pixelate_create(obs_data_t *s, obs_source_t *c)
{
	return retro_create(RETRO_PIXELATE, s, c);
}

static void retro_tick(void *data, float seconds)
{
	struct retro_filter *f = data;
	vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (f->animate) {
		f->time += seconds;
		if (f->time > 10000.0f) /* keep float precision for the hashes */
			f->time -= 10000.0f;
	}
}

static void set_float(gs_effect_t *e, const char *name, float v)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p)
		gs_effect_set_float(p, v);
}

static void retro_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct retro_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	gs_effect_t *e = f->effect;
	struct vec2 dim;
	vec2_set(&dim, (float)cx, (float)cy);
	gs_effect_set_vec2(gs_effect_get_param_by_name(e, "dim"), &dim);
	set_float(e, "time", f->time);
	set_float(e, "seed", f->seed);

	const char *tech = "Pixelate";
	const float a = f->ar_amount * f->ar_value; /* 0 when audio react is off */
	switch (f->kind) {
	case RETRO_GLITCH:
		tech = "Glitch";
		set_float(e, "strength", fminf(f->strength + a, 1.0f));
		set_float(e, "rgb_split", f->rgb_split * (1.0f + 3.0f * a) + 10.0f * a);
		set_float(e, "block_size", f->block_size);
		set_float(e, "frequency", fminf(f->frequency + a, 1.0f));
		set_float(e, "speed", f->speed);
		break;
	case RETRO_VHS:
		tech = "VHS";
		set_float(e, "curvature", f->curvature);
		set_float(e, "scanlines", f->scanlines);
		set_float(e, "aberration", f->aberration * (1.0f + 3.0f * a) + 4.0f * a);
		set_float(e, "noise", fminf(f->noise + 0.6f * a, 1.0f));
		set_float(e, "vignette", f->vignette);
		set_float(e, "jitter", fminf(f->jitter + a, 1.0f));
		set_float(e, "bleed", f->bleed);
		break;
	case RETRO_PIXELATE:
		set_float(e, "pixel_size", f->pixel_size * (1.0f + 3.0f * a));
		set_float(e, "gap", f->gap);
		break;
	}

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_tech_end(f->context, e, cx, cy, tech);
	gs_blend_state_pop();
}

static obs_property_t *slider(obs_properties_t *props, const char *key, const char *text, double min, double max,
			      double step, const char *suffix)
{
	obs_property_t *p = obs_properties_add_float_slider(props, key, obs_module_text(text), min, max, step);
	if (suffix)
		obs_property_float_set_suffix(p, suffix);
	return p;
}

static void retro_audio_props(obs_properties_t *g)
{
	slider(g, "ar_amount", "AudioReact.Amount", 0.0, 200.0, 1.0, "%");
}

static void retro_audio_defaults(obs_data_t *s)
{
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_amount", 80.0);
}

static obs_properties_t *glitch_props(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	slider(props, "strength", "Glitch.Strength", 0.0, 100.0, 1.0, "%");
	slider(props, "rgb_split", "Glitch.RGBSplit", 0.0, 60.0, 0.5, " px");
	slider(props, "block_size", "Glitch.BlockSize", 2.0, 200.0, 1.0, " px");
	slider(props, "frequency", "Glitch.Frequency", 0.0, 100.0, 1.0, "%");
	slider(props, "speed", "Glitch.Speed", 1.0, 30.0, 0.5, "/s");
	vfx_audio_add_properties(props, retro_audio_props);
	return props;
}

static void glitch_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "strength", 60.0);
	obs_data_set_default_double(s, "rgb_split", 8.0);
	obs_data_set_default_double(s, "block_size", 24.0);
	obs_data_set_default_double(s, "frequency", 25.0);
	obs_data_set_default_double(s, "speed", 8.0);
	retro_audio_defaults(s);
}

static obs_properties_t *vhs_props(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	slider(props, "curvature", "VHS.Curvature", 0.0, 100.0, 1.0, "%");
	slider(props, "scanlines", "VHS.Scanlines", 0.0, 100.0, 1.0, "%");
	slider(props, "aberration", "VHS.Aberration", 0.0, 20.0, 0.1, " px");
	slider(props, "noise", "VHS.Noise", 0.0, 100.0, 1.0, "%");
	slider(props, "vignette", "VHS.Vignette", 0.0, 100.0, 1.0, "%");
	slider(props, "jitter", "VHS.Jitter", 0.0, 100.0, 1.0, "%");
	slider(props, "bleed", "VHS.Bleed", 0.0, 100.0, 1.0, "%");
	vfx_audio_add_properties(props, retro_audio_props);
	return props;
}

static void vhs_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "curvature", 25.0);
	obs_data_set_default_double(s, "scanlines", 50.0);
	obs_data_set_default_double(s, "aberration", 2.5);
	obs_data_set_default_double(s, "noise", 25.0);
	obs_data_set_default_double(s, "vignette", 60.0);
	obs_data_set_default_double(s, "jitter", 40.0);
	obs_data_set_default_double(s, "bleed", 30.0);
	retro_audio_defaults(s);
}

static obs_properties_t *pixelate_props(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	slider(props, "pixel_size", "Pixelate.Size", 1.0, 256.0, 1.0, " px");
	slider(props, "gap", "Pixelate.Gap", 0.0, 50.0, 1.0, "%");
	vfx_audio_add_properties(props, retro_audio_props);
	return props;
}

static void pixelate_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "pixel_size", 16.0);
	obs_data_set_default_double(s, "gap", 0.0);
	retro_audio_defaults(s);
}

struct obs_source_info myobs_glitch_filter = {
	.id = "myobs_glitch_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_DEPRECATED, /* replaced by Retro Effects */
	.get_name = glitch_name,
	.create = glitch_create,
	.destroy = retro_destroy,
	.update = retro_update,
	.video_tick = retro_tick,
	.video_render = retro_render,
	.get_properties = glitch_props,
	.get_defaults = glitch_defaults,
};

struct obs_source_info myobs_vhs_filter = {
	.id = "myobs_vhs_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_DEPRECATED, /* replaced by Retro Effects */
	.get_name = vhs_name,
	.create = vhs_create,
	.destroy = retro_destroy,
	.update = retro_update,
	.video_tick = retro_tick,
	.video_render = retro_render,
	.get_properties = vhs_props,
	.get_defaults = vhs_defaults,
};

struct obs_source_info myobs_pixelate_filter = {
	.id = "myobs_pixelate_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_DEPRECATED, /* replaced by Retro Effects */
	.get_name = pixelate_name,
	.create = pixelate_create,
	.destroy = retro_destroy,
	.update = retro_update,
	.video_tick = retro_tick,
	.video_render = retro_render,
	.get_properties = pixelate_props,
	.get_defaults = pixelate_defaults,
};
