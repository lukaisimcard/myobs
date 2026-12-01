/* CPU picking: ray vs bounds, then triangles (meshes) / quad (layers) / spheres (icons) */
#include "renderer.h"

static bool effective_visible(m3d_scene *s, struct m3d_node *n)
{
	int guard = 0;
	while (n && guard++ < 1000) {
		if (!n->visible)
			return false;
		n = m3d_scene_get_node(s, n->parent);
	}
	return true;
}

/* ray (world) vs mesh with matrix m; returns world distance or -1, fills the world normal */
static float ray_mesh(const struct vec3 *o, const struct vec3 *d, const struct m3d_mesh *mesh, const struct matrix4 *m,
		      struct vec3 *nrm_out)
{
	struct matrix4 inv;
	if (!matrix4_inv(&inv, m))
		return -1.0f;
	struct vec3 lo, ld;
	m3d_xform_point(&lo, o, &inv);
	m3d_xform_dir(&ld, d, &inv);
	struct vec3 mn, mx;
	vec3_set(&mn, mesh->aabb_min[0], mesh->aabb_min[1], mesh->aabb_min[2]);
	vec3_set(&mx, mesh->aabb_max[0], mesh->aabb_max[1], mesh->aabb_max[2]);
	/* pad flat boxes so planes are hittable */
	vec3_subf(&mn, &mn, 1e-4f);
	vec3_addf(&mx, &mx, 1e-4f);
	if (m3d_ray_aabb(&lo, &ld, &mn, &mx) < 0.0f)
		return -1.0f;
	float best = 1e30f;
	uint32_t best_t = UINT32_MAX;
	for (uint32_t t = 0; t + 2 < mesh->num_indices; t += 3) {
		uint32_t i0 = mesh->indices[t], i1 = mesh->indices[t + 1], i2 = mesh->indices[t + 2];
		if (i0 >= mesh->num_verts || i1 >= mesh->num_verts || i2 >= mesh->num_verts)
			continue;
		struct vec3 a, b, c;
		vec3_set(&a, mesh->verts[i0].pos[0], mesh->verts[i0].pos[1], mesh->verts[i0].pos[2]);
		vec3_set(&b, mesh->verts[i1].pos[0], mesh->verts[i1].pos[1], mesh->verts[i1].pos[2]);
		vec3_set(&c, mesh->verts[i2].pos[0], mesh->verts[i2].pos[1], mesh->verts[i2].pos[2]);
		float tt = m3d_ray_tri(&lo, &ld, &a, &b, &c);
		if (tt >= 0.0f && tt < best) {
			best = tt;
			best_t = t;
		}
	}
	if (best_t == UINT32_MAX)
		return -1.0f;
	/* local hit -> world distance */
	struct vec3 lh, wh, step;
	vec3_mulf(&step, &ld, best);
	vec3_add(&lh, &lo, &step);
	m3d_xform_point(&wh, &lh, m);
	if (nrm_out) {
		const float *p0 = mesh->verts[mesh->indices[best_t]].pos, *p1 = mesh->verts[mesh->indices[best_t + 1]].pos,
			    *p2 = mesh->verts[mesh->indices[best_t + 2]].pos;
		struct vec3 a, b, c, e1, e2, n, wa, wb, wc;
		vec3_set(&a, p0[0], p0[1], p0[2]);
		vec3_set(&b, p1[0], p1[1], p1[2]);
		vec3_set(&c, p2[0], p2[1], p2[2]);
		m3d_xform_point(&wa, &a, m);
		m3d_xform_point(&wb, &b, m);
		m3d_xform_point(&wc, &c, m);
		vec3_sub(&e1, &wb, &wa);
		vec3_sub(&e2, &wc, &wa);
		vec3_cross(&n, &e1, &e2);
		vec3_norm(&n, &n);
		if (vec3_dot(&n, d) > 0.0f)
			vec3_neg(&n, &n);
		*nrm_out = n;
	}
	return vec3_dist(&wh, o);
}

static float ray_quad(const struct vec3 *o, const struct vec3 *d, const struct matrix4 *m, struct vec3 *nrm_out)
{
	struct matrix4 inv;
	if (!matrix4_inv(&inv, m))
		return -1.0f;
	struct vec3 lo, ld;
	m3d_xform_point(&lo, o, &inv);
	m3d_xform_dir(&ld, d, &inv);
	if (fabsf(ld.z) < 1e-12f)
		return -1.0f;
	float t = -lo.z / ld.z;
	if (t < 0.0f)
		return -1.0f;
	float x = lo.x + ld.x * t, y = lo.y + ld.y * t;
	if (fabsf(x) > 0.5f || fabsf(y) > 0.5f)
		return -1.0f;
	struct vec3 lh, wh;
	vec3_set(&lh, x, y, 0);
	m3d_xform_point(&wh, &lh, m);
	if (nrm_out) {
		vec3_set(nrm_out, m->z.x, m->z.y, m->z.z);
		vec3_norm(nrm_out, nrm_out);
		if (vec3_dot(nrm_out, d) > 0.0f)
			vec3_neg(nrm_out, nrm_out);
	}
	return vec3_dist(&wh, o);
}

static float ray_sphere(const struct vec3 *o, const struct vec3 *d, const struct vec3 *c, float r)
{
	struct vec3 oc;
	vec3_sub(&oc, o, c);
	float b = vec3_dot(&oc, d);
	float cc = vec3_dot(&oc, &oc) - r * r;
	float disc = b * b - cc;
	if (disc < 0.0f)
		return -1.0f;
	float t = -b - sqrtf(disc);
	if (t < 0.0f)
		t = -b + sqrtf(disc);
	return t >= 0.0f ? t : -1.0f;
}

static bool pick_ray_view(m3d_scene *s, const struct vec3 *o, const struct vec3 *dir, uint32_t flags,
			  const struct m3d_view *v, struct m3d_pick_result *res)
{
	struct vec3 d;
	vec3_norm(&d, dir);
	m3d_scene_lock(s);
	m3d_scene_update_world(s);
	float best = 1e30f;
	m3d_id best_id = 0;
	struct vec3 best_n;
	vec3_set(&best_n, 0, 1, 0);
	float fx_best = 1e30f;
	m3d_id fx_id = 0;
	struct vec3 fx_n = best_n;
	struct matrix4 fx_world;
	matrix4_identity(&fx_world);
	for (size_t i = 0; i < s->nodes.num; i++) {
		struct m3d_node *n = s->nodes.array[i];
		if (n->locked && !(flags & M3D_PICK_LOCKED))
			continue;
		if (!(flags & M3D_PICK_HIDDEN) && !effective_visible(s, n))
			continue;
		float t = -1.0f;
		struct vec3 nn;
		vec3_set(&nn, 0, 1, 0);
		switch (n->kind) {
		case M3D_NODE_MESH: {
			m3d_asset *a = m3d_node_geometry(s, n, m3d_node_asset(n, true), true, NULL);
			if (!a)
				break;
			uint32_t count = a->num_nodes ? a->num_nodes : a->num_meshes;
			for (uint32_t k = 0; k < count; k++) {
				int mi = a->num_nodes ? a->nodes[k].mesh : (int)k;
				if (mi < 0 || (uint32_t)mi >= a->num_meshes)
					continue;
				struct matrix4 w;
				if (a->num_nodes)
					matrix4_mul(&w, (struct matrix4 *)a->nodes[k].world, &n->world);
				else
					w = n->world;
				struct vec3 hn;
				float tt = ray_mesh(o, &d, &a->meshes[mi], &w, &hn);
				if (tt >= 0.0f && (t < 0.0f || tt < t)) {
					t = tt;
					nn = hn;
				}
			}
			break;
		}
		case M3D_NODE_LAYER: {
			struct matrix4 m;
			m3d_layer_matrix(n, v, &m);
			t = ray_quad(o, &d, &m, &nn);
			break;
		}
		default:
			if (flags & M3D_PICK_ICONS) {
				struct vec3 c;
				vec3_set(&c, n->world.t.x, n->world.t.y, n->world.t.z);
				float dist = vec3_dist(&c, o);
				float r = (v && v->ortho) ? v->ortho_size * 0.05f : dist * 0.04f;
				r = m3d_clampf(r, 0.03f, 30.0f);
				t = ray_sphere(o, &d, &c, r);
				if (t >= 0.0f) {
					vec3_neg(&nn, &d);
				}
			}
			break;
		}
		if (t >= 0.0f && n->kind == M3D_NODE_MESH && n->mesh.fx.type != M3D_FX_NONE) {
			/* see-through effects (fog, fire, particles) only win when nothing solid is under the cursor */
			if (t < fx_best) {
				fx_best = t;
				fx_id = n->id;
				fx_n = nn;
				fx_world = n->world;
			}
		} else if (t >= 0.0f && t < best) {
			best = t;
			best_id = n->id;
			best_n = nn;
		}
	}
	m3d_scene_unlock(s);
	/* the nearest effect wins over a solid hit behind it, unless that solid sits inside the effect
	 * (an object in fog stays clickable, the floor under a fire does not steal the click) */
	bool fx_wins = fx_id && !best_id;
	if (fx_id && best_id && fx_best < best) {
		struct matrix4 inv;
		fx_wins = true;
		if (matrix4_inv(&inv, &fx_world)) {
			struct vec3 hit, step, l;
			vec3_mulf(&step, &d, best);
			vec3_add(&hit, o, &step);
			m3d_xform_point(&l, &hit, &inv);
			fx_wins = !(fabsf(l.x) < 0.45f && fabsf(l.y) < 0.45f && fabsf(l.z) < 0.45f);
		}
	}
	if (fx_wins) {
		best = fx_best;
		best_id = fx_id;
		best_n = fx_n;
	}
	if (!best_id)
		return false;
	if (res) {
		res->id = best_id;
		res->distance = best;
		struct vec3 step;
		vec3_mulf(&step, &d, best);
		vec3_add(&res->pos, o, &step);
		res->normal = best_n;
	}
	return true;
}

bool m3d_scene_pick_ray(m3d_scene *s, const struct vec3 *origin, const struct vec3 *dir, uint32_t flags,
			struct m3d_pick_result *res)
{
	return pick_ray_view(s, origin, dir, flags, NULL, res);
}

bool m3d_scene_pick(m3d_scene *s, const struct m3d_view *v, uint32_t w, uint32_t h, float x, float y, uint32_t flags,
		    struct m3d_pick_result *res)
{
	struct vec3 o, d;
	m3d_view_ray(v, w, h, x, y, &o, &d);
	return pick_ray_view(s, &o, &d, flags, v, res);
}

static void grow(struct vec3 *mn, struct vec3 *mx, const struct vec3 *a, const struct vec3 *b, bool *any)
{
	if (!*any) {
		*mn = *a;
		*mx = *b;
		*any = true;
	} else {
		vec3_min(mn, mn, a);
		vec3_max(mx, mx, b);
	}
}

static void bounds_rec(m3d_scene *s, struct m3d_node *n, bool recursive, struct vec3 *mn, struct vec3 *mx, bool *any,
		       int depth)
{
	struct vec3 a, b;
	switch (n->kind) {
	case M3D_NODE_MESH: {
		m3d_asset *as = m3d_node_geometry(s, n, m3d_node_asset(n, true), true, NULL);
		if (as) {
			m3d_aabb_xform(&a, &b, as->aabb_min, as->aabb_max, &n->world);
			grow(mn, mx, &a, &b, any);
		}
		break;
	}
	case M3D_NODE_LAYER: {
		struct matrix4 m;
		float lmn[3] = {-0.5f, -0.5f, 0}, lmx[3] = {0.5f, 0.5f, 0};
		m3d_layer_matrix(n, NULL, &m);
		if (n->layer.curve > 0.5f) /* curved: edges come forward by up to ~width/2 */
			lmx[2] = 0.5f;
		m3d_aabb_xform(&a, &b, lmn, lmx, &m);
		grow(mn, mx, &a, &b, any);
		break;
	}
	default: {
		struct vec3 c;
		vec3_set(&c, n->world.t.x, n->world.t.y, n->world.t.z);
		vec3_subf(&a, &c, 0.25f);
		vec3_addf(&b, &c, 0.25f);
		grow(mn, mx, &a, &b, any);
		break;
	}
	}
	if (!recursive || depth > 1000)
		return;
	for (size_t i = 0; i < n->children.num; i++) {
		struct m3d_node *c = m3d_scene_get_node(s, n->children.array[i]);
		if (c)
			bounds_rec(s, c, true, mn, mx, any, depth + 1);
	}
}

bool m3d_scene_node_bounds(m3d_scene *s, m3d_id id, bool recursive, struct vec3 *mn, struct vec3 *mx)
{
	m3d_scene_lock(s);
	m3d_scene_update_world(s);
	bool any = false;
	if (!id) {
		for (size_t i = 0; i < s->roots.num; i++) {
			struct m3d_node *n = m3d_scene_get_node(s, s->roots.array[i]);
			if (n)
				bounds_rec(s, n, true, mn, mx, &any, 0);
		}
	} else {
		struct m3d_node *n = m3d_scene_get_node(s, id);
		if (n)
			bounds_rec(s, n, recursive, mn, mx, &any, 0);
	}
	m3d_scene_unlock(s);
	return any;
}
