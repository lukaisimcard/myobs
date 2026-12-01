/*
 * Shared material library: scene-level named materials referenced by mesh nodes (material_id) and
 * by asset material slots. Editing an entry changes every user. Old saves (no "materials") get their
 * inline mesh materials migrated into the library on load (identical materials share one entry).
 * The renderer reads node->mesh.mat_rt / slots[].rt, rebuilt in m3d_scene_update_world after a change.
 */
#include "scene.h"
#include "../asset/asset.h"
#include <util/bmem.h>
#include <util/dstr.h>
#include <ctype.h>
#include <math.h>

static bool str_eq(const char *a, const char *b)
{
	return (a ? a : "")[0] == (b ? b : "")[0] && strcmp(a ? a : "", b ? b : "") == 0;
}

/* libobs vec3/vec4_close skip fabs (any negative difference counts as close): compare per component */
static bool f_close(float a, float b)
{
	return fabsf(a - b) <= 1e-5f;
}

bool m3d_material_equal(const struct m3d_material *a, const struct m3d_material *b)
{
	return f_close(a->base_color.x, b->base_color.x) && f_close(a->base_color.y, b->base_color.y) &&
	       f_close(a->base_color.z, b->base_color.z) && f_close(a->base_color.w, b->base_color.w) &&
	       str_eq(a->base_tex, b->base_tex) &&
	       str_eq(a->normal_tex, b->normal_tex) && a->normal_scale == b->normal_scale &&
	       a->metallic == b->metallic && a->roughness == b->roughness &&
	       f_close(a->emissive.x, b->emissive.x) && f_close(a->emissive.y, b->emissive.y) &&
	       f_close(a->emissive.z, b->emissive.z) && a->emissive_strength == b->emissive_strength &&
	       a->alpha_mode == b->alpha_mode && a->alpha_cutoff == b->alpha_cutoff &&
	       a->double_sided == b->double_sided && a->unlit == b->unlit;
}

struct m3d_material_entry *m3d_scene_get_material(m3d_scene *s, m3d_id id)
{
	if (!s || !id)
		return NULL;
	for (size_t i = 0; i < s->materials.num; i++)
		if (s->materials.array[i]->id == id)
			return s->materials.array[i];
	return NULL;
}

size_t m3d_scene_material_count(m3d_scene *s)
{
	return s->materials.num;
}

struct m3d_material_entry *m3d_scene_material_at(m3d_scene *s, size_t i)
{
	return i < s->materials.num ? s->materials.array[i] : NULL;
}

static bool name_used(m3d_scene *s, const char *name, const struct m3d_material_entry *except)
{
	for (size_t i = 0; i < s->materials.num; i++) {
		const struct m3d_material_entry *e = s->materials.array[i];
		if (e != except && e->name && strcmp(e->name, name) == 0)
			return true;
	}
	return false;
}

/* "Red", "Red.001", ... (a trailing .NNN of the base is dropped first) */
static char *unique_mat_name(m3d_scene *s, const char *base, const struct m3d_material_entry *except)
{
	struct dstr b = {0}, d = {0};
	dstr_copy(&b, (base && *base) ? base : "Material");
	if (b.len > 4 && b.array[b.len - 4] == '.' && isdigit((unsigned char)b.array[b.len - 1]) &&
	    isdigit((unsigned char)b.array[b.len - 2]) && isdigit((unsigned char)b.array[b.len - 3]) &&
	    name_used(s, b.array, except))
		dstr_resize(&b, b.len - 4);
	dstr_copy_dstr(&d, &b);
	for (int k = 1; k < 100000 && name_used(s, d.array, except); k++)
		dstr_printf(&d, "%s.%03d", b.array, k);
	dstr_free(&b);
	return d.array;
}

static struct m3d_material_entry *add_entry(m3d_scene *s, m3d_id id, const char *name, const struct m3d_material *src)
{
	struct m3d_material_entry *e = bzalloc(sizeof(*e));
	if (!id || m3d_scene_get_material(s, id))
		id = s->next_material_id ? s->next_material_id : 1;
	e->id = id;
	if (s->next_material_id <= id)
		s->next_material_id = id + 1;
	e->name = unique_mat_name(s, name, NULL);
	if (src)
		m3d_material_copy(&e->mat, src);
	else
		m3d_material_default(&e->mat);
	da_push_back(s->materials, &e);
	return e;
}

static void free_entry(struct m3d_material_entry *e)
{
	m3d_material_free(&e->mat);
	bfree(e->name);
	bfree(e);
}

void m3d_materials_free(m3d_scene *s)
{
	for (size_t i = 0; i < s->materials.num; i++)
		free_entry(s->materials.array[i]);
	da_free(s->materials);
	s->next_material_id = 1;
	s->mat_dirty = true;
}

m3d_id m3d_scene_add_material(m3d_scene *s, const char *name, const struct m3d_material *src)
{
	m3d_scene_lock(s);
	m3d_id id = add_entry(s, 0, name, src)->id;
	m3d_scene_changed(s, M3D_CHANGE_MATERIAL, 0);
	m3d_scene_unlock(s);
	return id;
}

m3d_id m3d_scene_duplicate_material(m3d_scene *s, m3d_id id)
{
	m3d_scene_lock(s);
	struct m3d_material_entry *e = m3d_scene_get_material(s, id);
	m3d_id out = e ? m3d_scene_add_material(s, e->name, &e->mat) : 0;
	m3d_scene_unlock(s);
	return out;
}

void m3d_scene_rename_material(m3d_scene *s, m3d_id id, const char *name)
{
	m3d_scene_lock(s);
	struct m3d_material_entry *e = m3d_scene_get_material(s, id);
	if (e && name && *name && strcmp(e->name, name) != 0) {
		char *nm = unique_mat_name(s, name, e);
		bfree(e->name);
		e->name = nm;
		m3d_scene_changed(s, M3D_CHANGE_MATERIAL, 0);
	}
	m3d_scene_unlock(s);
}

bool m3d_scene_remove_material(m3d_scene *s, m3d_id id)
{
	m3d_scene_lock(s);
	struct m3d_material_entry *e = m3d_scene_get_material(s, id);
	if (e) {
		for (size_t i = 0; i < s->nodes.num; i++) {
			struct m3d_node *n = s->nodes.array[i];
			if (n->kind != M3D_NODE_MESH)
				continue;
			if (n->mesh.material_id == id) {
				n->mesh.material_id = 0;
				m3d_material_free(&n->mesh.material);
				m3d_material_default(&n->mesh.material);
			}
			for (size_t k = 0; k < n->mesh.mat_slots.num; k++)
				if (n->mesh.mat_slots.array[k].id == id)
					n->mesh.mat_slots.array[k].id = 0;
		}
		da_erase_item(s->materials, &e);
		free_entry(e);
		m3d_scene_changed(s, M3D_CHANGE_MATERIAL | M3D_CHANGE_NODE, 0);
	}
	m3d_scene_unlock(s);
	return e != NULL;
}

static bool node_uses(const struct m3d_node *n, m3d_id id)
{
	if (n->kind != M3D_NODE_MESH)
		return false;
	if (n->mesh.material_id == id)
		return true;
	for (size_t k = 0; k < n->mesh.mat_slots.num; k++)
		if (n->mesh.mat_slots.array[k].id == id)
			return true;
	return false;
}

size_t m3d_scene_material_users(m3d_scene *s, m3d_id id)
{
	size_t c = 0;
	if (!id)
		return 0;
	m3d_scene_lock(s);
	for (size_t i = 0; i < s->nodes.num; i++)
		c += node_uses(s->nodes.array[i], id);
	m3d_scene_unlock(s);
	return c;
}

bool m3d_node_set_material(m3d_scene *s, m3d_id node, m3d_id mat)
{
	m3d_scene_lock(s);
	struct m3d_node *n = m3d_scene_get_node(s, node);
	struct m3d_material_entry *e = m3d_scene_get_material(s, mat);
	bool ok = n && n->kind == M3D_NODE_MESH && (e || !mat);
	if (ok && n->mesh.material_id != mat) {
		struct m3d_material_entry *old = m3d_scene_get_material(s, n->mesh.material_id);
		if (!mat && old) {
			m3d_material_free(&n->mesh.material);
			m3d_material_copy(&n->mesh.material, &old->mat);
		}
		n->mesh.material_id = mat;
		/* assigning a material to a model means: use it on the whole model */
		if (mat && n->mesh.primitive == M3D_PRIM_ASSET && !n->mesh.mat_slots.num)
			n->mesh.material_override = true;
		m3d_scene_changed(s, M3D_CHANGE_NODE, node);
	}
	m3d_scene_unlock(s);
	return ok;
}

m3d_id m3d_node_make_single_user(m3d_scene *s, m3d_id node)
{
	m3d_scene_lock(s);
	struct m3d_node *n = m3d_scene_get_node(s, node);
	m3d_id out = 0;
	if (n && n->kind == M3D_NODE_MESH) {
		struct m3d_material_entry *e = m3d_scene_get_material(s, n->mesh.material_id);
		if (e && m3d_scene_material_users(s, e->id) <= 1) {
			out = e->id;
		} else {
			out = e ? add_entry(s, 0, e->name, &e->mat)->id : add_entry(s, 0, NULL, &n->mesh.material)->id;
			n->mesh.material_id = out;
			m3d_scene_changed(s, M3D_CHANGE_MATERIAL | M3D_CHANGE_NODE, node);
		}
	}
	m3d_scene_unlock(s);
	return out;
}

const struct m3d_material *m3d_node_material(m3d_scene *s, const struct m3d_node *n)
{
	if (!n->mesh.material_id || !s)
		return &n->mesh.material;
	if (!s->mat_dirty && n->mesh.mat_rt)
		return n->mesh.mat_rt;
	struct m3d_material_entry *e = m3d_scene_get_material(s, n->mesh.material_id);
	return e ? &e->mat : &n->mesh.material;
}

void m3d_materials_rebuild_cache(m3d_scene *s)
{
	for (size_t i = 0; i < s->nodes.num; i++) {
		struct m3d_node *n = s->nodes.array[i];
		if (n->kind != M3D_NODE_MESH)
			continue;
		struct m3d_material_entry *e = m3d_scene_get_material(s, n->mesh.material_id);
		n->mesh.mat_rt = e ? &e->mat : &n->mesh.material;
		for (size_t k = 0; k < n->mesh.mat_slots.num; k++) {
			struct m3d_material_entry *se = m3d_scene_get_material(s, n->mesh.mat_slots.array[k].id);
			n->mesh.mat_slots.array[k].rt = se ? &se->mat : NULL;
		}
	}
	s->mat_dirty = false;
}

obs_data_t *m3d_material_get_settings(m3d_scene *s, m3d_id id)
{
	m3d_scene_lock(s);
	struct m3d_material_entry *e = m3d_scene_get_material(s, id);
	obs_data_t *d = NULL;
	if (e) {
		d = m3d_material_to_data(&e->mat);
		obs_data_set_int(d, "id", e->id);
		obs_data_set_string(d, "name", e->name);
		obs_data_set_int(d, "users", (long long)m3d_scene_material_users(s, id));
	}
	m3d_scene_unlock(s);
	return d;
}

void m3d_material_update(m3d_scene *s, m3d_id id, obs_data_t *settings)
{
	m3d_scene_lock(s);
	struct m3d_material_entry *e = m3d_scene_get_material(s, id);
	if (e && settings) {
		m3d_material_from_data(&e->mat, settings);
		if (obs_data_has_user_value(settings, "name"))
			m3d_scene_rename_material(s, id, obs_data_get_string(settings, "name"));
		m3d_scene_changed(s, M3D_CHANGE_MATERIAL, 0);
	}
	m3d_scene_unlock(s);
}

static void from_asset(struct m3d_material *m, const struct m3d_asset_material *a)
{
	m3d_material_default(m);
	vec4_set(&m->base_color, a->base_color[0], a->base_color[1], a->base_color[2], a->base_color[3]);
	m->metallic = a->metallic;
	m->roughness = a->roughness;
	m->normal_scale = a->normal_scale;
	vec3_set(&m->emissive, a->emissive[0], a->emissive[1], a->emissive[2]);
	m->emissive_strength = 1.0f;
	m->alpha_mode = a->alpha_mode;
	m->alpha_cutoff = a->alpha_cutoff;
	m->double_sided = a->double_sided;
	m->unlit = a->unlit;
}

void m3d_scene_import_asset_materials(m3d_scene *s, struct m3d_node *n, const void *asset)
{
	const m3d_asset *a = asset;
	if (!a || a->is_placeholder || !n || n->kind != M3D_NODE_MESH || n->mesh.mat_slots.num || !a->num_materials)
		return;
	m3d_scene_lock(s);
	for (uint32_t i = 0; i < a->num_materials; i++) {
		const struct m3d_asset_material *am = &a->materials[i];
		struct m3d_material m;
		from_asset(&m, am);
		const char *name = am->name && *am->name ? am->name : "Material";
		struct m3d_material_entry *e = NULL;
		/* the same model imported twice shares its materials */
		for (size_t k = 0; k < s->materials.num && !e; k++) {
			struct m3d_material_entry *c = s->materials.array[k];
			if (strcmp(c->name, name) == 0 && m3d_material_equal(&c->mat, &m))
				e = c;
		}
		if (!e)
			e = add_entry(s, 0, name, &m);
		struct m3d_mat_slot slot = {e->id, NULL};
		da_push_back(n->mesh.mat_slots, &slot);
		m3d_material_free(&m);
	}
	m3d_scene_changed(s, M3D_CHANGE_MATERIAL | M3D_CHANGE_NODE, n->id);
	m3d_scene_unlock(s);
}

/* ---- serialization ---- */

void m3d_materials_save(m3d_scene *s, obs_data_t *scene_data)
{
	obs_data_array_t *arr = obs_data_array_create();
	for (size_t i = 0; i < s->materials.num; i++) {
		const struct m3d_material_entry *e = s->materials.array[i];
		obs_data_t *d = m3d_material_to_data(&e->mat);
		obs_data_set_int(d, "id", e->id);
		obs_data_set_string(d, "name", e->name);
		obs_data_array_push_back(arr, d);
		obs_data_release(d);
	}
	obs_data_set_array(scene_data, "materials", arr);
	obs_data_array_release(arr);
	obs_data_set_int(scene_data, "next_material_id", s->next_material_id);
}

void m3d_materials_load(m3d_scene *s, obs_data_t *scene_data)
{
	m3d_materials_free(s);
	obs_data_array_t *arr = obs_data_get_array(scene_data, "materials");
	size_t cnt = obs_data_array_count(arr);
	for (size_t i = 0; i < cnt; i++) {
		obs_data_t *d = obs_data_array_item(arr, i);
		struct m3d_material m;
		m3d_material_default(&m);
		m3d_material_from_data(&m, d);
		add_entry(s, (m3d_id)obs_data_get_int(d, "id"), obs_data_get_string(d, "name"), &m);
		m3d_material_free(&m);
		obs_data_release(d);
	}
	obs_data_array_release(arr);
	m3d_id next = (m3d_id)obs_data_get_int(scene_data, "next_material_id");
	if (next > s->next_material_id)
		s->next_material_id = next;
}

void m3d_materials_after_load(m3d_scene *s, bool had_library)
{
	size_t first_new = s->materials.num;
	for (size_t i = 0; i < s->nodes.num; i++) {
		struct m3d_node *n = s->nodes.array[i];
		if (n->kind != M3D_NODE_MESH)
			continue;
		if (n->mesh.material_id && !m3d_scene_get_material(s, n->mesh.material_id))
			n->mesh.material_id = 0;
		for (size_t k = 0; k < n->mesh.mat_slots.num; k++)
			if (!m3d_scene_get_material(s, n->mesh.mat_slots.array[k].id))
				n->mesh.mat_slots.array[k].id = 0;
		if (had_library || n->mesh.material_id)
			continue;
		/* old save: each unique inline material becomes one library entry */
		if (n->mesh.primitive == M3D_PRIM_ASSET && !n->mesh.material_override)
			continue;
		struct m3d_material_entry *e = NULL;
		for (size_t k = first_new; k < s->materials.num && !e; k++)
			if (m3d_material_equal(&s->materials.array[k]->mat, &n->mesh.material))
				e = s->materials.array[k];
		if (!e)
			e = add_entry(s, 0, "Material", &n->mesh.material);
		n->mesh.material_id = e->id;
	}
	if (!had_library)
		blog(LOG_INFO, "[myobs-3d] materials: migrated old save, %zu library material(s)",
		     s->materials.num - first_new);
	s->mat_dirty = true;
}

void m3d_mesh_materials_save(m3d_scene *s, const struct m3d_node *n, obs_data_t *d)
{
	obs_data_set_int(d, "material_id", n->mesh.material_id);
	struct m3d_material_entry *e = m3d_scene_get_material(s, n->mesh.material_id);
	obs_data_set_string(d, "material_name", e ? e->name : "");
	if (n->mesh.mat_slots.num) {
		obs_data_array_t *arr = obs_data_array_create();
		for (size_t k = 0; k < n->mesh.mat_slots.num; k++) {
			obs_data_t *sd = obs_data_create();
			obs_data_set_int(sd, "id", n->mesh.mat_slots.array[k].id);
			obs_data_array_push_back(arr, sd);
			obs_data_release(sd);
		}
		obs_data_set_array(d, "material_slots", arr);
		obs_data_array_release(arr);
	}
}

void m3d_mesh_materials_load(struct m3d_node *n, obs_data_t *d)
{
	if (obs_data_has_user_value(d, "material_id"))
		n->mesh.material_id = (m3d_id)obs_data_get_int(d, "material_id");
	if (obs_data_has_user_value(d, "material_slots")) {
		da_resize(n->mesh.mat_slots, 0);
		obs_data_array_t *arr = obs_data_get_array(d, "material_slots");
		size_t cnt = obs_data_array_count(arr);
		for (size_t k = 0; k < cnt; k++) {
			obs_data_t *sd = obs_data_array_item(arr, k);
			struct m3d_mat_slot slot = {(uint32_t)obs_data_get_int(sd, "id"), NULL};
			da_push_back(n->mesh.mat_slots, &slot);
			obs_data_release(sd);
		}
		obs_data_array_release(arr);
	}
}
