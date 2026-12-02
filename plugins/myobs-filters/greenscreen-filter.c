/*
 * myobs Green-screen Pro filter
 *
 * Chroma key with spill suppression, choke / feather of the matte and light
 * wrap from an optional background source. See data/greenscreen.effect.
 */

#include "myobs-common.h"

#define S_KEY_COLOR "key_color"
#define S_SIMILARITY "similarity"
#define S_SMOOTHNESS "smoothness"
#define S_SPILL "spill"
#define S_CHOKE "choke"
#define S_FEATHER "feather"
#define S_BG_SOURCE "bg_source"
#define S_WRAP "wrap"
#define S_WRAP_RADIUS "wrap_radius"
#define S_SHOW_MATTE "show_matte"

struct greenscreen_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_bg, *p_texel, *p_key, *p_similarity, *p_smoothness, *p_spill, *p_choke, *p_feather, *p_wrap,
		*p_wrap_radius, *p_have_bg, *p_show_matte;

	gs_texrender_t *bg_render;
	obs_weak_source_t *bg_weak;
	char *bg_name;
	float retry;

	uint32_t key_color;
	float similarity, smoothness, spill, choke, feather, wrap, wrap_radius;
	bool show_matte;
};

static const char *greenscreen_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("GreenScreen");
}

static void greenscreen_update(void *data, obs_data_t *settings)
{
	struct greenscreen_filter *f = data;
	f->key_color = (uint32_t)obs_data_get_int(settings, S_KEY_COLOR);
	f->similarity = (float)obs_data_get_int(settings, S_SIMILARITY) / 1000.0f;
	f->smoothness = (float)obs_data_get_int(settings, S_SMOOTHNESS) / 1000.0f;
	f->spill = (float)obs_data_get_double(settings, S_SPILL) / 100.0f;
	f->choke = (float)obs_data_get_double(settings, S_CHOKE) / 100.0f;
	f->feather = (float)obs_data_get_double(settings, S_FEATHER);
	f->wrap = (float)obs_data_get_double(settings, S_WRAP) / 100.0f;
	f->wrap_radius = (float)obs_data_get_double(settings, S_WRAP_RADIUS);
	f->show_matte = obs_data_get_bool(settings, S_SHOW_MATTE);

	const char *name = obs_data_get_string(settings, S_BG_SOURCE);
	if (!f->bg_name || strcmp(name, f->bg_name) != 0) {
		bfree(f->bg_name);
		f->bg_name = bstrdup(name);
		obs_weak_source_release(f->bg_weak);
		f->bg_weak = NULL;
		f->retry = 0.0f;
	}
}

static void greenscreen_destroy(void *data)
{
	struct greenscreen_filter *f = data;
	obs_weak_source_release(f->bg_weak);
	bfree(f->bg_name);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->bg_render);
	obs_leave_graphics();
	bfree(f);
}

static void *greenscreen_create(obs_data_t *settings, obs_source_t *context)
{
	struct greenscreen_filter *f = bzalloc(sizeof(*f));
	f->context = context;

	obs_enter_graphics();
	f->effect = myobs_load_effect("greenscreen.effect");
	if (f->effect) {
		gs_effect_t *e = f->effect;
		f->p_bg = gs_effect_get_param_by_name(e, "bg_image");
		f->p_texel = gs_effect_get_param_by_name(e, "texel");
		f->p_key = gs_effect_get_param_by_name(e, "key_color");
		f->p_similarity = gs_effect_get_param_by_name(e, "similarity");
		f->p_smoothness = gs_effect_get_param_by_name(e, "smoothness");
		f->p_spill = gs_effect_get_param_by_name(e, "spill");
		f->p_choke = gs_effect_get_param_by_name(e, "choke");
		f->p_feather = gs_effect_get_param_by_name(e, "feather");
		f->p_wrap = gs_effect_get_param_by_name(e, "wrap_amount");
		f->p_wrap_radius = gs_effect_get_param_by_name(e, "wrap_radius");
		f->p_have_bg = gs_effect_get_param_by_name(e, "have_bg");
		f->p_show_matte = gs_effect_get_param_by_name(e, "show_matte");
	}
	f->bg_render = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	if (!f->effect) {
		greenscreen_destroy(f);
		return NULL;
	}

	greenscreen_update(f, settings);
	return f;
}

static void greenscreen_tick(void *data, float seconds)
{
	struct greenscreen_filter *f = data;
	if (f->bg_weak || !f->bg_name || !*f->bg_name)
		return;
	/* the background may be created after this filter when a collection loads */
	f->retry -= seconds;
	if (f->retry > 0.0f)
		return;
	f->retry = 1.0f;
	obs_source_t *src = obs_get_source_by_name(f->bg_name);
	if (src) {
		f->bg_weak = obs_source_get_weak_source(src);
		obs_source_release(src);
	}
}

/* Renders the background source stretched to cx x cy. Returns the texture or NULL. */
static gs_texture_t *render_background(struct greenscreen_filter *f, uint32_t cx, uint32_t cy)
{
	if (!f->bg_weak || f->wrap <= 0.0f)
		return NULL;

	obs_source_t *bg = obs_weak_source_get_source(f->bg_weak);
	if (!bg)
		return NULL;

	gs_texture_t *tex = NULL;
	obs_source_t *parent = obs_filter_get_parent(f->context);
	uint32_t bw = obs_source_get_width(bg);
	uint32_t bh = obs_source_get_height(bg);

	if (bg != parent && bw && bh) {
		gs_texrender_reset(f->bg_render);
		if (gs_texrender_begin(f->bg_render, cx, cy)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)bw, 0.0f, (float)bh, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			obs_source_video_render(bg);
			gs_blend_state_pop();
			gs_texrender_end(f->bg_render);
			tex = gs_texrender_get_texture(f->bg_render);
		}
	}
	obs_source_release(bg);
	return tex;
}

static void greenscreen_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct greenscreen_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || myobs_source_is_hdr(f->context)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	/* render the background first: it changes the render target */
	gs_texture_t *bg = render_background(f, cx, cy);

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)cx, 1.0f / (float)cy);
	gs_effect_set_texture(f->p_bg, bg);
	gs_effect_set_vec2(f->p_texel, &texel);
	myobs_set_color(f->p_key, f->key_color);
	gs_effect_set_float(f->p_similarity, f->similarity);
	gs_effect_set_float(f->p_smoothness, f->smoothness);
	gs_effect_set_float(f->p_spill, f->spill);
	gs_effect_set_float(f->p_choke, f->choke);
	gs_effect_set_float(f->p_feather, f->feather);
	gs_effect_set_float(f->p_wrap, f->wrap);
	gs_effect_set_float(f->p_wrap_radius, f->wrap_radius);
	gs_effect_set_float(f->p_have_bg, bg ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_show_matte, f->show_matte ? 1.0f : 0.0f);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, f->effect, 0, 0);
	gs_blend_state_pop();

	gs_effect_set_texture(f->p_bg, NULL);
}

static bool add_video_source(void *param, obs_source_t *source)
{
	obs_property_t *list = param;
	if ((obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO) == 0)
		return true;
	const char *name = obs_source_get_name(source);
	if (name && *name)
		obs_property_list_add_string(list, name, name);
	return true;
}

static bool add_scene(void *param, obs_source_t *source)
{
	return add_video_source(param, source);
}

static obs_properties_t *greenscreen_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_add_color(props, S_KEY_COLOR, obs_module_text("GreenScreen.KeyColor"));
	obs_properties_add_int_slider(props, S_SIMILARITY, obs_module_text("GreenScreen.Similarity"), 1, 1000, 1);
	obs_properties_add_int_slider(props, S_SMOOTHNESS, obs_module_text("GreenScreen.Smoothness"), 1, 1000, 1);
	p = obs_properties_add_float_slider(props, S_SPILL, obs_module_text("GreenScreen.Spill"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_CHOKE, obs_module_text("GreenScreen.Choke"), -50.0, 90.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_FEATHER, obs_module_text("GreenScreen.Feather"), 0.0, 20.0, 0.5);
	obs_property_float_set_suffix(p, " px");

	p = obs_properties_add_list(props, S_BG_SOURCE, obs_module_text("GreenScreen.Background"),
				    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("GreenScreen.Background.None"), "");
	obs_enum_sources(add_video_source, p);
	obs_enum_scenes(add_scene, p);
	p = obs_properties_add_float_slider(props, S_WRAP, obs_module_text("GreenScreen.Wrap"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_WRAP_RADIUS, obs_module_text("GreenScreen.WrapRadius"), 1.0,
					    40.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_bool(props, S_SHOW_MATTE, obs_module_text("GreenScreen.ShowMatte"));
	return props;
}

static void greenscreen_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_KEY_COLOR, 0xFF00FF00);
	obs_data_set_default_int(settings, S_SIMILARITY, 300);
	obs_data_set_default_int(settings, S_SMOOTHNESS, 80);
	obs_data_set_default_double(settings, S_SPILL, 80.0);
	obs_data_set_default_double(settings, S_CHOKE, 10.0);
	obs_data_set_default_double(settings, S_FEATHER, 1.5);
	obs_data_set_default_string(settings, S_BG_SOURCE, "");
	obs_data_set_default_double(settings, S_WRAP, 40.0);
	obs_data_set_default_double(settings, S_WRAP_RADIUS, 12.0);
	obs_data_set_default_bool(settings, S_SHOW_MATTE, false);
}

static void greenscreen_hide(void *data)
{
	struct greenscreen_filter *f = data;
	obs_enter_graphics();
	myobs_texrender_release(&f->bg_render, GS_RGBA);
	obs_leave_graphics();
}

struct obs_source_info myobs_greenscreen_filter = {
	.id = "myobs_greenscreen_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = greenscreen_get_name,
	.create = greenscreen_create,
	.destroy = greenscreen_destroy,
	.update = greenscreen_update,
	.video_tick = greenscreen_tick,
	.video_render = greenscreen_render,
	.hide = greenscreen_hide,
	.get_properties = greenscreen_properties,
	.get_defaults = greenscreen_defaults,
};
