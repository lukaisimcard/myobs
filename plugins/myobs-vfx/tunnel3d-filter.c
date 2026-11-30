/*
 * myobs VFX: Tunnel / Kaleido 3D
 *
 * Turns the source into a 3D space you fly through: a round tunnel, a square corridor,
 * a layered 3D kaleidoscope, a vortex, a ray marched field of cubes and an infinite mirror
 * room. Everything is one full screen pass (no meshes), so it stays cheap at 1080p.
 * Optional portal: the original source floats in the middle of the tunnel.
 * Audio: speed boost, beat pulse and roll kick.
 */

#include "vfx-common.h"
#include "vfx-audio.h"
#include "vfx3d-common.h"

enum tunnel_mode {
	TM_ROUND,
	TM_SQUARE,
	TM_KALEIDO,
	TM_VORTEX,
	TM_CUBES,
	TM_MIRROR,
};

static const struct vfx3d_preset tunnel_presets[] = {
	{"Tunnel.P.Warp", "mode=0;speed=60;repeat_u=3;repeat_v=1;fog=40;glow=60"},
	{"Tunnel.P.Twist", "mode=0;speed=40;twist=150;roll_speed=20;repeat_u=2;fog=50"},
	{"Tunnel.P.Corridor", "mode=1;speed=35;repeat_u=1;repeat_v=1;fog=35;wander=30"},
	{"Tunnel.P.Kaleido", "mode=2;speed=40;segments=8;roll_speed=12;twist=60;glow=30"},
	{"Tunnel.P.Mandala", "mode=2;speed=20;segments=12;roll_speed=-6;twist=0;zoom=130"},
	{"Tunnel.P.Vortex", "mode=3;speed=50;swirl=150;fog=70;glow=80"},
	{"Tunnel.P.Cubes", "mode=4;speed=60;cube_size=55;fog=40;sway=40;glow=60;roll_speed=4"},
	{"Tunnel.P.CubeField", "mode=4;speed=30;cube_size=35;fog=25;sway=70;glow=0"},
	{"Tunnel.P.Mirror", "mode=5;speed=25;shrink=75;glow=80;tint=4294967295"},
	{"Tunnel.P.Portal", "mode=0;speed=50;repeat_u=4;fog=60;portal=true;portal_size=40;glow=40"},
	{NULL, NULL},
};

struct tunnel3d {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_texrender_t *tr_in, *tr_out;
	struct vfx3d_debug dbg;
	struct vfx_audio audio;
	uint32_t cx, cy;

	int mode;
	float speed, roll, roll_speed, twist, repeat_u, repeat_v, segments, zoom, fog, glow;
	float cube_size, swirl, shrink, sway, center_x, center_y, wander, wander_speed, anim_speed;
	long long fog_color, tint;
	bool portal;
	float portal_size, portal_spin;
	float ar_speed, ar_pulse, ar_roll;

	float t, travel, roll_angle, pulse, ar_value, kick;
};

static const char *tunnel_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Tunnel3D");
}

static float pct(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k) / 100.0f;
}

static float dbl(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k);
}

static void tunnel_update(void *data, obs_data_t *s)
{
	struct tunnel3d *f = data;
	vfx3d_apply_preset_if_changed(s, tunnel_presets);
	f->mode = (int)obs_data_get_int(s, "mode");
	f->speed = pct(s, "speed");
	f->roll = dbl(s, "roll");
	f->roll_speed = dbl(s, "roll_speed");
	f->twist = pct(s, "twist");
	f->repeat_u = dbl(s, "repeat_u");
	f->repeat_v = dbl(s, "repeat_v");
	f->segments = dbl(s, "segments");
	f->zoom = pct(s, "zoom");
	f->fog = pct(s, "fog");
	f->glow = pct(s, "glow");
	f->cube_size = pct(s, "cube_size");
	f->swirl = pct(s, "swirl");
	f->shrink = pct(s, "shrink");
	f->sway = pct(s, "sway");
	f->center_x = pct(s, "center_x");
	f->center_y = pct(s, "center_y");
	f->wander = pct(s, "wander");
	f->wander_speed = dbl(s, "wander_speed");
	f->anim_speed = pct(s, "anim_speed");
	f->fog_color = obs_data_get_int(s, "fog_color");
	f->tint = obs_data_get_int(s, "tint");
	f->portal = obs_data_get_bool(s, "portal");
	f->portal_size = pct(s, "portal_size");
	f->portal_spin = dbl(s, "portal_spin");
	f->ar_speed = pct(s, "ar_speed");
	f->ar_pulse = pct(s, "ar_pulse");
	f->ar_roll = dbl(s, "ar_roll");
	vfx_audio_update(&f->audio, s);
}

static void tunnel_destroy(void *data)
{
	struct tunnel3d *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->tr_in);
	gs_texrender_destroy(f->tr_out);
	vfx3d_debug_free(&f->dbg);
	obs_leave_graphics();
	bfree(f);
}

static void *tunnel_create(obs_data_t *settings, obs_source_t *context)
{
	struct tunnel3d *f = bzalloc(sizeof(*f));
	f->context = context;
	vfx_audio_init(&f->audio);
	vfx3d_debug_init(&f->dbg);
	obs_enter_graphics();
	f->effect = vfx_load_effect("tunnel3d.effect");
	f->tr_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	if (!f->effect) {
		tunnel_destroy(f);
		return NULL;
	}
	tunnel_update(f, settings);
	return f;
}

static void tunnel_tick(void *data, float seconds)
{
	struct tunnel3d *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;
	vfx3d_debug_tick(&f->dbg, seconds);
	const bool beat = vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (!f->audio.enabled)
		f->ar_value = 0.0f;
	if (beat) {
		f->pulse = 1.0f;
		f->kick = 1.0f;
	}
	f->pulse = fmaxf(0.0f, f->pulse - seconds * 4.0f);
	f->kick = fmaxf(0.0f, f->kick - seconds * 2.5f);
	const float dt = seconds * f->anim_speed;
	f->t = fmodf(f->t + dt, 3600.0f);
	f->travel = fmodf(f->travel + dt * f->speed * (1.0f + f->ar_speed * f->ar_value * 3.0f), 4000.0f);
	f->roll_angle = fmodf(f->roll_angle + dt * f->roll_speed, 360.0f);
}

static void tunnel_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct tunnel3d *f = data;
	if (!f->cx || !f->cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	vfx3d_debug_begin(&f->dbg);
	gs_texture_t *tex = vfx_render_input(f->context, f->tr_in, f->cx, f->cy);
	if (!tex) {
		vfx3d_debug_end(&f->dbg, f->context, NULL, f->cx, f->cy);
		return;
	}

	const float aspect = (float)f->cx / (float)f->cy;
	const float ph = f->t * f->wander_speed * 2.0f * (float)M_PI;
	const float cxo = f->center_x * aspect * 0.5f + sinf(ph) * f->wander * 0.25f * aspect;
	const float cyo = f->center_y * 0.5f + sinf(ph * 1.37f + 1.0f) * f->wander * 0.2f;
	const float roll = f->roll + f->roll_angle + f->kick * f->ar_roll;
	const float pulse = f->pulse * f->ar_pulse;

	gs_texrender_reset(f->tr_out);
	if (gs_texrender_begin(f->tr_out, f->cx, f->cy)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_blend_state_push();
		const bool portal = f->portal && f->mode != TM_CUBES && f->mode != TM_MIRROR;

		if (portal) {
			/* the real source floats in the tunnel's mouth */
			const float s = f->portal_size * (1.0f + pulse * 0.1f);
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			gs_matrix_push();
			gs_matrix_translate3f((float)f->cx * (0.5f + cxo / aspect), (float)f->cy * (0.5f + cyo), 0.0f);
			gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, VFX_RAD(f->portal_spin * f->t));
			gs_matrix_scale3f(s, s, 1.0f);
			gs_matrix_translate3f(-(float)f->cx * 0.5f, -(float)f->cy * 0.5f, 0.0f);
			vfx_draw_texture(tex, f->cx, f->cy);
			gs_matrix_pop();
		}

		gs_effect_t *e = f->effect;
		vfx3d_set_tex(e, "image", tex);
		vfx3d_set_int(e, "mode", f->mode);
		vfx3d_set_float(e, "aspect", aspect);
		vfx3d_set_vec2(e, "center", cxo, cyo);
		vfx3d_set_float(e, "travel", f->travel);
		vfx3d_set_float(e, "angle", VFX_RAD(roll));
		vfx3d_set_float(e, "time", f->t);
		vfx3d_set_float(e, "repeat_u", f->repeat_u);
		vfx3d_set_float(e, "repeat_v", f->repeat_v);
		vfx3d_set_float(e, "twist", f->twist * 2.0f);
		vfx3d_set_float(e, "segments", f->segments);
		vfx3d_set_float(e, "zoom", f->zoom);
		vfx3d_set_float(e, "fog", f->fog * 2.0f);
		vfx3d_set_color(e, "fog_color", f->fog_color);
		vfx3d_set_color(e, "tint", f->tint);
		vfx3d_set_float(e, "glow", f->glow);
		vfx3d_set_float(e, "cube_size", f->cube_size);
		vfx3d_set_float(e, "swirl", f->swirl);
		vfx3d_set_float(e, "shrink", f->shrink);
		vfx3d_set_float(e, "pulse", pulse);
		vfx3d_set_float(e, "sway", f->sway);
		vfx3d_set_float(e, "hole", portal ? f->portal_size * 0.9f : 0.0f);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		vfx3d_fullscreen(e, "Draw", f->cx, f->cy);
		gs_blend_state_pop();
		gs_texrender_end(f->tr_out);
	}
	gs_texture_t *out = gs_texrender_get_texture(f->tr_out);
	vfx_draw_texture(out, f->cx, f->cy);
	vfx3d_debug_end(&f->dbg, f->context, out, f->cx, f->cy);
}

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int m = (int)obs_data_get_int(s, "mode");
	const bool tun = m == TM_ROUND || m == TM_SQUARE;
	obs_property_set_visible(obs_properties_get(props, "repeat_u"), tun);
	obs_property_set_visible(obs_properties_get(props, "repeat_v"), tun);
	obs_property_set_visible(obs_properties_get(props, "twist"), tun || m == TM_KALEIDO);
	obs_property_set_visible(obs_properties_get(props, "segments"), m == TM_KALEIDO);
	obs_property_set_visible(obs_properties_get(props, "swirl"), m == TM_VORTEX);
	obs_property_set_visible(obs_properties_get(props, "shrink"), m == TM_VORTEX || m == TM_MIRROR);
	obs_property_set_visible(obs_properties_get(props, "cube_size"), m == TM_CUBES);
	obs_property_set_visible(obs_properties_get(props, "sway"), m == TM_CUBES);
	obs_property_set_visible(obs_properties_get(props, "portal"), m <= TM_VORTEX);
	return true;
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	vfx3d_apply_preset_if_changed(s, tunnel_presets);
	return mode_modified(props, p, s);
}

static void tunnel_audio_props(obs_properties_t *g)
{
	vfx3d_slider(g, "ar_speed", "Tunnel.ArSpeed", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_pulse", "Tunnel.ArPulse", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_roll", "Tunnel.ArRoll", 0.0, 90.0, 0.5, "\xC2\xB0");
}

static obs_properties_t *tunnel_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	const char *deg = "\xC2\xB0";
	obs_property_t *p = vfx3d_add_presets(props, tunnel_presets);
	obs_property_set_modified_callback(p, preset_modified);
	p = obs_properties_add_list(props, "mode", obs_module_text("Tunnel.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Tunnel.Mode.Round"), TM_ROUND);
	obs_property_list_add_int(p, obs_module_text("Tunnel.Mode.Square"), TM_SQUARE);
	obs_property_list_add_int(p, obs_module_text("Tunnel.Mode.Kaleido"), TM_KALEIDO);
	obs_property_list_add_int(p, obs_module_text("Tunnel.Mode.Vortex"), TM_VORTEX);
	obs_property_list_add_int(p, obs_module_text("Tunnel.Mode.Cubes"), TM_CUBES);
	obs_property_list_add_int(p, obs_module_text("Tunnel.Mode.Mirror"), TM_MIRROR);
	obs_property_set_modified_callback(p, mode_modified);

	obs_properties_t *g = obs_properties_create();
	vfx3d_slider(g, "speed", "Tunnel.Speed", -300.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "roll", "Shapes.Roll", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "roll_speed", "Tunnel.RollSpeed", -180.0, 180.0, 0.5, "\xC2\xB0/s");
	vfx3d_slider(g, "zoom", "Tunnel.Zoom", 20.0, 400.0, 1.0, "%");
	vfx3d_slider(g, "center_x", "Tunnel.CenterX", -100.0, 100.0, 0.5, "%");
	vfx3d_slider(g, "center_y", "Tunnel.CenterY", -100.0, 100.0, 0.5, "%");
	vfx3d_slider(g, "wander", "Tunnel.Wander", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "wander_speed", "Tunnel.WanderSpeed", 0.01, 2.0, 0.01, " Hz");
	vfx3d_slider(g, "anim_speed", "V3D.AnimSpeed", 0.0, 400.0, 1.0, "%");
	obs_properties_add_group(props, "g_motion", obs_module_text("Tunnel.GroupMotion"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "repeat_u", "Tunnel.RepeatU", 1.0, 12.0, 1.0, NULL);
	vfx3d_slider(g, "repeat_v", "Tunnel.RepeatV", 0.1, 8.0, 0.05, NULL);
	vfx3d_slider(g, "twist", "Tunnel.Twist", -300.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "segments", "Tunnel.Segments", 2.0, 24.0, 1.0, NULL);
	vfx3d_slider(g, "swirl", "Tunnel.Swirl", -300.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "shrink", "Tunnel.Shrink", 30.0, 95.0, 1.0, "%");
	vfx3d_slider(g, "cube_size", "Tunnel.CubeSize", 10.0, 95.0, 1.0, "%");
	vfx3d_slider(g, "sway", "Tunnel.Sway", 0.0, 100.0, 1.0, "%");
	obs_properties_add_group(props, "g_shape", obs_module_text("Tunnel.GroupShape"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "fog", "Tunnel.Fog", 0.0, 200.0, 1.0, "%");
	obs_properties_add_color(g, "fog_color", obs_module_text("Tunnel.FogColor"));
	obs_properties_add_color(g, "tint", obs_module_text("Holo.Tint"));
	vfx3d_slider(g, "glow", "Tunnel.Glow", 0.0, 300.0, 1.0, "%");
	obs_properties_add_group(props, "g_look", obs_module_text("Holo.GroupLook"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "portal_size", "Tunnel.PortalSize", 5.0, 90.0, 1.0, "%");
	vfx3d_slider(g, "portal_spin", "Tunnel.PortalSpin", -90.0, 90.0, 0.5, "\xC2\xB0/s");
	obs_properties_add_group(props, "portal", obs_module_text("Tunnel.Portal"), OBS_GROUP_CHECKABLE, g);
	p = obs_properties_get(props, "portal");
	obs_property_set_long_description(p, obs_module_text("Tunnel.Portal.Desc"));

	vfx_audio_add_properties(props, tunnel_audio_props);
	return props;
}

static void tunnel_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "preset", 0);
	obs_data_set_default_int(s, "preset_last", 0);
	obs_data_set_default_int(s, "mode", TM_ROUND);
	obs_data_set_default_double(s, "speed", 50.0);
	obs_data_set_default_double(s, "roll", 0.0);
	obs_data_set_default_double(s, "roll_speed", 0.0);
	obs_data_set_default_double(s, "zoom", 100.0);
	obs_data_set_default_double(s, "center_x", 0.0);
	obs_data_set_default_double(s, "center_y", 0.0);
	obs_data_set_default_double(s, "wander", 0.0);
	obs_data_set_default_double(s, "wander_speed", 0.12);
	obs_data_set_default_double(s, "anim_speed", 100.0);
	obs_data_set_default_double(s, "repeat_u", 2.0);
	obs_data_set_default_double(s, "repeat_v", 1.0);
	obs_data_set_default_double(s, "twist", 0.0);
	obs_data_set_default_double(s, "segments", 6.0);
	obs_data_set_default_double(s, "swirl", 100.0);
	obs_data_set_default_double(s, "shrink", 70.0);
	obs_data_set_default_double(s, "cube_size", 50.0);
	obs_data_set_default_double(s, "sway", 30.0);
	obs_data_set_default_double(s, "fog", 50.0);
	obs_data_set_default_int(s, "fog_color", 0xFF000000);
	obs_data_set_default_int(s, "tint", 0xFFFFFFFF);
	obs_data_set_default_double(s, "glow", 20.0);
	obs_data_set_default_bool(s, "portal", false);
	obs_data_set_default_double(s, "portal_size", 35.0);
	obs_data_set_default_double(s, "portal_spin", 0.0);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_speed", 50.0);
	obs_data_set_default_double(s, "ar_pulse", 60.0);
	obs_data_set_default_double(s, "ar_roll", 8.0);
}

struct obs_source_info myobs_tunnel3d_filter = {
	.id = "myobs_tunnel3d_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = tunnel_name,
	.create = tunnel_create,
	.destroy = tunnel_destroy,
	.update = tunnel_update,
	.video_tick = tunnel_tick,
	.video_render = tunnel_render,
	.get_properties = tunnel_properties,
	.get_defaults = tunnel_defaults,
};
