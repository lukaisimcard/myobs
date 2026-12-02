/*
 * myobs VFX 3D helpers shared by the 3D effect filters (3D Shapes, Depth 2.5D, Hologram,
 * Tunnel, Fold/Shatter, Stereo 3D):
 *  - presets (a combo that resets the look to defaults and applies "key=value;..." pairs)
 *  - a camera (perspective with sane near/far planes and a depth buffer friendly range)
 *  - a grid mesh (uv only, the vertex shader builds the shape) and simple VB helpers
 *  - a fake depth map (luma / alpha mask, blurred at low resolution)
 *  - test hooks: GPU timing log and frame dumps (env MYOBS_VFX3D_DUMP=<dir>)
 */
#pragma once

#include "vfx-common.h"

/* ---- presets ---------------------------------------------------------------------- */

struct vfx3d_preset {
	const char *name_key; /* locale key */
	const char *spec;     /* "key=value;key=value", values: number, true/false or text */
};

/* Adds the preset combo (setting "preset", 0 = Custom). The list is terminated by {NULL,NULL};
 * index i+1 is presets[i]. */
obs_property_t *vfx3d_add_presets(obs_properties_t *props, const struct vfx3d_preset *presets);

/* Call first thing in update: if "preset" changed since it was last applied, resets every
 * setting except preset/ar_* (audio) to its default and applies the preset spec. */
void vfx3d_apply_preset_if_changed(obs_data_t *s, const struct vfx3d_preset *presets);

/* ---- camera ----------------------------------------------------------------------- */

/* Perspective for a cx x cy target, pixel units, y down, +z away from the camera.
 * Returns the distance at which a cx x cy plane fills the view. dist_mul moves the camera
 * back (1 = fills). The model matrix stack is set so world (0,0,0) is dist_mul*d in front
 * of the camera. Pair with vfx3d_camera_end. */
float vfx3d_camera_begin(uint32_t cx, uint32_t cy, float fov_deg, float dist_mul);
void vfx3d_camera_end(void);

/* Rotation matrix (roll, then pitch, then yaw; degrees), times uniform scale */
void vfx3d_rot_matrix(struct matrix4 *m, float pitch, float yaw, float roll, float scale);

/* ---- meshes ----------------------------------------------------------------------- */

/* Grid of (nx+1)*(ny+1) vertices; points = (u, v, face, 0), tex0 = (u, v).
 * faces > 1 makes that many grids with face = 0..faces-1. Triangle list index buffer. */
struct vfx3d_mesh {
	gs_vertbuffer_t *vb;
	gs_indexbuffer_t *ib;
	uint32_t num_indices;
	uint32_t key; /* caller's cache key */
};

void vfx3d_mesh_grid(struct vfx3d_mesh *m, uint32_t nx, uint32_t ny, uint32_t faces, uint32_t flags);
/* Generic builder: n vertices with point (xyz), normal (xyz), tex0 (xy) and tex1 (xyzw)
 * arrays (normals / tex1 may be NULL, then zero). Copies the data. flags: 0 or GS_DYNAMIC (update
 * with gs_vertexbuffer_get_data + gs_vertexbuffer_flush). Vertex shaders cannot sample textures
 * in libobs (D3D11 binds textures to the pixel stage only), so per-frame geometry goes through
 * a dynamic buffer. */
void vfx3d_mesh_build(struct vfx3d_mesh *m, uint32_t n, const struct vec3 *pts, const struct vec3 *nrm,
		      const struct vec2 *uv, const struct vec4 *t1, const uint32_t *idx, uint32_t num_idx,
		      uint32_t flags);
void vfx3d_mesh_free(struct vfx3d_mesh *m);
void vfx3d_mesh_draw(struct vfx3d_mesh *m);

/* ---- fake depth ------------------------------------------------------------------- */

enum vfx3d_depth_src { VFX3D_DEPTH_LUMA, VFX3D_DEPTH_ALPHA, VFX3D_DEPTH_MIX, VFX3D_DEPTH_CENTER };

struct vfx3d_depth {
	gs_effect_t *effect;
	gs_texrender_t *tr_a, *tr_b;
	uint32_t w, h;
};

struct vfx3d_depth_params {
	int source;     /* enum vfx3d_depth_src */
	float blur;     /* 0..1 */
	float contrast; /* 0.2..4 */
	float bias;     /* -1..1 */
	bool invert;
	int res_div; /* 2..8: depth map is source / res_div */
};

bool vfx3d_depth_init(struct vfx3d_depth *d);
void vfx3d_depth_free(struct vfx3d_depth *d);
/* frees the depth targets' textures (hidden filter); call inside graphics */
void vfx3d_depth_release(struct vfx3d_depth *d);
/* Builds the depth map (r = depth 0 far .. 1 near, a = 1) from src (cx x cy). */
gs_texture_t *vfx3d_depth_build(struct vfx3d_depth *d, gs_texture_t *src, uint32_t cx, uint32_t cy,
				const struct vfx3d_depth_params *p);
void vfx3d_depth_add_properties(obs_properties_t *props);
void vfx3d_depth_defaults(obs_data_t *s);
void vfx3d_depth_read(struct vfx3d_depth_params *p, obs_data_t *s);

/* ---- test hooks ------------------------------------------------------------------- */

struct vfx3d_debug {
	bool on;
	float t;
	int next_dump;
	gs_timer_range_t *range[4];
	gs_timer_t *timer[4];
	bool pending[4];
	int slot;
	double sum_ms, max_ms;
	int samples;
	gs_stagesurf_t *stage;
	char *dir;
};

void vfx3d_debug_init(struct vfx3d_debug *d);
void vfx3d_debug_free(struct vfx3d_debug *d);
void vfx3d_debug_tick(struct vfx3d_debug *d, float seconds);
/* wrap the whole video_render body */
void vfx3d_debug_begin(struct vfx3d_debug *d);
void vfx3d_debug_end(struct vfx3d_debug *d, obs_source_t *filter, gs_texture_t *out, uint32_t cx, uint32_t cy);

/* small helpers */
static inline float vfx3d_hash(float x)
{
	float s = sinf(x * 12.9898f) * 43758.5453f;
	return s - floorf(s);
}

static inline void vfx3d_set_float(gs_effect_t *e, const char *name, float v)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p)
		gs_effect_set_float(p, v);
}

static inline void vfx3d_set_int(gs_effect_t *e, const char *name, int v)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p)
		gs_effect_set_int(p, v);
}

static inline void vfx3d_set_vec2(gs_effect_t *e, const char *name, float x, float y)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p) {
		struct vec2 v;
		vec2_set(&v, x, y);
		gs_effect_set_vec2(p, &v);
	}
}

static inline void vfx3d_set_vec3(gs_effect_t *e, const char *name, float x, float y, float z)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p) {
		struct vec3 v;
		vec3_set(&v, x, y, z);
		gs_effect_set_vec3(p, &v);
	}
}

static inline void vfx3d_set_vec4(gs_effect_t *e, const char *name, const struct vec4 *v)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p)
		gs_effect_set_vec4(p, v);
}

static inline void vfx3d_set_color(gs_effect_t *e, const char *name, long long c)
{
	struct vec4 v;
	vfx_color_from_int(&v, c);
	vfx3d_set_vec4(e, name, &v);
}

static inline void vfx3d_set_tex(gs_effect_t *e, const char *name, gs_texture_t *t)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p)
		gs_effect_set_texture(p, t);
}

static inline void vfx3d_set_matrix(gs_effect_t *e, const char *name, const struct matrix4 *m)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p)
		gs_effect_set_matrix4(p, m);
}

/* Adds a float slider with a suffix */
obs_property_t *vfx3d_slider(obs_properties_t *props, const char *key, const char *text_key, double min,
			     double max, double step, const char *suffix);

/* Draws a full-target quad (0,0)-(cx,cy) with the given effect technique (ortho set). */
void vfx3d_fullscreen(gs_effect_t *e, const char *technique, uint32_t cx, uint32_t cy);
