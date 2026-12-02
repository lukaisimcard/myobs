/*
 * myobs Blur pack filter
 *
 * One filter, five blurs:
 *   Gaussian   fast separable gaussian (linear-sampled tap pairs)
 *   Tilt-shift sharp band (any angle) with blur growing above and below it
 *   Zoom       radial blur away from a center point
 *   Spin       rotational blur around a center point
 *   Region     rectangle / ellipse with feathered edge; blur inside (hide
 *              something) or outside (background-style blur around a subject)
 */

#include <math.h>
#include "myobs-common.h"

#define S_MODE "mode"
#define S_RADIUS "radius"
#define S_FOCUS_POS "focus_pos"
#define S_FOCUS_WIDTH "focus_width"
#define S_FOCUS_FALL "focus_falloff"
#define S_ANGLE "angle"
#define S_CENTER_X "center_x"
#define S_CENTER_Y "center_y"
#define S_ZOOM "zoom_amount"
#define S_SPIN "spin_angle"
#define S_INNER "inner"
#define S_REGION_SHAPE "region_shape"
#define S_REGION_W "region_width"
#define S_REGION_H "region_height"
#define S_FEATHER "feather"
#define S_INVERT "invert"
#define S_SHOW_MASK "show_mask"

enum blur_mode { MODE_GAUSSIAN = 0, MODE_TILT = 1, MODE_ZOOM = 2, MODE_SPIN = 3, MODE_REGION = 4 };

#define MAX_RADIUS 128.0

struct blur_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_texel, *p_size, *p_dir, *p_radius, *p_pairs, *p_mode;
	gs_eparam_t *p_focus_pos, *p_focus_width, *p_focus_fall, *p_band_normal;
	gs_eparam_t *p_center, *p_amount, *p_inner, *p_region_half, *p_region_shape, *p_feather, *p_invert,
		*p_show_mask;
	gs_texrender_t *texrender;

	int mode;
	float radius;
	float focus_pos, focus_width, focus_fall, angle;
	float center_x, center_y, zoom, spin, inner;
	int region_shape;
	float region_w, region_h, feather;
	bool invert, show_mask;
};

static const char *blur_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Blur");
}

static void blur_update(void *data, obs_data_t *settings)
{
	struct blur_filter *f = data;
	f->mode = (int)obs_data_get_int(settings, S_MODE);
	f->radius = (float)obs_data_get_double(settings, S_RADIUS);
	f->focus_pos = (float)obs_data_get_double(settings, S_FOCUS_POS) / 100.0f;
	f->focus_width = (float)obs_data_get_double(settings, S_FOCUS_WIDTH) / 100.0f;
	f->focus_fall = (float)obs_data_get_double(settings, S_FOCUS_FALL) / 100.0f;
	f->angle = (float)obs_data_get_double(settings, S_ANGLE);
	f->center_x = (float)obs_data_get_double(settings, S_CENTER_X) / 100.0f;
	f->center_y = (float)obs_data_get_double(settings, S_CENTER_Y) / 100.0f;
	f->zoom = (float)obs_data_get_double(settings, S_ZOOM) / 100.0f;
	f->spin = (float)obs_data_get_double(settings, S_SPIN);
	f->inner = (float)obs_data_get_double(settings, S_INNER) / 100.0f;
	f->region_shape = (int)obs_data_get_int(settings, S_REGION_SHAPE);
	f->region_w = (float)obs_data_get_double(settings, S_REGION_W) / 100.0f;
	f->region_h = (float)obs_data_get_double(settings, S_REGION_H) / 100.0f;
	f->feather = (float)obs_data_get_double(settings, S_FEATHER);
	f->invert = obs_data_get_bool(settings, S_INVERT);
	f->show_mask = obs_data_get_bool(settings, S_SHOW_MASK);
}

static void blur_destroy(void *data)
{
	struct blur_filter *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->texrender);
	obs_leave_graphics();
	bfree(f);
}

static void *blur_create(obs_data_t *settings, obs_source_t *context)
{
	struct blur_filter *f = bzalloc(sizeof(*f));
	f->context = context;

	obs_enter_graphics();
	f->effect = myobs_load_effect("blur.effect");
	if (f->effect) {
#define P(name) gs_effect_get_param_by_name(f->effect, name)
		f->p_image = P("image");
		f->p_texel = P("texel");
		f->p_size = P("size");
		f->p_dir = P("dir");
		f->p_radius = P("radius");
		f->p_pairs = P("pairs");
		f->p_mode = P("mode");
		f->p_focus_pos = P("focus_pos");
		f->p_focus_width = P("focus_width");
		f->p_focus_fall = P("focus_fall");
		f->p_band_normal = P("band_normal");
		f->p_center = P("center");
		f->p_amount = P("amount");
		f->p_inner = P("inner");
		f->p_region_half = P("region_half");
		f->p_region_shape = P("region_shape");
		f->p_feather = P("feather");
		f->p_invert = P("invert");
		f->p_show_mask = P("show_mask");
#undef P
	}
	f->texrender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	if (!f->effect) {
		blur_destroy(f);
		return NULL;
	}
	blur_update(f, settings);
	return f;
}

static void set_params(struct blur_filter *f, uint32_t cx, uint32_t cy, bool vertical)
{
	struct vec2 v;
	vec2_set(&v, 1.0f / (float)cx, 1.0f / (float)cy);
	gs_effect_set_vec2(f->p_texel, &v);
	vec2_set(&v, (float)cx, (float)cy);
	gs_effect_set_vec2(f->p_size, &v);
	vec2_set(&v, vertical ? 0.0f : 1.0f, vertical ? 1.0f : 0.0f);
	gs_effect_set_vec2(f->p_dir, &v);

	gs_effect_set_float(f->p_radius, f->radius);
	gs_effect_set_int(f->p_pairs, (int)ceilf(f->radius * 0.5f) + 1);
	gs_effect_set_int(f->p_mode, f->mode);

	gs_effect_set_float(f->p_focus_pos, f->focus_pos);
	gs_effect_set_float(f->p_focus_width, f->focus_width);
	gs_effect_set_float(f->p_focus_fall, f->focus_fall);
	const float a = f->angle * (float)M_PI / 180.0f;
	vec2_set(&v, -sinf(a), cosf(a));
	gs_effect_set_vec2(f->p_band_normal, &v);

	vec2_set(&v, f->center_x, f->center_y);
	gs_effect_set_vec2(f->p_center, &v);
	gs_effect_set_float(f->p_amount, f->mode == MODE_SPIN ? f->spin * (float)M_PI / 180.0f : f->zoom);
	gs_effect_set_float(f->p_inner, f->inner);
	vec2_set(&v, f->region_w * 0.5f * (float)cx, f->region_h * 0.5f * (float)cy);
	gs_effect_set_vec2(f->p_region_half, &v);
	gs_effect_set_int(f->p_region_shape, f->region_shape);
	gs_effect_set_float(f->p_feather, f->feather);
	gs_effect_set_float(f->p_invert, f->invert ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_show_mask, f->show_mask && (f->mode == MODE_TILT || f->mode == MODE_REGION) ? 1.0f : 0.0f);
}

static void blur_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct blur_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	const bool radial = f->mode == MODE_ZOOM || f->mode == MODE_SPIN;
	const bool nothing = radial ? (f->mode == MODE_ZOOM ? f->zoom <= 0.0f : fabsf(f->spin) <= 0.0f)
				    : (f->radius < 0.5f && !f->show_mask);
	if (!cx || !cy || nothing || myobs_source_is_hdr(f->context)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	if (radial) {
		set_params(f, cx, cy, false);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_process_filter_tech_end(f->context, f->effect, cx, cy, "Radial");
		gs_blend_state_pop();
		return;
	}

	/* horizontal pass into the texrender */
	gs_texrender_reset(f->texrender);
	if (!gs_texrender_begin(f->texrender, cx, cy)) {
		obs_source_process_filter_tech_end(f->context, f->effect, cx, cy, "Blur");
		return;
	}
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	set_params(f, cx, cy, false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	obs_source_process_filter_tech_end(f->context, f->effect, cx, cy, "Blur");
	gs_blend_state_pop();
	gs_texrender_end(f->texrender);

	/* vertical pass to the output */
	gs_texture_t *tex = gs_texrender_get_texture(f->texrender);
	if (!tex)
		return;
	set_params(f, cx, cy, true);
	gs_effect_set_texture(f->p_image, tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "BlurFinal"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
}

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const int mode = (int)obs_data_get_int(settings, S_MODE);
	const bool tilt = mode == MODE_TILT, region = mode == MODE_REGION;
	const bool radial = mode == MODE_ZOOM || mode == MODE_SPIN;

#define VIS(name, cond) obs_property_set_visible(obs_properties_get(props, name), cond)
	VIS(S_RADIUS, !radial);
	VIS(S_FOCUS_POS, tilt);
	VIS(S_FOCUS_WIDTH, tilt);
	VIS(S_FOCUS_FALL, tilt);
	VIS(S_ANGLE, tilt);
	VIS(S_CENTER_X, radial || region);
	VIS(S_CENTER_Y, radial || region);
	VIS(S_ZOOM, mode == MODE_ZOOM);
	VIS(S_SPIN, mode == MODE_SPIN);
	VIS(S_INNER, radial);
	VIS(S_REGION_SHAPE, region);
	VIS(S_REGION_W, region);
	VIS(S_REGION_H, region);
	VIS(S_FEATHER, region);
	VIS(S_INVERT, region);
	VIS(S_SHOW_MASK, tilt || region);
#undef VIS
	return true;
}

static obs_properties_t *blur_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_MODE, obs_module_text("Blur.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Blur.Mode.Gaussian"), MODE_GAUSSIAN);
	obs_property_list_add_int(p, obs_module_text("Blur.Mode.Tilt"), MODE_TILT);
	obs_property_list_add_int(p, obs_module_text("Blur.Mode.Zoom"), MODE_ZOOM);
	obs_property_list_add_int(p, obs_module_text("Blur.Mode.Spin"), MODE_SPIN);
	obs_property_list_add_int(p, obs_module_text("Blur.Mode.Region"), MODE_REGION);
	obs_property_set_modified_callback(p, mode_modified);

	p = obs_properties_add_float_slider(props, S_RADIUS, obs_module_text("Blur.Radius"), 0.0, MAX_RADIUS, 0.5);
	obs_property_float_set_suffix(p, " px");

	p = obs_properties_add_float_slider(props, S_FOCUS_POS, obs_module_text("Blur.FocusPos"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_FOCUS_WIDTH, obs_module_text("Blur.FocusWidth"), 0.0, 100.0,
					    0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_FOCUS_FALL, obs_module_text("Blur.FocusFalloff"), 1.0, 100.0,
					    0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_ANGLE, obs_module_text("Blur.Angle"), -90.0, 90.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0");

	p = obs_properties_add_float_slider(props, S_CENTER_X, obs_module_text("Blur.CenterX"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_CENTER_Y, obs_module_text("Blur.CenterY"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_ZOOM, obs_module_text("Blur.ZoomAmount"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_SPIN, obs_module_text("Blur.SpinAngle"), 0.0, 90.0, 0.5);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(props, S_INNER, obs_module_text("Blur.Inner"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_list(props, S_REGION_SHAPE, obs_module_text("Blur.RegionShape"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Blur.RegionShape.Rect"), 0);
	obs_property_list_add_int(p, obs_module_text("Blur.RegionShape.Ellipse"), 1);
	p = obs_properties_add_float_slider(props, S_REGION_W, obs_module_text("Blur.RegionWidth"), 1.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_REGION_H, obs_module_text("Blur.RegionHeight"), 1.0, 100.0,
					    0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_FEATHER, obs_module_text("Blur.Feather"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_bool(props, S_INVERT, obs_module_text("Blur.Invert"));
	obs_properties_add_bool(props, S_SHOW_MASK, obs_module_text("Blur.ShowMask"));
	return props;
}

static void blur_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_MODE, MODE_GAUSSIAN);
	obs_data_set_default_double(settings, S_RADIUS, 16.0);
	obs_data_set_default_double(settings, S_FOCUS_POS, 55.0);
	obs_data_set_default_double(settings, S_FOCUS_WIDTH, 20.0);
	obs_data_set_default_double(settings, S_FOCUS_FALL, 25.0);
	obs_data_set_default_double(settings, S_ANGLE, 0.0);
	obs_data_set_default_double(settings, S_CENTER_X, 50.0);
	obs_data_set_default_double(settings, S_CENTER_Y, 50.0);
	obs_data_set_default_double(settings, S_ZOOM, 25.0);
	obs_data_set_default_double(settings, S_SPIN, 15.0);
	obs_data_set_default_double(settings, S_INNER, 10.0);
	obs_data_set_default_int(settings, S_REGION_SHAPE, 1);
	obs_data_set_default_double(settings, S_REGION_W, 40.0);
	obs_data_set_default_double(settings, S_REGION_H, 60.0);
	obs_data_set_default_double(settings, S_FEATHER, 40.0);
	obs_data_set_default_bool(settings, S_INVERT, false);
	obs_data_set_default_bool(settings, S_SHOW_MASK, false);
}

static void blur_hide(void *data)
{
	struct blur_filter *f = data;
	obs_enter_graphics();
	myobs_texrender_release(&f->texrender, GS_RGBA);
	obs_leave_graphics();
}

struct obs_source_info myobs_blur_filter = {
	.id = "myobs_blur_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = blur_get_name,
	.create = blur_create,
	.destroy = blur_destroy,
	.update = blur_update,
	.video_render = blur_render,
	.hide = blur_hide,
	.get_properties = blur_properties,
	.get_defaults = blur_defaults,
};
