/*
 * myobs Time Warp Scan filter: a line sweeps across the source and every pixel it passes
 * freezes, the classic "time warp scan" effect.
 *
 * - Direction down/up/right/left, sweep duration, easing, line color/width/glow.
 * - Start on hotkey/button (press again to reset), on load, when the scene goes live or the
 *   source is shown; reset when it goes off air / is hidden.
 * - After the sweep the frozen frame holds (forever, or for N seconds then resets, or loops).
 */

#include "vfx-common.h"

enum tw_state {
	TW_IDLE,
	TW_SCAN,
	TW_DONE,
};

enum tw_after {
	TWA_HOLD,  /* keep the frozen frame until reset */
	TWA_RESET, /* go live again after hold_time */
	TWA_LOOP,  /* restart the sweep after hold_time */
};

struct timewarp {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_texrender_t *tr_fz[2];
	bool fz_alloc;
	int fz; /* index of the current frozen texture */
	uint32_t fz_cx, fz_cy;
	obs_hotkey_id hk;

	/* settings */
	int dir;  /* 0 down, 1 up, 2 right, 3 left */
	float duration;
	int easing;
	float line_width, line_glow;
	struct vec4 line_color;
	bool hide_line_when_done;
	int after;
	float hold_time;
	bool start_on_load, on_activate, on_show, reset_on_hide;

	/* triggers from the hotkey/UI threads */
	volatile bool want_toggle, want_start, want_reset;

	/* state (graphics/tick thread) */
	int state;
	float t;         /* 0..1 sweep progress (time) */
	float pos;       /* eased line position */
	float prev;      /* frozen up to here before this tick */
	float reach;     /* frozen up to here (max of pos so far) */
	float hold;
	bool accum_pending;
	bool load_pending;
	bool was_active, was_showing;
};

static const char *tw_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("TimeWarpScan");
}

static void tw_update(void *data, obs_data_t *s)
{
	struct timewarp *f = data;
	f->dir = (int)obs_data_get_int(s, "direction");
	f->duration = (float)obs_data_get_double(s, "duration");
	if (f->duration < 0.05f)
		f->duration = 0.05f;
	f->easing = (int)obs_data_get_int(s, "easing");
	f->line_width = (float)obs_data_get_double(s, "line_width");
	f->line_glow = (float)obs_data_get_double(s, "line_glow");
	vfx_color_from_int(&f->line_color, obs_data_get_int(s, "line_color"));
	f->hide_line_when_done = obs_data_get_bool(s, "hide_line_when_done");
	f->after = (int)obs_data_get_int(s, "after");
	f->hold_time = (float)obs_data_get_double(s, "hold_time");
	f->start_on_load = obs_data_get_bool(s, "start_on_load");
	f->on_activate = obs_data_get_bool(s, "on_activate");
	f->on_show = obs_data_get_bool(s, "on_show");
	f->reset_on_hide = obs_data_get_bool(s, "reset_on_hide");
}

static void tw_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct timewarp *f = data;
	if (pressed)
		f->want_toggle = true;
}

static void tw_destroy(void *data)
{
	struct timewarp *f = data;
	obs_hotkey_unregister(f->hk);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->tr_fz[0]);
	gs_texrender_destroy(f->tr_fz[1]);
	obs_leave_graphics();
	bfree(f);
}

static void *tw_create(obs_data_t *settings, obs_source_t *context)
{
	struct timewarp *f = bzalloc(sizeof(*f));
	f->context = context;
	f->load_pending = true;
	obs_enter_graphics();
	f->effect = vfx_load_effect("timewarp.effect");
	f->tr_fz[0] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_fz[1] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	if (!f->effect) {
		tw_destroy(f);
		return NULL;
	}
	f->hk = obs_hotkey_register_source(context, "myobs_vfx.timewarp", obs_module_text("TimeWarp.Hotkey"),
					   tw_hotkey, f);
	tw_update(f, settings);
	return f;
}

static void tw_begin(struct timewarp *f)
{
	f->state = TW_SCAN;
	f->t = 0.0f;
	f->pos = f->prev = f->reach = 0.0f;
	f->hold = 0.0f;
	f->accum_pending = true;
}

static void tw_reset(struct timewarp *f)
{
	f->state = TW_IDLE;
	f->t = 0.0f;
	f->pos = f->prev = f->reach = 0.0f;
	f->accum_pending = false;
}

static void tw_tick(void *data, float seconds)
{
	struct timewarp *f = data;
	obs_source_t *parent = obs_filter_get_parent(f->context);

	if (f->load_pending) {
		f->load_pending = false;
		if (f->start_on_load)
			tw_begin(f);
	}
	if (parent) {
		const bool active = obs_source_active(parent);
		const bool showing = obs_source_showing(parent);
		if ((f->on_activate && active && !f->was_active) || (f->on_show && showing && !f->was_showing))
			tw_begin(f);
		if (f->reset_on_hide &&
		    ((f->on_activate && !active && f->was_active) || (f->on_show && !showing && f->was_showing)))
			tw_reset(f);
		f->was_active = active;
		f->was_showing = showing;
	}
	if (f->want_reset) {
		f->want_reset = false;
		tw_reset(f);
	}
	if (f->want_start) {
		f->want_start = false;
		tw_begin(f);
	}
	if (f->want_toggle) {
		f->want_toggle = false;
		if (f->state == TW_IDLE)
			tw_begin(f);
		else
			tw_reset(f);
	}

	switch (f->state) {
	case TW_SCAN:
		f->prev = f->reach;
		f->t += seconds / f->duration;
		if (f->t >= 1.0f) {
			f->t = 1.0f;
			f->state = TW_DONE;
			f->hold = 0.0f;
		}
		/* a few px past the end so the last row is surely covered */
		f->pos = vfx_ease(f->easing, f->t) * 1.002f;
		if (f->pos > f->reach)
			f->reach = f->pos;
		f->accum_pending = true;
		break;
	case TW_DONE:
		f->hold += seconds;
		if (f->after != TWA_HOLD && f->hold >= f->hold_time) {
			if (f->after == TWA_LOOP)
				tw_begin(f);
			else
				tw_reset(f);
		}
		break;
	default:
		/* idle: the frozen frame is not drawn, free its two full-size targets */
		if (f->fz_alloc && f->state == TW_IDLE) {
			obs_enter_graphics();
			vfx_texrender_release(&f->tr_fz[0], GS_ZS_NONE);
			vfx_texrender_release(&f->tr_fz[1], GS_ZS_NONE);
			obs_leave_graphics();
			f->fz_alloc = false;
			f->fz_cx = f->fz_cy = 0;
		}
		break;
	}
}

static void set_axis(struct timewarp *f, gs_effect_t *e, uint32_t cx, uint32_t cy)
{
	struct vec2 axis;
	float off = 0.0f, ext = (float)cy;
	switch (f->dir) {
	case 1: /* up */
		vec2_set(&axis, 0.0f, -1.0f);
		off = 1.0f;
		break;
	case 2: /* right */
		vec2_set(&axis, 1.0f, 0.0f);
		ext = (float)cx;
		break;
	case 3: /* left */
		vec2_set(&axis, -1.0f, 0.0f);
		off = 1.0f;
		ext = (float)cx;
		break;
	default: /* down */
		vec2_set(&axis, 0.0f, 1.0f);
		break;
	}
	gs_effect_set_vec2(gs_effect_get_param_by_name(e, "axis"), &axis);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "axis_off"), off);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "extent"), ext);
}

static void tw_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct timewarp *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy || f->state == TW_IDLE) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	gs_texrender_t *tr_in;
	gs_texture_t *live = vfx_render_input_scratch(f->context, &tr_in, cx, cy, 0);
	if (!live)
		return;
	gs_effect_t *e = f->effect;

	if (cx != f->fz_cx || cy != f->fz_cy) {
		/* size changed: frozen pixels are meaningless, start freezing from here */
		f->fz_cx = cx;
		f->fz_cy = cy;
		f->prev = 0.0f;
		f->reach = f->pos;
		f->accum_pending = true;
	}

	/* once per tick: frozen = (behind prev ? old frozen : live) */
	if (f->accum_pending) {
		f->accum_pending = false;
		gs_texrender_t *dst = f->tr_fz[f->fz ^ 1];
		gs_texture_t *old = gs_texrender_get_texture(f->tr_fz[f->fz]);
		gs_texrender_reset(dst);
		if (gs_texrender_begin(dst, cx, cy)) {
			gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_enable_blending(false);
			gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), live);
			gs_effect_set_texture(gs_effect_get_param_by_name(e, "frozen"), old ? old : live);
			set_axis(f, e, cx, cy);
			gs_effect_set_float(gs_effect_get_param_by_name(e, "prev_pos"), old ? f->prev : 0.0f);
			while (gs_effect_loop(e, "Accum"))
				gs_draw_sprite(NULL, 0, cx, cy);
			gs_blend_state_pop();
			gs_texrender_end(dst);
			f->fz ^= 1;
			f->fz_alloc = true;
		}
	}

	gs_texture_t *fz = gs_texrender_get_texture(f->tr_fz[f->fz]);
	const bool show_line = f->state == TW_SCAN || !f->hide_line_when_done;
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), live);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "frozen"), fz ? fz : live);
	set_axis(f, e, cx, cy);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "scan_pos"), f->pos);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "frozen_pos"), f->reach);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "line_width"), f->line_width);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "line_glow"), f->line_glow);
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "line_color"), &f->line_color);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "line_alpha"), show_line ? 1.0f : 0.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(e, "Draw"))
		gs_draw_sprite(live, 0, cx, cy);
	gs_blend_state_pop();
	vfx_scratch_put(tr_in);
}

static bool start_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct timewarp *f = data;
	f->want_start = true;
	return false;
}

static bool reset_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct timewarp *f = data;
	f->want_reset = true;
	return false;
}

static bool after_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	obs_property_set_visible(obs_properties_get(props, "hold_time"), obs_data_get_int(s, "after") != TWA_HOLD);
	return true;
}

static obs_properties_t *tw_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_button2(props, "start", obs_module_text("TimeWarp.Start"), start_clicked, data);
	obs_properties_add_button2(props, "reset", obs_module_text("TimeWarp.Reset"), reset_clicked, data);

	obs_property_t *p = obs_properties_add_list(props, "direction", obs_module_text("TimeWarp.Direction"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Direction.Down"), 0);
	obs_property_list_add_int(p, obs_module_text("Direction.Up"), 1);
	obs_property_list_add_int(p, obs_module_text("Direction.Right"), 2);
	obs_property_list_add_int(p, obs_module_text("Direction.Left"), 3);

	p = obs_properties_add_float_slider(props, "duration", obs_module_text("TimeWarp.Duration"), 0.1, 60.0, 0.1);
	obs_property_float_set_suffix(p, " s");
	vfx_add_easing_list(props, "easing");

	p = obs_properties_add_float_slider(props, "line_width", obs_module_text("TimeWarp.LineWidth"), 0.0, 40.0,
					    0.5);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(props, "line_glow", obs_module_text("TimeWarp.LineGlow"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_color_alpha(props, "line_color", obs_module_text("TimeWarp.LineColor"));
	obs_properties_add_bool(props, "hide_line_when_done", obs_module_text("TimeWarp.HideLine"));

	p = obs_properties_add_list(props, "after", obs_module_text("TimeWarp.After"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("TimeWarp.After.Hold"), TWA_HOLD);
	obs_property_list_add_int(p, obs_module_text("TimeWarp.After.Reset"), TWA_RESET);
	obs_property_list_add_int(p, obs_module_text("TimeWarp.After.Loop"), TWA_LOOP);
	obs_property_set_modified_callback(p, after_modified);
	p = obs_properties_add_float_slider(props, "hold_time", obs_module_text("TimeWarp.HoldTime"), 0.0, 60.0, 0.1);
	obs_property_float_set_suffix(p, " s");

	obs_properties_t *g = obs_properties_create();
	obs_properties_add_bool(g, "start_on_load", obs_module_text("TimeWarp.StartOnLoad"));
	obs_properties_add_bool(g, "on_activate", obs_module_text("TimeWarp.OnActivate"));
	obs_properties_add_bool(g, "on_show", obs_module_text("TimeWarp.OnShow"));
	obs_properties_add_bool(g, "reset_on_hide", obs_module_text("TimeWarp.ResetOnHide"));
	obs_properties_add_group(props, "triggers", obs_module_text("TimeWarp.Triggers"), OBS_GROUP_NORMAL, g);
	return props;
}

static void tw_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "direction", 0);
	obs_data_set_default_double(s, "duration", 4.0);
	obs_data_set_default_int(s, "easing", VFX_EASE_LINEAR);
	obs_data_set_default_double(s, "line_width", 4.0);
	obs_data_set_default_double(s, "line_glow", 16.0);
	obs_data_set_default_int(s, "line_color", 0xFFFFE000); /* ABGR: cyan-ish blue */
	obs_data_set_default_bool(s, "hide_line_when_done", true);
	obs_data_set_default_int(s, "after", TWA_HOLD);
	obs_data_set_default_double(s, "hold_time", 3.0);
	obs_data_set_default_bool(s, "start_on_load", false);
	obs_data_set_default_bool(s, "on_activate", false);
	obs_data_set_default_bool(s, "on_show", false);
	obs_data_set_default_bool(s, "reset_on_hide", true);
}

struct obs_source_info myobs_timewarp_filter = {
	.id = "myobs_timewarp_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = tw_name,
	.create = tw_create,
	.destroy = tw_destroy,
	.update = tw_update,
	.video_tick = tw_tick,
	.video_render = tw_render,
	.get_properties = tw_properties,
	.get_defaults = tw_defaults,
};
