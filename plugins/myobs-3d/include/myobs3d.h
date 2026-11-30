/*
 * myobs-3d public API (engine <-> 3D Studio editor, same DLL).
 *
 * Read scene/scene.h first (conventions: +Y up, right-handed, -Z forward, meters, quaternions,
 * Euler YXZ degrees, libobs row-vector matrices, D3D clip depth 0..1, locking rules).
 *
 * Typical editor viewport (inside an obs_display draw callback, graphics thread):
 *
 *   static m3d_renderer *r;                     // one per viewport, create/destroy in the gs context
 *   if (!r) r = m3d_renderer_create();
 *   struct m3d_view v;
 *   m3d_nav_get_view(&nav, (float)w / h, &v);     // or m3d_view_set(&v, view, proj)
 *   struct m3d_render_opts o = {.flags = M3D_RENDER_EDITOR, .selected = sel, .num_selected = n};
 *   m3d_renderer_draw(r, scene, &v, w, h, &o);    // renders and draws the image at (0,0,w,h)
 *   ... draw your own gizmos with gs_* using v.view_proj ...
 *
 * Cross-module access (other plugins): proc "get_scene" on the source's proc handler,
 * out param "scene" (ptr, new reference, m3d_scene_release it).
 */
#pragma once

#include "../src/scene/scene.h"
#include "../src/asset/asset.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the "3D Scene (myobs)" source (id myobs_3d_scene) ---- */

#define MYOBS3D_SOURCE_ID "myobs_3d_scene"

bool myobs3d_is_scene_source(obs_source_t *src);
/* New reference (m3d_scene_release) or NULL if src is not a 3D scene source. */
m3d_scene *myobs3d_scene_from_source(obs_source_t *src);
/* Output resolution of the source (canvas size by default) */
void myobs3d_source_size(obs_source_t *src, uint32_t *cx, uint32_t *cy);
/* Writes the scene into the source settings now (the source also does it on save). */
void myobs3d_source_store(obs_source_t *src);

/* "Open 3D Studio" button in the source properties calls this (UI thread). */
typedef void (*myobs3d_open_studio_fn)(obs_source_t *src, void *data);
void myobs3d_set_open_studio_cb(myobs3d_open_studio_fn fn, void *data);
void myobs3d_open_studio(obs_source_t *src);

/* ---- views / cameras ---- */

struct m3d_view {
	struct matrix4 view;      /* world -> camera (camera looks down -Z) */
	struct matrix4 proj;      /* camera -> clip, D3D depth 0..1 */
	struct matrix4 view_proj; /* view * proj, filled by the helpers */
	struct matrix4 inv_view;  /* camera -> world (camera world matrix) */
	struct vec3 eye;          /* camera position in world space */
	bool ortho;
	float znear, zfar;
	float fov;                /* vertical degrees (perspective) */
	float ortho_size;         /* half height (ortho) */
};

/* Builds a view from a camera world matrix (cam_world: rows x y z = axes, t = position). */
void m3d_view_from_matrix(struct m3d_view *v, const struct matrix4 *cam_world, const struct m3d_camera_data *cam,
			  float aspect);
/* From explicit view + proj (fills the derived fields). */
void m3d_view_set(struct m3d_view *v, const struct matrix4 *view, const struct matrix4 *proj);
void m3d_view_look_at(struct m3d_view *v, const struct vec3 *eye, const struct vec3 *target, float fov_deg,
		      float aspect, float znear, float zfar);
/* View of camera node `cam` (0 = active camera; no camera: a default view looking at the origin).
 * Inside the lock. Returns true if a camera node was used. */
bool m3d_scene_camera_view(m3d_scene *s, m3d_id cam, float aspect, struct m3d_view *v);
/* Ray through pixel (x, y) of a w x h viewport (origin top-left). dir is normalized. */
void m3d_view_ray(const struct m3d_view *v, uint32_t w, uint32_t h, float x, float y, struct vec3 *origin,
		  struct vec3 *dir);
/* World point -> pixel. Returns false if behind the camera. */
bool m3d_view_project(const struct m3d_view *v, uint32_t w, uint32_t h, const struct vec3 *p, float *x, float *y);

/* ---- Blender-style navigation (shared by the source's Interact window and the editor) ---- */

struct m3d_nav {
	struct vec3 target; /* orbit center */
	float distance;     /* eye distance from target */
	float yaw, pitch;   /* degrees; yaw 0 looks down -Z, pitch > 0 looks down at the target */
	bool ortho;
	float fov;          /* degrees */
	float znear, zfar;
};

enum m3d_nav_preset {
	M3D_NAV_FRONT = 1,  /* numpad 1 (looks down -Z) */
	M3D_NAV_BACK,       /* ctrl+1 */
	M3D_NAV_RIGHT,      /* numpad 3 (looks down -X) */
	M3D_NAV_LEFT,       /* ctrl+3 */
	M3D_NAV_TOP,        /* numpad 7 (looks down -Y) */
	M3D_NAV_BOTTOM,     /* ctrl+7 */
};

void m3d_nav_default(struct m3d_nav *n);
void m3d_nav_orbit(struct m3d_nav *n, float dx_px, float dy_px); /* 0.4 deg / px */
void m3d_nav_pan(struct m3d_nav *n, float dx_px, float dy_px, uint32_t viewport_h);
void m3d_nav_zoom(struct m3d_nav *n, float steps); /* + = closer (wheel up) */
/* fly: moves the eye (and target) in camera space, meters */
void m3d_nav_fly_move(struct m3d_nav *n, float right, float up, float forward);
/* fly: mouse look turns the camera around the eye */
void m3d_nav_fly_look(struct m3d_nav *n, float dx_px, float dy_px);
void m3d_nav_preset(struct m3d_nav *n, enum m3d_nav_preset p);
void m3d_nav_frame(struct m3d_nav *n, const struct vec3 *aabb_min, const struct vec3 *aabb_max);
void m3d_nav_eye(const struct m3d_nav *n, struct vec3 *eye);
void m3d_nav_get_view(const struct m3d_nav *n, float aspect, struct m3d_view *v);
/* camera node transform <-> nav (scale left 1). focus = orbit distance to assume. */
void m3d_nav_to_transform(const struct m3d_nav *n, struct m3d_transform *t);
void m3d_nav_from_transform(struct m3d_nav *n, const struct m3d_transform *t, float focus);

/* Event controller over obs_mouse_event / obs_key_event (map Qt events to these in the editor):
 * MMB drag orbit, Shift+MMB pan, Ctrl+MMB zoom, wheel zoom, RMB hold + WASD/QE fly (Shift faster),
 * numpad 1/3/7 (+Ctrl opposite), numpad 5 ortho toggle, numpad 2/4/6/8 orbit 15 deg, numpad . frame.
 * Every function returns true when the view changed. */
struct m3d_navctl {
	struct m3d_nav nav;
	int drag; /* 0 none, 1 orbit, 2 pan, 3 zoom, 4 fly */
	int last_x, last_y;
	bool keys[8]; /* w a s d q e shift ctrl (fly) */
	float fly_speed; /* m/s, default 3 */
};
void m3d_navctl_init(struct m3d_navctl *c);
/* button: MOUSE_LEFT / MOUSE_MIDDLE / MOUSE_RIGHT (obs-interaction.h) */
bool m3d_navctl_mouse_click(struct m3d_navctl *c, const struct obs_mouse_event *e, int button, bool up,
			    uint32_t vw, uint32_t vh);
bool m3d_navctl_mouse_move(struct m3d_navctl *c, const struct obs_mouse_event *e, bool leave, uint32_t vw,
			   uint32_t vh);
bool m3d_navctl_mouse_wheel(struct m3d_navctl *c, const struct obs_mouse_event *e, int x_delta, int y_delta);
/* Windows virtual keys in native_vkey (VK_NUMPAD1 ...), falls back to text */
bool m3d_navctl_key(struct m3d_navctl *c, const struct obs_key_event *e, bool up);
/* per frame (fly keys held) */
bool m3d_navctl_tick(struct m3d_navctl *c, float seconds);

/* ---- rendering (graphics thread) ---- */

enum m3d_render_flags {
	M3D_RENDER_GRID = 1 << 0,      /* ground grid on XZ with the X (red) / Z (blue) axis lines */
	M3D_RENDER_AXES = 1 << 1,      /* small orientation gizmo in the bottom-left corner */
	M3D_RENDER_ICONS = 1 << 2,     /* wireframe lights / cameras / empties */
	M3D_RENDER_SELECTION = 1 << 3, /* orange bounds around opts.selected */
	M3D_RENDER_NO_AA = 1 << 4,     /* skip FXAA/SSAA (fast preview) */
	M3D_RENDER_NO_SHADOWS = 1 << 5,
	M3D_RENDER_TRANSPARENT = 1 << 6, /* force transparent background */
	M3D_RENDER_EDITOR = M3D_RENDER_GRID | M3D_RENDER_AXES | M3D_RENDER_ICONS | M3D_RENDER_SELECTION,
};

struct m3d_render_opts {
	uint32_t flags; /* enum m3d_render_flags */
	const m3d_id *selected;
	size_t num_selected;
	/* Called inside the scene pass (depth buffer bound and depth test on, view_proj in the
	 * libobs matrix stack: gs_ortho is NOT set, use world coordinates with the default effect).
	 * Draw your gizmos here to have them depth tested, or after m3d_renderer_draw for on-top. */
	void (*overlay_cb)(void *data, const struct m3d_view *v, uint32_t w, uint32_t h);
	void *overlay_data;
};

struct m3d_render_stats {
	double cpu_ms;      /* last frame, render thread */
	double gpu_ms;      /* last measured frame (timer queries, a few frames late), 0 if unknown */
	uint32_t draw_calls;
	uint32_t triangles;
	uint32_t lights;
	uint32_t shadow_maps;
};

typedef struct m3d_renderer m3d_renderer;

m3d_renderer *m3d_renderer_create(void); /* graphics thread */
void m3d_renderer_destroy(m3d_renderer *r);
/* Renders the scene (locks it) into the renderer's own target and returns it (valid until the
 * next call). Output is PREMULTIPLIED alpha (draw it with gs_blend_function(GS_BLEND_ONE,
 * GS_BLEND_INVSRCALPHA)); a = 1 unless the background is transparent. */
gs_texture_t *m3d_renderer_render(m3d_renderer *r, m3d_scene *s, const struct m3d_view *v, uint32_t w, uint32_t h,
				  const struct m3d_render_opts *opts);
/* m3d_renderer_render + draws the result at (0,0)-(w,h) with the current ortho/viewport. */
void m3d_renderer_draw(m3d_renderer *r, m3d_scene *s, const struct m3d_view *v, uint32_t w, uint32_t h,
		       const struct m3d_render_opts *opts);
void m3d_renderer_get_stats(m3d_renderer *r, struct m3d_render_stats *st);
/* True when the last frame showed content that can change without a scene revision bump (live OBS
 * source layers / background, meshes or textures still loading): callers must not reuse that frame. */
bool m3d_renderer_last_frame_dynamic(m3d_renderer *r);

/* Line helper for overlays (inside overlay_cb or with your own view_proj): world-space lines
 * with a solid color, uses the plugin effect. pts has 2*count points. */
void m3d_draw_lines(const struct m3d_view *v, const struct vec3 *pts, size_t count, uint32_t color /* 0xAARRGGBB */);

/* ---- picking (any thread, locks the scene) ---- */

enum m3d_pick_flags {
	M3D_PICK_ICONS = 1 << 0,  /* lights / cameras / empties are pickable (as small spheres) */
	M3D_PICK_LOCKED = 1 << 1, /* include locked nodes */
	M3D_PICK_HIDDEN = 1 << 2, /* include invisible nodes */
};

struct m3d_pick_result {
	m3d_id id;
	float distance;     /* along the ray, meters */
	struct vec3 pos;    /* world hit point */
	struct vec3 normal; /* world normal (approximate for icons) */
};

/* Ray vs bounds, then triangles (meshes) / quads (layers). Returns false when nothing is hit. */
bool m3d_scene_pick(m3d_scene *s, const struct m3d_view *v, uint32_t w, uint32_t h, float x, float y,
		    uint32_t flags, struct m3d_pick_result *res);
bool m3d_scene_pick_ray(m3d_scene *s, const struct vec3 *origin, const struct vec3 *dir, uint32_t flags,
			struct m3d_pick_result *res);
/* World-space bounds of a node (with children if recursive). Returns false if it has none. */
bool m3d_scene_node_bounds(m3d_scene *s, m3d_id id, bool recursive, struct vec3 *mn, struct vec3 *mx);

#ifdef __cplusplus
}
#endif
