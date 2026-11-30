/*
 * myobs 3D Transform filter
 *
 * Rotates any source (or scene) in 3D with a real perspective projection:
 * pitch / yaw / roll, field of view, position, zoom and an optional slow
 * auto-orbit. The source is rendered to a texture with a transparent border
 * (for smooth edges) and drawn as a 3D quad into an output texture.
 * React to audio: the quad pops toward the camera and tilts on the beat or with the level.
 */

#include "vfx-common.h"
#include "vfx-audio.h"

#define S_PITCH "pitch"
#define S_YAW "yaw"
#define S_ROLL "roll"
#define S_FOV "fov"
#define S_POS_X "pos_x"
#define S_POS_Y "pos_y"
#define S_POS_Z "pos_z"
#define S_ZOOM "zoom"
#define S_EXPAND "expand"
#define S_BACKFACE "backface"
#define S_ORBIT "orbit"
#define S_ORBIT_SPEED "orbit_speed"
#define S_ORBIT_RANGE "orbit_range"
#define S_ORBIT_TILT "orbit_tilt"

#define PAD 2

struct transform3d {
	obs_source_t *context;
	gs_texrender_t *tr_in;
	gs_texrender_t *tr_out;

	struct vfx_xform base;
	float pos_x, pos_y, pos_z; /* fractions */
	float fov;
	float expand;
	bool backface;

	bool orbit;
	float orbit_speed; /* cycles per minute */
	float orbit_range; /* degrees of yaw swing, 360 = full spin */
	float orbit_tilt;  /* degrees of pitch wobble */
	float orbit_time;

	uint32_t cx, cy, out_cx, out_cy;

	struct vfx_audio audio;
	float ar_zoom, ar_tilt, ar_spin, ar_value;
	float spin_angle;
};

static const char *t3d_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Transform3D");
}

static void t3d_update(void *data, obs_data_t *s)
{
	struct transform3d *f = data;
	f->base.pitch = (float)obs_data_get_double(s, S_PITCH);
	f->base.yaw = (float)obs_data_get_double(s, S_YAW);
	f->base.roll = (float)obs_data_get_double(s, S_ROLL);
	f->base.scale = (float)obs_data_get_double(s, S_ZOOM);
	f->fov = (float)obs_data_get_double(s, S_FOV);
	f->pos_x = (float)obs_data_get_double(s, S_POS_X) / 100.0f;
	f->pos_y = (float)obs_data_get_double(s, S_POS_Y) / 100.0f;
	f->pos_z = (float)obs_data_get_double(s, S_POS_Z) / 100.0f;
	f->expand = (float)obs_data_get_double(s, S_EXPAND) / 100.0f;
	f->backface = obs_data_get_bool(s, S_BACKFACE);
	f->orbit = obs_data_get_bool(s, S_ORBIT);
	f->orbit_speed = (float)obs_data_get_double(s, S_ORBIT_SPEED);
	f->orbit_range = (float)obs_data_get_double(s, S_ORBIT_RANGE);
	f->orbit_tilt = (float)obs_data_get_double(s, S_ORBIT_TILT);
	f->ar_zoom = (float)obs_data_get_double(s, "ar_zoom") / 100.0f;
	f->ar_tilt = (float)obs_data_get_double(s, "ar_tilt");
	f->ar_spin = (float)obs_data_get_double(s, "ar_spin");
	vfx_audio_update(&f->audio, s);
}

static void *t3d_create(obs_data_t *settings, obs_source_t *context)
{
	struct transform3d *f = bzalloc(sizeof(*f));
	f->context = context;
	vfx_xform_reset(&f->base);
	vfx_audio_init(&f->audio);

	obs_enter_graphics();
	f->tr_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	t3d_update(f, settings);
	return f;
}

static void t3d_destroy(void *data)
{
	struct transform3d *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_texrender_destroy(f->tr_in);
	gs_texrender_destroy(f->tr_out);
	obs_leave_graphics();
	bfree(f);
}

static void t3d_tick(void *data, float seconds)
{
	struct transform3d *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);

	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;
	f->out_cx = (uint32_t)((float)f->cx * (1.0f + f->expand) + 0.5f);
	f->out_cy = (uint32_t)((float)f->cy * (1.0f + f->expand) + 0.5f);

	if (f->orbit) {
		f->orbit_time += seconds;
		if (f->orbit_time > 3600.0f)
			f->orbit_time -= 3600.0f;
	} else {
		f->orbit_time = 0.0f;
	}

	vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	/* spin: the level pushes a yaw rotation that keeps turning, faster when it is loud */
	if (f->ar_spin > 0.0f && f->audio.enabled)
		f->spin_angle = fmodf(f->spin_angle + f->ar_spin * f->ar_value * seconds, 360.0f);
	else
		f->spin_angle = 0.0f;
}

static void t3d_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct transform3d *f = data;

	if (!f->cx || !f->cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	gs_texture_t *tex = vfx_render_input_padded(f->context, f->tr_in, f->cx, f->cy, PAD);
	if (!tex)
		return;

	struct vfx_xform xf = f->base;
	if (f->orbit) {
		const float phase = f->orbit_time * f->orbit_speed / 60.0f * 2.0f * (float)M_PI;
		if (f->orbit_range >= 359.0f)
			xf.yaw += fmodf(f->orbit_time * f->orbit_speed * 6.0f, 360.0f);
		else
			xf.yaw += sinf(phase) * f->orbit_range * 0.5f;
		xf.pitch += sinf(phase * 0.5f + 1.3f) * f->orbit_tilt;
	}
	if (f->ar_value > 0.0f || f->spin_angle != 0.0f) {
		xf.scale *= 1.0f + f->ar_zoom * f->ar_value;
		xf.pitch += f->ar_tilt * f->ar_value;
		xf.yaw += f->spin_angle;
	}

	gs_texrender_reset(f->tr_out);
	if (!gs_texrender_begin(f->tr_out, f->out_cx, f->out_cy))
		return;

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);

	const float d = vfx_perspective_begin(f->out_cx, f->out_cy, f->fov);
	xf.x = f->pos_x * (float)f->out_cx;
	xf.y = f->pos_y * (float)f->out_cy;
	xf.z = f->pos_z * d;

	if (f->backface || vfx_xform_facing(&xf, d)) {
		gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		const enum gs_cull_mode cull = gs_get_cull_mode();
		gs_set_cull_mode(GS_NEITHER);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

		gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), tex);
		while (gs_effect_loop(def, "Draw"))
			vfx_draw_sprite_3d(tex, f->cx, f->cy, PAD, d, &xf);

		gs_blend_state_pop();
		gs_set_cull_mode(cull);
	}

	vfx_perspective_end();
	gs_texrender_end(f->tr_out);

	vfx_draw_texture(gs_texrender_get_texture(f->tr_out), f->out_cx, f->out_cy);
}

static bool orbit_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const bool on = obs_data_get_bool(s, S_ORBIT);
	obs_property_set_visible(obs_properties_get(props, S_ORBIT_SPEED), on);
	obs_property_set_visible(obs_properties_get(props, S_ORBIT_RANGE), on);
	obs_property_set_visible(obs_properties_get(props, S_ORBIT_TILT), on);
	return true;
}

static void t3d_audio_props(obs_properties_t *g)
{
	obs_property_t *p;
	p = obs_properties_add_float_slider(g, "ar_zoom", obs_module_text("T3D.AudioZoom"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "ar_tilt", obs_module_text("T3D.AudioTilt"), -45.0, 45.0, 0.5);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(g, "ar_spin", obs_module_text("T3D.AudioSpin"), 0.0, 720.0, 5.0);
	obs_property_float_set_suffix(p, "\xC2\xB0/s");
}

static obs_properties_t *t3d_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_float_slider(props, S_PITCH, obs_module_text("T3D.Pitch"), -180.0, 180.0, 0.5);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(props, S_YAW, obs_module_text("T3D.Yaw"), -180.0, 180.0, 0.5);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(props, S_ROLL, obs_module_text("T3D.Roll"), -180.0, 180.0, 0.5);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(props, S_FOV, obs_module_text("T3D.Fov"), 5.0, 150.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0");

	p = obs_properties_add_float_slider(props, S_POS_X, obs_module_text("T3D.PosX"), -100.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_POS_Y, obs_module_text("T3D.PosY"), -100.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_POS_Z, obs_module_text("T3D.PosZ"), -80.0, 500.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_ZOOM, obs_module_text("T3D.Zoom"), 0.05, 4.0, 0.01);
	obs_property_float_set_suffix(p, "x");
	p = obs_properties_add_float_slider(props, S_EXPAND, obs_module_text("T3D.Expand"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, obs_module_text("T3D.Expand.Desc"));
	obs_properties_add_bool(props, S_BACKFACE, obs_module_text("T3D.Backface"));

	p = obs_properties_add_bool(props, S_ORBIT, obs_module_text("T3D.Orbit"));
	obs_property_set_modified_callback(p, orbit_modified);
	p = obs_properties_add_float_slider(props, S_ORBIT_SPEED, obs_module_text("T3D.OrbitSpeed"), 0.1, 60.0, 0.1);
	obs_property_float_set_suffix(p, " rpm");
	p = obs_properties_add_float_slider(props, S_ORBIT_RANGE, obs_module_text("T3D.OrbitRange"), 0.0, 360.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	obs_property_set_long_description(p, obs_module_text("T3D.OrbitRange.Desc"));
	p = obs_properties_add_float_slider(props, S_ORBIT_TILT, obs_module_text("T3D.OrbitTilt"), 0.0, 45.0, 0.5);
	obs_property_float_set_suffix(p, "\xC2\xB0");

	vfx_audio_add_properties(props, t3d_audio_props);
	return props;
}

static void t3d_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, S_PITCH, 0.0);
	obs_data_set_default_double(s, S_YAW, -20.0);
	obs_data_set_default_double(s, S_ROLL, 0.0);
	obs_data_set_default_double(s, S_FOV, 45.0);
	obs_data_set_default_double(s, S_ZOOM, 0.9);
	obs_data_set_default_double(s, S_EXPAND, 0.0);
	obs_data_set_default_bool(s, S_BACKFACE, true);
	obs_data_set_default_bool(s, S_ORBIT, false);
	obs_data_set_default_double(s, S_ORBIT_SPEED, 4.0);
	obs_data_set_default_double(s, S_ORBIT_RANGE, 40.0);
	obs_data_set_default_double(s, S_ORBIT_TILT, 6.0);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_zoom", 15.0);
	obs_data_set_default_double(s, "ar_tilt", 6.0);
	obs_data_set_default_double(s, "ar_spin", 0.0);
}

static uint32_t t3d_width(void *data)
{
	struct transform3d *f = data;
	return f->out_cx;
}

static uint32_t t3d_height(void *data)
{
	struct transform3d *f = data;
	return f->out_cy;
}

struct obs_source_info myobs_transform3d_filter = {
	.id = "myobs_transform3d_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = t3d_get_name,
	.create = t3d_create,
	.destroy = t3d_destroy,
	.update = t3d_update,
	.video_tick = t3d_tick,
	.video_render = t3d_render,
	.get_properties = t3d_properties,
	.get_defaults = t3d_defaults,
	.get_width = t3d_width,
	.get_height = t3d_height,
};
