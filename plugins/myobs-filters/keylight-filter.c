/*
 * myobs Virtual key light filter
 *
 * Portrait relight approximation: a soft light pool placed on the frame
 * (e.g. on one side of the face) brightens mid tones with a chosen light
 * color, and the rest of the frame can be darkened for key/fill contrast.
 */

#include "myobs-common.h"

#define S_POS_X "pos_x"
#define S_POS_Y "pos_y"
#define S_SIZE "size"
#define S_SOFTNESS "softness"
#define S_STRENGTH "strength"
#define S_SHADOW "shadow"
#define S_COLOR "color"
#define S_SHOW "show_light"

struct keylight_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_pos, *p_aspect, *p_radius, *p_softness, *p_strength, *p_shadow, *p_color, *p_show;

	struct vec2 pos;
	float radius, softness, strength, shadow;
	uint32_t color;
	bool show;
};

static const char *keylight_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("KeyLight");
}

static void keylight_update(void *data, obs_data_t *settings)
{
	struct keylight_filter *f = data;
	vec2_set(&f->pos, (float)obs_data_get_double(settings, S_POS_X) / 100.0f,
		 (float)obs_data_get_double(settings, S_POS_Y) / 100.0f);
	f->radius = (float)obs_data_get_double(settings, S_SIZE) / 100.0f;
	f->softness = (float)obs_data_get_double(settings, S_SOFTNESS) / 100.0f;
	f->strength = (float)obs_data_get_double(settings, S_STRENGTH) / 100.0f;
	f->shadow = (float)obs_data_get_double(settings, S_SHADOW) / 100.0f;
	f->color = (uint32_t)obs_data_get_int(settings, S_COLOR);
	f->show = obs_data_get_bool(settings, S_SHOW);
}

static void keylight_destroy(void *data)
{
	struct keylight_filter *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void *keylight_create(obs_data_t *settings, obs_source_t *context)
{
	struct keylight_filter *f = bzalloc(sizeof(*f));
	f->context = context;

	obs_enter_graphics();
	f->effect = myobs_load_effect("keylight.effect");
	if (f->effect) {
		f->p_pos = gs_effect_get_param_by_name(f->effect, "light_pos");
		f->p_aspect = gs_effect_get_param_by_name(f->effect, "aspect");
		f->p_radius = gs_effect_get_param_by_name(f->effect, "radius");
		f->p_softness = gs_effect_get_param_by_name(f->effect, "softness");
		f->p_strength = gs_effect_get_param_by_name(f->effect, "strength");
		f->p_shadow = gs_effect_get_param_by_name(f->effect, "shadow");
		f->p_color = gs_effect_get_param_by_name(f->effect, "light_color");
		f->p_show = gs_effect_get_param_by_name(f->effect, "show_light");
	}
	obs_leave_graphics();

	if (!f->effect) {
		keylight_destroy(f);
		return NULL;
	}

	keylight_update(f, settings);
	return f;
}

static void keylight_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct keylight_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || myobs_source_is_hdr(f->context)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	struct vec2 aspect;
	vec2_set(&aspect, (float)cx / (float)cy, 1.0f);
	gs_effect_set_vec2(f->p_pos, &f->pos);
	gs_effect_set_vec2(f->p_aspect, &aspect);
	gs_effect_set_float(f->p_radius, f->radius);
	gs_effect_set_float(f->p_softness, f->softness);
	gs_effect_set_float(f->p_strength, f->strength);
	gs_effect_set_float(f->p_shadow, f->shadow);
	myobs_set_color(f->p_color, f->color);
	gs_effect_set_float(f->p_show, f->show ? 1.0f : 0.0f);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, f->effect, 0, 0);
	gs_blend_state_pop();
}

static obs_properties_t *keylight_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_float_slider(props, S_POS_X, obs_module_text("KeyLight.PosX"), -50.0, 150.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_POS_Y, obs_module_text("KeyLight.PosY"), -50.0, 150.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_SIZE, obs_module_text("KeyLight.Size"), 5.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_SOFTNESS, obs_module_text("KeyLight.Softness"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_STRENGTH, obs_module_text("KeyLight.Strength"), 0.0, 200.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_SHADOW, obs_module_text("KeyLight.Shadow"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_color(props, S_COLOR, obs_module_text("KeyLight.Color"));
	obs_properties_add_bool(props, S_SHOW, obs_module_text("KeyLight.Show"));

	return props;
}

static void keylight_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, S_POS_X, 35.0);
	obs_data_set_default_double(settings, S_POS_Y, 35.0);
	obs_data_set_default_double(settings, S_SIZE, 50.0);
	obs_data_set_default_double(settings, S_SOFTNESS, 70.0);
	obs_data_set_default_double(settings, S_STRENGTH, 45.0);
	obs_data_set_default_double(settings, S_SHADOW, 15.0);
	obs_data_set_default_int(settings, S_COLOR, 0xFFD8ECFF); /* warm white, ABGR */
	obs_data_set_default_bool(settings, S_SHOW, false);
}

struct obs_source_info myobs_keylight_filter = {
	.id = "myobs_keylight_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = keylight_get_name,
	.create = keylight_create,
	.destroy = keylight_destroy,
	.update = keylight_update,
	.video_render = keylight_render,
	.get_properties = keylight_properties,
	.get_defaults = keylight_defaults,
};
