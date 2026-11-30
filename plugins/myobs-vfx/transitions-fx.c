/*
 * myobs Page Curl and Shatter transitions.
 *
 * Page curl: scene A curls away like a page being turned (pagecurl.effect).
 * Shatter: scene A cracks into glass shards that fly off in 3D, revealing B.
 */

#include "vfx-common.h"

/* ========================================================================= */
/* shared */

static void draw_full(gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), tex);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(tex, 0, cx, cy);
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

/* ========================================================================= */
/* page curl */

struct curl_transition {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_eparam_t *p_a, *p_b, *p_size, *p_dir, *p_pos, *p_radius, *p_back_color, *p_back_amount, *p_shadow;

	int direction;
	int easing;
	float radius; /* fraction of the smaller side */
	float back_amount;
	float shadow;
	struct vec4 back_color;
};

static const char *curl_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("PageCurlTransition");
}

static void curl_update(void *data, obs_data_t *s)
{
	struct curl_transition *c = data;
	c->direction = (int)obs_data_get_int(s, "direction");
	c->easing = (int)obs_data_get_int(s, "easing");
	c->radius = (float)obs_data_get_double(s, "radius") / 100.0f;
	c->back_amount = (float)obs_data_get_double(s, "back_amount") / 100.0f;
	c->shadow = (float)obs_data_get_double(s, "shadow") / 100.0f;
	vfx_color_from_int(&c->back_color, obs_data_get_int(s, "back_color"));
}

static void curl_destroy(void *data)
{
	struct curl_transition *c = data;
	obs_enter_graphics();
	gs_effect_destroy(c->effect);
	obs_leave_graphics();
	bfree(c);
}

static void *curl_create(obs_data_t *settings, obs_source_t *source)
{
	struct curl_transition *c = bzalloc(sizeof(*c));
	c->source = source;
	obs_enter_graphics();
	c->effect = vfx_load_effect("pagecurl.effect");
	if (c->effect) {
		c->p_a = gs_effect_get_param_by_name(c->effect, "tex_a");
		c->p_b = gs_effect_get_param_by_name(c->effect, "tex_b");
		c->p_size = gs_effect_get_param_by_name(c->effect, "size");
		c->p_dir = gs_effect_get_param_by_name(c->effect, "curl_dir");
		c->p_pos = gs_effect_get_param_by_name(c->effect, "curl_pos");
		c->p_radius = gs_effect_get_param_by_name(c->effect, "radius");
		c->p_back_color = gs_effect_get_param_by_name(c->effect, "back_color");
		c->p_back_amount = gs_effect_get_param_by_name(c->effect, "back_amount");
		c->p_shadow = gs_effect_get_param_by_name(c->effect, "shadow");
	}
	obs_leave_graphics();
	if (!c->effect) {
		curl_destroy(c);
		return NULL;
	}
	curl_update(c, settings);
	return c;
}

static void curl_callback(void *data, gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx, uint32_t cy)
{
	struct curl_transition *c = data;
	const float w = (float)cx, h = (float)cy;

	/* direction the curled corner/edge points to (the page lifts from that side) */
	static const float dirs[][2] = {{1, 1}, {-1, 1}, {1, -1}, {-1, -1}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}};
	int di = c->direction;
	if (di < 0 || di >= (int)(sizeof(dirs) / sizeof(dirs[0])))
		di = 0;
	struct vec2 n;
	vec2_set(&n, dirs[di][0], dirs[di][1]);
	vec2_norm(&n, &n);

	/* range of dot(p, n) over the page corners */
	const float corners[4] = {0.0f, n.x * w, n.y * h, n.x * w + n.y * h};
	float mind = corners[0], maxd = corners[0];
	for (int i = 1; i < 4; i++) {
		mind = fminf(mind, corners[i]);
		maxd = fmaxf(maxd, corners[i]);
	}

	const float r = fmaxf(c->radius * fminf(w, h), 2.0f);
	const float start = maxd + 1.0f;
	const float end = mind - r * (float)M_PI * 0.5f - 2.0f;
	const float e = vfx_ease(c->easing, t);
	const float pos = start + (end - start) * e;

	struct vec2 size;
	vec2_set(&size, w, h);
	gs_effect_set_texture(c->p_a, a);
	gs_effect_set_texture(c->p_b, b);
	gs_effect_set_vec2(c->p_size, &size);
	gs_effect_set_vec2(c->p_dir, &n);
	gs_effect_set_float(c->p_pos, pos);
	gs_effect_set_float(c->p_radius, r);
	gs_effect_set_vec4(c->p_back_color, &c->back_color);
	gs_effect_set_float(c->p_back_amount, c->back_amount);
	gs_effect_set_float(c->p_shadow, c->shadow);

	while (gs_effect_loop(c->effect, "Draw"))
		gs_draw_sprite(a, 0, cx, cy);
}

static void curl_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct curl_transition *c = data;
	obs_transition_video_render(c->source, curl_callback);
}

static bool curl_audio_render(void *data, uint64_t *ts_out, struct obs_source_audio_mix *audio, uint32_t mixers,
			      size_t channels, size_t sample_rate)
{
	struct curl_transition *c = data;
	return obs_transition_audio_render(c->source, ts_out, audio, mixers, channels, sample_rate, mix_a, mix_b);
}

static enum gs_color_space curl_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);
	struct curl_transition *c = data;
	return obs_transition_video_get_color_space(c->source);
}

static obs_properties_t *curl_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = obs_properties_add_list(props, "direction", obs_module_text("Curl.From"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Curl.BottomRight"), 0);
	obs_property_list_add_int(p, obs_module_text("Curl.BottomLeft"), 1);
	obs_property_list_add_int(p, obs_module_text("Curl.TopRight"), 2);
	obs_property_list_add_int(p, obs_module_text("Curl.TopLeft"), 3);
	obs_property_list_add_int(p, obs_module_text("Direction.Right"), 4);
	obs_property_list_add_int(p, obs_module_text("Direction.Left"), 5);
	obs_property_list_add_int(p, obs_module_text("Direction.Down"), 6);
	obs_property_list_add_int(p, obs_module_text("Direction.Up"), 7);

	vfx_add_easing_list(props, "easing");
	p = obs_properties_add_float_slider(props, "radius", obs_module_text("Curl.Radius"), 2.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_color(props, "back_color", obs_module_text("Curl.BackColor"));
	p = obs_properties_add_float_slider(props, "back_amount", obs_module_text("Curl.BackAmount"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "shadow", obs_module_text("Curl.Shadow"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	return props;
}

static void curl_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "direction", 0);
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_SINE);
	obs_data_set_default_double(s, "radius", 12.0);
	obs_data_set_default_int(s, "back_color", 0xFFF0F0F0);
	obs_data_set_default_double(s, "back_amount", 75.0);
	obs_data_set_default_double(s, "shadow", 60.0);
}

struct obs_source_info myobs_pagecurl_transition = {
	.id = "myobs_pagecurl_transition",
	.type = OBS_SOURCE_TYPE_TRANSITION,
	.get_name = curl_name,
	.create = curl_create,
	.destroy = curl_destroy,
	.update = curl_update,
	.video_render = curl_video_render,
	.audio_render = curl_audio_render,
	.get_properties = curl_properties,
	.get_defaults = curl_defaults,
	.video_get_color_space = curl_color_space,
};

/* ========================================================================= */
/* shatter */

struct shard {
	struct vec2 v[3];   /* vertices, pixels */
	struct vec2 c;      /* centroid */
	float rnd[5];
	float z;            /* camera space depth this frame, for sorting */
};

struct shatter_transition {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_eparam_t *p_image;
	gs_texrender_t *tr;
	gs_vertbuffer_t *vb;
	size_t vb_cap;

	struct shard *shards;
	size_t num_shards;
	uint32_t built_cx, built_cy;
	int built_pieces;
	uint32_t built_seed;
	size_t *order;

	int pieces;
	float impact_x, impact_y;
	bool random_impact;
	float force;
	float gravity;
	float spin;
	float fov;
	float zoom_in;
	uint32_t seed;
	struct vec2 impact; /* 0..1 */
};

static const char *shatter_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("ShatterTransition");
}

static void shatter_update(void *data, obs_data_t *s)
{
	struct shatter_transition *st = data;
	st->pieces = (int)obs_data_get_int(s, "pieces");
	st->impact_x = (float)obs_data_get_double(s, "impact_x") / 100.0f;
	st->impact_y = (float)obs_data_get_double(s, "impact_y") / 100.0f;
	st->random_impact = obs_data_get_bool(s, "random_impact");
	st->force = (float)obs_data_get_double(s, "force") / 100.0f;
	st->gravity = (float)obs_data_get_double(s, "gravity") / 100.0f;
	st->spin = (float)obs_data_get_double(s, "spin") / 100.0f;
	st->fov = (float)obs_data_get_double(s, "fov");
	st->zoom_in = obs_data_get_bool(s, "zoom_in") ? 1.0f : 0.0f;
	vec2_set(&st->impact, st->impact_x, st->impact_y);
}

static void shatter_destroy(void *data)
{
	struct shatter_transition *st = data;
	obs_enter_graphics();
	gs_effect_destroy(st->effect);
	gs_texrender_destroy(st->tr);
	gs_vertexbuffer_destroy(st->vb);
	obs_leave_graphics();
	bfree(st->shards);
	bfree(st->order);
	bfree(st);
}

static void *shatter_create(obs_data_t *settings, obs_source_t *source)
{
	struct shatter_transition *st = bzalloc(sizeof(*st));
	st->source = source;
	st->seed = 1234;
	obs_enter_graphics();
	st->effect = vfx_load_effect("shatter.effect");
	st->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (st->effect)
		st->p_image = gs_effect_get_param_by_name(st->effect, "image");
	obs_leave_graphics();
	if (!st->effect) {
		shatter_destroy(st);
		return NULL;
	}
	shatter_update(st, settings);
	return st;
}

static uint32_t hash_u32(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352dU;
	x ^= x >> 15;
	x *= 0x846ca68bU;
	x ^= x >> 16;
	return x;
}

static float rnd01(uint32_t *state)
{
	*state = hash_u32(*state + 0x9e3779b9U);
	return (float)(*state & 0xFFFFFF) / (float)0x1000000;
}

static void shatter_start(void *data)
{
	struct shatter_transition *st = data;
	st->seed = hash_u32(st->seed + (uint32_t)os_gettime_ns());
	if (st->random_impact) {
		uint32_t r = st->seed;
		vec2_set(&st->impact, 0.25f + rnd01(&r) * 0.5f, 0.25f + rnd01(&r) * 0.5f);
	} else {
		vec2_set(&st->impact, st->impact_x, st->impact_y);
	}
}

static void build_shards(struct shatter_transition *st, uint32_t cx, uint32_t cy)
{
	const int cols = st->pieces < 2 ? 2 : st->pieces;
	int rows = (int)((float)cols * (float)cy / (float)cx + 0.5f);
	if (rows < 2)
		rows = 2;
	const float cw = (float)cx / (float)cols, ch = (float)cy / (float)rows;

	/* jittered vertex grid */
	struct vec2 *grid = bmalloc(sizeof(struct vec2) * (cols + 1) * (rows + 1));
	uint32_t r = st->seed;
	for (int y = 0; y <= rows; y++) {
		for (int x = 0; x <= cols; x++) {
			float jx = (x > 0 && x < cols) ? (rnd01(&r) - 0.5f) * 0.8f * cw : 0.0f;
			float jy = (y > 0 && y < rows) ? (rnd01(&r) - 0.5f) * 0.8f * ch : 0.0f;
			vec2_set(&grid[y * (cols + 1) + x], (float)x * cw + jx, (float)y * ch + jy);
		}
	}

	st->num_shards = (size_t)cols * rows * 2;
	st->shards = brealloc(st->shards, sizeof(struct shard) * st->num_shards);
	st->order = brealloc(st->order, sizeof(size_t) * st->num_shards);
	size_t n = 0;
	for (int y = 0; y < rows; y++) {
		for (int x = 0; x < cols; x++) {
			struct vec2 p00 = grid[y * (cols + 1) + x], p10 = grid[y * (cols + 1) + x + 1];
			struct vec2 p01 = grid[(y + 1) * (cols + 1) + x], p11 = grid[(y + 1) * (cols + 1) + x + 1];
			struct vec2 tri[2][3];
			if (rnd01(&r) < 0.5f) {
				tri[0][0] = p00, tri[0][1] = p10, tri[0][2] = p11;
				tri[1][0] = p00, tri[1][1] = p11, tri[1][2] = p01;
			} else {
				tri[0][0] = p00, tri[0][1] = p10, tri[0][2] = p01;
				tri[1][0] = p10, tri[1][1] = p11, tri[1][2] = p01;
			}
			for (int k = 0; k < 2; k++) {
				struct shard *s = &st->shards[n++];
				for (int j = 0; j < 3; j++)
					s->v[j] = tri[k][j];
				s->c.x = (s->v[0].x + s->v[1].x + s->v[2].x) / 3.0f;
				s->c.y = (s->v[0].y + s->v[1].y + s->v[2].y) / 3.0f;
				for (int j = 0; j < 5; j++)
					s->rnd[j] = rnd01(&r);
			}
		}
	}
	bfree(grid);

	st->built_cx = cx;
	st->built_cy = cy;
	st->built_pieces = st->pieces;
	st->built_seed = st->seed;

	const size_t need = st->num_shards * 3;
	if (need > st->vb_cap) {
		gs_vertexbuffer_destroy(st->vb);
		struct gs_vb_data *vbd = gs_vbdata_create();
		vbd->num = need;
		vbd->points = bzalloc(sizeof(struct vec3) * need);
		vbd->colors = bzalloc(sizeof(uint32_t) * need);
		vbd->num_tex = 1;
		vbd->tvarray = bzalloc(sizeof(struct gs_tvertarray));
		vbd->tvarray[0].width = 2;
		vbd->tvarray[0].array = bzalloc(sizeof(struct vec2) * need);
		st->vb = gs_vertexbuffer_create(vbd, GS_DYNAMIC);
		st->vb_cap = st->vb ? need : 0;
	}
}

static void rotate_axis(struct vec3 *v, const struct vec3 *axis, float angle)
{
	/* Rodrigues */
	const float c = cosf(angle), s = sinf(angle);
	struct vec3 cr, out;
	vec3_cross(&cr, axis, v);
	const float d = vec3_dot(axis, v) * (1.0f - c);
	out.x = v->x * c + cr.x * s + axis->x * d;
	out.y = v->y * c + cr.y * s + axis->y * d;
	out.z = v->z * c + cr.z * s + axis->z * d;
	*v = out;
}

static struct shatter_transition *sort_ctx;

static int cmp_depth(const void *a, const void *b)
{
	const float za = sort_ctx->shards[*(const size_t *)a].z;
	const float zb = sort_ctx->shards[*(const size_t *)b].z;
	return za < zb ? 1 : (za > zb ? -1 : 0);
}

static inline float smoothstepf(float a, float b, float x)
{
	float t = vfx_clamp01((x - a) / (b - a));
	return t * t * (3.0f - 2.0f * t);
}

static void shatter_callback(void *data, gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx, uint32_t cy)
{
	struct shatter_transition *st = data;
	if (!cx || !cy)
		return;
	if (!st->shards || st->built_cx != cx || st->built_cy != cy || st->built_pieces != st->pieces ||
	    st->built_seed != st->seed)
		build_shards(st, cx, cy);
	if (!st->vb)
		return;

	const float w = (float)cx, h = (float)cy;
	const float diag = sqrtf(w * w + h * h);
	struct vec2 impact;
	vec2_set(&impact, st->impact.x * w, st->impact.y * h);

	const float crack_end = 0.12f, spread = 0.3f;
	const float crack = smoothstepf(0.0f, crack_end, t);

	gs_texrender_reset(st->tr);
	if (!gs_texrender_begin(st->tr, cx, cy))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);

	/* scene B underneath, settling from a slight zoom */
	gs_ortho(0.0f, w, 0.0f, h, -100.0f, 100.0f);
	{
		const float z = 1.0f + 0.08f * st->zoom_in * (1.0f - vfx_ease(VFX_EASE_OUT_CUBIC, t));
		gs_matrix_push();
		gs_matrix_translate3f(w * 0.5f, h * 0.5f, 0.0f);
		gs_matrix_scale3f(z, z, 1.0f);
		gs_matrix_translate3f(-w * 0.5f, -h * 0.5f, 0.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		draw_full(b, cx, cy);
		gs_blend_state_pop();
		gs_matrix_pop();
	}

	const float d = vfx_perspective_begin(cx, cy, st->fov);

	struct gs_vb_data *vbd = gs_vertexbuffer_get_data(st->vb);
	struct vec3 *pts = vbd->points;
	uint32_t *cols = vbd->colors;
	struct vec2 *uvs = vbd->tvarray[0].array;

	/* place every shard */
	struct vec3 world[3];
	for (size_t i = 0; i < st->num_shards; i++) {
		struct shard *s = &st->shards[i];
		struct vec2 dir;
		vec2_sub(&dir, &s->c, &impact);
		float dist = vec2_len(&dir);
		if (dist < 1.0f)
			vec2_set(&dir, s->rnd[0] - 0.5f, s->rnd[1] - 0.5f);
		vec2_norm(&dir, &dir);
		const float nd = vfx_clamp01(dist / diag);

		const float lt = vfx_clamp01((t - crack_end - nd * spread) / (1.0f - crack_end - spread));
		const float push = crack * (2.0f + 6.0f * (1.0f - nd));

		const float speed = st->force * diag * (0.35f + 0.6f * s->rnd[0]) * (1.2f - nd * 0.6f);
		struct vec3 off;
		off.x = dir.x * (push + speed * lt);
		off.y = dir.y * (push + speed * lt) + st->gravity * h * 1.6f * lt * lt;
		off.z = (s->rnd[1] - 0.3f) * d * 1.4f * st->force * lt;
		if (off.z < -d * 0.7f)
			off.z = -d * 0.7f;

		struct vec3 axis;
		vec3_set(&axis, s->rnd[2] - 0.5f, s->rnd[3] - 0.5f, (s->rnd[4] - 0.5f) * 0.6f);
		vec3_norm(&axis, &axis);
		const float ang = st->spin * lt * (2.0f + 6.0f * s->rnd[4]) * (s->rnd[0] < 0.5f ? -1.0f : 1.0f) +
				  crack * 0.03f * (s->rnd[3] - 0.5f);

		for (int j = 0; j < 3; j++) {
			vec3_set(&world[j], s->v[j].x - s->c.x, s->v[j].y - s->c.y, 0.0f);
			rotate_axis(&world[j], &axis, ang);
			world[j].x += s->c.x + off.x - w * 0.5f;
			world[j].y += s->c.y + off.y - h * 0.5f;
			world[j].z += d + off.z;
		}
		struct vec3 nrm;
		vec3_set(&nrm, 0.0f, 0.0f, 1.0f);
		rotate_axis(&nrm, &axis, ang);
		float shade = 0.55f + 0.45f * fabsf(nrm.z);
		/* glints when a shard turns towards the light */
		shade += 0.35f * powf(vfx_clamp01(nrm.x * 0.6f - nrm.y * 0.6f), 8.0f);
		shade = fminf(shade, 1.0f);
		const float op = 1.0f - smoothstepf(0.55f, 1.0f, lt);

		s->z = off.z;
		const uint8_t sh8 = (uint8_t)(shade * 255.0f);
		const uint8_t op8 = (uint8_t)(op * 255.0f);
		const uint32_t col = ((uint32_t)op8 << 24) | ((uint32_t)sh8 << 16) | ((uint32_t)sh8 << 8) | sh8;
		for (int j = 0; j < 3; j++) {
			pts[i * 3 + j] = world[j];
			cols[i * 3 + j] = col;
			vec2_set(&uvs[i * 3 + j], s->v[j].x / w, s->v[j].y / h);
		}
	}

	/* far shards first (no depth buffer): reorder the triangles by depth */
	for (size_t i = 0; i < st->num_shards; i++)
		st->order[i] = i;
	sort_ctx = st;
	qsort(st->order, st->num_shards, sizeof(size_t), cmp_depth);
	sort_ctx = NULL;

	/* apply the order in place using a temporary copy */
	const size_t nv = st->num_shards * 3;
	struct vec3 *tp = bmalloc(sizeof(struct vec3) * nv);
	uint32_t *tc = bmalloc(sizeof(uint32_t) * nv);
	struct vec2 *tu = bmalloc(sizeof(struct vec2) * nv);
	memcpy(tp, pts, sizeof(struct vec3) * nv);
	memcpy(tc, cols, sizeof(uint32_t) * nv);
	memcpy(tu, uvs, sizeof(struct vec2) * nv);
	for (size_t i = 0; i < st->num_shards; i++) {
		const size_t src = st->order[i];
		for (int j = 0; j < 3; j++) {
			pts[i * 3 + j] = tp[src * 3 + j];
			cols[i * 3 + j] = tc[src * 3 + j];
			uvs[i * 3 + j] = tu[src * 3 + j];
		}
	}
	bfree(tp);
	bfree(tc);
	bfree(tu);
	/* unused tail (if the buffer is larger than needed) collapses to nothing */
	for (size_t i = nv; i < st->vb_cap; i++)
		vec3_zero(&pts[i]);

	gs_vertexbuffer_flush(st->vb);

	const enum gs_cull_mode cull = gs_get_cull_mode();
	gs_set_cull_mode(GS_NEITHER);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	/* the D3D11 device negates view Z; flip back like vfx_draw_sprite_3d */
	gs_matrix_scale3f(1.0f, 1.0f, -1.0f);

	gs_effect_set_texture(st->p_image, a);
	gs_load_vertexbuffer(st->vb);
	gs_load_indexbuffer(NULL);
	while (gs_effect_loop(st->effect, "Draw"))
		gs_draw(GS_TRIS, 0, (uint32_t)nv);
	gs_load_vertexbuffer(NULL);

	gs_blend_state_pop();
	gs_set_cull_mode(cull);
	vfx_perspective_end();
	gs_texrender_end(st->tr);

	draw_full(gs_texrender_get_texture(st->tr), cx, cy);
}

static void shatter_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct shatter_transition *st = data;
	obs_transition_video_render(st->source, shatter_callback);
}

static bool shatter_audio_render(void *data, uint64_t *ts_out, struct obs_source_audio_mix *audio, uint32_t mixers,
				 size_t channels, size_t sample_rate)
{
	struct shatter_transition *st = data;
	return obs_transition_audio_render(st->source, ts_out, audio, mixers, channels, sample_rate, mix_a, mix_b);
}

static enum gs_color_space shatter_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);
	struct shatter_transition *st = data;
	return obs_transition_video_get_color_space(st->source);
}

static obs_properties_t *shatter_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	obs_properties_add_int_slider(props, "pieces", obs_module_text("Shatter.Pieces"), 3, 40, 1);
	p = obs_properties_add_float_slider(props, "impact_x", obs_module_text("Shatter.ImpactX"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "impact_y", obs_module_text("Shatter.ImpactY"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_bool(props, "random_impact", obs_module_text("Shatter.RandomImpact"));
	p = obs_properties_add_float_slider(props, "force", obs_module_text("Shatter.Force"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "gravity", obs_module_text("Shatter.Gravity"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "spin", obs_module_text("Shatter.Spin"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "fov", obs_module_text("T3D.Fov"), 10.0, 120.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	obs_properties_add_bool(props, "zoom_in", obs_module_text("Shatter.ZoomIn"));
	return props;
}

static void shatter_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "pieces", 12);
	obs_data_set_default_double(s, "impact_x", 50.0);
	obs_data_set_default_double(s, "impact_y", 50.0);
	obs_data_set_default_bool(s, "random_impact", false);
	obs_data_set_default_double(s, "force", 100.0);
	obs_data_set_default_double(s, "gravity", 100.0);
	obs_data_set_default_double(s, "spin", 100.0);
	obs_data_set_default_double(s, "fov", 50.0);
	obs_data_set_default_bool(s, "zoom_in", true);
}

struct obs_source_info myobs_shatter_transition = {
	.id = "myobs_shatter_transition",
	.type = OBS_SOURCE_TYPE_TRANSITION,
	.get_name = shatter_name,
	.create = shatter_create,
	.destroy = shatter_destroy,
	.update = shatter_update,
	.video_render = shatter_video_render,
	.audio_render = shatter_audio_render,
	.get_properties = shatter_properties,
	.get_defaults = shatter_defaults,
	.video_get_color_space = shatter_color_space,
	.transition_start = shatter_start,
};
