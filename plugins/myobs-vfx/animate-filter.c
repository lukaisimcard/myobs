/*
 * myobs Animate filter: moves, scales, rotates and fades a source with a preset
 * (bounce, float, pulse, spin, ...) or custom keyframes. Plays as a loop, once on a
 * hotkey/button, or once when the source is shown.
 */

#include "vfx-common.h"

enum anim_preset {
	AP_BOUNCE,
	AP_FLOAT,
	AP_PULSE,
	AP_HEARTBEAT,
	AP_SPIN,
	AP_COIN,
	AP_SWING,
	AP_WOBBLE,
	AP_SHAKE,
	AP_BLINK,
	AP_POP_IN,
	AP_SLIDE_IN,
	AP_CUSTOM,
};

enum anim_trigger { TRIG_LOOP, TRIG_HOTKEY, TRIG_SHOW };
enum anim_pivot { PIV_CENTER, PIV_BOTTOM, PIV_TOP };

struct anim_pose {
	float x, y;   /* px offset */
	float sx, sy; /* scale */
	float rot;    /* deg */
	float op;     /* 0..1 */
};

#define MAX_KEYS 32
struct anim_key {
	float t;
	struct anim_pose p;
};

struct animate_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_opacity, *p_shade;
	gs_texrender_t *tr;
	obs_hotkey_id hk;

	/* settings */
	int preset;
	int trigger;
	int pivot;
	int easing;
	float duration;
	float amount; /* px for movement presets */
	float strength; /* 0..1 general intensity */
	int repeats;
	uint32_t pad;
	struct anim_key keys[MAX_KEYS];
	int num_keys;

	/* state */
	volatile bool want_play;
	bool playing;
	bool was_showing;
	float time;
	uint32_t cx, cy;
};

static const char *anim_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("Animate");
}

static void pose_identity(struct anim_pose *p)
{
	p->x = p->y = 0.0f;
	p->sx = p->sy = 1.0f;
	p->rot = 0.0f;
	p->op = 1.0f;
}

/* Custom keyframes, one per line or separated by ';':
 *   time: x y scale rotation opacity
 * time in 0..1 (or %), values may be omitted from the right (they keep the previous key's). */
static void parse_keys(struct animate_filter *f, const char *text)
{
	f->num_keys = 0;
	if (!text)
		return;
	struct anim_pose prev;
	pose_identity(&prev);

	const char *s = text;
	while (*s && f->num_keys < MAX_KEYS) {
		const char *end = s;
		while (*end && *end != '\n' && *end != ';')
			end++;
		char line[256];
		size_t len = (size_t)(end - s);
		if (len >= sizeof(line))
			len = sizeof(line) - 1;
		memcpy(line, s, len);
		line[len] = 0;
		s = *end ? end + 1 : end;

		for (char *c = line; *c; c++)
			if (*c == ',' || *c == ':' || *c == '%')
				*c = ' ';

		float v[6];
		int n = sscanf(line, "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
		if (n < 1)
			continue;
		struct anim_key *k = &f->keys[f->num_keys];
		k->t = v[0] > 1.0f ? v[0] / 100.0f : v[0];
		k->p = prev;
		if (n > 1)
			k->p.x = v[1];
		if (n > 2)
			k->p.y = v[2];
		if (n > 3)
			k->p.sx = k->p.sy = v[3];
		if (n > 4)
			k->p.rot = v[4];
		if (n > 5)
			k->p.op = vfx_clamp01(v[5]);
		prev = k->p;
		f->num_keys++;
	}
	/* sort by time (insertion sort, tiny list) */
	for (int i = 1; i < f->num_keys; i++) {
		struct anim_key k = f->keys[i];
		int j = i - 1;
		while (j >= 0 && f->keys[j].t > k.t) {
			f->keys[j + 1] = f->keys[j];
			j--;
		}
		f->keys[j + 1] = k;
	}
}

static void anim_update(void *data, obs_data_t *s)
{
	struct animate_filter *f = data;
	const int old_trigger = f->trigger;
	f->preset = (int)obs_data_get_int(s, "preset");
	f->trigger = (int)obs_data_get_int(s, "trigger");
	f->pivot = (int)obs_data_get_int(s, "pivot");
	f->easing = (int)obs_data_get_int(s, "easing");
	f->duration = (float)obs_data_get_double(s, "duration");
	if (f->duration < 0.05f)
		f->duration = 0.05f;
	f->amount = (float)obs_data_get_double(s, "amount");
	f->strength = (float)obs_data_get_double(s, "strength") / 100.0f;
	f->repeats = (int)obs_data_get_int(s, "repeats");
	f->pad = (uint32_t)obs_data_get_int(s, "padding");
	parse_keys(f, obs_data_get_string(s, "keyframes"));
	if (old_trigger != f->trigger) {
		f->playing = false;
		f->time = 0.0f;
	}
}

static void hk_play(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct animate_filter *f = data;
	if (pressed)
		f->want_play = true;
}

static void anim_destroy(void *data)
{
	struct animate_filter *f = data;
	obs_hotkey_unregister(f->hk);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->tr);
	obs_leave_graphics();
	bfree(f);
}

static void *anim_create(obs_data_t *settings, obs_source_t *context)
{
	struct animate_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	obs_enter_graphics();
	f->effect = vfx_load_effect("quad3d.effect");
	f->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (f->effect) {
		f->p_image = gs_effect_get_param_by_name(f->effect, "image");
		f->p_opacity = gs_effect_get_param_by_name(f->effect, "opacity");
		f->p_shade = gs_effect_get_param_by_name(f->effect, "shade");
	}
	obs_leave_graphics();
	if (!f->effect) {
		anim_destroy(f);
		return NULL;
	}
	f->hk = obs_hotkey_register_source(context, "myobs_vfx.animate_play", obs_module_text("Animate.Hotkey"),
					   hk_play, f);
	anim_update(f, settings);
	return f;
}

/* ------------------------------------------------------------------------- */
/* presets: p is the phase 0..1 of one cycle */

static float tri_wave(float p)
{
	return 1.0f - fabsf(2.0f * p - 1.0f);
}

static void lerp_pose(struct anim_pose *o, const struct anim_pose *a, const struct anim_pose *b, float t)
{
	o->x = a->x + (b->x - a->x) * t;
	o->y = a->y + (b->y - a->y) * t;
	o->sx = a->sx + (b->sx - a->sx) * t;
	o->sy = a->sy + (b->sy - a->sy) * t;
	o->rot = a->rot + (b->rot - a->rot) * t;
	o->op = a->op + (b->op - a->op) * t;
}

static void eval_custom(struct animate_filter *f, float p, struct anim_pose *o)
{
	if (!f->num_keys) {
		pose_identity(o);
		return;
	}
	if (p <= f->keys[0].t) {
		*o = f->keys[0].p;
		return;
	}
	for (int i = 0; i + 1 < f->num_keys; i++) {
		const struct anim_key *a = &f->keys[i], *b = &f->keys[i + 1];
		if (p <= b->t) {
			const float span = b->t - a->t;
			const float t = span > 1e-5f ? (p - a->t) / span : 1.0f;
			lerp_pose(o, &a->p, &b->p, vfx_ease(f->easing, t));
			return;
		}
	}
	*o = f->keys[f->num_keys - 1].p;
}

static void eval_preset(struct animate_filter *f, float p, struct anim_pose *o)
{
	const float k = f->strength;
	const float A = f->amount;
	const float tau = 2.0f * (float)M_PI;
	pose_identity(o);

	switch (f->preset) {
	case AP_BOUNCE: {
		/* ballistic hop with squash on landing */
		const float h = 4.0f * p * (1.0f - p);
		o->y = -A * h;
		const float squash = fmaxf(0.0f, 1.0f - h * 5.0f) * 0.18f * k;
		o->sx = 1.0f + squash;
		o->sy = 1.0f - squash;
		break;
	}
	case AP_FLOAT:
		o->y = -A * 0.5f * sinf(p * tau);
		o->x = A * 0.15f * sinf(p * tau * 0.5f + 1.0f);
		o->rot = 3.0f * k * sinf(p * tau + 0.8f);
		break;
	case AP_PULSE: {
		const float s = 1.0f + 0.12f * k * (0.5f - 0.5f * cosf(p * tau));
		o->sx = o->sy = s;
		break;
	}
	case AP_HEARTBEAT: {
		/* two quick beats then rest */
		float b = 0.0f;
		if (p < 0.15f)
			b = sinf(p / 0.15f * (float)M_PI);
		else if (p > 0.22f && p < 0.4f)
			b = 0.7f * sinf((p - 0.22f) / 0.18f * (float)M_PI);
		o->sx = o->sy = 1.0f + 0.15f * k * b;
		break;
	}
	case AP_SPIN:
		o->rot = 360.0f * p;
		break;
	case AP_COIN:
		/* fake 3D flip around the vertical axis */
		o->sx = cosf(p * tau);
		break;
	case AP_SWING:
		o->rot = 20.0f * k * sinf(p * tau);
		break;
	case AP_WOBBLE: {
		const float w = sinf(p * tau * 2.0f);
		o->sx = 1.0f + 0.08f * k * w;
		o->sy = 1.0f - 0.08f * k * w;
		o->rot = 2.0f * k * sinf(p * tau);
		break;
	}
	case AP_SHAKE: {
		/* layered sines: looks random but loops cleanly */
		o->x = A * 0.25f * (sinf(p * tau * 7.0f) * 0.6f + sinf(p * tau * 13.0f + 1.7f) * 0.4f);
		o->y = A * 0.25f * (sinf(p * tau * 9.0f + 0.5f) * 0.6f + sinf(p * tau * 11.0f + 2.3f) * 0.4f);
		o->rot = 4.0f * k * sinf(p * tau * 5.0f + 0.9f);
		break;
	}
	case AP_BLINK:
		o->op = 1.0f - k * tri_wave(p);
		break;
	case AP_POP_IN: {
		const float e = vfx_ease(VFX_EASE_OUT_BACK, vfx_clamp01(p * 1.6f));
		o->sx = o->sy = e;
		o->op = vfx_clamp01(p * 5.0f);
		break;
	}
	case AP_SLIDE_IN: {
		const float e = vfx_ease(f->easing, vfx_clamp01(p * 1.25f));
		o->x = -A * 3.0f * (1.0f - e);
		o->op = vfx_clamp01(p * 3.0f);
		break;
	}
	case AP_CUSTOM:
		eval_custom(f, p, o);
		break;
	}
}

/* entrance presets end at rest; everything else is a cycle */
static bool preset_is_entrance(int preset)
{
	return preset == AP_POP_IN || preset == AP_SLIDE_IN;
}

/* ------------------------------------------------------------------------- */

static void anim_tick(void *data, float seconds)
{
	struct animate_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;

	if (f->trigger == TRIG_SHOW) {
		obs_source_t *parent = obs_filter_get_parent(f->context);
		const bool showing = parent && obs_source_showing(parent);
		if (showing && !f->was_showing)
			f->want_play = true;
		f->was_showing = showing;
	}

	if (f->want_play) {
		f->want_play = false;
		f->playing = true;
		f->time = 0.0f;
	}

	if (f->trigger == TRIG_LOOP) {
		f->playing = true;
		f->time = fmodf(f->time + seconds, f->duration * 1000.0f);
	} else if (f->playing) {
		f->time += seconds;
		const int reps = f->repeats < 1 ? 1 : f->repeats;
		if (f->time >= f->duration * (float)reps)
			f->playing = false;
	}
}

static void anim_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct animate_filter *f = data;

	struct anim_pose pose;
	if (f->playing) {
		const float p = fmodf(f->time, f->duration) / f->duration;
		eval_preset(f, p, &pose);
	} else {
		pose_identity(&pose);
		/* hidden until triggered for entrance animations that run on show */
		if (f->trigger == TRIG_SHOW && preset_is_entrance(f->preset) && !f->was_showing)
			pose.op = 0.0f;
	}

	const bool identity = pose.x == 0.0f && pose.y == 0.0f && pose.sx == 1.0f && pose.sy == 1.0f &&
			      pose.rot == 0.0f && pose.op >= 1.0f;
	if (!f->cx || !f->cy || (identity && !f->pad)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	gs_texture_t *tex = vfx_render_input(f->context, f->tr, f->cx, f->cy);
	if (!tex)
		return;
	if (pose.op <= 0.001f || fabsf(pose.sx) < 1e-4f || fabsf(pose.sy) < 1e-4f)
		return;

	const float w = (float)f->cx, h = (float)f->cy, pad = (float)f->pad;
	float py = h * 0.5f;
	if (f->pivot == PIV_BOTTOM)
		py = h;
	else if (f->pivot == PIV_TOP)
		py = 0.0f;

	gs_effect_set_texture(f->p_image, tex);
	gs_effect_set_float(f->p_opacity, pose.op);
	gs_effect_set_float(f->p_shade, 1.0f);

	const enum gs_cull_mode cull = gs_get_cull_mode();
	gs_set_cull_mode(GS_NEITHER);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f(pad + w * 0.5f + pose.x, pad + py + pose.y, 0.0f);
	gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, VFX_RAD(pose.rot));
	gs_matrix_scale3f(pose.sx, pose.sy, 1.0f);
	gs_matrix_translate3f(-w * 0.5f, -py, 0.0f);
	while (gs_effect_loop(f->effect, "Draw"))
		gs_draw_sprite(tex, 0, f->cx, f->cy);
	gs_matrix_pop();
	gs_blend_state_pop();
	gs_set_cull_mode(cull);
}

static uint32_t anim_width(void *data)
{
	struct animate_filter *f = data;
	return f->cx ? f->cx + 2 * f->pad : 0;
}

static uint32_t anim_height(void *data)
{
	struct animate_filter *f = data;
	return f->cy ? f->cy + 2 * f->pad : 0;
}

static bool btn_play(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct animate_filter *f = data;
	f->want_play = true;
	return false;
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const bool custom = obs_data_get_int(s, "preset") == AP_CUSTOM;
	const int trig = (int)obs_data_get_int(s, "trigger");
	obs_property_set_visible(obs_properties_get(props, "keyframes"), custom);
	obs_property_set_visible(obs_properties_get(props, "keyframes_help"), custom);
	obs_property_set_visible(obs_properties_get(props, "repeats"), trig != TRIG_LOOP);
	obs_property_set_visible(obs_properties_get(props, "play"), trig != TRIG_LOOP);
	obs_property_set_visible(obs_properties_get(props, "hotkey_info"), trig == TRIG_HOTKEY);
	return true;
}

static obs_properties_t *anim_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, "preset", obs_module_text("Animate.Preset"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Animate.Bounce"), AP_BOUNCE);
	obs_property_list_add_int(p, obs_module_text("Animate.Float"), AP_FLOAT);
	obs_property_list_add_int(p, obs_module_text("Animate.Pulse"), AP_PULSE);
	obs_property_list_add_int(p, obs_module_text("Animate.Heartbeat"), AP_HEARTBEAT);
	obs_property_list_add_int(p, obs_module_text("Animate.Spin"), AP_SPIN);
	obs_property_list_add_int(p, obs_module_text("Animate.Coin"), AP_COIN);
	obs_property_list_add_int(p, obs_module_text("Animate.Swing"), AP_SWING);
	obs_property_list_add_int(p, obs_module_text("Animate.Wobble"), AP_WOBBLE);
	obs_property_list_add_int(p, obs_module_text("Animate.Shake"), AP_SHAKE);
	obs_property_list_add_int(p, obs_module_text("Animate.Blink"), AP_BLINK);
	obs_property_list_add_int(p, obs_module_text("Animate.PopIn"), AP_POP_IN);
	obs_property_list_add_int(p, obs_module_text("Animate.SlideIn"), AP_SLIDE_IN);
	obs_property_list_add_int(p, obs_module_text("Animate.Custom"), AP_CUSTOM);
	obs_property_set_modified_callback(p, preset_modified);

	p = obs_properties_add_list(props, "trigger", obs_module_text("Animate.Trigger"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Animate.Trigger.Loop"), TRIG_LOOP);
	obs_property_list_add_int(p, obs_module_text("Animate.Trigger.Hotkey"), TRIG_HOTKEY);
	obs_property_list_add_int(p, obs_module_text("Animate.Trigger.Show"), TRIG_SHOW);
	obs_property_set_modified_callback(p, preset_modified);

	p = obs_properties_add_float_slider(props, "duration", obs_module_text("Animate.Duration"), 0.1, 20.0, 0.05);
	obs_property_float_set_suffix(p, " s");
	obs_properties_add_int(props, "repeats", obs_module_text("Animate.Repeats"), 1, 100, 1);
	p = obs_properties_add_float_slider(props, "amount", obs_module_text("Animate.Amount"), 0.0, 1000.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(props, "strength", obs_module_text("Animate.Strength"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_list(props, "pivot", obs_module_text("Animate.Pivot"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Animate.Pivot.Center"), PIV_CENTER);
	obs_property_list_add_int(p, obs_module_text("Animate.Pivot.Bottom"), PIV_BOTTOM);
	obs_property_list_add_int(p, obs_module_text("Animate.Pivot.Top"), PIV_TOP);

	vfx_add_easing_list(props, "easing");
	obs_properties_add_text(props, "keyframes", obs_module_text("Animate.Keyframes"), OBS_TEXT_MULTILINE);
	obs_properties_add_text(props, "keyframes_help", obs_module_text("Animate.Keyframes.Help"), OBS_TEXT_INFO);

	p = obs_properties_add_int(props, "padding", obs_module_text("Animate.Padding"), 0, 2000, 1);
	obs_property_int_set_suffix(p, " px");
	obs_property_set_long_description(p, obs_module_text("Animate.Padding.Desc"));

	obs_properties_add_button2(props, "play", obs_module_text("Animate.Play"), btn_play, data);
	obs_properties_add_text(props, "hotkey_info", obs_module_text("Animate.HotkeyInfo"), OBS_TEXT_INFO);
	return props;
}

static void anim_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "preset", AP_FLOAT);
	obs_data_set_default_int(s, "trigger", TRIG_LOOP);
	obs_data_set_default_double(s, "duration", 2.0);
	obs_data_set_default_int(s, "repeats", 1);
	obs_data_set_default_double(s, "amount", 40.0);
	obs_data_set_default_double(s, "strength", 100.0);
	obs_data_set_default_int(s, "pivot", PIV_CENTER);
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_SINE);
	obs_data_set_default_int(s, "padding", 0);
	obs_data_set_default_string(s, "keyframes", "0: 0 0 1 0 1\n0.5: 0 -40 1.1 10 1\n1: 0 0 1 0 1");
}

struct obs_source_info myobs_animate_filter = {
	.id = "myobs_animate_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = anim_name,
	.create = anim_create,
	.destroy = anim_destroy,
	.update = anim_update,
	.video_tick = anim_tick,
	.video_render = anim_render,
	.get_width = anim_width,
	.get_height = anim_height,
	.get_properties = anim_properties,
	.get_defaults = anim_defaults,
};
