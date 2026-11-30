#include "myobs3d.h"
#include "m3d-math.h"

static void view_finish(struct m3d_view *v)
{
	matrix4_mul(&v->view_proj, &v->view, &v->proj);
	matrix4_inv(&v->inv_view, &v->view);
	vec3_set(&v->eye, v->inv_view.t.x, v->inv_view.t.y, v->inv_view.t.z);
}

void m3d_view_from_matrix(struct m3d_view *v, const struct matrix4 *cam_world, const struct m3d_camera_data *cam,
			  float aspect)
{
	/* remove scale from the camera matrix */
	struct matrix4 w = *cam_world;
	float lx = m3d_vlen3(&w.x), ly = m3d_vlen3(&w.y), lz = m3d_vlen3(&w.z);
	if (lx > 1e-8f)
		vec4_divf(&w.x, &w.x, lx);
	if (ly > 1e-8f)
		vec4_divf(&w.y, &w.y, ly);
	if (lz > 1e-8f)
		vec4_divf(&w.z, &w.z, lz);
	w.x.w = w.y.w = w.z.w = 0.0f;
	w.t.w = 1.0f;
	memset(v, 0, sizeof(*v));
	matrix4_inv(&v->view, &w);
	if (aspect <= 0.0f)
		aspect = 16.0f / 9.0f;
	v->znear = cam->znear > 1e-4f ? cam->znear : 0.05f;
	v->zfar = cam->zfar > v->znear ? cam->zfar : v->znear * 1000.0f;
	v->fov = cam->fov > 0.5f ? cam->fov : 50.0f;
	v->ortho_size = cam->ortho_size > 1e-4f ? cam->ortho_size : 5.0f;
	v->ortho = cam->projection == M3D_PROJ_ORTHO;
	if (v->ortho)
		m3d_ortho(&v->proj, v->ortho_size * aspect, v->ortho_size, v->znear, v->zfar);
	else
		m3d_perspective(&v->proj, v->fov, aspect, v->znear, v->zfar);
	view_finish(v);
}

void m3d_view_set(struct m3d_view *v, const struct matrix4 *view, const struct matrix4 *proj)
{
	memset(v, 0, sizeof(*v));
	v->view = *view;
	v->proj = *proj;
	v->ortho = fabsf(proj->t.w - 1.0f) < 1e-6f && fabsf(proj->z.w) < 1e-6f;
	/* recover near/far from the projection (D3D, right-handed) */
	if (v->ortho) {
		float a = proj->z.z, b = proj->t.z; /* z' = a z + b */
		v->znear = (a != 0.0f) ? b / a : 0.05f;  /* z'=0 at z=-zn  => zn = b/a */
		v->zfar = (a != 0.0f) ? (b - 1.0f) / a : 500.0f;
		v->ortho_size = proj->y.y != 0.0f ? 1.0f / proj->y.y : 5.0f;
	} else {
		float a = proj->z.z, b = proj->t.z;
		v->znear = (a != 0.0f) ? b / a : 0.05f;
		v->zfar = (a + 1.0f != 0.0f) ? b / (a + 1.0f) : 500.0f;
		v->fov = proj->y.y != 0.0f ? M3D_RAD2DEG(2.0f * atanf(1.0f / proj->y.y)) : 50.0f;
	}
	if (v->znear < 0.0f)
		v->znear = -v->znear;
	if (v->zfar < 0.0f)
		v->zfar = -v->zfar;
	view_finish(v);
}

void m3d_view_look_at(struct m3d_view *v, const struct vec3 *eye, const struct vec3 *target, float fov_deg,
		      float aspect, float znear, float zfar)
{
	struct vec3 f, r, u, up;
	vec3_sub(&f, target, eye);
	if (vec3_len(&f) < 1e-6f)
		vec3_set(&f, 0, 0, -1);
	vec3_norm(&f, &f);
	vec3_set(&up, 0, 1, 0);
	if (fabsf(vec3_dot(&f, &up)) > 0.999f)
		vec3_set(&up, 0, 0, -1);
	vec3_cross(&r, &f, &up);
	vec3_norm(&r, &r);
	vec3_cross(&u, &r, &f);
	struct matrix4 w;
	vec4_set(&w.x, r.x, r.y, r.z, 0);
	vec4_set(&w.y, u.x, u.y, u.z, 0);
	vec4_set(&w.z, -f.x, -f.y, -f.z, 0);
	vec4_set(&w.t, eye->x, eye->y, eye->z, 1);
	struct m3d_camera_data cam = {M3D_PROJ_PERSPECTIVE, fov_deg, 5.0f, znear, zfar};
	m3d_view_from_matrix(v, &w, &cam, aspect);
}

bool m3d_scene_camera_view(m3d_scene *s, m3d_id cam, float aspect, struct m3d_view *v)
{
	if (!cam)
		cam = s->active_camera;
	struct m3d_node *n = m3d_scene_get_node(s, cam);
	if (n && n->kind == M3D_NODE_CAMERA) {
		struct matrix4 w;
		m3d_scene_world_matrix(s, cam, &w);
		m3d_view_from_matrix(v, &w, &n->camera, aspect);
		return true;
	}
	struct vec3 eye, target;
	vec3_set(&eye, 4.0f, 3.0f, 6.0f);
	vec3_set(&target, 0, 0.5f, 0);
	m3d_view_look_at(v, &eye, &target, 50.0f, aspect, 0.05f, 500.0f);
	return false;
}

void m3d_view_ray(const struct m3d_view *v, uint32_t w, uint32_t h, float x, float y, struct vec3 *origin,
		  struct vec3 *dir)
{
	float nx = w ? (x / (float)w) * 2.0f - 1.0f : 0.0f;
	float ny = h ? 1.0f - (y / (float)h) * 2.0f : 0.0f;
	/* camera space */
	struct vec3 o, d;
	if (v->ortho) {
		vec3_set(&o, nx / v->proj.x.x, ny / v->proj.y.y, 0.0f);
		vec3_set(&d, 0, 0, -1);
	} else {
		vec3_set(&o, 0, 0, 0);
		vec3_set(&d, nx / v->proj.x.x, ny / v->proj.y.y, -1.0f);
	}
	m3d_xform_point(origin, &o, &v->inv_view);
	m3d_xform_dir(dir, &d, &v->inv_view);
	vec3_norm(dir, dir);
}

bool m3d_view_project(const struct m3d_view *v, uint32_t w, uint32_t h, const struct vec3 *p, float *x, float *y)
{
	struct vec4 c;
	m3d_xform4(&c, p, &v->view_proj);
	if (c.w <= 1e-6f)
		return false;
	*x = (c.x / c.w * 0.5f + 0.5f) * (float)w;
	*y = (0.5f - c.y / c.w * 0.5f) * (float)h;
	return true;
}
