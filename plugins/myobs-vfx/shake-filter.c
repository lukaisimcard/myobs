/*
 * myobs Shake / Zoom punch filter
 *
 * Hotkey (or button) triggered camera shake and zoom punch with a decay, plus
 * an optional constant subtle "handheld" sway. The source is re-drawn with a
 * 2D transform inside its own bounds, with automatic overscan so the edges of
 * the source never become visible.
 *
 * React to audio: beats of a chosen audio source (music, mic) trigger the shake and/or the
 * zoom punch, and the level can drive a continuous wobble and zoom pulse.
 */

#include "vfx-common.h"
#include "vfx-audio.h"

struct shake_filter {
	obs_source_t *context;
	gs_texrender_t *tr_in, *tr_out;
	obs_hotkey_id hk_shake, hk_punch, hk_both;

	/* settings */
	float strength;  /* px */
	float rotation;  /* deg */
	float frequency; /* Hz */
	float duration;  /* s */
	float zoom;      /* fraction, 0.2 = +20% */
	float zoom_duration;
	float zoom_attack;
	int zoom_easing;
	float handheld; /* 0..1 */
	bool overscan;

	/* audio react */
	struct vfx_audio audio;
	bool beat_shake, beat_punch;
	float ar_amount, ar_wobble, ar_pulse, ar_value;
	float shake_amp, punch_amp;

	/* triggers from the hotkey thread, consumed in tick */
	volatile bool want_shake, want_punch;

	/* state */
	bool shaking, punching;
	float shake_t, punch_t, time;
	float phase[6];

	/* per frame result */
	float off_x, off_y, rot, scale;
};

static const char *shake_get_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("Shake");
}

static void shake_update(void *data, obs_data_t *s)
{
	struct shake_filter *f = data;
	f->strength = (float)obs_data_get_double(s, "strength");
	f->rotation = (float)obs_data_get_double(s, "rotation");
	f->frequency = (float)obs_data_get_double(s, "frequency");
	f->duration = (float)obs_data_get_double(s, "duration");
	f->zoom = (float)obs_data_get_double(s, "zoom") / 100.0f;
	f->zoom_duration = (float)obs_data_get_double(s, "zoom_duration");
	f->zoom_attack = (float)obs_data_get_double(s, "zoom_attack");
	f->zoom_easing = (int)obs_data_get_int(s, "zoom_easing");
	f->handheld = (float)obs_data_get_double(s, "handheld") / 100.0f;
	f->overscan = obs_data_get_bool(s, "overscan");

	f->beat_shake = obs_data_get_bool(s, "ar_beat_shake");
	f->beat_punch = obs_data_get_bool(s, "ar_beat_punch");
	f->ar_amount = (float)obs_data_get_double(s, "ar_amount") / 100.0f;
	f->ar_wobble = (float)obs_data_get_double(s, "ar_wobble") / 100.0f;
	f->ar_pulse = (float)obs_data_get_double(s, "ar_pulse") / 100.0f;
	vfx_audio_update(&f->audio, s);
}

static void hk_shake(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct shake_filter *f = data;
	if (pressed)
		f->want_shake = true;
}

static void hk_punch(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct shake_filter *f = data;
	if (pressed)
		f->want_punch = true;
}

static void hk_both(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct shake_filter *f = data;
	if (pressed) {
		f->want_shake = true;
		f->want_punch = true;
	}
}

static void *shake_create(obs_data_t *settings, obs_source_t *context)
{
	struct shake_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	f->scale = 1.0f;
	f->shake_amp = f->punch_amp = 1.0f;
	vfx_audio_init(&f->audio);

	obs_enter_graphics();
	f->tr_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	f->hk_shake = obs_hotkey_register_source(context, "myobs_vfx.shake", obs_module_text("Shake.HotkeyShake"),
						 hk_shake, f);
	f->hk_punch = obs_hotkey_register_source(context, "myobs_vfx.zoom_punch",
						 obs_module_text("Shake.HotkeyPunch"), hk_punch, f);
	f->hk_both = obs_hotkey_register_source(context, "myobs_vfx.shake_punch", obs_module_text("Shake.HotkeyBoth"),
						hk_both, f);

	shake_update(f, settings);
	return f;
}

static void shake_destroy(void *data)
{
	struct shake_filter *f = data;
	obs_hotkey_unregister(f->hk_shake);
	obs_hotkey_unregister(f->hk_punch);
	obs_hotkey_unregister(f->hk_both);
	vfx_audio_free(&f->audio);

	obs_enter_graphics();
	gs_texrender_destroy(f->tr_in);
	gs_texrender_destroy(f->tr_out);
	obs_leave_graphics();
	bfree(f);
}

static float rnd_phase(void)
{
	return (float)rand() / (float)RAND_MAX * 2.0f * (float)M_PI;
}

static void shake_tick(void *data, float seconds)
{
	struct shake_filter *f = data;

	if (f->want_shake || f->want_punch) /* hotkey or button: full strength */
		f->shake_amp = f->punch_amp = 1.0f;

	const bool beat = vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (beat && f->beat_shake && !f->want_shake) {
		f->want_shake = true;
		f->shake_amp = f->ar_amount;
	}
	if (beat && f->beat_punch && !f->want_punch) {
		f->want_punch = true;
		f->punch_amp = f->ar_amount;
	}

	if (f->want_shake) {
		f->want_shake = false;
		f->shaking = true;
		f->shake_t = 0.0f;
		for (int i = 0; i < 6; i++)
			f->phase[i] = rnd_phase();
	}
	if (f->want_punch) {
		f->want_punch = false;
		f->punching = true;
		f->punch_t = 0.0f;
	}

	f->time += seconds;
	if (f->time > 3600.0f)
		f->time -= 3600.0f;

	float ox = 0.0f, oy = 0.0f, rot = 0.0f, scale = 1.0f;
	const float tw = 2.0f * (float)M_PI;

	if (f->shaking) {
		f->shake_t += seconds;
		const float dur = fmaxf(f->duration, 0.01f);
		if (f->shake_t >= dur) {
			f->shaking = false;
		} else {
			const float env = f->shake_amp * powf(1.0f - f->shake_t / dur, 2.0f);
			const float t = f->shake_t * f->frequency * tw;
			ox += f->strength * env * (0.65f * sinf(t + f->phase[0]) + 0.35f * sinf(t * 2.31f + f->phase[1]));
			oy += f->strength * env *
			      (0.65f * sinf(t * 1.13f + f->phase[2]) + 0.35f * sinf(t * 2.73f + f->phase[3]));
			rot += f->rotation * env * (0.7f * sinf(t * 0.91f + f->phase[4]) + 0.3f * sinf(t * 1.97f + f->phase[5]));
		}
	}

	if (f->punching) {
		f->punch_t += seconds;
		const float attack = fmaxf(f->zoom_attack, 0.001f);
		const float total = attack + fmaxf(f->zoom_duration, 0.01f);
		float amount;
		if (f->punch_t >= total) {
			f->punching = false;
			amount = 0.0f;
		} else if (f->punch_t < attack) {
			amount = vfx_ease(VFX_EASE_OUT_CUBIC, f->punch_t / attack);
		} else {
			amount = 1.0f - vfx_ease(f->zoom_easing, (f->punch_t - attack) / (total - attack));
		}
		scale *= 1.0f + f->zoom * f->punch_amp * amount;
	}

	/* continuous: level (or the beat kick) drives a wobble and a zoom pulse */
	if (f->ar_value > 0.0f && (f->ar_wobble > 0.0f || f->ar_pulse > 0.0f)) {
		const float v = f->ar_value;
		const float t = f->time * f->frequency * tw;
		const float w = f->ar_wobble * v;
		ox += f->strength * w * (0.6f * sinf(t * 0.97f + 0.3f) + 0.4f * sinf(t * 2.17f + 1.9f));
		oy += f->strength * w * (0.6f * sinf(t * 1.21f + 2.2f) + 0.4f * sinf(t * 2.61f + 0.8f));
		rot += f->rotation * w * sinf(t * 0.83f + 1.3f);
		scale *= 1.0f + f->zoom * f->ar_pulse * v;
	}

	if (f->handheld > 0.0f) {
		const float t = f->time;
		ox += f->handheld * 12.0f * (sinf(t * 0.73f) * 0.6f + sinf(t * 1.71f + 1.0f) * 0.4f);
		oy += f->handheld * 9.0f * (sinf(t * 0.61f + 2.0f) * 0.6f + sinf(t * 1.37f + 0.5f) * 0.4f);
		rot += f->handheld * 0.6f * sinf(t * 0.53f + 0.7f);
	}

	f->off_x = ox;
	f->off_y = oy;
	f->rot = rot;
	f->scale = scale;
}

static void shake_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct shake_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	const bool idle = f->off_x == 0.0f && f->off_y == 0.0f && f->rot == 0.0f && f->scale == 1.0f;
	if (!cx || !cy || idle) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	gs_texture_t *tex = vfx_render_input(f->context, f->tr_in, cx, cy);
	if (!tex)
		return;

	float scale = f->scale;
	if (f->overscan) {
		/* enough zoom to cover the offset and the rotated corners */
		const float w = (float)cx, h = (float)cy;
		const float r = fabsf(VFX_RAD(f->rot));
		const float need_x = (w * cosf(r) + h * sinf(r) + 2.0f * fabsf(f->off_x)) / w;
		const float need_y = (w * sinf(r) + h * cosf(r) + 2.0f * fabsf(f->off_y)) / h;
		const float need = fmaxf(need_x, need_y);
		if (scale < need)
			scale = need;
	}

	gs_texrender_reset(f->tr_out);
	if (!gs_texrender_begin(f->tr_out, cx, cy))
		return;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

	gs_matrix_push();
	gs_matrix_translate3f((float)cx * 0.5f + f->off_x, (float)cy * 0.5f + f->off_y, 0.0f);
	gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, VFX_RAD(f->rot));
	gs_matrix_scale3f(scale, scale, 1.0f);
	gs_matrix_translate3f(-(float)cx * 0.5f, -(float)cy * 0.5f, 0.0f);
	vfx_draw_texture(tex, cx, cy);
	gs_matrix_pop();

	gs_texrender_end(f->tr_out);

	vfx_draw_texture(gs_texrender_get_texture(f->tr_out), cx, cy);
}

static bool btn_shake(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct shake_filter *f = data;
	if (f)
		f->want_shake = true;
	return false;
}

static bool btn_punch(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct shake_filter *f = data;
	if (f)
		f->want_punch = true;
	return false;
}

static void shake_audio_props(obs_properties_t *g)
{
	obs_property_t *p;
	obs_properties_add_bool(g, "ar_beat_shake", obs_module_text("Shake.BeatShake"));
	obs_properties_add_bool(g, "ar_beat_punch", obs_module_text("Shake.BeatPunch"));
	p = obs_properties_add_float_slider(g, "ar_amount", obs_module_text("Shake.BeatAmount"), 0.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "ar_wobble", obs_module_text("Shake.AudioWobble"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "ar_pulse", obs_module_text("Shake.AudioPulse"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
}

static obs_properties_t *shake_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_t *g;
	obs_property_t *p;

	g = obs_properties_create();
	p = obs_properties_add_float_slider(g, "strength", obs_module_text("Shake.Strength"), 0.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(g, "rotation", obs_module_text("Shake.Rotation"), 0.0, 20.0, 0.1);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(g, "frequency", obs_module_text("Shake.Frequency"), 1.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, " Hz");
	p = obs_properties_add_float_slider(g, "duration", obs_module_text("Shake.Duration"), 0.05, 5.0, 0.05);
	obs_property_float_set_suffix(p, " s");
	obs_properties_add_button2(g, "test_shake", obs_module_text("Shake.TestShake"), btn_shake, data);
	obs_properties_add_group(props, "grp_shake", obs_module_text("Shake.GroupShake"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	p = obs_properties_add_float_slider(g, "zoom", obs_module_text("Shake.Zoom"), 0.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "zoom_attack", obs_module_text("Shake.ZoomAttack"), 0.0, 1.0, 0.01);
	obs_property_float_set_suffix(p, " s");
	p = obs_properties_add_float_slider(g, "zoom_duration", obs_module_text("Shake.ZoomDuration"), 0.05, 5.0,
					    0.05);
	obs_property_float_set_suffix(p, " s");
	vfx_add_easing_list(g, "zoom_easing");
	obs_properties_add_button2(g, "test_punch", obs_module_text("Shake.TestPunch"), btn_punch, data);
	obs_properties_add_group(props, "grp_punch", obs_module_text("Shake.GroupPunch"), OBS_GROUP_NORMAL, g);

	p = obs_properties_add_float_slider(props, "handheld", obs_module_text("Shake.Handheld"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_bool(props, "overscan", obs_module_text("Shake.Overscan"));
	vfx_audio_add_properties(props, shake_audio_props);
	obs_properties_add_text(props, "hotkey_info", obs_module_text("Shake.HotkeyInfo"), OBS_TEXT_INFO);
	return props;
}

static void shake_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "strength", 30.0);
	obs_data_set_default_double(s, "rotation", 2.0);
	obs_data_set_default_double(s, "frequency", 14.0);
	obs_data_set_default_double(s, "duration", 0.6);
	obs_data_set_default_double(s, "zoom", 25.0);
	obs_data_set_default_double(s, "zoom_attack", 0.06);
	obs_data_set_default_double(s, "zoom_duration", 0.5);
	obs_data_set_default_int(s, "zoom_easing", VFX_EASE_OUT_CUBIC);
	obs_data_set_default_double(s, "handheld", 0.0);
	obs_data_set_default_bool(s, "overscan", true);

	vfx_audio_defaults(s);
	obs_data_set_default_bool(s, "ar_beat_shake", false);
	obs_data_set_default_bool(s, "ar_beat_punch", true);
	obs_data_set_default_double(s, "ar_amount", 60.0);
	obs_data_set_default_double(s, "ar_wobble", 0.0);
	obs_data_set_default_double(s, "ar_pulse", 0.0);
}

struct obs_source_info myobs_shake_filter = {
	.id = "myobs_shake_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = shake_get_name,
	.create = shake_create,
	.destroy = shake_destroy,
	.update = shake_update,
	.video_tick = shake_tick,
	.video_render = shake_render,
	.get_properties = shake_properties,
	.get_defaults = shake_defaults,
};
