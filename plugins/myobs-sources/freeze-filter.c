/*
 * Freeze (myobs) filter
 *
 * Hotkey (or button) freezes the current frame of the source. Freezing and
 * unfreezing crossfade over the fade time. Optional duration unfreezes on
 * its own. SDR only; HDR sources pass through.
 */

#include "sources-common.h"
#include <util/dstr.h>

#define S_FADE "fade_ms"
#define S_DURATION "duration_ms"
#define S_ON_ENABLE "freeze_on_enable"

struct freeze_filter {
	obs_source_t *self;
	gs_texrender_t *frozen_tr;
	gs_texrender_t *live_tr;
	bool live_used;
	bool have_frozen;
	uint32_t frozen_cx, frozen_cy;

	volatile bool want_frozen;
	volatile bool capture_pending;
	float t; /* 0 live .. 1 frozen */
	float held;

	float fade;     /* seconds */
	float duration; /* seconds, 0 = until unfrozen */
	bool on_enable;

	obs_hotkey_id hk_toggle;
	obs_hotkey_pair_id hk_pair;
	bool hk_registered;
	float test_t;
};

static const char *freeze_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Freeze");
}

static void freeze_set(struct freeze_filter *f, bool frozen)
{
	if (frozen && !f->want_frozen) {
		f->capture_pending = true;
		f->held = 0.0f;
	}
	f->want_frozen = frozen;
}

static void hk_toggle(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	struct freeze_filter *f = data;
	if (pressed)
		freeze_set(f, !f->want_frozen);
}

static bool hk_freeze(void *data, obs_hotkey_pair_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	struct freeze_filter *f = data;
	if (!pressed || f->want_frozen)
		return false;
	freeze_set(f, true);
	return true;
}

static bool hk_unfreeze(void *data, obs_hotkey_pair_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	struct freeze_filter *f = data;
	if (!pressed || !f->want_frozen)
		return false;
	freeze_set(f, false);
	return true;
}

static void freeze_update(void *data, obs_data_t *settings)
{
	struct freeze_filter *f = data;
	f->fade = (float)obs_data_get_int(settings, S_FADE) / 1000.0f;
	f->duration = (float)obs_data_get_int(settings, S_DURATION) / 1000.0f;
	f->on_enable = obs_data_get_bool(settings, S_ON_ENABLE);
}

static void enable_changed(void *data, calldata_t *cd)
{
	struct freeze_filter *f = data;
	if (f->on_enable && calldata_bool(cd, "enabled")) {
		f->want_frozen = false;
		f->t = 0.0f;
		freeze_set(f, true);
	}
}

static void freeze_filter_add(void *data, obs_source_t *parent)
{
	UNUSED_PARAMETER(parent);
	struct freeze_filter *f = data;
	if (!f->hk_registered) {
		f->hk_registered = true;
		/* filters get their hotkeys on the parent's hotkey list, named after the filter */
		const char *fname = obs_source_get_name(f->self);
		struct dstr n1 = {0}, n2 = {0}, n3 = {0}, d1 = {0}, d2 = {0}, d3 = {0};
		dstr_printf(&n1, "myobs_freeze.toggle.%s", fname);
		dstr_printf(&n2, "myobs_freeze.on.%s", fname);
		dstr_printf(&n3, "myobs_freeze.off.%s", fname);
		dstr_printf(&d1, "%s: %s", fname, obs_module_text("Freeze.Toggle"));
		dstr_printf(&d2, "%s: %s", fname, obs_module_text("Freeze.On"));
		dstr_printf(&d3, "%s: %s", fname, obs_module_text("Freeze.Off"));
		f->hk_toggle = obs_hotkey_register_source(parent, n1.array, d1.array, hk_toggle, f);
		f->hk_pair = obs_hotkey_pair_register_source(parent, n2.array, d2.array, n3.array, d3.array, hk_freeze,
							     hk_unfreeze, f, f);
		dstr_free(&n1);
		dstr_free(&n2);
		dstr_free(&n3);
		dstr_free(&d1);
		dstr_free(&d2);
		dstr_free(&d3);
	}
}

static void *freeze_create(obs_data_t *settings, obs_source_t *source)
{
	struct freeze_filter *f = bzalloc(sizeof(*f));
	f->self = source;
	obs_enter_graphics();
	f->frozen_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->live_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	signal_handler_connect(obs_source_get_signal_handler(source), "enable", enable_changed, f);
	freeze_update(f, settings);
	if (f->on_enable && obs_source_enabled(source))
		freeze_set(f, true);
	return f;
}

static void freeze_destroy(void *data)
{
	struct freeze_filter *f = data;
	signal_handler_disconnect(obs_source_get_signal_handler(f->self), "enable", enable_changed, f);
	if (f->hk_registered) {
		obs_hotkey_unregister(f->hk_toggle);
		obs_hotkey_pair_unregister(f->hk_pair);
	}
	obs_enter_graphics();
	gs_texrender_destroy(f->frozen_tr);
	gs_texrender_destroy(f->live_tr);
	obs_leave_graphics();
	bfree(f);
}

static void freeze_tick(void *data, float seconds)
{
	struct freeze_filter *f = data;
	if (myobs_src_test_mode() && f->test_t < 3.0f && (f->test_t += seconds) >= 3.0f) {
		blog(LOG_INFO, "[myobs-sources] test: freezing %s", obs_source_get_name(f->self));
		freeze_set(f, true);
	}
	const float target = f->want_frozen ? 1.0f : 0.0f;
	if (f->t != target) {
		const float step = f->fade > 0.0f ? seconds / f->fade : 1.0f;
		if (f->t < target)
			f->t = f->t + step > target ? target : f->t + step;
		else
			f->t = f->t - step < target ? target : f->t - step;
	}
	if (f->want_frozen && f->t >= 1.0f && f->duration > 0.0f) {
		f->held += seconds;
		if (f->held >= f->duration)
			f->want_frozen = false;
	}
}

static bool render_input(struct freeze_filter *f, gs_texrender_t *tr, uint32_t cx, uint32_t cy)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, cx, cy))
		return false;
	if (!obs_source_process_filter_begin(f->self, GS_RGBA, OBS_NO_DIRECT_RENDERING)) {
		gs_texrender_end(tr);
		return false;
	}
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	obs_source_process_filter_end(f->self, obs_get_base_effect(OBS_EFFECT_DEFAULT), cx, cy);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

static bool is_hdr(obs_source_t *target)
{
	return target && myobs_src_space(target) == GS_CS_709_EXTENDED;
}

static void release_tr(gs_texrender_t **tr)
{
	gs_texrender_destroy(*tr);
	*tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
}

static void freeze_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct freeze_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->self);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || is_hdr(target)) {
		obs_source_skip_video_filter(f->self);
		return;
	}

	if (f->capture_pending) {
		f->capture_pending = false;
		f->have_frozen = render_input(f, f->frozen_tr, cx, cy);
		f->frozen_cx = cx;
		f->frozen_cy = cy;
	}

	if (f->t <= 0.0f || !f->have_frozen) {
		/* back to live: the frozen frame and the fade target are not needed until the next freeze */
		if (f->have_frozen && !f->want_frozen && !f->capture_pending) {
			f->have_frozen = false;
			release_tr(&f->frozen_tr);
			release_tr(&f->live_tr);
		}
		obs_source_skip_video_filter(f->self);
		return;
	}

	gs_texture_t *frozen = gs_texrender_get_texture(f->frozen_tr);
	if (f->t >= 1.0f || f->frozen_cx != cx || f->frozen_cy != cy) {
		if (f->live_used) {
			f->live_used = false;
			release_tr(&f->live_tr);
		}
		myobs_src_draw(frozen, GS_CS_SRGB, 0, 0, f->frozen_cx, f->frozen_cy, f->frozen_cx, f->frozen_cy);
		return;
	}
	f->live_used = true;
	if (!render_input(f, f->live_tr, cx, cy)) {
		myobs_src_draw(frozen, GS_CS_SRGB, 0, 0, cx, cy, cx, cy);
		return;
	}
	/* smoothstep for a softer fade */
	const float s = f->t * f->t * (3.0f - 2.0f * f->t);
	myobs_src_draw_mix(gs_texrender_get_texture(f->live_tr), frozen, s, cx, cy);
}

static bool freeze_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct freeze_filter *f = data;
	freeze_set(f, !f->want_frozen);
	return false;
}

static obs_properties_t *freeze_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	p = obs_properties_add_int_slider(props, S_FADE, obs_module_text("Freeze.Fade"), 0, 5000, 10);
	obs_property_int_set_suffix(p, " ms");
	p = obs_properties_add_int(props, S_DURATION, obs_module_text("Freeze.Duration"), 0, 3600000, 100);
	obs_property_int_set_suffix(p, " ms");
	obs_property_set_long_description(p, obs_module_text("Freeze.Duration.Tip"));
	obs_properties_add_bool(props, S_ON_ENABLE, obs_module_text("Freeze.OnEnable"));
	obs_properties_add_button2(props, "freeze_toggle", obs_module_text("Freeze.Toggle"), freeze_clicked, data);
	obs_properties_add_text(props, "freeze_info", obs_module_text("Freeze.Info"), OBS_TEXT_INFO);
	return props;
}

static void freeze_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_FADE, 300);
	obs_data_set_default_int(settings, S_DURATION, 0);
	obs_data_set_default_bool(settings, S_ON_ENABLE, false);
}

struct obs_source_info myobs_freeze_filter = {
	.id = "myobs_freeze_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = freeze_get_name,
	.create = freeze_create,
	.destroy = freeze_destroy,
	.update = freeze_update,
	.get_defaults = freeze_defaults,
	.get_properties = freeze_properties,
	.video_tick = freeze_tick,
	.video_render = freeze_render,
	.filter_add = freeze_filter_add,
};
