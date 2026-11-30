/*
 * myobs 3D Shapes filter
 *
 * Maps the source (webcam, scene...) onto a real 3D mesh: plane, bent plane, page curl, wave
 * flag, ripple pool, cube (same image on all faces or 6 tiles), sphere, cylinder and torus.
 * Perspective camera (FOV, distance, orbit), auto spin per axis, directional lighting with
 * ambient / diffuse / specular / rim, a fading reflection floor, transparent or colored
 * background and supersampling. React to audio: pulse, spin boost, wave boost, light flash.
 * The mesh is a uv grid; the vertex shader (data/shapes3d.effect) builds the shape.
 */

#include "vfx3d-common.h"
#include "vfx-audio.h"

enum shape_type {
	SHAPE_PLANE,
	SHAPE_BENT,
	SHAPE_CURL,
	SHAPE_FLAG,
	SHAPE_CUBE,
	SHAPE_CUBE6,
	SHAPE_SPHERE,
	SHAPE_CYLINDER,
	SHAPE_TORUS,
	SHAPE_RIPPLE,
};

static const struct vfx3d_preset shape_presets[] = {
	{"Shapes.P.Cube", "shape=4;spin_x=12;spin_y=35;cam_pitch=-12;reflection=true;rim=30"},
	{"Shapes.P.Cube6", "shape=5;spin_x=20;spin_y=30;spin_z=5"},
	{"Shapes.P.Globe", "shape=6;spin_y=25;wrap=2;rim=60;cam_pitch=-10;reflection=true"},
	{"Shapes.P.Flag", "shape=3;spin_x=0;spin_y=0;wave_amp=7;wave_freq=1.3;cam_yaw=-25;cam_pitch=-5;distance=125"},
	{"Shapes.P.Curl", "shape=2;spin_x=0;spin_y=0;curl_auto=12;curl_radius=10;curl_angle=25"},
	{"Shapes.P.Curved", "shape=1;spin_x=0;spin_y=0;wobble=12;bend=35;bend_v=0;cam_yaw=0;distance=105"},
	{"Shapes.P.Donut", "shape=8;spin_x=35;spin_y=50;rim=40;specular=70"},
	{"Shapes.P.Cylinder", "shape=7;spin_y=40;wrap=2;reflection=true;cam_pitch=-15"},
	{"Shapes.P.Ripple", "shape=9;spin_x=0;spin_y=0;spin_z=6;wave_amp=4;wave_freq=1.2;cam_pitch=-40;distance=120"},
	{"Shapes.P.Float", "shape=0;spin_x=0;spin_y=0;wobble=10;wobble_speed=0.25;reflection=true;size=75;cam_pitch=-10"},
	{"Shapes.P.Flip", "shape=0;spin_x=0;spin_y=90;reflection=true;size=70"},
	{NULL, NULL},
};

struct shapes3d {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_texrender_t *tr_in, *tr_out;
	struct vfx3d_mesh mesh;
	struct vfx3d_debug dbg;
	struct vfx_audio audio;
	uint32_t cx, cy;

	int shape;
	float size, fov, distance, cam_pitch, cam_yaw, cam_roll, pos_x, pos_y;
	float pitch, yaw, roll, spin_x, spin_y, spin_z, wobble, wobble_speed;
	float wrap, bend, bend_v, curl, curl_auto, curl_radius, curl_angle;
	float wave_amp, wave_freq, wave_speed, torus_ratio, box_depth;
	bool lighting;
	float light_az, light_el, ambient, diffuse, specular, shininess, rim, back_shade;
	long long light_color, rim_color;
	bool reflection;
	float floor_off, refl_opacity, refl_fade;
	bool bg_on;
	long long bg_color;
	int quality;
	float anim_speed;

	float ar_scale, ar_spin, ar_wave, ar_light, ar_value;

	float t, ax, ay, az;
};

static const char *shapes_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Shapes3D");
}

static void shapes_update(void *data, obs_data_t *s)
{
	struct shapes3d *f = data;
	vfx3d_apply_preset_if_changed(s, shape_presets);
	f->shape = (int)obs_data_get_int(s, "shape");
	f->size = (float)obs_data_get_double(s, "size") / 100.0f;
	f->fov = (float)obs_data_get_double(s, "fov");
	f->distance = (float)obs_data_get_double(s, "distance") / 100.0f;
	f->cam_pitch = (float)obs_data_get_double(s, "cam_pitch");
	f->cam_yaw = (float)obs_data_get_double(s, "cam_yaw");
	f->cam_roll = (float)obs_data_get_double(s, "cam_roll");
	f->pos_x = (float)obs_data_get_double(s, "pos_x") / 100.0f;
	f->pos_y = (float)obs_data_get_double(s, "pos_y") / 100.0f;
	f->pitch = (float)obs_data_get_double(s, "pitch");
	f->yaw = (float)obs_data_get_double(s, "yaw");
	f->roll = (float)obs_data_get_double(s, "roll");
	f->spin_x = (float)obs_data_get_double(s, "spin_x");
	f->spin_y = (float)obs_data_get_double(s, "spin_y");
	f->spin_z = (float)obs_data_get_double(s, "spin_z");
	f->wobble = (float)obs_data_get_double(s, "wobble");
	f->wobble_speed = (float)obs_data_get_double(s, "wobble_speed");
	f->wrap = (float)obs_data_get_double(s, "wrap");
	f->bend = (float)obs_data_get_double(s, "bend") / 100.0f;
	f->bend_v = (float)obs_data_get_double(s, "bend_v") / 100.0f;
	f->curl = (float)obs_data_get_double(s, "curl") / 100.0f;
	f->curl_auto = (float)obs_data_get_double(s, "curl_auto");
	f->curl_radius = (float)obs_data_get_double(s, "curl_radius") / 100.0f;
	f->curl_angle = (float)obs_data_get_double(s, "curl_angle");
	f->wave_amp = (float)obs_data_get_double(s, "wave_amp") / 100.0f;
	f->wave_freq = (float)obs_data_get_double(s, "wave_freq");
	f->wave_speed = (float)obs_data_get_double(s, "wave_speed");
	f->torus_ratio = (float)obs_data_get_double(s, "torus_ratio") / 100.0f;
	f->box_depth = (float)obs_data_get_double(s, "box_depth") / 100.0f;
	f->lighting = obs_data_get_bool(s, "lighting");
	f->light_az = (float)obs_data_get_double(s, "light_az");
	f->light_el = (float)obs_data_get_double(s, "light_el");
	f->ambient = (float)obs_data_get_double(s, "ambient") / 100.0f;
	f->diffuse = (float)obs_data_get_double(s, "diffuse") / 100.0f;
	f->specular = (float)obs_data_get_double(s, "specular") / 100.0f;
	f->shininess = (float)obs_data_get_double(s, "shininess");
	f->rim = (float)obs_data_get_double(s, "rim") / 100.0f;
	f->back_shade = (float)obs_data_get_double(s, "back_shade") / 100.0f;
	f->light_color = obs_data_get_int(s, "light_color");
	f->rim_color = obs_data_get_int(s, "rim_color");
	f->reflection = obs_data_get_bool(s, "reflection");
	f->floor_off = (float)obs_data_get_double(s, "floor_off") / 100.0f;
	f->refl_opacity = (float)obs_data_get_double(s, "refl_opacity") / 100.0f;
	f->refl_fade = (float)obs_data_get_double(s, "refl_fade") / 100.0f;
	f->bg_on = obs_data_get_bool(s, "bg_on");
	f->bg_color = obs_data_get_int(s, "bg_color");
	f->quality = (int)obs_data_get_int(s, "quality");
	f->anim_speed = (float)obs_data_get_double(s, "anim_speed") / 100.0f;
	f->ar_scale = (float)obs_data_get_double(s, "ar_scale") / 100.0f;
	f->ar_spin = (float)obs_data_get_double(s, "ar_spin");
	f->ar_wave = (float)obs_data_get_double(s, "ar_wave") / 100.0f;
	f->ar_light = (float)obs_data_get_double(s, "ar_light") / 100.0f;
	vfx_audio_update(&f->audio, s);
}

static void shapes_destroy(void *data)
{
	struct shapes3d *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->tr_in);
	gs_texrender_destroy(f->tr_out);
	vfx3d_mesh_free(&f->mesh);
	vfx3d_debug_free(&f->dbg);
	obs_leave_graphics();
	bfree(f);
}

static void *shapes_create(obs_data_t *settings, obs_source_t *context)
{
	struct shapes3d *f = bzalloc(sizeof(*f));
	f->context = context;
	vfx_audio_init(&f->audio);
	vfx3d_debug_init(&f->dbg);
	obs_enter_graphics();
	f->effect = vfx_load_effect("shapes3d.effect");
	f->tr_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_out = gs_texrender_create(GS_RGBA, GS_Z24_S8);
	obs_leave_graphics();
	if (!f->effect) {
		shapes_destroy(f);
		return NULL;
	}
	shapes_update(f, settings);
	return f;
}

static void shapes_tick(void *data, float seconds)
{
	struct shapes3d *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;
	vfx3d_debug_tick(&f->dbg, seconds);
	vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (!f->audio.enabled)
		f->ar_value = 0.0f;

	const float dt = seconds * f->anim_speed;
	f->t = fmodf(f->t + dt, 3600.0f);
	const float boost = f->ar_spin * f->ar_value;
	f->ax = fmodf(f->ax + f->spin_x * dt, 360.0f);
	f->ay = fmodf(f->ay + (f->spin_y + (f->spin_y >= 0.0f ? boost : -boost)) * dt, 360.0f);
	f->az = fmodf(f->az + f->spin_z * dt, 360.0f);
}

static void ensure_mesh(struct shapes3d *f)
{
	uint32_t key;
	if (f->shape == SHAPE_CUBE || f->shape == SHAPE_CUBE6)
		key = 1;
	else if (f->shape == SHAPE_PLANE)
		key = 2;
	else if (f->shape >= SHAPE_SPHERE && f->shape <= SHAPE_TORUS)
		key = 3;
	else
		key = 4;
	if (f->mesh.vb && f->mesh.key == key)
		return;
	if (key == 1)
		vfx3d_mesh_grid(&f->mesh, 8, 8, 6, 0);
	else if (key == 2)
		vfx3d_mesh_grid(&f->mesh, 8, 8, 1, 0);
	else if (key == 3)
		vfx3d_mesh_grid(&f->mesh, 128, 96, 1, 0);
	else
		vfx3d_mesh_grid(&f->mesh, 192, 108, 1, 0);
	f->mesh.key = key;
}

static void set_params(struct shapes3d *f, float D, bool refl)
{
	gs_effect_t *e = f->effect;
	const float ar = f->ar_value;
	const float scale = f->size * (1.0f + f->ar_scale * ar);

	float wob_y = 0.0f, wob_x = 0.0f;
	if (f->wobble > 0.0f) {
		const float ph = f->t * f->wobble_speed * 2.0f * (float)M_PI;
		wob_y = sinf(ph) * f->wobble;
		wob_x = sinf(ph * 0.7f + 1.1f) * f->wobble * 0.5f;
	}
	struct matrix4 model, view;
	vfx3d_rot_matrix(&model, f->pitch + f->ax + wob_x, f->yaw + f->ay + wob_y, f->roll + f->az, scale);
	vfx3d_rot_matrix(&view, f->cam_pitch, f->cam_yaw, f->cam_roll, 1.0f);
	view.t.x = f->pos_x * (float)f->cx;
	view.t.y = f->pos_y * (float)f->cy;

	float curl = f->curl;
	if (f->curl_auto > 0.0f) /* curl_auto = page turns per minute; never roll the page off completely */
		curl = 0.08f + 0.62f * (0.5f - 0.5f * cosf(f->t * f->curl_auto / 60.0f * 2.0f * (float)M_PI));

	const float el = VFX_RAD(f->light_el), az = VFX_RAD(f->light_az);
	/* light direction (toward the light) in camera space: y down, -z toward the camera */
	const float lx = cosf(el) * sinf(az), ly = -sinf(el), lz = -cosf(el) * cosf(az);

	vfx3d_set_matrix(e, "Model", &model);
	vfx3d_set_matrix(e, "ViewRot", &view);
	vfx3d_set_int(e, "shape", f->shape);
	vfx3d_set_vec2(e, "size", (float)f->cx, (float)f->cy);
	vfx3d_set_float(e, "time", f->t);
	vfx3d_set_float(e, "wrap", f->wrap);
	vfx3d_set_float(e, "bend", f->bend);
	vfx3d_set_float(e, "bend_v", f->bend_v);
	vfx3d_set_float(e, "curl", curl);
	vfx3d_set_float(e, "curl_radius", f->curl_radius);
	vfx3d_set_float(e, "curl_angle", VFX_RAD(f->curl_angle));
	vfx3d_set_float(e, "wave_amp", f->wave_amp * (1.0f + f->ar_wave * ar * 4.0f));
	vfx3d_set_float(e, "wave_freq", f->wave_freq);
	vfx3d_set_float(e, "wave_speed", f->wave_speed);
	vfx3d_set_float(e, "torus_ratio", f->torus_ratio);
	vfx3d_set_float(e, "box_aspect", f->box_depth);
	vfx3d_set_vec3(e, "light_dir", lx, ly, lz);
	vfx3d_set_color(e, "light_color", f->light_color);
	vfx3d_set_color(e, "rim_color", f->rim_color);
	vfx3d_set_float(e, "ambient", f->ambient + f->ar_light * ar);
	vfx3d_set_float(e, "diffuse", f->diffuse);
	vfx3d_set_float(e, "specular", f->specular);
	vfx3d_set_float(e, "shininess", f->shininess);
	vfx3d_set_float(e, "rim", f->rim);
	vfx3d_set_float(e, "back_shade", f->back_shade);
	vfx3d_set_float(e, "lighting", f->lighting ? 1.0f : 0.0f);
	vfx3d_set_float(e, "cam_dist", D);
	vfx3d_set_float(e, "refl", refl ? 1.0f : 0.0f);
	/* floor just under the object: about half the source height plus the offset */
	float extent = (f->shape == SHAPE_CUBE || f->shape == SHAPE_CUBE6) ? 0.31f * 1.42f
		       : (f->shape >= SHAPE_SPHERE && f->shape <= SHAPE_TORUS) ? 0.46f
										 : 0.5f;
	vfx3d_set_float(e, "floor_y", (extent * scale + f->floor_off) * (float)f->cy);
	vfx3d_set_float(e, "refl_opacity", f->refl_opacity);
	vfx3d_set_float(e, "refl_fade", f->refl_fade * (float)f->cy);
	vfx3d_set_float(e, "opacity", 1.0f);
}

static void shapes_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct shapes3d *f = data;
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
	ensure_mesh(f);

	const float ss = f->quality == 2 ? 2.0f : f->quality == 1 ? 1.5f : 1.0f;
	const uint32_t w = (uint32_t)((float)f->cx * ss), h = (uint32_t)((float)f->cy * ss);

	gs_texrender_reset(f->tr_out);
	if (gs_texrender_begin(f->tr_out, w, h)) {
		struct vec4 clear;
		if (f->bg_on)
			vfx_color_from_int(&clear, f->bg_color);
		else
			vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR | GS_CLEAR_DEPTH, &clear, 1.0f, 0);

		/* the camera works in source pixels; the render target may be supersampled */
		const float d = vfx3d_camera_begin(f->cx, f->cy, f->fov, 1.0f);
		const float D = d * f->distance;
		gs_matrix_translate3f(0.0f, 0.0f, D - d);

		const enum gs_cull_mode cull = gs_get_cull_mode();
		gs_set_cull_mode(GS_NEITHER);
		gs_enable_depth_test(true);
		gs_depth_function(GS_LESS);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

		for (int pass = f->reflection ? 0 : 1; pass < 2; pass++) {
			set_params(f, D, pass == 0);
			vfx3d_set_tex(f->effect, "image", tex);
			while (gs_effect_loop(f->effect, "Draw"))
				vfx3d_mesh_draw(&f->mesh);
		}

		gs_blend_state_pop();
		gs_enable_depth_test(false);
		gs_set_cull_mode(cull);
		vfx3d_camera_end();
		gs_texrender_end(f->tr_out);
	}

	gs_texture_t *out = gs_texrender_get_texture(f->tr_out);
	vfx_draw_texture(out, f->cx, f->cy);
	vfx3d_debug_end(&f->dbg, f->context, out, w, h);
}

static bool shape_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int sh = (int)obs_data_get_int(s, "shape");
	const bool wavy = sh == SHAPE_FLAG || sh == SHAPE_RIPPLE;
	obs_property_set_visible(obs_properties_get(props, "wrap"), sh >= SHAPE_SPHERE && sh <= SHAPE_TORUS);
	obs_property_set_visible(obs_properties_get(props, "bend"), sh == SHAPE_BENT);
	obs_property_set_visible(obs_properties_get(props, "bend_v"), sh == SHAPE_BENT);
	obs_property_set_visible(obs_properties_get(props, "curl"), sh == SHAPE_CURL);
	obs_property_set_visible(obs_properties_get(props, "curl_auto"), sh == SHAPE_CURL);
	obs_property_set_visible(obs_properties_get(props, "curl_radius"), sh == SHAPE_CURL);
	obs_property_set_visible(obs_properties_get(props, "curl_angle"), sh == SHAPE_CURL);
	obs_property_set_visible(obs_properties_get(props, "wave_amp"), wavy);
	obs_property_set_visible(obs_properties_get(props, "wave_freq"), wavy);
	obs_property_set_visible(obs_properties_get(props, "wave_speed"), wavy);
	obs_property_set_visible(obs_properties_get(props, "torus_ratio"), sh == SHAPE_TORUS);
	obs_property_set_visible(obs_properties_get(props, "box_depth"), sh == SHAPE_CUBE || sh == SHAPE_CUBE6);
	return true;
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	vfx3d_apply_preset_if_changed(s, shape_presets);
	return shape_modified(props, p, s);
}

static void shapes_audio_props(obs_properties_t *g)
{
	vfx3d_slider(g, "ar_scale", "Shapes.ArScale", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_spin", "Shapes.ArSpin", 0.0, 720.0, 5.0, "\xC2\xB0/s");
	vfx3d_slider(g, "ar_wave", "Shapes.ArWave", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_light", "Shapes.ArLight", 0.0, 100.0, 1.0, "%");
}

static obs_properties_t *shapes_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	const char *deg = "\xC2\xB0";

	p = vfx3d_add_presets(props, shape_presets);
	obs_property_set_modified_callback(p, preset_modified);

	p = obs_properties_add_list(props, "shape", obs_module_text("Shapes.Shape"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Shapes.Plane"), SHAPE_PLANE);
	obs_property_list_add_int(p, obs_module_text("Shapes.Bent"), SHAPE_BENT);
	obs_property_list_add_int(p, obs_module_text("Shapes.Curl"), SHAPE_CURL);
	obs_property_list_add_int(p, obs_module_text("Shapes.Flag"), SHAPE_FLAG);
	obs_property_list_add_int(p, obs_module_text("Shapes.Ripple"), SHAPE_RIPPLE);
	obs_property_list_add_int(p, obs_module_text("Shapes.Cube"), SHAPE_CUBE);
	obs_property_list_add_int(p, obs_module_text("Shapes.Cube6"), SHAPE_CUBE6);
	obs_property_list_add_int(p, obs_module_text("Shapes.Sphere"), SHAPE_SPHERE);
	obs_property_list_add_int(p, obs_module_text("Shapes.Cylinder"), SHAPE_CYLINDER);
	obs_property_list_add_int(p, obs_module_text("Shapes.Torus"), SHAPE_TORUS);
	obs_property_set_modified_callback(p, shape_modified);

	obs_properties_t *g = obs_properties_create();
	vfx3d_slider(g, "size", "Shapes.Size", 5.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "wrap", "Shapes.Wrap", 0.25, 6.0, 0.05, "x");
	vfx3d_slider(g, "bend", "Shapes.BendH", -100.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "bend_v", "Shapes.BendV", -100.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "curl", "Shapes.CurlAmount", 0.0, 100.0, 0.5, "%");
	vfx3d_slider(g, "curl_auto", "Shapes.CurlAuto", 0.0, 60.0, 0.5, " /min");
	vfx3d_slider(g, "curl_radius", "Shapes.CurlRadius", 1.0, 40.0, 0.5, "%");
	vfx3d_slider(g, "curl_angle", "Shapes.CurlAngle", -90.0, 90.0, 1.0, deg);
	vfx3d_slider(g, "wave_amp", "Shapes.WaveAmp", 0.0, 30.0, 0.1, "%");
	vfx3d_slider(g, "wave_freq", "Shapes.WaveFreq", 0.1, 6.0, 0.05, NULL);
	vfx3d_slider(g, "wave_speed", "Shapes.WaveSpeed", 0.0, 20.0, 0.1, NULL);
	vfx3d_slider(g, "torus_ratio", "Shapes.TorusRatio", 5.0, 95.0, 1.0, "%");
	vfx3d_slider(g, "box_depth", "Shapes.BoxDepth", 20.0, 200.0, 1.0, "%");
	obs_properties_add_group(props, "g_shape", obs_module_text("Shapes.GroupShape"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "pitch", "Shapes.Pitch", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "yaw", "Shapes.Yaw", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "roll", "Shapes.Roll", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "spin_x", "Shapes.SpinX", -360.0, 360.0, 1.0, "\xC2\xB0/s");
	vfx3d_slider(g, "spin_y", "Shapes.SpinY", -360.0, 360.0, 1.0, "\xC2\xB0/s");
	vfx3d_slider(g, "spin_z", "Shapes.SpinZ", -360.0, 360.0, 1.0, "\xC2\xB0/s");
	vfx3d_slider(g, "wobble", "Shapes.Wobble", 0.0, 90.0, 0.5, deg);
	vfx3d_slider(g, "wobble_speed", "Shapes.WobbleSpeed", 0.01, 3.0, 0.01, " Hz");
	vfx3d_slider(g, "anim_speed", "V3D.AnimSpeed", 0.0, 400.0, 1.0, "%");
	obs_properties_add_group(props, "g_motion", obs_module_text("Shapes.GroupMotion"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "fov", "V3D.Fov", 5.0, 140.0, 1.0, deg);
	vfx3d_slider(g, "distance", "V3D.Distance", 20.0, 500.0, 1.0, "%");
	vfx3d_slider(g, "cam_pitch", "V3D.CamPitch", -89.0, 89.0, 0.5, deg);
	vfx3d_slider(g, "cam_yaw", "V3D.CamYaw", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "cam_roll", "V3D.CamRoll", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "pos_x", "V3D.PosX", -100.0, 100.0, 0.5, "%");
	vfx3d_slider(g, "pos_y", "V3D.PosY", -100.0, 100.0, 0.5, "%");
	obs_properties_add_group(props, "g_cam", obs_module_text("V3D.GroupCamera"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "light_az", "V3D.LightAz", -180.0, 180.0, 1.0, deg);
	vfx3d_slider(g, "light_el", "V3D.LightEl", -90.0, 90.0, 1.0, deg);
	obs_properties_add_color(g, "light_color", obs_module_text("V3D.LightColor"));
	vfx3d_slider(g, "ambient", "V3D.Ambient", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "diffuse", "V3D.Diffuse", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "specular", "V3D.Specular", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "shininess", "V3D.Shininess", 1.0, 256.0, 1.0, NULL);
	vfx3d_slider(g, "rim", "V3D.Rim", 0.0, 200.0, 1.0, "%");
	obs_properties_add_color(g, "rim_color", obs_module_text("V3D.RimColor"));
	vfx3d_slider(g, "back_shade", "Shapes.BackShade", 0.0, 100.0, 1.0, "%");
	obs_properties_add_group(props, "lighting", obs_module_text("V3D.GroupLight"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	vfx3d_slider(g, "floor_off", "Shapes.FloorOffset", -50.0, 100.0, 0.5, "%");
	vfx3d_slider(g, "refl_opacity", "Shapes.ReflOpacity", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "refl_fade", "Shapes.ReflFade", 1.0, 150.0, 1.0, "%");
	obs_properties_add_group(props, "reflection", obs_module_text("Shapes.GroupReflection"), OBS_GROUP_CHECKABLE,
				 g);

	g = obs_properties_create();
	obs_properties_add_color_alpha(g, "bg_color", obs_module_text("V3D.BgColor"));
	obs_properties_add_group(props, "bg_on", obs_module_text("V3D.GroupBackground"), OBS_GROUP_CHECKABLE, g);

	p = obs_properties_add_list(props, "quality", obs_module_text("V3D.Quality"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("V3D.Quality.Fast"), 0);
	obs_property_list_add_int(p, obs_module_text("V3D.Quality.Good"), 1);
	obs_property_list_add_int(p, obs_module_text("V3D.Quality.Best"), 2);

	vfx_audio_add_properties(props, shapes_audio_props);
	return props;
}

static void shapes_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "preset", 0);
	obs_data_set_default_int(s, "preset_last", 0);
	obs_data_set_default_int(s, "shape", SHAPE_CUBE);
	obs_data_set_default_double(s, "size", 100.0);
	obs_data_set_default_double(s, "wrap", 2.0);
	obs_data_set_default_double(s, "bend", 30.0);
	obs_data_set_default_double(s, "bend_v", 0.0);
	obs_data_set_default_double(s, "curl", 40.0);
	obs_data_set_default_double(s, "curl_auto", 0.0);
	obs_data_set_default_double(s, "curl_radius", 8.0);
	obs_data_set_default_double(s, "curl_angle", 20.0);
	obs_data_set_default_double(s, "wave_amp", 5.0);
	obs_data_set_default_double(s, "wave_freq", 1.5);
	obs_data_set_default_double(s, "wave_speed", 3.0);
	obs_data_set_default_double(s, "torus_ratio", 38.0);
	obs_data_set_default_double(s, "box_depth", 100.0);
	obs_data_set_default_double(s, "pitch", 0.0);
	obs_data_set_default_double(s, "yaw", 0.0);
	obs_data_set_default_double(s, "roll", 0.0);
	obs_data_set_default_double(s, "spin_x", 10.0);
	obs_data_set_default_double(s, "spin_y", 30.0);
	obs_data_set_default_double(s, "spin_z", 0.0);
	obs_data_set_default_double(s, "wobble", 0.0);
	obs_data_set_default_double(s, "wobble_speed", 0.3);
	obs_data_set_default_double(s, "anim_speed", 100.0);
	obs_data_set_default_double(s, "fov", 40.0);
	obs_data_set_default_double(s, "distance", 140.0);
	obs_data_set_default_double(s, "cam_pitch", -10.0);
	obs_data_set_default_double(s, "cam_yaw", 0.0);
	obs_data_set_default_double(s, "cam_roll", 0.0);
	obs_data_set_default_double(s, "pos_x", 0.0);
	obs_data_set_default_double(s, "pos_y", 0.0);
	obs_data_set_default_bool(s, "lighting", true);
	obs_data_set_default_double(s, "light_az", -35.0);
	obs_data_set_default_double(s, "light_el", 35.0);
	obs_data_set_default_int(s, "light_color", 0xFFFFFFFF);
	obs_data_set_default_double(s, "ambient", 45.0);
	obs_data_set_default_double(s, "diffuse", 75.0);
	obs_data_set_default_double(s, "specular", 35.0);
	obs_data_set_default_double(s, "shininess", 40.0);
	obs_data_set_default_double(s, "rim", 0.0);
	obs_data_set_default_int(s, "rim_color", 0xFFFFA040);
	obs_data_set_default_double(s, "back_shade", 55.0);
	obs_data_set_default_bool(s, "reflection", false);
	obs_data_set_default_double(s, "floor_off", 3.0);
	obs_data_set_default_double(s, "refl_opacity", 35.0);
	obs_data_set_default_double(s, "refl_fade", 40.0);
	obs_data_set_default_bool(s, "bg_on", false);
	obs_data_set_default_int(s, "bg_color", 0xFF101010);
	obs_data_set_default_int(s, "quality", 1);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_scale", 15.0);
	obs_data_set_default_double(s, "ar_spin", 90.0);
	obs_data_set_default_double(s, "ar_wave", 50.0);
	obs_data_set_default_double(s, "ar_light", 30.0);
}

struct obs_source_info myobs_shapes3d_filter = {
	.id = "myobs_shapes3d_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = shapes_name,
	.create = shapes_create,
	.destroy = shapes_destroy,
	.update = shapes_update,
	.video_tick = shapes_tick,
	.video_render = shapes_render,
	.get_properties = shapes_properties,
	.get_defaults = shapes_defaults,
};
