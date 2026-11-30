/* internal helpers shared by the myobs-3d importers */
#pragma once

#include "import.h"

#include <util/bmem.h>
#include <util/dstr.h>
#include <util/base.h>

#define IMP_LOG(level, fmt, ...) blog(level, "[myobs-3d import] " fmt, ##__VA_ARGS__)

/* encoded bytes for embedded images, set by loaders before imp_decode_images */
struct imp_image_src {
	const uint8_t *data; /* not owned, NULL: load scene->images[i].path */
	size_t size;
};

struct imp_ctx {
	struct imp_image_src *image_srcs; /* num_images entries or NULL */
	struct imp_scene *scene;
	const struct imp_options *opt;
	struct imp_progress *prog;
	struct dstr warnings;
	char *error;
	char *base_dir; /* directory of the source file, with trailing slash */
};

void imp_warn(struct imp_ctx *ctx, const char *fmt, ...);
void imp_fail(struct imp_ctx *ctx, const char *fmt, ...);
bool imp_cancelled(struct imp_ctx *ctx);
void imp_set_progress(struct imp_ctx *ctx, const char *stage, float p);

char *imp_strdup(const char *s);
char *imp_join_path(const char *dir, const char *rel); /* handles %20 and absolute rel */
double imp_now_ms(void);

/* loaders, fill ctx->scene; return false on failure (ctx->error set) */
bool imp_load_gltf(struct imp_ctx *ctx, const char *path);
bool imp_load_obj(struct imp_ctx *ctx, const char *path);

/* geometry helpers */
void imp_prim_compute_bounds(struct imp_primitive *p);
/* expand to unindexed vertices with face normals (glTF rule when NORMAL is missing) */
void imp_prim_flat_normals(struct imp_primitive *p);
/* area weighted smooth normals over vertices (keeps indexing) */
void imp_prim_smooth_normals(struct imp_primitive *p);
void imp_prim_gen_tangents(struct imp_primitive *p);
void imp_prim_free(struct imp_primitive *p);

/* images: decode all scene images in parallel (pixels/width/height) */
void imp_decode_images(struct imp_ctx *ctx);

/* math (column-major 4x4) */
void imp_mat4_identity(float m[16]);
void imp_mat4_mul(float out[16], const float a[16], const float b[16]);
void imp_mat4_from_trs(float m[16], const float t[3], const float r[4], const float s[3]);
void imp_mat4_decompose(const float m[16], float t[3], float r[4], float s[3]);
void imp_mat4_point(const float m[16], const float p[3], float out[3]);
void imp_quat_normalize(float q[4]);
void imp_quat_slerp(float out[4], const float a[4], const float b[4], float t);

void imp_node_init(struct imp_node *n);
void imp_tex_ref_init(struct imp_tex_ref *r);
void imp_material_init(struct imp_material *m);
