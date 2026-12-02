/*
 * myobs-3d data model: scene graph, materials, environment, (de)serialization.
 *
 * Conventions (same as glTF):
 *  - right-handed, +Y up, +X right, -Z forward. Units are meters.
 *  - cameras and spot/directional lights look down their local -Z axis, +Y is up.
 *  - matrices are libobs struct matrix4 with the row-vector convention used by libobs shaders:
 *    p_world = p_local * M (rows x,y,z are the scaled axes, row t is the translation),
 *    world = local * parent_world, view_proj = view * proj (D3D clip depth 0..1).
 *  - rotation is stored as a unit quaternion. Euler helpers use degrees, order "YXZ":
 *    roll (z) is applied first, then pitch (x), then yaw (y)  ->  q = qy * qx * qz.
 *
 * Threading: every scene access (read or write) goes inside m3d_scene_lock/unlock (recursive
 * mutex). The renderer locks while it builds its draw list. After you change node fields
 * directly, call m3d_scene_changed(); the "changed" signal fires on unlock (outside the mutex).
 */
#pragma once

#include <obs.h>
#include <util/darray.h>
#include <util/threading.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <graphics/quat.h>
#include <graphics/matrix4.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t m3d_id; /* 0 = none, ids are stable for the lifetime of the scene and saved */

enum m3d_node_kind {
	M3D_NODE_EMPTY = 0,
	M3D_NODE_MESH = 1,   /* primitive or imported asset */
	M3D_NODE_LAYER = 2,  /* OBS source shown on a plane */
	M3D_NODE_LIGHT = 3,
	M3D_NODE_CAMERA = 4,
	M3D_NODE_KIND_COUNT
};

enum m3d_primitive {
	M3D_PRIM_ASSET = 0, /* mesh.asset_path */
	M3D_PRIM_CUBE,      /* 1 x 1 x 1 centered */
	M3D_PRIM_SPHERE,    /* diameter 1 */
	M3D_PRIM_PLANE,     /* 1 x 1 on XZ, normal +Y */
	M3D_PRIM_CYLINDER,  /* diameter 1, height 1, axis Y */
	M3D_PRIM_CONE,      /* base diameter 1, height 1, apex +Y */
	M3D_PRIM_TORUS,     /* outer diameter 1, tube 0.25, axis Y */
	M3D_PRIM_COUNT
};

enum m3d_alpha_mode { M3D_ALPHA_OPAQUE = 0, M3D_ALPHA_MASK = 1, M3D_ALPHA_BLEND = 2 };

enum m3d_light_type { M3D_LIGHT_DIRECTIONAL = 0, M3D_LIGHT_POINT = 1, M3D_LIGHT_SPOT = 2 };

enum m3d_projection { M3D_PROJ_PERSPECTIVE = 0, M3D_PROJ_ORTHO = 1 };

enum m3d_bg_mode { M3D_BG_COLOR = 0, M3D_BG_GRADIENT = 1, M3D_BG_SOURCE = 2, M3D_BG_NONE = 3 /* transparent */ };

enum m3d_fog_mode { M3D_FOG_OFF = 0, M3D_FOG_LINEAR = 1, M3D_FOG_EXP = 2, M3D_FOG_EXP2 = 3 };

enum m3d_aa_mode { M3D_AA_NONE = 0, M3D_AA_FXAA = 1, M3D_AA_SSAA2 = 2 /* 2x2 supersampling */ };

/* colors are linear-ish 0..1 floats (rgb or rgba), as edited (no sRGB conversion is done) */
struct m3d_material {
	struct vec4 base_color;  /* rgba, default 0.8 0.8 0.8 1 */
	char *base_tex;          /* image file path or NULL */
	char *normal_tex;        /* tangent-space normal map path or NULL */
	float normal_scale;      /* 1 */
	float metallic;          /* 0 */
	float roughness;         /* 0.5 */
	struct vec3 emissive;    /* rgb, 0 */
	float emissive_strength; /* 1 */
	int alpha_mode;          /* enum m3d_alpha_mode */
	float alpha_cutoff;      /* 0.5 */
	bool double_sided;
	bool unlit; /* no lighting, base color * texture only */
};

/* ---- effects (fx): a mesh with an effect is not drawn as a surface. Its unit bounding box (-0.5..0.5,
 * scaled / rotated by the node transform, so the gizmo resizes it) becomes a volume of fog / smoke / fire,
 * or a particle emitter. Spheres and cylinders give round volumes. Plain data (copied by value). ---- */
enum m3d_fx_type { M3D_FX_NONE = 0, M3D_FX_FOG, M3D_FX_SMOKE, M3D_FX_FIRE, M3D_FX_PARTICLES, M3D_FX_TYPE_COUNT };

/* presets: one click looks (also select the type). Applying one sets every fx value. */
enum m3d_fx_preset {
	M3D_FXP_NONE = 0,
	M3D_FXP_FOG,
	M3D_FXP_MIST,      /* thin ground mist */
	M3D_FXP_SMOKE,
	M3D_FXP_STEAM,
	M3D_FXP_FIRE,
	M3D_FXP_TORCH,     /* small blue-cored flame */
	M3D_FXP_SPARKS,
	M3D_FXP_EMBERS,
	M3D_FXP_SNOW,
	M3D_FXP_RAIN,
	M3D_FXP_DUST,
	M3D_FXP_FIREFLIES,
	M3D_FXP_CONFETTI,
	M3D_FXP_BUBBLES,
	M3D_FXP_COUNT
};

enum m3d_fx_shape { M3D_FX_SHAPE_SOFT = 0, M3D_FX_SHAPE_DISC = 1, M3D_FX_SHAPE_RING = 2, M3D_FX_SHAPE_SQUARE = 3, M3D_FX_SHAPE_STAR = 4 };

enum m3d_fx_emit { M3D_FX_EMIT_VOLUME = 0, M3D_FX_EMIT_BOTTOM = 1, M3D_FX_EMIT_TOP = 2, M3D_FX_EMIT_CENTER = 3 };

struct m3d_fxdata {
	int type;            /* enum m3d_fx_type */
	int preset;          /* enum m3d_fx_preset, the last applied one (UI) */
	struct vec3 color;   /* fog/smoke color, fire: outer flame, particles: start color */
	struct vec3 color2;  /* fire: hot core, particles: end color (fog/smoke: unused) */
	float density;       /* volumes: thickness per meter; particles: opacity 0..1 */
	float intensity;     /* fire / particle glow brightness, fog/smoke: how much the lights brighten it */
	float speed;         /* volumes: flow speed; particles: start speed m/s */
	float noise_scale;   /* volumes: size of the swirls in meters; particles: turbulence strength */
	float detail;        /* volumes: 0 = smooth even fog .. 1 = clumpy; particles: speed randomness 0..1 */
	float softness;      /* volumes: edge fade as a fraction of the box 0..0.5 */
	bool lit;            /* volumes: lit by scene lights (fog / smoke) */
	/* particles */
	int count;           /* alive at once, 1..20000 */
	float lifetime;      /* seconds */
	float size;          /* meters at birth */
	float size_end;      /* size multiplier at death */
	float spread;        /* degrees, cone around local +Y (180 = all directions) */
	float gravity;       /* m/s^2 along world -Y (negative floats up) */
	float stretch;       /* motion streaks (0 = round sprites) */
	bool additive;       /* glow (adds light) instead of alpha blending */
	int emit_from;           /* enum m3d_fx_emit */
	int shape;           /* enum m3d_fx_shape */
	bool contain;        /* particles wrap around inside the box (weather that fills it) */
	float color_random;  /* 0..1 random hue per particle (confetti) */
	int seed;
};

void m3d_fxdata_default(struct m3d_fxdata *f);
void m3d_fxdata_apply_preset(struct m3d_fxdata *f, int preset);
const char *m3d_fx_type_name(int type);
const char *m3d_fx_preset_name(int preset);

/* asset material slot: library entry (0 = the asset's own material) + runtime resolved pointer */
struct m3d_mat_slot {
	uint32_t id;
	const struct m3d_material *rt;
};

struct m3d_transform {
	struct vec3 pos;
	struct quat rot;
	struct vec3 scale;
};

struct m3d_mesh_data {
	int primitive;          /* enum m3d_primitive */
	char *asset_path;       /* when primitive == M3D_PRIM_ASSET (absolute or relative to the config dir) */
	int segments;           /* tessellation for sphere/cylinder/cone/torus, default 32 */
	bool material_override; /* assets: replace all asset materials with .material */
	struct m3d_material material; /* primitives always use it (fallback when material_id is 0) */
	m3d_id material_id;     /* scene material library entry (0 = use .material inline) */
	DARRAY(struct m3d_mat_slot) mat_slots; /* assets: library material per asset material index */
	const struct m3d_material *mat_rt; /* runtime: resolved material, rebuilt by m3d_scene_update_world */
	bool cast_shadows;      /* true */
	bool receive_shadows;   /* true */
	float shadow_strength;  /* 0..1 darkness of the shadow this object casts, default 1 */
	bool shadow_only;       /* casts shadows but is not drawn (output; the editor still shows it) */
	DARRAY(struct m3d_modifier) modifiers; /* modifier stack, applied in order (modifiers.h) */
	struct m3d_fxdata fx;   /* fx.type != NONE: drawn as an effect instead of a surface */
};

struct m3d_layer_data {
	char *source;    /* OBS source name */
	float width;     /* meters, height = width / source aspect (16:9 if unknown) */
	bool alpha;      /* blend with the source alpha (else opaque) */
	bool two_sided;  /* visible from the back (mirrored), default true */
	bool billboard;  /* always faces the camera (yaw + pitch) */
	float curve;     /* bend around a vertical cylinder, degrees of arc 0..360 (0 = flat) */
	bool lit;        /* false = shows the source as is (default), true = shaded by the lights */
	float opacity;   /* 0..1 */
	bool cast_shadows;
	float shadow_cutoff; /* alpha below this casts no shadow (with alpha on), default 0.5 */
	bool receive_shadows; /* lit layers only, default true */
	float shadow_strength; /* 0..1, default 1 */
	bool shadow_only;
};

struct m3d_light_data {
	int type;          /* enum m3d_light_type */
	struct vec3 color; /* rgb 0..1 */
	float intensity;   /* multiplier, default 1 (directional) / 10 (point, spot) */
	float range;       /* point/spot: distance where it fades to zero, default 10 */
	float inner_cone;  /* spot: degrees (half angle) of full intensity, default 25 */
	float outer_cone;  /* spot: degrees (half angle) where it reaches zero, default 35 */
	bool cast_shadows; /* directional and spot only (point lights have no shadows) */
	int shadow_softness;   /* -1 = scene default, 0 hard, 1 3x3, 2 5x5 */
	int shadow_resolution; /* 0 = scene default, else 256..4096 */
	float shadow_bias;     /* multiplier on the scene bias, default 1 */
};

struct m3d_camera_data {
	int projection;   /* enum m3d_projection */
	float fov;        /* vertical field of view, degrees, default 50 */
	float ortho_size; /* half height of the ortho view, meters, default 5 */
	float znear;      /* 0.05 */
	float zfar;       /* 500 */
};

struct m3d_environment {
	int bg_mode;            /* enum m3d_bg_mode */
	struct vec4 bg_color;   /* solid color / gradient top */
	struct vec4 bg_color2;  /* gradient bottom */
	char *bg_source;        /* OBS source name for M3D_BG_SOURCE (stretched to the output) */
	struct vec3 ambient;    /* rgb */
	float ambient_intensity;
	int fog_mode;           /* enum m3d_fog_mode */
	struct vec3 fog_color;
	float fog_start, fog_end; /* linear, meters from the camera */
	float fog_density;      /* exp / exp2 */
	bool shadows;           /* master switch */
	int shadow_size;        /* shadow map resolution, 512..4096, default 2048 */
	float shadow_bias;      /* depth bias in shadow map texels, default 1.5 */
	int shadow_pcf;         /* 0 = hard, 1 = 3x3, 2 = 5x5 soft */
	float shadow_distance;  /* directional light: shadow covers this radius around the camera, default 20 */
};

struct m3d_quality {
	int aa;             /* enum m3d_aa_mode, default FXAA */
	bool normal_maps;   /* default true */
	int max_lights;     /* 1..8, default 8 */
	int sources_lit;    /* OBS source layers and scene lights: 0 each layer's own "lit", 1 all lit, 2 all unlit */
};

/* ---- keyframe animation (anim.c) ----
 * A track animates one float property of one node (node 0 = the scene environment) with keyframes.
 * Property paths are the node's settings keys, vectors / colors get a component suffix:
 *   any node: pos.x/y/z, rot.x/y/z (euler degrees, may exceed 360 for spins), scale.x/y/z, visible (0/1)
 *   mesh:     material.base_color.r/g/b/a, material.metallic, material.roughness, material.emissive.r/g/b,
 *             material.emissive_strength (a shared library material animates every user),
 *             fx.density, fx.intensity, fx.speed, fx.noise_scale, fx.size, fx.gravity, fx.spread,
 *             fx.color.r/g/b, fx.color2.r/g/b
 *   light:    color.r/g/b, intensity, range, inner_cone, outer_cone
 *   camera:   fov, ortho_size
 *   layer:    opacity, width, curve
 *   env (0):  ambient.r/g/b, ambient_intensity, fog_color.r/g/b, fog_start, fog_end, fog_density,
 *             bg_color.r/g/b/a, bg_color2.r/g/b/a
 * The clock lives in the scene: the 3D Scene source advances it every frame while playing, the
 * Studio scrubs it. Applying writes the evaluated values into the nodes (the scene holds the posed
 * values, like Blender), so everything that reads the scene just follows. */
enum m3d_interp {
	M3D_INTERP_CONSTANT = 0, /* hold, jump at the next key */
	M3D_INTERP_LINEAR,
	M3D_INTERP_BEZIER,       /* smooth (auto-clamped tangents: no overshoot), default */
	M3D_INTERP_EASE_IN,
	M3D_INTERP_EASE_OUT,
	M3D_INTERP_EASE_IN_OUT,
	M3D_INTERP_BACK,         /* overshoots a little and settles */
	M3D_INTERP_BOUNCE,
	M3D_INTERP_ELASTIC,
	M3D_INTERP_COUNT
};

enum m3d_anim_loop { M3D_LOOP_ONCE = 0 /* stop at the end */, M3D_LOOP_REPEAT = 1, M3D_LOOP_PINGPONG = 2 };

struct m3d_key {
	float t;    /* seconds */
	float v;
	int interp; /* enum m3d_interp: how the curve goes from this key to the next */
};

struct m3d_track {
	m3d_id node; /* 0 = environment */
	char *path;
	DARRAY(struct m3d_key) keys; /* sorted by t, unique times */
};

struct m3d_anim {
	DARRAY(struct m3d_track) tracks;
	float start, end; /* seconds, playback range (default 0..5) */
	float fps;        /* timeline frame rate (key snapping, frame display), default 30 */
	float speed;      /* playback speed multiplier, default 1 */
	int loop;         /* enum m3d_anim_loop, default repeat */
	bool autoplay;    /* restart and play when the source goes on air (program), default true */
	bool playing;
	float time;       /* current time, seconds */
	/* runtime */
	int dir;          /* ping-pong direction, 1 / -1 */
};

void m3d_anim_init(struct m3d_anim *a);
void m3d_anim_free(struct m3d_anim *a);
void m3d_anim_clear_tracks(struct m3d_anim *a);
const char *m3d_interp_name(int interp);
int m3d_interp_from_name(const char *name); /* -1 unknown */
float m3d_interp_ease(int interp, float u); /* 0..1 -> 0..1 (non-bezier modes) */
float m3d_track_eval(const struct m3d_track *t, float time);

/* everything below: inside the scene lock */
typedef struct m3d_scene m3d_scene;
bool m3d_anim_prop_get(m3d_scene *s, m3d_id node, const char *path, float *out);
bool m3d_anim_prop_set(m3d_scene *s, m3d_id node, const char *path, float v);
struct m3d_track *m3d_anim_find_track(m3d_scene *s, m3d_id node, const char *path);
/* insert or replace the key at t (same frame). interp < 0: keeps the old key's / default. Returns false
 * when the property does not exist on that node. */
bool m3d_anim_set_key(m3d_scene *s, m3d_id node, const char *path, float t, float v, int interp);
bool m3d_anim_remove_key(m3d_scene *s, m3d_id node, const char *path, float t);
void m3d_anim_remove_track(m3d_scene *s, m3d_id node, const char *path);
/* key the current value of a property (rotation axes are unwrapped to stay close to the curve) */
bool m3d_anim_key_current(m3d_scene *s, m3d_id node, const char *path, float t);
enum { M3D_KEY_LOC = 1, M3D_KEY_ROT = 2, M3D_KEY_SCALE = 4, M3D_KEY_TRANSFORM = 7 };
int m3d_anim_key_transform(m3d_scene *s, m3d_id node, float t, int what); /* returns keys written */
/* removes the keys at t of a node (path NULL = every track of it); returns how many */
int m3d_anim_remove_keys_at(m3d_scene *s, m3d_id node, float t);
/* moves the keys at time `from` of the listed nodes (count 0 = all tracks) to `to` */
int m3d_anim_move_keys(m3d_scene *s, const m3d_id *nodes, size_t count, float from, float to);
bool m3d_anim_node_has_keys(m3d_scene *s, m3d_id node);
int m3d_anim_key_index(m3d_scene *s, const struct m3d_track *t, float time); /* -1: no key on that frame */
/* sets the interpolation of the keys at `time` of the listed nodes (count 0 = all); returns how many */
int m3d_anim_set_interp(m3d_scene *s, const m3d_id *nodes, size_t count, float time, int interp);
void m3d_anim_drop_node(m3d_scene *s, m3d_id node);
void m3d_anim_copy_node(m3d_scene *s, m3d_id from, m3d_id to);
/* writes the curves at a->time into the scene (marks the touched nodes changed) */
void m3d_anim_apply(m3d_scene *s);
void m3d_anim_set_time(m3d_scene *s, float t); /* any t >= 0, applies */
/* advance while playing (loop / ping-pong / stop at the end), applies; true when something moved */
bool m3d_anim_tick(m3d_scene *s, float seconds);
float m3d_anim_snap(const struct m3d_anim *a, float t); /* to the nearest frame */
obs_data_t *m3d_anim_save(m3d_scene *s);
void m3d_anim_load(m3d_scene *s, obs_data_t *d);

struct m3d_node {
	m3d_id id;
	char *name;
	m3d_id parent;            /* 0 = root */
	DARRAY(m3d_id) children;  /* draw/outliner order */
	struct m3d_transform local;
	bool visible;
	bool locked;              /* editor: not selectable/movable in the viewport */
	int kind;                 /* enum m3d_node_kind */
	union {
		struct m3d_mesh_data mesh;
		struct m3d_layer_data layer;
		struct m3d_light_data light;
		struct m3d_camera_data camera;
	};

	/* ---- runtime, not saved (owned by the engine, do not touch) ---- */
	struct matrix4 world;     /* updated by m3d_scene_update_world */
	void *rt;                 /* renderer data (layer texrender, asset ref) */
	uint64_t rt_rev;
};

enum m3d_change {
	M3D_CHANGE_NODE = 1 << 0,      /* properties / transform of one node (id given) */
	M3D_CHANGE_STRUCTURE = 1 << 1, /* add / remove / reparent / reorder */
	M3D_CHANGE_ENV = 1 << 2,       /* environment / quality / active camera */
	M3D_CHANGE_MATERIAL = 1 << 3,  /* material library (id = 0) */
	M3D_CHANGE_ALL = 0xff,
};

struct m3d_scene {
	volatile long refs;
	pthread_mutex_t mutex; /* recursive */
	DARRAY(struct m3d_node *) nodes; /* all nodes, any order */
	DARRAY(m3d_id) roots;            /* top level order */
	m3d_id next_id;
	m3d_id active_camera;            /* 0 = default view */
	struct m3d_environment env;
	struct m3d_quality quality;
	signal_handler_t *sig;           /* "changed" (ptr scene, int flags, int id) */
	uint64_t revision;               /* +1 on every change, poll it to refresh UIs */
	uint64_t world_rev;              /* revision the world matrices were computed for */
	int lock_depth;
	uint32_t pending_flags;
	m3d_id pending_id;
	obs_source_t *owner;             /* weak, the 3D Scene source (may be NULL) */
	DARRAY(struct m3d_material_entry *) materials; /* shared material library (scene-materials.c) */
	m3d_id next_material_id;
	bool mat_dirty;                  /* mesh mat_rt pointers need a rebuild */
	struct m3d_anim anim;            /* keyframe animation + clock (anim.c) */
};

/* ---- lifetime / locking ---- */
m3d_scene *m3d_scene_create(void);
void m3d_scene_addref(m3d_scene *s);
void m3d_scene_release(m3d_scene *s);
void m3d_scene_lock(m3d_scene *s);
void m3d_scene_unlock(m3d_scene *s); /* emits "changed" when the outermost lock is released */
/* Mark a change (call inside the lock after editing node/env fields directly). */
void m3d_scene_changed(m3d_scene *s, uint32_t flags, m3d_id id);
void m3d_scene_clear(m3d_scene *s);

/* ---- nodes (inside the lock) ---- */
struct m3d_node *m3d_scene_get_node(m3d_scene *s, m3d_id id);
size_t m3d_scene_node_count(m3d_scene *s);
struct m3d_node *m3d_scene_node_at(m3d_scene *s, size_t i); /* unordered */
/* Adds a node with defaults for its kind. parent 0 = root. Returns the new id. */
m3d_id m3d_scene_add_node(m3d_scene *s, enum m3d_node_kind kind, const char *name, m3d_id parent);
m3d_id m3d_scene_add_primitive(m3d_scene *s, enum m3d_primitive prim, const char *name, m3d_id parent);
m3d_id m3d_scene_add_model(m3d_scene *s, const char *path, const char *name, m3d_id parent);
m3d_id m3d_scene_add_layer(m3d_scene *s, const char *source_name, const char *name, m3d_id parent);
m3d_id m3d_scene_add_light(m3d_scene *s, enum m3d_light_type type, const char *name, m3d_id parent);
m3d_id m3d_scene_add_camera(m3d_scene *s, const char *name, m3d_id parent);
/* Removes the node and its whole subtree. */
bool m3d_scene_remove_node(m3d_scene *s, m3d_id id);
/* Deep copy (with children) next to the original. Returns the new root id. */
m3d_id m3d_scene_duplicate(m3d_scene *s, m3d_id id);
/* Moves id under new_parent (0 = root) at index (-1 = end). keep_world keeps the world transform.
 * Fails if new_parent is id or one of its descendants. */
bool m3d_scene_reparent(m3d_scene *s, m3d_id id, m3d_id new_parent, int index, bool keep_world);
/* children of parent (0 = roots), returns the array and count */
const m3d_id *m3d_scene_children(m3d_scene *s, m3d_id parent, size_t *count);
void m3d_node_set_name(struct m3d_node *n, const char *name);
/* replaces a char* field (bfree old, bstrdup new) */
void m3d_set_str(char **field, const char *val);

/* ---- transforms ---- */
void m3d_transform_identity(struct m3d_transform *t);
void m3d_transform_to_matrix(struct matrix4 *dst, const struct m3d_transform *t);
/* decomposes an affine matrix (no shear) */
void m3d_transform_from_matrix(struct m3d_transform *t, const struct matrix4 *m);
void m3d_quat_from_euler(struct quat *q, const struct vec3 *euler_deg);
void m3d_quat_to_euler(struct vec3 *euler_deg, const struct quat *q);
/* recomputes node->world for all nodes if anything changed since the last call */
void m3d_scene_update_world(m3d_scene *s);
/* world matrix of one node (computes it from the parent chain, always fresh) */
void m3d_scene_world_matrix(m3d_scene *s, m3d_id id, struct matrix4 *out);

/* ---- per node / environment settings as obs_data (keys documented in scene-io.c) ---- */
obs_data_t *m3d_node_get_settings(m3d_scene *s, m3d_id id); /* caller releases */
void m3d_node_update(m3d_scene *s, m3d_id id, obs_data_t *settings); /* only keys present are applied */
obs_data_t *m3d_env_get_settings(m3d_scene *s);
void m3d_env_update(m3d_scene *s, obs_data_t *settings);

/* ---- whole scene ---- */
obs_data_t *m3d_scene_save(m3d_scene *s);               /* caller releases */
void m3d_scene_load(m3d_scene *s, obs_data_t *data);     /* replaces everything */
char *m3d_scene_to_json(m3d_scene *s);                   /* bfree */
bool m3d_scene_from_json(m3d_scene *s, const char *json);

/* ---- shared material library (scene-materials.c, inside the lock) ----
 * Mesh nodes reference library entries by material_id. Editing an entry changes every user. */
struct m3d_material_entry {
	m3d_id id;
	char *name;
	struct m3d_material mat;
};
struct m3d_material_entry *m3d_scene_get_material(m3d_scene *s, m3d_id id);
size_t m3d_scene_material_count(m3d_scene *s);
struct m3d_material_entry *m3d_scene_material_at(m3d_scene *s, size_t i);
/* src NULL = defaults, name NULL = "Material" (made unique). Returns the new id. */
m3d_id m3d_scene_add_material(m3d_scene *s, const char *name, const struct m3d_material *src);
m3d_id m3d_scene_duplicate_material(m3d_scene *s, m3d_id id);
void m3d_scene_rename_material(m3d_scene *s, m3d_id id, const char *name);
/* users fall back to their own default material */
bool m3d_scene_remove_material(m3d_scene *s, m3d_id id);
size_t m3d_scene_material_users(m3d_scene *s, m3d_id id);
/* mat 0 unlinks (the node keeps a private copy of the material it had) */
bool m3d_node_set_material(m3d_scene *s, m3d_id node, m3d_id mat);
/* the node gets its own library copy if the material is shared (or inline). Returns the id. */
m3d_id m3d_node_make_single_user(m3d_scene *s, m3d_id node);
/* material a mesh node draws with (library entry or the inline one) */
const struct m3d_material *m3d_node_material(m3d_scene *s, const struct m3d_node *n);
/* entry settings: material keys + id, name, users (get only) */
obs_data_t *m3d_material_get_settings(m3d_scene *s, m3d_id id);
void m3d_material_update(m3d_scene *s, m3d_id id, obs_data_t *settings);
/* asset nodes: one library entry per asset material (reused when identical), no-op once assigned */
void m3d_scene_import_asset_materials(m3d_scene *s, struct m3d_node *n, const void *asset);
obs_data_t *m3d_material_to_data(const struct m3d_material *m);
void m3d_material_from_data(struct m3d_material *m, obs_data_t *d);
bool m3d_material_equal(const struct m3d_material *a, const struct m3d_material *b);
/* internal hooks (scene.c / scene-io.c) */
void m3d_materials_free(m3d_scene *s);
void m3d_materials_rebuild_cache(m3d_scene *s);
void m3d_materials_save(m3d_scene *s, obs_data_t *scene_data);
void m3d_materials_load(m3d_scene *s, obs_data_t *scene_data); /* before the nodes */
void m3d_materials_after_load(m3d_scene *s, bool had_library); /* migrates inline materials */
void m3d_mesh_materials_save(m3d_scene *s, const struct m3d_node *n, obs_data_t *d);
void m3d_mesh_materials_load(struct m3d_node *n, obs_data_t *d);

/* defaults */
void m3d_material_default(struct m3d_material *m);
void m3d_material_copy(struct m3d_material *dst, const struct m3d_material *src);
void m3d_material_free(struct m3d_material *m);
void m3d_environment_default(struct m3d_environment *e);

const char *m3d_node_kind_name(int kind); /* "empty", "mesh", "layer", "light", "camera" */
const char *m3d_primitive_name(int prim); /* "asset", "cube", ... */

#ifdef __cplusplus
}
#endif
