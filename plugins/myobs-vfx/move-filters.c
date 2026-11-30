/*
 * myobs Move filters (inspired by Exeldro's Move, with more triggers and modes):
 *
 *  - Move Source: added to a scene, animates one of its items' position, scale, rotation,
 *    crop and bounds to target values with easing.
 *  - Move Value: added to any source, animates any numeric (or color) setting of that source,
 *    of one of its filters, or of any other source.
 *
 * Both play on a hotkey/button, when the scene goes live, when the source is shown, on load
 * or when another move filter chains into them, and can move once, toggle there and back,
 * go there and return, or loop back and forth.
 */

#include "vfx-common.h"
#include <util/dstr.h>

#define MOVE_SOURCE_ID "myobs_move_source_filter"
#define MOVE_VALUE_ID "myobs_move_value_filter"

enum move_mode { MM_ONCE, MM_TOGGLE, MM_RETURN, MM_LOOP };
enum move_phase { MP_IDLE, MP_DELAY, MP_FORWARD, MP_HOLD, MP_BACKWARD, MP_HOLD_BACK };

struct move_core {
	obs_source_t *context;
	obs_hotkey_id hk;
	const char *kind;

	/* settings */
	int mode, easing;
	float duration, delay, hold;
	bool start_on_load, on_activate, on_show, reset_on_hide;
	char *next;

	/* triggers from the hotkey/UI threads */
	volatile bool want_start;

	/* state (video thread) */
	int phase;
	bool back_run;  /* the delayed run goes backward (toggle) */
	bool at_target; /* toggle state */
	bool stop_loop;
	bool have_from;
	bool load_pending;
	float age, t;
	bool was_active, was_showing;

	/* implementation */
	bool (*capture)(void *self); /* reads start values, false if the target is missing */
	void (*apply)(void *self, float p);
	void (*on_end)(void *self, bool at_target);
};

static void core_update(struct move_core *m, obs_data_t *s)
{
	const int old_mode = m->mode;
	m->mode = (int)obs_data_get_int(s, "mode");
	m->easing = (int)obs_data_get_int(s, "easing");
	m->duration = fmaxf((float)obs_data_get_double(s, "duration"), 0.01f);
	m->delay = fmaxf((float)obs_data_get_double(s, "delay"), 0.0f);
	m->hold = fmaxf((float)obs_data_get_double(s, "hold"), 0.0f);
	m->start_on_load = obs_data_get_bool(s, "start_on_load");
	m->on_activate = obs_data_get_bool(s, "on_activate");
	m->on_show = obs_data_get_bool(s, "on_show");
	m->reset_on_hide = obs_data_get_bool(s, "reset_on_hide");
	bfree(m->next);
	m->next = bstrdup(obs_data_get_string(s, "next_move"));
	if (old_mode != m->mode && m->phase == MP_IDLE)
		m->at_target = false;
}

static void core_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct move_core *m = data;
	if (pressed)
		m->want_start = true;
}

static void core_init(struct move_core *m, obs_source_t *context, const char *kind)
{
	m->context = context;
	m->kind = kind;
	m->load_pending = true;
	m->hk = obs_hotkey_register_source(context, "myobs_vfx.move_play", obs_module_text("Move.Hotkey"), core_hotkey,
					   m);
}

static void core_free(struct move_core *m)
{
	obs_hotkey_unregister(m->hk);
	bfree(m->next);
}

static bool is_move_filter(obs_source_t *s)
{
	const char *id = obs_source_get_unversioned_id(s);
	return id && (strcmp(id, MOVE_SOURCE_ID) == 0 || strcmp(id, MOVE_VALUE_ID) == 0);
}

static void core_chain(struct move_core *m)
{
	if (!m->next || !*m->next)
		return;
	obs_source_t *parent = obs_filter_get_parent(m->context);
	if (!parent)
		return;
	obs_source_t *next = obs_source_get_filter_by_name(parent, m->next);
	if (next) {
		if (next != m->context && is_move_filter(next)) {
			struct move_core *n = obs_obj_get_data(next);
			if (n)
				n->want_start = true;
		}
		obs_source_release(next);
	}
}

static void core_finish(struct move_core *m)
{
	m->phase = MP_IDLE;
	if (m->on_end)
		m->on_end(m, m->at_target);
	blog(LOG_INFO, "[myobs-vfx] %s '%s' finished (%s)", m->kind, obs_source_get_name(m->context),
	     m->at_target ? "at target" : "back at start");
	core_chain(m);
}

/* A trigger (hotkey, button, scene live, chained...) */
static void core_trigger(struct move_core *m)
{
	switch (m->mode) {
	case MM_TOGGLE:
		if (m->phase == MP_FORWARD) { /* reverse mid-way */
			m->phase = MP_BACKWARD;
			m->t = m->duration - m->t;
			return;
		}
		if (m->phase == MP_BACKWARD) {
			m->phase = MP_FORWARD;
			m->t = m->duration - m->t;
			return;
		}
		if (m->phase != MP_IDLE)
			return;
		m->back_run = m->at_target && m->have_from;
		break;
	case MM_LOOP:
		if (m->phase != MP_IDLE) { /* stop: finish the way back to the start */
			m->stop_loop = true;
			return;
		}
		m->back_run = false;
		break;
	default:
		if (m->phase != MP_IDLE)
			return;
		m->back_run = false;
		break;
	}
	m->stop_loop = false;
	m->phase = MP_DELAY;
	m->t = 0.0f;
}

static void core_tick(struct move_core *m, float seconds)
{
	obs_source_t *parent = obs_filter_get_parent(m->context);
	if (!parent)
		return;
	m->age += seconds;

	const bool active = obs_source_active(parent);
	const bool showing = obs_source_showing(parent);
	bool trigger = false;
	if (m->want_start) {
		m->want_start = false;
		trigger = true;
	}
	if (m->load_pending && m->age > 0.3f) {
		m->load_pending = false;
		if (m->start_on_load)
			trigger = true;
	}
	if (!m->load_pending) {
		if (m->on_activate && active && !m->was_active)
			trigger = true;
		if (m->on_show && showing && !m->was_showing)
			trigger = true;
		/* going off air/hidden: put things back so the next activation plays again */
		const bool hidden = (m->on_activate && !active && m->was_active) ||
				    (m->on_show && !showing && m->was_showing);
		if (hidden && m->reset_on_hide && m->have_from && (m->at_target || m->phase != MP_IDLE)) {
			m->apply(m, 0.0f);
			m->phase = MP_IDLE;
			m->at_target = false;
			trigger = false;
		}
	}
	m->was_active = active;
	m->was_showing = showing;

	if (trigger)
		core_trigger(m);

	if (m->phase == MP_IDLE)
		return;

	m->t += seconds;
	const float dur = m->duration;
	switch (m->phase) {
	case MP_DELAY:
		if (m->t < m->delay)
			return;
		if (!m->back_run || !m->have_from) {
			if (!m->capture(m)) {
				m->phase = MP_IDLE;
				return;
			}
			m->have_from = true;
			m->back_run = false;
		}
		blog(LOG_INFO, "[myobs-vfx] %s '%s' started", m->kind, obs_source_get_name(m->context));
		m->phase = m->back_run ? MP_BACKWARD : MP_FORWARD;
		m->t = 0.0f;
		m->apply(m, m->back_run ? 1.0f : 0.0f);
		return;
	case MP_FORWARD:
		if (m->t < dur) {
			m->apply(m, vfx_ease(m->easing, m->t / dur));
			return;
		}
		m->apply(m, 1.0f);
		m->at_target = true;
		if ((m->mode == MM_RETURN || m->mode == MM_LOOP) && !m->stop_loop) {
			m->phase = MP_HOLD;
			m->t = 0.0f;
		} else if (m->mode == MM_LOOP) {
			m->phase = MP_BACKWARD;
			m->t = 0.0f;
		} else {
			core_finish(m);
		}
		return;
	case MP_HOLD:
		if (m->t >= m->hold) {
			m->phase = MP_BACKWARD;
			m->t = 0.0f;
		}
		return;
	case MP_BACKWARD:
		if (m->t < dur) {
			m->apply(m, 1.0f - vfx_ease(m->easing, m->t / dur));
			return;
		}
		m->apply(m, 0.0f);
		m->at_target = false;
		if (m->mode == MM_LOOP && !m->stop_loop) {
			m->phase = MP_HOLD_BACK;
			m->t = 0.0f;
		} else {
			core_finish(m);
		}
		return;
	case MP_HOLD_BACK:
		if (m->stop_loop) {
			core_finish(m);
		} else if (m->t >= m->hold) {
			m->phase = MP_FORWARD;
			m->t = 0.0f;
		}
		return;
	default:
		m->phase = MP_IDLE;
	}
}

static bool core_btn_play(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct move_core *m = data;
	if (m)
		m->want_start = true;
	return false;
}

struct next_ctx {
	obs_property_t *list;
	obs_source_t *self;
};

static void add_next_filter(obs_source_t *parent, obs_source_t *child, void *param)
{
	UNUSED_PARAMETER(parent);
	struct next_ctx *c = param;
	if (child != c->self && is_move_filter(child))
		obs_property_list_add_string(c->list, obs_source_get_name(child), obs_source_get_name(child));
}

/* Shared "when / how" options */
static void core_properties(obs_properties_t *props, struct move_core *m)
{
	obs_properties_t *g = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_float_slider(g, "duration", obs_module_text("Move.Duration"), 0.05, 30.0, 0.05);
	obs_property_float_set_suffix(p, " s");
	vfx_add_easing_list(g, "easing");
	p = obs_properties_add_list(g, "mode", obs_module_text("Move.Mode"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Move.Mode.Once"), MM_ONCE);
	obs_property_list_add_int(p, obs_module_text("Move.Mode.Toggle"), MM_TOGGLE);
	obs_property_list_add_int(p, obs_module_text("Move.Mode.Return"), MM_RETURN);
	obs_property_list_add_int(p, obs_module_text("Move.Mode.Loop"), MM_LOOP);
	p = obs_properties_add_float_slider(g, "hold", obs_module_text("Move.Hold"), 0.0, 60.0, 0.1);
	obs_property_float_set_suffix(p, " s");
	p = obs_properties_add_float_slider(g, "delay", obs_module_text("Move.Delay"), 0.0, 30.0, 0.05);
	obs_property_float_set_suffix(p, " s");
	obs_properties_add_group(props, "g_timing", obs_module_text("Move.GroupTiming"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "start_on_load", obs_module_text("Move.StartOnLoad"));
	obs_properties_add_bool(g, "on_activate", obs_module_text("Move.OnActivate"));
	obs_properties_add_bool(g, "on_show", obs_module_text("Move.OnShow"));
	obs_properties_add_bool(g, "reset_on_hide", obs_module_text("Move.ResetOnHide"));
	p = obs_properties_add_list(g, "next_move", obs_module_text("Move.Next"), OBS_COMBO_TYPE_EDITABLE,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Move.NextNone"), "");
	obs_source_t *parent = m ? obs_filter_get_parent(m->context) : NULL;
	if (parent) {
		struct next_ctx c = {p, m->context};
		obs_source_enum_filters(parent, add_next_filter, &c);
	}
	obs_properties_add_text(g, "hk_info", obs_module_text("Move.HotkeyInfo"), OBS_TEXT_INFO);
	obs_properties_add_group(props, "g_trigger", obs_module_text("Move.GroupTrigger"), OBS_GROUP_NORMAL, g);

	obs_properties_add_button2(props, "play", obs_module_text("Move.Play"), core_btn_play, m);
}

static void core_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "duration", 1.0);
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_CUBIC);
	obs_data_set_default_int(s, "mode", MM_TOGGLE);
	obs_data_set_default_double(s, "hold", 1.0);
	obs_data_set_default_double(s, "delay", 0.0);
	obs_data_set_default_bool(s, "start_on_load", false);
	obs_data_set_default_bool(s, "on_activate", false);
	obs_data_set_default_bool(s, "on_show", false);
	obs_data_set_default_bool(s, "reset_on_hide", true);
	obs_data_set_default_string(s, "next_move", "");
}

static void core_video_render(struct move_core *m)
{
	obs_source_skip_video_filter(m->context);
}

/* ========================================================================= */
/* Move Source                                                               */

struct move_xf {
	struct vec2 pos, scale, bounds;
	float rot;
	struct obs_sceneitem_crop crop;
};

struct move_source {
	struct move_core core; /* first: chaining casts the filter data to move_core */

	char *item;
	bool set_pos, pos_relative, set_scale, set_rot, set_crop, set_bounds;
	bool show_on_start, hide_on_end;
	struct move_xf target;

	struct move_xf from, to;
};

static const char *ms_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("MoveSource");
}

static obs_scene_t *ms_scene(struct move_source *f)
{
	obs_source_t *parent = obs_filter_get_parent(f->core.context);
	if (!parent)
		return NULL;
	obs_scene_t *scene = obs_scene_from_source(parent);
	return scene ? scene : obs_group_from_source(parent);
}

/* addref'd scene item or NULL */
static obs_sceneitem_t *ms_item(struct move_source *f)
{
	obs_scene_t *scene = ms_scene(f);
	if (!scene || !f->item || !*f->item)
		return NULL;
	obs_sceneitem_t *item = obs_scene_find_source_recursive(scene, f->item);
	if (item)
		obs_sceneitem_addref(item);
	return item;
}

static void xf_read(obs_sceneitem_t *item, struct move_xf *x)
{
	obs_sceneitem_get_pos(item, &x->pos);
	obs_sceneitem_get_scale(item, &x->scale);
	obs_sceneitem_get_bounds(item, &x->bounds);
	x->rot = obs_sceneitem_get_rot(item);
	obs_sceneitem_get_crop(item, &x->crop);
}

static void ms_update(void *data, obs_data_t *s)
{
	struct move_source *f = data;
	core_update(&f->core, s);
	bfree(f->item);
	f->item = bstrdup(obs_data_get_string(s, "item"));
	f->set_pos = obs_data_get_bool(s, "set_pos");
	f->pos_relative = obs_data_get_bool(s, "pos_relative");
	f->set_scale = obs_data_get_bool(s, "set_scale");
	f->set_rot = obs_data_get_bool(s, "set_rot");
	f->set_crop = obs_data_get_bool(s, "set_crop");
	f->set_bounds = obs_data_get_bool(s, "set_bounds");
	f->show_on_start = obs_data_get_bool(s, "show_on_start");
	f->hide_on_end = obs_data_get_bool(s, "hide_on_end");
	f->target.pos.x = (float)obs_data_get_double(s, "pos_x");
	f->target.pos.y = (float)obs_data_get_double(s, "pos_y");
	f->target.scale.x = (float)obs_data_get_double(s, "scale_x") / 100.0f;
	f->target.scale.y = (float)obs_data_get_double(s, "scale_y") / 100.0f;
	f->target.bounds.x = (float)obs_data_get_double(s, "bounds_w");
	f->target.bounds.y = (float)obs_data_get_double(s, "bounds_h");
	f->target.rot = (float)obs_data_get_double(s, "rot");
	f->target.crop.left = (int)obs_data_get_int(s, "crop_l");
	f->target.crop.top = (int)obs_data_get_int(s, "crop_t");
	f->target.crop.right = (int)obs_data_get_int(s, "crop_r");
	f->target.crop.bottom = (int)obs_data_get_int(s, "crop_b");
}

static bool ms_capture(void *self)
{
	struct move_source *f = self;
	obs_sceneitem_t *item = ms_item(f);
	if (!item) {
		blog(LOG_WARNING, "[myobs-vfx] Move Source '%s': item '%s' not found in the scene",
		     obs_source_get_name(f->core.context), f->item ? f->item : "");
		return false;
	}
	xf_read(item, &f->from);
	f->to = f->from;
	if (f->set_pos) {
		f->to.pos = f->target.pos;
		if (f->pos_relative)
			vec2_add(&f->to.pos, &f->from.pos, &f->target.pos);
	}
	if (f->set_scale)
		f->to.scale = f->target.scale;
	if (f->set_bounds)
		f->to.bounds = f->target.bounds;
	if (f->set_rot)
		f->to.rot = f->target.rot;
	if (f->set_crop)
		f->to.crop = f->target.crop;
	if (f->show_on_start && !obs_sceneitem_visible(item))
		obs_sceneitem_set_visible(item, true);
	obs_sceneitem_release(item);
	return true;
}

static float lerpf(float a, float b, float t)
{
	return a + (b - a) * t;
}

static int lerpi(int a, int b, float t)
{
	return (int)lroundf((float)a + (float)(b - a) * t);
}

static void ms_apply(void *self, float p)
{
	struct move_source *f = self;
	obs_sceneitem_t *item = ms_item(f);
	if (!item)
		return;
	const struct move_xf *a = &f->from, *b = &f->to;
	obs_sceneitem_defer_update_begin(item);
	if (f->set_pos) {
		struct vec2 v;
		vec2_set(&v, lerpf(a->pos.x, b->pos.x, p), lerpf(a->pos.y, b->pos.y, p));
		obs_sceneitem_set_pos(item, &v);
	}
	if (f->set_scale) {
		struct vec2 v;
		vec2_set(&v, lerpf(a->scale.x, b->scale.x, p), lerpf(a->scale.y, b->scale.y, p));
		obs_sceneitem_set_scale(item, &v);
	}
	if (f->set_bounds) {
		struct vec2 v;
		vec2_set(&v, lerpf(a->bounds.x, b->bounds.x, p), lerpf(a->bounds.y, b->bounds.y, p));
		obs_sceneitem_set_bounds(item, &v);
	}
	if (f->set_rot)
		obs_sceneitem_set_rot(item, lerpf(a->rot, b->rot, p));
	if (f->set_crop) {
		struct obs_sceneitem_crop c = {
			lerpi(a->crop.left, b->crop.left, p),
			lerpi(a->crop.top, b->crop.top, p),
			lerpi(a->crop.right, b->crop.right, p),
			lerpi(a->crop.bottom, b->crop.bottom, p),
		};
		obs_sceneitem_set_crop(item, &c);
	}
	obs_sceneitem_defer_update_end(item);
	obs_sceneitem_release(item);
}

static void ms_on_end(void *self, bool at_target)
{
	struct move_source *f = self;
	/* hide when the move is over: at the target for "once", back at the start otherwise */
	const bool over = f->core.mode == MM_ONCE ? at_target : !at_target;
	if (!f->hide_on_end || !over)
		return;
	obs_sceneitem_t *item = ms_item(f);
	if (item) {
		obs_sceneitem_set_visible(item, false);
		obs_sceneitem_release(item);
	}
}

static void *ms_create(obs_data_t *settings, obs_source_t *context)
{
	struct move_source *f = bzalloc(sizeof(*f));
	core_init(&f->core, context, "Move Source");
	f->core.capture = ms_capture;
	f->core.apply = ms_apply;
	f->core.on_end = ms_on_end;
	ms_update(f, settings);
	return f;
}

static void ms_destroy(void *data)
{
	struct move_source *f = data;
	core_free(&f->core);
	bfree(f->item);
	bfree(f);
}

static void ms_tick(void *data, float seconds)
{
	core_tick(data, seconds);
}

static void ms_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	core_video_render(data);
}

static bool ms_add_item(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	const char *name = obs_source_get_name(obs_sceneitem_get_source(item));
	obs_property_list_add_string(param, name, name);
	if (obs_sceneitem_is_group(item))
		obs_sceneitem_group_enum_items(item, ms_add_item, param);
	return true;
}

/* Copies the item's current transform into the target fields */
static bool ms_btn_grab(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct move_source *f = data;
	obs_sceneitem_t *item = f ? ms_item(f) : NULL;
	if (!item)
		return false;
	struct move_xf x;
	xf_read(item, &x);
	obs_sceneitem_release(item);

	obs_data_t *s = obs_source_get_settings(f->core.context);
	if (!obs_data_get_bool(s, "pos_relative")) {
		obs_data_set_double(s, "pos_x", x.pos.x);
		obs_data_set_double(s, "pos_y", x.pos.y);
	}
	obs_data_set_double(s, "scale_x", x.scale.x * 100.0);
	obs_data_set_double(s, "scale_y", x.scale.y * 100.0);
	obs_data_set_double(s, "bounds_w", x.bounds.x);
	obs_data_set_double(s, "bounds_h", x.bounds.y);
	obs_data_set_double(s, "rot", x.rot);
	obs_data_set_int(s, "crop_l", x.crop.left);
	obs_data_set_int(s, "crop_t", x.crop.top);
	obs_data_set_int(s, "crop_r", x.crop.right);
	obs_data_set_int(s, "crop_b", x.crop.bottom);
	ms_update(f, s);
	obs_data_release(s);
	return true;
}

static obs_properties_t *ms_properties(void *data)
{
	struct move_source *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_properties_t *g;
	obs_property_t *p;

	p = obs_properties_add_list(props, "item", obs_module_text("MoveSource.Item"), OBS_COMBO_TYPE_EDITABLE,
				    OBS_COMBO_FORMAT_STRING);
	obs_scene_t *scene = f ? ms_scene(f) : NULL;
	if (scene)
		obs_scene_enum_items(scene, ms_add_item, p);
	else
		obs_properties_add_text(props, "not_scene", obs_module_text("MoveSource.NotScene"), OBS_TEXT_INFO);
	obs_properties_add_button2(props, "grab", obs_module_text("MoveSource.Grab"), ms_btn_grab, f);

	g = obs_properties_create();
	p = obs_properties_add_float(g, "pos_x", "X", -100000.0, 100000.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float(g, "pos_y", "Y", -100000.0, 100000.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_bool(g, "pos_relative", obs_module_text("MoveSource.Relative"));
	obs_properties_add_group(props, "set_pos", obs_module_text("MoveSource.Position"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	p = obs_properties_add_float(g, "scale_x", obs_module_text("MoveSource.Width"), -10000.0, 10000.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float(g, "scale_y", obs_module_text("MoveSource.Height"), -10000.0, 10000.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_group(props, "set_scale", obs_module_text("MoveSource.Scale"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	p = obs_properties_add_float(g, "bounds_w", obs_module_text("MoveSource.Width"), 0.0, 100000.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float(g, "bounds_h", obs_module_text("MoveSource.Height"), 0.0, 100000.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_group(props, "set_bounds", obs_module_text("MoveSource.Bounds"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	p = obs_properties_add_float(g, "rot", obs_module_text("MoveSource.Rotation"), -3600.0, 3600.0, 1.0);
	obs_property_float_set_suffix(p, " deg");
	obs_properties_add_group(props, "set_rot", obs_module_text("MoveSource.Rotation"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	obs_properties_add_int(g, "crop_l", obs_module_text("MoveSource.CropLeft"), 0, 100000, 1);
	obs_properties_add_int(g, "crop_t", obs_module_text("MoveSource.CropTop"), 0, 100000, 1);
	obs_properties_add_int(g, "crop_r", obs_module_text("MoveSource.CropRight"), 0, 100000, 1);
	obs_properties_add_int(g, "crop_b", obs_module_text("MoveSource.CropBottom"), 0, 100000, 1);
	obs_properties_add_group(props, "set_crop", obs_module_text("MoveSource.Crop"), OBS_GROUP_CHECKABLE, g);

	obs_properties_add_bool(props, "show_on_start", obs_module_text("MoveSource.ShowOnStart"));
	obs_properties_add_bool(props, "hide_on_end", obs_module_text("MoveSource.HideOnEnd"));

	core_properties(props, f ? &f->core : NULL);
	return props;
}

static void ms_defaults(obs_data_t *s)
{
	core_defaults(s);
	obs_data_set_default_string(s, "item", "");
	obs_data_set_default_bool(s, "set_pos", true);
	obs_data_set_default_bool(s, "pos_relative", false);
	obs_data_set_default_bool(s, "set_scale", false);
	obs_data_set_default_bool(s, "set_rot", false);
	obs_data_set_default_bool(s, "set_crop", false);
	obs_data_set_default_bool(s, "set_bounds", false);
	obs_data_set_default_double(s, "scale_x", 100.0);
	obs_data_set_default_double(s, "scale_y", 100.0);
}

struct obs_source_info myobs_move_source_filter = {
	.id = MOVE_SOURCE_ID,
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = ms_name,
	.create = ms_create,
	.destroy = ms_destroy,
	.update = ms_update,
	.video_tick = ms_tick,
	.video_render = ms_render,
	.get_properties = ms_properties,
	.get_defaults = ms_defaults,
};

/* ========================================================================= */
/* Move Value                                                                */

enum mv_type { MV_UNKNOWN, MV_FLOAT, MV_INT, MV_COLOR };

struct move_value {
	struct move_core core;

	char *target_source; /* "" = the source this filter is on */
	char *target_filter; /* "" = the source itself */
	char *setting;
	double value;
	long long color;
	bool relative;

	int type;
	double from, to;
	long long from_c, to_c;
};

static const char *mv_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("MoveValue");
}

/* addref'd source that owns the setting */
static obs_source_t *mv_resolve(obs_source_t *self, const char *src_name, const char *filter_name)
{
	obs_source_t *src;
	if (!src_name || !*src_name) {
		src = obs_filter_get_parent(self);
		src = src ? obs_source_get_ref(src) : NULL;
	} else {
		src = obs_get_source_by_name(src_name);
	}
	if (!src || !filter_name || !*filter_name)
		return src;
	obs_source_t *flt = obs_source_get_filter_by_name(src, filter_name);
	obs_source_release(src);
	if (flt == self) {
		obs_source_release(flt);
		return NULL;
	}
	return flt;
}

static obs_property_t *find_prop(obs_properties_t *props, const char *name)
{
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		if (obs_property_get_type(p) == OBS_PROPERTY_GROUP) {
			obs_property_t *in = find_prop(obs_property_group_content(p), name);
			if (in)
				return in;
		} else if (strcmp(obs_property_name(p), name) == 0) {
			return p;
		}
	}
	return NULL;
}

static int prop_value_type(obs_property_t *p)
{
	if (!p)
		return MV_UNKNOWN;
	switch (obs_property_get_type(p)) {
	case OBS_PROPERTY_INT:
		return MV_INT;
	case OBS_PROPERTY_FLOAT:
		return MV_FLOAT;
	case OBS_PROPERTY_COLOR:
	case OBS_PROPERTY_COLOR_ALPHA:
		return MV_COLOR;
	default:
		return MV_UNKNOWN;
	}
}

static int mv_detect_type(obs_source_t *target, const char *setting)
{
	if (!target || !setting || !*setting)
		return MV_UNKNOWN;
	obs_properties_t *props = obs_source_properties(target);
	int type = props ? prop_value_type(find_prop(props, setting)) : MV_UNKNOWN;
	obs_properties_destroy(props);
	if (type != MV_UNKNOWN)
		return type;
	/* not in the properties (hidden setting): go by the stored number type */
	obs_data_t *s = obs_source_get_settings(target);
	obs_data_item_t *item = obs_data_item_byname(s, setting);
	if (item) {
		if (obs_data_item_gettype(item) == OBS_DATA_NUMBER)
			type = obs_data_item_numtype(item) == OBS_DATA_NUM_INT ? MV_INT : MV_FLOAT;
		obs_data_item_release(&item);
	}
	obs_data_release(s);
	return type;
}

static void mv_update(void *data, obs_data_t *s)
{
	struct move_value *f = data;
	core_update(&f->core, s);
	bfree(f->target_source);
	bfree(f->target_filter);
	bfree(f->setting);
	f->target_source = bstrdup(obs_data_get_string(s, "target_source"));
	f->target_filter = bstrdup(obs_data_get_string(s, "target_filter"));
	f->setting = bstrdup(obs_data_get_string(s, "setting"));
	f->value = obs_data_get_double(s, "value");
	f->color = obs_data_get_int(s, "value_color");
	f->relative = obs_data_get_bool(s, "relative");
	f->type = MV_UNKNOWN; /* detected on the next start */
}

static bool mv_capture(void *self)
{
	struct move_value *f = self;
	obs_source_t *target = mv_resolve(f->core.context, f->target_source, f->target_filter);
	if (!target || !f->setting || !*f->setting) {
		blog(LOG_WARNING, "[myobs-vfx] Move Value '%s': target or setting not found",
		     obs_source_get_name(f->core.context));
		obs_source_release(target);
		return false;
	}
	if (f->type == MV_UNKNOWN)
		f->type = mv_detect_type(target, f->setting);
	if (f->type == MV_UNKNOWN)
		f->type = MV_FLOAT;
	obs_data_t *s = obs_source_get_settings(target);
	if (f->type == MV_COLOR) {
		f->from_c = obs_data_get_int(s, f->setting);
		f->to_c = f->color;
	} else {
		f->from = obs_data_get_double(s, f->setting);
		f->to = f->relative ? f->from + f->value : f->value;
	}
	obs_data_release(s);
	obs_source_release(target);
	return true;
}

static long long lerp_color(long long a, long long b, float t)
{
	uint32_t r = 0;
	for (int sh = 0; sh < 32; sh += 8) {
		const int ca = (int)((a >> sh) & 0xFF), cb = (int)((b >> sh) & 0xFF);
		int c = lerpi(ca, cb, t);
		c = c < 0 ? 0 : (c > 255 ? 255 : c);
		r |= (uint32_t)c << sh;
	}
	return (long long)r;
}

static void mv_apply(void *self, float p)
{
	struct move_value *f = self;
	obs_source_t *target = mv_resolve(f->core.context, f->target_source, f->target_filter);
	if (!target)
		return;
	obs_data_t *s = obs_data_create();
	if (f->type == MV_COLOR)
		obs_data_set_int(s, f->setting, lerp_color(f->from_c, f->to_c, vfx_clamp01(p)));
	else if (f->type == MV_INT)
		obs_data_set_int(s, f->setting, (long long)llround(f->from + (f->to - f->from) * p));
	else
		obs_data_set_double(s, f->setting, f->from + (f->to - f->from) * p);
	obs_source_update(target, s);
	obs_data_release(s);
	obs_source_release(target);
}

static void *mv_create(obs_data_t *settings, obs_source_t *context)
{
	struct move_value *f = bzalloc(sizeof(*f));
	core_init(&f->core, context, "Move Value");
	f->core.capture = mv_capture;
	f->core.apply = mv_apply;
	mv_update(f, settings);
	return f;
}

static void mv_destroy(void *data)
{
	struct move_value *f = data;
	core_free(&f->core);
	bfree(f->target_source);
	bfree(f->target_filter);
	bfree(f->setting);
	bfree(f);
}

static void mv_tick(void *data, float seconds)
{
	core_tick(data, seconds);
}

static void mv_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	core_video_render(data);
}

static bool add_source_name(void *param, obs_source_t *src)
{
	const char *name = obs_source_get_name(src);
	if (name && *name)
		obs_property_list_add_string(param, name, name);
	return true;
}

struct filter_list_ctx {
	obs_property_t *list;
	obs_source_t *self;
};

static void add_filter_name(obs_source_t *parent, obs_source_t *child, void *param)
{
	UNUSED_PARAMETER(parent);
	struct filter_list_ctx *c = param;
	if (child != c->self)
		obs_property_list_add_string(c->list, obs_source_get_name(child), obs_source_get_name(child));
}

static void add_setting_items(obs_property_t *list, obs_properties_t *props)
{
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		if (obs_property_get_type(p) == OBS_PROPERTY_GROUP) {
			obs_properties_t *in = obs_property_group_content(p);
			/* checkable groups are bools; their contents still count */
			add_setting_items(list, in);
			continue;
		}
		if (prop_value_type(p) == MV_UNKNOWN)
			continue;
		const char *desc = obs_property_description(p);
		const char *name = obs_property_name(p);
		struct dstr label = {0};
		dstr_printf(&label, "%s (%s)", desc && *desc ? desc : name, name);
		obs_property_list_add_string(list, label.array, name);
		dstr_free(&label);
	}
}

static void mv_fill_lists(struct move_value *f, obs_properties_t *props, obs_data_t *settings)
{
	const char *src_name = obs_data_get_string(settings, "target_source");
	const char *flt_name = obs_data_get_string(settings, "target_filter");

	obs_property_t *fl = obs_properties_get(props, "target_filter");
	obs_property_list_clear(fl);
	obs_property_list_add_string(fl, obs_module_text("MoveValue.NoFilter"), "");
	obs_source_t *src;
	if (!*src_name) {
		src = f ? obs_filter_get_parent(f->core.context) : NULL;
		src = src ? obs_source_get_ref(src) : NULL;
	} else {
		src = obs_get_source_by_name(src_name);
	}
	if (src) {
		struct filter_list_ctx c = {fl, f ? f->core.context : NULL};
		obs_source_enum_filters(src, add_filter_name, &c);
		obs_source_release(src);
	}

	obs_property_t *sl = obs_properties_get(props, "setting");
	obs_property_list_clear(sl);
	obs_source_t *target = f ? mv_resolve(f->core.context, src_name, flt_name) : NULL;
	int type = MV_UNKNOWN;
	if (target) {
		obs_properties_t *tp = obs_source_properties(target);
		if (tp) {
			add_setting_items(sl, tp);
			type = prop_value_type(find_prop(tp, obs_data_get_string(settings, "setting")));
			obs_properties_destroy(tp);
		}
		obs_source_release(target);
	}
	const bool color = type == MV_COLOR;
	obs_property_set_visible(obs_properties_get(props, "value"), !color);
	obs_property_set_visible(obs_properties_get(props, "relative"), !color);
	obs_property_set_visible(obs_properties_get(props, "value_color"), color);
}

static bool mv_lists_modified(void *priv, obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	mv_fill_lists(priv, props, settings);
	return true;
}

/* Puts the target's current value into the "value" field */
static bool mv_btn_grab(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct move_value *f = data;
	if (!f)
		return false;
	obs_data_t *s = obs_source_get_settings(f->core.context);
	const char *setting = obs_data_get_string(s, "setting");
	obs_source_t *target = mv_resolve(f->core.context, obs_data_get_string(s, "target_source"),
					  obs_data_get_string(s, "target_filter"));
	if (target && *setting) {
		obs_data_t *ts = obs_source_get_settings(target);
		if (mv_detect_type(target, setting) == MV_COLOR)
			obs_data_set_int(s, "value_color", obs_data_get_int(ts, setting));
		else
			obs_data_set_double(s, "value", obs_data_get_double(ts, setting));
		obs_data_set_bool(s, "relative", false);
		obs_data_release(ts);
		mv_update(f, s);
	}
	obs_source_release(target);
	obs_data_release(s);
	return true;
}

static obs_properties_t *mv_properties(void *data)
{
	struct move_value *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, "target_source", obs_module_text("MoveValue.Source"),
				    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("MoveValue.ThisSource"), "");
	obs_enum_scenes(add_source_name, p);
	obs_enum_sources(add_source_name, p);
	obs_property_set_modified_callback2(p, mv_lists_modified, f);

	p = obs_properties_add_list(props, "target_filter", obs_module_text("MoveValue.Filter"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_set_modified_callback2(p, mv_lists_modified, f);

	p = obs_properties_add_list(props, "setting", obs_module_text("MoveValue.Setting"), OBS_COMBO_TYPE_EDITABLE,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_set_modified_callback2(p, mv_lists_modified, f);

	obs_properties_add_float(props, "value", obs_module_text("MoveValue.Value"), -1000000.0, 1000000.0, 0.01);
	obs_properties_add_color_alpha(props, "value_color", obs_module_text("MoveValue.Color"));
	obs_properties_add_bool(props, "relative", obs_module_text("MoveValue.Relative"));
	obs_properties_add_button2(props, "grab", obs_module_text("MoveValue.Grab"), mv_btn_grab, f);

	core_properties(props, f ? &f->core : NULL);
	return props;
}

static void mv_defaults(obs_data_t *s)
{
	core_defaults(s);
	obs_data_set_default_string(s, "target_source", "");
	obs_data_set_default_string(s, "target_filter", "");
	obs_data_set_default_string(s, "setting", "");
	obs_data_set_default_double(s, "value", 0.0);
	obs_data_set_default_int(s, "value_color", 0xFFFFFFFF);
	obs_data_set_default_bool(s, "relative", false);
}

struct obs_source_info myobs_move_value_filter = {
	.id = MOVE_VALUE_ID,
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = mv_name,
	.create = mv_create,
	.destroy = mv_destroy,
	.update = mv_update,
	.video_tick = mv_tick,
	.video_render = mv_render,
	.get_properties = mv_properties,
	.get_defaults = mv_defaults,
};
