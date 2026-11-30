/*
 * myobs Looks filter
 *
 * One-click color looks (Cinematic, Film, Teal & Orange, Cyberpunk, Noir,
 * Warm, Cool, Vintage, Bleach bypass) computed in a shader, so no LUT files
 * are needed. Intensity blends with the original, and a split view shows
 * before (left) and after (right) for comparing.
 */

#include "myobs-common.h"

#define S_LOOK "look"
#define S_INTENSITY "intensity"
#define S_SPLIT "split"
#define S_SPLIT_POS "split_pos"

struct looks_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_look, *p_intensity, *p_split, *p_split_pos, *p_line_width;

	int look;
	float intensity;
	bool split;
	float split_pos;
};

static const char *looks_names[] = {"Cinematic", "Film",    "TealOrange", "Cyberpunk", "Noir",
				    "Warm",      "Cool",    "Vintage",    "Bleach"};

static const char *looks_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Looks");
}

static void looks_update(void *data, obs_data_t *settings)
{
	struct looks_filter *f = data;
	f->look = (int)obs_data_get_int(settings, S_LOOK);
	f->intensity = (float)obs_data_get_double(settings, S_INTENSITY) / 100.0f;
	f->split = obs_data_get_bool(settings, S_SPLIT);
	f->split_pos = (float)obs_data_get_double(settings, S_SPLIT_POS) / 100.0f;
}

static void looks_destroy(void *data)
{
	struct looks_filter *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void *looks_create(obs_data_t *settings, obs_source_t *context)
{
	struct looks_filter *f = bzalloc(sizeof(*f));
	f->context = context;

	obs_enter_graphics();
	f->effect = myobs_load_effect("looks.effect");
	if (f->effect) {
		f->p_look = gs_effect_get_param_by_name(f->effect, "look");
		f->p_intensity = gs_effect_get_param_by_name(f->effect, "intensity");
		f->p_split = gs_effect_get_param_by_name(f->effect, "split_enabled");
		f->p_split_pos = gs_effect_get_param_by_name(f->effect, "split_pos");
		f->p_line_width = gs_effect_get_param_by_name(f->effect, "line_width");
	}
	obs_leave_graphics();

	if (!f->effect) {
		looks_destroy(f);
		return NULL;
	}

	looks_update(f, settings);
	return f;
}

static void looks_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct looks_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;

	if (!cx || myobs_source_is_hdr(f->context)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	gs_effect_set_int(f->p_look, f->look);
	gs_effect_set_float(f->p_intensity, f->intensity);
	gs_effect_set_float(f->p_split, f->split ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_split_pos, f->split_pos);
	gs_effect_set_float(f->p_line_width, 1.0f / (float)cx);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, f->effect, 0, 0);
	gs_blend_state_pop();
}

static bool split_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	obs_property_set_visible(obs_properties_get(props, S_SPLIT_POS), obs_data_get_bool(settings, S_SPLIT));
	return true;
}

static obs_properties_t *looks_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	char key[64];

	p = obs_properties_add_list(props, S_LOOK, obs_module_text("Looks.Look"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	for (size_t i = 0; i < OBS_COUNTOF(looks_names); i++) {
		snprintf(key, sizeof(key), "Looks.%s", looks_names[i]);
		obs_property_list_add_int(p, obs_module_text(key), (long long)i);
	}

	p = obs_properties_add_float_slider(props, S_INTENSITY, obs_module_text("Looks.Intensity"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_bool(props, S_SPLIT, obs_module_text("Looks.Split"));
	obs_property_set_modified_callback(p, split_modified);
	p = obs_properties_add_float_slider(props, S_SPLIT_POS, obs_module_text("Looks.SplitPos"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	return props;
}

static void looks_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_LOOK, 0);
	obs_data_set_default_double(settings, S_INTENSITY, 100.0);
	obs_data_set_default_bool(settings, S_SPLIT, false);
	obs_data_set_default_double(settings, S_SPLIT_POS, 50.0);
}

struct obs_source_info myobs_looks_filter = {
	.id = "myobs_looks_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = looks_get_name,
	.create = looks_create,
	.destroy = looks_destroy,
	.update = looks_update,
	.video_render = looks_render,
	.get_properties = looks_properties,
	.get_defaults = looks_defaults,
};
