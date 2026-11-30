/* myobs-3d import: Wavefront OBJ + MTL (own parser, fast enough for multi-million triangle files) */
#include "import-internal.h"

#include <util/platform.h>
#include <util/darray.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include <ctype.h>

/* ------------------------------------------------------------------ */
/* parsing primitives                                                  */

static inline const char *skip_ws(const char *p, const char *end)
{
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\r'))
		p++;
	return p;
}

static inline bool is_eol(const char *p, const char *end)
{
	return p >= end || *p == '\n' || *p == '#';
}

static const double pow10_tab[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10,
				   1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

/* fast float parser, returns false if no number */
static bool parse_float(const char **pp, const char *end, float *out)
{
	const char *p = skip_ws(*pp, end);
	bool neg = false;
	if (p < end && (*p == '-' || *p == '+')) {
		neg = *p == '-';
		p++;
	}
	double v = 0;
	int digits = 0;
	while (p < end && *p >= '0' && *p <= '9') {
		v = v * 10 + (*p - '0');
		p++;
		digits++;
	}
	if (p < end && *p == '.') {
		p++;
		double f = 0;
		int nf = 0;
		while (p < end && *p >= '0' && *p <= '9') {
			if (nf < 18) {
				f = f * 10 + (*p - '0');
				nf++;
			}
			p++;
			digits++;
		}
		v += f / pow10_tab[nf];
	}
	if (!digits) {
		/* nan / inf / garbage */
		if (p + 2 < end && (tolower((unsigned char)p[0]) == 'n' || tolower((unsigned char)p[0]) == 'i')) {
			while (p < end && !isspace((unsigned char)*p))
				p++;
			*pp = p;
			*out = 0;
			return true;
		}
		return false;
	}
	if (p < end && (*p == 'e' || *p == 'E')) {
		const char *q = p + 1;
		bool eneg = false;
		if (q < end && (*q == '-' || *q == '+')) {
			eneg = *q == '-';
			q++;
		}
		int e = 0;
		bool any = false;
		while (q < end && *q >= '0' && *q <= '9') {
			if (e < 400)
				e = e * 10 + (*q - '0');
			q++;
			any = true;
		}
		if (any) {
			p = q;
			while (e > 22) {
				v = eneg ? v / 1e22 : v * 1e22;
				e -= 22;
			}
			v = eneg ? v / pow10_tab[e] : v * pow10_tab[e];
		}
	}
	*pp = p;
	*out = (float)(neg ? -v : v);
	return true;
}

static bool parse_int(const char **pp, const char *end, long long *out)
{
	const char *p = *pp;
	bool neg = false;
	if (p < end && (*p == '-' || *p == '+')) {
		neg = *p == '-';
		p++;
	}
	if (p >= end || *p < '0' || *p > '9')
		return false;
	long long v = 0;
	while (p < end && *p >= '0' && *p <= '9') {
		v = v * 10 + (*p - '0');
		p++;
	}
	*pp = p;
	*out = neg ? -v : v;
	return true;
}

/* rest of line, trimmed (for names / file names with spaces) */
static char *rest_of_line(const char *p, const char *end)
{
	p = skip_ws(p, end);
	const char *e = p;
	while (e < end && *e != '\n')
		e++;
	while (e > p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
		e--;
	return bstrdup_n(p, (size_t)(e - p));
}

static bool keyword(const char *p, const char *end, const char *kw, const char **after)
{
	size_t n = strlen(kw);
	if ((size_t)(end - p) < n || strncmp(p, kw, n) != 0)
		return false;
	if (p + n < end && !(p[n] == ' ' || p[n] == '\t' || p[n] == '\r' || p[n] == '\n'))
		return false;
	*after = p + n;
	return true;
}

static uint8_t *read_file(const char *path, size_t *size)
{
	FILE *f = os_fopen(path, "rb");
	if (!f)
		return NULL;
	int64_t len = os_fgetsize(f);
	if (len < 0) {
		fclose(f);
		return NULL;
	}
	uint8_t *buf = bmalloc((size_t)len + 1);
	size_t got = fread(buf, 1, (size_t)len, f);
	fclose(f);
	buf[got] = 0;
	*size = got;
	return buf;
}

/* ------------------------------------------------------------------ */
/* MTL                                                                 */

struct obj_tex_opts {
	float bm;     /* bump multiplier */
	bool clamp;
	float o[2], s[2];
	bool has_os;
};

struct obj_mtl {
	char *name;
	float kd[3], ka[3], ks[3], ke[3];
	float ns, d;
	float pr, pm; /* PBR extension, -1 = unset */
	char *map_kd, *map_bump, *map_norm, *map_d, *map_ke, *map_pr, *map_pm;
	struct obj_tex_opts kd_opts, bump_opts;
	bool bump_is_normal; /* "norm" statement or map_Bump of a normal map */
	bool has_d;
};

struct obj_state {
	struct imp_ctx *ctx;
	DARRAY(struct obj_mtl) mtls;
	DARRAY(char *) image_paths; /* scene images by path */
};

static void mtl_init(struct obj_mtl *m, const char *name)
{
	memset(m, 0, sizeof(*m));
	m->name = bstrdup(name);
	m->kd[0] = m->kd[1] = m->kd[2] = 0.8f;
	m->ns = 10.0f;
	m->d = 1.0f;
	m->pr = m->pm = -1.0f;
	m->bump_opts.bm = 1.0f;
	m->kd_opts.s[0] = m->kd_opts.s[1] = 1.0f;
}

static void mtl_free(struct obj_mtl *m)
{
	bfree(m->name);
	bfree(m->map_kd);
	bfree(m->map_bump);
	bfree(m->map_norm);
	bfree(m->map_d);
	bfree(m->map_ke);
	bfree(m->map_pr);
	bfree(m->map_pm);
}

/* map_xx [-opt args]* filename */
static char *parse_map(const char *p, const char *end, struct obj_tex_opts *o)
{
	for (;;) {
		p = skip_ws(p, end);
		if (p < end && *p == '-' && p + 1 < end && isalpha((unsigned char)p[1])) {
			const char *q = p + 1;
			while (q < end && !isspace((unsigned char)*q))
				q++;
			size_t n = (size_t)(q - p);
			int nargs = 0;
			float args[3] = {0};
			if (n == 3 && !strncmp(p, "-bm", 3)) {
				nargs = 1;
			} else if ((n == 2 && (!strncmp(p, "-o", 2) || !strncmp(p, "-s", 2) || !strncmp(p, "-t", 2)))) {
				nargs = 3;
			} else if (n == 6 && !strncmp(p, "-clamp", 6)) {
				const char *a = skip_ws(q, end);
				if (o)
					o->clamp = (end - a >= 2 && !strncmp(a, "on", 2));
				while (a < end && !isspace((unsigned char)*a))
					a++;
				p = a;
				continue;
			} else if (n == 3 && (!strncmp(p, "-mm", 3))) {
				nargs = 2;
			} else if (n == 5 && !strncmp(p, "-texres", 5)) {
				nargs = 1;
			} else if (n == 3 && (!strncmp(p, "-cc", 3))) {
				const char *a = skip_ws(q, end);
				while (a < end && !isspace((unsigned char)*a))
					a++;
				p = a;
				continue;
			} else if (n == 7 && (!strncmp(p, "-blendu", 7) || !strncmp(p, "-blendv", 7))) {
				const char *a = skip_ws(q, end);
				while (a < end && !isspace((unsigned char)*a))
					a++;
				p = a;
				continue;
			} else if (n == 5 && !strncmp(p, "-imfchan", 5)) {
				const char *a = skip_ws(q, end);
				while (a < end && !isspace((unsigned char)*a))
					a++;
				p = a;
				continue;
			} else {
				nargs = 0; /* unknown, treat as flag */
			}
			p = q;
			int got = 0;
			for (int k = 0; k < nargs; k++) {
				const char *save = p;
				if (!parse_float(&p, end, &args[k])) {
					p = save;
					break;
				}
				got++;
			}
			if (o && n == 3 && !strncmp(q - 3, "-bm", 3) && got)
				o->bm = args[0];
			if (o && n == 2 && !strncmp(q - 2, "-o", 2) && got >= 2) {
				o->o[0] = args[0];
				o->o[1] = args[1];
				o->has_os = true;
			}
			if (o && n == 2 && !strncmp(q - 2, "-s", 2) && got >= 2) {
				o->s[0] = args[0];
				o->s[1] = args[1];
				o->has_os = true;
			}
			continue;
		}
		break;
	}
	char *name = rest_of_line(p, end);
	if (!*name) {
		bfree(name);
		return NULL;
	}
	return name;
}

static void parse_mtl_file(struct obj_state *st, const char *path)
{
	size_t size = 0;
	uint8_t *buf = read_file(path, &size);
	if (!buf) {
		imp_warn(st->ctx, "material library not found: %s", path);
		return;
	}
	const char *p = (const char *)buf, *end = p + size;
	struct obj_mtl *cur = NULL;
	while (p < end) {
		p = skip_ws(p, end);
		const char *a;
		float f[3];
		if (keyword(p, end, "newmtl", &a)) {
			char *name = rest_of_line(a, end);
			cur = da_push_back_new(st->mtls);
			mtl_init(cur, name);
			bfree(name);
		} else if (cur) {
#define READ3(dst)                                                    \
	do {                                                          \
		const char *q = a;                                    \
		if (parse_float(&q, end, &f[0])) {                    \
			f[1] = f[2] = f[0];                           \
			if (parse_float(&q, end, &f[1]))              \
				parse_float(&q, end, &f[2]);          \
			memcpy(dst, f, sizeof(float) * 3);            \
		}                                                     \
	} while (0)
			if (keyword(p, end, "Kd", &a))
				READ3(cur->kd);
			else if (keyword(p, end, "Ka", &a))
				READ3(cur->ka);
			else if (keyword(p, end, "Ks", &a))
				READ3(cur->ks);
			else if (keyword(p, end, "Ke", &a))
				READ3(cur->ke);
			else if (keyword(p, end, "Ns", &a))
				parse_float(&a, end, &cur->ns);
			else if (keyword(p, end, "d", &a)) {
				if (parse_float(&a, end, &cur->d))
					cur->has_d = true;
			} else if (keyword(p, end, "Tr", &a)) {
				float tr;
				if (parse_float(&a, end, &tr) && !cur->has_d)
					cur->d = 1.0f - tr;
			} else if (keyword(p, end, "Pr", &a))
				parse_float(&a, end, &cur->pr);
			else if (keyword(p, end, "Pm", &a))
				parse_float(&a, end, &cur->pm);
			else if (keyword(p, end, "map_Kd", &a)) {
				bfree(cur->map_kd);
				cur->map_kd = parse_map(a, end, &cur->kd_opts);
			} else if (keyword(p, end, "map_Bump", &a) || keyword(p, end, "map_bump", &a) ||
				   keyword(p, end, "bump", &a)) {
				bfree(cur->map_bump);
				cur->map_bump = parse_map(a, end, &cur->bump_opts);
			} else if (keyword(p, end, "norm", &a) || keyword(p, end, "map_Kn", &a)) {
				bfree(cur->map_norm);
				cur->map_norm = parse_map(a, end, &cur->bump_opts);
			} else if (keyword(p, end, "map_d", &a)) {
				bfree(cur->map_d);
				cur->map_d = parse_map(a, end, NULL);
			} else if (keyword(p, end, "map_Ke", &a)) {
				bfree(cur->map_ke);
				cur->map_ke = parse_map(a, end, NULL);
			} else if (keyword(p, end, "map_Pr", &a)) {
				bfree(cur->map_pr);
				cur->map_pr = parse_map(a, end, NULL);
			} else if (keyword(p, end, "map_Pm", &a)) {
				bfree(cur->map_pm);
				cur->map_pm = parse_map(a, end, NULL);
			}
#undef READ3
		}
		while (p < end && *p != '\n')
			p++;
		p++;
	}
	bfree(buf);
}

/* ------------------------------------------------------------------ */
/* vertex dedup hash                                                   */

struct vkey {
	int v, vt, vn, extra;
};

struct vhash {
	struct vkey *keys;
	uint32_t *vals;
	size_t cap, count;
};

static inline uint64_t vkey_hash(const struct vkey *k)
{
	uint64_t h = (uint64_t)(uint32_t)k->v * 0x9E3779B97F4A7C15ull;
	h ^= (uint64_t)(uint32_t)k->vt * 0xC2B2AE3D27D4EB4Full + (h << 6) + (h >> 2);
	h ^= (uint64_t)(uint32_t)k->vn * 0x165667B19E3779F9ull + (h << 6) + (h >> 2);
	h ^= (uint64_t)(uint32_t)k->extra * 0x27D4EB2F165667C5ull + (h << 6) + (h >> 2);
	return h ^ (h >> 31);
}

static void vhash_grow(struct vhash *h)
{
	size_t ncap = h->cap ? h->cap * 2 : 1024;
	struct vkey *nk = bmalloc(sizeof(struct vkey) * ncap);
	uint32_t *nv = bmalloc(sizeof(uint32_t) * ncap);
	memset(nv, 0xff, sizeof(uint32_t) * ncap);
	for (size_t i = 0; i < h->cap; i++) {
		if (h->vals[i] == UINT32_MAX)
			continue;
		size_t j = (size_t)vkey_hash(&h->keys[i]) & (ncap - 1);
		while (nv[j] != UINT32_MAX)
			j = (j + 1) & (ncap - 1);
		nk[j] = h->keys[i];
		nv[j] = h->vals[i];
	}
	bfree(h->keys);
	bfree(h->vals);
	h->keys = nk;
	h->vals = nv;
	h->cap = ncap;
}

/* returns existing value or inserts new_val; *inserted tells which */
static uint32_t vhash_get_or_add(struct vhash *h, const struct vkey *k, uint32_t new_val, bool *inserted)
{
	if ((h->count + 1) * 10 >= h->cap * 7)
		vhash_grow(h);
	size_t j = (size_t)vkey_hash(k) & (h->cap - 1);
	while (h->vals[j] != UINT32_MAX) {
		const struct vkey *o = &h->keys[j];
		if (o->v == k->v && o->vt == k->vt && o->vn == k->vn && o->extra == k->extra) {
			*inserted = false;
			return h->vals[j];
		}
		j = (j + 1) & (h->cap - 1);
	}
	h->keys[j] = *k;
	h->vals[j] = new_val;
	h->count++;
	*inserted = true;
	return new_val;
}

static void vhash_free(struct vhash *h)
{
	bfree(h->keys);
	bfree(h->vals);
	memset(h, 0, sizeof(*h));
}

/* ------------------------------------------------------------------ */
/* building                                                            */

struct build_prim {
	int material;
	DARRAY(struct imp_vertex) verts;
	DARRAY(uint32_t) indices;
	DARRAY(int) accum; /* per vertex smooth accumulator id, -1 = has normal */
	struct vhash hash;
};

struct build_mesh {
	char *name;
	DARRAY(struct build_prim) prims;
	int last_prim;
};

struct obj_build {
	DARRAY(float) pos, uv, nrm;
	DARRAY(struct build_mesh) meshes;
	int cur_mesh;
	int cur_mtl;
	int smooth; /* smoothing group, 0 = off */
	char *obj_name, *grp_name;
	/* smooth normal accumulators keyed by (position, group) */
	struct vhash acc_hash;
	DARRAY(float) acc; /* xyz per accumulator */
	uint64_t faces;
	bool warned_bad_index;
};

static int find_mtl(struct obj_state *st, const char *name)
{
	for (size_t i = 0; i < st->mtls.num; i++)
		if (strcmp(st->mtls.array[i].name, name) == 0)
			return (int)i;
	return IMP_NONE;
}

static void start_mesh(struct obj_build *b)
{
	struct dstr name = {0};
	if (b->obj_name && *b->obj_name)
		dstr_copy(&name, b->obj_name);
	if (b->grp_name && *b->grp_name && (!b->obj_name || strcmp(b->obj_name, b->grp_name))) {
		if (name.len)
			dstr_cat(&name, " / ");
		dstr_cat(&name, b->grp_name);
	}
	/* reuse the current one if it has no faces yet */
	if (b->cur_mesh >= 0) {
		struct build_mesh *m = &b->meshes.array[b->cur_mesh];
		bool empty = true;
		for (size_t i = 0; i < m->prims.num; i++)
			if (m->prims.array[i].indices.num)
				empty = false;
		if (empty) {
			bfree(m->name);
			m->name = name.array ? name.array : bstrdup("");
			return;
		}
	}
	struct build_mesh *m = da_push_back_new(b->meshes);
	m->name = name.array ? name.array : bstrdup("");
	m->last_prim = -1;
	b->cur_mesh = (int)b->meshes.num - 1;
}

static struct build_prim *cur_prim(struct obj_build *b)
{
	if (b->cur_mesh < 0)
		start_mesh(b);
	struct build_mesh *m = &b->meshes.array[b->cur_mesh];
	if (m->last_prim >= 0 && m->prims.array[m->last_prim].material == b->cur_mtl)
		return &m->prims.array[m->last_prim];
	for (size_t i = 0; i < m->prims.num; i++) {
		if (m->prims.array[i].material == b->cur_mtl) {
			m->last_prim = (int)i;
			return &m->prims.array[i];
		}
	}
	struct build_prim *p = da_push_back_new(m->prims);
	p->material = b->cur_mtl;
	m->last_prim = (int)m->prims.num - 1;
	return p;
}

static inline int resolve_index(long long i, size_t count)
{
	if (i > 0)
		return (i <= (long long)count) ? (int)(i - 1) : -2;
	if (i < 0)
		return ((long long)count + i >= 0) ? (int)((long long)count + i) : -2;
	return -1; /* 0 = absent */
}

#define MAX_POLY 256

struct corner {
	int v, vt, vn;
};

/* ear clipping on the polygon projected onto its dominant plane; falls back to a fan */
static size_t triangulate(const float *pos, const struct corner *c, size_t n, const float normal[3],
			  uint32_t *out_tris)
{
	if (n == 3) {
		out_tris[0] = 0;
		out_tris[1] = 1;
		out_tris[2] = 2;
		return 1;
	}
	int ax = 0;
	float anx = fabsf(normal[0]), any = fabsf(normal[1]), anz = fabsf(normal[2]);
	if (any > anx && any >= anz)
		ax = 1;
	else if (anz > anx && anz > any)
		ax = 2;
	int u = (ax + 1) % 3, w = (ax + 2) % 3;
	float sign = normal[ax] >= 0 ? 1.0f : -1.0f;
	float pts[MAX_POLY][2];
	uint32_t idx[MAX_POLY];
	for (size_t i = 0; i < n; i++) {
		pts[i][0] = pos[c[i].v * 3 + u];
		pts[i][1] = pos[c[i].v * 3 + w];
		idx[i] = (uint32_t)i;
	}
	size_t remaining = n, nt = 0, guard = 0;
	size_t i = 0;
	while (remaining > 3 && guard < n * n) {
		guard++;
		size_t i0 = (i + remaining - 1) % remaining, i1 = i % remaining, i2 = (i + 1) % remaining;
		const float *a = pts[idx[i0]], *bb = pts[idx[i1]], *cc = pts[idx[i2]];
		float cross = ((bb[0] - a[0]) * (cc[1] - a[1]) - (bb[1] - a[1]) * (cc[0] - a[0])) * sign;
		bool ear = cross > 0;
		if (ear) {
			for (size_t k = 0; k < remaining && ear; k++) {
				if (k == i0 || k == i1 || k == i2)
					continue;
				const float *p = pts[idx[k]];
				float d1 = ((bb[0] - a[0]) * (p[1] - a[1]) - (bb[1] - a[1]) * (p[0] - a[0])) * sign;
				float d2 = ((cc[0] - bb[0]) * (p[1] - bb[1]) - (cc[1] - bb[1]) * (p[0] - bb[0])) * sign;
				float d3 = ((a[0] - cc[0]) * (p[1] - cc[1]) - (a[1] - cc[1]) * (p[0] - cc[0])) * sign;
				if (d1 >= 0 && d2 >= 0 && d3 >= 0)
					ear = false;
			}
		}
		if (ear) {
			out_tris[nt * 3 + 0] = idx[i0];
			out_tris[nt * 3 + 1] = idx[i1];
			out_tris[nt * 3 + 2] = idx[i2];
			nt++;
			memmove(&idx[i1], &idx[i1 + 1], sizeof(uint32_t) * (remaining - i1 - 1));
			remaining--;
			i = i1 % remaining;
			guard = 0;
		} else {
			i++;
		}
	}
	if (remaining > 3) {
		/* degenerate / self intersecting: fan the rest */
		for (size_t k = 1; k + 1 < remaining; k++) {
			out_tris[nt * 3 + 0] = idx[0];
			out_tris[nt * 3 + 1] = idx[k];
			out_tris[nt * 3 + 2] = idx[k + 1];
			nt++;
		}
	} else if (remaining == 3) {
		out_tris[nt * 3 + 0] = idx[0];
		out_tris[nt * 3 + 1] = idx[1];
		out_tris[nt * 3 + 2] = idx[2];
		nt++;
	}
	return nt;
}

static void add_face(struct imp_ctx *ctx, struct obj_build *b, struct corner *c, size_t n)
{
	const float *P = b->pos.array;
	/* Newell normal (polygon normal, robust for non planar quads) */
	float fn[3] = {0, 0, 0};
	for (size_t i = 0; i < n; i++) {
		const float *a = P + c[i].v * 3, *bb = P + c[(i + 1) % n].v * 3;
		fn[0] += (a[1] - bb[1]) * (a[2] + bb[2]);
		fn[1] += (a[2] - bb[2]) * (a[0] + bb[0]);
		fn[2] += (a[0] - bb[0]) * (a[1] + bb[1]);
	}
	float len = sqrtf(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
	float fnu[3] = {0, 1, 0};
	if (len > 1e-30f) {
		fnu[0] = fn[0] / len;
		fnu[1] = fn[1] / len;
		fnu[2] = fn[2] / len;
	}

	struct build_prim *pr = cur_prim(b);
	uint32_t vi[MAX_POLY];
	uint64_t face_id = b->faces++;
	for (size_t i = 0; i < n; i++) {
		struct vkey k = {c[i].v, c[i].vt, c[i].vn, 0};
		if (c[i].vn < 0)
			k.extra = b->smooth ? b->smooth : (int)(-1 - (int)(face_id & 0x7fffffff));
		bool inserted;
		uint32_t idx = vhash_get_or_add(&pr->hash, &k, (uint32_t)pr->verts.num, &inserted);
		if (inserted) {
			struct imp_vertex *v = da_push_back_new(pr->verts);
			memcpy(v->pos, P + c[i].v * 3, sizeof(float) * 3);
			if (c[i].vt >= 0) {
				v->uv[0] = b->uv.array[c[i].vt * 2];
				v->uv[1] = b->uv.array[c[i].vt * 2 + 1];
				if (ctx->opt->flip_v)
					v->uv[1] = 1.0f - v->uv[1];
			}
			v->tangent[0] = 1;
			v->tangent[3] = 1;
			int acc_id = -1;
			if (c[i].vn >= 0) {
				memcpy(v->normal, b->nrm.array + c[i].vn * 3, sizeof(float) * 3);
			} else if (!b->smooth) {
				memcpy(v->normal, fnu, sizeof(fnu));
			} else {
				struct vkey ak = {c[i].v, 0, 0, b->smooth};
				bool ains;
				acc_id = (int)vhash_get_or_add(&b->acc_hash, &ak, (uint32_t)(b->acc.num / 3), &ains);
				if (ains) {
					float z[3] = {0, 0, 0};
					da_push_back_array(b->acc, z, 3);
				}
			}
			da_push_back(pr->accum, &acc_id);
		}
		vi[i] = idx;
		/* accumulate area weighted (Newell vector length = 2*area) normal once per corner */
		int aid = pr->accum.array[idx];
		if (aid >= 0) {
			float *A = b->acc.array + aid * 3;
			A[0] += fn[0];
			A[1] += fn[1];
			A[2] += fn[2];
		}
	}
	uint32_t tris[(MAX_POLY - 2) * 3];
	size_t nt = triangulate(P, c, n, fnu, tris);
	for (size_t t = 0; t < nt * 3; t++)
		da_push_back(pr->indices, &vi[tris[t]]);
}

static int texture_for(struct obj_state *st, const char *rel, bool srgb)
{
	if (!rel)
		return IMP_NONE;
	struct imp_ctx *ctx = st->ctx;
	char *path = imp_join_path(ctx->base_dir, rel);
	for (size_t i = 0; i < st->image_paths.num; i++) {
		if (astrcmpi(st->image_paths.array[i], path) == 0) {
			bfree(path);
			if (srgb)
				ctx->scene->images[i].srgb = true;
			return (int)i; /* textures are 1:1 with images */
		}
	}
	struct imp_scene *s = ctx->scene;
	size_t i = s->num_images;
	s->images = brealloc(s->images, sizeof(struct imp_image) * (i + 1));
	s->textures = brealloc(s->textures, sizeof(struct imp_texture) * (i + 1));
	memset(&s->images[i], 0, sizeof(struct imp_image));
	memset(&s->textures[i], 0, sizeof(struct imp_texture));
	s->images[i].path = path;
	s->images[i].name = bstrdup(rel);
	s->images[i].srgb = srgb;
	s->textures[i].image = (int)i;
	s->textures[i].mipmaps = true;
	s->num_images = s->num_textures = i + 1;
	char *dup = bstrdup(path);
	da_push_back(st->image_paths, &dup);
	return (int)i;
}

static void convert_materials(struct obj_state *st)
{
	struct imp_scene *s = st->ctx->scene;
	s->num_materials = st->mtls.num;
	s->materials = bzalloc(sizeof(struct imp_material) * (st->mtls.num ? st->mtls.num : 1));
	for (size_t i = 0; i < st->mtls.num; i++) {
		const struct obj_mtl *o = &st->mtls.array[i];
		struct imp_material *m = &s->materials[i];
		imp_material_init(m);
		m->name = bstrdup(o->name);
		memcpy(m->base_color, o->kd, sizeof(float) * 3);
		m->base_color[3] = o->d;
		memcpy(m->ambient, o->ka, sizeof(float) * 3);
		memcpy(m->specular, o->ks, sizeof(float) * 3);
		memcpy(m->emissive, o->ke, sizeof(float) * 3);
		m->shininess = o->ns;
		m->metallic = o->pm >= 0 ? o->pm : 0.0f;
		/* Blinn-Phong exponent -> GGX roughness (alpha = sqrt(2 / (Ns + 2))), weak speculars rougher */
		float r = sqrtf(2.0f / (fmaxf(o->ns, 0.0f) + 2.0f));
		float ks = fmaxf(o->ks[0], fmaxf(o->ks[1], o->ks[2]));
		if (ks < 0.05f)
			r = fmaxf(r, 0.9f);
		m->roughness = o->pr >= 0 ? o->pr : fminf(fmaxf(r, 0.04f), 1.0f);
		if (o->d < 0.999f)
			m->alpha_mode = IMP_ALPHA_BLEND;
		m->base_color_tex.texture = texture_for(st, o->map_kd, true);
		if (o->map_kd && o->kd_opts.has_os) {
			m->base_color_tex.has_transform = true;
			m->base_color_tex.offset[0] = o->kd_opts.o[0];
			m->base_color_tex.offset[1] = o->kd_opts.o[1];
			m->base_color_tex.uv_scale[0] = o->kd_opts.s[0];
			m->base_color_tex.uv_scale[1] = o->kd_opts.s[1];
		}
		/* map_Kd with Kd = 0 in many exporters means "use the texture": treat black Kd as white */
		if (o->map_kd && o->kd[0] == 0 && o->kd[1] == 0 && o->kd[2] == 0)
			m->base_color[0] = m->base_color[1] = m->base_color[2] = 1.0f;
		const char *nmap = o->map_norm ? o->map_norm : o->map_bump;
		m->normal_tex.texture = texture_for(st, nmap, false);
		m->normal_tex.scale = o->bump_opts.bm;
		m->emissive_tex.texture = texture_for(st, o->map_ke, true);
		if (m->emissive_tex.texture != IMP_NONE && m->emissive[0] == 0 && m->emissive[1] == 0 &&
		    m->emissive[2] == 0)
			m->emissive[0] = m->emissive[1] = m->emissive[2] = 1.0f;
		/* map_d is merged into the base color alpha after decoding (see fixup_images) */
		m->occlusion_tex.texture = IMP_NONE;
		m->metal_rough_tex.texture = IMP_NONE;
	}
}

/* After decode: height maps used as bump -> tangent-space normal maps, map_d -> base alpha. */
static void fixup_images(struct obj_state *st)
{
	struct imp_scene *s = st->ctx->scene;
	for (size_t i = 0; i < st->mtls.num; i++) {
		const struct obj_mtl *o = &st->mtls.array[i];
		struct imp_material *m = &s->materials[i];

		/* map_d: put the mask into the base color texture alpha (same size only) */
		if (o->map_d && m->base_color_tex.texture != IMP_NONE) {
			int dtex = texture_for(st, o->map_d, false);
			struct imp_image *bi = &s->images[s->textures[m->base_color_tex.texture].image];
			struct imp_image *di = &s->images[s->textures[dtex].image];
			if (bi->decoded && di->decoded && bi->width == di->width && bi->height == di->height &&
			    bi != di) {
				size_t n = (size_t)bi->width * bi->height;
				for (size_t k = 0; k < n; k++)
					bi->pixels[k * 4 + 3] = di->pixels[k * 4];
				bi->has_alpha = true;
			}
		}
		if (m->base_color_tex.texture != IMP_NONE && m->alpha_mode == IMP_ALPHA_OPAQUE) {
			struct imp_image *bi = &s->images[s->textures[m->base_color_tex.texture].image];
			if (bi->decoded && bi->has_alpha) {
				m->alpha_mode = IMP_ALPHA_MASK; /* foliage / fences */
				m->alpha_cutoff = 0.5f;
				m->double_sided = true;
			}
		}

		if (m->normal_tex.texture == IMP_NONE || o->map_norm)
			continue;
		struct imp_image *ni = &s->images[s->textures[m->normal_tex.texture].image];
		if (!ni->decoded)
			continue;
		/* normal map or height map? normal maps are bluish (b high, r/g around 128) */
		size_t n = (size_t)ni->width * ni->height, step = n / 4096 + 1;
		double gray = 0, blue = 0, cnt = 0;
		for (size_t k = 0; k < n; k += step) {
			const uint8_t *px = ni->pixels + k * 4;
			gray += abs(px[0] - px[1]) + abs(px[1] - px[2]);
			blue += px[2] - (px[0] + px[1]) * 0.5;
			cnt++;
		}
		gray /= cnt;
		blue /= cnt;
		if (gray < 6.0 && blue < 40.0) {
			/* grayscale height map: convert in place to a normal map (Sobel) */
			uint32_t w = ni->width, h = ni->height;
			uint8_t *hm = bmalloc(n);
			for (size_t k = 0; k < n; k++)
				hm[k] = ni->pixels[k * 4];
			float strength = 2.0f * (o->bump_opts.bm > 0 ? o->bump_opts.bm : 1.0f);
			for (uint32_t y = 0; y < h; y++) {
				for (uint32_t x = 0; x < w; x++) {
#define H(xx, yy) ((float)hm[(((yy) + h) % h) * w + (((xx) + w) % w)] / 255.0f)
					int xi = (int)x, yi = (int)y;
					float dx = (H(xi + 1, yi - 1) + 2 * H(xi + 1, yi) + H(xi + 1, yi + 1)) -
						   (H(xi - 1, yi - 1) + 2 * H(xi - 1, yi) + H(xi - 1, yi + 1));
					float dy = (H(xi - 1, yi + 1) + 2 * H(xi, yi + 1) + H(xi + 1, yi + 1)) -
						   (H(xi - 1, yi - 1) + 2 * H(xi, yi - 1) + H(xi + 1, yi - 1));
#undef H
					/* uv v grows downwards in the image; tangent-space +Y is up (glTF) */
					float nx = -dx * strength, ny = dy * strength, nz = 1.0f;
					float l = sqrtf(nx * nx + ny * ny + nz * nz);
					uint8_t *px = ni->pixels + ((size_t)y * w + x) * 4;
					px[0] = (uint8_t)((nx / l * 0.5f + 0.5f) * 255.0f + 0.5f);
					px[1] = (uint8_t)((ny / l * 0.5f + 0.5f) * 255.0f + 0.5f);
					px[2] = (uint8_t)((nz / l * 0.5f + 0.5f) * 255.0f + 0.5f);
					px[3] = 255;
				}
			}
			bfree(hm);
			ni->has_alpha = false;
			m->normal_tex.scale = 1.0f;
		}
	}
}

static void free_build(struct obj_build *b)
{
	da_free(b->pos);
	da_free(b->uv);
	da_free(b->nrm);
	for (size_t i = 0; i < b->meshes.num; i++) {
		struct build_mesh *m = &b->meshes.array[i];
		for (size_t j = 0; j < m->prims.num; j++) {
			struct build_prim *p = &m->prims.array[j];
			da_free(p->verts);
			da_free(p->indices);
			da_free(p->accum);
			vhash_free(&p->hash);
		}
		da_free(m->prims);
		bfree(m->name);
	}
	da_free(b->meshes);
	vhash_free(&b->acc_hash);
	da_free(b->acc);
	bfree(b->obj_name);
	bfree(b->grp_name);
}

static const char *file_stem(const char *path, char *buf, size_t size)
{
	const char *s = strrchr(path, '/');
	s = s ? s + 1 : path;
	snprintf(buf, size, "%s", s);
	char *dot = strrchr(buf, '.');
	if (dot)
		*dot = 0;
	return buf;
}

bool imp_load_obj(struct imp_ctx *ctx, const char *path)
{
	struct imp_scene *s = ctx->scene;
	struct obj_state st = {0};
	struct obj_build b = {0};
	double t0 = imp_now_ms();
	st.ctx = ctx;
	b.cur_mesh = -1;
	b.cur_mtl = IMP_NONE;
	b.smooth = 1; /* no "s" statement: smooth (most scanned / exported meshes without vn) */
	s->format = bstrdup("obj");

	size_t size = 0;
	imp_set_progress(ctx, "parsing", 0.0f);
	uint8_t *buf = read_file(path, &size);
	if (!buf) {
		imp_fail(ctx, "cannot read %s", path);
		return false;
	}
	da_reserve(b.pos, size / 40);

	const char *p = (const char *)buf, *end = p + size;
	struct corner corners[MAX_POLY];
	uint64_t line = 0;
	size_t next_progress = 1 << 20;
	bool warned_big_poly = false;
	while (p < end) {
		line++;
		p = skip_ws(p, end);
		const char *a;
		if ((size_t)(p - (const char *)buf) > next_progress) {
			next_progress += 1 << 20;
			imp_set_progress(ctx, "parsing", 0.6f * (float)(p - (const char *)buf) / (float)size);
			if (imp_cancelled(ctx))
				break;
		}
		if (p + 1 < end && p[0] == 'v' && (p[1] == ' ' || p[1] == '\t')) {
			a = p + 2;
			float v[3] = {0, 0, 0};
			parse_float(&a, end, &v[0]);
			parse_float(&a, end, &v[1]);
			parse_float(&a, end, &v[2]);
			da_push_back_array(b.pos, v, 3); /* vertex colors after xyz are ignored */
		} else if (p + 2 < end && p[0] == 'v' && p[1] == 't' && (p[2] == ' ' || p[2] == '\t')) {
			a = p + 3;
			float v[2] = {0, 0};
			parse_float(&a, end, &v[0]);
			parse_float(&a, end, &v[1]);
			da_push_back_array(b.uv, v, 2);
		} else if (p + 2 < end && p[0] == 'v' && p[1] == 'n' && (p[2] == ' ' || p[2] == '\t')) {
			a = p + 3;
			float v[3] = {0, 0, 0};
			parse_float(&a, end, &v[0]);
			parse_float(&a, end, &v[1]);
			parse_float(&a, end, &v[2]);
			float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
			if (l > 1e-20f) {
				v[0] /= l;
				v[1] /= l;
				v[2] /= l;
			} else {
				v[1] = 1;
			}
			da_push_back_array(b.nrm, v, 3);
		} else if (p + 1 < end && p[0] == 'f' && (p[1] == ' ' || p[1] == '\t')) {
			a = p + 2;
			size_t n = 0;
			size_t npos = b.pos.num / 3, nuv = b.uv.num / 2, nnrm = b.nrm.num / 3;
			bool bad = false;
			for (;;) {
				a = skip_ws(a, end);
				if (is_eol(a, end))
					break;
				long long vi = 0, ti = 0, ni = 0;
				if (!parse_int(&a, end, &vi)) {
					bad = true;
					break;
				}
				if (a < end && *a == '/') {
					a++;
					if (a < end && *a != '/')
						parse_int(&a, end, &ti);
					if (a < end && *a == '/') {
						a++;
						parse_int(&a, end, &ni);
					}
				}
				while (a < end && !isspace((unsigned char)*a))
					a++;
				if (n < MAX_POLY) {
					struct corner c = {resolve_index(vi, npos), resolve_index(ti, nuv),
							   resolve_index(ni, nnrm)};
					if (c.v < 0) {
						bad = true;
					} else {
						if (c.vt == -2)
							c.vt = -1;
						if (c.vn == -2)
							c.vn = -1;
						corners[n++] = c;
					}
				} else if (!warned_big_poly) {
					imp_warn(ctx, "line %llu: polygon with more than %d corners truncated",
						 (unsigned long long)line, MAX_POLY);
					warned_big_poly = true;
				}
			}
			if (bad && !b.warned_bad_index) {
				imp_warn(ctx, "line %llu: bad face index (face skipped)", (unsigned long long)line);
				b.warned_bad_index = true;
			}
			if (!bad && n >= 3)
				add_face(ctx, &b, corners, n);
		} else if (keyword(p, end, "o", &a)) {
			bfree(b.obj_name);
			b.obj_name = rest_of_line(a, end);
			bfree(b.grp_name);
			b.grp_name = NULL;
			start_mesh(&b);
		} else if (keyword(p, end, "g", &a)) {
			char *g = rest_of_line(a, end);
			if (!b.grp_name || strcmp(g, b.grp_name)) {
				bfree(b.grp_name);
				b.grp_name = g;
				start_mesh(&b);
			} else {
				bfree(g);
			}
		} else if (keyword(p, end, "usemtl", &a)) {
			char *name = rest_of_line(a, end);
			b.cur_mtl = find_mtl(&st, name);
			if (b.cur_mtl == IMP_NONE && *name)
				imp_warn(ctx, "material '%s' not found", name);
			bfree(name);
		} else if (keyword(p, end, "mtllib", &a)) {
			char *name = rest_of_line(a, end);
			char *mpath = imp_join_path(ctx->base_dir, name);
			parse_mtl_file(&st, mpath);
			bfree(mpath);
			bfree(name);
		} else if (keyword(p, end, "s", &a)) {
			a = skip_ws(a, end);
			long long g = 0;
			if (end - a >= 3 && !strncmp(a, "off", 3))
				b.smooth = 0;
			else if (parse_int(&a, end, &g))
				b.smooth = (int)g;
			else
				b.smooth = 1;
		}
		while (p < end && *p != '\n')
			p++;
		p++;
	}
	bfree(buf);
	s->stats.parse_ms = imp_now_ms() - t0;
	if (imp_cancelled(ctx)) {
		free_build(&b);
		for (size_t i = 0; i < st.mtls.num; i++)
			mtl_free(&st.mtls.array[i]);
		da_free(st.mtls);
		for (size_t i = 0; i < st.image_paths.num; i++)
			bfree(st.image_paths.array[i]);
		da_free(st.image_paths);
		imp_fail(ctx, "cancelled");
		return false;
	}

	double t1 = imp_now_ms();
	imp_set_progress(ctx, "geometry", 0.6f);
	convert_materials(&st);

	/* finalize smooth normals */
	for (size_t i = 0; i + 2 < b.acc.num; i += 3) {
		float *A = b.acc.array + i;
		float l = sqrtf(A[0] * A[0] + A[1] * A[1] + A[2] * A[2]);
		if (l > 1e-30f) {
			A[0] /= l;
			A[1] /= l;
			A[2] /= l;
		} else {
			A[0] = 0;
			A[1] = 1;
			A[2] = 0;
		}
	}

	/* meshes and nodes: one child node per object/group */
	size_t nm = 0;
	for (size_t i = 0; i < b.meshes.num; i++) {
		struct build_mesh *m = &b.meshes.array[i];
		for (size_t j = 0; j < m->prims.num; j++)
			if (m->prims.array[j].indices.num) {
				nm++;
				break;
			}
	}
	if (!nm) {
		size_t nverts = b.pos.num / 3;
		free_build(&b);
		for (size_t i = 0; i < st.mtls.num; i++)
			mtl_free(&st.mtls.array[i]);
		da_free(st.mtls);
		for (size_t i = 0; i < st.image_paths.num; i++)
			bfree(st.image_paths.array[i]);
		da_free(st.image_paths);
		imp_fail(ctx, "OBJ has no faces (%zu vertices)", nverts);
		return false;
	}
	char stem[256];
	file_stem(path, stem, sizeof(stem));
	s->meshes = bzalloc(sizeof(struct imp_mesh) * nm);
	s->nodes = bzalloc(sizeof(struct imp_node) * (nm + 2));
	s->roots = bmalloc(sizeof(int));
	/* node 0: the file, children = groups */
	imp_node_init(&s->nodes[0]);
	s->nodes[0].name = bstrdup(stem);
	s->nodes[0].children = bmalloc(sizeof(int) * nm);
	s->num_nodes = 1;
	s->roots[0] = 0;
	s->num_roots = 1;

	for (size_t i = 0; i < b.meshes.num; i++) {
		struct build_mesh *bm = &b.meshes.array[i];
		size_t np = 0;
		for (size_t j = 0; j < bm->prims.num; j++)
			if (bm->prims.array[j].indices.num)
				np++;
		if (!np)
			continue;
		struct imp_mesh *m = &s->meshes[s->num_meshes];
		m->name = bstrdup(*bm->name ? bm->name : stem);
		m->prims = bzalloc(sizeof(struct imp_primitive) * np);
		for (size_t j = 0; j < bm->prims.num; j++) {
			struct build_prim *bp = &bm->prims.array[j];
			if (!bp->indices.num)
				continue;
			struct imp_primitive *pr = &m->prims[m->num_prims++];
			pr->material = bp->material;
			pr->num_verts = (uint32_t)bp->verts.num;
			pr->num_indices = (uint32_t)bp->indices.num;
			pr->verts = bp->verts.array;
			pr->indices = bp->indices.array;
			for (size_t v = 0; v < bp->verts.num; v++) {
				int aid = bp->accum.array[v];
				if (aid >= 0)
					memcpy(pr->verts[v].normal, b.acc.array + aid * 3, sizeof(float) * 3);
			}
			/* ownership moved */
			bp->verts.array = NULL;
			bp->verts.num = bp->verts.capacity = 0;
			bp->indices.array = NULL;
			bp->indices.num = bp->indices.capacity = 0;
			vhash_free(&bp->hash);
			da_free(bp->accum);
			bool nmap = pr->material != IMP_NONE && s->materials[pr->material].normal_tex.texture != IMP_NONE;
			if (nmap && ctx->opt->generate_tangents)
				imp_prim_gen_tangents(pr);
			imp_prim_compute_bounds(pr);
		}
		struct imp_node *n = &s->nodes[s->num_nodes];
		imp_node_init(n);
		n->name = bstrdup(m->name);
		n->parent = 0;
		n->mesh = (int)s->num_meshes;
		s->nodes[0].children[s->nodes[0].num_children++] = (int)s->num_nodes;
		s->num_nodes++;
		s->num_meshes++;
	}
	free_build(&b);
	s->stats.geometry_ms = imp_now_ms() - t1;

	if (ctx->opt->load_textures && s->num_images) {
		double t2 = imp_now_ms();
		/* make sure map_d images exist before decoding */
		for (size_t i = 0; i < st.mtls.num; i++)
			if (st.mtls.array[i].map_d)
				texture_for(&st, st.mtls.array[i].map_d, false);
		imp_set_progress(ctx, "images", 0.7f);
		imp_decode_images(ctx);
		fixup_images(&st);
		s->stats.images_ms = imp_now_ms() - t2;
	}

	for (size_t i = 0; i < st.mtls.num; i++)
		mtl_free(&st.mtls.array[i]);
	da_free(st.mtls);
	for (size_t i = 0; i < st.image_paths.num; i++)
		bfree(st.image_paths.array[i]);
	da_free(st.image_paths);
	imp_set_progress(ctx, "done", 1.0f);
	return true;
}
