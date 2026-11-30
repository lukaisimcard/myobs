/* small math helpers shared by the engine (row-vector convention, see scene.h) */
#pragma once

#include <math.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <graphics/quat.h>
#include <graphics/matrix4.h>

#define M3D_PI 3.14159265358979f
#define M3D_DEG2RAD(d) ((d) * (M3D_PI / 180.0f))
#define M3D_RAD2DEG(r) ((r) * (180.0f / M3D_PI))

static inline float m3d_clampf(float v, float a, float b)
{
	return v < a ? a : (v > b ? b : v);
}

/* Hamilton product a*b (apply b first, then a) */
static inline void m3d_qmul(struct quat *dst, const struct quat *a, const struct quat *b)
{
	struct quat r;
	r.w = a->w * b->w - a->x * b->x - a->y * b->y - a->z * b->z;
	r.x = a->w * b->x + a->x * b->w + a->y * b->z - a->z * b->y;
	r.y = a->w * b->y - a->x * b->z + a->y * b->w + a->z * b->x;
	r.z = a->w * b->z + a->x * b->y - a->y * b->x + a->z * b->w;
	*dst = r;
}

/* libobs quat_set uses _mm_set_ps(x, y, z, w), which stores the lanes reversed: never use it */
static inline void m3d_quat_set(struct quat *q, float x, float y, float z, float w)
{
	q->x = x;
	q->y = y;
	q->z = z;
	q->w = w;
}

static inline void m3d_qaxis(struct quat *q, float ax, float ay, float az, float rad)
{
	float s = sinf(rad * 0.5f);
	m3d_quat_set(q, ax * s, ay * s, az * s, cosf(rad * 0.5f));
}

/* rotate v by q */
static inline void m3d_qrot(struct vec3 *dst, const struct quat *q, const struct vec3 *v)
{
	/* t = 2 cross(q.xyz, v); v' = v + w t + cross(q.xyz, t) */
	float tx = 2.0f * (q->y * v->z - q->z * v->y);
	float ty = 2.0f * (q->z * v->x - q->x * v->z);
	float tz = 2.0f * (q->x * v->y - q->y * v->x);
	float x = v->x + q->w * tx + (q->y * tz - q->z * ty);
	float y = v->y + q->w * ty + (q->z * tx - q->x * tz);
	float z = v->z + q->w * tz + (q->x * ty - q->y * tx);
	vec3_set(dst, x, y, z);
}

/* p * M (point, w = 1) */
static inline void m3d_xform_point(struct vec3 *dst, const struct vec3 *p, const struct matrix4 *m)
{
	float x = p->x * m->x.x + p->y * m->y.x + p->z * m->z.x + m->t.x;
	float y = p->x * m->x.y + p->y * m->y.y + p->z * m->z.y + m->t.y;
	float z = p->x * m->x.z + p->y * m->y.z + p->z * m->z.z + m->t.z;
	vec3_set(dst, x, y, z);
}

static inline void m3d_xform_pointf(struct vec3 *dst, const float *p, const struct matrix4 *m)
{
	float x = p[0] * m->x.x + p[1] * m->y.x + p[2] * m->z.x + m->t.x;
	float y = p[0] * m->x.y + p[1] * m->y.y + p[2] * m->z.y + m->t.y;
	float z = p[0] * m->x.z + p[1] * m->y.z + p[2] * m->z.z + m->t.z;
	vec3_set(dst, x, y, z);
}

static inline void m3d_xform_dir(struct vec3 *dst, const struct vec3 *p, const struct matrix4 *m)
{
	float x = p->x * m->x.x + p->y * m->y.x + p->z * m->z.x;
	float y = p->x * m->x.y + p->y * m->y.y + p->z * m->z.y;
	float z = p->x * m->x.z + p->y * m->y.z + p->z * m->z.z;
	vec3_set(dst, x, y, z);
}

/* p * M with w, returns clip vec4 */
static inline void m3d_xform4(struct vec4 *dst, const struct vec3 *p, const struct matrix4 *m)
{
	vec4_set(dst, p->x * m->x.x + p->y * m->y.x + p->z * m->z.x + m->t.x,
		 p->x * m->x.y + p->y * m->y.y + p->z * m->z.y + m->t.y,
		 p->x * m->x.z + p->y * m->y.z + p->z * m->z.z + m->t.z,
		 p->x * m->x.w + p->y * m->y.w + p->z * m->z.w + m->t.w);
}

/* TRS matrix: rows = rotated scaled axes, t = pos */
static inline void m3d_trs(struct matrix4 *m, const struct vec3 *pos, const struct quat *rot, const struct vec3 *scale)
{
	matrix4_from_quat(m, rot);
	vec4_mulf(&m->x, &m->x, scale->x);
	vec4_mulf(&m->y, &m->y, scale->y);
	vec4_mulf(&m->z, &m->z, scale->z);
	m->x.w = m->y.w = m->z.w = 0.0f;
	vec4_set(&m->t, pos->x, pos->y, pos->z, 1.0f);
}

/* view matrix (world -> camera) from a camera world matrix with orthonormal axes */
static inline void m3d_view_from_world(struct matrix4 *view, const struct matrix4 *w)
{
	matrix4_inv(view, w);
}

/* D3D style perspective, right-handed (camera looks down -Z), depth 0..1 */
static inline void m3d_perspective(struct matrix4 *m, float fov_deg, float aspect, float zn, float zf)
{
	float f = 1.0f / tanf(M3D_DEG2RAD(fov_deg) * 0.5f);
	memset(m, 0, sizeof(*m));
	m->x.x = f / aspect;
	m->y.y = f;
	m->z.z = zf / (zn - zf);
	m->z.w = -1.0f;
	m->t.z = zn * zf / (zn - zf);
}

static inline void m3d_ortho(struct matrix4 *m, float half_w, float half_h, float zn, float zf)
{
	memset(m, 0, sizeof(*m));
	m->x.x = 1.0f / half_w;
	m->y.y = 1.0f / half_h;
	m->z.z = 1.0f / (zn - zf);
	m->t.z = zn / (zn - zf);
	m->t.w = 1.0f;
}

static inline float m3d_vlen3(const struct vec4 *r)
{
	return sqrtf(r->x * r->x + r->y * r->y + r->z * r->z);
}

/* ray vs aabb (slab). returns entry distance (>= 0) or -1 */
static inline float m3d_ray_aabb(const struct vec3 *o, const struct vec3 *d, const struct vec3 *mn, const struct vec3 *mx)
{
	float tmin = 0.0f, tmax = 1e30f;
	const float *op = o->ptr, *dp = d->ptr, *a = mn->ptr, *b = mx->ptr;
	for (int i = 0; i < 3; i++) {
		if (fabsf(dp[i]) < 1e-12f) {
			if (op[i] < a[i] || op[i] > b[i])
				return -1.0f;
		} else {
			float inv = 1.0f / dp[i];
			float t1 = (a[i] - op[i]) * inv, t2 = (b[i] - op[i]) * inv;
			if (t1 > t2) {
				float t = t1;
				t1 = t2;
				t2 = t;
			}
			if (t1 > tmin)
				tmin = t1;
			if (t2 < tmax)
				tmax = t2;
			if (tmin > tmax)
				return -1.0f;
		}
	}
	return tmin;
}

/* Moller-Trumbore, two-sided. returns t or -1 */
static inline float m3d_ray_tri(const struct vec3 *o, const struct vec3 *d, const struct vec3 *a, const struct vec3 *b,
				const struct vec3 *c)
{
	struct vec3 e1, e2, p, t, q;
	vec3_sub(&e1, b, a);
	vec3_sub(&e2, c, a);
	vec3_cross(&p, d, &e2);
	float det = vec3_dot(&e1, &p);
	if (fabsf(det) < 1e-12f)
		return -1.0f;
	float inv = 1.0f / det;
	vec3_sub(&t, o, a);
	float u = vec3_dot(&t, &p) * inv;
	if (u < 0.0f || u > 1.0f)
		return -1.0f;
	vec3_cross(&q, &t, &e1);
	float v = vec3_dot(d, &q) * inv;
	if (v < 0.0f || u + v > 1.0f)
		return -1.0f;
	float tt = vec3_dot(&e2, &q) * inv;
	return tt >= 0.0f ? tt : -1.0f;
}

/* transforms an aabb by m, returns the world aabb */
static inline void m3d_aabb_xform(struct vec3 *omn, struct vec3 *omx, const float *mn, const float *mx,
				  const struct matrix4 *m)
{
	vec3_set(omn, 1e30f, 1e30f, 1e30f);
	vec3_set(omx, -1e30f, -1e30f, -1e30f);
	for (int i = 0; i < 8; i++) {
		float p[3] = {(i & 1) ? mx[0] : mn[0], (i & 2) ? mx[1] : mn[1], (i & 4) ? mx[2] : mn[2]};
		struct vec3 w;
		m3d_xform_pointf(&w, p, m);
		vec3_min(omn, omn, &w);
		vec3_max(omx, omx, &w);
	}
}
