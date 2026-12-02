/*
 * myobs VFX: Stereo 3D (anaglyph / side by side / wiggle / glasses split)
 *
 * Makes a real stereo pair from one webcam using the fake depth map: each eye is a
 * parallax search through the depth, so near things pop out of the screen. Packs the
 * pair for red/cyan (plain or Dubois), green/magenta or amber/blue glasses, side by side
 * or top/bottom for VR and 3D TVs, interlaced rows, or a wigglegram that rocks between
 * the eyes. "Glasses split" is the retro look: a plain red/cyan offset, no depth.
 * Animation: auto depth breathing and convergence sweep. Audio: depth pulse on beat.
 */

#include "vfx-common.h"
#include "vfx-audio.h"
#include "vfx3d-common.h"

enum stereo_mode {
	SM_RED_CYAN,
	SM_DUBOIS,
	SM_GREEN_MAGENTA,
	SM_AMBER_BLUE,
	SM_SBS,
	SM_TOP_BOTTOM,
	SM_INTERLACED,
	SM_WIGGLE,
	SM_SPLIT,
};

static const struct vfx3d_preset stereo_presets[] = {
	{"Stereo.P.Anaglyph", "mode=0;separation=2.5;focus=50"},
	{"Stereo.P.Dubois", "mode=1;separation=3;focus=45"},
	{"Stereo.P.Gray", "mode=0;separation=3;color_keep=0"},
	{"Stereo.P.GreenMagenta", "mode=2;separation=2.5"},
	{"Stereo.P.AmberBlue", "mode=3;separation=2.5"},
	{"Stereo.P.SBS", "mode=4;separation=2;sbs_full=false"},
	{"Stereo.P.Wiggle", "mode=7;separation=3;wiggle_rate=3;wiggle_smooth=false"},
	{"Stereo.P.Wobble", "mode=7;separation=3.5;wiggle_rate=0.6;wiggle_smooth=true"},
	{"Stereo.P.Retro", "mode=8;split_px=10;split_angle=0;ghost=40;split_pulse=30"},
	{"Stereo.P.Breathing", "mode=0;separation=3;breathe=60;breathe_speed=0.25"},
	{NULL, NULL},
};

struct stereo3d {
	obs_source_t *context;
	gs_effect_t *effect;
	struct vfx3d_depth depth;
	struct vfx3d_depth_params dp;
	struct vfx3d_debug dbg;
	struct vfx_audio audio;
	uint32_t cx, cy;

	int mode;
	float separation, focus, steps, zoom, color_keep;
	bool swap, sbs_full, wiggle_smooth;
	float rows, wiggle_rate;
	float split_px, split_angle, ghost, split_pulse;
	float breathe, breathe_speed, sweep, sweep_speed, anim_speed;
	float ar_depth, ar_split;
	float t, wiggle_phase, ar_value, kick;
};

static const char *stereo_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Stereo3D");
}

static float pct(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k) / 100.0f;
}

static float dbl(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k);
}

static void stereo_update(void *data, obs_data_t *s)
{
	struct stereo3d *f = data;
	vfx3d_apply_preset_if_changed(s, stereo_presets);
	vfx3d_depth_read(&f->dp, s);
	f->mode = (int)obs_data_get_int(s, "mode");
	f->separation = dbl(s, "separation") / 100.0f;
	f->focus = pct(s, "focus");
	f->steps = dbl(s, "steps");
	f->zoom = pct(s, "zoom");
	f->color_keep = pct(s, "color_keep");
	f->swap = obs_data_get_bool(s, "swap");
	f->sbs_full = obs_data_get_bool(s, "sbs_full");
	f->rows = dbl(s, "rows");
	f->wiggle_rate = dbl(s, "wiggle_rate");
	f->wiggle_smooth = obs_data_get_bool(s, "wiggle_smooth");
	f->split_px = dbl(s, "split_px");
	f->split_angle = dbl(s, "split_angle");
	f->ghost = pct(s, "ghost");
	f->split_pulse = pct(s, "split_pulse");
	f->breathe = pct(s, "breathe");
	f->breathe_speed = dbl(s, "breathe_speed");
	f->sweep = pct(s, "sweep");
	f->sweep_speed = dbl(s, "sweep_speed");
	f->anim_speed = pct(s, "anim_speed");
	f->ar_depth = pct(s, "ar_depth");
	f->ar_split = pct(s, "ar_split");
	vfx_audio_update(&f->audio, s);
}

static void stereo_destroy(void *data)
{
	struct stereo3d *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	vfx3d_depth_free(&f->depth);
	vfx3d_debug_free(&f->dbg);
	obs_leave_graphics();
	bfree(f);
}

static void *stereo_create(obs_data_t *settings, obs_source_t *context)
{
	struct stereo3d *f = bzalloc(sizeof(*f));
	f->context = context;
	vfx_audio_init(&f->audio);
	vfx3d_debug_init(&f->dbg);
	obs_enter_graphics();
	f->effect = vfx_load_effect("stereo3d.effect");
	const bool ok = vfx3d_depth_init(&f->depth);
	obs_leave_graphics();
	if (!f->effect || !ok) {
		stereo_destroy(f);
		return NULL;
	}
	stereo_update(f, settings);
	return f;
}

static void stereo_tick(void *data, float seconds)
{
	struct stereo3d *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;
	vfx3d_debug_tick(&f->dbg, seconds);
	const bool beat = vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (!f->audio.enabled)
		f->ar_value = 0.0f;
	if (beat)
		f->kick = 1.0f;
	f->kick = fmaxf(0.0f, f->kick - seconds * 3.0f);
	const float dt = seconds * f->anim_speed;
	f->t = fmodf(f->t + dt, 3600.0f);
	f->wiggle_phase = fmodf(f->wiggle_phase + dt * f->wiggle_rate, 1000.0f);
}

static void stereo_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct stereo3d *f = data;
	if (!f->cx || !f->cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	vfx3d_debug_begin(&f->dbg);
	gs_texrender_t *tr_in;
	gs_texture_t *tex = vfx_render_input_scratch(f->context, &tr_in, f->cx, f->cy, 0);
	gs_texture_t *dtex = NULL;
	if (tex && f->mode != SM_SPLIT)
		dtex = vfx3d_depth_build(&f->depth, tex, f->cx, f->cy, &f->dp);
	if (!tex || (f->mode != SM_SPLIT && !dtex)) {
		vfx_scratch_put(tr_in);
		vfx3d_debug_end(&f->dbg, f->context, NULL, f->cx, f->cy);
		return;
	}

	const float tp = f->t * 2.0f * (float)M_PI;
	float sep = f->separation * (1.0f + f->breathe * sinf(tp * f->breathe_speed)) *
		    (1.0f + f->ar_depth * (f->ar_value + f->kick));
	if (sep < 0.0f)
		sep = 0.0f;
	const float focus = f->focus + f->sweep * 0.5f * sinf(tp * f->sweep_speed * 0.5f);
	float wig;
	const float wp = f->wiggle_phase * 2.0f * (float)M_PI;
	if (f->wiggle_smooth)
		wig = sinf(wp);
	else
		wig = sinf(wp) >= 0.0f ? 1.0f : -1.0f;
	const float split = f->split_px * (1.0f + f->split_pulse * sinf(tp * 0.5f) + f->ar_split * (f->kick + f->ar_value));
	const float sa = VFX_RAD(f->split_angle);

	gs_effect_t *e = f->effect;
	vfx3d_set_tex(e, "image", tex);
	vfx3d_set_tex(e, "depth_tex", dtex ? dtex : tex);
	vfx3d_set_int(e, "mode", f->mode);
	/* the side by side halves are half as wide, so the same shift in pixels is twice the uv */
	vfx3d_set_float(e, "sep", sep * (f->mode == SM_SBS ? 2.0f : 1.0f) * (float)f->cy / (float)f->cx);
	vfx3d_set_float(e, "focus", focus);
	vfx3d_set_float(e, "steps", f->steps);
	vfx3d_set_float(e, "swap", f->swap ? 1.0f : 0.0f);
	vfx3d_set_float(e, "color_keep", f->color_keep);
	vfx3d_set_float(e, "wiggle", wig);
	vfx3d_set_vec2(e, "split_dir", cosf(sa), sinf(sa));
	vfx3d_set_float(e, "split_px", split);
	vfx3d_set_vec2(e, "texel", 1.0f / (float)f->cx, 1.0f / (float)f->cy);
	vfx3d_set_float(e, "time", f->t);
	vfx3d_set_float(e, "zoom", f->mode == SM_SPLIT ? 1.0f : f->zoom);
	vfx3d_set_float(e, "sbs_full", f->sbs_full ? 1.0f : 0.0f);
	vfx3d_set_float(e, "rows", f->rows);
	vfx3d_set_float(e, "height", (float)f->cy);
	vfx3d_set_float(e, "ghost", f->ghost);

	gs_texrender_t *tr_out = vfx_scratch_get(GS_RGBA, GS_ZS_NONE, f->cx, f->cy);
	if (tr_out && gs_texrender_begin(tr_out, f->cx, f->cy)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_blend_state_push();
		gs_reset_blend_state();
		gs_enable_blending(false);
		vfx3d_fullscreen(e, "Draw", f->cx, f->cy);
		gs_blend_state_pop();
		gs_texrender_end(tr_out);
	}
	vfx_scratch_put(tr_in);
	gs_texture_t *out = tr_out ? gs_texrender_get_texture(tr_out) : NULL;
	vfx_draw_texture(out, f->cx, f->cy);
	vfx3d_debug_end(&f->dbg, f->context, out, f->cx, f->cy);
	vfx_scratch_put(tr_out);
}

static void stereo_hide(void *data)
{
	struct stereo3d *f = data;
	obs_enter_graphics();
	vfx3d_depth_release(&f->depth);
	obs_leave_graphics();
}

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int m = (int)obs_data_get_int(s, "mode");
	const bool depth = m != SM_SPLIT;
	const bool ana = m <= SM_AMBER_BLUE || m == SM_SPLIT;
	obs_property_set_visible(obs_properties_get(props, "g_depth"), depth);
	obs_property_set_visible(obs_properties_get(props, "separation"), depth);
	obs_property_set_visible(obs_properties_get(props, "focus"), depth);
	obs_property_set_visible(obs_properties_get(props, "steps"), depth);
	obs_property_set_visible(obs_properties_get(props, "zoom"), depth);
	obs_property_set_visible(obs_properties_get(props, "breathe"), depth);
	obs_property_set_visible(obs_properties_get(props, "breathe_speed"), depth);
	obs_property_set_visible(obs_properties_get(props, "sweep"), depth);
	obs_property_set_visible(obs_properties_get(props, "sweep_speed"), depth);
	obs_property_set_visible(obs_properties_get(props, "color_keep"), ana);
	obs_property_set_visible(obs_properties_get(props, "sbs_full"), m == SM_SBS);
	obs_property_set_visible(obs_properties_get(props, "rows"), m == SM_INTERLACED);
	obs_property_set_visible(obs_properties_get(props, "wiggle_rate"), m == SM_WIGGLE);
	obs_property_set_visible(obs_properties_get(props, "wiggle_smooth"), m == SM_WIGGLE);
	obs_property_set_visible(obs_properties_get(props, "g_split"), m == SM_SPLIT);
	return true;
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	vfx3d_apply_preset_if_changed(s, stereo_presets);
	return mode_modified(props, p, s);
}

static void stereo_audio_props(obs_properties_t *g)
{
	vfx3d_slider(g, "ar_depth", "Stereo.ArDepth", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "ar_split", "Stereo.ArSplit", 0.0, 200.0, 1.0, "%");
}

static obs_properties_t *stereo_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = vfx3d_add_presets(props, stereo_presets);
	obs_property_set_modified_callback(p, preset_modified);
	p = obs_properties_add_list(props, "mode", obs_module_text("Stereo.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.RedCyan"), SM_RED_CYAN);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.Dubois"), SM_DUBOIS);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.GreenMagenta"), SM_GREEN_MAGENTA);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.AmberBlue"), SM_AMBER_BLUE);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.SBS"), SM_SBS);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.TopBottom"), SM_TOP_BOTTOM);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.Interlaced"), SM_INTERLACED);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.Wiggle"), SM_WIGGLE);
	obs_property_list_add_int(p, obs_module_text("Stereo.Mode.Split"), SM_SPLIT);
	obs_property_set_modified_callback(p, mode_modified);

	vfx3d_slider(props, "separation", "Stereo.Separation", 0.0, 10.0, 0.05, "%");
	vfx3d_slider(props, "focus", "Stereo.Focus", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(props, "steps", "Stereo.Steps", 4.0, 48.0, 1.0, NULL);
	vfx3d_slider(props, "zoom", "Stereo.Zoom", 100.0, 130.0, 0.5, "%");
	vfx3d_slider(props, "color_keep", "Stereo.ColorKeep", 0.0, 100.0, 1.0, "%");
	obs_properties_add_bool(props, "swap", obs_module_text("Stereo.Swap"));
	obs_properties_add_bool(props, "sbs_full", obs_module_text("Stereo.SbsFull"));
	vfx3d_slider(props, "rows", "Stereo.Rows", 1.0, 8.0, 1.0, " px");
	vfx3d_slider(props, "wiggle_rate", "Stereo.WiggleRate", 0.1, 12.0, 0.1, " Hz");
	obs_properties_add_bool(props, "wiggle_smooth", obs_module_text("Stereo.WiggleSmooth"));

	obs_properties_t *g = obs_properties_create();
	vfx3d_depth_add_properties(g);
	obs_properties_add_group(props, "g_depth", obs_module_text("Depth.GroupDepth"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "split_px", "Stereo.SplitPx", 0.0, 60.0, 0.5, " px");
	vfx3d_slider(g, "split_angle", "Stereo.SplitAngle", -180.0, 180.0, 1.0, "\xC2\xB0");
	vfx3d_slider(g, "ghost", "Stereo.Ghost", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "split_pulse", "Stereo.SplitPulse", 0.0, 100.0, 1.0, "%");
	obs_properties_add_group(props, "g_split", obs_module_text("Stereo.GroupSplit"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "breathe", "Stereo.Breathe", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "breathe_speed", "Stereo.BreatheSpeed", 0.01, 2.0, 0.01, " Hz");
	vfx3d_slider(g, "sweep", "Stereo.Sweep", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "sweep_speed", "Stereo.SweepSpeed", 0.01, 2.0, 0.01, " Hz");
	vfx3d_slider(g, "anim_speed", "V3D.AnimSpeed", 0.0, 400.0, 1.0, "%");
	obs_properties_add_group(props, "g_anim", obs_module_text("Stereo.GroupAnim"), OBS_GROUP_NORMAL, g);

	vfx_audio_add_properties(props, stereo_audio_props);
	return props;
}

static void stereo_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "preset", 0);
	obs_data_set_default_int(s, "preset_last", 0);
	obs_data_set_default_int(s, "mode", SM_RED_CYAN);
	obs_data_set_default_double(s, "separation", 2.5);
	obs_data_set_default_double(s, "focus", 50.0);
	obs_data_set_default_double(s, "steps", 20.0);
	obs_data_set_default_double(s, "zoom", 104.0);
	obs_data_set_default_double(s, "color_keep", 80.0);
	obs_data_set_default_bool(s, "swap", false);
	obs_data_set_default_bool(s, "sbs_full", false);
	obs_data_set_default_double(s, "rows", 1.0);
	obs_data_set_default_double(s, "wiggle_rate", 3.0);
	obs_data_set_default_bool(s, "wiggle_smooth", false);
	obs_data_set_default_double(s, "split_px", 8.0);
	obs_data_set_default_double(s, "split_angle", 0.0);
	obs_data_set_default_double(s, "ghost", 0.0);
	obs_data_set_default_double(s, "split_pulse", 0.0);
	obs_data_set_default_double(s, "breathe", 0.0);
	obs_data_set_default_double(s, "breathe_speed", 0.2);
	obs_data_set_default_double(s, "sweep", 0.0);
	obs_data_set_default_double(s, "sweep_speed", 0.1);
	obs_data_set_default_double(s, "anim_speed", 100.0);
	vfx3d_depth_defaults(s);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_depth", 60.0);
	obs_data_set_default_double(s, "ar_split", 80.0);
}

struct obs_source_info myobs_stereo3d_filter = {
	.id = "myobs_stereo3d_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = stereo_name,
	.create = stereo_create,
	.destroy = stereo_destroy,
	.update = stereo_update,
	.video_tick = stereo_tick,
	.video_render = stereo_render,
	.hide = stereo_hide,
	.get_properties = stereo_properties,
	.get_defaults = stereo_defaults,
};
