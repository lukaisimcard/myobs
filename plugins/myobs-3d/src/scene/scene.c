#include "scene.h"
#include "m3d-math.h"
#include "asset/asset.h"
#include "modifiers.h"
#include <util/bmem.h>
#include <util/dstr.h>
#include <stdio.h>

/* renderer hook: frees node->rt (set by the renderer, graphics resources are freed in the gs context) */
void m3d_render_node_rt_free(struct m3d_node *n);

static const char *kind_names[] = {"empty", "mesh", "layer", "light", "camera"};
static const char *prim_names[] = {"asset", "cube", "sphere", "plane", "cylinder", "cone", "torus"};

const char *m3d_node_kind_name(int kind)
{
	return (kind >= 0 && kind < M3D_NODE_KIND_COUNT) ? kind_names[kind] : "empty";
}

const char *m3d_primitive_name(int prim)
{
	return (prim >= 0 && prim < M3D_PRIM_COUNT) ? prim_names[prim] : "cube";
}

void m3d_set_str(char **field, const char *val)
{
	if (*field && val && strcmp(*field, val) == 0)
		return;
	bfree(*field);
	*field = (val && *val) ? bstrdup(val) : NULL;
}

void m3d_material_default(struct m3d_material *m)
{
	memset(m, 0, sizeof(*m));
	vec4_set(&m->base_color, 0.8f, 0.8f, 0.8f, 1.0f);
	m->normal_scale = 1.0f;
	m->roughness = 0.5f;
	m->emissive_strength = 1.0f;
	m->alpha_cutoff = 0.5f;
}

void m3d_material_copy(struct m3d_material *dst, const struct m3d_material *src)
{
	*dst = *src;
	dst->base_tex = src->base_tex ? bstrdup(src->base_tex) : NULL;
	dst->normal_tex = src->normal_tex ? bstrdup(src->normal_tex) : NULL;
}

void m3d_material_free(struct m3d_material *m)
{
	bfree(m->base_tex);
	bfree(m->normal_tex);
	m->base_tex = m->normal_tex = NULL;
}

void m3d_environment_default(struct m3d_environment *e)
{
	bfree(e->bg_source);
	memset(e, 0, sizeof(*e));
	e->bg_mode = M3D_BG_GRADIENT;
	vec4_set(&e->bg_color, 0.30f, 0.34f, 0.40f, 1.0f);
	vec4_set(&e->bg_color2, 0.08f, 0.09f, 0.11f, 1.0f);
	vec3_set(&e->ambient, 0.55f, 0.6f, 0.7f);
	e->ambient_intensity = 0.25f;
	e->fog_mode = M3D_FOG_OFF;
	vec3_set(&e->fog_color, 0.5f, 0.55f, 0.6f);
	e->fog_start = 10.0f;
	e->fog_end = 60.0f;
	e->fog_density = 0.03f;
	e->shadows = true;
	e->shadow_size = 2048;
	e->shadow_bias = 1.5f;
	e->shadow_pcf = 1;
	e->shadow_distance = 20.0f;
}

void m3d_transform_identity(struct m3d_transform *t)
{
	vec3_zero(&t->pos);
	quat_identity(&t->rot);
	vec3_set(&t->scale, 1.0f, 1.0f, 1.0f);
}

void m3d_transform_to_matrix(struct matrix4 *dst, const struct m3d_transform *t)
{
	struct quat q;
	quat_norm(&q, &t->rot);
	m3d_trs(dst, &t->pos, &q, &t->scale);
}

void m3d_transform_from_matrix(struct m3d_transform *t, const struct matrix4 *m)
{
	struct matrix4 r = *m;
	float sx = m3d_vlen3(&r.x), sy = m3d_vlen3(&r.y), sz = m3d_vlen3(&r.z);
	struct vec3 cx, cy, cz, c;
	vec3_set(&cx, r.x.x, r.x.y, r.x.z);
	vec3_set(&cy, r.y.x, r.y.y, r.y.z);
	vec3_set(&cz, r.z.x, r.z.y, r.z.z);
	vec3_cross(&c, &cx, &cy);
	if (vec3_dot(&c, &cz) < 0.0f)
		sx = -sx;
	vec3_set(&t->scale, sx, sy, sz);
	vec3_set(&t->pos, r.t.x, r.t.y, r.t.z);
	if (sx != 0.0f)
		vec4_divf(&r.x, &r.x, sx);
	if (sy != 0.0f)
		vec4_divf(&r.y, &r.y, sy);
	if (sz != 0.0f)
		vec4_divf(&r.z, &r.z, sz);
	r.x.w = r.y.w = r.z.w = 0.0f;
	vec4_set(&r.t, 0, 0, 0, 1);
	quat_from_matrix4(&t->rot, &r);
	quat_norm(&t->rot, &t->rot);
}

void m3d_quat_from_euler(struct quat *q, const struct vec3 *e)
{
	struct quat qx, qy, qz, t;
	m3d_qaxis(&qx, 1, 0, 0, M3D_DEG2RAD(e->x));
	m3d_qaxis(&qy, 0, 1, 0, M3D_DEG2RAD(e->y));
	m3d_qaxis(&qz, 0, 0, 1, M3D_DEG2RAD(e->z));
	m3d_qmul(&t, &qy, &qx);
	m3d_qmul(q, &t, &qz);
}

void m3d_quat_to_euler(struct vec3 *e, const struct quat *qi)
{
	/* R = Ry * Rx * Rz (column vectors). m12 = -sin(x) */
	struct quat q;
	quat_norm(&q, qi);
	float x = q.x, y = q.y, z = q.z, w = q.w;
	float m02 = 2 * (x * z + w * y);
	float m12 = 2 * (y * z - w * x);
	float m22 = 1 - 2 * (x * x + y * y);
	float m10 = 2 * (x * y + w * z);
	float m11 = 1 - 2 * (x * x + z * z);
	float m00 = 1 - 2 * (y * y + z * z);
	float m20 = 2 * (x * z - w * y);
	float sx = m3d_clampf(-m12, -1.0f, 1.0f);
	float ax = asinf(sx), ay, az;
	if (fabsf(sx) < 0.9999f) {
		ay = atan2f(m02, m22);
		az = atan2f(m10, m11);
	} else {
		ay = atan2f(-m20, m00);
		az = 0.0f;
	}
	vec3_set(e, M3D_RAD2DEG(ax), M3D_RAD2DEG(ay), M3D_RAD2DEG(az));
}

/* ---------------------------------------------------------------------------------- */

m3d_scene *m3d_scene_create(void)
{
	m3d_scene *s = bzalloc(sizeof(*s));
	s->refs = 1;
	pthread_mutexattr_t attr;
	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&s->mutex, &attr);
	pthread_mutexattr_destroy(&attr);
	s->next_id = 1;
	s->sig = signal_handler_create();
	signal_handler_add(s->sig, "void changed(ptr scene, int flags, int id)");
	m3d_environment_default(&s->env);
	s->quality.aa = M3D_AA_FXAA;
	s->quality.normal_maps = true;
	s->quality.max_lights = 8;
	s->revision = 1;
	m3d_anim_init(&s->anim);
	return s;
}

void m3d_scene_addref(m3d_scene *s)
{
	if (s)
		os_atomic_inc_long(&s->refs);
}

static void node_free(struct m3d_node *n)
{
	m3d_render_node_rt_free(n);
	bfree(n->name);
	da_free(n->children);
	switch (n->kind) {
	case M3D_NODE_MESH:
		bfree(n->mesh.asset_path);
		m3d_material_free(&n->mesh.material);
		da_free(n->mesh.mat_slots);
		m3d_mesh_modifiers_free(&n->mesh);
		break;
	case M3D_NODE_LAYER:
		bfree(n->layer.source);
		break;
	default:
		break;
	}
	bfree(n);
}

void m3d_scene_clear(m3d_scene *s)
{
	m3d_scene_lock(s);
	for (size_t i = 0; i < s->nodes.num; i++)
		node_free(s->nodes.array[i]);
	da_free(s->nodes);
	da_free(s->roots);
	m3d_materials_free(s);
	m3d_anim_clear_tracks(&s->anim);
	m3d_anim_init(&s->anim);
	s->active_camera = 0;
	m3d_scene_changed(s, M3D_CHANGE_ALL, 0);
	m3d_scene_unlock(s);
}

void m3d_scene_release(m3d_scene *s)
{
	if (!s || os_atomic_dec_long(&s->refs) > 0)
		return;
	for (size_t i = 0; i < s->nodes.num; i++)
		node_free(s->nodes.array[i]);
	da_free(s->nodes);
	da_free(s->roots);
	m3d_materials_free(s);
	m3d_anim_free(&s->anim);
	bfree(s->env.bg_source);
	signal_handler_destroy(s->sig);
	pthread_mutex_destroy(&s->mutex);
	bfree(s);
}

void m3d_scene_lock(m3d_scene *s)
{
	pthread_mutex_lock(&s->mutex);
	s->lock_depth++;
}

void m3d_scene_unlock(m3d_scene *s)
{
	uint32_t flags = 0;
	m3d_id id = 0;
	if (--s->lock_depth == 0 && s->pending_flags) {
		flags = s->pending_flags;
		id = s->pending_id;
		s->pending_flags = 0;
		s->pending_id = 0;
	}
	pthread_mutex_unlock(&s->mutex);
	if (flags) {
		struct calldata cd;
		uint8_t stack[128];
		calldata_init_fixed(&cd, stack, sizeof(stack));
		calldata_set_ptr(&cd, "scene", s);
		calldata_set_int(&cd, "flags", flags);
		calldata_set_int(&cd, "id", id);
		signal_handler_signal(s->sig, "changed", &cd);
	}
}

void m3d_scene_changed(m3d_scene *s, uint32_t flags, m3d_id id)
{
	s->revision++;
	if (flags & (M3D_CHANGE_NODE | M3D_CHANGE_STRUCTURE | M3D_CHANGE_MATERIAL))
		s->mat_dirty = true;
	if (s->pending_flags && s->pending_id != id)
		id = 0; /* several nodes changed */
	s->pending_flags |= flags;
	s->pending_id = id;
}

struct m3d_node *m3d_scene_get_node(m3d_scene *s, m3d_id id)
{
	if (!id)
		return NULL;
	for (size_t i = 0; i < s->nodes.num; i++)
		if (s->nodes.array[i]->id == id)
			return s->nodes.array[i];
	return NULL;
}

size_t m3d_scene_node_count(m3d_scene *s)
{
	return s->nodes.num;
}

struct m3d_node *m3d_scene_node_at(m3d_scene *s, size_t i)
{
	return i < s->nodes.num ? s->nodes.array[i] : NULL;
}

const m3d_id *m3d_scene_children(m3d_scene *s, m3d_id parent, size_t *count)
{
	if (!parent) {
		*count = s->roots.num;
		return s->roots.array;
	}
	struct m3d_node *p = m3d_scene_get_node(s, parent);
	*count = p ? p->children.num : 0;
	return p ? p->children.array : NULL;
}

void m3d_node_set_name(struct m3d_node *n, const char *name)
{
	m3d_set_str(&n->name, name ? name : "");
	if (!n->name)
		n->name = bstrdup("");
}

static void kind_defaults(struct m3d_node *n)
{
	switch (n->kind) {
	case M3D_NODE_MESH:
		n->mesh.primitive = M3D_PRIM_CUBE;
		n->mesh.segments = 32;
		m3d_material_default(&n->mesh.material);
		n->mesh.cast_shadows = true;
		n->mesh.receive_shadows = true;
		n->mesh.shadow_strength = 1.0f;
		m3d_fxdata_default(&n->mesh.fx);
		break;
	case M3D_NODE_LAYER:
		n->layer.width = 1.6f;
		n->layer.two_sided = true;
		n->layer.alpha = true;
		n->layer.opacity = 1.0f;
		n->layer.cast_shadows = true;
		n->layer.shadow_cutoff = 0.5f;
		n->layer.receive_shadows = true;
		n->layer.shadow_strength = 1.0f;
		n->layer.lit = true; /* scene lights (and their colors / shadows) shade the video like any surface */
		break;
	case M3D_NODE_LIGHT:
		n->light.type = M3D_LIGHT_POINT;
		vec3_set(&n->light.color, 1, 1, 1);
		n->light.intensity = 10.0f;
		n->light.range = 10.0f;
		n->light.inner_cone = 25.0f;
		n->light.outer_cone = 35.0f;
		n->light.cast_shadows = true;
		n->light.shadow_softness = -1;
		n->light.shadow_bias = 1.0f;
		break;
	case M3D_NODE_CAMERA:
		n->camera.projection = M3D_PROJ_PERSPECTIVE;
		n->camera.fov = 50.0f;
		n->camera.ortho_size = 5.0f;
		n->camera.znear = 0.05f;
		n->camera.zfar = 500.0f;
		break;
	default:
		break;
	}
}

/* unique-ish default name: "Cube", "Cube.001", ... */
static char *unique_name(m3d_scene *s, const char *base)
{
	struct dstr d = {0};
	dstr_copy(&d, base);
	for (int k = 1; k < 10000; k++) {
		bool used = false;
		for (size_t i = 0; i < s->nodes.num && !used; i++)
			used = s->nodes.array[i]->name && strcmp(s->nodes.array[i]->name, d.array) == 0;
		if (!used)
			break;
		dstr_printf(&d, "%s.%03d", base, k);
	}
	return d.array;
}

struct m3d_node *m3d_scene_new_node_internal(m3d_scene *s, int kind, const char *name, m3d_id id)
{
	struct m3d_node *n = bzalloc(sizeof(*n));
	n->kind = (kind >= 0 && kind < M3D_NODE_KIND_COUNT) ? kind : M3D_NODE_EMPTY;
	n->id = id ? id : s->next_id;
	if (n->id >= s->next_id)
		s->next_id = n->id + 1;
	n->name = bstrdup(name ? name : "");
	n->visible = true;
	m3d_transform_identity(&n->local);
	matrix4_identity(&n->world);
	kind_defaults(n);
	da_push_back(s->nodes, &n);
	return n;
}

static void link_child(m3d_scene *s, m3d_id parent, m3d_id id, int index)
{
	struct m3d_node *p = m3d_scene_get_node(s, parent);
	if (p) {
		if (index < 0 || (size_t)index > p->children.num)
			da_push_back(p->children, &id);
		else
			da_insert(p->children, (size_t)index, &id);
	} else {
		if (index < 0 || (size_t)index > s->roots.num)
			da_push_back(s->roots, &id);
		else
			da_insert(s->roots, (size_t)index, &id);
	}
}

static void unlink_child(m3d_scene *s, struct m3d_node *n)
{
	struct m3d_node *p = m3d_scene_get_node(s, n->parent);
	if (p)
		da_erase_item(p->children, &n->id);
	else
		da_erase_item(s->roots, &n->id);
}

m3d_id m3d_scene_add_node(m3d_scene *s, enum m3d_node_kind kind, const char *name, m3d_id parent)
{
	static const char *defaults[] = {"Empty", "Mesh", "Layer", "Light", "Camera"};
	m3d_scene_lock(s);
	if (parent && !m3d_scene_get_node(s, parent))
		parent = 0;
	char *nm = unique_name(s, (name && *name) ? name : defaults[kind < M3D_NODE_KIND_COUNT ? kind : 0]);
	struct m3d_node *n = m3d_scene_new_node_internal(s, kind, nm, 0);
	bfree(nm);
	n->parent = parent;
	link_child(s, parent, n->id, -1);
	if (kind == M3D_NODE_CAMERA && !s->active_camera)
		s->active_camera = n->id;
	m3d_scene_changed(s, M3D_CHANGE_STRUCTURE, n->id);
	m3d_id id = n->id;
	m3d_scene_unlock(s);
	return id;
}

m3d_id m3d_scene_add_primitive(m3d_scene *s, enum m3d_primitive prim, const char *name, m3d_id parent)
{
	static const char *names[] = {"Model", "Cube", "Sphere", "Plane", "Cylinder", "Cone", "Torus"};
	if (prim <= M3D_PRIM_ASSET || prim >= M3D_PRIM_COUNT)
		prim = M3D_PRIM_CUBE;
	m3d_scene_lock(s);
	m3d_id id = m3d_scene_add_node(s, M3D_NODE_MESH, name ? name : names[prim], parent);
	m3d_scene_get_node(s, id)->mesh.primitive = prim;
	m3d_scene_unlock(s);
	return id;
}

m3d_id m3d_scene_add_model(m3d_scene *s, const char *path, const char *name, m3d_id parent)
{
	char base[128] = "Model";
	if (!name && path) {
		const char *f = strrchr(path, '/');
		const char *b = strrchr(path, '\\');
		if (b > f)
			f = b;
		f = f ? f + 1 : path;
		snprintf(base, sizeof(base), "%s", f);
		char *dot = strrchr(base, '.');
		if (dot && dot != base)
			*dot = 0;
		name = base;
	}
	m3d_scene_lock(s);
	m3d_id id = m3d_scene_add_node(s, M3D_NODE_MESH, name, parent);
	struct m3d_node *n = m3d_scene_get_node(s, id);
	n->mesh.primitive = M3D_PRIM_ASSET;
	m3d_set_str(&n->mesh.asset_path, path);
	m3d_scene_unlock(s);
	return id;
}

m3d_id m3d_scene_add_layer(m3d_scene *s, const char *source_name, const char *name, m3d_id parent)
{
	m3d_scene_lock(s);
	m3d_id id = m3d_scene_add_node(s, M3D_NODE_LAYER, name ? name : source_name, parent);
	m3d_set_str(&m3d_scene_get_node(s, id)->layer.source, source_name);
	m3d_scene_unlock(s);
	return id;
}

m3d_id m3d_scene_add_light(m3d_scene *s, enum m3d_light_type type, const char *name, m3d_id parent)
{
	static const char *names[] = {"Sun", "Point Light", "Spot Light"};
	if ((int)type < 0 || type > M3D_LIGHT_SPOT)
		type = M3D_LIGHT_POINT;
	m3d_scene_lock(s);
	m3d_id id = m3d_scene_add_node(s, M3D_NODE_LIGHT, name ? name : names[type], parent);
	struct m3d_node *n = m3d_scene_get_node(s, id);
	n->light.type = type;
	if (type == M3D_LIGHT_DIRECTIONAL) {
		n->light.intensity = 1.0f;
		n->light.range = 0.0f;
	}
	m3d_scene_unlock(s);
	return id;
}

m3d_id m3d_scene_add_camera(m3d_scene *s, const char *name, m3d_id parent)
{
	return m3d_scene_add_node(s, M3D_NODE_CAMERA, name, parent);
}

static void remove_rec(m3d_scene *s, m3d_id id)
{
	struct m3d_node *n = m3d_scene_get_node(s, id);
	if (!n)
		return;
	while (n->children.num)
		remove_rec(s, n->children.array[n->children.num - 1]);
	unlink_child(s, n);
	if (s->active_camera == id)
		s->active_camera = 0;
	m3d_anim_drop_node(s, id);
	da_erase_item(s->nodes, &n);
	node_free(n);
}

bool m3d_scene_remove_node(m3d_scene *s, m3d_id id)
{
	m3d_scene_lock(s);
	bool ok = m3d_scene_get_node(s, id) != NULL;
	if (ok) {
		remove_rec(s, id);
		if (!s->active_camera) {
			for (size_t i = 0; i < s->nodes.num; i++)
				if (s->nodes.array[i]->kind == M3D_NODE_CAMERA) {
					s->active_camera = s->nodes.array[i]->id;
					break;
				}
		}
		m3d_scene_changed(s, M3D_CHANGE_STRUCTURE, id);
	}
	m3d_scene_unlock(s);
	return ok;
}

static m3d_id dup_rec(m3d_scene *s, struct m3d_node *src, m3d_id parent, int index, bool rename)
{
	char *nm = rename ? unique_name(s, src->name) : bstrdup(src->name);
	struct m3d_node *n = m3d_scene_new_node_internal(s, src->kind, nm, 0);
	bfree(nm);
	m3d_id id = n->id;
	n->parent = parent;
	n->local = src->local;
	n->visible = src->visible;
	n->locked = src->locked;
	switch (src->kind) {
	case M3D_NODE_MESH:
		m3d_material_free(&n->mesh.material);
		n->mesh = src->mesh;
		n->mesh.asset_path = src->mesh.asset_path ? bstrdup(src->mesh.asset_path) : NULL;
		m3d_material_copy(&n->mesh.material, &src->mesh.material);
		memset(&n->mesh.mat_slots, 0, sizeof(n->mesh.mat_slots));
		da_copy(n->mesh.mat_slots, src->mesh.mat_slots);
		m3d_mesh_modifiers_copy(&n->mesh, &src->mesh);
		break;
	case M3D_NODE_LAYER:
		n->layer = src->layer;
		n->layer.source = src->layer.source ? bstrdup(src->layer.source) : NULL;
		break;
	case M3D_NODE_LIGHT:
		n->light = src->light;
		break;
	case M3D_NODE_CAMERA:
		n->camera = src->camera;
		break;
	}
	m3d_anim_copy_node(s, src->id, id); /* keyframes come along */
	link_child(s, parent, id, index);
	/* copy the child list first: the array may move while we add nodes */
	size_t nc = src->children.num;
	m3d_id *kids = nc ? bmemdup(src->children.array, nc * sizeof(m3d_id)) : NULL;
	for (size_t i = 0; i < nc; i++) {
		struct m3d_node *c = m3d_scene_get_node(s, kids[i]);
		if (c)
			dup_rec(s, c, id, -1, false);
	}
	bfree(kids);
	return id;
}

m3d_id m3d_scene_duplicate(m3d_scene *s, m3d_id id)
{
	m3d_scene_lock(s);
	struct m3d_node *n = m3d_scene_get_node(s, id);
	m3d_id out = 0;
	if (n) {
		size_t cnt;
		const m3d_id *sib = m3d_scene_children(s, n->parent, &cnt);
		int index = -1;
		for (size_t i = 0; i < cnt; i++)
			if (sib[i] == id)
				index = (int)i + 1;
		out = dup_rec(s, n, n->parent, index, true);
		m3d_scene_changed(s, M3D_CHANGE_STRUCTURE, out);
	}
	m3d_scene_unlock(s);
	return out;
}

static bool is_descendant(m3d_scene *s, m3d_id node, m3d_id maybe_child)
{
	struct m3d_node *c = m3d_scene_get_node(s, maybe_child);
	int guard = 0;
	while (c && guard++ < 100000) {
		if (c->id == node)
			return true;
		c = m3d_scene_get_node(s, c->parent);
	}
	return false;
}

bool m3d_scene_reparent(m3d_scene *s, m3d_id id, m3d_id new_parent, int index, bool keep_world)
{
	m3d_scene_lock(s);
	struct m3d_node *n = m3d_scene_get_node(s, id);
	bool ok = n && (!new_parent || (m3d_scene_get_node(s, new_parent) && !is_descendant(s, id, new_parent)));
	if (ok) {
		struct matrix4 world;
		if (keep_world)
			m3d_scene_world_matrix(s, id, &world);
		/* index refers to the final position; account for removal from the same parent */
		if (n->parent == new_parent && index >= 0) {
			size_t cnt;
			const m3d_id *sib = m3d_scene_children(s, new_parent, &cnt);
			for (size_t i = 0; i < cnt; i++)
				if (sib[i] == id && (int)i < index) {
					index--;
					break;
				}
		}
		unlink_child(s, n);
		n->parent = new_parent;
		link_child(s, new_parent, id, index);
		if (keep_world) {
			struct matrix4 pw, inv, local;
			if (new_parent) {
				m3d_scene_world_matrix(s, new_parent, &pw);
				matrix4_inv(&inv, &pw);
				matrix4_mul(&local, &world, &inv);
			} else {
				local = world;
			}
			m3d_transform_from_matrix(&n->local, &local);
		}
		m3d_scene_changed(s, M3D_CHANGE_STRUCTURE, id);
	}
	m3d_scene_unlock(s);
	return ok;
}

void m3d_scene_world_matrix(m3d_scene *s, m3d_id id, struct matrix4 *out)
{
	matrix4_identity(out);
	struct m3d_node *n = m3d_scene_get_node(s, id);
	int guard = 0;
	while (n && guard++ < 1000) {
		struct matrix4 l;
		m3d_transform_to_matrix(&l, &n->local);
		matrix4_mul(out, out, &l);
		n = m3d_scene_get_node(s, n->parent);
	}
}

static void world_rec(m3d_scene *s, m3d_id id, const struct matrix4 *parent, int depth)
{
	struct m3d_node *n = m3d_scene_get_node(s, id);
	if (!n || depth > 1000)
		return;
	struct matrix4 l;
	m3d_transform_to_matrix(&l, &n->local);
	if (parent)
		matrix4_mul(&n->world, &l, parent);
	else
		n->world = l;
	for (size_t i = 0; i < n->children.num; i++)
		world_rec(s, n->children.array[i], &n->world, depth + 1);
}

void m3d_scene_update_world(m3d_scene *s)
{
	if (s->mat_dirty)
		m3d_materials_rebuild_cache(s);
	if (s->world_rev == s->revision)
		return;
	for (size_t i = 0; i < s->roots.num; i++)
		world_rec(s, s->roots.array[i], NULL, 0);
	s->world_rev = s->revision;
}
