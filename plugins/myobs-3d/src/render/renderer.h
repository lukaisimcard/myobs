/* myobs-3d renderer internals */
#pragma once

#include "myobs3d.h"
#include "scene/m3d-math.h"

#ifdef __cplusplus
extern "C" {
#endif

/* shared effect (graphics thread). Loaded on first use. */
gs_effect_t *m3d_render_effect(void);
void m3d_render_module_free(void); /* module unload */

/* deferred GPU frees (node runtime data dropped from any thread) */
void m3d_render_node_rt_free(struct m3d_node *n);
void m3d_render_collect_garbage(void);

/* overlays (overlays.c), graphics thread, inside the scene pass */
struct m3d_overlay_ctx {
	m3d_scene *s;
	const struct m3d_view *v;
	uint32_t w, h;
	uint32_t flags;
	const m3d_id *selected;
	size_t num_selected;
};
void m3d_overlays_draw_scene(const struct m3d_overlay_ctx *c);     /* grid, icons, selection (scene locked) */
void m3d_overlays_draw_axes(const struct m3d_view *v, uint32_t w, uint32_t h); /* corner gizmo */
void m3d_overlays_free(void);

/* source layer helper for the renderer and the picker: layer aspect (h / w), 9/16 if unknown */
float m3d_layer_aspect(struct m3d_node *n);

/* layer world matrix (unit quad -0.5..0.5 on XY scaled to width x height, billboard applied) */
void m3d_layer_matrix(struct m3d_node *n, const struct m3d_view *v, struct matrix4 *out);

/* mesh node -> asset (render/pick); returns borrowed pointer or NULL (still loading) */
m3d_asset *m3d_node_asset(struct m3d_node *n, bool async);
/* modifier stack result of a mesh node (cached, geometry only: submesh materials index into base).
 * Returns base when the node has no active modifiers. Scene locked. viewport = editor settings. */
m3d_asset *m3d_node_geometry(m3d_scene *s, struct m3d_node *n, m3d_asset *base, bool viewport, bool *dynamic);

/* effect params cache */
struct m3d_fx {
	gs_effect_t *e;
	gs_eparam_t *world, *nrm, *vp, *cam_pos;
	gs_eparam_t *base_color, *base_tex, *nrm_tex, *mat_par, *mat_par2, *emissive, *uv_par;
	gs_eparam_t *em_tex, *mr_tex, *mat_par3;
	gs_eparam_t *l_pos, *l_dir, *l_col, *l_par, *light_count, *ambient, *fog_col, *fog_par;
	gs_eparam_t *sh_tex0, *sh_tex1, *sh_vp0, *sh_vp1, *sh_par0, *sh_par1;
	gs_eparam_t *image, *bg_top, *bg_bottom, *texel, *line_color;
	/* effects (fx-render.c) */
	gs_eparam_t *depth_tex, *noise_tex, *fx_inv, *fx_fwd, *fx_cr, *fx_cu, *fx_p0, *fx_p1, *fx_p2, *fx_p3, *fx_c0,
		*fx_c1;
};
struct m3d_fx *m3d_fx(void);

/* effect volumes / particle emitters collected for one frame (mesh nodes with fx.type != NONE) */
struct m3d_fx_item {
	struct matrix4 world;
	struct m3d_fxdata fx;
	int prim;    /* volume shape: cube (box), sphere, cylinder-like */
	float depth; /* view distance, back to front */
	m3d_id id;
};
/* draws the items (sorted back to front in place) over the current target. depth = R32F view depth of the
 * opaque scene (NULL = nothing in front). Light / ambient params must already be set. */
void m3d_fxr_render(struct m3d_fx *fx, struct m3d_fx_item *items, size_t n, const struct m3d_view *v,
		    gs_texture_t *depth, double time, uint32_t *draw_calls);
gs_texture_t *m3d_fxr_far_depth(void);
void m3d_fxr_free(void);

/* D3D11 HLSL reads matrices column-major and libobs uploads them as-is (it transposes only its own ViewProj),
 * so custom float4x4 params are transposed here for mul(float4(p, 1), M) row-vector math. */
static inline void m3d_set_mat(gs_eparam_t *p, const struct matrix4 *m)
{
	struct matrix4 t;
	matrix4_transpose(&t, m);
	gs_effect_set_matrix4(p, &t);
}

#ifdef __cplusplus
}
#endif
