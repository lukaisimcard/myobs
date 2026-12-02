/*
 * myobs Depth 2.5D filter
 *
 * Fakes depth from brightness or from the alpha mask of an earlier AI Background removal and
 * turns the webcam into 3D: a parallax "3D photo" wobble, a lit relief mesh, wireframe /
 * scanline / contour hologram meshes, extruded pixel pillars (pin art), floating voxels and a
 * point cloud. Auto wobble (circle, sway, figure 8), tilt, camera, lighting, hologram colors.
 * React to audio: depth pulse and wobble boost.
 */

#include "vfx3d-common.h"
#include "vfx-audio.h"

enum depth_mode {
	DM_PARALLAX,
	DM_RELIEF,
	DM_WIRE,
	DM_SCAN,
	DM_CONTOUR,
	DM_PILLARS,
	DM_VOXELS,
	DM_POINTS,
};

static const struct vfx3d_preset depth_presets[] = {
	{"Depth.P.Photo", "mode=0;strength=35;wobble=12;wobble_speed=0.3;wobble_shape=0"},
	{"Depth.P.Relief", "mode=1;strength=30;wobble=18;wobble_speed=0.2;wobble_shape=1;pitch=10"},
	{"Depth.P.Wire", "mode=2;strength=35;wobble=20;wobble_speed=0.15;line_count=60;tint=4294956800;bg_on=true;bg_color=4278190080"},
	{"Depth.P.Holo", "mode=3;strength=30;wobble=15;line_count=140;scan_speed=6;glow=80;tint=4294945280;pitch=12"},
	{"Depth.P.Contour", "mode=4;strength=40;wobble=20;line_count=40;tint=4278255615;color_mix=30;bg_on=true;bg_color=4278190080"},
	{"Depth.P.Pins", "mode=5;strength=30;cells=96;gap=12;wobble=22;wobble_speed=0.15;pitch=18"},
	{"Depth.P.Voxels", "mode=6;strength=45;cells=64;gap=8;wobble=30;wobble_speed=0.12;pitch=15"},
	{"Depth.P.Points", "mode=7;strength=40;points=240;point_size=3;wobble=25;wobble_speed=0.12;glow=50"},
	{"Depth.P.Matrix", "mode=7;strength=45;points=200;point_size=2.5;holo_tint=true;tint=4278255360;color_mix=40;glow=100;wobble=30;bg_on=true;bg_color=4278190080"},
	{NULL, NULL},
};

struct depth3d {
	obs_source_t *context;
	gs_effect_t *effect;
	struct vfx3d_depth depth;
	struct vfx3d_depth_params dp;
	struct vfx3d_mesh grid, pillars, points;
	struct vfx3d_debug dbg;
	struct vfx_audio audio;
	uint32_t cx, cy;

	int mode, detail, cells, npoints, wobble_shape;
	float strength, focus, pitch, yaw, wobble, wobble_speed, anim_speed;
	float zoom, steps, fov, distance, gap, point_size, edge_cut, alpha_cut;
	long long tint;
	bool holo_tint, lighting, bg_on;
	long long bg_color;
	float color_mix, line_count, line_width, glow, fill, scan_speed;
	float light_az, light_el, ambient, diffuse, specular;
	float ar_depth, ar_wobble, ar_value;
	float t, phase;

	/* depth read back for the mesh modes (vertex shaders cannot sample textures in libobs) */
	gs_texrender_t *tr_samp;
	gs_stagesurf_t *stage[2];
	uint32_t stage_w[2], stage_h[2];
	bool stage_ready[2];
	int stage_cur;
};

static const char *depth_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Depth3D");
}

static float pct(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k) / 100.0f;
}

static float dbl(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k);
}

static void depth_update(void *data, obs_data_t *s)
{
	struct depth3d *f = data;
	vfx3d_apply_preset_if_changed(s, depth_presets);
	vfx3d_depth_read(&f->dp, s);
	f->mode = (int)obs_data_get_int(s, "mode");
	f->detail = (int)obs_data_get_int(s, "detail");
	f->cells = (int)obs_data_get_int(s, "cells");
	f->npoints = (int)obs_data_get_int(s, "points");
	f->wobble_shape = (int)obs_data_get_int(s, "wobble_shape");
	f->strength = pct(s, "strength");
	f->focus = pct(s, "focus");
	f->pitch = dbl(s, "pitch");
	f->yaw = dbl(s, "yaw");
	f->wobble = dbl(s, "wobble");
	f->wobble_speed = dbl(s, "wobble_speed");
	f->anim_speed = pct(s, "anim_speed");
	f->zoom = pct(s, "zoom");
	f->steps = dbl(s, "steps");
	f->fov = dbl(s, "fov");
	f->distance = pct(s, "distance");
	f->gap = pct(s, "gap");
	f->point_size = dbl(s, "point_size");
	f->edge_cut = pct(s, "edge_cut");
	f->alpha_cut = pct(s, "alpha_cut");
	f->tint = obs_data_get_int(s, "tint");
	f->holo_tint = obs_data_get_bool(s, "holo_tint");
	f->color_mix = pct(s, "color_mix");
	f->line_count = dbl(s, "line_count");
	f->line_width = dbl(s, "line_width");
	f->glow = pct(s, "glow");
	f->fill = pct(s, "fill");
	f->scan_speed = dbl(s, "scan_speed");
	f->lighting = obs_data_get_bool(s, "lighting");
	f->light_az = dbl(s, "light_az");
	f->light_el = dbl(s, "light_el");
	f->ambient = pct(s, "ambient");
	f->diffuse = pct(s, "diffuse");
	f->specular = pct(s, "specular");
	f->bg_on = obs_data_get_bool(s, "bg_on");
	f->bg_color = obs_data_get_int(s, "bg_color");
	f->ar_depth = pct(s, "ar_depth");
	f->ar_wobble = pct(s, "ar_wobble");
	vfx_audio_update(&f->audio, s);
}

static void depth_destroy(void *data)
{
	struct depth3d *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	vfx3d_depth_free(&f->depth);
	vfx3d_mesh_free(&f->grid);
	vfx3d_mesh_free(&f->pillars);
	vfx3d_mesh_free(&f->points);
	vfx3d_debug_free(&f->dbg);
	gs_texrender_destroy(f->tr_samp);
	for (int i = 0; i < 2; i++)
		gs_stagesurface_destroy(f->stage[i]);
	obs_leave_graphics();
	bfree(f);
}

static void *depth_create(obs_data_t *settings, obs_source_t *context)
{
	struct depth3d *f = bzalloc(sizeof(*f));
	f->context = context;
	vfx_audio_init(&f->audio);
	vfx3d_debug_init(&f->dbg);
	obs_enter_graphics();
	f->effect = vfx_load_effect("depth3d.effect");
	f->tr_samp = gs_texrender_create(GS_R32F, GS_ZS_NONE);
	bool ok = vfx3d_depth_init(&f->depth);
	obs_leave_graphics();
	if (!f->effect || !ok) {
		depth_destroy(f);
		return NULL;
	}
	depth_update(f, settings);
	return f;
}

static void depth_tick(void *data, float seconds)
{
	struct depth3d *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;
	vfx3d_debug_tick(&f->dbg, seconds);
	vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (!f->audio.enabled)
		f->ar_value = 0.0f;
	const float dt = seconds * f->anim_speed;
	f->t = fmodf(f->t + dt, 3600.0f);
	f->phase = fmodf(f->phase + dt * f->wobble_speed * (1.0f + f->ar_wobble * f->ar_value * 3.0f), 1000.0f);
}

/* ---- meshes ---------------------------------------------------------------------------- */

static void build_pillars(struct vfx3d_mesh *m, uint32_t cols, uint32_t rows)
{
	/* 6 faces x 4 vertices per cell; point = (corner x, corner y, top flag) */
	static const float faces[6][4][3] = {
		{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}, /* top (toward camera) */
		{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}}, /* bottom */
		{{0, 0, 1}, {0, 1, 1}, {0, 1, 0}, {0, 0, 0}}, /* left */
		{{1, 0, 1}, {1, 1, 1}, {1, 1, 0}, {1, 0, 0}}, /* right */
		{{0, 0, 1}, {1, 0, 1}, {1, 0, 0}, {0, 0, 0}}, /* up */
		{{0, 1, 1}, {1, 1, 1}, {1, 1, 0}, {0, 1, 0}}, /* down */
	};
	static const float normals[6][3] = {{0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}};
	const uint32_t n = cols * rows * 24, ni = cols * rows * 36;
	struct vec3 *pts = bmalloc(sizeof(struct vec3) * n);
	struct vec3 *nrm = bmalloc(sizeof(struct vec3) * n);
	struct vec2 *uv = bmalloc(sizeof(struct vec2) * n);
	struct vec4 *t1 = bmalloc(sizeof(struct vec4) * n);
	uint32_t *idx = bmalloc(sizeof(uint32_t) * ni);
	uint32_t k = 0, q = 0;
	for (uint32_t j = 0; j < rows; j++) {
		for (uint32_t i = 0; i < cols; i++) {
			const float u = ((float)i + 0.5f) / (float)cols, v = ((float)j + 0.5f) / (float)rows;
			const float r = vfx3d_hash((float)(j * cols + i) * 0.731f);
			for (int fc = 0; fc < 6; fc++) {
				const uint32_t b = k;
				for (int c = 0; c < 4; c++) {
					vec3_set(&pts[k], faces[fc][c][0], faces[fc][c][1], faces[fc][c][2]);
					vec3_set(&nrm[k], normals[fc][0], normals[fc][1], normals[fc][2]);
					vec2_set(&uv[k], u, v);
					vec4_set(&t1[k], 1.0f / (float)cols, 1.0f / (float)rows, r, 0.0f);
					k++;
				}
				idx[q++] = b;
				idx[q++] = b + 1;
				idx[q++] = b + 2;
				idx[q++] = b;
				idx[q++] = b + 2;
				idx[q++] = b + 3;
			}
		}
	}
	vfx3d_mesh_build(m, n, pts, nrm, uv, t1, idx, ni, GS_DYNAMIC);
	bfree(pts);
	bfree(nrm);
	bfree(uv);
	bfree(t1);
	bfree(idx);
}

static void build_points(struct vfx3d_mesh *m, uint32_t cols, uint32_t rows)
{
	static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
	const uint32_t n = cols * rows * 4, ni = cols * rows * 6;
	struct vec3 *pts = bmalloc(sizeof(struct vec3) * n);
	struct vec2 *uv = bmalloc(sizeof(struct vec2) * n);
	struct vec4 *t1 = bmalloc(sizeof(struct vec4) * n);
	uint32_t *idx = bmalloc(sizeof(uint32_t) * ni);
	uint32_t k = 0, q = 0;
	for (uint32_t j = 0; j < rows; j++) {
		for (uint32_t i = 0; i < cols; i++) {
			const float r = vfx3d_hash((float)(j * cols + i) * 0.377f + 3.1f);
			/* jitter so the cloud does not look like a grid */
			const float ju = (vfx3d_hash(r * 91.7f) - 0.5f) * 0.8f, jv = (vfx3d_hash(r * 53.3f) - 0.5f) * 0.8f;
			const float u = ((float)i + 0.5f + ju) / (float)cols, v = ((float)j + 0.5f + jv) / (float)rows;
			const uint32_t b = k;
			for (int c = 0; c < 4; c++) {
				vec3_set(&pts[k], u, v, 0.0f);
				vec2_set(&uv[k], u, v);
				vec4_set(&t1[k], corners[c][0], corners[c][1], r, 0.0f);
				k++;
			}
			idx[q++] = b;
			idx[q++] = b + 1;
			idx[q++] = b + 2;
			idx[q++] = b;
			idx[q++] = b + 2;
			idx[q++] = b + 3;
		}
	}
	vfx3d_mesh_build(m, n, pts, NULL, uv, t1, idx, ni, GS_DYNAMIC);
	bfree(pts);
	bfree(uv);
	bfree(t1);
	bfree(idx);
}

static struct vfx3d_mesh *ensure_mesh(struct depth3d *f)
{
	const float aspect = (float)f->cy / (float)f->cx;
	/* only the current mode's mesh is kept */
	const bool want_pillars = f->mode == DM_PILLARS || f->mode == DM_VOXELS, want_points = f->mode == DM_POINTS;
	if (!want_pillars && f->pillars.vb)
		vfx3d_mesh_free(&f->pillars);
	if (!want_points && f->points.vb)
		vfx3d_mesh_free(&f->points);
	if ((want_pillars || want_points) && f->grid.vb)
		vfx3d_mesh_free(&f->grid);
	if (f->mode == DM_PILLARS || f->mode == DM_VOXELS) {
		uint32_t cols = (uint32_t)(f->cells < 8 ? 8 : (f->cells > 160 ? 160 : f->cells));
		uint32_t rows = (uint32_t)((float)cols * aspect + 0.5f);
		if (rows < 1)
			rows = 1;
		const uint32_t key = cols * 10000 + rows;
		if (!f->pillars.vb || f->pillars.key != key) {
			build_pillars(&f->pillars, cols, rows);
			f->pillars.key = key;
		}
		return &f->pillars;
	}
	if (f->mode == DM_POINTS) {
		uint32_t cols = (uint32_t)(f->npoints < 16 ? 16 : (f->npoints > 400 ? 400 : f->npoints));
		uint32_t rows = (uint32_t)((float)cols * aspect + 0.5f);
		if (rows < 1)
			rows = 1;
		const uint32_t key = cols * 10000 + rows;
		if (!f->points.vb || f->points.key != key) {
			build_points(&f->points, cols, rows);
			f->points.key = key;
		}
		return &f->points;
	}
	const uint32_t cols = f->detail == 0 ? 160 : (f->detail == 2 ? 384 : 256);
	uint32_t rows = (uint32_t)((float)cols * aspect + 0.5f);
	if (rows < 1)
		rows = 1;
	const uint32_t key = cols * 10000 + rows;
	if (!f->grid.vb || f->grid.key != key) {
		vfx3d_mesh_grid(&f->grid, cols, rows, 1, GS_DYNAMIC);
		f->grid.key = key;
	}
	return &f->grid;
}

/* ---- depth read back ------------------------------------------------------------------- */

enum { MK_GRID, MK_PILLARS, MK_POINTS };

static int mesh_kind(struct depth3d *f)
{
	if (f->mode == DM_PILLARS || f->mode == DM_VOXELS)
		return MK_PILLARS;
	return f->mode == DM_POINTS ? MK_POINTS : MK_GRID;
}

/* write the depth samples of a mapped stage surface into the dynamic vertex buffer */
static void upload_depth(struct vfx3d_mesh *m, int kind, const uint8_t *data, uint32_t linesize, uint32_t sw,
			 uint32_t sh)
{
	struct gs_vb_data *vbd = gs_vertexbuffer_get_data(m->vb);
	if (!vbd)
		return;
	if (kind == MK_GRID) {
		if (vbd->num != sw * sh)
			return;
		uint32_t k = 0;
		for (uint32_t y = 0; y < sh; y++) {
			const float *row = (const float *)(data + (size_t)y * linesize);
			for (uint32_t x = 0; x < sw; x++)
				vbd->points[k++].z = row[x];
		}
	} else if (kind == MK_PILLARS) {
		if (vbd->num != sw * sh * 24)
			return;
		struct vec4 *t1 = vbd->tvarray[1].array;
		uint32_t k = 0;
		for (uint32_t y = 0; y < sh; y++) {
			const float *row = (const float *)(data + (size_t)y * linesize);
			for (uint32_t x = 0; x < sw; x++) {
				const float d = row[x];
				for (int c = 0; c < 24; c++)
					t1[k++].w = d;
			}
		}
	} else {
		if (vbd->num != sw * sh * 4)
			return;
		uint32_t k = 0;
		for (uint32_t y = 0; y < sh; y++) {
			const float *row = (const float *)(data + (size_t)y * linesize);
			for (uint32_t x = 0; x < sw; x++) {
				const float d = row[x];
				for (int c = 0; c < 4; c++)
					vbd->points[k++].z = d;
			}
		}
	}
	gs_vertexbuffer_flush(m->vb);
}

/* Map last frame's samples into the mesh, then sample this frame's depth for the next one.
 * One frame of latency, but no GPU stall. */
static void sync_depth(struct depth3d *f, struct vfx3d_mesh *m, gs_texture_t *tex, gs_texture_t *dtex)
{
	const int kind = mesh_kind(f);
	uint32_t cols = m->key / 10000, rows = m->key % 10000;
	if (kind == MK_GRID) {
		cols++;
		rows++;
	}

	const int prev = f->stage_cur ^ 1;
	if (f->stage_ready[prev] && f->stage_w[prev] == cols && f->stage_h[prev] == rows) {
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(f->stage[prev], &data, &linesize)) {
			upload_depth(m, kind, data, linesize, cols, rows);
			gs_stagesurface_unmap(f->stage[prev]);
		}
	}
	f->stage_ready[prev] = false;

	const int cur = f->stage_cur;
	if (!f->stage[cur] || f->stage_w[cur] != cols || f->stage_h[cur] != rows) {
		gs_stagesurface_destroy(f->stage[cur]);
		f->stage[cur] = gs_stagesurface_create(cols, rows, GS_R32F);
		f->stage_w[cur] = cols;
		f->stage_h[cur] = rows;
	}
	gs_texrender_reset(f->tr_samp);
	if (f->stage[cur] && gs_texrender_begin(f->tr_samp, cols, rows)) {
		gs_ortho(0.0f, (float)cols, 0.0f, (float)rows, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_reset_blend_state();
		gs_enable_blending(false);
		vfx3d_set_tex(f->effect, "image", tex);
		vfx3d_set_tex(f->effect, "depth_tex", dtex);
		vfx3d_set_float(f->effect, "alpha_cut", f->alpha_cut);
		vfx3d_set_vec2(f->effect, "grid_n", (float)cols, (float)rows);
		vfx3d_set_float(f->effect, "grid_remap", kind == MK_GRID ? 1.0f : 0.0f);
		while (gs_effect_loop(f->effect, "Sample"))
			gs_draw_sprite(NULL, 0, cols, rows);
		gs_blend_state_pop();
		gs_texrender_end(f->tr_samp);
		gs_stage_texture(f->stage[cur], gs_texrender_get_texture(f->tr_samp));
		f->stage_ready[cur] = true;
	}
	f->stage_cur ^= 1;
}

/* ---- render ---------------------------------------------------------------------------- */

static void wobble_angles(struct depth3d *f, float *pitch, float *yaw)
{
	const float a = f->wobble * (1.0f + f->ar_wobble * f->ar_value);
	const float ph = f->phase * 2.0f * (float)M_PI;
	float wx = 0.0f, wy = 0.0f;
	if (f->wobble_shape == 0) { /* circle */
		wy = sinf(ph) * a;
		wx = cosf(ph) * a * 0.6f;
	} else if (f->wobble_shape == 1) { /* sway */
		wy = sinf(ph) * a;
	} else if (f->wobble_shape == 2) { /* figure 8 */
		wy = sinf(ph) * a;
		wx = sinf(ph * 2.0f) * a * 0.5f;
	} else { /* nod */
		wx = sinf(ph) * a * 0.7f;
	}
	*pitch = f->pitch + wx;
	*yaw = f->yaw + wy;
}

static void set_common(struct depth3d *f, gs_effect_t *e, gs_texture_t *tex, gs_texture_t *dtex, float D)
{
	const float strength = f->strength * (1.0f + f->ar_depth * f->ar_value * 2.0f);
	const float el = VFX_RAD(f->light_el), az = VFX_RAD(f->light_az);
	vfx3d_set_tex(e, "image", tex);
	vfx3d_set_tex(e, "depth_tex", dtex);
	vfx3d_set_vec2(e, "size", (float)f->cx, (float)f->cy);
	vfx3d_set_vec2(e, "dtexel", 1.0f / (float)f->depth.w, 1.0f / (float)f->depth.h);
	vfx3d_set_float(e, "strength", strength * (float)f->cy);
	vfx3d_set_float(e, "focus", f->focus);
	vfx3d_set_float(e, "gap", f->gap);
	vfx3d_set_float(e, "voxel", f->mode == DM_VOXELS ? 1.0f : 0.0f);
	vfx3d_set_float(e, "point_size", f->point_size);
	vfx3d_set_float(e, "edge_cut", f->edge_cut);
	vfx3d_set_float(e, "alpha_cut", f->alpha_cut);
	vfx3d_set_float(e, "time", f->t);
	vfx3d_set_color(e, "tint", f->tint);
	vfx3d_set_float(e, "color_mix", f->color_mix);
	vfx3d_set_float(e, "line_count", f->line_count);
	vfx3d_set_float(e, "line_width", f->line_width);
	vfx3d_set_float(e, "glow", f->glow);
	vfx3d_set_float(e, "fill", f->fill);
	vfx3d_set_float(e, "scan_speed", f->scan_speed);
	vfx3d_set_vec3(e, "light_dir", cosf(el) * sinf(az), -sinf(el), -cosf(el) * cosf(az));
	vfx3d_set_float(e, "ambient", f->ambient);
	vfx3d_set_float(e, "diffuse", f->diffuse);
	vfx3d_set_float(e, "specular", f->specular);
	vfx3d_set_float(e, "lighting", f->lighting ? 1.0f : 0.0f);
	vfx3d_set_float(e, "cam_dist", D);
	vfx3d_set_float(e, "zoom", f->zoom);
	vfx3d_set_float(e, "steps", f->steps);

	int style = 0;
	if (f->mode == DM_WIRE)
		style = 1;
	else if (f->mode == DM_SCAN)
		style = 2;
	else if (f->mode == DM_CONTOUR)
		style = 3;
	else if ((f->mode >= DM_PILLARS) && f->holo_tint)
		style = 1;
	vfx3d_set_int(e, "style", style);

	float pitch, yaw;
	wobble_angles(f, &pitch, &yaw);
	/* parallax offset: how far the near plane slides, in uv */
	const float k = strength * 0.5f;
	vfx3d_set_vec2(e, "offset", sinf(VFX_RAD(yaw)) * k * (float)f->cy / (float)f->cx, -sinf(VFX_RAD(pitch)) * k);
	struct matrix4 model, view;
	vfx3d_rot_matrix(&model, pitch, yaw, 0.0f, 1.0f);
	matrix4_identity(&view);
	vfx3d_set_matrix(e, "Model", &model);
	vfx3d_set_matrix(e, "ViewRot", &view);
}

static void depth_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct depth3d *f = data;
	if (!f->cx || !f->cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	vfx3d_debug_begin(&f->dbg);
	gs_texrender_t *tr_in, *tr_out = NULL;
	gs_texture_t *tex = vfx_render_input_scratch(f->context, &tr_in, f->cx, f->cy, 0);
	gs_texture_t *dtex = tex ? vfx3d_depth_build(&f->depth, tex, f->cx, f->cy, &f->dp) : NULL;
	if (!tex || !dtex) {
		vfx_scratch_put(tr_in);
		vfx3d_debug_end(&f->dbg, f->context, NULL, f->cx, f->cy);
		return;
	}

	if (f->mode != DM_PARALLAX) {
		struct vfx3d_mesh *m = ensure_mesh(f);
		if (m->vb)
			sync_depth(f, m, tex, dtex);
	} else {
		/* no mesh mode: no read back at all, and drop stale samples */
		f->stage_ready[0] = f->stage_ready[1] = false;
	}

	tr_out = vfx_scratch_get(GS_RGBA, GS_Z24_S8, f->cx, f->cy);
	if (tr_out && gs_texrender_begin(tr_out, f->cx, f->cy)) {
		struct vec4 clear;
		if (f->bg_on)
			vfx_color_from_int(&clear, f->bg_color);
		else
			vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR | GS_CLEAR_DEPTH, &clear, 1.0f, 0);
		gs_blend_state_push();

		if (f->mode == DM_PARALLAX) {
			set_common(f, f->effect, tex, dtex, 1000.0f);
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			vfx3d_fullscreen(f->effect, "Parallax", f->cx, f->cy);
		} else {
			struct vfx3d_mesh *m = ensure_mesh(f);
			const float d = vfx3d_camera_begin(f->cx, f->cy, f->fov, 1.0f);
			const float D = d * f->distance;
			gs_matrix_translate3f(0.0f, 0.0f, D - d);
			set_common(f, f->effect, tex, dtex, D);
			const enum gs_cull_mode cull = gs_get_cull_mode();
			gs_set_cull_mode(GS_NEITHER);
			gs_enable_depth_test(true);
			gs_depth_function(GS_LESS);
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			const char *tech = f->mode == DM_POINTS ? "Points" : (f->mode >= DM_PILLARS ? "Pillar" : "Relief");
			while (gs_effect_loop(f->effect, tech))
				vfx3d_mesh_draw(m);
			gs_enable_depth_test(false);
			gs_set_cull_mode(cull);
			vfx3d_camera_end();
		}
		gs_blend_state_pop();
		gs_texrender_end(tr_out);
	}
	vfx_scratch_put(tr_in);
	gs_texture_t *out = tr_out ? gs_texrender_get_texture(tr_out) : NULL;
	vfx_draw_texture(out, f->cx, f->cy);
	vfx3d_debug_end(&f->dbg, f->context, out, f->cx, f->cy);
	vfx_scratch_put(tr_out);
}

/* hidden: drop the meshes (the pillar mesh alone is tens of MB with its CPU copy), the read back and the depth
 * targets; everything is rebuilt on the next render */
static void depth_hide(void *data)
{
	struct depth3d *f = data;
	obs_enter_graphics();
	vfx3d_mesh_free(&f->grid);
	vfx3d_mesh_free(&f->pillars);
	vfx3d_mesh_free(&f->points);
	vfx_texrender_release(&f->tr_samp, GS_ZS_NONE);
	vfx3d_depth_release(&f->depth);
	for (int i = 0; i < 2; i++) {
		gs_stagesurface_destroy(f->stage[i]);
		f->stage[i] = NULL;
		f->stage_ready[i] = false;
	}
	obs_leave_graphics();
}

/* ---- properties ------------------------------------------------------------------------ */

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int m = (int)obs_data_get_int(s, "mode");
	const bool mesh = m != DM_PARALLAX;
	const bool lines = m == DM_WIRE || m == DM_SCAN || m == DM_CONTOUR;
	obs_property_set_visible(obs_properties_get(props, "zoom"), !mesh);
	obs_property_set_visible(obs_properties_get(props, "steps"), !mesh);
	obs_property_set_visible(obs_properties_get(props, "g_cam"), mesh);
	obs_property_set_visible(obs_properties_get(props, "detail"), m >= DM_RELIEF && m <= DM_CONTOUR);
	obs_property_set_visible(obs_properties_get(props, "edge_cut"), m >= DM_RELIEF && m <= DM_CONTOUR);
	obs_property_set_visible(obs_properties_get(props, "cells"), m == DM_PILLARS || m == DM_VOXELS);
	obs_property_set_visible(obs_properties_get(props, "gap"), m == DM_PILLARS || m == DM_VOXELS);
	obs_property_set_visible(obs_properties_get(props, "points"), m == DM_POINTS);
	obs_property_set_visible(obs_properties_get(props, "point_size"), m == DM_POINTS);
	obs_property_set_visible(obs_properties_get(props, "holo_tint"), m >= DM_PILLARS);
	obs_property_set_visible(obs_properties_get(props, "line_count"), lines);
	obs_property_set_visible(obs_properties_get(props, "line_width"), lines);
	obs_property_set_visible(obs_properties_get(props, "fill"), lines);
	obs_property_set_visible(obs_properties_get(props, "scan_speed"), lines);
	obs_property_set_visible(obs_properties_get(props, "lighting"), mesh);
	return true;
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	vfx3d_apply_preset_if_changed(s, depth_presets);
	return mode_modified(props, p, s);
}

static void depth_audio_props(obs_properties_t *g)
{
	vfx3d_slider(g, "ar_depth", "Depth.ArDepth", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_wobble", "Depth.ArWobble", 0.0, 100.0, 1.0, "%");
}

static obs_properties_t *depth_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	const char *deg = "\xC2\xB0";

	p = vfx3d_add_presets(props, depth_presets);
	obs_property_set_modified_callback(p, preset_modified);
	p = obs_properties_add_list(props, "mode", obs_module_text("Depth.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Parallax"), DM_PARALLAX);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Relief"), DM_RELIEF);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Wire"), DM_WIRE);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Scan"), DM_SCAN);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Contour"), DM_CONTOUR);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Pillars"), DM_PILLARS);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Voxels"), DM_VOXELS);
	obs_property_list_add_int(p, obs_module_text("Depth.Mode.Points"), DM_POINTS);
	obs_property_set_modified_callback(p, mode_modified);

	obs_properties_t *g = obs_properties_create();
	vfx3d_depth_add_properties(g);
	vfx3d_slider(g, "strength", "Depth.Strength", 0.0, 150.0, 0.5, "%");
	vfx3d_slider(g, "focus", "Depth.Focus", 0.0, 100.0, 1.0, "%");
	obs_properties_add_group(props, "g_depth", obs_module_text("Depth.GroupDepth"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "pitch", "Depth.Tilt", -80.0, 80.0, 0.5, deg);
	vfx3d_slider(g, "yaw", "Depth.Turn", -80.0, 80.0, 0.5, deg);
	vfx3d_slider(g, "wobble", "Depth.Wobble", 0.0, 60.0, 0.5, deg);
	vfx3d_slider(g, "wobble_speed", "Depth.WobbleSpeed", 0.01, 3.0, 0.01, " Hz");
	p = obs_properties_add_list(g, "wobble_shape", obs_module_text("Depth.WobbleShape"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Depth.Wobble.Circle"), 0);
	obs_property_list_add_int(p, obs_module_text("Depth.Wobble.Sway"), 1);
	obs_property_list_add_int(p, obs_module_text("Depth.Wobble.Eight"), 2);
	obs_property_list_add_int(p, obs_module_text("Depth.Wobble.Nod"), 3);
	vfx3d_slider(g, "anim_speed", "V3D.AnimSpeed", 0.0, 400.0, 1.0, "%");
	vfx3d_slider(g, "zoom", "Depth.Zoom", 100.0, 150.0, 0.5, "%");
	vfx3d_slider(g, "steps", "Depth.Steps", 8.0, 64.0, 1.0, NULL);
	obs_properties_add_group(props, "g_motion", obs_module_text("Depth.GroupMotion"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	p = obs_properties_add_list(g, "detail", obs_module_text("Depth.Detail"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Depth.Detail.Low"), 0);
	obs_property_list_add_int(p, obs_module_text("Depth.Detail.Mid"), 1);
	obs_property_list_add_int(p, obs_module_text("Depth.Detail.High"), 2);
	vfx3d_slider(g, "edge_cut", "Depth.EdgeCut", 5.0, 100.0, 1.0, "%");
	obs_properties_add_int_slider(g, "cells", obs_module_text("Depth.Cells"), 8, 160, 1);
	vfx3d_slider(g, "gap", "Depth.Gap", 0.0, 80.0, 1.0, "%");
	obs_properties_add_int_slider(g, "points", obs_module_text("Depth.Points"), 16, 400, 1);
	vfx3d_slider(g, "point_size", "Depth.PointSize", 0.5, 20.0, 0.1, " px");
	vfx3d_slider(g, "alpha_cut", "Depth.AlphaCut", 0.0, 100.0, 1.0, "%");
	obs_properties_add_group(props, "g_geo", obs_module_text("Depth.GroupGeometry"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "holo_tint", obs_module_text("Depth.HoloTint"));
	obs_properties_add_color(g, "tint", obs_module_text("Depth.Tint"));
	vfx3d_slider(g, "color_mix", "Depth.ColorMix", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "line_count", "Depth.LineCount", 4.0, 400.0, 1.0, NULL);
	vfx3d_slider(g, "line_width", "Depth.LineWidth", 0.3, 6.0, 0.1, " px");
	vfx3d_slider(g, "glow", "Depth.Glow", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "fill", "Depth.Fill", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "scan_speed", "Depth.ScanSpeed", -40.0, 40.0, 0.5, NULL);
	obs_properties_add_group(props, "g_holo", obs_module_text("Depth.GroupHolo"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "fov", "V3D.Fov", 5.0, 120.0, 1.0, deg);
	vfx3d_slider(g, "distance", "V3D.Distance", 30.0, 400.0, 1.0, "%");
	obs_properties_add_group(props, "g_cam", obs_module_text("V3D.GroupCamera"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "light_az", "V3D.LightAz", -180.0, 180.0, 1.0, deg);
	vfx3d_slider(g, "light_el", "V3D.LightEl", -90.0, 90.0, 1.0, deg);
	vfx3d_slider(g, "ambient", "V3D.Ambient", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "diffuse", "V3D.Diffuse", 0.0, 200.0, 1.0, "%");
	vfx3d_slider(g, "specular", "V3D.Specular", 0.0, 200.0, 1.0, "%");
	obs_properties_add_group(props, "lighting", obs_module_text("V3D.GroupLight"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	obs_properties_add_color_alpha(g, "bg_color", obs_module_text("V3D.BgColor"));
	obs_properties_add_group(props, "bg_on", obs_module_text("V3D.GroupBackground"), OBS_GROUP_CHECKABLE, g);

	vfx_audio_add_properties(props, depth_audio_props);
	return props;
}

static void depth_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "preset", 0);
	obs_data_set_default_int(s, "preset_last", 0);
	obs_data_set_default_int(s, "mode", DM_PARALLAX);
	vfx3d_depth_defaults(s);
	obs_data_set_default_double(s, "strength", 30.0);
	obs_data_set_default_double(s, "focus", 50.0);
	obs_data_set_default_double(s, "pitch", 0.0);
	obs_data_set_default_double(s, "yaw", 0.0);
	obs_data_set_default_double(s, "wobble", 12.0);
	obs_data_set_default_double(s, "wobble_speed", 0.25);
	obs_data_set_default_int(s, "wobble_shape", 0);
	obs_data_set_default_double(s, "anim_speed", 100.0);
	obs_data_set_default_double(s, "zoom", 106.0);
	obs_data_set_default_double(s, "steps", 32.0);
	obs_data_set_default_int(s, "detail", 1);
	obs_data_set_default_double(s, "edge_cut", 40.0);
	obs_data_set_default_int(s, "cells", 96);
	obs_data_set_default_double(s, "gap", 10.0);
	obs_data_set_default_int(s, "points", 220);
	obs_data_set_default_double(s, "point_size", 3.0);
	obs_data_set_default_double(s, "alpha_cut", 10.0);
	obs_data_set_default_bool(s, "holo_tint", false);
	obs_data_set_default_int(s, "tint", 0xFFFFC040);
	obs_data_set_default_double(s, "color_mix", 50.0);
	obs_data_set_default_double(s, "line_count", 80.0);
	obs_data_set_default_double(s, "line_width", 1.2);
	obs_data_set_default_double(s, "glow", 50.0);
	obs_data_set_default_double(s, "fill", 8.0);
	obs_data_set_default_double(s, "scan_speed", 0.0);
	obs_data_set_default_double(s, "fov", 35.0);
	obs_data_set_default_double(s, "distance", 115.0);
	obs_data_set_default_bool(s, "lighting", true);
	obs_data_set_default_double(s, "light_az", -30.0);
	obs_data_set_default_double(s, "light_el", 35.0);
	obs_data_set_default_double(s, "ambient", 60.0);
	obs_data_set_default_double(s, "diffuse", 55.0);
	obs_data_set_default_double(s, "specular", 15.0);
	obs_data_set_default_bool(s, "bg_on", false);
	obs_data_set_default_int(s, "bg_color", 0xFF000000);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_depth", 40.0);
	obs_data_set_default_double(s, "ar_wobble", 30.0);
}

struct obs_source_info myobs_depth3d_filter = {
	.id = "myobs_depth3d_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = depth_name,
	.create = depth_create,
	.destroy = depth_destroy,
	.update = depth_update,
	.video_tick = depth_tick,
	.video_render = depth_render,
	.hide = depth_hide,
	.get_properties = depth_properties,
	.get_defaults = depth_defaults,
};
