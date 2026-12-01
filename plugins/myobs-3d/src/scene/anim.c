/* Keyframe animation: tracks of float properties on nodes (or the environment), curve evaluation,
 * the scene clock (play / loop / ping-pong) and (de)serialization ("animation" object in the scene). */
#include "scene.h"
#include "m3d-math.h"
#include <stddef.h>
#include <math.h>
#include <string.h>

static const char *interp_names[M3D_INTERP_COUNT] = {"constant", "linear", "bezier",  "ease_in", "ease_out",
						     "ease_in_out", "back", "bounce", "elastic"};
static const char *loop_names[3] = {"once", "repeat", "pingpong"};

const char *m3d_interp_name(int interp)
{
	return interp >= 0 && interp < M3D_INTERP_COUNT ? interp_names[interp] : "bezier";
}

int m3d_interp_from_name(const char *name)
{
	for (int i = 0; name && i < M3D_INTERP_COUNT; i++)
		if (strcmp(name, interp_names[i]) == 0)
			return i;
	return -1;
}

void m3d_anim_init(struct m3d_anim *a)
{
	memset(a, 0, sizeof(*a));
	a->start = 0.0f;
	a->end = 5.0f;
	a->fps = 30.0f;
	a->speed = 1.0f;
	a->loop = M3D_LOOP_REPEAT;
	a->autoplay = true;
	a->dir = 1;
}

static void track_free(struct m3d_track *t)
{
	bfree(t->path);
	da_free(t->keys);
}

void m3d_anim_clear_tracks(struct m3d_anim *a)
{
	for (size_t i = 0; i < a->tracks.num; i++)
		track_free(&a->tracks.array[i]);
	da_free(a->tracks);
}

void m3d_anim_free(struct m3d_anim *a)
{
	m3d_anim_clear_tracks(a);
}

float m3d_anim_snap(const struct m3d_anim *a, float t)
{
	if (a->fps <= 0.0f)
		return t;
	return roundf(t * a->fps) / a->fps;
}

static float same_eps(const struct m3d_anim *a)
{
	return a->fps > 0.0f ? 0.25f / a->fps : 1e-4f;
}

/* ------------------------------------------------------------------ curves */

static float bounce_out(float u)
{
	const float n1 = 7.5625f, d1 = 2.75f;
	if (u < 1.0f / d1)
		return n1 * u * u;
	if (u < 2.0f / d1) {
		u -= 1.5f / d1;
		return n1 * u * u + 0.75f;
	}
	if (u < 2.5f / d1) {
		u -= 2.25f / d1;
		return n1 * u * u + 0.9375f;
	}
	u -= 2.625f / d1;
	return n1 * u * u + 0.984375f;
}

float m3d_interp_ease(int interp, float u)
{
	u = m3d_clampf(u, 0.0f, 1.0f);
	switch (interp) {
	case M3D_INTERP_CONSTANT:
		return 0.0f;
	case M3D_INTERP_EASE_IN:
		return u * u * u;
	case M3D_INTERP_EASE_OUT: {
		float v = 1.0f - u;
		return 1.0f - v * v * v;
	}
	case M3D_INTERP_EASE_IN_OUT:
		return u < 0.5f ? 4.0f * u * u * u : 1.0f - powf(-2.0f * u + 2.0f, 3.0f) * 0.5f;
	case M3D_INTERP_BACK: {
		const float c1 = 1.70158f, c3 = c1 + 1.0f;
		float v = u - 1.0f;
		return 1.0f + c3 * v * v * v + c1 * v * v;
	}
	case M3D_INTERP_BOUNCE:
		return bounce_out(u);
	case M3D_INTERP_ELASTIC: {
		if (u <= 0.0f || u >= 1.0f)
			return u;
		const float c4 = (2.0f * 3.14159265f) / 3.0f;
		return powf(2.0f, -10.0f * u) * sinf((u * 10.0f - 0.75f) * c4) + 1.0f;
	}
	default: /* linear (bezier is handled by the track) */
		return u;
	}
}

/* auto-clamped tangent at key i (value per second): flat at the ends and at extremes, Catmull-Rom
 * elsewhere, limited so a segment never overshoots its keys (Fritsch-Carlson) */
static float auto_tangent(const struct m3d_key *k, size_t n, size_t i)
{
	if (i == 0 || i + 1 >= n)
		return 0.0f;
	float dl = (k[i].v - k[i - 1].v) / fmaxf(k[i].t - k[i - 1].t, 1e-6f);
	float dr = (k[i + 1].v - k[i].v) / fmaxf(k[i + 1].t - k[i].t, 1e-6f);
	if (dl * dr <= 0.0f)
		return 0.0f;
	float m = (k[i + 1].v - k[i - 1].v) / fmaxf(k[i + 1].t - k[i - 1].t, 1e-6f);
	float lim = 3.0f * fminf(fabsf(dl), fabsf(dr));
	if (fabsf(m) > lim)
		m = copysignf(lim, m);
	return m;
}

float m3d_track_eval(const struct m3d_track *tr, float time)
{
	size_t n = tr->keys.num;
	const struct m3d_key *k = tr->keys.array;
	if (!n)
		return 0.0f;
	if (time <= k[0].t)
		return k[0].v;
	if (time >= k[n - 1].t)
		return k[n - 1].v;
	size_t lo = 0, hi = n - 1; /* k[lo].t <= time < k[hi].t */
	while (hi - lo > 1) {
		size_t mid = (lo + hi) / 2;
		if (k[mid].t <= time)
			lo = mid;
		else
			hi = mid;
	}
	const struct m3d_key *a = &k[lo], *b = &k[hi];
	float h = b->t - a->t;
	float u = h > 1e-9f ? (time - a->t) / h : 1.0f;
	switch (a->interp) {
	case M3D_INTERP_CONSTANT:
		return a->v;
	case M3D_INTERP_BEZIER: {
		float ma = auto_tangent(k, n, lo), mb = auto_tangent(k, n, hi);
		float u2 = u * u, u3 = u2 * u;
		float h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
		return h00 * a->v + h10 * h * ma + h01 * b->v + h11 * h * mb;
	}
	default:
		return a->v + (b->v - a->v) * m3d_interp_ease(a->interp, u);
	}
}

/* ------------------------------------------------------------------ properties */

struct pdef {
	const char *name;
	int kind; /* -1 = any node */
	size_t off;
};

#define NP(n, k, f) {n, k, offsetof(struct m3d_node, f)}
static const struct pdef node_props[] = {
	NP("pos.x", -1, local.pos.x),
	NP("pos.y", -1, local.pos.y),
	NP("pos.z", -1, local.pos.z),
	NP("scale.x", -1, local.scale.x),
	NP("scale.y", -1, local.scale.y),
	NP("scale.z", -1, local.scale.z),
	NP("color.r", M3D_NODE_LIGHT, light.color.x),
	NP("color.g", M3D_NODE_LIGHT, light.color.y),
	NP("color.b", M3D_NODE_LIGHT, light.color.z),
	NP("intensity", M3D_NODE_LIGHT, light.intensity),
	NP("range", M3D_NODE_LIGHT, light.range),
	NP("inner_cone", M3D_NODE_LIGHT, light.inner_cone),
	NP("outer_cone", M3D_NODE_LIGHT, light.outer_cone),
	NP("fov", M3D_NODE_CAMERA, camera.fov),
	NP("ortho_size", M3D_NODE_CAMERA, camera.ortho_size),
	NP("opacity", M3D_NODE_LAYER, layer.opacity),
	NP("width", M3D_NODE_LAYER, layer.width),
	NP("curve", M3D_NODE_LAYER, layer.curve),
	NP("fx.density", M3D_NODE_MESH, mesh.fx.density),
	NP("fx.intensity", M3D_NODE_MESH, mesh.fx.intensity),
	NP("fx.speed", M3D_NODE_MESH, mesh.fx.speed),
	NP("fx.noise_scale", M3D_NODE_MESH, mesh.fx.noise_scale),
	NP("fx.size", M3D_NODE_MESH, mesh.fx.size),
	NP("fx.gravity", M3D_NODE_MESH, mesh.fx.gravity),
	NP("fx.spread", M3D_NODE_MESH, mesh.fx.spread),
	NP("fx.color.r", M3D_NODE_MESH, mesh.fx.color.x),
	NP("fx.color.g", M3D_NODE_MESH, mesh.fx.color.y),
	NP("fx.color.b", M3D_NODE_MESH, mesh.fx.color.z),
	NP("fx.color2.r", M3D_NODE_MESH, mesh.fx.color2.x),
	NP("fx.color2.g", M3D_NODE_MESH, mesh.fx.color2.y),
	NP("fx.color2.b", M3D_NODE_MESH, mesh.fx.color2.z),
};
#undef NP

#define MP(n, f) {n, M3D_NODE_MESH, offsetof(struct m3d_material, f)}
static const struct pdef mat_props[] = {
	MP("material.base_color.r", base_color.x),
	MP("material.base_color.g", base_color.y),
	MP("material.base_color.b", base_color.z),
	MP("material.base_color.a", base_color.w),
	MP("material.metallic", metallic),
	MP("material.roughness", roughness),
	MP("material.emissive.r", emissive.x),
	MP("material.emissive.g", emissive.y),
	MP("material.emissive.b", emissive.z),
	MP("material.emissive_strength", emissive_strength),
};
#undef MP

#define EP(n, f) {n, -1, offsetof(struct m3d_environment, f)}
static const struct pdef env_props[] = {
	EP("ambient.r", ambient.x),         EP("ambient.g", ambient.y),       EP("ambient.b", ambient.z),
	EP("ambient_intensity", ambient_intensity),
	EP("fog_color.r", fog_color.x),     EP("fog_color.g", fog_color.y),   EP("fog_color.b", fog_color.z),
	EP("fog_start", fog_start),         EP("fog_end", fog_end),           EP("fog_density", fog_density),
	EP("bg_color.r", bg_color.x),       EP("bg_color.g", bg_color.y),     EP("bg_color.b", bg_color.z),
	EP("bg_color.a", bg_color.w),       EP("bg_color2.r", bg_color2.x),   EP("bg_color2.g", bg_color2.y),
	EP("bg_color2.b", bg_color2.z),     EP("bg_color2.a", bg_color2.w),
};
#undef EP

#define COUNTOF(a) (sizeof(a) / sizeof((a)[0]))

enum { P_FLOAT = 0, P_ROT = 1, P_VISIBLE = 2 };

/* resolves a property: float pointer (P_FLOAT), or P_ROT (axis in *axis) / P_VISIBLE */
static int prop_resolve(m3d_scene *s, m3d_id node, const char *path, float **ptr, struct m3d_node **out, int *axis)
{
	*ptr = NULL;
	*out = NULL;
	if (!path)
		return -1;
	if (!node) {
		for (size_t i = 0; i < COUNTOF(env_props); i++)
			if (strcmp(path, env_props[i].name) == 0) {
				*ptr = (float *)((uint8_t *)&s->env + env_props[i].off);
				return P_FLOAT;
			}
		return -1;
	}
	struct m3d_node *n = m3d_scene_get_node(s, node);
	if (!n)
		return -1;
	*out = n;
	if (strncmp(path, "rot.", 4) == 0 && path[4] >= 'x' && path[4] <= 'z' && !path[5]) {
		*axis = path[4] - 'x';
		return P_ROT;
	}
	if (strcmp(path, "visible") == 0)
		return P_VISIBLE;
	for (size_t i = 0; i < COUNTOF(node_props); i++)
		if ((node_props[i].kind < 0 || node_props[i].kind == n->kind) && strcmp(path, node_props[i].name) == 0) {
			*ptr = (float *)((uint8_t *)n + node_props[i].off);
			return P_FLOAT;
		}
	if (n->kind == M3D_NODE_MESH && strncmp(path, "material.", 9) == 0) {
		struct m3d_material_entry *e = m3d_scene_get_material(s, n->mesh.material_id);
		struct m3d_material *m = e ? &e->mat : &n->mesh.material;
		for (size_t i = 0; i < COUNTOF(mat_props); i++)
			if (strcmp(path, mat_props[i].name) == 0) {
				*ptr = (float *)((uint8_t *)m + mat_props[i].off);
				return P_FLOAT;
			}
	}
	return -1;
}

bool m3d_anim_prop_get(m3d_scene *s, m3d_id node, const char *path, float *v)
{
	float *p;
	struct m3d_node *n;
	int axis = 0;
	switch (prop_resolve(s, node, path, &p, &n, &axis)) {
	case P_FLOAT:
		*v = *p;
		return true;
	case P_ROT: {
		struct vec3 e;
		m3d_quat_to_euler(&e, &n->local.rot);
		*v = e.ptr[axis];
		return true;
	}
	case P_VISIBLE:
		*v = n->visible ? 1.0f : 0.0f;
		return true;
	default:
		return false;
	}
}

static void mark(m3d_scene *s, m3d_id node)
{
	m3d_scene_changed(s, node ? M3D_CHANGE_NODE : M3D_CHANGE_ENV, node);
}

bool m3d_anim_prop_set(m3d_scene *s, m3d_id node, const char *path, float v)
{
	float *p;
	struct m3d_node *n;
	int axis = 0;
	switch (prop_resolve(s, node, path, &p, &n, &axis)) {
	case P_FLOAT:
		if (*p != v) {
			*p = v;
			mark(s, node);
		}
		return true;
	case P_ROT: {
		struct vec3 e;
		m3d_quat_to_euler(&e, &n->local.rot);
		e.ptr[axis] = v;
		m3d_quat_from_euler(&n->local.rot, &e);
		mark(s, node);
		return true;
	}
	case P_VISIBLE:
		if (n->visible != (v >= 0.5f)) {
			n->visible = v >= 0.5f;
			mark(s, node);
		}
		return true;
	default:
		return false;
	}
}

/* ------------------------------------------------------------------ tracks / keys */

struct m3d_track *m3d_anim_find_track(m3d_scene *s, m3d_id node, const char *path)
{
	for (size_t i = 0; i < s->anim.tracks.num; i++) {
		struct m3d_track *t = &s->anim.tracks.array[i];
		if (t->node == node && strcmp(t->path, path) == 0)
			return t;
	}
	return NULL;
}

static size_t find_key(const struct m3d_anim *a, const struct m3d_track *t, float time)
{
	float eps = same_eps(a);
	for (size_t i = 0; i < t->keys.num; i++)
		if (fabsf(t->keys.array[i].t - time) <= eps)
			return i;
	return DARRAY_INVALID;
}

static void insert_key(struct m3d_track *t, const struct m3d_key *k)
{
	size_t i = 0;
	while (i < t->keys.num && t->keys.array[i].t < k->t)
		i++;
	da_insert(t->keys, i, k);
}

bool m3d_anim_set_key(m3d_scene *s, m3d_id node, const char *path, float time, float v, int interp)
{
	float tmp;
	if (!m3d_anim_prop_get(s, node, path, &tmp))
		return false;
	struct m3d_anim *a = &s->anim;
	time = fmaxf(m3d_anim_snap(a, time), 0.0f);
	struct m3d_track *t = m3d_anim_find_track(s, node, path);
	if (!t) {
		struct m3d_track nt = {0};
		nt.node = node;
		nt.path = bstrdup(path);
		da_push_back(a->tracks, &nt);
		t = &a->tracks.array[a->tracks.num - 1];
	}
	bool step = strcmp(path, "visible") == 0;
	size_t i = find_key(a, t, time);
	if (i != DARRAY_INVALID) {
		t->keys.array[i].v = v;
		if (interp >= 0 && interp < M3D_INTERP_COUNT)
			t->keys.array[i].interp = interp;
	} else {
		struct m3d_key k = {time, v, M3D_INTERP_BEZIER};
		if (step)
			k.interp = M3D_INTERP_CONSTANT;
		else if (interp >= 0 && interp < M3D_INTERP_COUNT)
			k.interp = interp;
		else {
			/* continue the interpolation of the key before it */
			for (size_t j = t->keys.num; j-- > 0;)
				if (t->keys.array[j].t < time) {
					k.interp = t->keys.array[j].interp;
					break;
				}
		}
		insert_key(t, &k);
	}
	return true;
}

static void erase_track(m3d_scene *s, struct m3d_track *t)
{
	size_t idx = (size_t)(t - s->anim.tracks.array);
	track_free(t);
	da_erase(s->anim.tracks, idx);
}

bool m3d_anim_remove_key(m3d_scene *s, m3d_id node, const char *path, float time)
{
	struct m3d_track *t = m3d_anim_find_track(s, node, path);
	if (!t)
		return false;
	size_t i = find_key(&s->anim, t, time);
	if (i == DARRAY_INVALID)
		return false;
	da_erase(t->keys, i);
	if (!t->keys.num)
		erase_track(s, t);
	return true;
}

void m3d_anim_remove_track(m3d_scene *s, m3d_id node, const char *path)
{
	struct m3d_track *t = m3d_anim_find_track(s, node, path);
	if (t)
		erase_track(s, t);
}

static bool is_rot(const char *path, int *axis)
{
	if (strncmp(path, "rot.", 4) == 0 && path[4] >= 'x' && path[4] <= 'z' && !path[5]) {
		*axis = path[4] - 'x';
		return true;
	}
	return false;
}

/* euler of the node that matches its rotation and stays continuous with the rotation curves */
static void rot_for_key(m3d_scene *s, struct m3d_node *n, float time, struct vec3 *out)
{
	struct vec3 dec, ev;
	m3d_quat_to_euler(&dec, &n->local.rot);
	ev = dec;
	bool any = false;
	static const char *names[3] = {"rot.x", "rot.y", "rot.z"};
	for (int i = 0; i < 3; i++) {
		struct m3d_track *t = m3d_anim_find_track(s, n->id, names[i]);
		if (t && t->keys.num) {
			ev.ptr[i] = m3d_track_eval(t, time);
			any = true;
		}
	}
	if (any) {
		struct quat q;
		m3d_quat_from_euler(&q, &ev);
		if (fabsf(quat_dot(&q, &n->local.rot)) > 0.99999f) {
			*out = ev; /* unchanged rotation: keep the curve's own values (spins past 360) */
			return;
		}
		for (int i = 0; i < 3; i++)
			dec.ptr[i] += 360.0f * roundf((ev.ptr[i] - dec.ptr[i]) / 360.0f);
	}
	*out = dec;
}

bool m3d_anim_key_current(m3d_scene *s, m3d_id node, const char *path, float time)
{
	int axis;
	if (node && is_rot(path, &axis)) {
		struct m3d_node *n = m3d_scene_get_node(s, node);
		if (!n)
			return false;
		struct vec3 e;
		rot_for_key(s, n, time, &e);
		return m3d_anim_set_key(s, node, path, time, e.ptr[axis], -1);
	}
	float v;
	if (!m3d_anim_prop_get(s, node, path, &v))
		return false;
	return m3d_anim_set_key(s, node, path, time, v, -1);
}

int m3d_anim_key_transform(m3d_scene *s, m3d_id node, float time, int what)
{
	struct m3d_node *n = m3d_scene_get_node(s, node);
	if (!n)
		return 0;
	int count = 0;
	static const char *loc[3] = {"pos.x", "pos.y", "pos.z"};
	static const char *rot[3] = {"rot.x", "rot.y", "rot.z"};
	static const char *scl[3] = {"scale.x", "scale.y", "scale.z"};
	if (what & M3D_KEY_ROT) {
		struct vec3 e;
		rot_for_key(s, n, time, &e);
		for (int i = 0; i < 3; i++)
			count += m3d_anim_set_key(s, node, rot[i], time, e.ptr[i], -1);
	}
	for (int i = 0; i < 3; i++) {
		if (what & M3D_KEY_LOC)
			count += m3d_anim_set_key(s, node, loc[i], time, n->local.pos.ptr[i], -1);
		if (what & M3D_KEY_SCALE)
			count += m3d_anim_set_key(s, node, scl[i], time, n->local.scale.ptr[i], -1);
	}
	return count;
}

int m3d_anim_remove_keys_at(m3d_scene *s, m3d_id node, float time)
{
	int count = 0;
	for (size_t i = s->anim.tracks.num; i-- > 0;) {
		struct m3d_track *t = &s->anim.tracks.array[i];
		if (t->node != node)
			continue;
		size_t k = find_key(&s->anim, t, time);
		if (k == DARRAY_INVALID)
			continue;
		da_erase(t->keys, k);
		count++;
		if (!t->keys.num)
			erase_track(s, t);
	}
	return count;
}

static bool in_list(const m3d_id *ids, size_t count, m3d_id id)
{
	if (!count)
		return true;
	for (size_t i = 0; i < count; i++)
		if (ids[i] == id)
			return true;
	return false;
}

int m3d_anim_move_keys(m3d_scene *s, const m3d_id *nodes, size_t count, float from, float to)
{
	struct m3d_anim *a = &s->anim;
	to = fmaxf(m3d_anim_snap(a, to), 0.0f);
	if (fabsf(to - from) <= same_eps(a))
		return 0;
	int moved = 0;
	for (size_t i = 0; i < a->tracks.num; i++) {
		struct m3d_track *t = &a->tracks.array[i];
		if (!in_list(nodes, count, t->node))
			continue;
		size_t k = find_key(a, t, from);
		if (k == DARRAY_INVALID)
			continue;
		struct m3d_key key = t->keys.array[k];
		da_erase(t->keys, k);
		size_t old = find_key(a, t, to);
		if (old != DARRAY_INVALID)
			da_erase(t->keys, old);
		key.t = to;
		insert_key(t, &key);
		moved++;
	}
	return moved;
}

bool m3d_anim_node_has_keys(m3d_scene *s, m3d_id node)
{
	for (size_t i = 0; i < s->anim.tracks.num; i++)
		if (s->anim.tracks.array[i].node == node && s->anim.tracks.array[i].keys.num)
			return true;
	return false;
}

int m3d_anim_key_index(m3d_scene *s, const struct m3d_track *t, float time)
{
	size_t i = find_key(&s->anim, t, time);
	return i == DARRAY_INVALID ? -1 : (int)i;
}

int m3d_anim_set_interp(m3d_scene *s, const m3d_id *nodes, size_t count, float time, int interp)
{
	if (interp < 0 || interp >= M3D_INTERP_COUNT)
		return 0;
	int n = 0;
	for (size_t i = 0; i < s->anim.tracks.num; i++) {
		struct m3d_track *t = &s->anim.tracks.array[i];
		if (!in_list(nodes, count, t->node))
			continue;
		size_t k = find_key(&s->anim, t, time);
		if (k != DARRAY_INVALID) {
			t->keys.array[k].interp = interp;
			n++;
		}
	}
	return n;
}

void m3d_anim_drop_node(m3d_scene *s, m3d_id node)
{
	for (size_t i = s->anim.tracks.num; i-- > 0;)
		if (s->anim.tracks.array[i].node == node)
			erase_track(s, &s->anim.tracks.array[i]);
}

void m3d_anim_copy_node(m3d_scene *s, m3d_id from, m3d_id to)
{
	size_t n = s->anim.tracks.num;
	for (size_t i = 0; i < n; i++) {
		struct m3d_track *src = &s->anim.tracks.array[i];
		if (src->node != from)
			continue;
		struct m3d_track nt = {0};
		nt.node = to;
		nt.path = bstrdup(src->path);
		da_copy(nt.keys, src->keys);
		da_push_back(s->anim.tracks, &nt); /* may move the array: src is not used after this */
	}
}

/* ------------------------------------------------------------------ playback */

struct rot_pending {
	m3d_id node;
	struct vec3 e;
	int mask;
};

void m3d_anim_apply(m3d_scene *s)
{
	struct m3d_anim *a = &s->anim;
	DARRAY(struct rot_pending) rots;
	da_init(rots);
	for (size_t i = 0; i < a->tracks.num; i++) {
		struct m3d_track *t = &a->tracks.array[i];
		if (!t->keys.num)
			continue;
		float v = m3d_track_eval(t, a->time);
		int axis;
		if (t->node && is_rot(t->path, &axis)) {
			size_t j = 0;
			while (j < rots.num && rots.array[j].node != t->node)
				j++;
			if (j == rots.num) {
				struct rot_pending rp = {t->node, {0}, 0};
				da_push_back(rots, &rp);
			}
			rots.array[j].e.ptr[axis] = v;
			rots.array[j].mask |= 1 << axis;
			continue;
		}
		m3d_anim_prop_set(s, t->node, t->path, v);
	}
	for (size_t j = 0; j < rots.num; j++) {
		struct rot_pending *rp = &rots.array[j];
		struct m3d_node *n = m3d_scene_get_node(s, rp->node);
		if (!n)
			continue;
		struct vec3 e;
		m3d_quat_to_euler(&e, &n->local.rot);
		for (int k = 0; k < 3; k++)
			if (rp->mask & (1 << k))
				e.ptr[k] = rp->e.ptr[k];
		struct quat q;
		m3d_quat_from_euler(&q, &e);
		if (memcmp(&q, &n->local.rot, sizeof(q)) != 0) {
			n->local.rot = q;
			mark(s, n->id);
		}
	}
	da_free(rots);
}

void m3d_anim_set_time(m3d_scene *s, float t)
{
	s->anim.time = fmaxf(t, 0.0f);
	m3d_anim_apply(s);
}

bool m3d_anim_tick(m3d_scene *s, float seconds)
{
	struct m3d_anim *a = &s->anim;
	if (!a->playing)
		return false;
	float len = a->end - a->start;
	if (len <= 1e-4f) {
		a->playing = false;
		return false;
	}
	float dt = seconds * a->speed;
	if (a->time < a->start || a->time > a->end)
		a->time = a->start;
	switch (a->loop) {
	case M3D_LOOP_PINGPONG:
		if (a->dir != 1 && a->dir != -1)
			a->dir = 1;
		a->time += dt * (float)a->dir;
		for (int guard = 0; guard < 8 && (a->time > a->end || a->time < a->start); guard++) {
			if (a->time > a->end) {
				a->time = a->end - (a->time - a->end);
				a->dir = -1;
			} else {
				a->time = a->start + (a->start - a->time);
				a->dir = 1;
			}
		}
		a->time = m3d_clampf(a->time, a->start, a->end);
		break;
	case M3D_LOOP_ONCE:
		a->time += dt;
		if (a->time >= a->end) {
			a->time = a->end;
			a->playing = false;
		}
		break;
	default:
		a->time += dt;
		if (a->time >= a->end)
			a->time = a->start + fmodf(a->time - a->start, len);
		break;
	}
	m3d_anim_apply(s);
	return true;
}

/* ------------------------------------------------------------------ (de)serialization */

obs_data_t *m3d_anim_save(m3d_scene *s)
{
	struct m3d_anim *a = &s->anim;
	obs_data_t *d = obs_data_create();
	obs_data_set_double(d, "start", a->start);
	obs_data_set_double(d, "end", a->end);
	obs_data_set_double(d, "fps", a->fps);
	obs_data_set_double(d, "speed", a->speed);
	obs_data_set_string(d, "loop", loop_names[a->loop >= 0 && a->loop < 3 ? a->loop : 1]);
	obs_data_set_bool(d, "autoplay", a->autoplay);
	obs_data_set_bool(d, "playing", a->playing);
	obs_data_set_double(d, "time", a->time);
	obs_data_array_t *arr = obs_data_array_create();
	for (size_t i = 0; i < a->tracks.num; i++) {
		struct m3d_track *t = &a->tracks.array[i];
		if (!t->keys.num || (t->node && !m3d_scene_get_node(s, t->node)))
			continue;
		obs_data_t *td = obs_data_create();
		obs_data_set_int(td, "node", t->node);
		obs_data_set_string(td, "path", t->path);
		obs_data_array_t *keys = obs_data_array_create();
		for (size_t k = 0; k < t->keys.num; k++) {
			obs_data_t *kd = obs_data_create();
			obs_data_set_double(kd, "t", t->keys.array[k].t);
			obs_data_set_double(kd, "v", t->keys.array[k].v);
			obs_data_set_string(kd, "interp", m3d_interp_name(t->keys.array[k].interp));
			obs_data_array_push_back(keys, kd);
			obs_data_release(kd);
		}
		obs_data_set_array(td, "keys", keys);
		obs_data_array_release(keys);
		obs_data_array_push_back(arr, td);
		obs_data_release(td);
	}
	obs_data_set_array(d, "tracks", arr);
	obs_data_array_release(arr);
	return d;
}

static bool has(obs_data_t *d, const char *k)
{
	return obs_data_has_user_value(d, k);
}

void m3d_anim_load(m3d_scene *s, obs_data_t *d)
{
	struct m3d_anim *a = &s->anim;
	m3d_anim_clear_tracks(a);
	m3d_anim_init(a);
	if (!d)
		return;
	if (has(d, "start"))
		a->start = fmaxf((float)obs_data_get_double(d, "start"), 0.0f);
	if (has(d, "end"))
		a->end = (float)obs_data_get_double(d, "end");
	if (a->end <= a->start)
		a->end = a->start + 1.0f;
	if (has(d, "fps"))
		a->fps = m3d_clampf((float)obs_data_get_double(d, "fps"), 1.0f, 240.0f);
	if (has(d, "speed"))
		a->speed = m3d_clampf((float)obs_data_get_double(d, "speed"), -100.0f, 100.0f);
	if (has(d, "loop")) {
		const char *l = obs_data_get_string(d, "loop");
		for (int i = 0; i < 3; i++)
			if (strcmp(l, loop_names[i]) == 0)
				a->loop = i;
	}
	if (has(d, "autoplay"))
		a->autoplay = obs_data_get_bool(d, "autoplay");
	a->playing = obs_data_get_bool(d, "playing");
	a->time = fmaxf((float)obs_data_get_double(d, "time"), 0.0f);
	obs_data_array_t *arr = obs_data_get_array(d, "tracks");
	size_t cnt = obs_data_array_count(arr);
	for (size_t i = 0; i < cnt; i++) {
		obs_data_t *td = obs_data_array_item(arr, i);
		const char *path = obs_data_get_string(td, "path");
		if (path && *path) {
			struct m3d_track t = {0};
			t.node = (m3d_id)obs_data_get_int(td, "node");
			t.path = bstrdup(path);
			obs_data_array_t *keys = obs_data_get_array(td, "keys");
			size_t kc = obs_data_array_count(keys);
			for (size_t k = 0; k < kc; k++) {
				obs_data_t *kd = obs_data_array_item(keys, k);
				struct m3d_key key;
				key.t = fmaxf((float)obs_data_get_double(kd, "t"), 0.0f);
				key.v = (float)obs_data_get_double(kd, "v");
				key.interp = m3d_interp_from_name(obs_data_get_string(kd, "interp"));
				if (key.interp < 0)
					key.interp = M3D_INTERP_BEZIER;
				if (isfinite(key.t) && isfinite(key.v) && find_key(a, &t, key.t) == DARRAY_INVALID)
					insert_key(&t, &key);
				obs_data_release(kd);
			}
			obs_data_array_release(keys);
			if (t.keys.num && !m3d_anim_find_track(s, t.node, t.path))
				da_push_back(a->tracks, &t);
			else
				track_free(&t);
		}
		obs_data_release(td);
	}
	obs_data_array_release(arr);
}
