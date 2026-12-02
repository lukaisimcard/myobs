/*
 * myobs VFX: Fold / Shatter 3D
 *
 * Cuts the source into pieces that move in 3D: glass shatter, origami accordion strips,
 * flipping tiles, venetian blinds, letter fold and rolling cube tiles. The motion is a
 * function of one progress value (0 = whole, 1 = apart), computed in the vertex shader,
 * so a single static mesh draw per frame.
 * Playback: ping-pong loop, one-way loop, hotkey / beat trigger, or manual.
 * Also registered as a scene transition (old scene breaks / flips into the new one).
 */

#include "vfx-common.h"
#include "vfx-audio.h"
#include "vfx3d-common.h"

enum fold_mode {
	FM_SHATTER,
	FM_ORIGAMI,
	FM_FLIP,
	FM_BLINDS,
	FM_LETTER,
	FM_CUBES,
};

enum fold_play {
	FP_PINGPONG,
	FP_LOOP,
	FP_TRIGGER,
	FP_MANUAL,
};

static const struct vfx3d_preset fold_presets[] = {
	{"Fold.P.Shatter", "mode=0;pieces=14;play=0;duration=1.6;hold=1.2;force=100;spin=100;gravity=50;spread=25;order=2;pitch=0"},
	{"Fold.P.Explode", "mode=0;pieces=22;play=0;duration=1.0;hold=0.3;force=150;spin=160;gravity=0;depth_push=120;spread=10;order=2;fade=40"},
	{"Fold.P.Crumble", "mode=0;pieces=18;play=0;duration=2.0;hold=1.0;force=25;spin=60;gravity=140;spread=60;order=1;fade=60"},
	{"Fold.P.Origami", "mode=1;pieces=8;play=0;duration=1.8;hold=0.8;fold_angle=55;depth_push=50;pitch=8;yaw=0;light_az=-70;ambient=30;diffuse=110"},
	{"Fold.P.Flip", "mode=2;pieces=10;play=0;duration=1.6;hold=1.2;spread=55;order=4;lift=40;back=0"},
	{"Fold.P.FlipRandom", "mode=2;pieces=16;play=0;duration=1.6;hold=1.2;spread=70;order=3;lift=20;axis=1;back=0"},
	{"Fold.P.Blinds", "mode=3;pieces=12;play=0;duration=1.4;hold=1.0;spread=40;order=1;back=0;lift=40"},
	{"Fold.P.Letter", "mode=4;play=0;duration=1.8;hold=1.0;fold_angle=90;depth_push=50;pitch=20"},
	{"Fold.P.Cubes", "mode=5;pieces=8;play=0;duration=1.6;hold=1.0;spread=50;order=0;lift=40;back=0"},
	{"Fold.P.Glow", "mode=2;pieces=12;play=0;duration=1.4;hold=1.0;spread=60;order=2;gap=6;edge_glow=150;back=0;lift=30"},
	{NULL, NULL},
};

/* everything the shared draw needs */
struct fold_look {
	int mode, pieces, order, back;
	float jitter, spread, force, spin, gravity, origin_x, origin_y, depth_push, fade;
	float fold_angle, axis, lift, gap;
	long long back_color, edge_color;
	float pitch, yaw, roll, fov, distance;
	bool lighting;
	float ambient, diffuse, specular, edge_glow, light_az, light_el;
};

struct fold_gfx {
	gs_effect_t *effect;
	gs_texrender_t *tr_out;
	struct vfx3d_mesh mesh;
	uint32_t mesh_key;
};

struct fold3d {
	obs_source_t *context;
	obs_weak_source_t *back_ref;
	char *back_name;
	struct fold_gfx gfx;
	struct fold_look look;
	struct vfx3d_debug dbg;
	struct vfx_audio audio;
	obs_hotkey_id hk;
	uint32_t cx, cy;

	int play;
	float duration, hold, manual, anim_speed;
	float ar_trigger, ar_progress;
	float t, trig_t, ar_value;
	bool triggered;
	float progress;
};

static float pct(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k) / 100.0f;
}

static float dbl(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k);
}

static void read_look(struct fold_look *l, obs_data_t *s)
{
	l->mode = (int)obs_data_get_int(s, "mode");
	l->pieces = (int)obs_data_get_int(s, "pieces");
	l->order = (int)obs_data_get_int(s, "order");
	l->back = (int)obs_data_get_int(s, "back");
	l->jitter = pct(s, "jitter");
	l->spread = pct(s, "spread");
	l->force = pct(s, "force");
	l->spin = pct(s, "spin");
	l->gravity = pct(s, "gravity");
	l->origin_x = pct(s, "origin_x");
	l->origin_y = pct(s, "origin_y");
	l->depth_push = pct(s, "depth_push");
	l->fade = pct(s, "fade");
	l->fold_angle = dbl(s, "fold_angle");
	l->axis = obs_data_get_bool(s, "axis") ? 1.0f : 0.0f;
	l->lift = pct(s, "lift");
	l->gap = pct(s, "gap");
	l->back_color = obs_data_get_int(s, "back_color");
	l->edge_color = obs_data_get_int(s, "edge_color");
	l->pitch = dbl(s, "pitch");
	l->yaw = dbl(s, "yaw");
	l->roll = dbl(s, "roll");
	l->fov = dbl(s, "fov");
	l->distance = pct(s, "distance");
	l->lighting = obs_data_get_bool(s, "lighting");
	l->ambient = pct(s, "ambient");
	l->diffuse = pct(s, "diffuse");
	l->specular = pct(s, "specular");
	l->edge_glow = pct(s, "edge_glow");
	l->light_az = dbl(s, "light_az");
	l->light_el = dbl(s, "light_el");
}

/* ---- meshes ---------------------------------------------------------------------------- */

static void grid_for(const struct fold_look *l, uint32_t cx, uint32_t cy, uint32_t *cols, uint32_t *rows)
{
	uint32_t n = (uint32_t)(l->pieces < 1 ? 1 : (l->pieces > 64 ? 64 : l->pieces));
	const float aspect = (float)cy / (float)cx;
	if (l->mode == FM_ORIGAMI) {
		*cols = n < 2 ? 2 : n;
		*rows = 1;
	} else if (l->mode == FM_BLINDS) {
		*cols = 1;
		*rows = n < 2 ? 2 : n;
	} else if (l->mode == FM_LETTER) {
		*cols = 1;
		*rows = 3;
	} else {
		*cols = n;
		*rows = (uint32_t)((float)n * aspect + 0.5f);
		if (*rows < 1)
			*rows = 1;
	}
}

static void build_tiles(struct vfx3d_mesh *m, uint32_t cols, uint32_t rows, uint32_t faces)
{
	const uint32_t n = cols * rows * 4 * faces, ni = cols * rows * 6 * faces;
	struct vec3 *pts = bmalloc(sizeof(struct vec3) * n);
	struct vec3 *nrm = bmalloc(sizeof(struct vec3) * n);
	struct vec2 *uv = bmalloc(sizeof(struct vec2) * n);
	struct vec4 *t1 = bmalloc(sizeof(struct vec4) * n);
	uint32_t *idx = bmalloc(sizeof(uint32_t) * ni);
	uint32_t k = 0, q = 0;
	for (uint32_t j = 0; j < rows; j++) {
		for (uint32_t i = 0; i < cols; i++) {
			const float u0 = (float)i / (float)cols, u1 = (float)(i + 1) / (float)cols;
			const float v0 = (float)j / (float)rows, v1 = (float)(j + 1) / (float)rows;
			const float s = (float)(j * cols + i);
			const float r1 = vfx3d_hash(s * 0.731f + 0.1f), r2 = vfx3d_hash(s * 1.37f + 7.0f),
				    r3 = vfx3d_hash(s * 2.11f + 3.0f);
			const float corners[4][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
			for (uint32_t fc = 0; fc < faces; fc++) {
				const uint32_t b = k;
				for (int c = 0; c < 4; c++) {
					vec3_set(&pts[k], corners[c][0], corners[c][1], (float)fc);
					vec2_set(&uv[k], corners[c][0], corners[c][1]);
					vec3_set(&nrm[k], r1, r2, r3);
					vec4_set(&t1[k], (u0 + u1) * 0.5f, (v0 + v1) * 0.5f, (float)i, (float)j);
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
	vfx3d_mesh_build(m, n, pts, nrm, uv, t1, idx, ni, 0);
	bfree(pts);
	bfree(nrm);
	bfree(uv);
	bfree(t1);
	bfree(idx);
}

/* jittered grid split into triangles, every triangle has its own 3 vertices */
static void build_shards(struct vfx3d_mesh *m, uint32_t cols, uint32_t rows, float jitter)
{
	const uint32_t np = (cols + 1) * (rows + 1);
	struct vec2 *gp = bmalloc(sizeof(struct vec2) * np);
	for (uint32_t y = 0; y <= rows; y++) {
		for (uint32_t x = 0; x <= cols; x++) {
			float u = (float)x / (float)cols, v = (float)y / (float)rows;
			const float s = (float)(y * (cols + 1) + x);
			if (x > 0 && x < cols)
				u += (vfx3d_hash(s * 0.913f + 1.3f) - 0.5f) * jitter / (float)cols;
			if (y > 0 && y < rows)
				v += (vfx3d_hash(s * 1.771f + 5.1f) - 0.5f) * jitter / (float)rows;
			vec2_set(&gp[y * (cols + 1) + x], u, v);
		}
	}
	const uint32_t ntri = cols * rows * 2, n = ntri * 3;
	struct vec3 *pts = bmalloc(sizeof(struct vec3) * n);
	struct vec3 *nrm = bmalloc(sizeof(struct vec3) * n);
	struct vec2 *uv = bmalloc(sizeof(struct vec2) * n);
	struct vec4 *t1 = bmalloc(sizeof(struct vec4) * n);
	uint32_t *idx = bmalloc(sizeof(uint32_t) * n);
	uint32_t k = 0;
	for (uint32_t y = 0; y < rows; y++) {
		for (uint32_t x = 0; x < cols; x++) {
			const uint32_t a = y * (cols + 1) + x, b = a + 1, c = a + cols + 1, d = c + 1;
			const float s = (float)(y * cols + x);
			const bool flip = vfx3d_hash(s * 3.33f + 0.7f) > 0.5f;
			uint32_t tris[2][3];
			if (flip) {
				tris[0][0] = a, tris[0][1] = b, tris[0][2] = d;
				tris[1][0] = a, tris[1][1] = d, tris[1][2] = c;
			} else {
				tris[0][0] = a, tris[0][1] = b, tris[0][2] = c;
				tris[1][0] = b, tris[1][1] = d, tris[1][2] = c;
			}
			for (int t = 0; t < 2; t++) {
				struct vec2 cen;
				vec2_set(&cen, 0.0f, 0.0f);
				for (int c3 = 0; c3 < 3; c3++)
					vec2_add(&cen, &cen, &gp[tris[t][c3]]);
				vec2_mulf(&cen, &cen, 1.0f / 3.0f);
				const float ts = s * 2.0f + (float)t;
				const float r1 = vfx3d_hash(ts * 0.731f + 0.1f), r2 = vfx3d_hash(ts * 1.37f + 7.0f),
					    r3 = vfx3d_hash(ts * 2.11f + 3.0f);
				for (int c3 = 0; c3 < 3; c3++) {
					const struct vec2 *p = &gp[tris[t][c3]];
					vec3_set(&pts[k], p->x, p->y, 0.0f);
					vec2_set(&uv[k], p->x, p->y);
					vec3_set(&nrm[k], r1, r2, r3);
					vec4_set(&t1[k], cen.x, cen.y, (float)x, (float)y);
					idx[k] = k;
					k++;
				}
			}
		}
	}
	vfx3d_mesh_build(m, n, pts, nrm, uv, t1, idx, n, 0);
	bfree(gp);
	bfree(pts);
	bfree(nrm);
	bfree(uv);
	bfree(t1);
	bfree(idx);
}

static void ensure_mesh(struct fold_gfx *g, const struct fold_look *l, uint32_t cx, uint32_t cy, uint32_t *cols,
			uint32_t *rows)
{
	grid_for(l, cx, cy, cols, rows);
	const uint32_t jit = l->mode == FM_SHATTER ? (uint32_t)(l->jitter * 100.0f) + 1 : (l->mode == FM_CUBES ? 999 : 0);
	const uint32_t key = (*cols * 1000 + *rows) * 1000 + jit;
	if (g->mesh.vb && g->mesh_key == key)
		return;
	if (l->mode == FM_SHATTER)
		build_shards(&g->mesh, *cols, *rows, l->jitter);
	else
		build_tiles(&g->mesh, *cols, *rows, l->mode == FM_CUBES ? 2 : 1);
	g->mesh_key = key;
}

/* ---- shared render ----------------------------------------------------------------------
 * front = the source (or transition A), back = image on the back / behind the pieces (B).
 * Returns the output texture (cx x cy). */
static gs_texture_t *fold_draw(struct fold_gfx *g, const struct fold_look *l, gs_texture_t *front,
			       gs_texture_t *back, bool back_behind, float progress, float time, uint32_t cx,
			       uint32_t cy)
{
	uint32_t cols, rows;
	ensure_mesh(g, l, cx, cy, &cols, &rows);
	gs_effect_t *e = g->effect;

	gs_texrender_reset(g->tr_out);
	if (!gs_texrender_begin(g->tr_out, cx, cy))
		return NULL;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR | GS_CLEAR_DEPTH, &clear, 1.0f, 0);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	if (back && back_behind) {
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		vfx3d_set_tex(e, "image2", back);
		while (gs_effect_loop(e, "Back"))
			gs_draw_sprite(NULL, 0, cx, cy);
	}

	if (progress <= 0.0005f && l->gap <= 0.0f && l->pitch == 0.0f && l->yaw == 0.0f && l->roll == 0.0f) {
		/* fully assembled and flat: plain copy (exact, and no seams) */
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		vfx_draw_texture(front, cx, cy);
	} else {
		const float d = vfx3d_camera_begin(cx, cy, l->fov, 1.0f);
		const float D = d * l->distance;
		gs_matrix_translate3f(0.0f, 0.0f, D - d);
		const float el = VFX_RAD(l->light_el), az = VFX_RAD(l->light_az);
		struct matrix4 model, view;
		vfx3d_rot_matrix(&model, l->pitch, l->yaw, l->roll, 1.0f);
		matrix4_identity(&view);
		vfx3d_set_matrix(e, "Model", &model);
		vfx3d_set_matrix(e, "ViewRot", &view);
		vfx3d_set_tex(e, "image", front);
		vfx3d_set_tex(e, "image2", back ? back : front);
		vfx3d_set_int(e, "mode", l->mode);
		vfx3d_set_vec2(e, "size", (float)cx, (float)cy);
		vfx3d_set_vec2(e, "grid", (float)cols, (float)rows);
		vfx3d_set_float(e, "progress", progress);
		vfx3d_set_float(e, "time", time);
		vfx3d_set_float(e, "spread", l->spread);
		vfx3d_set_int(e, "order", l->order);
		vfx3d_set_float(e, "force", l->force);
		vfx3d_set_float(e, "spin", l->spin);
		vfx3d_set_float(e, "gravity", l->gravity);
		vfx3d_set_vec2(e, "origin", 0.5f + l->origin_x * 0.5f, 0.5f + l->origin_y * 0.5f);
		vfx3d_set_float(e, "depth_push", l->depth_push);
		vfx3d_set_float(e, "fold_angle", VFX_RAD(l->fold_angle));
		vfx3d_set_float(e, "axis", l->mode == FM_BLINDS ? 1.0f : l->axis);
		vfx3d_set_float(e, "lift", l->lift);
		vfx3d_set_float(e, "gap", l->gap);
		float bm = (float)l->back; /* 0 mirrored, 1 image2, 2 color */
		if (bm > 0.5f && bm < 1.5f && !back)
			bm = 0.0f;
		vfx3d_set_float(e, "back_mode", bm);
		vfx3d_set_color(e, "back_color", l->back_color);
		vfx3d_set_float(e, "fade", l->fade);
		vfx3d_set_float(e, "cam_dist", D);
		vfx3d_set_vec3(e, "light_dir", cosf(el) * sinf(az), -sinf(el), -cosf(el) * cosf(az));
		vfx3d_set_float(e, "ambient", l->ambient);
		vfx3d_set_float(e, "diffuse", l->diffuse);
		vfx3d_set_float(e, "specular", l->specular);
		vfx3d_set_float(e, "lighting", l->lighting ? 1.0f : 0.0f);
		vfx3d_set_float(e, "edge_glow", l->edge_glow);
		vfx3d_set_color(e, "edge_color", l->edge_color);

		const enum gs_cull_mode cull = gs_get_cull_mode();
		gs_set_cull_mode(GS_NEITHER);
		gs_enable_depth_test(true);
		gs_depth_function(GS_LESS);
		while (gs_effect_loop(e, l->mode == FM_SHATTER ? "Shard" : "Draw"))
			vfx3d_mesh_draw(&g->mesh);
		gs_enable_depth_test(false);
		gs_set_cull_mode(cull);
		vfx3d_camera_end();
	}
	gs_blend_state_pop();
	gs_texrender_end(g->tr_out);
	return gs_texrender_get_texture(g->tr_out);
}

static bool gfx_init(struct fold_gfx *g)
{
	g->effect = vfx_load_effect("fold3d.effect");
	g->tr_out = gs_texrender_create(GS_RGBA, GS_Z24_S8);
	return g->effect != NULL;
}

static void gfx_free(struct fold_gfx *g)
{
	gs_effect_destroy(g->effect);
	gs_texrender_destroy(g->tr_out);
	vfx3d_mesh_free(&g->mesh);
}

/* ---- properties shared by filter and transition ---------------------------------------- */

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int m = (int)obs_data_get_int(s, "mode");
	const bool shat = m == FM_SHATTER;
	const bool tiles = m == FM_FLIP || m == FM_BLINDS || m == FM_CUBES;
	obs_property_set_visible(obs_properties_get(props, "pieces"), m != FM_LETTER);
	obs_property_set_visible(obs_properties_get(props, "jitter"), shat);
	obs_property_set_visible(obs_properties_get(props, "force"), shat);
	obs_property_set_visible(obs_properties_get(props, "spin"), shat);
	obs_property_set_visible(obs_properties_get(props, "gravity"), shat);
	obs_property_set_visible(obs_properties_get(props, "origin_x"), shat || m == FM_FLIP || m == FM_CUBES);
	obs_property_set_visible(obs_properties_get(props, "origin_y"), shat || m == FM_FLIP || m == FM_CUBES);
	obs_property_set_visible(obs_properties_get(props, "fade"), shat);
	obs_property_set_visible(obs_properties_get(props, "fold_angle"), m == FM_ORIGAMI || m == FM_LETTER);
	obs_property_set_visible(obs_properties_get(props, "axis"), m == FM_FLIP || m == FM_CUBES);
	obs_property_set_visible(obs_properties_get(props, "lift"), tiles);
	obs_property_set_visible(obs_properties_get(props, "spread"), m != FM_ORIGAMI && m != FM_LETTER);
	obs_property_set_visible(obs_properties_get(props, "order"), m != FM_ORIGAMI && m != FM_LETTER);
	obs_property_set_visible(obs_properties_get(props, "back"), !shat);
	obs_property_set_visible(obs_properties_get(props, "back_color"), !shat);
	obs_property_set_visible(obs_properties_get(props, "back_source"), !shat && obs_data_get_int(s, "back") == 1);
	obs_property_set_visible(obs_properties_get(props, "edge_glow"), !shat);
	obs_property_set_visible(obs_properties_get(props, "edge_color"), !shat);
	return true;
}

static bool add_source_name(void *data, obs_source_t *src)
{
	if (obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) {
		const char *n = obs_source_get_name(src);
		if (n && *n)
			obs_property_list_add_string(data, n, n);
	}
	return true;
}

static void add_look_props(obs_properties_t *props, bool transition)
{
	const char *deg = "\xC2\xB0";
	obs_property_t *p = obs_properties_add_list(props, "mode", obs_module_text("Fold.Mode"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Fold.Mode.Shatter"), FM_SHATTER);
	obs_property_list_add_int(p, obs_module_text("Fold.Mode.Origami"), FM_ORIGAMI);
	obs_property_list_add_int(p, obs_module_text("Fold.Mode.Flip"), FM_FLIP);
	obs_property_list_add_int(p, obs_module_text("Fold.Mode.Blinds"), FM_BLINDS);
	obs_property_list_add_int(p, obs_module_text("Fold.Mode.Letter"), FM_LETTER);
	obs_property_list_add_int(p, obs_module_text("Fold.Mode.Cubes"), FM_CUBES);
	obs_property_set_modified_callback(p, mode_modified);

	obs_properties_t *g = obs_properties_create();
	vfx3d_slider(g, "pieces", "Fold.Pieces", 1.0, 64.0, 1.0, NULL);
	vfx3d_slider(g, "jitter", "Fold.Jitter", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "gap", "Fold.Gap", 0.0, 50.0, 0.5, "%");
	vfx3d_slider(g, "spread", "Fold.Spread", 0.0, 95.0, 1.0, "%");
	p = obs_properties_add_list(g, "order", obs_module_text("Fold.Order"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Fold.Order.LeftRight"), 0);
	obs_property_list_add_int(p, obs_module_text("Fold.Order.TopBottom"), 1);
	obs_property_list_add_int(p, obs_module_text("Fold.Order.CenterOut"), 2);
	obs_property_list_add_int(p, obs_module_text("Fold.Order.Random"), 3);
	obs_property_list_add_int(p, obs_module_text("Fold.Order.Diagonal"), 4);
	vfx3d_slider(g, "force", "Fold.Force", 0.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "spin", "Fold.Spin", 0.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "gravity", "Fold.Gravity", -100.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "depth_push", "Fold.DepthPush", 0.0, 300.0, 1.0, "%");
	vfx3d_slider(g, "origin_x", "Fold.OriginX", -100.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "origin_y", "Fold.OriginY", -100.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "fade", "Fold.Fade", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "fold_angle", "Fold.FoldAngle", 0.0, 90.0, 0.5, deg);
	obs_properties_add_bool(g, "axis", obs_module_text("Fold.Axis"));
	vfx3d_slider(g, "lift", "Fold.Lift", 0.0, 200.0, 1.0, "%");
	if (!transition) {
		p = obs_properties_add_list(g, "back", obs_module_text("Fold.Back"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, obs_module_text("Fold.Back.Picture"), 0);
		obs_property_list_add_int(p, obs_module_text("Fold.Back.Color"), 2);
		obs_property_list_add_int(p, obs_module_text("Fold.Back.Source"), 1);
		obs_property_set_modified_callback(p, mode_modified);
		obs_properties_add_color_alpha(g, "back_color", obs_module_text("Fold.BackColor"));
		p = obs_properties_add_list(g, "back_source", obs_module_text("Fold.BackSource"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(p, "", "");
		obs_enum_sources(add_source_name, p);
		obs_enum_scenes(add_source_name, p);
	}
	obs_properties_add_group(props, "g_pieces", obs_module_text("Fold.GroupPieces"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	vfx3d_slider(g, "pitch", "Shapes.Pitch", -80.0, 80.0, 0.5, deg);
	vfx3d_slider(g, "yaw", "Shapes.Yaw", -80.0, 80.0, 0.5, deg);
	vfx3d_slider(g, "roll", "Shapes.Roll", -180.0, 180.0, 0.5, deg);
	vfx3d_slider(g, "fov", "V3D.Fov", 5.0, 120.0, 1.0, deg);
	vfx3d_slider(g, "distance", "Fold.Distance", 50.0, 300.0, 1.0, "%");
	obs_properties_add_bool(g, "lighting", obs_module_text("Fold.Lighting"));
	vfx3d_slider(g, "light_az", "Fold.LightAz", -180.0, 180.0, 1.0, deg);
	vfx3d_slider(g, "light_el", "Fold.LightEl", -90.0, 90.0, 1.0, deg);
	vfx3d_slider(g, "ambient", "Fold.Ambient", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "diffuse", "Fold.Diffuse", 0.0, 150.0, 1.0, "%");
	vfx3d_slider(g, "specular", "Fold.Specular", 0.0, 150.0, 1.0, "%");
	vfx3d_slider(g, "edge_glow", "Fold.EdgeGlow", 0.0, 300.0, 1.0, "%");
	obs_properties_add_color(g, "edge_color", obs_module_text("Fold.EdgeColor"));
	obs_properties_add_group(props, "g_cam", obs_module_text("Fold.GroupCamera"), OBS_GROUP_NORMAL, g);
}

static void look_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "mode", FM_SHATTER);
	obs_data_set_default_int(s, "pieces", 14);
	obs_data_set_default_double(s, "jitter", 70.0);
	obs_data_set_default_double(s, "gap", 0.0);
	obs_data_set_default_double(s, "spread", 30.0);
	obs_data_set_default_int(s, "order", 2);
	obs_data_set_default_double(s, "force", 100.0);
	obs_data_set_default_double(s, "spin", 100.0);
	obs_data_set_default_double(s, "gravity", 50.0);
	obs_data_set_default_double(s, "depth_push", 60.0);
	obs_data_set_default_double(s, "origin_x", 0.0);
	obs_data_set_default_double(s, "origin_y", 0.0);
	obs_data_set_default_double(s, "fade", 0.0);
	obs_data_set_default_double(s, "fold_angle", 70.0);
	obs_data_set_default_bool(s, "axis", false);
	obs_data_set_default_double(s, "lift", 30.0);
	obs_data_set_default_int(s, "back", 0);
	obs_data_set_default_int(s, "back_color", 0xFF201A1A);
	obs_data_set_default_double(s, "pitch", 0.0);
	obs_data_set_default_double(s, "yaw", 0.0);
	obs_data_set_default_double(s, "roll", 0.0);
	obs_data_set_default_double(s, "fov", 40.0);
	obs_data_set_default_double(s, "distance", 100.0);
	obs_data_set_default_bool(s, "lighting", true);
	obs_data_set_default_double(s, "light_az", -25.0);
	obs_data_set_default_double(s, "light_el", 30.0);
	obs_data_set_default_double(s, "ambient", 55.0);
	obs_data_set_default_double(s, "diffuse", 60.0);
	obs_data_set_default_double(s, "specular", 35.0);
	obs_data_set_default_double(s, "edge_glow", 0.0);
	obs_data_set_default_int(s, "edge_color", 0xFF40C0FF);
}

/* ---- filter ---------------------------------------------------------------------------- */

static const char *fold_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Fold3D");
}

static void fold_update(void *data, obs_data_t *s)
{
	struct fold3d *f = data;
	vfx3d_apply_preset_if_changed(s, fold_presets);
	read_look(&f->look, s);
	f->play = (int)obs_data_get_int(s, "play");
	f->duration = fmaxf(0.05f, dbl(s, "duration"));
	f->hold = fmaxf(0.0f, dbl(s, "hold"));
	f->manual = pct(s, "manual");
	f->anim_speed = pct(s, "anim_speed");
	f->ar_trigger = pct(s, "ar_trigger");
	f->ar_progress = pct(s, "ar_progress");
	const char *bn = obs_data_get_string(s, "back_source");
	if (!f->back_name || strcmp(f->back_name, bn) != 0) {
		bfree(f->back_name);
		f->back_name = bstrdup(bn);
		obs_weak_source_release(f->back_ref);
		f->back_ref = NULL;
		obs_source_t *src = *bn ? obs_get_source_by_name(bn) : NULL;
		if (src) {
			f->back_ref = obs_source_get_weak_source(src);
			obs_source_release(src);
		}
	}
	vfx_audio_update(&f->audio, s);
}

static void fold_destroy(void *data)
{
	struct fold3d *f = data;
	obs_hotkey_unregister(f->hk);
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gfx_free(&f->gfx);
	vfx3d_debug_free(&f->dbg);
	obs_leave_graphics();
	obs_weak_source_release(f->back_ref);
	bfree(f->back_name);
	bfree(f);
}

static void hk_trigger(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct fold3d *f = data;
	if (pressed) {
		f->triggered = true;
		f->trig_t = 0.0f;
	}
}

static void *fold_create(obs_data_t *settings, obs_source_t *context)
{
	struct fold3d *f = bzalloc(sizeof(*f));
	f->context = context;
	f->hk = OBS_INVALID_HOTKEY_ID;
	vfx_audio_init(&f->audio);
	vfx3d_debug_init(&f->dbg);
	obs_enter_graphics();
	const bool ok = gfx_init(&f->gfx);
	obs_leave_graphics();
	if (!ok) {
		fold_destroy(f);
		return NULL;
	}
	f->hk = obs_hotkey_register_source(context, "myobs_vfx.fold_trigger", obs_module_text("Fold.Hotkey"),
					   hk_trigger, f);
	fold_update(f, settings);
	return f;
}

/* out (duration), hold, back (duration), rest (hold): progress 0..1..0 */
static float cycle_progress(float t, float dur, float hold, bool *done)
{
	const float a = dur, b = a + hold, c = b + dur;
	*done = false;
	if (t < a)
		return t / dur;
	if (t < b)
		return 1.0f;
	if (t < c)
		return 1.0f - (t - b) / dur;
	*done = true;
	return 0.0f;
}

static void fold_tick(void *data, float seconds)
{
	struct fold3d *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	f->cx = target ? obs_source_get_base_width(target) : 0;
	f->cy = target ? obs_source_get_base_height(target) : 0;
	vfx3d_debug_tick(&f->dbg, seconds);
	const bool beat = vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	if (!f->audio.enabled)
		f->ar_value = 0.0f;
	if (beat && f->ar_trigger > 0.0f && (!f->triggered || f->trig_t > f->duration * 2.0f + f->hold)) {
		f->triggered = true;
		f->trig_t = 0.0f;
	}
	const float dt = seconds * f->anim_speed;
	f->t = fmodf(f->t + dt, 36000.0f);

	float p = 0.0f;
	bool done;
	if (f->play == FP_PINGPONG) {
		const float period = 2.0f * (f->duration + f->hold);
		p = cycle_progress(fmodf(f->t, period), f->duration, f->hold, &done);
	} else if (f->play == FP_LOOP) {
		/* apart then snap back together, repeat */
		const float period = f->duration + f->hold;
		const float lt = fmodf(f->t, period);
		p = lt < f->duration ? lt / f->duration : 0.0f;
	} else if (f->play == FP_TRIGGER) {
		if (f->triggered) {
			f->trig_t += dt;
			p = cycle_progress(f->trig_t, f->duration, f->hold, &done);
			if (done)
				f->triggered = false;
		}
	} else {
		p = f->manual;
	}
	if (f->play != FP_TRIGGER && f->triggered) {
		/* hotkey / beat in other modes: play one extra cycle on top */
		f->trig_t += dt;
		const float q = cycle_progress(f->trig_t, f->duration, f->hold, &done);
		p = fmaxf(p, q);
		if (done)
			f->triggered = false;
	}
	p = fmaxf(p, fminf(1.0f, f->ar_progress * f->ar_value * 1.5f));
	f->progress = p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
}

/* the "another source" back side, scaled to the filter size */
static gs_texture_t *render_back(struct fold3d *f, gs_texrender_t **tr_back)
{
	*tr_back = NULL;
	if (f->look.back != 1 || !f->back_ref)
		return NULL;
	obs_source_t *src = obs_weak_source_get_source(f->back_ref);
	if (!src)
		return NULL;
	gs_texture_t *tex = NULL;
	const uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	obs_source_t *parent = obs_filter_get_parent(f->context);
	if (w && h && src != parent && (*tr_back = vfx_scratch_get(GS_RGBA, GS_ZS_NONE, f->cx, f->cy)) != NULL) {
		gs_texrender_t *tr = *tr_back;
		gs_texrender_reset(tr);
		if (gs_texrender_begin(tr, f->cx, f->cy)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			obs_source_video_render(src);
			gs_blend_state_pop();
			gs_texrender_end(tr);
			tex = gs_texrender_get_texture(tr);
		}
	}
	obs_source_release(src);
	return tex;
}

static void fold_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct fold3d *f = data;
	if (!f->cx || !f->cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	vfx3d_debug_begin(&f->dbg);
	gs_texrender_t *tr_in = NULL, *tr_back = NULL;
	gs_texture_t *tex = vfx_render_input_scratch(f->context, &tr_in, f->cx, f->cy, 0);
	gs_texture_t *back = tex ? render_back(f, &tr_back) : NULL;
	gs_texture_t *out = tex ? fold_draw(&f->gfx, &f->look, tex, back, false, f->progress, f->t, f->cx, f->cy)
				: NULL;
	if (out)
		vfx_draw_texture(out, f->cx, f->cy);
	vfx3d_debug_end(&f->dbg, f->context, out, f->cx, f->cy);
	if (tex)
		vfx_scratch_put(tr_in);
	vfx_scratch_put(tr_back);
}

static void fold_hide(void *data)
{
	struct fold3d *f = data;
	obs_enter_graphics();
	vfx_texrender_release(&f->gfx.tr_out, GS_Z24_S8);
	obs_leave_graphics();
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	vfx3d_apply_preset_if_changed(s, fold_presets);
	return mode_modified(props, p, s);
}

static bool play_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int m = (int)obs_data_get_int(s, "play");
	obs_property_set_visible(obs_properties_get(props, "manual"), m == FP_MANUAL);
	obs_property_set_visible(obs_properties_get(props, "duration"), m != FP_MANUAL);
	obs_property_set_visible(obs_properties_get(props, "hold"), m != FP_MANUAL);
	return true;
}

static void fold_audio_props(obs_properties_t *g)
{
	vfx3d_slider(g, "ar_trigger", "Fold.ArTrigger", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(g, "ar_progress", "Fold.ArProgress", 0.0, 100.0, 1.0, "%");
}

static obs_properties_t *fold_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = vfx3d_add_presets(props, fold_presets);
	obs_property_set_modified_callback(p, preset_modified);

	p = obs_properties_add_list(props, "play", obs_module_text("Fold.Play"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Fold.Play.PingPong"), FP_PINGPONG);
	obs_property_list_add_int(p, obs_module_text("Fold.Play.Loop"), FP_LOOP);
	obs_property_list_add_int(p, obs_module_text("Fold.Play.Trigger"), FP_TRIGGER);
	obs_property_list_add_int(p, obs_module_text("Fold.Play.Manual"), FP_MANUAL);
	obs_property_set_modified_callback(p, play_modified);
	vfx3d_slider(props, "duration", "Fold.Duration", 0.1, 10.0, 0.05, " s");
	vfx3d_slider(props, "hold", "Fold.Hold", 0.0, 10.0, 0.05, " s");
	vfx3d_slider(props, "manual", "Fold.Manual", 0.0, 100.0, 0.5, "%");
	vfx3d_slider(props, "anim_speed", "V3D.AnimSpeed", 0.0, 400.0, 1.0, "%");

	add_look_props(props, false);
	vfx_audio_add_properties(props, fold_audio_props);
	return props;
}

static void fold_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "preset", 0);
	obs_data_set_default_int(s, "preset_last", 0);
	obs_data_set_default_int(s, "play", FP_PINGPONG);
	obs_data_set_default_double(s, "duration", 1.6);
	obs_data_set_default_double(s, "hold", 1.2);
	obs_data_set_default_double(s, "manual", 0.0);
	obs_data_set_default_double(s, "anim_speed", 100.0);
	look_defaults(s);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_trigger", 100.0);
	obs_data_set_default_double(s, "ar_progress", 0.0);
}

struct obs_source_info myobs_fold3d_filter = {
	.id = "myobs_fold3d_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = fold_name,
	.create = fold_create,
	.destroy = fold_destroy,
	.update = fold_update,
	.video_tick = fold_tick,
	.video_render = fold_render,
	.hide = fold_hide,
	.get_properties = fold_properties,
	.get_defaults = fold_defaults,
};

/* ---- transition ------------------------------------------------------------------------ */

struct fold_tr {
	obs_source_t *source;
	struct fold_gfx gfx;
	struct fold_look look;
	struct vfx3d_debug dbg;
	bool reverse;
	float t;
};

static const char *fold_tr_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Fold3DTransition");
}

static void fold_tr_update(void *data, obs_data_t *s)
{
	struct fold_tr *f = data;
	read_look(&f->look, s);
	f->reverse = obs_data_get_bool(s, "reverse");
}

static void fold_tr_destroy(void *data)
{
	struct fold_tr *f = data;
	obs_enter_graphics();
	gfx_free(&f->gfx);
	vfx3d_debug_free(&f->dbg);
	obs_leave_graphics();
	bfree(f);
}

static void *fold_tr_create(obs_data_t *settings, obs_source_t *source)
{
	struct fold_tr *f = bzalloc(sizeof(*f));
	f->source = source;
	vfx3d_debug_init(&f->dbg);
	obs_enter_graphics();
	const bool ok = gfx_init(&f->gfx);
	obs_leave_graphics();
	if (!ok) {
		fold_tr_destroy(f);
		return NULL;
	}
	fold_tr_update(f, settings);
	return f;
}

static void fold_tr_callback(void *data, gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx, uint32_t cy)
{
	struct fold_tr *f = data;
	struct fold_look l = f->look;
	/* tiles show the new scene on their back, the others reveal it behind the pieces */
	const bool tiles = l.mode == FM_FLIP || l.mode == FM_BLINDS || l.mode == FM_CUBES;
	l.back = 1;
	/* test hook clock: transition progress 0..1 maps to 0..10 s for MYOBS_VFX3D_TIMES */
	f->dbg.t = t * 10.0f;
	vfx3d_debug_begin(&f->dbg);
	gs_texture_t *out;
	if (f->reverse && !tiles) {
		/* pieces fly in and assemble the new scene over the old one */
		out = fold_draw(&f->gfx, &l, b, a, true, 1.0f - t, t, cx, cy);
	} else {
		out = fold_draw(&f->gfx, &l, a, b, !tiles, t, t, cx, cy);
	}
	if (out) {
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		vfx_draw_texture(out, cx, cy);
	}
	vfx3d_debug_end(&f->dbg, f->source, out, cx, cy);
}

static void fold_tr_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct fold_tr *f = data;
	obs_transition_video_render(f->source, fold_tr_callback);
}

static float mix_a(void *data, float t)
{
	UNUSED_PARAMETER(data);
	return 1.0f - t;
}

static float mix_b(void *data, float t)
{
	UNUSED_PARAMETER(data);
	return t;
}

static bool fold_tr_audio(void *data, uint64_t *ts_out, struct obs_source_audio_mix *audio, uint32_t mixers,
			  size_t channels, size_t sample_rate)
{
	struct fold_tr *f = data;
	return obs_transition_audio_render(f->source, ts_out, audio, mixers, channels, sample_rate, mix_a, mix_b);
}

static obs_properties_t *fold_tr_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	add_look_props(props, true);
	obs_properties_add_bool(props, "reverse", obs_module_text("Fold.Reverse"));
	return props;
}

static void fold_tr_defaults(obs_data_t *s)
{
	look_defaults(s);
	obs_data_set_default_double(s, "spread", 40.0);
	obs_data_set_default_double(s, "fade", 60.0);
	obs_data_set_default_bool(s, "reverse", false);
}

static enum gs_color_space fold_tr_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);
	struct fold_tr *f = data;
	return obs_transition_video_get_color_space(f->source);
}

struct obs_source_info myobs_fold3d_transition = {
	.id = "myobs_fold3d_transition",
	.type = OBS_SOURCE_TYPE_TRANSITION,
	.get_name = fold_tr_name,
	.create = fold_tr_create,
	.destroy = fold_tr_destroy,
	.update = fold_tr_update,
	.video_render = fold_tr_render,
	.audio_render = fold_tr_audio,
	.get_properties = fold_tr_properties,
	.get_defaults = fold_tr_defaults,
	.video_get_color_space = fold_tr_color_space,
};
