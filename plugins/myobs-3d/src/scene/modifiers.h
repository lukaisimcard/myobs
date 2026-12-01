/*
 * myobs-3d modifier stack: non-destructive mesh modifiers on mesh nodes (Blender style).
 *
 * Each mesh node has an ordered DARRAY of struct m3d_modifier (scene.h: m3d_mesh_data.modifiers).
 * The stack is evaluated on the CPU into a geometry-only asset (one mesh, submesh material indices
 * still point into the base asset's materials). The renderer caches the result per node and per
 * mode (viewport / render) keyed by m3d_modifiers_hash(), so a static scene evaluates once and then
 * costs nothing. Only an enabled Wave modifier makes the result time dependent (dynamic).
 *
 * "Apply" bakes geometry into a hidden first modifier of type M3D_MOD_BAKED that replaces the base
 * geometry (the base asset / primitive still supplies the materials). It is saved with the scene.
 *
 * Every field is used by some types only; unused fields keep their defaults.
 */
#pragma once

#include "scene.h"
#include "../asset/asset.h"

#ifdef __cplusplus
extern "C" {
#endif

enum m3d_modifier_type {
	M3D_MOD_BAKED = 0, /* applied geometry, always first, not user-addable */
	M3D_MOD_MIRROR,
	M3D_MOD_ARRAY,
	M3D_MOD_SUBSURF,
	M3D_MOD_SOLIDIFY,
	M3D_MOD_BEVEL,
	M3D_MOD_DISPLACE,
	M3D_MOD_SMOOTH,
	M3D_MOD_DECIMATE,
	M3D_MOD_SIMPLE_DEFORM,
	M3D_MOD_WAVE,
	M3D_MOD_COUNT
};

/* baked geometry (object space) */
struct m3d_mod_bake {
	struct m3d_vertex *verts;
	uint32_t num_verts;
	uint32_t *indices;
	uint32_t num_indices;
	struct m3d_submesh *subs; /* material = index into the base asset materials */
	uint32_t num_subs;
};

struct m3d_modifier {
	int type;           /* enum m3d_modifier_type */
	bool enabled;       /* show in the render (OBS output, render preview) */
	bool show_viewport; /* show in the editor viewport */
	bool expanded;      /* UI: params visible */

	int axes;          /* mirror: bit 0 X, 1 Y, 2 Z */
	float merge;       /* mirror: merge distance at the plane */
	int count;         /* array: copies (>= 1) */
	float offset[3];   /* array: relative offset (fraction of the bounds size) */
	m3d_id object;     /* array: offset object (0 = none), its transform relative to this node is applied per copy */
	int levels;        /* subsurf: viewport levels 0..3 */
	int render_levels; /* subsurf: render levels 0..3 */
	float thickness;   /* solidify */
	float shell_offset;/* solidify: -1 inside .. 1 outside */
	float width;       /* bevel: width; wave: wavelength */
	int segments;      /* bevel: 1..8 */
	float angle;       /* bevel: limit angle; smooth: auto-smooth angle; simple deform: twist/bend angle (degrees) */
	int mode;          /* displace: 0 noise 1 texture; smooth: 0 by angle 1 weighted (face area);
			    * simple deform: 0 twist 1 bend 2 taper 3 stretch; wave: 0 radial 1 along X 2 along Z */
	int axis;          /* simple deform: 0 X 1 Y 2 Z */
	int direction;     /* displace / wave: 0 X 1 Y 2 Z 3 normal */
	float strength;    /* displace: strength; wave: height */
	float scale;       /* displace: noise size (meters) / texture uv scale */
	float midlevel;    /* displace: value with no displacement */
	char *texture;     /* displace: image path */
	float factor;      /* simple deform: taper / stretch factor */
	float ratio;       /* decimate: 0..1 kept triangles */
	float speed;       /* wave: wavelengths per second */
	struct m3d_mod_bake *bake; /* M3D_MOD_BAKED */
};

const char *m3d_modifier_type_name(int type); /* "mirror", ... (saved) */
const char *m3d_modifier_type_label(int type); /* "Mirror", ... (UI) */
int m3d_modifier_type_from_name(const char *name); /* -1 if unknown */

void m3d_modifier_default(struct m3d_modifier *m, int type);
void m3d_modifier_copy(struct m3d_modifier *dst, const struct m3d_modifier *src);
void m3d_modifier_free(struct m3d_modifier *m);

/* whole stack of a mesh node */
void m3d_mesh_modifiers_free(struct m3d_mesh_data *md);
void m3d_mesh_modifiers_copy(struct m3d_mesh_data *dst, const struct m3d_mesh_data *src);
obs_data_array_t *m3d_mesh_modifiers_save(const struct m3d_mesh_data *md); /* caller releases */
void m3d_mesh_modifiers_load(struct m3d_mesh_data *md, obs_data_array_t *arr); /* replaces the stack */

/* stack state for one mode (viewport = editor viewport, else render) */
bool m3d_modifiers_active(const struct m3d_mesh_data *md, bool viewport);
bool m3d_modifiers_dynamic(const struct m3d_mesh_data *md, bool viewport); /* an enabled Wave */
/* cache key: params, base asset, offset object transform and time (only when dynamic). Scene locked. */
uint64_t m3d_modifiers_hash(m3d_scene *s, struct m3d_node *n, const m3d_asset *base, bool viewport, double time);

/* Evaluates the stack (scene locked, any thread). only >= 0: the bake plus modifier `only` alone
 * (used by Apply). Returns a new geometry-only asset (refs 1, no materials) or NULL if empty. */
m3d_asset *m3d_modifiers_evaluate(m3d_scene *s, struct m3d_node *n, const m3d_asset *base, bool viewport,
				  double time, int only);
/* Bakes modifier `index` into the mesh (Blender "Apply"): base (+ bake) + that modifier becomes the
 * new bake, the modifier is removed. Scene locked. base = m3d_node_asset(n, false). */
bool m3d_modifiers_apply(m3d_scene *s, struct m3d_node *n, const m3d_asset *base, int index);

/* number of stack evaluations since load (tests: static scenes must not re-evaluate) */
long m3d_modifiers_eval_count(void);
/* seconds clock used by animated modifiers */
double m3d_modifiers_time(void);

#ifdef __cplusplus
}
#endif
