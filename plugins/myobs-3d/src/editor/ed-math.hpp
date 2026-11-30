/* myobs 3D Studio: small vector/matrix helpers for the editor (column vectors, right handed, Y up). */
#pragma once

#include <cmath>
#include <algorithm>

namespace ed {

constexpr float kPi = 3.14159265358979f;
inline float rad(float d) { return d * kPi / 180.0f; }
inline float deg(float r) { return r * 180.0f / kPi; }

struct V3 {
	float x = 0, y = 0, z = 0;
	V3() = default;
	V3(float a, float b, float c) : x(a), y(b), z(c) {}
	V3 operator+(const V3 &o) const { return {x + o.x, y + o.y, z + o.z}; }
	V3 operator-(const V3 &o) const { return {x - o.x, y - o.y, z - o.z}; }
	V3 operator-() const { return {-x, -y, -z}; }
	V3 operator*(float s) const { return {x * s, y * s, z * s}; }
	V3 operator/(float s) const { return {x / s, y / s, z / s}; }
	V3 &operator+=(const V3 &o) { x += o.x; y += o.y; z += o.z; return *this; }
	V3 &operator-=(const V3 &o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
	float &operator[](int i) { return i == 0 ? x : (i == 1 ? y : z); }
	float operator[](int i) const { return i == 0 ? x : (i == 1 ? y : z); }
};
inline V3 mul(const V3 &a, const V3 &b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline float dot(const V3 &a, const V3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(const V3 &a, const V3 &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float len(const V3 &a) { return std::sqrt(dot(a, a)); }
inline V3 norm(const V3 &a)
{
	float l = len(a);
	return l > 1e-12f ? a / l : V3(0, 0, 0);
}
inline V3 axisv(int i) { return i == 0 ? V3(1, 0, 0) : (i == 1 ? V3(0, 1, 0) : V3(0, 0, 1)); }

struct V4 {
	float x = 0, y = 0, z = 0, w = 0;
};

struct Quat {
	float x = 0, y = 0, z = 0, w = 1;
	static Quat axisAngle(const V3 &axis, float r)
	{
		V3 a = norm(axis);
		float s = std::sin(r * 0.5f);
		return {a.x * s, a.y * s, a.z * s, std::cos(r * 0.5f)};
	}
	Quat operator*(const Quat &b) const
	{
		return {w * b.x + x * b.w + y * b.z - z * b.y, w * b.y - x * b.z + y * b.w + z * b.x,
			w * b.z + x * b.y - y * b.x + z * b.w, w * b.w - x * b.x - y * b.y - z * b.z};
	}
	Quat conj() const { return {-x, -y, -z, w}; }
	V3 rotate(const V3 &v) const
	{
		V3 u(x, y, z);
		V3 t = cross(u, v) * 2.0f;
		return v + t * w + cross(u, t);
	}
	Quat normalized() const
	{
		float l = std::sqrt(x * x + y * y + z * z + w * w);
		return l > 0 ? Quat{x / l, y / l, z / l, w / l} : Quat{};
	}
};

/* Euler XYZ in degrees, applied X then Y then Z (R = Rz * Ry * Rx). */
inline Quat quatFromEuler(const V3 &e)
{
	return Quat::axisAngle({0, 0, 1}, rad(e.z)) * Quat::axisAngle({0, 1, 0}, rad(e.y)) *
	       Quat::axisAngle({1, 0, 0}, rad(e.x));
}
inline V3 eulerFromQuat(const Quat &q0)
{
	Quat q = q0.normalized();
	/* rotation matrix elements for R = Rz Ry Rx */
	float r00 = 1 - 2 * (q.y * q.y + q.z * q.z);
	float r10 = 2 * (q.x * q.y + q.w * q.z);
	float r20 = 2 * (q.x * q.z - q.w * q.y);
	float r21 = 2 * (q.y * q.z + q.w * q.x);
	float r22 = 1 - 2 * (q.x * q.x + q.y * q.y);
	float r01 = 2 * (q.x * q.y - q.w * q.z);
	float r11 = 1 - 2 * (q.x * q.x + q.z * q.z);
	float sy = std::clamp(-r20, -1.0f, 1.0f);
	V3 e;
	e.y = std::asin(sy);
	if (std::fabs(sy) < 0.9999f) {
		e.x = std::atan2(r21, r22);
		e.z = std::atan2(r10, r00);
	} else {
		e.x = 0;
		e.z = std::atan2(-r01, r11);
	}
	return {deg(e.x), deg(e.y), deg(e.z)};
}

/* column-major 4x4 (m[col][row]) */
struct M4 {
	float m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
	M4 operator*(const M4 &b) const
	{
		M4 r;
		for (int c = 0; c < 4; c++)
			for (int rr = 0; rr < 4; rr++) {
				float s = 0;
				for (int k = 0; k < 4; k++)
					s += m[k][rr] * b.m[c][k];
				r.m[c][rr] = s;
			}
		return r;
	}
	V4 apply(const V4 &v) const
	{
		return {m[0][0] * v.x + m[1][0] * v.y + m[2][0] * v.z + m[3][0] * v.w,
			m[0][1] * v.x + m[1][1] * v.y + m[2][1] * v.z + m[3][1] * v.w,
			m[0][2] * v.x + m[1][2] * v.y + m[2][2] * v.z + m[3][2] * v.w,
			m[0][3] * v.x + m[1][3] * v.y + m[2][3] * v.z + m[3][3] * v.w};
	}
	V3 point(const V3 &p) const
	{
		V4 r = apply({p.x, p.y, p.z, 1});
		return {r.x, r.y, r.z};
	}
	V3 dir(const V3 &p) const
	{
		V4 r = apply({p.x, p.y, p.z, 0});
		return {r.x, r.y, r.z};
	}
	V3 col(int c) const { return {m[c][0], m[c][1], m[c][2]}; }
};

inline M4 trs(const V3 &t, const Quat &q, const V3 &s)
{
	M4 r;
	V3 cx = q.rotate({1, 0, 0}) * s.x, cy = q.rotate({0, 1, 0}) * s.y, cz = q.rotate({0, 0, 1}) * s.z;
	r.m[0][0] = cx.x; r.m[0][1] = cx.y; r.m[0][2] = cx.z;
	r.m[1][0] = cy.x; r.m[1][1] = cy.y; r.m[1][2] = cy.z;
	r.m[2][0] = cz.x; r.m[2][1] = cz.y; r.m[2][2] = cz.z;
	r.m[3][0] = t.x; r.m[3][1] = t.y; r.m[3][2] = t.z;
	return r;
}

/* general inverse (from MESA gluInvertMatrix) */
inline M4 inverse(const M4 &a)
{
	const float *m = &a.m[0][0];
	float inv[16];
	inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
	inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
	inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
	inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
	inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
	inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
	inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
	inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
	inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
	inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
	inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
	inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
	inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
	inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
	inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
	inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
	float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	M4 r;
	if (std::fabs(det) < 1e-20f)
		return r;
	det = 1.0f / det;
	float *o = &r.m[0][0];
	for (int i = 0; i < 16; i++)
		o[i] = inv[i] * det;
	return r;
}

inline M4 lookAt(const V3 &eye, const V3 &fwd, const V3 &up0)
{
	V3 f = norm(fwd);
	V3 s = norm(cross(f, up0));
	V3 u = cross(s, f);
	M4 r;
	r.m[0][0] = s.x; r.m[1][0] = s.y; r.m[2][0] = s.z;
	r.m[0][1] = u.x; r.m[1][1] = u.y; r.m[2][1] = u.z;
	r.m[0][2] = -f.x; r.m[1][2] = -f.y; r.m[2][2] = -f.z;
	r.m[3][0] = -dot(s, eye);
	r.m[3][1] = -dot(u, eye);
	r.m[3][2] = dot(f, eye);
	return r;
}

/* clip z in [0,1] like D3D */
inline M4 perspective(float fovy_deg, float aspect, float zn, float zf)
{
	float f = 1.0f / std::tan(rad(fovy_deg) * 0.5f);
	M4 r;
	r.m[0][0] = f / aspect;
	r.m[1][1] = f;
	r.m[2][2] = zf / (zn - zf);
	r.m[2][3] = -1;
	r.m[3][2] = zn * zf / (zn - zf);
	r.m[3][3] = 0;
	return r;
}
inline M4 ortho(float halfh, float aspect, float zn, float zf)
{
	M4 r;
	r.m[0][0] = 1.0f / (halfh * aspect);
	r.m[1][1] = 1.0f / halfh;
	r.m[2][2] = 1.0f / (zn - zf);
	r.m[3][2] = zn / (zn - zf);
	return r;
}

/* rotation of a TRS matrix without shear */
inline Quat quatFromMatrix(const M4 &m)
{
	V3 c0 = norm(m.col(0)), c1 = norm(m.col(1)), c2 = norm(m.col(2));
	float r00 = c0.x, r11 = c1.y, r22 = c2.z;
	float tr = r00 + r11 + r22;
	Quat q;
	if (tr > 0) {
		float s = std::sqrt(tr + 1.0f) * 2;
		q.w = 0.25f * s;
		q.x = (c1.z - c2.y) / s;
		q.y = (c2.x - c0.z) / s;
		q.z = (c0.y - c1.x) / s;
	} else if (r00 > r11 && r00 > r22) {
		float s = std::sqrt(1.0f + r00 - r11 - r22) * 2;
		q.w = (c1.z - c2.y) / s;
		q.x = 0.25f * s;
		q.y = (c1.x + c0.y) / s;
		q.z = (c2.x + c0.z) / s;
	} else if (r11 > r22) {
		float s = std::sqrt(1.0f + r11 - r00 - r22) * 2;
		q.w = (c2.x - c0.z) / s;
		q.x = (c1.x + c0.y) / s;
		q.y = 0.25f * s;
		q.z = (c2.y + c1.z) / s;
	} else {
		float s = std::sqrt(1.0f + r22 - r00 - r11) * 2;
		q.w = (c0.y - c1.x) / s;
		q.x = (c2.x + c0.z) / s;
		q.y = (c2.y + c1.z) / s;
		q.z = 0.25f * s;
	}
	return q.normalized();
}

struct Ray {
	V3 o, d;
};

/* closest parameter t along ray a to line b (b.o + s*b.d) */
inline float rayLineParam(const Ray &line, const Ray &ray)
{
	V3 w0 = line.o - ray.o;
	float a = dot(line.d, line.d), b = dot(line.d, ray.d), c = dot(ray.d, ray.d);
	float d = dot(line.d, w0), e = dot(ray.d, w0);
	float den = a * c - b * b;
	if (std::fabs(den) < 1e-9f)
		return 0;
	return (b * e - c * d) / den;
}
inline bool rayPlane(const Ray &r, const V3 &p, const V3 &n, V3 &hit)
{
	float den = dot(n, r.d);
	if (std::fabs(den) < 1e-9f)
		return false;
	float t = dot(p - r.o, n) / den;
	hit = r.o + r.d * t;
	return true;
}

} // namespace ed
