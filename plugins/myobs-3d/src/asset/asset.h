/*
 * myobs-3d assets: imported models (meshes, materials, textures, node hierarchy).
 *
 * The import lane fills loaders (src/asset/loaders.c: m3d_asset_register_builtin_loaders) that
 * parse a file into a CPU-side m3d_asset. The engine owns the cache and the GPU side.
 *
 * Coordinates as in scene.h: right-handed, +Y up, meters, counter-clockwise front faces
 * (glTF). Loaders convert other conventions (e.g. Z-up OBJ/FBX/STL) when the format says so.
 * All memory in an asset is bmalloc/bzalloc'd; m3d_asset_free() bfree's every pointer below.
 */
#pragma once

#include <obs.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Plain floats (not libobs vec3, which is 16 byte SIMD) so loaders can fill them directly. */
struct m3d_vertex {
	float pos[3];
	float normal[3];  /* unit length; m3d_asset_compute_normals() fills missing ones */
	float uv[2];      /* (0,0) = top-left of the image, as glTF */
	float tangent[4]; /* xyz + w handedness (+1/-1); only used if mesh->has_tangents */
};

struct m3d_submesh {
	uint32_t first_index; /* into m3d_mesh.indices */
	uint32_t num_indices; /* multiple of 3, triangle list */
	int material;         /* index into m3d_asset.materials, -1 = default material */
};

struct m3d_mesh {
	char *name;
	struct m3d_vertex *verts;
	uint32_t num_verts;
	uint32_t *indices;
	uint32_t num_indices;
	struct m3d_submesh *subs;
	uint32_t num_subs;
	bool has_tangents;
	float aabb_min[3], aabb_max[3]; /* m3d_asset_finalize() fills */

	/* GPU, created once on the graphics thread by the engine */
	gs_vertbuffer_t *vb;
	gs_indexbuffer_t *ib;
};

/* A texture is a file path, encoded image bytes (png/jpg/... as in a .glb) or raw RGBA8. */
struct m3d_texture {
	char *path;          /* absolute file path, or NULL */
	uint8_t *data;       /* encoded file bytes, or NULL */
	size_t data_size;
	char *mime;          /* e.g. "image/png" (hint for data), may be NULL */
	uint8_t *rgba;       /* raw pixels, width*height*4, or NULL */
	uint32_t width, height;
	bool srgb;           /* color texture (base color / emissive) */

	/* engine: decoded pixels (format of rgba when not RGBA8, 0 = GS_RGBA) and GPU texture */
	int gs_format;
	uint8_t *mips;        /* engine: mip levels 1..n-1 packed (4 bytes per pixel formats), or NULL */
	uint32_t num_levels;  /* engine: levels incl. level 0 (0/1 = no mips) */
	gs_texture_t *tex;
	bool failed;
};

struct m3d_asset_material {
	char *name;
	float base_color[4];
	int base_tex;      /* index into textures, -1 = none */
	float metallic, roughness;
	int mr_tex;        /* glTF metallic(b)/roughness(g), -1 = none (not used by the shader yet) */
	int normal_tex;    /* -1 = none */
	float normal_scale;
	float emissive[3];
	int emissive_tex;  /* -1 = none */
	int alpha_mode;    /* enum m3d_alpha_mode */
	float alpha_cutoff;
	bool double_sided;
	bool unlit;
};

struct m3d_asset_node {
	char *name;
	int parent;           /* index into nodes, -1 = root */
	float translation[3];
	float rotation[4];    /* quaternion x y z w */
	float scale[3];
	int mesh;             /* index into meshes, -1 = none */
	/* engine: world matrix inside the asset, filled by m3d_asset_finalize */
	float world[16];      /* row-vector convention, rows x y z t */
};

typedef struct m3d_asset {
	volatile long refs;
	char *path;
	struct m3d_mesh *meshes;
	uint32_t num_meshes;
	struct m3d_asset_material *materials;
	uint32_t num_materials;
	struct m3d_texture *textures;
	uint32_t num_textures;
	/* If num_nodes == 0 every mesh is drawn once with identity transform. Parents come before
	 * their children is NOT required. */
	struct m3d_asset_node *nodes;
	uint32_t num_nodes;
	float aabb_min[3], aabb_max[3]; /* whole asset in asset space, finalize fills */
	bool gpu_ready;
	bool is_placeholder; /* loader missing / failed: a cube stands in */
} m3d_asset;

/* ---- loading ---- */

/* Loader: parse path into a new asset (refs 1), or NULL with *err = bstrdup(message). */
typedef m3d_asset *(*m3d_asset_loader_fn)(const char *path, char **err);

/* exts: ';' separated lower-case extensions without dot, e.g. "gltf;glb" */
void m3d_asset_register_loader(const char *exts, m3d_asset_loader_fn fn);
/* Defined in loaders.c (import lane): registers every built-in format loader. */
void m3d_asset_register_builtin_loaders(void);
/* Dispatches by extension. No loader: returns a placeholder cube and sets *err. Does not cache. */
m3d_asset *m3d_asset_load(const char *path, char **err);
/* ';' separated list of supported extensions, for file dialogs (static string) */
const char *m3d_asset_supported_exts(void);

/* ---- building helpers for loaders ---- */
m3d_asset *m3d_asset_create(void); /* empty, refs 1 */
/* Fills missing normals (all zero) with smooth area-weighted normals. */
void m3d_asset_compute_normals(struct m3d_mesh *mesh);
/* Computes tangents from uvs (sets has_tangents). */
void m3d_asset_compute_tangents(struct m3d_mesh *mesh);
/* Bounds, node world matrices, defaults a missing submesh (whole mesh, material 0/-1).
 * m3d_asset_load calls it after the loader, loaders do not have to. */
void m3d_asset_finalize(m3d_asset *a);
void m3d_material_init_asset(struct m3d_asset_material *m); /* glTF defaults */
/* Built-in primitive (enum m3d_primitive) as an asset with one mesh. */
m3d_asset *m3d_asset_create_primitive(int prim, int segments);

/* ---- lifetime / cache (any thread) ---- */
void m3d_asset_addref(m3d_asset *a);
void m3d_asset_release(m3d_asset *a); /* frees GPU objects inside the graphics context */
void m3d_asset_free(m3d_asset *a);    /* direct free, refcount ignored (loaders on error) */

/* Shared cache keyed by absolute path (all scenes). Loads synchronously on first use.
 * Returns a new reference or NULL (placeholder is returned instead of NULL on failure). */
m3d_asset *m3d_asset_cache_get(const char *path);
/* Non-blocking variant for the render thread: returns NULL while a background thread loads it. */
m3d_asset *m3d_asset_cache_get_async(const char *path);
/* Primitive from the cache ("prim:<name>:<segments>") */
m3d_asset *m3d_asset_cache_primitive(int prim, int segments);
/* Image file -> texture (graphics thread, cached by path, mipmapped). NULL if it fails. Not a new ref. */
gs_texture_t *m3d_texture_cache_get(const char *path);
/* Drops a path from the cache so the next get reloads it (file changed). */
void m3d_asset_cache_invalidate(const char *path);
void m3d_asset_cache_free(void); /* module unload */
/* Frees cached models that nothing has used for a while (rate limited, call often, e.g. each frame). */
void m3d_asset_cache_trim(void);
/* Frees every cached image texture (graphics thread). Used when no 3D scene is on screen: the next frame that
 * needs one loads it again from its file. */
void m3d_texture_cache_clear(void);
/* Same without the rate limit at the given os_gettime_ns() time (tests), and the number of cached models. */
void m3d_asset_cache_trim_now(uint64_t now);
size_t m3d_asset_cache_models(void);

/* Graphics thread: creates vb/ib/textures once. */
void m3d_asset_upload(m3d_asset *a);

#ifdef __cplusplus
}
#endif
