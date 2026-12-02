/*
 * myobs Upscale filter
 *
 * Upscales any source or scene (filters can be added to scenes too) to a
 * larger resolution on the GPU:
 *   pass 1: Edge adaptive (FSR 1 EASU style), Nearest, Bilinear,
 *           Bicubic (Catmull-Rom) or Lanczos-3 resampling,
 *           with optional anti-ringing
 *   pass 2: optional contrast adaptive sharpening at the output resolution
 *
 * The filter changes the source size, so the upscaled source really has more
 * pixels (e.g. a 720p webcam becomes a 1440p source) instead of being
 * stretched by the scene transform.
 */

#include <obs-module.h>
#include <graphics/vec2.h>
#include <util/platform.h>
#include "myobs-common.h"

#define S_MODE "mode"
#define S_FACTOR "factor"
#define S_WIDTH "width"
#define S_HEIGHT "height"
#define S_KEEP_ASPECT "keep_aspect"
#define S_ALGORITHM "algorithm"
#define S_ANTI_RING "anti_ring"
#define S_SHARPNESS "sharpness"

#define MODE_FACTOR "factor"
#define MODE_CANVAS "canvas"
#define MODE_CUSTOM "custom"

#define ALGO_NEAREST "nearest"
#define ALGO_BILINEAR "bilinear"
#define ALGO_BICUBIC "bicubic"
#define ALGO_LANCZOS "lanczos"
#define ALGO_EDGE "edge"

#define MAX_SIZE 8192

struct upscale_filter {
	obs_source_t *context;

	gs_effect_t *effect;
	gs_eparam_t *p_base_dimension;
	gs_eparam_t *p_base_dimension_i;
	gs_eparam_t *p_anti_ring;
	gs_eparam_t *p_out_texel;
	gs_eparam_t *p_sharpness;
	gs_eparam_t *p_image;

	gs_texrender_t *texrender;

	/* settings */
	char mode[16];
	double factor;
	int custom_cx, custom_cy;
	bool keep_aspect;
	const char *technique;
	float anti_ring;
	float sharpness;

	/* per tick */
	uint32_t cx_in, cy_in;
	uint32_t cx_out, cy_out;
	bool valid;
};

static const char *upscale_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Upscale");
}

static void upscale_update(void *data, obs_data_t *settings)
{
	struct upscale_filter *f = data;

	snprintf(f->mode, sizeof(f->mode), "%s", obs_data_get_string(settings, S_MODE));
	f->factor = obs_data_get_double(settings, S_FACTOR);
	f->custom_cx = (int)obs_data_get_int(settings, S_WIDTH);
	f->custom_cy = (int)obs_data_get_int(settings, S_HEIGHT);
	f->keep_aspect = obs_data_get_bool(settings, S_KEEP_ASPECT);
	f->anti_ring = (float)obs_data_get_double(settings, S_ANTI_RING);
	f->sharpness = (float)obs_data_get_double(settings, S_SHARPNESS);

	const char *algo = obs_data_get_string(settings, S_ALGORITHM);
	if (strcmp(algo, ALGO_NEAREST) == 0)
		f->technique = "Nearest";
	else if (strcmp(algo, ALGO_BILINEAR) == 0)
		f->technique = "Bilinear";
	else if (strcmp(algo, ALGO_BICUBIC) == 0)
		f->technique = "Bicubic";
	else if (strcmp(algo, ALGO_EDGE) == 0)
		f->technique = "Edge";
	else
		f->technique = "Lanczos";
}

static void upscale_destroy(void *data)
{
	struct upscale_filter *f = data;

	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->texrender);
	obs_leave_graphics();

	bfree(f);
}

static void *upscale_create(obs_data_t *settings, obs_source_t *context)
{
	struct upscale_filter *f = bzalloc(sizeof(*f));
	char *path = obs_module_file("upscale.effect");

	f->context = context;

	obs_enter_graphics();
	f->effect = gs_effect_create_from_file(path, NULL);
	if (f->effect) {
		f->p_image = gs_effect_get_param_by_name(f->effect, "image");
		f->p_base_dimension = gs_effect_get_param_by_name(f->effect, "base_dimension");
		f->p_base_dimension_i = gs_effect_get_param_by_name(f->effect, "base_dimension_i");
		f->p_anti_ring = gs_effect_get_param_by_name(f->effect, "anti_ring");
		f->p_out_texel = gs_effect_get_param_by_name(f->effect, "out_texel");
		f->p_sharpness = gs_effect_get_param_by_name(f->effect, "sharpness");
	}
	f->texrender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	bfree(path);

	if (!f->effect) {
		blog(LOG_ERROR, "[myobs-upscale] could not load upscale.effect");
		upscale_destroy(f);
		return NULL;
	}

	upscale_update(f, settings);
	return f;
}

static uint32_t clamp_size(double v)
{
	if (v < 1.0)
		return 1;
	if (v > MAX_SIZE)
		return MAX_SIZE;
	return (uint32_t)(v + 0.5);
}

static void upscale_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(seconds);
	struct upscale_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);

	f->valid = false;
	if (!target)
		return;

	f->cx_in = obs_source_get_base_width(target);
	f->cy_in = obs_source_get_base_height(target);
	if (!f->cx_in || !f->cy_in)
		return;

	double out_w, out_h;

	if (strcmp(f->mode, MODE_CANVAS) == 0 || strcmp(f->mode, MODE_CUSTOM) == 0) {
		double box_w, box_h;
		if (strcmp(f->mode, MODE_CANVAS) == 0) {
			struct obs_video_info ovi;
			obs_get_video_info(&ovi);
			box_w = ovi.base_width;
			box_h = ovi.base_height;
		} else {
			box_w = f->custom_cx;
			box_h = f->custom_cy;
		}

		if (f->keep_aspect) {
			double s = fmin(box_w / f->cx_in, box_h / f->cy_in);
			out_w = f->cx_in * s;
			out_h = f->cy_in * s;
		} else {
			out_w = box_w;
			out_h = box_h;
		}
	} else {
		out_w = f->cx_in * f->factor;
		out_h = f->cy_in * f->factor;
	}

	f->cx_out = clamp_size(out_w);
	f->cy_out = clamp_size(out_h);
	f->valid = true;
}

static void set_pass1_params(struct upscale_filter *f)
{
	struct vec2 dim, dim_i;
	vec2_set(&dim, (float)f->cx_in, (float)f->cy_in);
	vec2_set(&dim_i, 1.0f / (float)f->cx_in, 1.0f / (float)f->cy_in);
	gs_effect_set_vec2(f->p_base_dimension, &dim);
	gs_effect_set_vec2(f->p_base_dimension_i, &dim_i);
	gs_effect_set_float(f->p_anti_ring, f->anti_ring);
}

static void upscale_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct upscale_filter *f = data;

	if (!f->valid) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	const bool sharpen = f->sharpness > 0.001f;

	if (!sharpen) {
		set_pass1_params(f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_process_filter_tech_end(f->context, f->effect, f->cx_out, f->cy_out, f->technique);
		gs_blend_state_pop();
		return;
	}

	/* Pass 1: resample into an intermediate texture at the output size */
	gs_texrender_reset(f->texrender);
	if (gs_texrender_begin(f->texrender, f->cx_out, f->cy_out)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)f->cx_out, 0.0f, (float)f->cy_out, -100.0f, 100.0f);

		set_pass1_params(f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		obs_source_process_filter_tech_end(f->context, f->effect, f->cx_out, f->cy_out, f->technique);
		gs_blend_state_pop();

		gs_texrender_end(f->texrender);
	} else {
		/* filter_begin was called, so the frame must still be ended */
		obs_source_process_filter_tech_end(f->context, f->effect, f->cx_out, f->cy_out, f->technique);
		return;
	}

	/* Pass 2: contrast adaptive sharpen */
	gs_texture_t *tex = gs_texrender_get_texture(f->texrender);
	if (!tex)
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)f->cx_out, 1.0f / (float)f->cy_out);
	gs_effect_set_texture(f->p_image, tex);
	gs_effect_set_vec2(f->p_out_texel, &texel);
	gs_effect_set_float(f->p_sharpness, f->sharpness);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "Sharpen"))
		gs_draw_sprite(tex, 0, f->cx_out, f->cy_out);
	gs_blend_state_pop();
}

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const char *mode = obs_data_get_string(settings, S_MODE);
	const bool is_factor = strcmp(mode, MODE_FACTOR) == 0;
	const bool is_custom = strcmp(mode, MODE_CUSTOM) == 0;

	obs_property_set_visible(obs_properties_get(props, S_FACTOR), is_factor);
	obs_property_set_visible(obs_properties_get(props, S_WIDTH), is_custom);
	obs_property_set_visible(obs_properties_get(props, S_HEIGHT), is_custom);
	obs_property_set_visible(obs_properties_get(props, S_KEEP_ASPECT), !is_factor);
	return true;
}

static bool algorithm_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const char *algo = obs_data_get_string(settings, S_ALGORITHM);
	const bool has_ring = strcmp(algo, ALGO_BICUBIC) == 0 || strcmp(algo, ALGO_LANCZOS) == 0 ||
			      strcmp(algo, ALGO_EDGE) == 0;
	obs_property_set_visible(obs_properties_get(props, S_ANTI_RING), has_ring);
	return true;
}

static obs_properties_t *upscale_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_MODE, obs_module_text("Upscale.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Upscale.Mode.Factor"), MODE_FACTOR);
	obs_property_list_add_string(p, obs_module_text("Upscale.Mode.Canvas"), MODE_CANVAS);
	obs_property_list_add_string(p, obs_module_text("Upscale.Mode.Custom"), MODE_CUSTOM);
	obs_property_set_modified_callback(p, mode_modified);

	p = obs_properties_add_float_slider(props, S_FACTOR, obs_module_text("Upscale.Factor"), 1.0, 4.0, 0.25);
	obs_property_float_set_suffix(p, "x");

	obs_properties_add_int(props, S_WIDTH, obs_module_text("Upscale.Width"), 16, MAX_SIZE, 1);
	obs_properties_add_int(props, S_HEIGHT, obs_module_text("Upscale.Height"), 16, MAX_SIZE, 1);
	obs_properties_add_bool(props, S_KEEP_ASPECT, obs_module_text("Upscale.KeepAspect"));

	p = obs_properties_add_list(props, S_ALGORITHM, obs_module_text("Upscale.Algorithm"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Upscale.Algorithm.Edge"), ALGO_EDGE);
	obs_property_list_add_string(p, obs_module_text("Upscale.Algorithm.Lanczos"), ALGO_LANCZOS);
	obs_property_list_add_string(p, obs_module_text("Upscale.Algorithm.Bicubic"), ALGO_BICUBIC);
	obs_property_list_add_string(p, obs_module_text("Upscale.Algorithm.Bilinear"), ALGO_BILINEAR);
	obs_property_list_add_string(p, obs_module_text("Upscale.Algorithm.Nearest"), ALGO_NEAREST);
	obs_property_set_modified_callback(p, algorithm_modified);

	obs_properties_add_float_slider(props, S_ANTI_RING, obs_module_text("Upscale.AntiRing"), 0.0, 1.0, 0.05);
	obs_properties_add_float_slider(props, S_SHARPNESS, obs_module_text("Upscale.Sharpness"), 0.0, 1.0, 0.05);

	return props;
}

static void upscale_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, S_MODE, MODE_FACTOR);
	obs_data_set_default_double(settings, S_FACTOR, 2.0);
	obs_data_set_default_int(settings, S_WIDTH, 2560);
	obs_data_set_default_int(settings, S_HEIGHT, 1440);
	obs_data_set_default_bool(settings, S_KEEP_ASPECT, true);
	obs_data_set_default_string(settings, S_ALGORITHM, ALGO_LANCZOS);
	obs_data_set_default_double(settings, S_ANTI_RING, 0.8);
	obs_data_set_default_double(settings, S_SHARPNESS, 0.4);
}

static uint32_t upscale_width(void *data)
{
	struct upscale_filter *f = data;
	return f->valid ? f->cx_out : 0;
}

static uint32_t upscale_height(void *data)
{
	struct upscale_filter *f = data;
	return f->valid ? f->cy_out : 0;
}

static void upscale_hide(void *data)
{
	struct upscale_filter *f = data;
	obs_enter_graphics();
	myobs_texrender_release(&f->texrender, GS_RGBA);
	obs_leave_graphics();
}

struct obs_source_info myobs_upscale_filter = {
	.id = "myobs_upscale_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = upscale_get_name,
	.create = upscale_create,
	.destroy = upscale_destroy,
	.update = upscale_update,
	.video_tick = upscale_tick,
	.video_render = upscale_render,
	.hide = upscale_hide,
	.get_properties = upscale_properties,
	.get_defaults = upscale_defaults,
	.get_width = upscale_width,
	.get_height = upscale_height,
};
