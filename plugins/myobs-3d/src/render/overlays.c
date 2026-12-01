/* editor overlays: grid, orientation gizmo, light/camera/empty icons, selection bounds */
#include "renderer.h"

static void color_vec(struct vec4 *c, uint32_t argb)
{
	vec4_set(c, ((argb >> 16) & 0xff) / 255.0f, ((argb >> 8) & 0xff) / 255.0f, (argb & 0xff) / 255.0f,
		 ((argb >> 24) & 0xff) / 255.0f);
}

/* draws pairs of points as lines with the Line technique, view_proj from v */
static void lines_vp(const struct matrix4 *vp, const struct vec3 *pts, size_t count, uint32_t color)
{
	struct m3d_fx *fx = m3d_fx();
	if (!fx || !count)
		return;
	size_t total = count * 2;
	size_t i = 0;
	while (i < total) {
		size_t n = total - i;
		if (n > 500)
			n = 500;
		struct vec4 c;
		color_vec(&c, color);
		m3d_set_mat(fx->vp, vp);
		gs_effect_set_vec4(fx->line_color, &c);
		gs_technique_t *tech = gs_effect_get_technique(fx->e, "Line");
		gs_technique_begin(tech);
		gs_technique_begin_pass(tech, 0);
		gs_render_start(true);
		for (size_t k = 0; k < n; k++)
			gs_vertex3v(&pts[i + k]);
		gs_render_stop(GS_LINES);
		gs_technique_end_pass(tech);
		gs_technique_end(tech);
		i += n;
	}
}

void m3d_draw_lines(const struct m3d_view *v, const struct vec3 *pts, size_t count, uint32_t color)
{
	lines_vp(&v->view_proj, pts, count, color);
}

/* small line list builder on the stack */
#define MAXL 512
struct lines {
	struct vec3 p[MAXL * 2];
	size_t n;
};

static void L(struct lines *l, const struct vec3 *a, const struct vec3 *b)
{
	if (l->n >= MAXL)
		return;
	l->p[l->n * 2] = *a;
	l->p[l->n * 2 + 1] = *b;
	l->n++;
}

static void Lm(struct lines *l, const struct matrix4 *m, float ax, float ay, float az, float bx, float by, float bz)
{
	struct vec3 a, b, wa, wb;
	vec3_set(&a, ax, ay, az);
	vec3_set(&b, bx, by, bz);
	m3d_xform_point(&wa, &a, m);
	m3d_xform_point(&wb, &b, m);
	L(l, &wa, &wb);
}

static void circle(struct lines *l, const struct matrix4 *m, int axis, float r)
{
	const int seg = 24;
	for (int i = 0; i < seg; i++) {
		float a0 = (float)i / seg * 2 * M3D_PI, a1 = (float)(i + 1) / seg * 2 * M3D_PI;
		float c0 = cosf(a0) * r, s0 = sinf(a0) * r, c1 = cosf(a1) * r, s1 = sinf(a1) * r;
		if (axis == 0)
			Lm(l, m, 0, c0, s0, 0, c1, s1);
		else if (axis == 1)
			Lm(l, m, c0, 0, s0, c1, 0, s1);
		else
			Lm(l, m, c0, s0, 0, c1, s1, 0);
	}
}

/* unscaled world matrix of a node (icons keep a constant size) */
static void unscaled(struct matrix4 *o, const struct matrix4 *w)
{
	*o = *w;
	float a = m3d_vlen3(&o->x), b = m3d_vlen3(&o->y), c = m3d_vlen3(&o->z);
	if (a > 1e-8f)
		vec4_divf(&o->x, &o->x, a);
	if (b > 1e-8f)
		vec4_divf(&o->y, &o->y, b);
	if (c > 1e-8f)
		vec4_divf(&o->z, &o->z, c);
	o->x.w = o->y.w = o->z.w = 0;
}

static void icon_lines(struct lines *l, struct m3d_node *n, const struct m3d_view *v)
{
	struct matrix4 m;
	unscaled(&m, &n->world);
	/* constant screen size: scale with distance */
	struct vec3 p;
	vec3_set(&p, m.t.x, m.t.y, m.t.z);
	float d = vec3_dist(&p, &v->eye);
	float k = v->ortho ? v->ortho_size * 0.08f : d * 0.06f;
	k = m3d_clampf(k, 0.05f, 50.0f);
	struct matrix4 sm = m;
	vec4_mulf(&sm.x, &sm.x, k);
	vec4_mulf(&sm.y, &sm.y, k);
	vec4_mulf(&sm.z, &sm.z, k);
	switch (n->kind) {
	case M3D_NODE_EMPTY:
		Lm(l, &sm, -1, 0, 0, 1, 0, 0);
		Lm(l, &sm, 0, -1, 0, 0, 1, 0);
		Lm(l, &sm, 0, 0, -1, 0, 0, 1);
		break;
	case M3D_NODE_LIGHT:
		circle(l, &sm, 0, 0.5f);
		circle(l, &sm, 1, 0.5f);
		circle(l, &sm, 2, 0.5f);
		if (n->light.type != M3D_LIGHT_POINT)
			Lm(l, &sm, 0, 0, 0, 0, 0, -4);
		if (n->light.type == M3D_LIGHT_SPOT) {
			float r = n->light.range > 0 ? n->light.range : 10.0f;
			float t = tanf(M3D_DEG2RAD(m3d_clampf(n->light.outer_cone, 1, 89))) * r;
			Lm(l, &m, 0, 0, 0, t, 0, -r);
			Lm(l, &m, 0, 0, 0, -t, 0, -r);
			Lm(l, &m, 0, 0, 0, 0, t, -r);
			Lm(l, &m, 0, 0, 0, 0, -t, -r);
			struct matrix4 cm = m;
			struct vec3 off;
			vec3_set(&off, 0, 0, -r);
			m3d_xform_point(&off, &off, &m);
			cm.t.x = off.x, cm.t.y = off.y, cm.t.z = off.z;
			circle(l, &cm, 2, t);
		}
		break;
	case M3D_NODE_CAMERA: {
		float fov = n->camera.fov > 1 ? n->camera.fov : 50.0f;
		float dz = 2.0f, hy = tanf(M3D_DEG2RAD(fov) * 0.5f) * dz, hx = hy * 16.0f / 9.0f;
		Lm(l, &sm, 0, 0, 0, hx, hy, -dz);
		Lm(l, &sm, 0, 0, 0, -hx, hy, -dz);
		Lm(l, &sm, 0, 0, 0, hx, -hy, -dz);
		Lm(l, &sm, 0, 0, 0, -hx, -hy, -dz);
		Lm(l, &sm, hx, hy, -dz, -hx, hy, -dz);
		Lm(l, &sm, -hx, hy, -dz, -hx, -hy, -dz);
		Lm(l, &sm, -hx, -hy, -dz, hx, -hy, -dz);
		Lm(l, &sm, hx, -hy, -dz, hx, hy, -dz);
		/* up triangle */
		Lm(l, &sm, -hx * 0.5f, hy * 1.1f, -dz, hx * 0.5f, hy * 1.1f, -dz);
		Lm(l, &sm, hx * 0.5f, hy * 1.1f, -dz, 0, hy * 1.6f, -dz);
		Lm(l, &sm, 0, hy * 1.6f, -dz, -hx * 0.5f, hy * 1.1f, -dz);
		break;
	}
	default:
		break;
	}
}

static void box_lines(struct lines *l, const struct vec3 *mn, const struct vec3 *mx)
{
	struct vec3 c[8];
	for (int i = 0; i < 8; i++)
		vec3_set(&c[i], (i & 1) ? mx->x : mn->x, (i & 2) ? mx->y : mn->y, (i & 4) ? mx->z : mn->z);
	static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
				     {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
	for (int i = 0; i < 12; i++)
		L(l, &c[e[i][0]], &c[e[i][1]]);
}

static void draw_grid(const struct m3d_view *v)
{
	struct m3d_fx *fx = m3d_fx();
	/* a big quad on y = 0 around the point the camera looks at */
	struct vec3 o, d;
	vec3_set(&d, -v->inv_view.z.x, -v->inv_view.z.y, -v->inv_view.z.z);
	o = v->eye;
	float h = fabsf(o.y) + 1.0f;
	float ext = m3d_clampf(h * 40.0f, 50.0f, 2000.0f);
	float cx = o.x, cz = o.z;
	if (fabsf(d.y) > 1e-3f && (-o.y / d.y) > 0) {
		float t = fminf(-o.y / d.y, ext * 0.5f);
		cx = o.x + d.x * t;
		cz = o.z + d.z * t;
	}
	struct vec4 fp;
	vec4_set(&fp, 0, 0, ext * 0.6f, 0);
	m3d_set_mat(fx->vp, &v->view_proj);
	gs_effect_set_vec3(fx->cam_pos, &v->eye);
	gs_effect_set_vec4(fx->fog_par, &fp);
	gs_technique_t *tech = gs_effect_get_technique(fx->e, "Grid");
	gs_technique_begin(tech);
	gs_technique_begin_pass(tech, 0);
	gs_render_start(true);
	gs_vertex3f(cx - ext, 0, cz - ext);
	gs_vertex3f(cx + ext, 0, cz - ext);
	gs_vertex3f(cx - ext, 0, cz + ext);
	gs_vertex3f(cx + ext, 0, cz - ext);
	gs_vertex3f(cx + ext, 0, cz + ext);
	gs_vertex3f(cx - ext, 0, cz + ext);
	gs_render_stop(GS_TRIS);
	gs_technique_end_pass(tech);
	gs_technique_end(tech);
}

static bool is_selected(const struct m3d_overlay_ctx *c, m3d_id id)
{
	for (size_t i = 0; i < c->num_selected; i++)
		if (c->selected[i] == id)
			return true;
	return false;
}

void m3d_overlays_draw_scene(const struct m3d_overlay_ctx *c)
{
	if (!m3d_fx())
		return;
	m3d_scene *s = c->s;
	gs_set_cull_mode(GS_NEITHER);
	gs_blend_function_separate(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	if (c->flags & M3D_RENDER_GRID)
		draw_grid(c->v);
	static struct lines g_icons, g_sel; /* graphics thread only */
	struct lines *icons = &g_icons, *sel = &g_sel;
	icons->n = sel->n = 0;
	for (size_t i = 0; i < s->nodes.num; i++) {
		struct m3d_node *n = s->nodes.array[i];
		bool selected = c->num_selected && is_selected(c, n->id);
		bool icon_kind = n->kind == M3D_NODE_LIGHT || n->kind == M3D_NODE_CAMERA || n->kind == M3D_NODE_EMPTY;
		if (icon_kind && (c->flags & M3D_RENDER_ICONS)) {
			if (n->kind == M3D_NODE_CAMERA && n->id == s->active_camera && c->v &&
			    vec3_dist(&c->v->eye, &(struct vec3){.x = n->world.t.x, .y = n->world.t.y, .z = n->world.t.z}) < 1e-3f)
				continue; /* looking through it */
			icon_lines(selected ? sel : icons, n, c->v);
		}
		if (!selected && (c->flags & M3D_RENDER_ICONS) && n->kind == M3D_NODE_MESH && n->visible &&
		    n->mesh.fx.type != M3D_FX_NONE) {
			/* effects have no surface: show their box (resize it with the scale gizmo) */
			const struct matrix4 *m = &n->world;
			for (int e = 0; e < 4; e++) {
				float a = (e & 1) ? 0.5f : -0.5f, b = (e & 2) ? 0.5f : -0.5f;
				Lm(icons, m, -0.5f, a, b, 0.5f, a, b);
				Lm(icons, m, a, -0.5f, b, a, 0.5f, b);
				Lm(icons, m, a, b, -0.5f, a, b, 0.5f);
			}
		}
		if (selected && (c->flags & M3D_RENDER_SELECTION) && !icon_kind) {
			struct vec3 mn, mx;
			if (m3d_scene_node_bounds(s, n->id, false, &mn, &mx))
				box_lines(sel, &mn, &mx);
		}
	}
	if (icons->n)
		lines_vp(&c->v->view_proj, icons->p, icons->n, 0xE0101010);
	if (sel->n) {
		/* selection is drawn on top */
		gs_enable_depth_test(false);
		lines_vp(&c->v->view_proj, sel->p, sel->n, 0xFFFF9A1F);
		gs_enable_depth_test(true);
	}
}

void m3d_overlays_draw_axes(const struct m3d_view *v, uint32_t w, uint32_t h)
{
	if (!m3d_fx())
		return;
	uint32_t size = (h < w ? h : w) / 8;
	if (size < 48)
		size = 48;
	if (size > 160)
		size = 160;
	gs_viewport_push();
	gs_set_viewport(8, (int)h - (int)size - 8, (int)size, (int)size);
	/* rotation only view, ortho */
	struct matrix4 rot = v->view;
	rot.t.x = rot.t.y = 0;
	rot.t.z = -3.0f;
	struct matrix4 proj, vp;
	m3d_ortho(&proj, 1.3f, 1.3f, 0.1f, 10.0f);
	matrix4_mul(&vp, &rot, &proj);
	struct vec3 o, x, y, z;
	vec3_zero(&o);
	vec3_set(&x, 1, 0, 0);
	vec3_set(&y, 0, 1, 0);
	vec3_set(&z, 0, 0, 1);
	struct vec3 px[2] = {o, x}, py[2] = {o, y}, pz[2] = {o, z};
	lines_vp(&vp, px, 1, 0xFFE8505A);
	lines_vp(&vp, py, 1, 0xFF7FCC40);
	lines_vp(&vp, pz, 1, 0xFF4D80F0);
	gs_viewport_pop();
}

void m3d_overlays_free(void)
{
}
