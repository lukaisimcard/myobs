/* "3D Scene (myobs)" source: renders the scene through the active camera, Blender-style Interact navigation */
#include "render/renderer.h"
#include "asset/asset.h"
#include <obs-module.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <stdio.h>

#define T(s) obs_module_text(s)

struct scene_src {
	obs_source_t *src;
	m3d_scene *scene;
	m3d_renderer *r;
	uint32_t width, height; /* 0 = canvas */
	bool nav_camera;        /* navigation moves the active camera */
	bool overlays;          /* show grid/icons in the output (off by default) */
	struct m3d_navctl nav;
	bool nav_active;        /* viewport-only mode: output shows the nav view */
	bool nav_synced;        /* camera mode: nav was initialised from the camera */
	bool loaded;
	/* test hooks */
	bool perf;
	double perf_cpu, perf_gpu;
	int perf_n;
	char *dump_path;
	int dump_frame;
	int frames;
	gs_stagesurf_t *stage;
	/* static frame cache (graphics thread): a scene that did not change is not re-rendered */
	bool cache_ok;
	volatile bool cache_dirty; /* settings changed (env edits do not bump the revision) */
	uint64_t cache_rev;
	uint32_t cache_w, cache_h, cache_flags;
	struct matrix4 cache_vp;
	struct vec3 cache_eye;
	uint64_t cache_time; /* safety net: refresh at least once a second */
	gs_texture_t *cache_tex;
	/* hidden (not on screen anywhere): GPU targets, layer captures and node data are freed once and the
	 * animation clock is paused; showing it again resumes from the same frame */
	bool sleep_pending, asleep;
	bool resume_anim; /* was playing when hidden */
};

static volatile long g_showing; /* 3D scene sources on screen (preview, program, projectors) */

static myobs3d_open_studio_fn g_open_fn;
static void *g_open_data;

void myobs3d_set_open_studio_cb(myobs3d_open_studio_fn fn, void *data)
{
	g_open_fn = fn;
	g_open_data = data;
}

void myobs3d_open_studio(obs_source_t *src)
{
	if (g_open_fn)
		g_open_fn(src, g_open_data);
	else
		blog(LOG_INFO, "[myobs-3d] 3D Studio is not available");
}

bool myobs3d_is_scene_source(obs_source_t *src)
{
	const char *id = src ? obs_source_get_unversioned_id(src) : NULL;
	return id && strcmp(id, MYOBS3D_SOURCE_ID) == 0;
}

m3d_scene *myobs3d_scene_from_source(obs_source_t *src)
{
	if (!myobs3d_is_scene_source(src))
		return NULL;
	struct scene_src *s = obs_obj_get_data(src);
	if (!s || !s->scene)
		return NULL;
	m3d_scene_addref(s->scene);
	return s->scene;
}

static void out_size(struct scene_src *s, uint32_t *cx, uint32_t *cy)
{
	uint32_t w = s->width, h = s->height;
	if (!w || !h) {
		struct obs_video_info ovi;
		if (obs_get_video_info(&ovi)) {
			w = ovi.base_width;
			h = ovi.base_height;
		} else {
			w = 1920;
			h = 1080;
		}
	}
	*cx = w;
	*cy = h;
}

void myobs3d_source_size(obs_source_t *src, uint32_t *cx, uint32_t *cy)
{
	*cx = *cy = 0;
	if (!myobs3d_is_scene_source(src))
		return;
	out_size(obs_obj_get_data(src), cx, cy);
}

/* ---- settings <-> environment (property keys) ---- */

static long long color_to_obs(const struct vec4 *c)
{
	uint32_t r = (uint32_t)(m3d_clampf(c->x, 0, 1) * 255.0f + 0.5f);
	uint32_t g = (uint32_t)(m3d_clampf(c->y, 0, 1) * 255.0f + 0.5f);
	uint32_t b = (uint32_t)(m3d_clampf(c->z, 0, 1) * 255.0f + 0.5f);
	uint32_t a = (uint32_t)(m3d_clampf(c->w, 0, 1) * 255.0f + 0.5f);
	return (long long)((a << 24) | (b << 16) | (g << 8) | r);
}

static void color_from_obs(struct vec4 *c, long long v)
{
	uint32_t u = (uint32_t)v;
	vec4_set(c, (u & 0xff) / 255.0f, ((u >> 8) & 0xff) / 255.0f, ((u >> 16) & 0xff) / 255.0f, ((u >> 24) & 0xff) / 255.0f);
}

static void env_to_settings(m3d_scene *sc, obs_data_t *st)
{
	struct m3d_environment *e = &sc->env;
	struct vec4 c;
	obs_data_set_int(st, "bg_mode", e->bg_mode);
	obs_data_set_int(st, "bg_color", color_to_obs(&e->bg_color));
	obs_data_set_int(st, "bg_color2", color_to_obs(&e->bg_color2));
	obs_data_set_string(st, "bg_source", e->bg_source ? e->bg_source : "");
	vec4_set(&c, e->ambient.x, e->ambient.y, e->ambient.z, 1);
	obs_data_set_int(st, "ambient_color", color_to_obs(&c));
	obs_data_set_double(st, "ambient_intensity", e->ambient_intensity);
	obs_data_set_int(st, "fog_mode", e->fog_mode);
	vec4_set(&c, e->fog_color.x, e->fog_color.y, e->fog_color.z, 1);
	obs_data_set_int(st, "fog_color", color_to_obs(&c));
	obs_data_set_double(st, "fog_start", e->fog_start);
	obs_data_set_double(st, "fog_end", e->fog_end);
	obs_data_set_double(st, "fog_density", e->fog_density);
	obs_data_set_bool(st, "shadows", e->shadows);
	obs_data_set_int(st, "shadow_size", e->shadow_size);
	obs_data_set_double(st, "shadow_bias", e->shadow_bias);
	obs_data_set_int(st, "shadow_pcf", e->shadow_pcf);
	obs_data_set_double(st, "shadow_distance", e->shadow_distance);
	obs_data_set_int(st, "aa", sc->quality.aa);
	obs_data_set_int(st, "max_lights", sc->quality.max_lights);
	obs_data_set_bool(st, "normal_maps", sc->quality.normal_maps);
	obs_data_set_int(st, "active_camera", sc->active_camera);
}

static void env_from_settings(m3d_scene *sc, obs_data_t *st)
{
	struct m3d_environment *e = &sc->env;
	struct vec4 c;
	e->bg_mode = (int)obs_data_get_int(st, "bg_mode");
	color_from_obs(&e->bg_color, obs_data_get_int(st, "bg_color"));
	color_from_obs(&e->bg_color2, obs_data_get_int(st, "bg_color2"));
	m3d_set_str(&e->bg_source, obs_data_get_string(st, "bg_source"));
	color_from_obs(&c, obs_data_get_int(st, "ambient_color"));
	vec3_set(&e->ambient, c.x, c.y, c.z);
	e->ambient_intensity = (float)obs_data_get_double(st, "ambient_intensity");
	e->fog_mode = (int)obs_data_get_int(st, "fog_mode");
	color_from_obs(&c, obs_data_get_int(st, "fog_color"));
	vec3_set(&e->fog_color, c.x, c.y, c.z);
	e->fog_start = (float)obs_data_get_double(st, "fog_start");
	e->fog_end = (float)obs_data_get_double(st, "fog_end");
	e->fog_density = (float)obs_data_get_double(st, "fog_density");
	e->shadows = obs_data_get_bool(st, "shadows");
	e->shadow_size = (int)obs_data_get_int(st, "shadow_size");
	e->shadow_bias = (float)obs_data_get_double(st, "shadow_bias");
	e->shadow_pcf = (int)obs_data_get_int(st, "shadow_pcf");
	e->shadow_distance = (float)obs_data_get_double(st, "shadow_distance");
	sc->quality.aa = (int)obs_data_get_int(st, "aa");
	sc->quality.max_lights = (int)obs_data_get_int(st, "max_lights");
	sc->quality.normal_maps = obs_data_get_bool(st, "normal_maps");
	m3d_id cam = (m3d_id)obs_data_get_int(st, "active_camera");
	struct m3d_node *cn = m3d_scene_get_node(sc, cam);
	if (cn && cn->kind == M3D_NODE_CAMERA)
		sc->active_camera = cam;
}

void myobs3d_source_store(obs_source_t *src)
{
	if (!myobs3d_is_scene_source(src))
		return;
	struct scene_src *s = obs_obj_get_data(src);
	obs_data_t *st = obs_source_get_settings(src);
	obs_data_t *d = m3d_scene_save(s->scene);
	obs_data_set_obj(st, "scene", d);
	obs_data_release(d);
	m3d_scene_lock(s->scene);
	env_to_settings(s->scene, st);
	m3d_scene_unlock(s->scene);
	obs_data_release(st);
}

/* ---- demo / test scene (env MYOBS3D_DEMO=1, or the Add demo button) ---- */

static void build_demo(m3d_scene *sc, const char *layer_a, const char *layer_b)
{
	m3d_scene_lock(sc);
	struct vec3 e;
	m3d_id floor = m3d_scene_add_primitive(sc, M3D_PRIM_PLANE, "Floor", 0);
	struct m3d_node *n = m3d_scene_get_node(sc, floor);
	vec3_set(&n->local.scale, 30, 1, 30);
	vec4_set(&n->mesh.material.base_color, 0.55f, 0.56f, 0.6f, 1);
	n->mesh.material.roughness = 0.9f;

	m3d_id cube = m3d_scene_add_primitive(sc, M3D_PRIM_CUBE, NULL, 0);
	n = m3d_scene_get_node(sc, cube);
	vec3_set(&n->local.pos, -2.2f, 0.5f, 0.3f);
	vec3_set(&e, 0, 25, 0);
	m3d_quat_from_euler(&n->local.rot, &e);
	vec4_set(&n->mesh.material.base_color, 0.85f, 0.25f, 0.2f, 1);
	n->mesh.material.roughness = 0.4f;

	m3d_id sph = m3d_scene_add_primitive(sc, M3D_PRIM_SPHERE, NULL, 0);
	n = m3d_scene_get_node(sc, sph);
	vec3_set(&n->local.pos, 0, 0.6f, 1.2f);
	vec3_set(&n->local.scale, 1.2f, 1.2f, 1.2f);
	vec4_set(&n->mesh.material.base_color, 0.95f, 0.8f, 0.3f, 1);
	n->mesh.material.metallic = 1.0f;
	n->mesh.material.roughness = 0.25f;

	m3d_id tor = m3d_scene_add_primitive(sc, M3D_PRIM_TORUS, NULL, 0);
	n = m3d_scene_get_node(sc, tor);
	vec3_set(&n->local.pos, 2.3f, 0.75f, 0.5f);
	vec3_set(&n->local.scale, 1.5f, 1.5f, 1.5f);
	vec3_set(&e, 60, 0, 0);
	m3d_quat_from_euler(&n->local.rot, &e);
	vec4_set(&n->mesh.material.base_color, 0.2f, 0.6f, 0.95f, 1);
	n->mesh.material.roughness = 0.3f;

	m3d_id cone = m3d_scene_add_primitive(sc, M3D_PRIM_CONE, NULL, 0);
	n = m3d_scene_get_node(sc, cone);
	vec3_set(&n->local.pos, 1.0f, 0.5f, 3.0f);
	vec4_set(&n->mesh.material.base_color, 0.3f, 0.85f, 0.4f, 1);

	m3d_id cyl = m3d_scene_add_primitive(sc, M3D_PRIM_CYLINDER, NULL, 0);
	n = m3d_scene_get_node(sc, cyl);
	vec3_set(&n->local.pos, -1.2f, 0.75f, 3.0f);
	vec3_set(&n->local.scale, 0.6f, 1.5f, 0.6f);
	vec4_set(&n->mesh.material.base_color, 0.75f, 0.4f, 0.85f, 1);

	if (layer_a) {
		m3d_id l = m3d_scene_add_layer(sc, layer_a, NULL, 0);
		n = m3d_scene_get_node(sc, l);
		vec3_set(&n->local.pos, -1.6f, 1.6f, -2.2f);
		vec3_set(&e, 0, 20, 0);
		m3d_quat_from_euler(&n->local.rot, &e);
		n->layer.width = 3.2f;
		n->layer.curve = 40.0f;
	}
	if (layer_b) {
		m3d_id l = m3d_scene_add_layer(sc, layer_b, NULL, 0);
		n = m3d_scene_get_node(sc, l);
		vec3_set(&n->local.pos, 2.2f, 1.7f, -1.6f);
		vec3_set(&e, 0, -30, 0);
		m3d_quat_from_euler(&n->local.rot, &e);
		n->layer.width = 2.4f;
		n->layer.lit = true;
	}

	const char *model = getenv("MYOBS3D_MODEL"); /* test hook for the import lane */
	if (model && *model) {
		m3d_id m = m3d_scene_add_model(sc, model, NULL, 0);
		n = m3d_scene_get_node(sc, m);
		if (n)
			vec3_set(&n->local.pos, 0, 0, -0.5f);
	}

	m3d_id sun = m3d_scene_add_light(sc, M3D_LIGHT_DIRECTIONAL, NULL, 0);
	n = m3d_scene_get_node(sc, sun);
	vec3_set(&n->local.pos, 3, 6, 4);
	vec3_set(&e, -50, 35, 0);
	m3d_quat_from_euler(&n->local.rot, &e);
	vec3_set(&n->light.color, 1.0f, 0.95f, 0.88f);
	n->light.intensity = 2.2f;

	m3d_id spot = m3d_scene_add_light(sc, M3D_LIGHT_SPOT, NULL, 0);
	n = m3d_scene_get_node(sc, spot);
	vec3_set(&n->local.pos, -3.5f, 4.0f, 3.0f);
	vec3_set(&e, -55, -40, 0);
	m3d_quat_from_euler(&n->local.rot, &e);
	vec3_set(&n->light.color, 0.5f, 0.7f, 1.0f);
	n->light.intensity = 40.0f;
	n->light.range = 14.0f;

	m3d_id pt = m3d_scene_add_light(sc, M3D_LIGHT_POINT, NULL, 0);
	n = m3d_scene_get_node(sc, pt);
	vec3_set(&n->local.pos, 2.5f, 1.5f, 2.5f);
	vec3_set(&n->light.color, 1.0f, 0.45f, 0.2f);
	n->light.intensity = 8.0f;
	n->light.range = 6.0f;

	m3d_id cam = m3d_scene_add_camera(sc, NULL, 0);
	n = m3d_scene_get_node(sc, cam);
	struct m3d_nav nav;
	m3d_nav_default(&nav);
	vec3_set(&nav.target, 0, 0.8f, 0.5f);
	nav.distance = 9.0f;
	nav.yaw = 18.0f;
	nav.pitch = 18.0f;
	m3d_nav_to_transform(&nav, &n->local);
	sc->active_camera = cam;

	sc->env.fog_mode = M3D_FOG_LINEAR;
	sc->env.fog_start = 8.0f;
	sc->env.fog_end = 30.0f;
	vec3_set(&sc->env.fog_color, 0.3f, 0.34f, 0.4f);
	m3d_scene_changed(sc, M3D_CHANGE_ALL, 0);
	m3d_scene_unlock(sc);
}

/* ---- source callbacks ---- */

static const char *src_name(void *unused)
{
	(void)unused;
	return T("Scene3D");
}

static void src_update(void *data, obs_data_t *st)
{
	struct scene_src *s = data;
	s->width = (uint32_t)obs_data_get_int(st, "width");
	s->height = (uint32_t)obs_data_get_int(st, "height");
	s->nav_camera = obs_data_get_int(st, "nav_mode") == 1;
	s->overlays = obs_data_get_bool(st, "overlays");
	s->cache_dirty = true;
	m3d_scene_lock(s->scene);
	if (!s->loaded) {
		obs_data_t *d = obs_data_get_obj(st, "scene");
		s->loaded = true;
		if (d) {
			m3d_scene_load(s->scene, d);
			obs_data_release(d);
			if (getenv("MYOBS3D_DEMO_RT")) { /* test hook: JSON save/load round trip of the loaded scene */
				char *j = m3d_scene_to_json(s->scene);
				blog(LOG_INFO, "[myobs-3d] rt json %s", j);
				m3d_scene_from_json(s->scene, j);
				bfree(j);
			}
			/* the scene JSON owns the environment: mirror it into the property keys */
			env_to_settings(s->scene, st);
			m3d_scene_unlock(s->scene);
			return;
		}
		if (!m3d_scene_node_count(s->scene) && getenv("MYOBS3D_DEMO")) {
			const char *la = getenv("MYOBS3D_LAYER_A"), *lb = getenv("MYOBS3D_LAYER_B");
			build_demo(s->scene, la, lb);
			if (getenv("MYOBS3D_DEMO_RT")) { /* test hook: JSON save/load round trip */
				char *j = m3d_scene_to_json(s->scene);
				blog(LOG_INFO, "[myobs-3d] rt json %s", j);
				m3d_scene_from_json(s->scene, j);
				bfree(j);
			}
			env_to_settings(s->scene, st);
			m3d_scene_unlock(s->scene);
			return; /* keep the demo environment */
		}
	}
	env_from_settings(s->scene, st);
	m3d_scene_changed(s->scene, M3D_CHANGE_ENV, 0);
	m3d_scene_unlock(s->scene);
}

static void src_defaults(obs_data_t *st)
{
	struct m3d_environment e = {0};
	m3d_environment_default(&e);
	struct vec4 c;
	obs_data_set_default_int(st, "width", 0);
	obs_data_set_default_int(st, "height", 0);
	obs_data_set_default_int(st, "nav_mode", 0);
	obs_data_set_default_int(st, "bg_mode", e.bg_mode);
	obs_data_set_default_int(st, "bg_color", color_to_obs(&e.bg_color));
	obs_data_set_default_int(st, "bg_color2", color_to_obs(&e.bg_color2));
	vec4_set(&c, e.ambient.x, e.ambient.y, e.ambient.z, 1);
	obs_data_set_default_int(st, "ambient_color", color_to_obs(&c));
	obs_data_set_default_double(st, "ambient_intensity", e.ambient_intensity);
	obs_data_set_default_int(st, "fog_mode", e.fog_mode);
	vec4_set(&c, e.fog_color.x, e.fog_color.y, e.fog_color.z, 1);
	obs_data_set_default_int(st, "fog_color", color_to_obs(&c));
	obs_data_set_default_double(st, "fog_start", e.fog_start);
	obs_data_set_default_double(st, "fog_end", e.fog_end);
	obs_data_set_default_double(st, "fog_density", e.fog_density);
	obs_data_set_default_bool(st, "shadows", e.shadows);
	obs_data_set_default_int(st, "shadow_size", e.shadow_size);
	obs_data_set_default_double(st, "shadow_bias", e.shadow_bias);
	obs_data_set_default_int(st, "shadow_pcf", e.shadow_pcf);
	obs_data_set_default_double(st, "shadow_distance", e.shadow_distance);
	obs_data_set_default_int(st, "aa", M3D_AA_FXAA);
	obs_data_set_default_int(st, "max_lights", 8);
	obs_data_set_default_bool(st, "normal_maps", true);
}

static void hk_play(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed);
static void hk_restart(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed);
static void hk_stop(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed);

static void *src_create(obs_data_t *st, obs_source_t *source)
{
	struct scene_src *s = bzalloc(sizeof(*s));
	s->src = source;
	s->scene = m3d_scene_create();
	s->scene->owner = source;
	m3d_navctl_init(&s->nav);
	s->perf = getenv("MYOBS3D_PERF") != NULL;
	const char *dump = getenv("MYOBS3D_DUMP");
	if (dump && *dump)
		s->dump_path = bstrdup(dump);
	s->dump_frame = 90;
	src_update(s, st);
	obs_hotkey_register_source(source, "myobs3d.anim_play", T("AnimPlayPause"), hk_play, s);
	obs_hotkey_register_source(source, "myobs3d.anim_restart", T("AnimRestart"), hk_restart, s);
	obs_hotkey_register_source(source, "myobs3d.anim_stop", T("AnimStop"), hk_stop, s);
	return s;
}

static void src_destroy(void *data)
{
	struct scene_src *s = data;
	obs_enter_graphics();
	m3d_renderer_destroy(s->r);
	gs_stagesurface_destroy(s->stage);
	obs_leave_graphics();
	s->scene->owner = NULL;
	m3d_scene_release(s->scene);
	bfree(s->dump_path);
	bfree(s);
}

static void src_save(void *data, obs_data_t *st)
{
	struct scene_src *s = data;
	obs_data_t *d = m3d_scene_save(s->scene);
	obs_data_set_obj(st, "scene", d);
	obs_data_release(d);
	m3d_scene_lock(s->scene);
	env_to_settings(s->scene, st);
	m3d_scene_unlock(s->scene);
}

static uint32_t src_width(void *data)
{
	uint32_t w, h;
	out_size(data, &w, &h);
	return w;
}

static uint32_t src_height(void *data)
{
	uint32_t w, h;
	out_size(data, &w, &h);
	return h;
}

static void write_tga(const char *path, const uint8_t *data, uint32_t linesize, uint32_t w, uint32_t h)
{
	FILE *f = os_fopen(path, "wb");
	if (!f)
		return;
	uint8_t hdr[18] = {0};
	hdr[2] = 2;
	hdr[12] = (uint8_t)(w & 0xFF);
	hdr[13] = (uint8_t)(w >> 8);
	hdr[14] = (uint8_t)(h & 0xFF);
	hdr[15] = (uint8_t)(h >> 8);
	hdr[16] = 32;
	hdr[17] = 0x28;
	fwrite(hdr, 1, 18, f);
	uint8_t *row = bmalloc(w * 4);
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *src = data + (size_t)y * linesize;
		for (uint32_t x = 0; x < w; x++) {
			row[x * 4 + 0] = src[x * 4 + 2];
			row[x * 4 + 1] = src[x * 4 + 1];
			row[x * 4 + 2] = src[x * 4 + 0];
			row[x * 4 + 3] = src[x * 4 + 3];
		}
		fwrite(row, 1, w * 4, f);
	}
	bfree(row);
	fclose(f);
}

static void get_view(struct scene_src *s, uint32_t w, uint32_t h, struct m3d_view *v)
{
	float aspect = (float)w / (float)h;
	if (s->nav_active && !s->nav_camera) {
		m3d_nav_get_view(&s->nav.nav, aspect, v);
		return;
	}
	m3d_scene_lock(s->scene);
	m3d_scene_camera_view(s->scene, 0, aspect, v);
	m3d_scene_unlock(s->scene);
}

static void src_render(void *data, gs_effect_t *unused)
{
	(void)unused;
	struct scene_src *s = data;
	uint32_t w, h;
	out_size(s, &w, &h);
	if (!s->r)
		s->r = m3d_renderer_create();
	struct m3d_view v;
	get_view(s, w, h, &v);
	struct m3d_render_opts o = {0};
	if (s->overlays)
		o.flags = M3D_RENDER_GRID | M3D_RENDER_ICONS;
	uint64_t now = os_gettime_ns();
	uint64_t rev = s->scene->revision;
	bool reuse = s->cache_ok && s->cache_tex && !s->cache_dirty && !s->perf && !s->dump_path &&
		     rev == s->cache_rev && w == s->cache_w && h == s->cache_h && o.flags == s->cache_flags &&
		     memcmp(&v.view_proj, &s->cache_vp, sizeof(v.view_proj)) == 0 &&
		     memcmp(&v.eye, &s->cache_eye, sizeof(v.eye)) == 0 && now - s->cache_time < 1000000000ULL;
	gs_texture_t *tex;
	if (reuse) {
		tex = s->cache_tex; /* nothing changed: draw the last frame, no scene / shadow / AA passes */
	} else {
		s->cache_dirty = false;
		tex = m3d_renderer_render(s->r, s->scene, &v, w, h, &o);
		s->cache_tex = tex;
		s->cache_ok = tex && !m3d_renderer_last_frame_dynamic(s->r);
		s->cache_rev = rev;
		s->cache_w = w;
		s->cache_h = h;
		s->cache_flags = o.flags;
		s->cache_vp = v.view_proj;
		s->cache_eye = v.eye;
		s->cache_time = now;
	}
	if (!tex)
		return;
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), tex);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
	gs_blend_state_pop();

	s->frames++;
	if (s->perf) {
		struct m3d_render_stats st;
		m3d_renderer_get_stats(s->r, &st);
		if (s->frames > 30) {
			s->perf_cpu += st.cpu_ms;
			s->perf_gpu += st.gpu_ms;
			s->perf_n++;
		}
		if (s->perf_n >= 120) {
			blog(LOG_INFO,
			     "[myobs-3d] perf %ux%u: cpu %.3f ms, gpu %.3f ms (avg of %d), draws %u, tris %u, lights %u, shadow maps %u",
			     w, h, s->perf_cpu / s->perf_n, s->perf_gpu / s->perf_n, s->perf_n, st.draw_calls, st.triangles,
			     st.lights, st.shadow_maps);
			s->perf_cpu = s->perf_gpu = 0;
			s->perf_n = 0;
		}
	}
	if (s->dump_path && s->frames == s->dump_frame) {
		if (!s->stage)
			s->stage = gs_stagesurface_create(w, h, GS_RGBA);
		if (s->stage) {
			gs_stage_texture(s->stage, tex);
			uint8_t *px;
			uint32_t ls;
			if (gs_stagesurface_map(s->stage, &px, &ls)) {
				struct dstr p = {0};
				dstr_copy(&p, s->dump_path);
				dstr_replace(&p, "{name}", obs_source_get_name(s->src));
				write_tga(p.array, px, ls, w, h);
				gs_stagesurface_unmap(s->stage);
				blog(LOG_INFO, "[myobs-3d] dumped %s", p.array);
				dstr_free(&p);
			}
		}
	}
}

/* ---- interaction ---- */

static void nav_begin(struct scene_src *s)
{
	if (s->nav_camera) {
		if (s->nav_synced)
			return;
		m3d_scene_lock(s->scene);
		struct m3d_node *c = m3d_scene_get_node(s->scene, s->scene->active_camera);
		if (c && c->kind == M3D_NODE_CAMERA) {
			struct matrix4 w;
			struct m3d_transform t;
			m3d_scene_world_matrix(s->scene, c->id, &w);
			m3d_transform_from_matrix(&t, &w);
			m3d_nav_from_transform(&s->nav.nav, &t, s->nav.nav.distance > 0.1f ? s->nav.nav.distance : 6.0f);
			s->nav.nav.fov = c->camera.fov;
		}
		m3d_scene_unlock(s->scene);
		s->nav_synced = true;
	} else if (!s->nav_active) {
		/* start from what the output currently shows */
		m3d_scene_lock(s->scene);
		struct m3d_node *c = m3d_scene_get_node(s->scene, s->scene->active_camera);
		if (c && c->kind == M3D_NODE_CAMERA) {
			struct matrix4 w;
			struct m3d_transform t;
			m3d_scene_world_matrix(s->scene, c->id, &w);
			m3d_transform_from_matrix(&t, &w);
			m3d_nav_from_transform(&s->nav.nav, &t, 6.0f);
			s->nav.nav.fov = c->camera.fov;
		}
		m3d_scene_unlock(s->scene);
		s->nav_active = true;
	}
}

/* camera mode: write the nav into the active camera (world -> local of its parent) */
static void nav_apply(struct scene_src *s)
{
	if (!s->nav_camera)
		return;
	m3d_scene_lock(s->scene);
	struct m3d_node *c = m3d_scene_get_node(s->scene, s->scene->active_camera);
	if (c && c->kind == M3D_NODE_CAMERA) {
		struct m3d_transform t;
		m3d_nav_to_transform(&s->nav.nav, &t);
		if (c->parent) {
			struct matrix4 w, pw, inv, l;
			m3d_transform_to_matrix(&w, &t);
			m3d_scene_world_matrix(s->scene, c->parent, &pw);
			matrix4_inv(&inv, &pw);
			matrix4_mul(&l, &w, &inv);
			m3d_transform_from_matrix(&t, &l);
		}
		struct vec3 keep_scale = c->local.scale;
		c->local = t;
		c->local.scale = keep_scale;
		m3d_scene_changed(s->scene, M3D_CHANGE_NODE, c->id);
	}
	m3d_scene_unlock(s->scene);
}

static void src_mouse_click(void *data, const struct obs_mouse_event *e, int32_t type, bool up, uint32_t clicks)
{
	(void)clicks;
	struct scene_src *s = data;
	uint32_t w, h;
	out_size(s, &w, &h);
	if (!up)
		nav_begin(s);
	m3d_navctl_mouse_click(&s->nav, e, type, up, w, h);
}

static void src_mouse_move(void *data, const struct obs_mouse_event *e, bool leave)
{
	struct scene_src *s = data;
	uint32_t w, h;
	out_size(s, &w, &h);
	if (m3d_navctl_mouse_move(&s->nav, e, leave, w, h))
		nav_apply(s);
}

static void src_mouse_wheel(void *data, const struct obs_mouse_event *e, int x, int y)
{
	struct scene_src *s = data;
	nav_begin(s);
	if (m3d_navctl_mouse_wheel(&s->nav, e, x, y))
		nav_apply(s);
}

static void src_key_click(void *data, const struct obs_key_event *e, bool up)
{
	struct scene_src *s = data;
	uint32_t vk = e->native_vkey;
	if (!up && vk == 0x60) { /* numpad 0: back to the active camera view */
		s->nav_active = false;
		s->nav_synced = false;
		return;
	}
	if (!up && vk == 0x6E) { /* numpad . : frame everything */
		nav_begin(s);
		struct vec3 mn, mx;
		if (m3d_scene_node_bounds(s->scene, 0, true, &mn, &mx)) {
			m3d_nav_frame(&s->nav.nav, &mn, &mx);
			nav_apply(s);
		}
		return;
	}
	if (!up)
		nav_begin(s);
	if (m3d_navctl_key(&s->nav, e, up))
		nav_apply(s);
}

static void src_focus(void *data, bool focus)
{
	struct scene_src *s = data;
	if (!focus) {
		memset(s->nav.keys, 0, sizeof(s->nav.keys));
		s->nav.drag = 0;
	}
}

/* frees what only a visible scene needs (graphics thread). The scene itself (nodes, keys, settings) stays. */
static void src_sleep(struct scene_src *s)
{
	obs_enter_graphics();
	m3d_renderer_destroy(s->r);
	s->r = NULL;
	gs_stagesurface_destroy(s->stage);
	s->stage = NULL;
	s->cache_tex = NULL;
	s->cache_ok = false;
	size_t n = 0;
	m3d_scene_lock(s->scene);
	for (size_t i = 0; i < m3d_scene_node_count(s->scene); i++) {
		struct m3d_node *nd = m3d_scene_node_at(s->scene, i);
		if (nd->rt) {
			m3d_render_node_rt_free(nd); /* layer captures, curved layer meshes, model references */
			n++;
		}
	}
	m3d_scene_unlock(s->scene);
	m3d_render_collect_garbage();
	if (os_atomic_load_long(&g_showing) == 0)
		m3d_texture_cache_clear();
	obs_leave_graphics();
	s->asleep = true;
	blog(LOG_INFO, "[myobs-3d] '%s' hidden: renderer and %zu node buffers freed (models follow after 30 s unused)",
	     obs_source_get_name(s->src), n);
}

static void src_show(void *data)
{
	struct scene_src *s = data;
	os_atomic_inc_long(&g_showing);
	s->sleep_pending = false;
	s->asleep = false;
	s->cache_dirty = true;
	if (s->resume_anim) {
		s->resume_anim = false;
		m3d_scene_lock(s->scene);
		s->scene->anim.playing = true; /* same frame as when it was hidden */
		m3d_scene_unlock(s->scene);
	}
}

static void src_hide(void *data)
{
	struct scene_src *s = data;
	os_atomic_dec_long(&g_showing);
	m3d_scene_lock(s->scene);
	s->resume_anim = s->scene->anim.playing;
	s->scene->anim.playing = false;
	m3d_scene_unlock(s->scene);
	s->sleep_pending = true; /* freed on the next tick (graphics thread, outside the scene render) */
}

static void src_tick(void *data, float seconds)
{
	struct scene_src *s = data;
	if (s->sleep_pending) {
		s->sleep_pending = false;
		if (!obs_source_showing(s->src))
			src_sleep(s);
	}
	if (s->asleep)
		m3d_asset_cache_trim(); /* nothing renders: unused models still get freed (the clock below still runs
					 * if the Studio plays the hidden scene) */
	if (m3d_navctl_tick(&s->nav, seconds))
		nav_apply(s);
	/* keyframe animation: the scene clock runs here (one source per scene), the Studio follows */
	if (s->scene->anim.playing) {
		m3d_scene_lock(s->scene);
		m3d_anim_tick(s->scene, seconds);
		m3d_scene_unlock(s->scene);
	}
}

/* ---- animation control (hotkeys, properties buttons, going on air) ---- */

static void anim_play(struct scene_src *s, int mode) /* 0 toggle, 1 play, 2 pause, 3 restart */
{
	m3d_scene_lock(s->scene);
	struct m3d_anim *a = &s->scene->anim;
	if (mode == 3) {
		a->dir = 1;
		m3d_anim_set_time(s->scene, a->start);
		a->playing = true;
	} else {
		bool play = mode == 0 ? !a->playing : mode == 1;
		if (play && a->loop == M3D_LOOP_ONCE && a->time >= a->end)
			m3d_anim_set_time(s->scene, a->start); /* finished: play again from the start */
		a->playing = play;
	}
	m3d_scene_unlock(s->scene);
}

static void src_activate(void *data)
{
	struct scene_src *s = data;
	m3d_scene_lock(s->scene);
	const struct m3d_anim *a = &s->scene->anim;
	/* autoplay starts from the top only when the animation is not part way through: a scene that was hidden
	 * mid-animation carries on from the same frame (src_show) */
	bool midway = a->time > a->start && !(a->loop == M3D_LOOP_ONCE && a->time >= a->end);
	bool go = a->autoplay && a->tracks.num && !a->playing && !s->resume_anim && !midway;
	m3d_scene_unlock(s->scene);
	if (go)
		anim_play(s, 3);
}

static void hk_play(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	(void)id;
	(void)hk;
	if (pressed)
		anim_play(data, 0);
}

static void hk_restart(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	(void)id;
	(void)hk;
	if (pressed)
		anim_play(data, 3);
}

static void hk_stop(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	(void)id;
	(void)hk;
	struct scene_src *s = data;
	if (!pressed)
		return;
	m3d_scene_lock(s->scene);
	s->scene->anim.playing = false;
	m3d_anim_set_time(s->scene, s->scene->anim.start);
	m3d_scene_unlock(s->scene);
}

static bool anim_play_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	(void)props;
	(void)p;
	if (data)
		anim_play(data, 0);
	return false;
}

static bool anim_restart_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	(void)props;
	(void)p;
	if (data)
		anim_play(data, 3);
	return false;
}

/* ---- properties ---- */

static bool open_studio_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	(void)props;
	(void)p;
	struct scene_src *s = data;
	if (!s)
		return false;
	myobs3d_open_studio(s->src);
	return false;
}

static bool reset_view_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	(void)props;
	(void)p;
	struct scene_src *s = data;
	if (!s)
		return false;
	s->nav_active = false;
	s->nav_synced = false;
	return false;
}

static bool add_demo_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	(void)props;
	(void)p;
	struct scene_src *s = data;
	if (!s)
		return false;
	build_demo(s->scene, NULL, NULL);
	myobs3d_source_store(s->src);
	return true;
}

static bool add_source_names(void *param, obs_source_t *src)
{
	obs_property_t *list = param;
	uint32_t flags = obs_source_get_output_flags(src);
	const char *name = obs_source_get_name(src);
	if ((flags & OBS_SOURCE_VIDEO) && name && *name && !myobs3d_is_scene_source(src))
		obs_property_list_add_string(list, name, name);
	return true;
}

static obs_properties_t *src_properties(void *data)
{
	struct scene_src *s = data;
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_button2(props, "open_studio", T("OpenStudio"), open_studio_clicked, s);

	obs_property_t *cam = obs_properties_add_list(props, "active_camera", T("ActiveCamera"), OBS_COMBO_TYPE_LIST,
						     OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(cam, T("DefaultView"), 0);
	if (s) {
		m3d_scene_lock(s->scene);
		for (size_t i = 0; i < m3d_scene_node_count(s->scene); i++) {
			struct m3d_node *n = m3d_scene_node_at(s->scene, i);
			if (n->kind == M3D_NODE_CAMERA)
				obs_property_list_add_int(cam, n->name, n->id);
		}
		/* show current values (the editor may have changed them) */
		obs_data_t *st = obs_source_get_settings(s->src);
		env_to_settings(s->scene, st);
		obs_data_release(st);
		m3d_scene_unlock(s->scene);
	}

	obs_property_t *nav = obs_properties_add_list(props, "nav_mode", T("NavMode"), OBS_COMBO_TYPE_LIST,
						     OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(nav, T("NavMode.Viewport"), 0);
	obs_property_list_add_int(nav, T("NavMode.Camera"), 1);
	obs_property_set_long_description(nav, T("NavMode.Help"));
	obs_properties_add_button2(props, "reset_view", T("ResetView"), reset_view_clicked, s);

	obs_properties_t *g = obs_properties_create();
	obs_properties_add_int(g, "width", T("Width"), 0, 8192, 1);
	obs_properties_add_int(g, "height", T("Height"), 0, 8192, 1);
	obs_property_t *aa = obs_properties_add_list(g, "aa", T("AA"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(aa, T("AA.None"), M3D_AA_NONE);
	obs_property_list_add_int(aa, T("AA.FXAA"), M3D_AA_FXAA);
	obs_property_list_add_int(aa, T("AA.SSAA"), M3D_AA_SSAA2);
	obs_properties_add_int_slider(g, "max_lights", T("MaxLights"), 1, 8, 1);
	obs_properties_add_bool(g, "normal_maps", T("NormalMaps"));
	obs_properties_add_bool(g, "overlays", T("Overlays"));
	obs_properties_add_group(props, "quality", T("Quality"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_property_t *bg = obs_properties_add_list(g, "bg_mode", T("Background"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(bg, T("Background.Color"), M3D_BG_COLOR);
	obs_property_list_add_int(bg, T("Background.Gradient"), M3D_BG_GRADIENT);
	obs_property_list_add_int(bg, T("Background.Source"), M3D_BG_SOURCE);
	obs_property_list_add_int(bg, T("Background.None"), M3D_BG_NONE);
	obs_properties_add_color_alpha(g, "bg_color", T("BgColor"));
	obs_properties_add_color_alpha(g, "bg_color2", T("BgColor2"));
	obs_property_t *bs = obs_properties_add_list(g, "bg_source", T("BgSource"), OBS_COMBO_TYPE_EDITABLE,
						    OBS_COMBO_FORMAT_STRING);
	obs_enum_sources(add_source_names, bs);
	obs_enum_scenes(add_source_names, bs);
	obs_properties_add_color(g, "ambient_color", T("Ambient"));
	obs_properties_add_float_slider(g, "ambient_intensity", T("AmbientIntensity"), 0, 4, 0.01);
	obs_property_t *fog = obs_properties_add_list(g, "fog_mode", T("Fog"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(fog, T("Fog.Off"), M3D_FOG_OFF);
	obs_property_list_add_int(fog, T("Fog.Linear"), M3D_FOG_LINEAR);
	obs_property_list_add_int(fog, T("Fog.Exp"), M3D_FOG_EXP);
	obs_property_list_add_int(fog, T("Fog.Exp2"), M3D_FOG_EXP2);
	obs_properties_add_color(g, "fog_color", T("FogColor"));
	obs_properties_add_float(g, "fog_start", T("FogStart"), 0, 10000, 0.5);
	obs_properties_add_float(g, "fog_end", T("FogEnd"), 0, 10000, 0.5);
	obs_properties_add_float_slider(g, "fog_density", T("FogDensity"), 0, 1, 0.001);
	obs_properties_add_group(props, "environment", T("Environment"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "shadows", T("Shadows"));
	obs_property_t *ss = obs_properties_add_list(g, "shadow_size", T("ShadowSize"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(ss, "512", 512);
	obs_property_list_add_int(ss, "1024", 1024);
	obs_property_list_add_int(ss, "2048", 2048);
	obs_property_list_add_int(ss, "4096", 4096);
	obs_property_t *pcf = obs_properties_add_list(g, "shadow_pcf", T("ShadowSoft"), OBS_COMBO_TYPE_LIST,
						     OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(pcf, T("ShadowSoft.Hard"), 0);
	obs_property_list_add_int(pcf, T("ShadowSoft.Soft"), 1);
	obs_property_list_add_int(pcf, T("ShadowSoft.Softer"), 2);
	obs_properties_add_float_slider(g, "shadow_bias", T("ShadowBias"), 0, 10, 0.1);
	obs_properties_add_float(g, "shadow_distance", T("ShadowDistance"), 1, 1000, 1);
	obs_properties_add_group(props, "shadows_group", T("ShadowsGroup"), OBS_GROUP_NORMAL, g);

	obs_properties_add_button2(props, "anim_play", T("AnimPlayPause"), anim_play_clicked, s);
	obs_properties_add_button2(props, "anim_restart", T("AnimRestart"), anim_restart_clicked, s);
	obs_properties_add_button2(props, "add_demo", T("AddDemo"), add_demo_clicked, s);
	return props;
}

static void proc_get_scene(void *data, calldata_t *cd)
{
	struct scene_src *s = data;
	m3d_scene_addref(s->scene);
	calldata_set_ptr(cd, "scene", s->scene);
}

static void *src_create_with_proc(obs_data_t *st, obs_source_t *source)
{
	struct scene_src *s = src_create(st, source);
	proc_handler_t *ph = obs_source_get_proc_handler(source);
	proc_handler_add(ph, "void get_scene(out ptr scene)", proc_get_scene, s);
	return s;
}

struct obs_source_info m3d_scene_source_info = {
	.id = MYOBS3D_SOURCE_ID,
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_INTERACTION,
	.get_name = src_name,
	.create = src_create_with_proc,
	.destroy = src_destroy,
	.update = src_update,
	.get_defaults = src_defaults,
	.get_properties = src_properties,
	.save = src_save,
	.get_width = src_width,
	.get_height = src_height,
	.video_render = src_render,
	.video_tick = src_tick,
	.activate = src_activate,
	.show = src_show,
	.hide = src_hide,
	.mouse_click = src_mouse_click,
	.mouse_move = src_mouse_move,
	.mouse_wheel = src_mouse_wheel,
	.key_click = src_key_click,
	.focus = src_focus,
	.icon_type = OBS_ICON_TYPE_CUSTOM,
};
