/*
 * myobs Hologram filter
 *
 * Turns the source into a sci-fi hologram: any tint color, scanlines, a moving scan band,
 * flicker, glitch slices, chromatic split, edge glow / halo around cut-out people, grain and a
 * see-through (additive) look, drawn on a 3D quad that can tilt, sway, spin and bob.
 * Hotkey "Glitch burst"; react to audio: glitch on beats, flicker, pulse size.
 */

#include "vfx3d-common.h"
#include "vfx-audio.h"

static const struct vfx3d_preset holo_presets[] = {
	{"Holo.P.Classic", "tint=4294948659;pitch=12;sway=12"},
	{"Holo.P.Princess", "tint=4294954854;glitch=35;flicker=35;line_spacing=3;pitch=18;bob=1.5;size=80"},
	{"Holo.P.Red", "tint=4280887551;edge_color=4282401023;glitch=50;chroma=8;flicker=30"},
	{"Holo.P.Green", "tint=4280352544;edge_color=4287823747;line_spacing=6;band_strength=80;color_keep=5"},
	{"Holo.P.Gold", "tint=4281384447;edge_color=4287421439;additive=20;color_keep=35;glitch=5"},
	{"Holo.P.Spin", "tint=4294945066;spin=40;sway=0;size=75;bob=2"},
	{"Holo.P.Glitchy", "glitch=90;glitch_shift=12;glitch_rate=14;chroma=10;flicker=45"},
	{"Holo.P.Subtle", "tint=4294959820;line_strength=25;band_strength=20;glitch=5;flicker=5;color_keep=55;additive=10;sway=0;pitch=0;size=100;border_fade=0"},
	{NULL, NULL},
};

struct holo3d {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_texrender_t *tr_in, *tr_out;
	struct vfx3d_debug dbg;
	struct vfx_audio audio;
	obs_hotkey_id hk;
	uint32_t cx, cy;

	long long tint, edge_color;
	float color_keep, brightness, opacity, luma_alpha, additive;
	float line_spacing, line_strength, line_speed, band_strength, band_speed;
	float flicker, glitch, glitch_shift, glitch_rate, chroma, edge_glow, edge_width, grain, border_fade, pixelate;
	float pitch, yaw, roll, fov, size, sway, sway_speed, spin, bob, bob_speed, anim_speed;
	float ar_glitch, ar_flicker, ar_scale, ar_value;

	float t, spin_angle, burst;
};

static const char *holo_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Holo3D");
}

static float pct(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k) / 100.0f;
}

static float dbl(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k);
}

static void holo_update(void *data, obs_data_t *s)
{
	struct holo3d *f = data;
	vfx3d_apply_preset_if_changed(s, holo_presets);
	f->tint = obs_data_get_int(s, "tint");
	f->edge_color = obs_data_get_int(s, "edge_color");
	f->color_keep = pct(s, "color_keep");
	f->brightness = pct(s, "brightness");
	f->opacity = pct(s, "opacity");
	f->luma_alpha = pct(s, "luma_alpha");
	f->additive = pct(s, "additive");
	f->line_spacing = dbl(s, "line_spacing");
	f->line_strength = pct(s, "line_strength");
	f->line_speed = dbl(s, "line_speed");
	f->band_strength = pct(s, "band_strength");
	f->band_speed = dbl(s, "band_speed");
	f->flicker = pct(s, "flicker");
	f->glitch = pct(s, "glitch");
	f->glitch_shift = pct(s, "glitch_shift");
	f->glitch_rate = dbl(s, "glitch_rate");
	f->chroma = dbl(s, "chroma");
	f->edge_glow = pct(s, "edge_glow");
	f->edge_width = dbl(s, "edge_width");
	f->grain = pct(s, "grain");
	f->border_fade = pct(s, "border_fade");
	f->pixelate = dbl(s, "pixelate");
	f->pitch = dbl(s, "pitch");
	f->yaw = dbl(s, "yaw");
	f->roll = dbl(s, "roll");
	f->fov = dbl(s, "fov");
	f->size = pct(s, "size");
	f->sway = dbl(s, "sway");
	f->sway_speed = dbl(s, "sway_speed");
	f->spin = dbl(s, "spin");
	f->bob = pct(s, "bob");
	f->bob_speed = dbl(s, "bob_speed");
	f->anim_speed = pct(s, "anim_speed");
	f->ar_glitch = pct(s, "ar_glitch");
	f->ar_flicker = pct(s, "ar_flicker");
	f->ar_scale = pct(s, "ar_scale");
	vfx_audio_update(&f->audio, s);
}

static void holo_destroy(void *data)
{
	struct holo3d *f = data;
	obs_hotkey_unregister(f->hk);
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->tr_in);
	gs_texrender_destroy(f->tr_out);
	vfx3d_debug_free(&f->dbg);
	obs_leave_graphics();
	bfree(f);
}

static void hk_burst(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct holo3d *f = data;
	if (pressed)
		f->burst = 1.0f;
}

static void *holo_create(obs_data_t *settings, obs_source_t *context)
{
	struct holo3d *f = bzalloc(sizeof(*f));
	f->context = context;
	f->hk = OBS_INVALID_HOTKEY_ID;
	vfx_audio_init(&f->audio);
	vfx3d_debug_init(&f->dbg);
	obs_enter_graphics();
	f->effect = vfx_load_effect("holo3d.effect");
	f->tr_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	if (!f->effect) {
		holo_destroy(f);
		return NULL;
	}
	f->hk = obs_hotkey_register_source(context, "myobs_vfx.holo_glitch", obs_module_text("Holo.Hotkey"), hk_burst,
					   f);
	holo_update(f, settings);
	return f;
}

static void holo_tick(void *data, float seconds)
{
	struct holo3d *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;
	vfx3d_debug_tick(&f->dbg, seconds);
	const bool beat = vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (!f->audio.enabled)
		f->ar_value = 0.0f;
	if (beat && f->ar_glitch > 0.0f)
		f->burst = fmaxf(f->burst, f->ar_glitch);
	f->burst = fmaxf(0.0f, f->burst - seconds * 2.0f);
	const float dt = seconds * f->anim_speed;
	f->t = fmodf(f->t + dt, 3600.0f);
	f->spin_angle = fmodf(f->spin_angle + f->spin * dt, 360.0f);
}

static void holo_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct holo3d *f = data;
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

	gs_effect_t *e = f->effect;
	const float ar = f->ar_value, burst = f->burst;
	vfx3d_set_tex(e, "image", tex);
	vfx3d_set_vec2(e, "texel", 1.0f / (float)f->cx, 1.0f / (float)f->cy);
	vfx3d_set_vec2(e, "size", (float)f->cx, (float)f->cy);
	vfx3d_set_float(e, "time", f->t);
	vfx3d_set_color(e, "tint", f->tint);
	vfx3d_set_color(e, "edge_color", f->edge_color);
	vfx3d_set_float(e, "color_keep", f->color_keep);
	vfx3d_set_float(e, "brightness", f->brightness);
	vfx3d_set_float(e, "opacity", f->opacity);
	vfx3d_set_float(e, "luma_alpha", f->luma_alpha);
	vfx3d_set_float(e, "additive", f->additive);
	vfx3d_set_float(e, "line_spacing", f->line_spacing);
	vfx3d_set_float(e, "line_strength", f->line_strength);
	vfx3d_set_float(e, "line_speed", f->line_speed);
	vfx3d_set_float(e, "band_strength", f->band_strength);
	vfx3d_set_float(e, "band_speed", f->band_speed);
	vfx3d_set_float(e, "flicker", fminf(1.0f, f->flicker + f->ar_flicker * ar + burst * 0.4f));
	vfx3d_set_float(e, "glitch", fminf(1.0f, f->glitch + burst));
	vfx3d_set_float(e, "glitch_shift", f->glitch_shift * (1.0f + burst * 2.0f));
	vfx3d_set_float(e, "glitch_rate", f->glitch_rate * (1.0f + burst));
	vfx3d_set_float(e, "chroma", f->chroma * (1.0f + burst * 2.0f));
	vfx3d_set_float(e, "edge_glow", f->edge_glow);
	vfx3d_set_float(e, "edge_width", f->edge_width);
	vfx3d_set_float(e, "grain", f->grain);
	vfx3d_set_float(e, "border_fade", f->border_fade);
	vfx3d_set_float(e, "pixelate", f->pixelate);

	gs_texrender_reset(f->tr_out);
	if (gs_texrender_begin(f->tr_out, f->cx, f->cy)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);

		struct vfx_xform xf;
		vfx_xform_reset(&xf);
		const float ph = f->t * 2.0f * (float)M_PI;
		xf.pitch = f->pitch;
		xf.yaw = f->yaw + f->spin_angle + sinf(ph * f->sway_speed) * f->sway;
		xf.roll = f->roll;
		xf.scale = f->size * (1.0f + f->ar_scale * ar);
		const float d = vfx_perspective_begin(f->cx, f->cy, f->fov);
		xf.y = sinf(ph * f->bob_speed) * f->bob * (float)f->cy;
		const enum gs_cull_mode cull = gs_get_cull_mode();
		gs_set_cull_mode(GS_NEITHER);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		while (gs_effect_loop(e, "Draw"))
			vfx_draw_sprite_3d(tex, f->cx, f->cy, 0, d, &xf);
		gs_blend_state_pop();
		gs_set_cull_mode(cull);
		vfx_perspective_end();
		gs_texrender_end(f->tr_out);
	}
	gs_texture_t *out = gs_texrender_get_texture(f->tr_out);
	vfx_draw_texture(out, f->cx, f->cy);
	vfx3d_debug_end(&f->dbg, f->context, out, f->cx, f->cy);
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	vfx3d_apply_preset_if_changed(s, holo_presets);
	return true;
}

static void holo_audio_props(obs_properties_t *g)
{
	vfx3d_slider(g, "ar_glitch", "Holo.ArGlitch", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_flicker", "Holo.ArFlicker", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_scale", "Holo.ArScale", 0.0, 50.0, 0.5, "%");
}

static obs_properties_t *holo_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	const char *deg = "\xC2\xB0";
	obs_property_t *p = vfx3d_add_presets(props, holo_presets);
	obs_property_set_modified_callback(p, preset_modified);

	obs_properties_t *g = obs_properties_create();
	obs_properties_add_color(g, "tint", obs_module_text("Holo.Tint"));
	obs_properties_add_color(g, "edge_color", obs_module_text("Holo.EdgeColor"));
	vfx3d_slider(g, "color_keep", "Holo.ColorKeep", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "brightness", "Holo.Brightness", 10.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "opacity", "Holo.Opacity", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "luma_alpha", "Holo.LumaAlpha", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "additive", "Holo.Additive", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "edge_glow", "Holo.EdgeGlow", 0.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "edge_width", "Holo.EdgeWidth", 0.5, 8.0, 0.1, " px");
	vfx3d_slider(g, "border_fade", "Holo.BorderFade", 0.0, 30.0, 0.5, "%");
	obs_properties_add_group(props, "g_look", obs_module_text("Holo.GroupLook"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "line_spacing", "Holo.LineSpacing", 1.0, 40.0, 0.5, " px");
	vfx3d_slider(g, "line_strength", "Holo.LineStrength", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "line_speed", "Holo.LineSpeed", -100.0, 100.0, 0.5, NULL);
	vfx3d_slider(g, "band_strength", "Holo.BandStrength", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "band_speed", "Holo.BandSpeed", -2.0, 2.0, 0.01, NULL);
	vfx3d_slider(g, "flicker", "Holo.Flicker", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "glitch", "Holo.Glitch", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "glitch_shift", "Holo.GlitchShift", 0.0, 30.0, 0.5, "%");
	vfx3d_slider(g, "glitch_rate", "Holo.GlitchRate", 0.5, 30.0, 0.5, " /s");
	vfx3d_slider(g, "chroma", "Holo.Chroma", 0.0, 30.0, 0.5, " px");
	vfx3d_slider(g, "grain", "Holo.Grain", 0.0, 50.0, 0.5, "%");
	vfx3d_slider(g, "pixelate", "Holo.Pixelate", 0.0, 32.0, 1.0, " px");
	obs_properties_add_group(props, "g_fx", obs_module_text("Holo.GroupFx"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "pitch", "Shapes.Pitch", -80.0, 80.0, 0.5, deg);
	vfx3d_slider(g, "yaw", "Shapes.Yaw", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "roll", "Shapes.Roll", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "size", "Shapes.Size", 10.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "fov", "V3D.Fov", 5.0, 120.0, 1.0, deg);
	vfx3d_slider(g, "sway", "Holo.Sway", 0.0, 90.0, 0.5, deg);
	vfx3d_slider(g, "sway_speed", "Holo.SwaySpeed", 0.01, 2.0, 0.01, " Hz");
	vfx3d_slider(g, "spin", "Holo.Spin", -360.0, 360.0, 1.0, "\xC2\xB0/s");
	vfx3d_slider(g, "bob", "Holo.Bob", 0.0, 20.0, 0.1, "%");
	vfx3d_slider(g, "bob_speed", "Holo.BobSpeed", 0.01, 2.0, 0.01, " Hz");
	vfx3d_slider(g, "anim_speed", "V3D.AnimSpeed", 0.0, 400.0, 1.0, "%");
	obs_properties_add_group(props, "g_3d", obs_module_text("Holo.Group3D"), OBS_GROUP_NORMAL, g);

	vfx_audio_add_properties(props, holo_audio_props);
	return props;
}

static void holo_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "preset", 0);
	obs_data_set_default_int(s, "preset_last", 0);
	obs_data_set_default_int(s, "tint", 0xFFFFC040);
	obs_data_set_default_int(s, "edge_color", 0xFFFFF0A0);
	obs_data_set_default_double(s, "color_keep", 15.0);
	obs_data_set_default_double(s, "brightness", 130.0);
	obs_data_set_default_double(s, "opacity", 90.0);
	obs_data_set_default_double(s, "luma_alpha", 55.0);
	obs_data_set_default_double(s, "additive", 50.0);
	obs_data_set_default_double(s, "edge_glow", 100.0);
	obs_data_set_default_double(s, "edge_width", 1.5);
	obs_data_set_default_double(s, "border_fade", 4.0);
	obs_data_set_default_double(s, "line_spacing", 4.0);
	obs_data_set_default_double(s, "line_strength", 50.0);
	obs_data_set_default_double(s, "line_speed", 8.0);
	obs_data_set_default_double(s, "band_strength", 45.0);
	obs_data_set_default_double(s, "band_speed", 0.25);
	obs_data_set_default_double(s, "flicker", 15.0);
	obs_data_set_default_double(s, "glitch", 20.0);
	obs_data_set_default_double(s, "glitch_shift", 4.0);
	obs_data_set_default_double(s, "glitch_rate", 8.0);
	obs_data_set_default_double(s, "chroma", 3.0);
	obs_data_set_default_double(s, "grain", 6.0);
	obs_data_set_default_double(s, "pixelate", 0.0);
	obs_data_set_default_double(s, "pitch", 10.0);
	obs_data_set_default_double(s, "yaw", 0.0);
	obs_data_set_default_double(s, "roll", 0.0);
	obs_data_set_default_double(s, "size", 88.0);
	obs_data_set_default_double(s, "fov", 40.0);
	obs_data_set_default_double(s, "sway", 10.0);
	obs_data_set_default_double(s, "sway_speed", 0.15);
	obs_data_set_default_double(s, "spin", 0.0);
	obs_data_set_default_double(s, "bob", 1.0);
	obs_data_set_default_double(s, "bob_speed", 0.3);
	obs_data_set_default_double(s, "anim_speed", 100.0);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_glitch", 60.0);
	obs_data_set_default_double(s, "ar_flicker", 30.0);
	obs_data_set_default_double(s, "ar_scale", 5.0);
}

struct obs_source_info myobs_holo3d_filter = {
	.id = "myobs_holo3d_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = holo_name,
	.create = holo_create,
	.destroy = holo_destroy,
	.update = holo_update,
	.video_tick = holo_tick,
	.video_render = holo_render,
	.get_properties = holo_properties,
	.get_defaults = holo_defaults,
};
