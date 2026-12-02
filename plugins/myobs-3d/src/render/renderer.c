#include "renderer.h"
#include "../scene/modifiers.h"
#include <obs-module.h>
#include <util/darray.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/bmem.h>

/* CCW front faces (glTF). Verified in a render: GS_BACK removes the back faces with our projection. */
#define M3D_CULL_BACKFACES GS_BACK

#define MAX_LIGHTS 8
#define MAX_SHADOWS 2

/* ---- effect ---- */

static gs_effect_t *g_effect;
static bool g_effect_failed;
static struct m3d_fx g_fx;

gs_effect_t *m3d_render_effect(void)
{
	if (g_effect || g_effect_failed)
		return g_effect;
	char *path = obs_module_file("m3d.effect");
	char *errors = NULL;
	g_effect = path ? gs_effect_create_from_file(path, &errors) : NULL;
	if (!g_effect) {
		blog(LOG_ERROR, "[myobs-3d] could not compile m3d.effect: %s", errors ? errors : "(file not found)");
		g_effect_failed = true;
	}
	bfree(errors);
	bfree(path);
	if (g_effect) {
		struct m3d_fx *f = &g_fx;
		gs_effect_t *e = g_effect;
		f->e = e;
#define P(n) f->n = gs_effect_get_param_by_name(e, #n)
		f->world = gs_effect_get_param_by_name(e, "m3d_world");
		f->nrm = gs_effect_get_param_by_name(e, "m3d_nrm");
		f->vp = gs_effect_get_param_by_name(e, "m3d_vp");
		P(cam_pos);
		P(base_color);
		P(base_tex);
		P(nrm_tex);
		P(mat_par);
		P(mat_par2);
		P(emissive);
		P(mat_par3);
		f->em_tex = gs_effect_get_param_by_name(e, "em_tex");
		f->mr_tex = gs_effect_get_param_by_name(e, "mr_tex");
		P(uv_par);
		P(l_pos);
		P(l_dir);
		P(l_col);
		P(l_par);
		P(light_count);
		P(ambient);
		P(fog_col);
		P(fog_par);
		P(sh_tex0);
		P(sh_tex1);
		P(sh_vp0);
		P(sh_vp1);
		P(sh_par0);
		P(sh_par1);
		P(image);
		P(bg_top);
		P(bg_bottom);
		P(texel);
		P(line_color);
		P(depth_tex);
		P(noise_tex);
		P(fx_inv);
		P(fx_fwd);
		P(fx_cr);
		P(fx_cu);
		P(fx_p0);
		P(fx_p1);
		P(fx_p2);
		P(fx_p3);
		P(fx_c0);
		P(fx_c1);
#undef P
	}
	return g_effect;
}

struct m3d_fx *m3d_fx(void)
{
	return m3d_render_effect() ? &g_fx : NULL;
}

/* ---- node runtime ---- */

struct node_rt {
	/* mesh */
	m3d_asset *asset;
	int prim, seg;
	char *path;
	/* layer */
	char *src_name;
	obs_weak_source_t *weak;
	gs_texrender_t *tr;
	uint32_t cx, cy;
	uint64_t frame_ts;
	gs_vertbuffer_t *curve_vb;
	gs_indexbuffer_t *curve_ib;
	uint32_t curve_indices;
	float curve_val;
	/* modifier stack result per mode (0 render, 1 viewport), geometry only */
	m3d_asset *ev[2];
	uint64_t ev_key[2];
};

static pthread_mutex_t garbage_mutex = PTHREAD_MUTEX_INITIALIZER;
static DARRAY(struct node_rt *) garbage;

static void rt_destroy(struct node_rt *rt)
{
	m3d_asset_release(rt->asset);
	m3d_asset_release(rt->ev[0]);
	m3d_asset_release(rt->ev[1]);
	bfree(rt->path);
	bfree(rt->src_name);
	obs_weak_source_release(rt->weak);
	gs_texrender_destroy(rt->tr);
	gs_vertexbuffer_destroy(rt->curve_vb);
	gs_indexbuffer_destroy(rt->curve_ib);
	bfree(rt);
}

void m3d_render_node_rt_free(struct m3d_node *n)
{
	if (!n->rt)
		return;
	pthread_mutex_lock(&garbage_mutex);
	da_push_back(garbage, (struct node_rt **)&n->rt);
	pthread_mutex_unlock(&garbage_mutex);
	n->rt = NULL;
}

void m3d_render_collect_garbage(void)
{
	if (!garbage.num)
		return;
	pthread_mutex_lock(&garbage_mutex);
	for (size_t i = 0; i < garbage.num; i++)
		rt_destroy(garbage.array[i]);
	da_free(garbage);
	pthread_mutex_unlock(&garbage_mutex);
}

static struct node_rt *get_rt(struct m3d_node *n)
{
	if (!n->rt)
		n->rt = bzalloc(sizeof(struct node_rt));
	return n->rt;
}

m3d_asset *m3d_node_asset(struct m3d_node *n, bool async)
{
	if (n->kind != M3D_NODE_MESH)
		return NULL;
	struct node_rt *rt = get_rt(n);
	int prim = n->mesh.primitive;
	int seg = n->mesh.segments;
	if (prim == M3D_PRIM_CUBE || prim == M3D_PRIM_PLANE)
		seg = 1; /* segments do not matter: share one asset */
	const char *path = prim == M3D_PRIM_ASSET ? n->mesh.asset_path : NULL;
	bool same = rt->prim == prim && rt->seg == seg &&
		    ((!path && !rt->path) || (path && rt->path && strcmp(path, rt->path) == 0));
	if (same && rt->asset)
		return rt->asset;
	if (!same) {
		/* the old asset may still be in a draw list this frame: hand it to the garbage list */
		if (rt->asset) {
			struct node_rt *old = bzalloc(sizeof(*old));
			old->asset = rt->asset;
			pthread_mutex_lock(&garbage_mutex);
			da_push_back(garbage, &old);
			pthread_mutex_unlock(&garbage_mutex);
			rt->asset = NULL;
		}
		rt->prim = prim;
		rt->seg = seg;
		m3d_set_str(&rt->path, path);
	}
	if (prim == M3D_PRIM_ASSET) {
		if (!path)
			return NULL;
		rt->asset = async ? m3d_asset_cache_get_async(path) : m3d_asset_cache_get(path);
	} else {
		rt->asset = m3d_asset_cache_primitive(prim, seg);
	}
	return rt->asset;
}

static void drop_asset(m3d_asset *a)
{
	if (!a)
		return;
	/* may still be in a draw list this frame: free it with the garbage */
	struct node_rt *old = bzalloc(sizeof(*old));
	old->asset = a;
	pthread_mutex_lock(&garbage_mutex);
	da_push_back(garbage, &old);
	pthread_mutex_unlock(&garbage_mutex);
}

m3d_asset *m3d_node_geometry(m3d_scene *s, struct m3d_node *n, m3d_asset *base, bool viewport, bool *dynamic)
{
	if (dynamic)
		*dynamic = false;
	if (!base || n->kind != M3D_NODE_MESH || !m3d_modifiers_active(&n->mesh, viewport))
		return base;
	struct node_rt *rt = get_rt(n);
	int slot = viewport ? 1 : 0;
	bool dyn = m3d_modifiers_dynamic(&n->mesh, viewport);
	if (dynamic)
		*dynamic = dyn;
	double t = dyn ? m3d_modifiers_time() : 0.0;
	uint64_t key = m3d_modifiers_hash(s, n, base, viewport, t);
	if (rt->ev_key[slot] == key && rt->ev[slot])
		return rt->ev[slot];
	drop_asset(rt->ev[slot]);
	rt->ev[slot] = m3d_modifiers_evaluate(s, n, base, viewport, t, -1);
	rt->ev_key[slot] = key;
	return rt->ev[slot] ? rt->ev[slot] : base;
}

float m3d_layer_aspect(struct m3d_node *n)
{
	struct node_rt *rt = n->rt;
	if (rt && rt->cx && rt->cy)
		return (float)rt->cy / (float)rt->cx;
	return 9.0f / 16.0f;
}

void m3d_layer_matrix(struct m3d_node *n, const struct m3d_view *v, struct matrix4 *out)
{
	float w = n->layer.width > 0.001f ? n->layer.width : 0.001f;
	float h = w * m3d_layer_aspect(n);
	struct matrix4 s, base = n->world;
	if (n->layer.billboard && v) {
		/* keep position and scale, face the camera (camera axes) */
		float sx = m3d_vlen3(&base.x), sy = m3d_vlen3(&base.y), sz = m3d_vlen3(&base.z);
		struct matrix4 b;
		b.x = v->inv_view.x;
		b.y = v->inv_view.y;
		b.z = v->inv_view.z;
		vec4_mulf(&b.x, &b.x, sx);
		vec4_mulf(&b.y, &b.y, sy);
		vec4_mulf(&b.z, &b.z, sz);
		b.x.w = b.y.w = b.z.w = 0.0f;
		b.t = base.t;
		base = b;
	}
	matrix4_identity(&s);
	s.x.x = w;
	s.y.y = h;
	s.z.z = w;
	matrix4_mul(out, &s, &base);
}

/* ---- shared geometry ---- */

static gs_vertbuffer_t *g_quad_vb; /* layer quad: -0.5..0.5 on XY, normal +Z, uv top-left */
static gs_texture_t *g_dummy_shadow;
static gs_indexbuffer_t *g_quad_ib;

static gs_vertbuffer_t *make_vb(uint32_t n, const struct vec3 *pts, const struct vec3 *nrm, const struct vec2 *uv)
{
	struct gs_vb_data *vd = gs_vbdata_create();
	vd->num = n;
	vd->points = bmemdup(pts, sizeof(struct vec3) * n);
	vd->normals = bmemdup(nrm, sizeof(struct vec3) * n);
	vd->num_tex = 2;
	vd->tvarray = bzalloc(sizeof(struct gs_tvertarray) * 2);
	vd->tvarray[0].width = 2;
	vd->tvarray[0].array = bmemdup(uv, sizeof(struct vec2) * n);
	vd->tvarray[1].width = 4;
	vd->tvarray[1].array = bzalloc(sizeof(struct vec4) * n);
	struct vec4 *tg = vd->tvarray[1].array;
	for (uint32_t i = 0; i < n; i++)
		vec4_set(&tg[i], 1, 0, 0, 1);
	return gs_vertexbuffer_create(vd, 0);
}

static void ensure_quad(void)
{
	if (g_quad_vb)
		return;
	struct vec3 p[4], nn[4];
	struct vec2 uv[4];
	vec3_set(&p[0], -0.5f, -0.5f, 0), vec2_set(&uv[0], 0, 1);
	vec3_set(&p[1], 0.5f, -0.5f, 0), vec2_set(&uv[1], 1, 1);
	vec3_set(&p[2], 0.5f, 0.5f, 0), vec2_set(&uv[2], 1, 0);
	vec3_set(&p[3], -0.5f, 0.5f, 0), vec2_set(&uv[3], 0, 0);
	for (int i = 0; i < 4; i++)
		vec3_set(&nn[i], 0, 0, 1);
	g_quad_vb = make_vb(4, p, nn, uv);
	uint32_t *idx = bmalloc(sizeof(uint32_t) * 6);
	uint32_t q[6] = {0, 1, 2, 0, 2, 3};
	memcpy(idx, q, sizeof(q));
	g_quad_ib = gs_indexbuffer_create(GS_UNSIGNED_LONG, idx, 6, 0);
}

/* curved layer: arc of `deg` degrees with arc length 1 (unit width), edges toward +Z (viewer) */
static void ensure_curve(struct node_rt *rt, float deg)
{
	if (rt->curve_vb && rt->curve_val == deg)
		return;
	gs_vertexbuffer_destroy(rt->curve_vb);
	gs_indexbuffer_destroy(rt->curve_ib);
	const int seg = 48;
	uint32_t n = (seg + 1) * 2;
	struct vec3 *p = bmalloc(sizeof(struct vec3) * n), *nn = bmalloc(sizeof(struct vec3) * n);
	struct vec2 *uv = bmalloc(sizeof(struct vec2) * n);
	float a = M3D_DEG2RAD(deg);
	float R = 1.0f / a;
	for (int i = 0; i <= seg; i++) {
		float u = (float)i / seg;
		float th = (u - 0.5f) * a;
		float x = R * sinf(th), z = R * (1.0f - cosf(th));
		struct vec3 nrm;
		vec3_set(&nrm, -sinf(th), 0, cosf(th));
		vec3_set(&p[i * 2], x, 0.5f, z), vec2_set(&uv[i * 2], u, 0);
		vec3_set(&p[i * 2 + 1], x, -0.5f, z), vec2_set(&uv[i * 2 + 1], u, 1);
		nn[i * 2] = nn[i * 2 + 1] = nrm;
	}
	rt->curve_vb = make_vb(n, p, nn, uv);
	uint32_t *idx = bmalloc(sizeof(uint32_t) * seg * 6);
	for (int i = 0; i < seg; i++) {
		uint32_t t0 = i * 2, b0 = t0 + 1, t1 = t0 + 2, b1 = t0 + 3;
		uint32_t *o = &idx[i * 6];
		o[0] = t0, o[1] = b0, o[2] = b1, o[3] = t0, o[4] = b1, o[5] = t1;
	}
	rt->curve_ib = gs_indexbuffer_create(GS_UNSIGNED_LONG, idx, seg * 6, 0);
	rt->curve_indices = seg * 6;
	rt->curve_val = deg;
	bfree(p);
	bfree(nn);
	bfree(uv);
}

/* ---- source rendering (layers / background) ---- */

static int g_render_depth; /* recursion guard (a layer showing a scene that shows this 3D scene) */

static obs_source_t *rt_source(struct node_rt *rt, const char *name)
{
	if (!name || !*name)
		return NULL;
	if (!rt->src_name || strcmp(rt->src_name, name) != 0) {
		obs_weak_source_release(rt->weak);
		rt->weak = NULL;
		m3d_set_str(&rt->src_name, name);
	}
	obs_source_t *src = rt->weak ? obs_weak_source_get_source(rt->weak) : NULL;
	if (!src) {
		obs_weak_source_release(rt->weak);
		rt->weak = NULL;
		src = obs_get_source_by_name(name);
		if (src)
			rt->weak = obs_source_get_weak_source(src);
	}
	return src;
}

/* renders the source into rt->tr once per video frame, returns its texture (premultiplied) */
static gs_texture_t *rt_source_texture(struct node_rt *rt, const char *name, obs_source_t *owner)
{
	obs_source_t *src = rt_source(rt, name);
	if (!src)
		return NULL;
	gs_texture_t *tex = NULL;
	uint32_t cx = obs_source_get_width(src), cy = obs_source_get_height(src);
	if (src == owner || !cx || !cy || g_render_depth > 1) {
		rt->cx = cx;
		rt->cy = cy;
		obs_source_release(src);
		return rt->tr ? gs_texrender_get_texture(rt->tr) : NULL;
	}
	uint64_t ts = obs_get_video_frame_time();
	if (rt->tr && rt->frame_ts == ts && rt->cx == cx && rt->cy == cy) {
		obs_source_release(src);
		return gs_texrender_get_texture(rt->tr);
	}
	if (!rt->tr)
		rt->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(rt->tr);
	if (gs_texrender_begin(rt->tr, cx, cy)) {
		struct vec4 clr;
		vec4_zero(&clr);
		gs_clear(GS_CLEAR_COLOR, &clr, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		g_render_depth++;
		obs_source_video_render(src);
		g_render_depth--;
		gs_blend_state_pop();
		gs_texrender_end(rt->tr);
		tex = gs_texrender_get_texture(rt->tr);
	}
	rt->cx = cx;
	rt->cy = cy;
	rt->frame_ts = ts;
	obs_source_release(src);
	return tex;
}

/* ---- renderer ---- */

struct rmat {
	struct vec4 color;
	gs_texture_t *tex, *ntex, *etex, *mrtex;
	float metallic, rough, cutoff, unlit, nscale, opacity;
	float shadow_cutoff; /* > 0: alpha tested (silhouette) shadow caster, 0: opaque fast path */
	float shadow_code;   /* 2 * k, k = round((1 - caster strength) * 15), added to the stored depth */
	struct vec3 emissive;
	bool blend, double_sided, premul, opaque_tex, layer_tech, receive, cast, shadow_only;
};

struct draw_item {
	struct matrix4 world;
	gs_vertbuffer_t *vb;
	gs_indexbuffer_t *ib;
	uint32_t first, count;
	struct rmat m;
	float depth; /* view distance, for sorting */
	m3d_id id;
};

struct light_item {
	int type;
	struct vec3 pos, dir, color;
	float range, cos_in, cos_out;
	bool shadow;
	float dist;
	int shadow_index;
	int pcf;       /* -1 = scene */
	int res;       /* 0 = scene */
	float bias;    /* multiplier */
	uint32_t size; /* resolved shadow map size */
	struct matrix4 vp;
};

struct m3d_renderer {
	gs_texrender_t *scene_tr; /* color + depth */
	gs_texrender_t *post_tr;  /* FXAA / downsample output */
	gs_texrender_t *shadow_tr[MAX_SHADOWS];
	uint32_t shadow_size[MAX_SHADOWS];
	DARRAY(struct draw_item) items;
	DARRAY(struct draw_item *) order;
	DARRAY(struct m3d_fx_item) fxitems; /* effect volumes / particle emitters this frame */
	gs_texrender_t *depth_tr;           /* view depth of the opaque scene (only with effects) */
	struct light_item lights[MAX_LIGHTS];
	int num_lights;
	struct m3d_environment env; /* copy (bg_source pointer not owned) */
	struct m3d_quality quality;
	struct node_rt bg_rt;     /* background source */
	char *bg_source;
	struct m3d_render_stats stats;
	bool dynamic; /* last frame had live / still-loading content */
	m3d_scene *mod_scene; /* this frame (collect only): modifier evaluation context */
	bool mod_viewport;    /* editor viewport: modifiers use their viewport settings */
	gs_timer_range_t *range[3];
	gs_timer_t *timer[3];
	bool pending[3];
	int slot;
};

m3d_renderer *m3d_renderer_create(void)
{
	m3d_renderer *r = bzalloc(sizeof(*r));
	return r;
}

void m3d_renderer_destroy(m3d_renderer *r)
{
	if (!r)
		return;
	gs_texrender_destroy(r->scene_tr);
	gs_texrender_destroy(r->post_tr);
	gs_texrender_destroy(r->depth_tr);
	da_free(r->fxitems);
	for (int i = 0; i < MAX_SHADOWS; i++)
		gs_texrender_destroy(r->shadow_tr[i]);
	for (int i = 0; i < 3; i++) {
		gs_timer_range_destroy(r->range[i]);
		gs_timer_destroy(r->timer[i]);
	}
	obs_weak_source_release(r->bg_rt.weak);
	gs_texrender_destroy(r->bg_rt.tr);
	bfree(r->bg_rt.src_name);
	bfree(r->bg_source);
	da_free(r->items);
	da_free(r->order);
	bfree(r);
}

void m3d_renderer_get_stats(m3d_renderer *r, struct m3d_render_stats *st)
{
	*st = r->stats;
}

static void vec4_from3(struct vec4 *d, const struct vec3 *v, float w)
{
	vec4_set(d, v->x, v->y, v->z, w);
}

static void resolve_node_material(struct rmat *o, const struct m3d_material *m, bool normal_maps)
{
	memset(o, 0, sizeof(*o));
	o->color = m->base_color;
	o->tex = m->base_tex ? m3d_texture_cache_get(m->base_tex) : NULL;
	o->ntex = (normal_maps && m->normal_tex) ? m3d_texture_cache_get(m->normal_tex) : NULL;
	o->metallic = m->metallic;
	o->rough = m->roughness;
	o->cutoff = m->alpha_mode == M3D_ALPHA_MASK ? fmaxf(m->alpha_cutoff, 0.001f) : 0.0f;
	o->unlit = m->unlit ? 1.0f : 0.0f;
	o->nscale = m->normal_scale;
	o->opacity = 1.0f;
	vec3_mulf(&o->emissive, &m->emissive, m->emissive_strength);
	o->blend = m->alpha_mode == M3D_ALPHA_BLEND;
	o->shadow_cutoff = o->cutoff > 0.0f ? o->cutoff : (o->blend ? 0.5f : 0.0f);
	o->double_sided = m->double_sided;
}

static void resolve_asset_material(struct rmat *o, m3d_asset *a, int mi, bool normal_maps)
{
	memset(o, 0, sizeof(*o));
	if (mi < 0 || (uint32_t)mi >= a->num_materials) {
		vec4_set(&o->color, 0.8f, 0.8f, 0.8f, 1.0f);
		o->rough = 0.6f;
		o->opacity = 1.0f;
		o->nscale = 1.0f;
		return;
	}
	const struct m3d_asset_material *m = &a->materials[mi];
	vec4_set(&o->color, m->base_color[0], m->base_color[1], m->base_color[2], m->base_color[3]);
	if (m->base_tex >= 0 && (uint32_t)m->base_tex < a->num_textures)
		o->tex = a->textures[m->base_tex].tex;
	if (normal_maps && m->normal_tex >= 0 && (uint32_t)m->normal_tex < a->num_textures)
		o->ntex = a->textures[m->normal_tex].tex;
	if (m->emissive_tex >= 0 && (uint32_t)m->emissive_tex < a->num_textures)
		o->etex = a->textures[m->emissive_tex].tex;
	if (m->mr_tex >= 0 && (uint32_t)m->mr_tex < a->num_textures)
		o->mrtex = a->textures[m->mr_tex].tex;
	o->metallic = m->metallic;
	o->rough = m->roughness;
	o->cutoff = m->alpha_mode == M3D_ALPHA_MASK ? fmaxf(m->alpha_cutoff, 0.001f) : 0.0f;
	o->unlit = m->unlit ? 1.0f : 0.0f;
	o->nscale = m->normal_scale;
	o->opacity = 1.0f;
	vec3_set(&o->emissive, m->emissive[0], m->emissive[1], m->emissive[2]);
	o->blend = m->alpha_mode == M3D_ALPHA_BLEND;
	o->shadow_cutoff = o->cutoff > 0.0f ? o->cutoff : (o->blend ? 0.5f : 0.0f);
	o->double_sided = m->double_sided;
}

/* caster strength 0..1 -> value added to the stored shadow depth (see shadow_lookup in m3d.effect) */
static float shadow_code(float strength)
{
	return 2.0f * floorf((1.0f - m3d_clampf(strength, 0.0f, 1.0f)) * 15.0f + 0.5f);
}

/* library material on an imported model slot: its values win, the model's textures stay unless the
 * library entry names its own image files */
static void apply_library_material(struct rmat *o, const struct m3d_material *m, bool normal_maps)
{
	struct rmat lib;
	resolve_node_material(&lib, m, normal_maps);
	if (lib.tex)
		o->tex = lib.tex;
	if (lib.ntex)
		o->ntex = lib.ntex;
	o->color = lib.color;
	o->metallic = lib.metallic;
	o->rough = lib.rough;
	o->cutoff = lib.cutoff;
	o->unlit = lib.unlit;
	o->nscale = lib.nscale;
	o->emissive = lib.emissive;
	o->blend = lib.blend;
	o->shadow_cutoff = lib.shadow_cutoff;
	o->double_sided = lib.double_sided;
}

static float view_depth(const struct m3d_view *v, const struct matrix4 *w)
{
	struct vec3 p, d;
	vec3_set(&p, w->t.x, w->t.y, w->t.z);
	vec3_sub(&d, &p, &v->eye);
	return vec3_len(&d);
}

static void add_fx_item(m3d_renderer *r, struct m3d_node *n, const struct m3d_view *v)
{
	struct m3d_fx_item *it = da_push_back_new(r->fxitems);
	it->world = n->world;
	it->fx = n->mesh.fx;
	it->prim = n->mesh.primitive;
	it->depth = view_depth(v, &n->world);
	it->id = n->id;
	r->dynamic = true; /* animated */
}

static void add_mesh_items(m3d_renderer *r, struct m3d_node *n, const struct m3d_view *v)
{
	if (n->mesh.fx.type != M3D_FX_NONE) {
		add_fx_item(r, n, v);
		return;
	}
	m3d_asset *a = m3d_node_asset(n, true);
	if (!a) {
		r->dynamic = true; /* still loading: it will appear without a revision bump */
		return;
	}
	m3d_asset_upload(a);
	bool mod_dyn = false; /* g: modifier stack geometry (materials stay in a) */
	m3d_asset *g = m3d_node_geometry(r->mod_scene, n, a, r->mod_viewport, &mod_dyn);
	if (mod_dyn)
		r->dynamic = true; /* animated modifier (Wave) */
	if (g != a)
		m3d_asset_upload(g);
	struct rmat over;
	bool use_over = n->mesh.primitive != M3D_PRIM_ASSET || n->mesh.material_override;
	if (use_over)
		resolve_node_material(&over, n->mesh.mat_rt ? n->mesh.mat_rt : &n->mesh.material, r->quality.normal_maps);
	uint32_t count = g->num_nodes ? g->num_nodes : g->num_meshes;
	for (uint32_t k = 0; k < count; k++) {
		int mi = g->num_nodes ? g->nodes[k].mesh : (int)k;
		if (mi < 0 || (uint32_t)mi >= g->num_meshes)
			continue;
		struct m3d_mesh *mesh = &g->meshes[mi];
		if (!mesh->vb || !mesh->ib)
			continue;
		struct matrix4 w;
		if (g->num_nodes)
			matrix4_mul(&w, (struct matrix4 *)g->nodes[k].world, &n->world);
		else
			w = n->world;
		float depth = view_depth(v, &w);
		for (uint32_t s = 0; s < mesh->num_subs; s++) {
			struct draw_item *it = da_push_back_new(r->items);
			it->world = w;
			it->vb = mesh->vb;
			it->ib = mesh->ib;
			it->first = mesh->subs[s].first_index;
			it->count = mesh->subs[s].num_indices;
			if (use_over)
				it->m = over;
			else
				resolve_asset_material(&it->m, a, mesh->subs[s].material, r->quality.normal_maps);
			if (!use_over && mesh->subs[s].material >= 0 && (size_t)mesh->subs[s].material < n->mesh.mat_slots.num &&
			    n->mesh.mat_slots.array[mesh->subs[s].material].rt)
				apply_library_material(&it->m, n->mesh.mat_slots.array[mesh->subs[s].material].rt,
						       r->quality.normal_maps);
			it->m.cast = n->mesh.cast_shadows;
			it->m.receive = n->mesh.receive_shadows;
			it->m.shadow_code = shadow_code(n->mesh.shadow_strength);
			it->m.shadow_only = n->mesh.shadow_only;
			it->depth = depth;
			it->id = n->id;
		}
	}
}

static void add_layer_item(m3d_renderer *r, m3d_scene *s, struct m3d_node *n, const struct m3d_view *v)
{
	struct node_rt *rt = get_rt(n);
	if (n->layer.source && *n->layer.source)
		r->dynamic = true; /* live OBS source */
	gs_texture_t *tex = rt_source_texture(rt, n->layer.source, s->owner);
	if (!tex)
		return;
	struct draw_item *it = da_push_back_new(r->items);
	m3d_layer_matrix(n, v, &it->world);
	if (n->layer.curve > 0.5f) {
		ensure_curve(rt, fminf(n->layer.curve, 359.0f));
		it->vb = rt->curve_vb;
		it->ib = rt->curve_ib;
		it->count = rt->curve_indices;
	} else {
		ensure_quad();
		it->vb = g_quad_vb;
		it->ib = g_quad_ib;
		it->count = 6;
	}
	it->first = 0;
	struct rmat *m = &it->m;
	vec4_set(&m->color, 1, 1, 1, 1);
	m->tex = tex;
	m->rough = 0.8f;
	m->nscale = 1.0f;
	m->opacity = m3d_clampf(n->layer.opacity, 0.0f, 1.0f);
	m->blend = n->layer.alpha || m->opacity < 0.999f;
	m->opaque_tex = !n->layer.alpha;
	m->premul = true;
	m->double_sided = n->layer.two_sided;
	/* World > Lighting > Lights on OBS sources can light (or unlight) every layer at once, else the layer decides */
	bool lit = s->quality.sources_lit == 1 ? true : (s->quality.sources_lit == 2 ? false : n->layer.lit);
	m->layer_tech = !lit;
	m->cast = n->layer.cast_shadows;
	m->receive = lit && n->layer.receive_shadows;
	m->shadow_code = shadow_code(n->layer.shadow_strength);
	m->shadow_only = n->layer.shadow_only;
	m->cutoff = 0.0f;
	/* silhouette shadow from the source alpha (webcam with background removal, PNG cutouts) */
	m->shadow_cutoff = n->layer.alpha ? m3d_clampf(n->layer.shadow_cutoff, 0.0f, 1.0f) : 0.0f;
	it->depth = view_depth(v, &it->world);
	it->id = n->id;
}

static void add_light(m3d_renderer *r, struct m3d_node *n, const struct m3d_view *v, struct light_item *tmp, int *count)
{
	if (*count >= 64)
		return;
	struct light_item *l = &tmp[(*count)++];
	memset(l, 0, sizeof(*l));
	l->type = n->light.type;
	vec3_set(&l->pos, n->world.t.x, n->world.t.y, n->world.t.z);
	vec3_set(&l->dir, -n->world.z.x, -n->world.z.y, -n->world.z.z);
	if (vec3_len(&l->dir) < 1e-8f)
		vec3_set(&l->dir, 0, -1, 0);
	vec3_norm(&l->dir, &l->dir);
	vec3_mulf(&l->color, &n->light.color, fmaxf(n->light.intensity, 0.0f));
	l->range = n->light.range > 0.01f ? n->light.range : 10.0f;
	float outer = m3d_clampf(n->light.outer_cone, 1.0f, 89.0f);
	float inner = m3d_clampf(n->light.inner_cone, 0.0f, outer - 0.5f);
	l->cos_out = cosf(M3D_DEG2RAD(outer));
	l->cos_in = cosf(M3D_DEG2RAD(inner));
	l->shadow = n->light.cast_shadows && l->type != M3D_LIGHT_POINT;
	l->dist = l->type == M3D_LIGHT_DIRECTIONAL ? -1.0f : vec3_dist(&l->pos, &v->eye);
	l->shadow_index = -1;
	l->pcf = n->light.shadow_softness;
	l->res = n->light.shadow_resolution;
	l->bias = n->light.shadow_bias > 0.0f ? n->light.shadow_bias : 0.0f;
	(void)r;
}

struct collect_ctx {
	m3d_renderer *r;
	m3d_scene *s;
	const struct m3d_view *v;
	struct light_item lights[64];
	int num_lights;
};

static void collect_rec(struct collect_ctx *c, m3d_id id, int depth)
{
	struct m3d_node *n = m3d_scene_get_node(c->s, id);
	if (!n || !n->visible || depth > 1000)
		return;
	switch (n->kind) {
	case M3D_NODE_MESH:
		add_mesh_items(c->r, n, c->v);
		break;
	case M3D_NODE_LAYER:
		add_layer_item(c->r, c->s, n, c->v);
		break;
	case M3D_NODE_LIGHT:
		add_light(c->r, n, c->v, c->lights, &c->num_lights);
		break;
	default:
		break;
	}
	for (size_t i = 0; i < n->children.num; i++)
		collect_rec(c, n->children.array[i], depth + 1);
}

static int cmp_light(const void *a, const void *b)
{
	const struct light_item *x = a, *y = b;
	return x->dist < y->dist ? -1 : (x->dist > y->dist ? 1 : 0);
}

static int cmp_back_to_front(const void *a, const void *b)
{
	const struct draw_item *x = *(const struct draw_item *const *)a, *y = *(const struct draw_item *const *)b;
	return x->depth > y->depth ? -1 : (x->depth < y->depth ? 1 : 0);
}

static int cmp_opaque(const void *a, const void *b)
{
	const struct draw_item *x = *(const struct draw_item *const *)a, *y = *(const struct draw_item *const *)b;
	/* group by vertex buffer, then front to back (early z) */
	if (x->vb != y->vb)
		return (uintptr_t)x->vb < (uintptr_t)y->vb ? -1 : 1;
	return x->depth < y->depth ? -1 : (x->depth > y->depth ? 1 : 0);
}

/* light view-projection for a shadow caster */
static void light_shadow_vp(struct light_item *l, const struct m3d_view *v, const struct m3d_environment *env,
			    uint32_t size)
{
	struct m3d_view lv;
	if (l->type == M3D_LIGHT_DIRECTIONAL) {
		float R = env->shadow_distance * 0.5f;
		/* center the box in front of the camera */
		struct vec3 fwd, c;
		vec3_set(&fwd, -v->inv_view.z.x, -v->inv_view.z.y, -v->inv_view.z.z);
		vec3_mulf(&fwd, &fwd, R * 0.8f);
		vec3_add(&c, &v->eye, &fwd);
		/* build a light basis, snap the center to texels to avoid shimmering */
		struct vec3 up, right, lup;
		vec3_set(&up, 0, 1, 0);
		if (fabsf(vec3_dot(&up, &l->dir)) > 0.99f)
			vec3_set(&up, 0, 0, -1);
		vec3_cross(&right, &l->dir, &up);
		vec3_norm(&right, &right);
		vec3_cross(&lup, &right, &l->dir);
		float texel_w = 2.0f * R / (float)size;
		float cx = floorf(vec3_dot(&c, &right) / texel_w) * texel_w;
		float cy = floorf(vec3_dot(&c, &lup) / texel_w) * texel_w;
		float cz = vec3_dot(&c, &l->dir);
		struct vec3 snapped, t;
		vec3_mulf(&snapped, &right, cx);
		vec3_mulf(&t, &lup, cy);
		vec3_add(&snapped, &snapped, &t);
		vec3_mulf(&t, &l->dir, cz);
		vec3_add(&snapped, &snapped, &t);
		struct matrix4 w;
		vec4_from3(&w.x, &right, 0);
		vec4_from3(&w.y, &lup, 0);
		vec4_set(&w.z, -l->dir.x, -l->dir.y, -l->dir.z, 0);
		float back = R * 4.0f;
		vec4_set(&w.t, snapped.x - l->dir.x * back, snapped.y - l->dir.y * back, snapped.z - l->dir.z * back, 1);
		struct m3d_camera_data cam = {M3D_PROJ_ORTHO, 50, R, 0.05f, back + R * 2.0f};
		m3d_view_from_matrix(&lv, &w, &cam, 1.0f);
	} else {
		struct vec3 tgt;
		vec3_add(&tgt, &l->pos, &l->dir);
		float fov = M3D_RAD2DEG(acosf(l->cos_out)) * 2.0f + 4.0f;
		m3d_view_look_at(&lv, &l->pos, &tgt, fminf(fov, 170.0f), 1.0f, 0.05f, l->range * 1.5f);
	}
	l->vp = lv.view_proj;
}

static void set_frame_params(m3d_renderer *r, struct m3d_fx *fx, const struct m3d_view *v)
{
	struct vec4 lp[MAX_LIGHTS], ld[MAX_LIGHTS], lc[MAX_LIGHTS], lpar[MAX_LIGHTS];
	memset(lp, 0, sizeof(lp));
	memset(ld, 0, sizeof(ld));
	memset(lc, 0, sizeof(lc));
	memset(lpar, 0, sizeof(lpar));
	for (int i = 0; i < r->num_lights; i++) {
		struct light_item *l = &r->lights[i];
		vec4_from3(&lp[i], &l->pos, (float)l->type);
		vec4_from3(&ld[i], &l->dir, 0);
		struct vec3 lin = l->color;
		vec4_from3(&lc[i], &lin, l->range);
		vec4_set(&lpar[i], l->cos_in, l->cos_out, (float)l->shadow_index, 0);
	}
	gs_effect_set_val(fx->l_pos, lp, sizeof(lp));
	gs_effect_set_val(fx->l_dir, ld, sizeof(ld));
	gs_effect_set_val(fx->l_col, lc, sizeof(lc));
	gs_effect_set_val(fx->l_par, lpar, sizeof(lpar));
	gs_effect_set_float(fx->light_count, (float)r->num_lights);
	struct vec4 amb;
	struct vec3 a;
	/* ambient color is given in display space: convert to linear for the lighting math */
	vec3_set(&a, powf(r->env.ambient.x, 2.2f), powf(r->env.ambient.y, 2.2f), powf(r->env.ambient.z, 2.2f));
	vec3_mulf(&a, &a, r->env.ambient_intensity);
	vec4_from3(&amb, &a, 1);
	gs_effect_set_vec4(fx->ambient, &amb);
	struct vec4 fc, fp;
	vec4_from3(&fc, &r->env.fog_color, 1);
	vec4_set(&fp, (float)r->env.fog_mode, r->env.fog_start, r->env.fog_end, r->env.fog_density);
	gs_effect_set_vec4(fx->fog_col, &fc);
	gs_effect_set_vec4(fx->fog_par, &fp);
	gs_effect_set_vec3(fx->cam_pos, &v->eye);
	m3d_set_mat(fx->vp, &v->view_proj);
	/* shadows */
	gs_texture_t *s0 = NULL, *s1 = NULL;
	/* every uniform must hold a value or libobs skips the draw ("Not all shader parameters were set") */
	struct matrix4 ident;
	matrix4_identity(&ident);
	m3d_set_mat(fx->sh_vp0, &ident);
	m3d_set_mat(fx->sh_vp1, &ident);
	for (int i = 0; i < r->num_lights; i++) {
		struct light_item *l = &r->lights[i];
		if (l->shadow_index == 0) {
			s0 = gs_texrender_get_texture(r->shadow_tr[0]);
			m3d_set_mat(fx->sh_vp0, &l->vp);
		} else if (l->shadow_index == 1) {
			s1 = gs_texrender_get_texture(r->shadow_tr[1]);
			m3d_set_mat(fx->sh_vp1, &l->vp);
		}
	}
	if (!s0 || !s1) {
		/* never leave the shadow slots unbound or pointing at another renderer's (possibly destroyed or
		 * currently bound as target) texture: bind a 1x1 "fully lit" depth texture */
		if (!g_dummy_shadow) {
			float one = 1.0f;
			const uint8_t *d = (const uint8_t *)&one;
			g_dummy_shadow = gs_texture_create(1, 1, GS_R32F, 1, &d, 0);
		}
		if (!s0)
			s0 = g_dummy_shadow;
		if (!s1)
			s1 = g_dummy_shadow;
	}
	gs_effect_set_texture(fx->sh_tex0, s0);
	gs_effect_set_texture(fx->sh_tex1, s1);
	/* per slot: bias in NDC depth (shadow_bias texels worth), texel, pcf, normal offset (grows with the
	 * directional box size). Slots without a light still get a value (all uniforms must be set). */
	struct vec4 sp[MAX_SHADOWS];
	for (int i = 0; i < MAX_SHADOWS; i++)
		vec4_set(&sp[i], 0, 0, 0, 0);
	for (int i = 0; i < r->num_lights; i++) {
		struct light_item *l = &r->lights[i];
		if (l->shadow_index < 0 || l->shadow_index >= MAX_SHADOWS)
			continue;
		float texel = l->size ? 1.0f / (float)l->size : 0.0f;
		float bias = r->env.shadow_bias * l->bias;
		int pcf = l->pcf >= 0 ? (l->pcf > 2 ? 2 : l->pcf) : r->env.shadow_pcf;
		vec4_set(&sp[l->shadow_index], bias * 0.00015f, texel, (float)pcf,
			 bias * r->env.shadow_distance * texel * 0.5f);
	}
	gs_effect_set_vec4(fx->sh_par0, &sp[0]);
	gs_effect_set_vec4(fx->sh_par1, &sp[1]);
}

static void set_item_params(struct m3d_fx *fx, const struct draw_item *it)
{
	m3d_set_mat(fx->world, &it->world);
	struct matrix4 inv, nrm;
	if (!matrix4_inv(&inv, &it->world))
		matrix4_identity(&inv);
	matrix4_transpose(&nrm, &inv);
	m3d_set_mat(fx->nrm, &nrm);
	const struct rmat *m = &it->m;
	gs_effect_set_vec4(fx->base_color, &m->color);
	gs_effect_set_texture(fx->base_tex, m->tex);
	gs_effect_set_texture(fx->nrm_tex, m->ntex);
	struct vec4 p1, p2, em, uvp;
	vec4_set(&p1, m->metallic, m3d_clampf(m->rough, 0.03f, 1.0f), m->cutoff, m->unlit);
	vec4_set(&p2, m->tex ? 1.0f : 0.0f, m->ntex ? 1.0f : 0.0f, m->nscale, m->opacity);
	vec4_from3(&em, &m->emissive, 0);
	vec4_set(&uvp, 0, m->receive ? 1.0f : 0.0f, m->premul ? 1.0f : 0.0f, m->opaque_tex ? 1.0f : 0.0f);
	gs_effect_set_vec4(fx->mat_par, &p1);
	gs_effect_set_vec4(fx->mat_par2, &p2);
	gs_effect_set_vec4(fx->emissive, &em);
	gs_effect_set_vec4(fx->uv_par, &uvp);
	struct vec4 p3;
	vec4_set(&p3, m->etex ? 1.0f : 0.0f, m->mrtex ? 1.0f : 0.0f, 0, 0);
	gs_effect_set_vec4(fx->mat_par3, &p3);
	gs_effect_set_texture(fx->em_tex, m->etex);
	gs_effect_set_texture(fx->mr_tex, m->mrtex);
}

static void draw_item(const struct draw_item *it)
{
	gs_load_vertexbuffer(it->vb);
	gs_load_indexbuffer(it->ib);
	gs_draw(GS_TRIS, it->first, it->count);
}

static void render_shadow_maps(m3d_renderer *r, struct m3d_fx *fx)
{
	for (int li = 0; li < r->num_lights; li++) {
		struct light_item *l = &r->lights[li];
		if (l->shadow_index < 0)
			continue;
		int si = l->shadow_index;
		uint32_t size = l->size;
		if (r->shadow_tr[si] && r->shadow_size[si] != size) {
			gs_texrender_destroy(r->shadow_tr[si]);
			r->shadow_tr[si] = NULL;
		}
		r->shadow_size[si] = size;
		if (!r->shadow_tr[si])
			r->shadow_tr[si] = gs_texrender_create(GS_R32F, GS_Z32F);
		gs_texrender_reset(r->shadow_tr[si]);
		if (!gs_texrender_begin(r->shadow_tr[si], size, size))
			continue;
		struct vec4 one;
		vec4_set(&one, 1, 1, 1, 1);
		gs_clear(GS_CLEAR_COLOR | GS_CLEAR_DEPTH, &one, 1.0f, 0);
		gs_enable_depth_test(true);
		gs_depth_function(GS_LESS);
		gs_set_cull_mode(GS_NEITHER);
		gs_enable_blending(false);
		gs_technique_t *t_opaque = gs_effect_get_technique(fx->e, "Shadow");
		gs_technique_t *t_clip = gs_effect_get_technique(fx->e, "ShadowClip");
		for (size_t i = 0; i < r->items.num; i++) {
			struct draw_item *it = &r->items.array[i];
			if (!it->m.cast || it->m.shadow_code >= 30.0f) /* strength 0 casts nothing: skip */
				continue;
			m3d_set_mat(fx->vp, &l->vp);
			gs_technique_t *tech = t_opaque;
			m3d_set_mat(fx->world, &it->world);
			struct vec4 p1;
			vec4_set(&p1, 0, 0, it->m.shadow_cutoff, it->m.shadow_code);
			gs_effect_set_vec4(fx->mat_par, &p1);
			if (it->m.shadow_cutoff > 0.0f && t_clip) {
				const struct rmat *m = &it->m;
				struct vec4 p2, uvp;
				vec4_set(&p2, m->tex ? 1.0f : 0.0f, 0, 0, m->opacity);
				vec4_set(&uvp, 0, 0, m->premul ? 1.0f : 0.0f, 0);
				gs_effect_set_vec4(fx->base_color, &m->color);
				gs_effect_set_texture(fx->base_tex, m->tex);
				gs_effect_set_vec4(fx->mat_par2, &p2);
				gs_effect_set_vec4(fx->uv_par, &uvp);
				tech = t_clip;
			}
			gs_technique_begin(tech);
			gs_technique_begin_pass(tech, 0);
			draw_item(it);
			gs_technique_end_pass(tech);
			gs_technique_end(tech);
			r->stats.draw_calls++;
		}
		gs_enable_blending(true);
		gs_enable_depth_test(false);
		gs_texrender_end(r->shadow_tr[si]);
		r->stats.shadow_maps++;
	}
}

/* camera view depth (along the view direction) of the opaque scene into an R32F target, for the effects */
static gs_texture_t *render_depth(m3d_renderer *r, struct m3d_fx *fx, const struct m3d_view *v, uint32_t w,
				  uint32_t h, bool hide_shadow_only)
{
	if (!r->depth_tr)
		r->depth_tr = gs_texrender_create(GS_R32F, GS_Z32F);
	gs_texrender_reset(r->depth_tr);
	if (!gs_texrender_begin(r->depth_tr, w, h))
		return NULL;
	struct vec4 far;
	vec4_set(&far, 1e9f, 0, 0, 1);
	gs_clear(GS_CLEAR_COLOR | GS_CLEAR_DEPTH, &far, 1.0f, 0);
	gs_enable_depth_test(true);
	gs_depth_function(GS_LESS);
	gs_enable_blending(false);
	gs_technique_t *tech = gs_effect_get_technique(fx->e, "Depth");
	gs_technique_t *t_clip = gs_effect_get_technique(fx->e, "DepthClip");
	struct vec4 fwd;
	vec4_set(&fwd, -v->inv_view.z.x, -v->inv_view.z.y, -v->inv_view.z.z, v->ortho ? 1.0f : 0.0f);
	gs_effect_set_vec4(fx->fx_fwd, &fwd);
	gs_effect_set_vec3(fx->cam_pos, &v->eye);
	m3d_set_mat(fx->vp, &v->view_proj);
	for (size_t i = 0; tech && i < r->items.num; i++) {
		struct draw_item *it = &r->items.array[i];
		if (hide_shadow_only && it->m.shadow_only)
			continue;
		/* see-through surfaces (a webcam layer with alpha, glass, cutouts) hide what is behind them where
		 * they are mostly solid: without this a fog volume behind a layer was drawn over it and the video
		 * looked transparent */
		gs_technique_t *t = tech;
		const struct rmat *m = &it->m;
		if (m->blend || m->cutoff > 0.0f) {
			if (!t_clip)
				continue;
			struct vec4 p1, p2, uvp;
			vec4_set(&p1, 0, 0, m->cutoff > 0.0f ? m->cutoff : 0.5f, 0);
			vec4_set(&p2, m->tex ? 1.0f : 0.0f, 0, 0, m->blend ? m->opacity : 1.0f);
			vec4_set(&uvp, 0, 0, m->premul ? 1.0f : 0.0f, 0);
			gs_effect_set_vec4(fx->base_color, &m->color);
			gs_effect_set_texture(fx->base_tex, m->tex);
			gs_effect_set_vec4(fx->mat_par, &p1);
			gs_effect_set_vec4(fx->mat_par2, &p2);
			gs_effect_set_vec4(fx->uv_par, &uvp);
			t = t_clip;
		}
		gs_set_cull_mode(m->double_sided ? GS_NEITHER : M3D_CULL_BACKFACES);
		m3d_set_mat(fx->world, &it->world);
		m3d_set_mat(fx->nrm, &it->world);
		gs_technique_begin(t);
		gs_technique_begin_pass(t, 0);
		draw_item(it);
		gs_technique_end_pass(t);
		gs_technique_end(t);
		r->stats.draw_calls++;
	}
	gs_set_cull_mode(GS_NEITHER);
	gs_enable_blending(true);
	gs_enable_depth_test(false);
	gs_texrender_end(r->depth_tr);
	return gs_texrender_get_texture(r->depth_tr);
}

static void fs_pass(struct m3d_fx *fx, const char *tech_name, uint32_t w, uint32_t h)
{
	gs_technique_t *tech = gs_effect_get_technique(fx->e, tech_name);
	gs_technique_begin(tech);
	gs_technique_begin_pass(tech, 0);
	gs_draw_sprite(NULL, 0, w, h);
	gs_technique_end_pass(tech);
	gs_technique_end(tech);
}

static void draw_background(m3d_renderer *r, m3d_scene *s, struct m3d_fx *fx, uint32_t w, uint32_t h, uint32_t flags)
{
	const struct m3d_environment *e = &r->env;
	if ((flags & M3D_RENDER_TRANSPARENT) || e->bg_mode == M3D_BG_NONE)
		return;
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	if (e->bg_mode == M3D_BG_SOURCE) {
		r->dynamic = true;
		gs_texture_t *tex = rt_source_texture(&r->bg_rt, r->bg_source, s->owner);
		if (tex) {
			/* texrender content is premultiplied: copy as is */
			gs_effect_set_texture(fx->image, tex);
			fs_pass(fx, "Copy", w, h);
			return;
		}
	}
	gs_effect_set_vec4(fx->bg_top, &e->bg_color);
	gs_effect_set_vec4(fx->bg_bottom, e->bg_mode == M3D_BG_GRADIENT ? &e->bg_color2 : &e->bg_color);
	fs_pass(fx, "Gradient", w, h);
}

gs_texture_t *m3d_renderer_render(m3d_renderer *r, m3d_scene *s, const struct m3d_view *v, uint32_t w, uint32_t h,
				  const struct m3d_render_opts *opts)
{
	struct m3d_render_opts def = {0};
	if (!opts)
		opts = &def;
	struct m3d_fx *fx = m3d_fx();
	if (!r || !s || !fx || !w || !h)
		return NULL;
	uint64_t t0 = os_gettime_ns();
	m3d_render_collect_garbage();
	m3d_asset_cache_trim();

	/* GPU timer: read an old slot, then start this frame's */
	for (int i = 0; i < 3; i++) {
		if (!r->pending[i])
			continue;
		bool disjoint = false;
		uint64_t freq = 0, ticks = 0;
		if (gs_timer_range_get_data(r->range[i], &disjoint, &freq) && gs_timer_get_data(r->timer[i], &ticks)) {
			if (!disjoint && freq)
				r->stats.gpu_ms = (double)ticks * 1000.0 / (double)freq;
			r->pending[i] = false;
		}
	}
	int slot = r->slot;
	r->slot = (r->slot + 1) % 3;
	bool timing = !r->pending[slot];
	if (timing) {
		if (!r->range[slot]) {
			r->range[slot] = gs_timer_range_create();
			r->timer[slot] = gs_timer_create();
		}
		timing = r->range[slot] && r->timer[slot];
		if (timing) {
			gs_timer_range_begin(r->range[slot]);
			gs_timer_begin(r->timer[slot]);
		}
	}

	r->stats.draw_calls = r->stats.triangles = r->stats.shadow_maps = 0;
	r->dynamic = false;
	r->mod_scene = s;
	r->mod_viewport = (opts->flags & M3D_RENDER_SELECTION) != 0;
	r->items.num = 0;
	r->order.num = 0;
	r->fxitems.num = 0;

	/* ---- build the draw list (scene locked) ---- */
	m3d_scene_lock(s);
	m3d_scene_update_world(s);
	r->env = s->env;
	r->quality = s->quality;
	m3d_set_str(&r->bg_source, s->env.bg_source);
	r->env.bg_source = NULL;
	struct collect_ctx *c = bzalloc(sizeof(*c));
	c->r = r;
	c->s = s;
	c->v = v;
	for (size_t i = 0; i < s->roots.num; i++)
		collect_rec(c, s->roots.array[i], 0);
	m3d_scene_unlock(s);

	/* lights: directional first, then nearest */
	qsort(c->lights, (size_t)c->num_lights, sizeof(struct light_item), cmp_light);
	int maxl = r->quality.max_lights < 1 ? 1 : (r->quality.max_lights > MAX_LIGHTS ? MAX_LIGHTS : r->quality.max_lights);
	r->num_lights = c->num_lights < maxl ? c->num_lights : maxl;
	memcpy(r->lights, c->lights, sizeof(struct light_item) * (size_t)r->num_lights);
	bfree(c);
	int ns = 0;
	bool shadows = r->env.shadows && !(opts->flags & M3D_RENDER_NO_SHADOWS);
	uint32_t ssize = (uint32_t)(r->env.shadow_size < 256 ? 256 : (r->env.shadow_size > 4096 ? 4096 : r->env.shadow_size));
	for (int i = 0; i < r->num_lights; i++) {
		struct light_item *l = &r->lights[i];
		l->shadow_index = -1;
		if (shadows && l->shadow && ns < MAX_SHADOWS) {
			l->shadow_index = ns++;
			l->size = l->res > 0 ? (uint32_t)(l->res < 256 ? 256 : (l->res > 4096 ? 4096 : l->res)) : ssize;
			light_shadow_vp(l, v, &r->env, l->size);
		}
	}
	r->stats.lights = (uint32_t)r->num_lights;

	gs_blend_state_push();
	gs_projection_push();
	gs_matrix_push();
	gs_matrix_identity();
	enum gs_cull_mode old_cull = gs_get_cull_mode();

	if (ns)
		render_shadow_maps(r, fx);

	/* ---- main pass ---- */
	bool ssaa = r->quality.aa == M3D_AA_SSAA2 && !(opts->flags & M3D_RENDER_NO_AA);
	bool fxaa = r->quality.aa == M3D_AA_FXAA && !(opts->flags & M3D_RENDER_NO_AA);
	uint32_t sw = ssaa ? w * 2 : w, sh = ssaa ? h * 2 : h;
	if (sw > 8192 || sh > 8192)
		sw = w, sh = h, ssaa = false;
	bool hide_shadow_only = !(opts->flags & M3D_RENDER_ICONS);
	gs_texture_t *scene_depth = r->fxitems.num ? render_depth(r, fx, v, sw, sh, hide_shadow_only) : NULL;
	if (!r->scene_tr)
		r->scene_tr = gs_texrender_create(GS_RGBA, GS_Z24_S8);
	gs_texrender_reset(r->scene_tr);
	gs_texture_t *out = NULL;
	if (gs_texrender_begin(r->scene_tr, sw, sh)) {
		struct vec4 clr;
		vec4_zero(&clr);
		gs_clear(GS_CLEAR_COLOR | GS_CLEAR_DEPTH | GS_CLEAR_STENCIL, &clr, 1.0f, 0);
		gs_enable_depth_test(false);
		gs_set_cull_mode(GS_NEITHER);
		gs_blend_function_separate(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		draw_background(r, s, fx, sw, sh, opts->flags);

		gs_enable_depth_test(true);
		gs_depth_function(GS_LESS);

		/* split: opaque (and masked) first, then blended back to front. Shadow-only objects are drawn only in
		 * the editor (so they stay selectable), never in the output. */
		for (size_t i = 0; i < r->items.num; i++)
			if (!r->items.array[i].m.blend && !(hide_shadow_only && r->items.array[i].m.shadow_only)) {
				struct draw_item *p = &r->items.array[i];
				da_push_back(r->order, &p);
			}
		size_t n_opaque = r->order.num;
		qsort(r->order.array, n_opaque, sizeof(struct draw_item *), cmp_opaque);
		for (size_t i = 0; i < r->items.num; i++)
			if (r->items.array[i].m.blend && !(hide_shadow_only && r->items.array[i].m.shadow_only)) {
				struct draw_item *p = &r->items.array[i];
				da_push_back(r->order, &p);
			}
		if (r->order.num > n_opaque)
			qsort(r->order.array + n_opaque, r->order.num - n_opaque, sizeof(struct draw_item *),
			      cmp_back_to_front);

		for (size_t i = 0; i < r->order.num; i++) {
			struct draw_item *it = r->order.array[i];
			if (i == n_opaque) /* premultiplied blending for transparent surfaces */
				gs_blend_function_separate(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE,
							   GS_BLEND_INVSRCALPHA);
			else if (i == 0)
				gs_enable_blending(false);
			if (i == n_opaque)
				gs_enable_blending(true);
			gs_set_cull_mode(it->m.double_sided ? GS_NEITHER : M3D_CULL_BACKFACES);
			set_frame_params(r, fx, v);
			set_item_params(fx, it);
			gs_technique_t *tech = gs_effect_get_technique(fx->e, it->m.layer_tech ? "Layer" : "Lit");
			gs_technique_begin(tech);
			gs_technique_begin_pass(tech, 0);
			draw_item(it);
			gs_technique_end_pass(tech);
			gs_technique_end(tech);
			r->stats.draw_calls++;
			r->stats.triangles += it->count / 3;
		}
		gs_enable_blending(true);
		gs_set_cull_mode(GS_NEITHER);

		/* effects: volumes and particles over everything, tested against the scene depth */
		if (r->fxitems.num) {
			set_frame_params(r, fx, v);
			m3d_fxr_render(fx, r->fxitems.array, r->fxitems.num, v, scene_depth, m3d_modifiers_time(),
				       &r->stats.draw_calls);
			gs_enable_depth_test(true);
			gs_depth_function(GS_LESS);
			gs_blend_function_separate(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		}

		if (opts->flags & (M3D_RENDER_GRID | M3D_RENDER_ICONS | M3D_RENDER_SELECTION)) {
			struct m3d_overlay_ctx oc = {s, v, sw, sh, opts->flags, opts->selected, opts->num_selected};
			m3d_scene_lock(s);
			m3d_overlays_draw_scene(&oc);
			m3d_scene_unlock(s);
		}
		if (opts->overlay_cb) {
			gs_matrix_push();
			gs_projection_push();
			gs_ortho(-1.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f); /* identity projection, world = view_proj */
			gs_matrix_set(&v->view_proj);
			opts->overlay_cb(opts->overlay_data, v, sw, sh);
			gs_projection_pop();
			gs_matrix_pop();
		}
		gs_enable_depth_test(false);
		if (opts->flags & M3D_RENDER_AXES)
			m3d_overlays_draw_axes(v, sw, sh);
		gs_texrender_end(r->scene_tr);
		out = gs_texrender_get_texture(r->scene_tr);
	}

	/* ---- post: FXAA or SSAA downsample ---- */
	if (out && (fxaa || ssaa)) {
		if (!r->post_tr)
			r->post_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_texrender_reset(r->post_tr);
		if (gs_texrender_begin(r->post_tr, w, h)) {
			gs_enable_blending(false);
			gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
			gs_effect_set_texture(fx->image, out);
			struct vec2 tx;
			vec2_set(&tx, 1.0f / (float)sw, 1.0f / (float)sh);
			gs_effect_set_vec2(fx->texel, &tx);
			fs_pass(fx, ssaa ? "Copy" : "Fxaa", w, h);
			gs_enable_blending(true);
			gs_texrender_end(r->post_tr);
			out = gs_texrender_get_texture(r->post_tr);
		}
	}

	gs_set_cull_mode(old_cull);
	gs_matrix_pop();
	gs_projection_pop();
	gs_blend_state_pop();

	if (timing) {
		gs_timer_end(r->timer[slot]);
		gs_timer_range_end(r->range[slot]);
		r->pending[slot] = true;
	}
	r->stats.cpu_ms = (double)(os_gettime_ns() - t0) / 1e6;
	return out;
}

bool m3d_renderer_last_frame_dynamic(m3d_renderer *r)
{
	return !r || r->dynamic;
}

void m3d_renderer_draw(m3d_renderer *r, m3d_scene *s, const struct m3d_view *v, uint32_t w, uint32_t h,
		       const struct m3d_render_opts *opts)
{
	gs_texture_t *tex = m3d_renderer_render(r, s, v, w, h, opts);
	if (!tex)
		return;
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA); /* premultiplied */
	gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), tex);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
	gs_blend_state_pop();
}

void m3d_render_module_free(void)
{
	obs_enter_graphics();
	m3d_render_collect_garbage();
	gs_vertexbuffer_destroy(g_quad_vb);
	gs_texture_destroy(g_dummy_shadow);
	g_dummy_shadow = NULL;
	gs_indexbuffer_destroy(g_quad_ib);
	g_quad_vb = NULL;
	g_quad_ib = NULL;
	m3d_overlays_free();
	m3d_fxr_free();
	gs_effect_destroy(g_effect);
	g_effect = NULL;
	obs_leave_graphics();
}
