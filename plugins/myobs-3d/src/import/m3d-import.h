/*
 * myobs-3d model import entry points for the engine / editor.
 *
 *  - m3d_asset_register_builtin_loaders() (src/asset/loaders.c) registers "gltf;glb;obj" with
 *    m3d_asset_register_loader, so m3d_asset_load / the cache import those files with the
 *    default options (m3d_import_set_default_options).
 *  - m3d_import_load_asset: same with explicit options (up axis, unit scale, scale to fit).
 *  - m3d_import_job_*: loads + converts on a worker thread so the render thread never stalls
 *    (1M triangles: parse, normals, tangents, image decode all off-thread). Poll from any
 *    thread; the result is a finished m3d_asset (refs 1) ready for m3d_asset_upload.
 *  - m3d_import_add_scene_extras: cameras and KHR_lights_punctual lights of a glTF as scene
 *    nodes (the asset itself only carries meshes).
 *  - m3d_import_anim_*: glTF node TRS animation playback on an asset's nodes.
 */
#pragma once

#include "import.h"
#include "asset/asset.h"
#include "scene/scene.h"

#ifdef __cplusplus
extern "C" {
#endif

void m3d_import_set_default_options(const struct imp_options *opt);
void m3d_import_get_default_options(struct imp_options *opt);

/* NULL + *err (bfree) on failure. opt NULL = defaults. */
m3d_asset *m3d_import_load_asset(const char *path, const struct imp_options *opt, char **err);

/* Converts (and consumes pixel buffers / vertex arrays of) an imported scene. */
m3d_asset *m3d_import_scene_to_asset(struct imp_scene *scene);

/* ---- async ---- */
typedef struct m3d_import_job m3d_import_job;
m3d_import_job *m3d_import_job_start(const char *path, const struct imp_options *opt);
bool m3d_import_job_done(m3d_import_job *job);
float m3d_import_job_progress(m3d_import_job *job, const char **stage);
/* After done: the asset (ownership to caller, NULL on failure) and the error text (owned by the job). */
m3d_asset *m3d_import_job_take(m3d_import_job *job);
const char *m3d_import_job_error(m3d_import_job *job);
double m3d_import_job_ms(m3d_import_job *job); /* wall time of the load */
void m3d_import_job_destroy(m3d_import_job *job); /* cancels if running, joins */

/* ---- scene extras: cameras / lights as child nodes of parent (inside the scene lock).
 * Returns number of nodes added. Uses the same options as the asset so positions match. */
size_t m3d_import_add_scene_extras(m3d_scene *scene, m3d_id parent, const char *path, const struct imp_options *opt);

/* Same in two steps so the parse can run off the UI thread:
 *  - load (any thread): NULL when the file is not glTF or has no cameras / lights (cheap JSON check,
 *    so plain models cost almost nothing). Honours opt->import_cameras.
 *  - apply (locks the scene): cameras / lights become children of parent with their world transform
 *    relative to the import root baked (the asset's node hierarchy is not part of the scene graph),
 *    so moving / re-centering the model node moves them along. The first camera becomes active per
 *    opt->set_camera_active (scene had no camera, or the file has exactly one). */
typedef struct m3d_import_extras m3d_import_extras;
m3d_import_extras *m3d_import_extras_load(const char *path, const struct imp_options *opt);
size_t m3d_import_extras_apply(m3d_import_extras *x, m3d_scene *scene, m3d_id parent, m3d_id *first_camera);
void m3d_import_extras_free(m3d_import_extras *x);

/* ---- animation ---- */
typedef struct m3d_import_anim m3d_import_anim;
/* Loads the animations of a glTF (NULL if it has none). Node indices match the asset loaded
 * from the same path with the same options. */
m3d_import_anim *m3d_import_anim_load(const char *path, const struct imp_options *opt);
size_t m3d_import_anim_count(m3d_import_anim *a);
const char *m3d_import_anim_name(m3d_import_anim *a, size_t idx);
float m3d_import_anim_duration(m3d_import_anim *a, size_t idx);
/* Writes the pose at time t (seconds, looped if loop) into asset->nodes TRS. The caller then
 * recomputes world matrices (m3d_asset_finalize or the engine's node update). */
void m3d_import_anim_apply(m3d_import_anim *a, size_t idx, float t, bool loop, m3d_asset *asset);
void m3d_import_anim_free(m3d_import_anim *a);

#ifdef __cplusplus
}
#endif
