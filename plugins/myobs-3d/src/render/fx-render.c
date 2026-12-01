/* Effects renderer: fog / smoke / fire volumes (ray marched in the node's unit box) and particles (stateless,
 * computed in the vertex shader from the time). Both test against the scene depth target written by the
 * renderer's Depth pass, so they need no Z buffer and blend softly into surfaces. Graphics thread only. */
#include "renderer.h"
#include "../asset/asset.h"
#include <util/bmem.h>

#define MAX_PARTICLES 20000

static gs_vertbuffer_t *g_part_vb;
static gs_indexbuffer_t *g_part_ib;
static gs_texture_t *g_noise;
static gs_texture_t *g_far_depth; /* 1x1 "nothing in front" depth when there is no depth pass */
static m3d_asset *g_cube;

static void ensure_resources(void)
{
	if (!g_part_vb) {
		struct gs_vb_data *vd = gs_vbdata_create();
		vd->num = MAX_PARTICLES * 4;
		vd->points = bmalloc(sizeof(struct vec3) * vd->num);
		static const float cx[4] = {-1, 1, 1, -1}, cy[4] = {-1, -1, 1, 1};
		for (uint32_t i = 0; i < MAX_PARTICLES; i++)
			for (int k = 0; k < 4; k++)
				vec3_set(&vd->points[i * 4 + k], cx[k], cy[k], (float)i);
		g_part_vb = gs_vertexbuffer_create(vd, 0);
		uint32_t *idx = bmalloc(sizeof(uint32_t) * MAX_PARTICLES * 6);
		for (uint32_t i = 0; i < MAX_PARTICLES; i++) {
			uint32_t b = i * 4, *o = &idx[i * 6];
			o[0] = b, o[1] = b + 1, o[2] = b + 2, o[3] = b, o[4] = b + 2, o[5] = b + 3;
		}
		g_part_ib = gs_indexbuffer_create(GS_UNSIGNED_LONG, idx, MAX_PARTICLES * 6, 0);
	}
	if (!g_noise) {
		/* value noise with the z slice trick: g(x, y) = r(x - 37, y - 17) */
		uint8_t *r = bmalloc(256 * 256);
		uint32_t s = 0x9E3779B9u;
		for (int i = 0; i < 256 * 256; i++) {
			s ^= s << 13;
			s ^= s >> 17;
			s ^= s << 5;
			r[i] = (uint8_t)(s >> 24);
		}
		uint8_t *px = bmalloc(256 * 256 * 4);
		for (int y = 0; y < 256; y++)
			for (int x = 0; x < 256; x++) {
				uint8_t *p = &px[(y * 256 + x) * 4];
				p[0] = r[y * 256 + x];
				p[1] = r[((y - 17) & 255) * 256 + ((x - 37) & 255)];
				p[2] = 0;
				p[3] = 255;
			}
		const uint8_t *data = px;
		g_noise = gs_texture_create(256, 256, GS_RGBA, 1, &data, 0);
		bfree(px);
		bfree(r);
	}
	if (!g_far_depth) {
		float far = 1e9f;
		const uint8_t *d = (const uint8_t *)&far;
		g_far_depth = gs_texture_create(1, 1, GS_R32F, 1, &d, 0);
	}
	if (!g_cube) {
		g_cube = m3d_asset_cache_primitive(M3D_PRIM_CUBE, 1);
		if (g_cube)
			m3d_asset_upload(g_cube);
	}
}

gs_texture_t *m3d_fxr_far_depth(void)
{
	ensure_resources();
	return g_far_depth;
}

static int vol_shape(int prim)
{
	switch (prim) {
	case M3D_PRIM_SPHERE:
		return 1;
	case M3D_PRIM_CYLINDER:
	case M3D_PRIM_CONE:
	case M3D_PRIM_TORUS:
		return 2;
	default:
		return 0;
	}
}

static int cmp_fx(const void *a, const void *b)
{
	const struct m3d_fx_item *x = a, *y = b;
	return x->depth > y->depth ? -1 : (x->depth < y->depth ? 1 : 0); /* back to front */
}

static void set_common(struct m3d_fx *fx, const struct m3d_fx_item *it, const struct m3d_view *v, gs_texture_t *depth)
{
	m3d_set_mat(fx->world, &it->world);
	struct matrix4 inv;
	if (!matrix4_inv(&inv, &it->world))
		matrix4_identity(&inv);
	m3d_set_mat(fx->fx_inv, &inv);
	m3d_set_mat(fx->nrm, &inv);
	m3d_set_mat(fx->vp, &v->view_proj);
	gs_effect_set_vec3(fx->cam_pos, &v->eye);
	struct vec4 fwd, cr, cu;
	vec4_set(&fwd, -v->inv_view.z.x, -v->inv_view.z.y, -v->inv_view.z.z, v->ortho ? 1.0f : 0.0f);
	vec4_set(&cr, v->inv_view.x.x, v->inv_view.x.y, v->inv_view.x.z, 0);
	vec4_set(&cu, v->inv_view.y.x, v->inv_view.y.y, v->inv_view.y.z, 0);
	gs_effect_set_vec4(fx->fx_fwd, &fwd);
	gs_effect_set_vec4(fx->fx_cr, &cr);
	gs_effect_set_vec4(fx->fx_cu, &cu);
	gs_effect_set_texture(fx->depth_tex, depth);
	gs_effect_set_texture(fx->noise_tex, g_noise);
}

void m3d_fxr_render(struct m3d_fx *fx, struct m3d_fx_item *items, size_t n, const struct m3d_view *v,
		    gs_texture_t *depth, double time, uint32_t *draw_calls)
{
	if (!n || !fx->fx_p0)
		return;
	ensure_resources();
	if (!depth)
		depth = g_far_depth;
	qsort(items, n, sizeof(*items), cmp_fx);
	float t = (float)fmod(time, 3600.0);
	gs_technique_t *t_vol = gs_effect_get_technique(fx->e, "Volume");
	gs_technique_t *t_part = gs_effect_get_technique(fx->e, "Particle");
	gs_enable_depth_test(false);
	gs_enable_blending(true);
	for (size_t i = 0; i < n; i++) {
		const struct m3d_fx_item *it = &items[i];
		const struct m3d_fxdata *f = &it->fx;
		set_common(fx, it, v, depth);
		struct vec4 p0, p1, p2, p3, c0, c1;
		if (f->type == M3D_FX_PARTICLES) {
			if (!t_part)
				continue;
			int count = f->count < 1 ? 1 : (f->count > MAX_PARTICLES ? MAX_PARTICLES : f->count);
			vec4_set(&p0, t, fmaxf(f->lifetime, 0.05f), f->additive ? 1.0f : 0.0f, (float)(f->seed % 997));
			vec4_set(&p1, f->speed, M3D_DEG2RAD(m3d_clampf(f->spread, 0.0f, 180.0f)), f->gravity, f->noise_scale);
			vec4_set(&p2, f->size, f->size_end, f->stretch, m3d_clampf(f->detail, 0.0f, 1.0f));
			vec4_set(&p3, (float)f->emit_from, (float)f->shape, f->contain ? 1.0f : 0.0f, f->color_random);
			vec4_set(&c0, f->color.x, f->color.y, f->color.z, m3d_clampf(f->density, 0.0f, 1.0f));
			vec4_set(&c1, f->color2.x, f->color2.y, f->color2.z, fmaxf(f->intensity, 0.0f));
			gs_effect_set_vec4(fx->fx_p0, &p0);
			gs_effect_set_vec4(fx->fx_p1, &p1);
			gs_effect_set_vec4(fx->fx_p2, &p2);
			gs_effect_set_vec4(fx->fx_p3, &p3);
			gs_effect_set_vec4(fx->fx_c0, &c0);
			gs_effect_set_vec4(fx->fx_c1, &c1);
			gs_set_cull_mode(GS_NEITHER);
			gs_blend_function_separate(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			gs_technique_begin(t_part);
			gs_technique_begin_pass(t_part, 0);
			gs_load_vertexbuffer(g_part_vb);
			gs_load_indexbuffer(g_part_ib);
			gs_draw(GS_TRIS, 0, (uint32_t)count * 6);
			gs_technique_end_pass(t_part);
			gs_technique_end(t_part);
		} else {
			if (!t_vol || !g_cube || !g_cube->num_meshes || !g_cube->meshes[0].vb)
				continue;
			vec4_set(&p0, (float)f->type, fmaxf(f->density, 0.0f), fmaxf(f->noise_scale, 0.01f), t);
			vec4_set(&p1, f->speed, m3d_clampf(f->detail, 0.0f, 1.0f), m3d_clampf(f->softness, 0.0f, 0.5f),
				 fmaxf(f->intensity, 0.0f));
			vec4_set(&p2, (float)vol_shape(it->prim), f->lit ? 1.0f : 0.0f, 0, 0);
			vec4_zero(&p3);
			vec4_set(&c0, f->color.x, f->color.y, f->color.z, 1);
			vec4_set(&c1, f->color2.x, f->color2.y, f->color2.z, 1);
			gs_effect_set_vec4(fx->fx_p0, &p0);
			gs_effect_set_vec4(fx->fx_p1, &p1);
			gs_effect_set_vec4(fx->fx_p2, &p2);
			gs_effect_set_vec4(fx->fx_p3, &p3);
			gs_effect_set_vec4(fx->fx_c0, &c0);
			gs_effect_set_vec4(fx->fx_c1, &c1);
			/* back faces only: every pixel of the box is marched once, also from inside */
			gs_set_cull_mode(GS_FRONT);
			gs_blend_function_separate(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			struct m3d_mesh *m = &g_cube->meshes[0];
			gs_technique_begin(t_vol);
			gs_technique_begin_pass(t_vol, 0);
			gs_load_vertexbuffer(m->vb);
			gs_load_indexbuffer(m->ib);
			gs_draw(GS_TRIS, 0, m->num_indices);
			gs_technique_end_pass(t_vol);
			gs_technique_end(t_vol);
		}
		if (draw_calls)
			(*draw_calls)++;
	}
	gs_set_cull_mode(GS_NEITHER);
	gs_effect_set_texture(fx->depth_tex, NULL);
}

void m3d_fxr_free(void)
{
	gs_vertexbuffer_destroy(g_part_vb);
	gs_indexbuffer_destroy(g_part_ib);
	gs_texture_destroy(g_noise);
	gs_texture_destroy(g_far_depth);
	g_part_vb = NULL;
	g_part_ib = NULL;
	g_noise = NULL;
	g_far_depth = NULL;
	m3d_asset_release(g_cube);
	g_cube = NULL;
}
