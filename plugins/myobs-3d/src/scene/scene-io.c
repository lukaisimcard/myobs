/*
 * Scene <-> obs_data (JSON).
 *
 * Node settings keys (m3d_node_get_settings / m3d_node_update, also used for saving):
 *   id (int), name, kind ("empty"|"mesh"|"layer"|"light"|"camera"), parent (int, save only),
 *   visible, locked, pos {x,y,z}, rot {x,y,z,w} (quaternion), euler {x,y,z} (degrees, YXZ; applied by
 *   update only when "rot" is absent), scale {x,y,z}
 *   mesh:   primitive ("cube"|"sphere"|"plane"|"cylinder"|"cone"|"torus"|"asset"), asset_path, segments,
 *           material_override, cast_shadows, receive_shadows, shadow_strength, shadow_only, material {...}
 *   material: base_color {x,y,z,w}, base_tex, normal_tex, normal_scale, metallic, roughness,
 *           emissive {x,y,z}, emissive_strength, alpha_mode ("opaque"|"mask"|"blend"), alpha_cutoff,
 *           double_sided, unlit (mesh "material" is the resolved one: library entry or inline)
 *           material_id (library entry, 0 = inline), material_slots [ids] (assets, per asset material),
 *           material_name (get only), modifiers [ {type, enabled, show_viewport, ...} ] (modifiers.c)
 *           fx { preset ("none"|"fog"|"mist"|"smoke"|"steam"|"fire"|"torch"|"sparks"|"embers"|"snow"|"rain"|
 *                "dust"|"fireflies"|"confetti"|"bubbles": a changed preset resets the values first),
 *                type ("none"|"fog"|"smoke"|"fire"|"particles"), color, color2, density, intensity, speed,
 *                noise_scale, detail, softness, lit, count, lifetime, size, size_end, spread, gravity, stretch,
 *                additive, emit ("volume"|"bottom"|"top"|"center"), shape ("soft"|"disc"|"ring"|"square"|"star"),
 *                contain, color_random, seed }
 *   layer:  source, width, alpha, two_sided, billboard, curve, lit, opacity, cast_shadows, shadow_cutoff,
 *           receive_shadows, shadow_strength, shadow_only
 *   light:  light_type ("directional"|"point"|"spot"), color {x,y,z}, intensity, range, inner_cone,
 *           outer_cone, cast_shadows, shadow_softness (-1 scene), shadow_resolution (0 scene), shadow_bias (x)
 *   camera: projection ("perspective"|"ortho"), fov, ortho_size, znear, zfar, active (bool, get only)
 * Environment keys (m3d_env_get_settings / m3d_env_update):
 *   bg_mode ("color"|"gradient"|"source"|"none"), bg_color {x,y,z,w}, bg_color2, bg_source,
 *   ambient {x,y,z}, ambient_intensity, fog_mode ("off"|"linear"|"exp"|"exp2"), fog_color, fog_start,
 *   fog_end, fog_density, shadows, shadow_size, shadow_bias, shadow_pcf, shadow_distance,
 *   aa ("none"|"fxaa"|"ssaa2"), normal_maps, max_lights, active_camera (int)
 * Scene: { version: 2, next_id, env {...}, materials: [ {id, name, material keys} ],
 *         nodes: [ node settings in tree order (parents first) ],
 *         animation: { start, end, fps, speed, loop ("once"|"repeat"|"pingpong"), autoplay, playing, time,
 *                      tracks: [ {node (0 = env), path (see scene.h), keys: [ {t, v, interp} ]} ] } }
 * Version 1 saves have no "materials": inline mesh materials are migrated into the library on load.
 */
#include "scene.h"
#include "m3d-math.h"
#include "modifiers.h"
#include <util/bmem.h>

struct m3d_node *m3d_scene_new_node_internal(m3d_scene *s, int kind, const char *name, m3d_id id);

static int str_index(const char *v, const char *const *names, int count, int def)
{
	if (!v || !*v)
		return def;
	for (int i = 0; i < count; i++)
		if (strcmp(v, names[i]) == 0)
			return i;
	return def;
}

static const char *alpha_names[] = {"opaque", "mask", "blend"};
static const char *light_names[] = {"directional", "point", "spot"};
static const char *proj_names[] = {"perspective", "ortho"};
static const char *bg_names[] = {"color", "gradient", "source", "none"};
static const char *fog_names[] = {"off", "linear", "exp", "exp2"};
static const char *aa_names[] = {"none", "fxaa", "ssaa2"};
static const char *sources_lit_names[] = {"layer", "all", "none"};
static const char *kind_names[] = {"empty", "mesh", "layer", "light", "camera"};
static const char *prim_names[] = {"asset", "cube", "sphere", "plane", "cylinder", "cone", "torus"};
static const char *fx_type_names[] = {"none", "fog", "smoke", "fire", "particles"};
static const char *fx_preset_names[] = {"none",     "fog",  "mist", "smoke",     "steam",    "fire",    "torch", "sparks",
					"embers",   "snow", "rain", "dust",      "fireflies", "confetti", "bubbles"};
static const char *fx_emit_names[] = {"volume", "bottom", "top", "center"};
static const char *fx_shape_names[] = {"soft", "disc", "ring", "square", "star"};

#define HAS(d, k) obs_data_has_user_value(d, k)
#define GETB(d, k, f) \
	if (HAS(d, k))    \
	(f) = obs_data_get_bool(d, k)
#define GETF(d, k, f) \
	if (HAS(d, k))    \
	(f) = (float)obs_data_get_double(d, k)
#define GETI(d, k, f) \
	if (HAS(d, k))    \
	(f) = (int)obs_data_get_int(d, k)
#define GETV3(d, k, f) \
	if (HAS(d, k))     \
	obs_data_get_vec3(d, k, &(f))
#define GETV4(d, k, f) \
	if (HAS(d, k))     \
	obs_data_get_vec4(d, k, &(f))
#define GETS(d, k, f) \
	if (HAS(d, k))    \
	m3d_set_str(&(f), obs_data_get_string(d, k))
#define GETE(d, k, f, names) \
	if (HAS(d, k))       \
	(f) = str_index(obs_data_get_string(d, k), names, (int)(sizeof(names) / sizeof(names[0])), (f))

static void set_str(obs_data_t *d, const char *k, const char *v)
{
	obs_data_set_string(d, k, v ? v : "");
}

static obs_data_t *material_save(const struct m3d_material *m)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_vec4(d, "base_color", &m->base_color);
	set_str(d, "base_tex", m->base_tex);
	set_str(d, "normal_tex", m->normal_tex);
	obs_data_set_double(d, "normal_scale", m->normal_scale);
	obs_data_set_double(d, "metallic", m->metallic);
	obs_data_set_double(d, "roughness", m->roughness);
	obs_data_set_vec3(d, "emissive", &m->emissive);
	obs_data_set_double(d, "emissive_strength", m->emissive_strength);
	obs_data_set_string(d, "alpha_mode", alpha_names[m->alpha_mode >= 0 && m->alpha_mode < 3 ? m->alpha_mode : 0]);
	obs_data_set_double(d, "alpha_cutoff", m->alpha_cutoff);
	obs_data_set_bool(d, "double_sided", m->double_sided);
	obs_data_set_bool(d, "unlit", m->unlit);
	return d;
}

static void material_load(struct m3d_material *m, obs_data_t *d)
{
	GETV4(d, "base_color", m->base_color);
	GETS(d, "base_tex", m->base_tex);
	GETS(d, "normal_tex", m->normal_tex);
	GETF(d, "normal_scale", m->normal_scale);
	GETF(d, "metallic", m->metallic);
	GETF(d, "roughness", m->roughness);
	GETV3(d, "emissive", m->emissive);
	GETF(d, "emissive_strength", m->emissive_strength);
	GETE(d, "alpha_mode", m->alpha_mode, alpha_names);
	GETF(d, "alpha_cutoff", m->alpha_cutoff);
	GETB(d, "double_sided", m->double_sided);
	GETB(d, "unlit", m->unlit);
}

#define ENUM_NAME(names, v) names[((v) >= 0 && (size_t)(v) < sizeof(names) / sizeof(names[0])) ? (v) : 0]

static obs_data_t *fx_save(const struct m3d_fxdata *f)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "preset", ENUM_NAME(fx_preset_names, f->preset));
	obs_data_set_string(d, "type", ENUM_NAME(fx_type_names, f->type));
	obs_data_set_vec3(d, "color", &f->color);
	obs_data_set_vec3(d, "color2", &f->color2);
	obs_data_set_double(d, "density", f->density);
	obs_data_set_double(d, "intensity", f->intensity);
	obs_data_set_double(d, "speed", f->speed);
	obs_data_set_double(d, "noise_scale", f->noise_scale);
	obs_data_set_double(d, "detail", f->detail);
	obs_data_set_double(d, "softness", f->softness);
	obs_data_set_bool(d, "lit", f->lit);
	obs_data_set_int(d, "count", f->count);
	obs_data_set_double(d, "lifetime", f->lifetime);
	obs_data_set_double(d, "size", f->size);
	obs_data_set_double(d, "size_end", f->size_end);
	obs_data_set_double(d, "spread", f->spread);
	obs_data_set_double(d, "gravity", f->gravity);
	obs_data_set_double(d, "stretch", f->stretch);
	obs_data_set_bool(d, "additive", f->additive);
	obs_data_set_string(d, "emit", ENUM_NAME(fx_emit_names, f->emit_from));
	obs_data_set_string(d, "shape", ENUM_NAME(fx_shape_names, f->shape));
	obs_data_set_bool(d, "contain", f->contain);
	obs_data_set_double(d, "color_random", f->color_random);
	obs_data_set_int(d, "seed", f->seed);
	return d;
}

/* "preset" (when it differs from the current one) resets every value to the preset first, then the other keys
 * present are applied; "type" alone switching from none picks that type's first preset */
static void fx_load(struct m3d_fxdata *f, obs_data_t *d)
{
	if (HAS(d, "preset")) {
		int p = str_index(obs_data_get_string(d, "preset"), fx_preset_names,
				  (int)(sizeof(fx_preset_names) / sizeof(fx_preset_names[0])), f->preset);
		if (p != f->preset)
			m3d_fxdata_apply_preset(f, p);
	} else if (HAS(d, "type")) {
		int t = str_index(obs_data_get_string(d, "type"), fx_type_names,
				  (int)(sizeof(fx_type_names) / sizeof(fx_type_names[0])), f->type);
		if (t != f->type) {
			static const int first[M3D_FX_TYPE_COUNT] = {M3D_FXP_NONE, M3D_FXP_FOG, M3D_FXP_SMOKE, M3D_FXP_FIRE,
								     M3D_FXP_SPARKS};
			m3d_fxdata_apply_preset(f, first[t]);
		}
	}
	GETE(d, "type", f->type, fx_type_names);
	GETV3(d, "color", f->color);
	GETV3(d, "color2", f->color2);
	GETF(d, "density", f->density);
	GETF(d, "intensity", f->intensity);
	GETF(d, "speed", f->speed);
	GETF(d, "noise_scale", f->noise_scale);
	GETF(d, "detail", f->detail);
	GETF(d, "softness", f->softness);
	GETB(d, "lit", f->lit);
	GETI(d, "count", f->count);
	GETF(d, "lifetime", f->lifetime);
	GETF(d, "size", f->size);
	GETF(d, "size_end", f->size_end);
	GETF(d, "spread", f->spread);
	GETF(d, "gravity", f->gravity);
	GETF(d, "stretch", f->stretch);
	GETB(d, "additive", f->additive);
	GETE(d, "emit", f->emit_from, fx_emit_names);
	GETE(d, "shape", f->shape, fx_shape_names);
	GETB(d, "contain", f->contain);
	GETF(d, "color_random", f->color_random);
	GETI(d, "seed", f->seed);
	f->count = f->count < 1 ? 1 : (f->count > 20000 ? 20000 : f->count);
	f->lifetime = m3d_clampf(f->lifetime, 0.05f, 120.0f);
	f->softness = m3d_clampf(f->softness, 0.0f, 0.5f);
	f->detail = m3d_clampf(f->detail, 0.0f, 1.0f);
	f->density = fmaxf(f->density, 0.0f);
	f->size = fmaxf(f->size, 0.0005f);
	f->size_end = fmaxf(f->size_end, 0.0f);
	f->noise_scale = fmaxf(f->noise_scale, 0.0f);
	f->spread = m3d_clampf(f->spread, 0.0f, 180.0f);
	f->stretch = fmaxf(f->stretch, 0.0f);
	f->color_random = m3d_clampf(f->color_random, 0.0f, 1.0f);
}

static obs_data_t *node_save(m3d_scene *s, const struct m3d_node *n)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "id", n->id);
	set_str(d, "name", n->name);
	obs_data_set_string(d, "kind", kind_names[n->kind]);
	obs_data_set_int(d, "parent", n->parent);
	obs_data_set_bool(d, "visible", n->visible);
	obs_data_set_bool(d, "locked", n->locked);
	obs_data_set_vec3(d, "pos", &n->local.pos);
	obs_data_set_quat(d, "rot", &n->local.rot);
	obs_data_set_vec3(d, "scale", &n->local.scale);
	switch (n->kind) {
	case M3D_NODE_MESH: {
		const struct m3d_mesh_data *m = &n->mesh;
		obs_data_set_string(d, "primitive", prim_names[m->primitive >= 0 && m->primitive < M3D_PRIM_COUNT ? m->primitive : 1]);
		set_str(d, "asset_path", m->asset_path);
		obs_data_set_int(d, "segments", m->segments);
		obs_data_set_bool(d, "material_override", m->material_override);
		obs_data_set_bool(d, "cast_shadows", m->cast_shadows);
		obs_data_set_bool(d, "receive_shadows", m->receive_shadows);
		obs_data_set_double(d, "shadow_strength", m->shadow_strength);
		obs_data_set_bool(d, "shadow_only", m->shadow_only);
		obs_data_t *md = material_save(m3d_node_material(s, n));
		obs_data_set_obj(d, "material", md);
		obs_data_release(md);
		obs_data_t *fd = fx_save(&m->fx);
		obs_data_set_obj(d, "fx", fd);
		obs_data_release(fd);
		m3d_mesh_materials_save(s, n, d);
		obs_data_array_t *mods = m3d_mesh_modifiers_save(&n->mesh);
		obs_data_set_array(d, "modifiers", mods);
		obs_data_array_release(mods);
		break;
	}
	case M3D_NODE_LAYER: {
		const struct m3d_layer_data *l = &n->layer;
		set_str(d, "source", l->source);
		obs_data_set_double(d, "width", l->width);
		obs_data_set_bool(d, "alpha", l->alpha);
		obs_data_set_bool(d, "two_sided", l->two_sided);
		obs_data_set_bool(d, "billboard", l->billboard);
		obs_data_set_double(d, "curve", l->curve);
		obs_data_set_bool(d, "lit", l->lit);
		obs_data_set_double(d, "opacity", l->opacity);
		obs_data_set_bool(d, "cast_shadows", l->cast_shadows);
		obs_data_set_double(d, "shadow_cutoff", l->shadow_cutoff);
		obs_data_set_bool(d, "receive_shadows", l->receive_shadows);
		obs_data_set_double(d, "shadow_strength", l->shadow_strength);
		obs_data_set_bool(d, "shadow_only", l->shadow_only);
		break;
	}
	case M3D_NODE_LIGHT: {
		const struct m3d_light_data *l = &n->light;
		obs_data_set_string(d, "light_type", light_names[l->type >= 0 && l->type < 3 ? l->type : 1]);
		obs_data_set_vec3(d, "color", &l->color);
		obs_data_set_double(d, "intensity", l->intensity);
		obs_data_set_double(d, "range", l->range);
		obs_data_set_double(d, "inner_cone", l->inner_cone);
		obs_data_set_double(d, "outer_cone", l->outer_cone);
		obs_data_set_bool(d, "cast_shadows", l->cast_shadows);
		obs_data_set_int(d, "shadow_softness", l->shadow_softness);
		obs_data_set_int(d, "shadow_resolution", l->shadow_resolution);
		obs_data_set_double(d, "shadow_bias", l->shadow_bias);
		break;
	}
	case M3D_NODE_CAMERA: {
		const struct m3d_camera_data *c = &n->camera;
		obs_data_set_string(d, "projection", proj_names[c->projection == 1 ? 1 : 0]);
		obs_data_set_double(d, "fov", c->fov);
		obs_data_set_double(d, "ortho_size", c->ortho_size);
		obs_data_set_double(d, "znear", c->znear);
		obs_data_set_double(d, "zfar", c->zfar);
		obs_data_set_bool(d, "active", s && s->active_camera == n->id);
		break;
	}
	}
	return d;
}

static void node_load(struct m3d_node *n, obs_data_t *d)
{
	if (HAS(d, "name"))
		m3d_node_set_name(n, obs_data_get_string(d, "name"));
	GETB(d, "visible", n->visible);
	GETB(d, "locked", n->locked);
	GETV3(d, "pos", n->local.pos);
	if (HAS(d, "rot")) {
		obs_data_get_quat(d, "rot", &n->local.rot);
		if (quat_dot(&n->local.rot, &n->local.rot) < 1e-12f)
			quat_identity(&n->local.rot);
	} else if (HAS(d, "euler")) {
		struct vec3 e;
		obs_data_get_vec3(d, "euler", &e);
		m3d_quat_from_euler(&n->local.rot, &e);
	}
	GETV3(d, "scale", n->local.scale);
	switch (n->kind) {
	case M3D_NODE_MESH: {
		struct m3d_mesh_data *m = &n->mesh;
		GETE(d, "primitive", m->primitive, prim_names);
		GETS(d, "asset_path", m->asset_path);
		GETI(d, "segments", m->segments);
		m->segments = m->segments < 3 ? 3 : (m->segments > 256 ? 256 : m->segments);
		GETB(d, "material_override", m->material_override);
		GETB(d, "cast_shadows", m->cast_shadows);
		GETB(d, "receive_shadows", m->receive_shadows);
		GETF(d, "shadow_strength", m->shadow_strength);
		GETB(d, "shadow_only", m->shadow_only);
		obs_data_t *md = obs_data_get_obj(d, "material");
		if (md) {
			material_load(&m->material, md);
			obs_data_release(md);
		}
		obs_data_t *fd = obs_data_get_obj(d, "fx");
		if (fd) {
			fx_load(&m->fx, fd);
			obs_data_release(fd);
		}
		m3d_mesh_materials_load(n, d);
		if (HAS(d, "modifiers")) {
			obs_data_array_t *mods = obs_data_get_array(d, "modifiers");
			m3d_mesh_modifiers_load(&n->mesh, mods);
			obs_data_array_release(mods);
		}
		break;
	}
	case M3D_NODE_LAYER: {
		struct m3d_layer_data *l = &n->layer;
		GETS(d, "source", l->source);
		GETF(d, "width", l->width);
		GETB(d, "alpha", l->alpha);
		GETB(d, "two_sided", l->two_sided);
		GETB(d, "billboard", l->billboard);
		GETF(d, "curve", l->curve);
		GETB(d, "lit", l->lit);
		GETF(d, "opacity", l->opacity);
		GETB(d, "cast_shadows", l->cast_shadows);
		GETF(d, "shadow_cutoff", l->shadow_cutoff);
		GETB(d, "receive_shadows", l->receive_shadows);
		GETF(d, "shadow_strength", l->shadow_strength);
		GETB(d, "shadow_only", l->shadow_only);
		break;
	}
	case M3D_NODE_LIGHT: {
		struct m3d_light_data *l = &n->light;
		GETE(d, "light_type", l->type, light_names);
		GETV3(d, "color", l->color);
		GETF(d, "intensity", l->intensity);
		GETF(d, "range", l->range);
		GETF(d, "inner_cone", l->inner_cone);
		GETF(d, "outer_cone", l->outer_cone);
		GETB(d, "cast_shadows", l->cast_shadows);
		GETI(d, "shadow_softness", l->shadow_softness);
		GETI(d, "shadow_resolution", l->shadow_resolution);
		GETF(d, "shadow_bias", l->shadow_bias);
		break;
	}
	case M3D_NODE_CAMERA: {
		struct m3d_camera_data *c = &n->camera;
		GETE(d, "projection", c->projection, proj_names);
		GETF(d, "fov", c->fov);
		GETF(d, "ortho_size", c->ortho_size);
		GETF(d, "znear", c->znear);
		GETF(d, "zfar", c->zfar);
		c->fov = m3d_clampf(c->fov, 1.0f, 170.0f);
		if (c->znear < 1e-4f)
			c->znear = 1e-4f;
		if (c->zfar <= c->znear)
			c->zfar = c->znear * 1000.0f;
		break;
	}
	}
}

obs_data_t *m3d_node_get_settings(m3d_scene *s, m3d_id id)
{
	m3d_scene_lock(s);
	struct m3d_node *n = m3d_scene_get_node(s, id);
	obs_data_t *d = NULL;
	if (n) {
		d = node_save(s, n);
		struct vec3 e;
		m3d_quat_to_euler(&e, &n->local.rot);
		obs_data_set_vec3(d, "euler", &e);
	}
	m3d_scene_unlock(s);
	return d;
}

void m3d_node_update(m3d_scene *s, m3d_id id, obs_data_t *settings)
{
	m3d_scene_lock(s);
	struct m3d_node *n = m3d_scene_get_node(s, id);
	if (n && settings) {
		m3d_id old_mat = n->kind == M3D_NODE_MESH ? n->mesh.material_id : 0;
		struct m3d_material_entry *old_e = m3d_scene_get_material(s, old_mat);
		if (old_e && HAS(settings, "material_id") && !obs_data_get_int(settings, "material_id")) {
			/* unlink: keep a private copy of the shared material */
			m3d_material_free(&n->mesh.material);
			m3d_material_copy(&n->mesh.material, &old_e->mat);
		}
		node_load(n, settings);
		if (n->kind == M3D_NODE_MESH) {
			if (n->mesh.material_id && !m3d_scene_get_material(s, n->mesh.material_id))
				n->mesh.material_id = old_mat;
			struct m3d_material_entry *e = m3d_scene_get_material(s, n->mesh.material_id);
			obs_data_t *md = obs_data_get_obj(settings, "material");
			if (e && md) /* material edits go to the shared library entry (all users change) */
				m3d_material_update(s, e->id, md);
			obs_data_release(md);
		}
		if (n->kind == M3D_NODE_CAMERA && HAS(settings, "active") && obs_data_get_bool(settings, "active"))
			s->active_camera = n->id;
		m3d_scene_changed(s, M3D_CHANGE_NODE, id);
	}
	m3d_scene_unlock(s);
}

static obs_data_t *env_save(m3d_scene *s)
{
	const struct m3d_environment *e = &s->env;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "bg_mode", bg_names[e->bg_mode >= 0 && e->bg_mode < 4 ? e->bg_mode : 0]);
	obs_data_set_vec4(d, "bg_color", &e->bg_color);
	obs_data_set_vec4(d, "bg_color2", &e->bg_color2);
	set_str(d, "bg_source", e->bg_source);
	obs_data_set_vec3(d, "ambient", &e->ambient);
	obs_data_set_double(d, "ambient_intensity", e->ambient_intensity);
	obs_data_set_string(d, "fog_mode", fog_names[e->fog_mode >= 0 && e->fog_mode < 4 ? e->fog_mode : 0]);
	obs_data_set_vec3(d, "fog_color", &e->fog_color);
	obs_data_set_double(d, "fog_start", e->fog_start);
	obs_data_set_double(d, "fog_end", e->fog_end);
	obs_data_set_double(d, "fog_density", e->fog_density);
	obs_data_set_bool(d, "shadows", e->shadows);
	obs_data_set_int(d, "shadow_size", e->shadow_size);
	obs_data_set_double(d, "shadow_bias", e->shadow_bias);
	obs_data_set_int(d, "shadow_pcf", e->shadow_pcf);
	obs_data_set_double(d, "shadow_distance", e->shadow_distance);
	obs_data_set_string(d, "aa", aa_names[s->quality.aa >= 0 && s->quality.aa < 3 ? s->quality.aa : 1]);
	obs_data_set_bool(d, "normal_maps", s->quality.normal_maps);
	obs_data_set_int(d, "max_lights", s->quality.max_lights);
	obs_data_set_string(d, "sources_lit",
			    sources_lit_names[s->quality.sources_lit >= 0 && s->quality.sources_lit < 3 ? s->quality.sources_lit : 0]);
	obs_data_set_int(d, "active_camera", s->active_camera);
	return d;
}

static void env_load(m3d_scene *s, obs_data_t *d)
{
	struct m3d_environment *e = &s->env;
	GETE(d, "bg_mode", e->bg_mode, bg_names);
	GETV4(d, "bg_color", e->bg_color);
	GETV4(d, "bg_color2", e->bg_color2);
	GETS(d, "bg_source", e->bg_source);
	GETV3(d, "ambient", e->ambient);
	GETF(d, "ambient_intensity", e->ambient_intensity);
	GETE(d, "fog_mode", e->fog_mode, fog_names);
	GETV3(d, "fog_color", e->fog_color);
	GETF(d, "fog_start", e->fog_start);
	GETF(d, "fog_end", e->fog_end);
	GETF(d, "fog_density", e->fog_density);
	GETB(d, "shadows", e->shadows);
	GETI(d, "shadow_size", e->shadow_size);
	GETF(d, "shadow_bias", e->shadow_bias);
	GETI(d, "shadow_pcf", e->shadow_pcf);
	GETF(d, "shadow_distance", e->shadow_distance);
	GETE(d, "aa", s->quality.aa, aa_names);
	GETB(d, "normal_maps", s->quality.normal_maps);
	GETI(d, "max_lights", s->quality.max_lights);
	GETE(d, "sources_lit", s->quality.sources_lit, sources_lit_names);
	if (HAS(d, "active_camera"))
		s->active_camera = (m3d_id)obs_data_get_int(d, "active_camera");
	e->shadow_size = e->shadow_size < 256 ? 256 : (e->shadow_size > 4096 ? 4096 : e->shadow_size);
	e->shadow_pcf = e->shadow_pcf < 0 ? 0 : (e->shadow_pcf > 2 ? 2 : e->shadow_pcf);
	s->quality.max_lights = s->quality.max_lights < 1 ? 1 : (s->quality.max_lights > 8 ? 8 : s->quality.max_lights);
	if (e->shadow_distance < 1.0f)
		e->shadow_distance = 1.0f;
}

obs_data_t *m3d_env_get_settings(m3d_scene *s)
{
	m3d_scene_lock(s);
	obs_data_t *d = env_save(s);
	m3d_scene_unlock(s);
	return d;
}

void m3d_env_update(m3d_scene *s, obs_data_t *settings)
{
	if (!settings)
		return;
	m3d_scene_lock(s);
	env_load(s, settings);
	m3d_scene_changed(s, M3D_CHANGE_ENV, 0);
	m3d_scene_unlock(s);
}

static void save_rec(m3d_scene *s, obs_data_array_t *arr, m3d_id id, int depth)
{
	struct m3d_node *n = m3d_scene_get_node(s, id);
	if (!n || depth > 1000)
		return;
	obs_data_t *d = node_save(s, n);
	obs_data_array_push_back(arr, d);
	obs_data_release(d);
	for (size_t i = 0; i < n->children.num; i++)
		save_rec(s, arr, n->children.array[i], depth + 1);
}

obs_data_t *m3d_scene_save(m3d_scene *s)
{
	m3d_scene_lock(s);
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "version", 2);
	obs_data_set_int(d, "next_id", s->next_id);
	m3d_materials_save(s, d);
	obs_data_t *env = env_save(s);
	obs_data_set_obj(d, "env", env);
	obs_data_release(env);
	obs_data_array_t *arr = obs_data_array_create();
	for (size_t i = 0; i < s->roots.num; i++)
		save_rec(s, arr, s->roots.array[i], 0);
	obs_data_set_array(d, "nodes", arr);
	obs_data_array_release(arr);
	obs_data_t *anim = m3d_anim_save(s);
	obs_data_set_obj(d, "animation", anim);
	obs_data_release(anim);
	m3d_scene_unlock(s);
	return d;
}

void m3d_scene_load(m3d_scene *s, obs_data_t *data)
{
	m3d_scene_lock(s);
	m3d_scene_clear(s);
	m3d_environment_default(&s->env);
	s->quality.aa = M3D_AA_FXAA;
	s->quality.normal_maps = true;
	s->quality.max_lights = 8;
	s->next_id = 1;
	if (data) {
		obs_data_t *env = obs_data_get_obj(data, "env");
		if (env) {
			env_load(s, env);
			obs_data_release(env);
		}
		m3d_materials_load(s, data);
		obs_data_array_t *arr = obs_data_get_array(data, "nodes");
		size_t cnt = obs_data_array_count(arr);
		for (size_t i = 0; i < cnt; i++) {
			obs_data_t *nd = obs_data_array_item(arr, i);
			m3d_id id = (m3d_id)obs_data_get_int(nd, "id");
			if (!id || m3d_scene_get_node(s, id))
				id = 0; /* broken / duplicate id: give it a fresh one */
			int kind = str_index(obs_data_get_string(nd, "kind"), kind_names, 5, 0);
			struct m3d_node *n = m3d_scene_new_node_internal(s, kind, obs_data_get_string(nd, "name"), id);
			node_load(n, nd);
			m3d_id parent = (m3d_id)obs_data_get_int(nd, "parent");
			struct m3d_node *p = m3d_scene_get_node(s, parent);
			if (p && p != n) {
				n->parent = parent;
				da_push_back(p->children, &n->id);
			} else {
				n->parent = 0;
				da_push_back(s->roots, &n->id);
			}
			obs_data_release(nd);
		}
		obs_data_array_release(arr);
		m3d_id next = (m3d_id)obs_data_get_int(data, "next_id");
		if (next > s->next_id)
			s->next_id = next;
		obs_data_t *anim = obs_data_get_obj(data, "animation");
		m3d_anim_load(s, anim); /* after the nodes: tracks reference them */
		obs_data_release(anim);
	}
	m3d_materials_after_load(s, data && HAS(data, "materials"));
	if (s->active_camera) {
		struct m3d_node *c = m3d_scene_get_node(s, s->active_camera);
		if (!c || c->kind != M3D_NODE_CAMERA)
			s->active_camera = 0;
	}
	m3d_scene_changed(s, M3D_CHANGE_ALL, 0);
	m3d_scene_unlock(s);
}

char *m3d_scene_to_json(m3d_scene *s)
{
	obs_data_t *d = m3d_scene_save(s);
	char *out = bstrdup(obs_data_get_json(d));
	obs_data_release(d);
	return out;
}

bool m3d_scene_from_json(m3d_scene *s, const char *json)
{
	obs_data_t *d = json ? obs_data_create_from_json(json) : NULL;
	if (!d)
		return false;
	m3d_scene_load(s, d);
	obs_data_release(d);
	return true;
}

obs_data_t *m3d_material_to_data(const struct m3d_material *m)
{
	return material_save(m);
}

void m3d_material_from_data(struct m3d_material *m, obs_data_t *d)
{
	if (d)
		material_load(m, d);
}
