/*
 * myobs Motion blur filter
 *
 * Temporal accumulation: every frame the source is blended into a history
 * buffer that decays over time. "Blend" gives smooth motion blur, "Trails"
 * keeps the brightest value so moving highlights leave fading light trails.
 * The history is kept in 16-bit float textures so it fades out fully
 * instead of getting stuck on 8-bit rounding.
 */

#include "myobs-common.h"

#define S_STRENGTH "strength"
#define S_MODE "mode"

struct motionblur_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_prev, *p_decay, *p_have_prev, *p_mode;

	gs_texrender_t *history[2];
	int cur;
	bool history_valid;
	uint32_t hist_cx, hist_cy;
	uint64_t last_frame_ts;

	float decay;
	int mode;
};

static const char *motionblur_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("MotionBlur");
}

static void motionblur_update(void *data, obs_data_t *settings)
{
	struct motionblur_filter *f = data;
	f->decay = (float)obs_data_get_double(settings, S_STRENGTH) / 100.0f * 0.97f;
	f->mode = (int)obs_data_get_int(settings, S_MODE);
}

static void motionblur_destroy(void *data)
{
	struct motionblur_filter *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->history[0]);
	gs_texrender_destroy(f->history[1]);
	obs_leave_graphics();
	bfree(f);
}

static void *motionblur_create(obs_data_t *settings, obs_source_t *context)
{
	struct motionblur_filter *f = bzalloc(sizeof(*f));
	f->context = context;

	obs_enter_graphics();
	f->effect = myobs_load_effect("motionblur.effect");
	if (f->effect) {
		f->p_image = gs_effect_get_param_by_name(f->effect, "image");
		f->p_prev = gs_effect_get_param_by_name(f->effect, "prev_image");
		f->p_decay = gs_effect_get_param_by_name(f->effect, "decay");
		f->p_have_prev = gs_effect_get_param_by_name(f->effect, "have_prev");
		f->p_mode = gs_effect_get_param_by_name(f->effect, "mode");
	}
	f->history[0] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->history[1] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	obs_leave_graphics();

	if (!f->effect) {
		motionblur_destroy(f);
		return NULL;
	}

	motionblur_update(f, settings);
	return f;
}

static bool accumulate(struct motionblur_filter *f, uint32_t cx, uint32_t cy)
{
	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return false;

	const int next = f->cur ^ 1;
	const bool have_prev = f->history_valid && f->hist_cx == cx && f->hist_cy == cy;
	gs_texture_t *prev = have_prev ? gs_texrender_get_texture(f->history[f->cur]) : NULL;

	gs_texrender_reset(f->history[next]);
	if (!gs_texrender_begin(f->history[next], cx, cy)) {
		obs_source_process_filter_tech_end(f->context, f->effect, cx, cy, "Accumulate");
		return false;
	}

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

	gs_effect_set_texture(f->p_prev, prev);
	gs_effect_set_float(f->p_decay, f->decay);
	gs_effect_set_float(f->p_have_prev, prev ? 1.0f : 0.0f);
	gs_effect_set_int(f->p_mode, f->mode);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	obs_source_process_filter_tech_end(f->context, f->effect, cx, cy, "Accumulate");
	gs_blend_state_pop();
	gs_texrender_end(f->history[next]);
	gs_effect_set_texture(f->p_prev, NULL);

	f->cur = next;
	f->history_valid = true;
	f->hist_cx = cx;
	f->hist_cy = cy;
	return true;
}

static void motionblur_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct motionblur_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || myobs_source_is_hdr(f->context) || f->decay <= 0.0f) {
		f->history_valid = false;
		obs_source_skip_video_filter(f->context);
		return;
	}

	const uint64_t ts = obs_get_video_frame_time();
	if (ts != f->last_frame_ts || !f->history_valid || f->hist_cx != cx || f->hist_cy != cy) {
		if (!accumulate(f, cx, cy))
			return;
		f->last_frame_ts = ts;
	}

	gs_texture_t *tex = gs_texrender_get_texture(f->history[f->cur]);
	if (!tex)
		return;

	gs_effect_set_texture(f->p_image, tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(f->effect, "Draw"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
}

static void motionblur_hide(void *data)
{
	struct motionblur_filter *f = data;
	obs_enter_graphics();
	myobs_texrender_release(&f->history[0], GS_RGBA16F);
	myobs_texrender_release(&f->history[1], GS_RGBA16F);
	obs_leave_graphics();
	f->history_valid = false;
}

static obs_properties_t *motionblur_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_MODE, obs_module_text("MotionBlur.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("MotionBlur.Mode.Blend"), 0);
	obs_property_list_add_int(p, obs_module_text("MotionBlur.Mode.Trails"), 1);

	p = obs_properties_add_float_slider(props, S_STRENGTH, obs_module_text("MotionBlur.Strength"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	return props;
}

static void motionblur_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, S_STRENGTH, 50.0);
	obs_data_set_default_int(settings, S_MODE, 0);
}

struct obs_source_info myobs_motionblur_filter = {
	.id = "myobs_motionblur_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = motionblur_get_name,
	.create = motionblur_create,
	.destroy = motionblur_destroy,
	.update = motionblur_update,
	.video_render = motionblur_render,
	.hide = motionblur_hide,
	.get_properties = motionblur_properties,
	.get_defaults = motionblur_defaults,
};
