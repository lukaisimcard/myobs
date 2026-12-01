/*
 * myobs-3d model import (glTF 2.0 / GLB via cgltf, Wavefront OBJ + MTL).
 *
 * The importer produces a CPU-side scene (struct imp_scene) on any thread.
 * Nothing here touches the graphics context, so loading can run on a worker
 * thread (imp_job_*). GPU upload happens later on the graphics thread in
 * small chunks (see import-upload.h).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IMP_NONE (-1)

/* ------------------------------------------------------------------ */
/* options                                                             */

enum imp_up_axis {
	IMP_UP_Y = 0, /* glTF convention, file is Y-up (default) */
	IMP_UP_Z = 1, /* file is Z-up (Blender / CAD exports): rotate -90 deg about X to Y-up */
};

struct imp_options {
	enum imp_up_axis up_axis; /* up axis of the file, the result is always Y-up */
	float scale;              /* unit scale applied to the root (1 = file units, 0.01 = cm to m) */
	bool scale_to_fit;        /* rescale + recenter so the largest extent == fit_size */
	float fit_size;           /* default 2 */
	bool center_on_floor;     /* with scale_to_fit: put the bottom of the bounds on y=0 */
	bool flip_v;              /* OBJ: flip texture V (OBJ uses bottom-left origin), default true */
	bool generate_tangents;   /* compute tangents when a normal map is used and TANGENT is missing */
	bool load_textures;       /* decode images (false: only paths, for quick tests) */
	bool import_cameras;      /* scene extras: glTF cameras become camera nodes, default true */
	bool set_camera_active;   /* scene extras: first imported camera becomes the active camera when the
				   * scene has none or the file has exactly one camera, default true */
};

void imp_options_default(struct imp_options *opt);

/* glTF only, cheap JSON parse (no buffers): number of nodes carrying a camera or light, -1 on error. */
int imp_gltf_count_extras(const char *path, int *num_cameras);

/* ------------------------------------------------------------------ */
/* textures                                                            */

enum imp_wrap { IMP_WRAP_REPEAT = 0, IMP_WRAP_CLAMP, IMP_WRAP_MIRROR };
enum imp_filter { IMP_FILTER_LINEAR = 0, IMP_FILTER_NEAREST };

struct imp_image {
	char *name;
	char *path;      /* resolved file path (NULL for embedded) */
	uint8_t *pixels; /* RGBA8, top row first, w*h*4 bytes (NULL when decode failed) */
	uint32_t width, height;
	bool srgb;       /* used as color (base color / emissive): sample as sRGB */
	bool has_alpha;  /* any pixel alpha < 255 */
	bool decoded;
};

struct imp_texture {
	int image; /* index into scene->images */
	enum imp_wrap wrap_s, wrap_t;
	enum imp_filter mag_filter, min_filter;
	bool mipmaps;
};

/* KHR_texture_transform: uv' = T * R * S * uv */
struct imp_tex_ref {
	int texture;  /* index into scene->textures, IMP_NONE if absent */
	int texcoord; /* uv set (only 0 is uploaded, other sets fall back to 0) */
	float scale;  /* normal scale or occlusion strength */
	bool has_transform;
	float offset[2], uv_scale[2], rotation;
};

/* ------------------------------------------------------------------ */
/* materials                                                           */

enum imp_alpha_mode { IMP_ALPHA_OPAQUE = 0, IMP_ALPHA_MASK, IMP_ALPHA_BLEND };

struct imp_material {
	char *name;
	float base_color[4]; /* linear RGBA */
	float metallic, roughness;
	float emissive[3]; /* linear, already multiplied by KHR_materials_emissive_strength */
	struct imp_tex_ref base_color_tex;
	struct imp_tex_ref metal_rough_tex; /* G = roughness, B = metallic */
	struct imp_tex_ref normal_tex;
	struct imp_tex_ref occlusion_tex; /* R = occlusion */
	struct imp_tex_ref emissive_tex;
	enum imp_alpha_mode alpha_mode;
	float alpha_cutoff;
	bool double_sided;
	bool unlit; /* KHR_materials_unlit */
	/* OBJ legacy extras (also mapped to PBR above) */
	float ambient[3], specular[3], shininess;
};

/* ------------------------------------------------------------------ */
/* geometry                                                            */

struct imp_vertex {
	float pos[3];
	float normal[3];
	float uv[2];
	float tangent[4]; /* xyz + handedness w (+1/-1) */
};

struct imp_primitive {
	struct imp_vertex *verts;
	uint32_t num_verts;
	uint32_t *indices; /* triangle list */
	uint32_t num_indices;
	uint32_t *colors;   /* optional COLOR_0 as RGBA8 (r in low byte), NULL if absent */
	uint16_t *joints;   /* optional JOINTS_0 x4 per vertex (skinning data, see skins) */
	float *weights;     /* optional WEIGHTS_0 x4 per vertex */
	int material;       /* IMP_NONE: default material */
	bool has_tangents;
	float bmin[3], bmax[3];
};

struct imp_mesh {
	char *name;
	struct imp_primitive *prims;
	size_t num_prims;
};

/* ------------------------------------------------------------------ */
/* scene graph                                                         */

enum imp_camera_type { IMP_CAMERA_PERSPECTIVE = 0, IMP_CAMERA_ORTHO };

struct imp_camera {
	char *name;
	enum imp_camera_type type;
	float yfov;        /* radians (perspective) */
	float aspect;      /* 0 = viewport */
	float xmag, ymag;  /* ortho half extents */
	float znear, zfar; /* zfar 0 = infinite */
};

enum imp_light_type { IMP_LIGHT_DIRECTIONAL = 0, IMP_LIGHT_POINT, IMP_LIGHT_SPOT };

struct imp_light {
	char *name;
	enum imp_light_type type;
	float color[3];
	float intensity; /* candela (point/spot) or lux (directional) as in KHR_lights_punctual */
	float range;     /* 0 = infinite */
	float inner_cone, outer_cone; /* radians */
};

struct imp_node {
	char *name;
	int parent; /* IMP_NONE for roots */
	int *children;
	size_t num_children;
	/* local transform, always decomposed (matrices are decomposed on import) */
	float t[3];
	float r[4]; /* quaternion x y z w */
	float s[3];
	float world[16]; /* column-major world matrix (rest pose), filled by imp_scene_update_world */
	int mesh;   /* IMP_NONE or index */
	int camera; /* IMP_NONE or index */
	int light;  /* IMP_NONE or index */
	int skin;   /* IMP_NONE or index */
};

struct imp_skin {
	char *name;
	int *joints; /* node indices */
	float *inverse_bind; /* 16 floats per joint, column-major */
	size_t num_joints;
	int skeleton;
};

/* ------------------------------------------------------------------ */
/* animation                                                           */

enum imp_anim_path { IMP_ANIM_T = 0, IMP_ANIM_R, IMP_ANIM_S, IMP_ANIM_WEIGHTS };
enum imp_interp { IMP_INTERP_LINEAR = 0, IMP_INTERP_STEP, IMP_INTERP_CUBIC };

struct imp_anim_channel {
	int node;
	enum imp_anim_path path;
	enum imp_interp interp;
	float *times; /* seconds, ascending */
	float *values; /* components (3 or 4) per key, x3 for CUBIC (in-tangent, value, out-tangent) */
	size_t num_keys;
	int components;
};

struct imp_animation {
	char *name;
	struct imp_anim_channel *channels;
	size_t num_channels;
	float duration; /* seconds */
};

/* ------------------------------------------------------------------ */
/* scene                                                               */

struct imp_stats {
	double parse_ms;   /* file read + parse */
	double geometry_ms; /* vertex building, normals, tangents */
	double images_ms;   /* image decode */
	double total_ms;
	uint64_t triangles;
	uint64_t vertices;
};

struct imp_scene {
	char *source_path;
	char *format; /* "gltf", "glb", "obj" */

	struct imp_node *nodes;
	size_t num_nodes;
	int *roots;
	size_t num_roots;

	struct imp_mesh *meshes;
	size_t num_meshes;
	struct imp_material *materials;
	size_t num_materials;
	struct imp_texture *textures;
	size_t num_textures;
	struct imp_image *images;
	size_t num_images;
	struct imp_camera *cameras;
	size_t num_cameras;
	struct imp_light *lights;
	size_t num_lights;
	struct imp_skin *skins;
	size_t num_skins;
	struct imp_animation *animations;
	size_t num_animations;

	/* world-space bounds of the rest pose after options (axis, scale, fit) */
	float bmin[3], bmax[3];

	/* the transform applied for up-axis/scale/fit lives in the synthetic root
	 * node (index root_node), so the original hierarchy is kept intact */
	int root_node;

	char *warnings; /* newline separated, NULL if none */
	struct imp_stats stats;
};

/* Synchronous load (any thread). Returns NULL on failure with *error set
 * (bfree it). Warnings are logged and kept in scene->warnings. */
struct imp_scene *imp_load_file(const char *path, const struct imp_options *opt, char **error);
void imp_scene_free(struct imp_scene *scene);

/* true if the extension is one we can import (.gltf .glb .obj) */
bool imp_is_supported_file(const char *path);

/* Recompute node world matrices from local TRS (rest pose or after sampling). */
void imp_scene_update_world(struct imp_scene *scene);

/* ------------------------------------------------------------------ */
/* animation playback helpers                                          */

/* Sample one animation at time t (seconds; looped when loop is true) and
 * write the animated TRS into out_nodes (array of num_nodes nodes, usually a
 * copy of scene->nodes). Untouched channels keep their values. */
void imp_anim_sample(const struct imp_animation *anim, float t, bool loop, struct imp_node *out_nodes,
		     size_t num_nodes);

/* ------------------------------------------------------------------ */
/* asynchronous load on a worker thread                                */

enum imp_job_state { IMP_JOB_RUNNING = 0, IMP_JOB_DONE, IMP_JOB_FAILED, IMP_JOB_CANCELLED };

typedef struct imp_job imp_job_t;

imp_job_t *imp_job_start(const char *path, const struct imp_options *opt);
enum imp_job_state imp_job_state(imp_job_t *job);
/* stage text for UI ("parsing", "geometry", "images"), progress 0..1 */
float imp_job_progress(imp_job_t *job, const char **stage);
/* After DONE/FAILED: take ownership of the scene (NULL if failed) and/or the error. */
struct imp_scene *imp_job_take_scene(imp_job_t *job);
const char *imp_job_error(imp_job_t *job);
/* Cancels (if running) and frees; safe to call at any time, joins the thread. */
void imp_job_destroy(imp_job_t *job);

/* ------------------------------------------------------------------ */
/* internal helpers shared by the loaders                              */

struct imp_progress {
	volatile long *cancel;
	volatile float *progress;
	const char *volatile *stage;
};

struct imp_scene *imp_load_file_ex(const char *path, const struct imp_options *opt, char **error,
				   struct imp_progress *prog);

#ifdef __cplusplus
}
#endif
