/* built-in primitive meshes (Y up, CCW front faces seen from outside, uv (0,0) top-left) */
#include "asset.h"
#include "scene/scene.h"
#include "scene/m3d-math.h"
#include <util/bmem.h>

struct builder {
	struct m3d_vertex *v;
	uint32_t nv, cap_v;
	uint32_t *i;
	uint32_t ni, cap_i;
};

static uint32_t b_vert(struct builder *b, float px, float py, float pz, float nx, float ny, float nz, float u, float v)
{
	if (b->nv == b->cap_v) {
		b->cap_v = b->cap_v ? b->cap_v * 2 : 64;
		b->v = brealloc(b->v, sizeof(*b->v) * b->cap_v);
	}
	struct m3d_vertex *o = &b->v[b->nv];
	memset(o, 0, sizeof(*o));
	o->pos[0] = px, o->pos[1] = py, o->pos[2] = pz;
	o->normal[0] = nx, o->normal[1] = ny, o->normal[2] = nz;
	o->uv[0] = u, o->uv[1] = v;
	return b->nv++;
}

static void b_tri(struct builder *b, uint32_t a, uint32_t c, uint32_t d)
{
	if (b->ni + 3 > b->cap_i) {
		b->cap_i = b->cap_i ? b->cap_i * 2 : 192;
		b->i = brealloc(b->i, sizeof(uint32_t) * b->cap_i);
	}
	b->i[b->ni++] = a;
	b->i[b->ni++] = c;
	b->i[b->ni++] = d;
}

/* quad a b c d counter-clockwise seen from the front */
static void b_quad(struct builder *b, uint32_t a, uint32_t c, uint32_t d, uint32_t e)
{
	b_tri(b, a, c, d);
	b_tri(b, a, d, e);
}

static void build_cube(struct builder *b)
{
	/* face: normal, right axis (u), up axis (v down = -up) */
	static const float faces[6][9] = {
		{0, 0, 1, 1, 0, 0, 0, 1, 0},   /* +Z */
		{0, 0, -1, -1, 0, 0, 0, 1, 0}, /* -Z */
		{1, 0, 0, 0, 0, -1, 0, 1, 0},  /* +X */
		{-1, 0, 0, 0, 0, 1, 0, 1, 0},  /* -X */
		{0, 1, 0, 1, 0, 0, 0, 0, -1},  /* +Y */
		{0, -1, 0, 1, 0, 0, 0, 0, 1},  /* -Y */
	};
	for (int f = 0; f < 6; f++) {
		const float *n = faces[f], *r = faces[f] + 3, *u = faces[f] + 6;
		uint32_t idx[4];
		static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
		for (int k = 0; k < 4; k++) {
			float cu = corners[k][0], cv = corners[k][1];
			float p[3];
			for (int j = 0; j < 3; j++)
				p[j] = 0.5f * (n[j] + r[j] * cu + u[j] * cv);
			idx[k] = b_vert(b, p[0], p[1], p[2], n[0], n[1], n[2], (cu + 1) * 0.5f, 1.0f - (cv + 1) * 0.5f);
		}
		b_quad(b, idx[0], idx[1], idx[2], idx[3]);
	}
}

static void build_plane(struct builder *b)
{
	uint32_t a = b_vert(b, -0.5f, 0, 0.5f, 0, 1, 0, 0, 1);
	uint32_t c = b_vert(b, 0.5f, 0, 0.5f, 0, 1, 0, 1, 1);
	uint32_t d = b_vert(b, 0.5f, 0, -0.5f, 0, 1, 0, 1, 0);
	uint32_t e = b_vert(b, -0.5f, 0, -0.5f, 0, 1, 0, 0, 0);
	b_quad(b, a, c, d, e);
}

static void build_sphere(struct builder *b, int seg)
{
	int rings = seg / 2 < 3 ? 3 : seg / 2;
	uint32_t base = b->nv;
	for (int r = 0; r <= rings; r++) {
		float v = (float)r / rings;
		float th = v * M3D_PI;
		float y = cosf(th), s = sinf(th);
		for (int k = 0; k <= seg; k++) {
			float u = (float)k / seg;
			float ph = u * 2.0f * M3D_PI;
			float x = s * sinf(ph), z = s * cosf(ph);
			b_vert(b, x * 0.5f, y * 0.5f, z * 0.5f, x, y, z, u, v);
		}
	}
	for (int r = 0; r < rings; r++)
		for (int k = 0; k < seg; k++) {
			uint32_t a = base + r * (seg + 1) + k, c = a + seg + 1;
			/* a (top-left), c (below) ... CCW from outside */
			b_quad(b, a, c, c + 1, a + 1);
		}
}

static void build_disc(struct builder *b, int seg, float y, bool up)
{
	float ny = up ? 1.0f : -1.0f;
	uint32_t c = b_vert(b, 0, y, 0, 0, ny, 0, 0.5f, 0.5f);
	uint32_t first = b->nv;
	for (int k = 0; k <= seg; k++) {
		float ph = (float)k / seg * 2.0f * M3D_PI;
		float x = sinf(ph), z = cosf(ph);
		b_vert(b, x * 0.5f, y, z * 0.5f, 0, ny, 0, 0.5f + x * 0.5f, 0.5f - z * 0.5f * ny);
	}
	for (int k = 0; k < seg; k++) {
		if (up)
			b_tri(b, c, first + k, first + k + 1);
		else
			b_tri(b, c, first + k + 1, first + k);
	}
}

static void build_cylinder(struct builder *b, int seg, bool cone)
{
	uint32_t base = b->nv;
	float slope = cone ? 0.5f : 0.0f; /* radius change per height: normal tilt */
	for (int k = 0; k <= seg; k++) {
		float u = (float)k / seg;
		float ph = u * 2.0f * M3D_PI;
		float x = sinf(ph), z = cosf(ph);
		float nl = sqrtf(1.0f + slope * slope);
		float nx = x / nl, ny = slope / nl, nz = z / nl;
		float rt = cone ? 0.0f : 0.5f;
		b_vert(b, x * rt, 0.5f, z * rt, nx, ny, nz, u, 0);
		b_vert(b, x * 0.5f, -0.5f, z * 0.5f, nx, ny, nz, u, 1);
	}
	for (int k = 0; k < seg; k++) {
		uint32_t t0 = base + k * 2, b0 = t0 + 1, t1 = t0 + 2, b1 = t0 + 3;
		if (cone)
			b_tri(b, t0, b0, b1);
		else
			b_quad(b, t0, b0, b1, t1);
	}
	if (!cone)
		build_disc(b, seg, 0.5f, true);
	build_disc(b, seg, -0.5f, false);
}

static void build_torus(struct builder *b, int seg)
{
	int tube = seg / 2 < 6 ? 6 : seg / 2;
	float R = 0.375f, r = 0.125f;
	uint32_t base = b->nv;
	for (int i = 0; i <= seg; i++) {
		float u = (float)i / seg, ph = u * 2.0f * M3D_PI;
		float cx = sinf(ph), cz = cosf(ph);
		for (int j = 0; j <= tube; j++) {
			float v = (float)j / tube, th = v * 2.0f * M3D_PI;
			float nx = cx * cosf(th), ny = sinf(th), nz = cz * cosf(th);
			b_vert(b, cx * R + nx * r, ny * r, cz * R + nz * r, nx, ny, nz, u, v);
		}
	}
	for (int i = 0; i < seg; i++)
		for (int j = 0; j < tube; j++) {
			uint32_t a = base + i * (tube + 1) + j, c = a + tube + 1;
			b_quad(b, a, c, c + 1, a + 1);
		}
}

m3d_asset *m3d_asset_create_primitive(int prim, int segments)
{
	int seg = segments < 3 ? 32 : (segments > 256 ? 256 : segments);
	struct builder b = {0};
	switch (prim) {
	case M3D_PRIM_SPHERE:
		build_sphere(&b, seg);
		break;
	case M3D_PRIM_PLANE:
		build_plane(&b);
		break;
	case M3D_PRIM_CYLINDER:
		build_cylinder(&b, seg, false);
		break;
	case M3D_PRIM_CONE:
		build_cylinder(&b, seg, true);
		break;
	case M3D_PRIM_TORUS:
		build_torus(&b, seg);
		break;
	default:
		build_cube(&b);
		break;
	}
	m3d_asset *a = m3d_asset_create();
	a->num_meshes = 1;
	a->meshes = bzalloc(sizeof(struct m3d_mesh));
	struct m3d_mesh *m = &a->meshes[0];
	m->name = bstrdup(m3d_primitive_name(prim));
	m->verts = b.v;
	m->num_verts = b.nv;
	m->indices = b.i;
	m->num_indices = b.ni;
	m->num_subs = 1;
	m->subs = bzalloc(sizeof(struct m3d_submesh));
	m->subs[0].num_indices = b.ni;
	m->subs[0].material = -1;
	m3d_asset_compute_tangents(m);
	return a;
}
