/*
 * myobs Webcam Enhance filter
 *
 * One filter that makes a cheap webcam look better:
 *   - denoise (the Webcam Denoise engine: motion adaptive temporal + light spatial, auto noise level)
 *   - low light boost (exposure and shadow lift)
 *   - skin smoothing (edge preserving, optionally skin tones only)
 *   - sharpening
 * with presets (Natural, Low light, Beauty, Crisp) that fill in the sliders.
 *
 * The denoiser (denoise-video-filter.c) renders the source into its history once per frame; the
 * Enhance pass then draws that frame (YCoCg) with the grading, smoothing and sharpening.
 */

#include "myobs-common.h"
#include "denoise-core.h"

#define S_PRESET "preset"
#define S_APPLIED "applied_preset"
#define S_DENOISE "denoise"
#define S_MOTION "motion_sensitivity"
#define S_EXPOSURE "exposure"
#define S_SHADOWS "shadows"
#define S_SMOOTHING "smoothing"
#define S_SMOOTH_RADIUS "smooth_radius"
#define S_SKIN_ONLY "skin_only"
#define S_SHARPEN "sharpen"

struct enhance_preset {
	const char *id;
	double denoise, exposure, shadows, smoothing, sharpen;
};

static const struct enhance_preset presets[] = {
	{"natural", 50.0, 0.0, 15.0, 25.0, 30.0},  {"low_light", 75.0, 0.6, 45.0, 30.0, 15.0},
	{"beauty", 50.0, 0.1, 20.0, 70.0, 20.0},   {"crisp", 30.0, 0.0, 10.0, 0.0, 70.0},
	{"off", 0.0, 0.0, 0.0, 0.0, 0.0},
};

struct enhance_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_texel, *p_ycocg_in, *p_exposure, *p_shadows, *p_smoothing, *p_radius, *p_skin_only,
		*p_sharpen;

	struct myobs_denoise *dn;
	bool denoise;

	float exposure, shadows, smoothing, radius, sharpen;
	bool skin_only;
};

static const char *enhance_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Enhance");
}

static void enhance_update(void *data, obs_data_t *settings)
{
	struct enhance_filter *f = data;
	const float denoise = (float)obs_data_get_double(settings, S_DENOISE);
	struct myobs_denoise_params p = {
		.temporal = denoise,
		.spatial = denoise * 0.4f,
		.chroma = denoise,
		.detail = 0.0f, /* Enhance has its own sharpening */
		.motion = (float)obs_data_get_double(settings, S_MOTION),
		.auto_noise = true,
		.noise_level = 8.0f,
	};
	if (f->dn)
		myobs_denoise_set(f->dn, &p);
	f->denoise = denoise > 0.0f;
	f->exposure = powf(2.0f, (float)obs_data_get_double(settings, S_EXPOSURE));
	f->shadows = (float)obs_data_get_double(settings, S_SHADOWS) / 100.0f;
	f->smoothing = (float)obs_data_get_double(settings, S_SMOOTHING) / 100.0f;
	f->radius = (float)obs_data_get_double(settings, S_SMOOTH_RADIUS);
	f->skin_only = obs_data_get_bool(settings, S_SKIN_ONLY);
	f->sharpen = (float)obs_data_get_double(settings, S_SHARPEN) / 100.0f;
}

static void enhance_destroy(void *data)
{
	struct enhance_filter *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	myobs_denoise_destroy(f->dn);
	obs_leave_graphics();
	bfree(f);
}

static void *enhance_create(obs_data_t *settings, obs_source_t *context)
{
	struct enhance_filter *f = bzalloc(sizeof(*f));
	f->context = context;

	obs_enter_graphics();
	f->effect = myobs_load_effect("enhance.effect");
	if (f->effect) {
		gs_effect_t *e = f->effect;
		f->p_image = gs_effect_get_param_by_name(e, "image");
		f->p_texel = gs_effect_get_param_by_name(e, "texel");
		f->p_ycocg_in = gs_effect_get_param_by_name(e, "ycocg_in");
		f->p_exposure = gs_effect_get_param_by_name(e, "exposure");
		f->p_shadows = gs_effect_get_param_by_name(e, "shadows");
		f->p_smoothing = gs_effect_get_param_by_name(e, "smoothing");
		f->p_radius = gs_effect_get_param_by_name(e, "smooth_radius");
		f->p_skin_only = gs_effect_get_param_by_name(e, "skin_only");
		f->p_sharpen = gs_effect_get_param_by_name(e, "sharpen");
	}
	f->dn = myobs_denoise_create("myobs Webcam Enhance");
	obs_leave_graphics();

	if (!f->effect || !f->dn) {
		enhance_destroy(f);
		return NULL;
	}

	enhance_update(f, settings);
	return f;
}

static void set_enhance_params(struct enhance_filter *f, uint32_t cx, uint32_t cy, bool ycocg)
{
	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)cx, 1.0f / (float)cy);
	gs_effect_set_vec2(f->p_texel, &texel);
	gs_effect_set_float(f->p_ycocg_in, ycocg ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_exposure, f->exposure);
	gs_effect_set_float(f->p_shadows, f->shadows);
	gs_effect_set_float(f->p_smoothing, f->smoothing);
	gs_effect_set_float(f->p_radius, f->radius);
	gs_effect_set_float(f->p_skin_only, f->skin_only ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_sharpen, f->sharpen);
}

static void enhance_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct enhance_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || myobs_source_is_hdr(f->context)) {
		myobs_denoise_reset(f->dn);
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!f->denoise) {
		/* history is not updated: do not blend with a stale frame when turned on again */
		myobs_denoise_reset(f->dn);
		/* all off: the Enhance pass is an identity */
		if (f->smoothing <= 0.0f && f->sharpen <= 0.0f && f->shadows <= 0.0f && f->exposure == 1.0f) {
			obs_source_skip_video_filter(f->context);
			return;
		}
		/* no denoise: enhance the source directly */
		if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
			return;
		set_enhance_params(f, cx, cy, false);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_process_filter_tech_end(f->context, f->effect, cx, cy, "Enhance");
		gs_blend_state_pop();
		return;
	}

	if (!myobs_denoise_process(f->dn, f->context, cx, cy))
		return;
	gs_texture_t *tex = myobs_denoise_texture(f->dn);
	if (!tex)
		return;

	gs_effect_set_texture(f->p_image, tex);
	set_enhance_params(f, cx, cy, true);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "Enhance"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
	gs_effect_set_texture(f->p_image, NULL);
}

/* async sources: tells the denoiser a new frame arrived (repeated frames are not blended again) */
static struct obs_source_frame *enhance_filter_video(void *data, struct obs_source_frame *frame)
{
	struct enhance_filter *f = data;
	myobs_denoise_new_frame(f->dn);
	return frame;
}

static void enhance_hide(void *data)
{
	struct enhance_filter *f = data;
	obs_enter_graphics();
	myobs_denoise_release(f->dn);
	obs_leave_graphics();
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	const char *preset = obs_data_get_string(settings, S_PRESET);
	const char *applied = obs_data_get_string(settings, S_APPLIED);

	/* also called when the dialog opens: only apply when the choice changed */
	if (strcmp(preset, applied) == 0)
		return false;

	for (size_t i = 0; i < OBS_COUNTOF(presets); i++) {
		if (strcmp(presets[i].id, preset) != 0)
			continue;
		obs_data_set_double(settings, S_DENOISE, presets[i].denoise);
		obs_data_set_double(settings, S_EXPOSURE, presets[i].exposure);
		obs_data_set_double(settings, S_SHADOWS, presets[i].shadows);
		obs_data_set_double(settings, S_SMOOTHING, presets[i].smoothing);
		obs_data_set_double(settings, S_SHARPEN, presets[i].sharpen);
	}
	obs_data_set_string(settings, S_APPLIED, preset);
	return true;
}

static obs_properties_t *enhance_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	char key[64];

	p = obs_properties_add_list(props, S_PRESET, obs_module_text("Enhance.Preset"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Enhance.Preset.custom"), "custom");
	for (size_t i = 0; i < OBS_COUNTOF(presets); i++) {
		snprintf(key, sizeof(key), "Enhance.Preset.%s", presets[i].id);
		obs_property_list_add_string(p, obs_module_text(key), presets[i].id);
	}
	obs_property_set_long_description(p, obs_module_text("Enhance.Preset.Help"));
	obs_property_set_modified_callback(p, preset_modified);

	p = obs_properties_add_float_slider(props, S_DENOISE, obs_module_text("Enhance.Denoise"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_MOTION, obs_module_text("Enhance.Motion"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_EXPOSURE, obs_module_text("Enhance.Exposure"), -1.0, 2.0, 0.05);
	obs_property_float_set_suffix(p, " EV");
	p = obs_properties_add_float_slider(props, S_SHADOWS, obs_module_text("Enhance.Shadows"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_SMOOTHING, obs_module_text("Enhance.Smoothing"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_float_slider(props, S_SMOOTH_RADIUS, obs_module_text("Enhance.SmoothRadius"), 0.5, 4.0,
					0.1);
	obs_properties_add_bool(props, S_SKIN_ONLY, obs_module_text("Enhance.SkinOnly"));
	p = obs_properties_add_float_slider(props, S_SHARPEN, obs_module_text("Enhance.Sharpen"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	return props;
}

static void enhance_defaults(obs_data_t *settings)
{
	const struct enhance_preset *d = &presets[0];
	obs_data_set_default_string(settings, S_PRESET, d->id);
	obs_data_set_default_string(settings, S_APPLIED, d->id);
	obs_data_set_default_double(settings, S_DENOISE, d->denoise);
	obs_data_set_default_double(settings, S_MOTION, 50.0);
	obs_data_set_default_double(settings, S_EXPOSURE, d->exposure);
	obs_data_set_default_double(settings, S_SHADOWS, d->shadows);
	obs_data_set_default_double(settings, S_SMOOTHING, d->smoothing);
	obs_data_set_default_double(settings, S_SMOOTH_RADIUS, 1.5);
	obs_data_set_default_bool(settings, S_SKIN_ONLY, true);
	obs_data_set_default_double(settings, S_SHARPEN, d->sharpen);
}

struct obs_source_info myobs_enhance_filter = {
	.id = "myobs_enhance_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = enhance_get_name,
	.create = enhance_create,
	.destroy = enhance_destroy,
	.update = enhance_update,
	.video_render = enhance_render,
	.filter_video = enhance_filter_video,
	.hide = enhance_hide,
	.get_properties = enhance_properties,
	.get_defaults = enhance_defaults,
};
