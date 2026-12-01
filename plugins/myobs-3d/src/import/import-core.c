/* myobs-3d import: shared scene code (math, geometry helpers, post-process, dispatch) */
#include "import-internal.h"

#include <util/platform.h>
#include <math.h>
#include <string.h>
#include <float.h>
#include <stdarg.h>

/* ------------------------------------------------------------------ */
/* small utils                                                         */

void imp_options_default(struct imp_options *opt)
{
	memset(opt, 0, sizeof(*opt));
	opt->up_axis = IMP_UP_Y;
	opt->scale = 1.0f;
	opt->scale_to_fit = false;
	opt->fit_size = 2.0f;
	opt->center_on_floor = false;
	opt->flip_v = true;
	opt->generate_tangents = true;
	opt->load_textures = true;
	opt->import_cameras = true;
	opt->set_camera_active = true;
}

char *imp_strdup(const char *s)
{
	return s ? bstrdup(s) : NULL;
}

double imp_now_ms(void)
{
	return (double)os_gettime_ns() / 1000000.0;
}

void imp_warn(struct imp_ctx *ctx, const char *fmt, ...)
{
	char buf[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	IMP_LOG(LOG_WARNING, "%s: %s", ctx->scene && ctx->scene->source_path ? ctx->scene->source_path : "?", buf);
	if (ctx->warnings.len > 8192)
		return; /* keep the list bounded for broken files */
	if (ctx->warnings.len)
		dstr_cat(&ctx->warnings, "\n");
	dstr_cat(&ctx->warnings, buf);
}

void imp_fail(struct imp_ctx *ctx, const char *fmt, ...)
{
	char buf[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	if (!ctx->error)
		ctx->error = bstrdup(buf);
}

bool imp_cancelled(struct imp_ctx *ctx)
{
	return ctx->prog && ctx->prog->cancel && *ctx->prog->cancel;
}

void imp_set_progress(struct imp_ctx *ctx, const char *stage, float p)
{
	if (!ctx->prog)
		return;
	if (stage && ctx->prog->stage)
		*ctx->prog->stage = stage;
	if (ctx->prog->progress)
		*ctx->prog->progress = p;
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

char *imp_join_path(const char *dir, const char *rel)
{
	struct dstr out = {0};
	if (!rel)
		return NULL;
	bool absolute = rel[0] == '/' || rel[0] == '\\' || (rel[0] && rel[1] == ':');
	if (!absolute && dir)
		dstr_copy(&out, dir);
	/* uri decode (%20 etc.) and normalize slashes */
	for (const char *p = rel; *p; p++) {
		if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
			char c = (char)(hexval(p[1]) * 16 + hexval(p[2]));
			dstr_ncat(&out, &c, 1);
			p += 2;
		} else if (*p == '\\') {
			dstr_cat(&out, "/");
		} else {
			dstr_ncat(&out, p, 1);
		}
	}
	return out.array;
}

bool imp_is_supported_file(const char *path)
{
	const char *ext = path ? os_get_path_extension(path) : NULL;
	if (!ext)
		return false;
	return astrcmpi(ext, ".gltf") == 0 || astrcmpi(ext, ".glb") == 0 || astrcmpi(ext, ".obj") == 0;
}

/* ------------------------------------------------------------------ */
/* math                                                                */

void imp_mat4_identity(float m[16])
{
	memset(m, 0, sizeof(float) * 16);
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

void imp_mat4_mul(float out[16], const float a[16], const float b[16])
{
	float r[16];
	for (int c = 0; c < 4; c++)
		for (int rr = 0; rr < 4; rr++)
			r[c * 4 + rr] = a[0 * 4 + rr] * b[c * 4 + 0] + a[1 * 4 + rr] * b[c * 4 + 1] +
					a[2 * 4 + rr] * b[c * 4 + 2] + a[3 * 4 + rr] * b[c * 4 + 3];
	memcpy(out, r, sizeof(r));
}

void imp_mat4_from_trs(float m[16], const float t[3], const float q[4], const float s[3])
{
	float x = q[0], y = q[1], z = q[2], w = q[3];
	float xx = x * x, yy = y * y, zz = z * z;
	float xy = x * y, xz = x * z, yz = y * z, wx = w * x, wy = w * y, wz = w * z;
	m[0] = (1 - 2 * (yy + zz)) * s[0];
	m[1] = (2 * (xy + wz)) * s[0];
	m[2] = (2 * (xz - wy)) * s[0];
	m[3] = 0;
	m[4] = (2 * (xy - wz)) * s[1];
	m[5] = (1 - 2 * (xx + zz)) * s[1];
	m[6] = (2 * (yz + wx)) * s[1];
	m[7] = 0;
	m[8] = (2 * (xz + wy)) * s[2];
	m[9] = (2 * (yz - wx)) * s[2];
	m[10] = (1 - 2 * (xx + yy)) * s[2];
	m[11] = 0;
	m[12] = t[0];
	m[13] = t[1];
	m[14] = t[2];
	m[15] = 1;
}

void imp_quat_normalize(float q[4])
{
	float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
	if (l < 1e-12f) {
		q[0] = q[1] = q[2] = 0;
		q[3] = 1;
		return;
	}
	for (int i = 0; i < 4; i++)
		q[i] /= l;
}

void imp_mat4_decompose(const float m[16], float t[3], float q[4], float s[3])
{
	t[0] = m[12];
	t[1] = m[13];
	t[2] = m[14];
	float c0[3] = {m[0], m[1], m[2]}, c1[3] = {m[4], m[5], m[6]}, c2[3] = {m[8], m[9], m[10]};
	s[0] = sqrtf(c0[0] * c0[0] + c0[1] * c0[1] + c0[2] * c0[2]);
	s[1] = sqrtf(c1[0] * c1[0] + c1[1] * c1[1] + c1[2] * c1[2]);
	s[2] = sqrtf(c2[0] * c2[0] + c2[1] * c2[1] + c2[2] * c2[2]);
	/* negative determinant: mirror on x */
	float det = c0[0] * (c1[1] * c2[2] - c1[2] * c2[1]) - c1[0] * (c0[1] * c2[2] - c0[2] * c2[1]) +
		    c2[0] * (c0[1] * c1[2] - c0[2] * c1[1]);
	if (det < 0)
		s[0] = -s[0];
	for (int i = 0; i < 3; i++) {
		c0[i] = s[0] != 0 ? c0[i] / s[0] : 0;
		c1[i] = s[1] != 0 ? c1[i] / s[1] : 0;
		c2[i] = s[2] != 0 ? c2[i] / s[2] : 0;
	}
	/* rotation matrix to quaternion (r[col][row]) */
	float m00 = c0[0], m11 = c1[1], m22 = c2[2];
	float tr = m00 + m11 + m22;
	if (tr > 0) {
		float S = sqrtf(tr + 1.0f) * 2;
		q[3] = 0.25f * S;
		q[0] = (c1[2] - c2[1]) / S;
		q[1] = (c2[0] - c0[2]) / S;
		q[2] = (c0[1] - c1[0]) / S;
	} else if (m00 > m11 && m00 > m22) {
		float S = sqrtf(1.0f + m00 - m11 - m22) * 2;
		q[3] = (c1[2] - c2[1]) / S;
		q[0] = 0.25f * S;
		q[1] = (c1[0] + c0[1]) / S;
		q[2] = (c2[0] + c0[2]) / S;
	} else if (m11 > m22) {
		float S = sqrtf(1.0f + m11 - m00 - m22) * 2;
		q[3] = (c2[0] - c0[2]) / S;
		q[0] = (c1[0] + c0[1]) / S;
		q[1] = 0.25f * S;
		q[2] = (c2[1] + c1[2]) / S;
	} else {
		float S = sqrtf(1.0f + m22 - m00 - m11) * 2;
		q[3] = (c0[1] - c1[0]) / S;
		q[0] = (c2[0] + c0[2]) / S;
		q[1] = (c2[1] + c1[2]) / S;
		q[2] = 0.25f * S;
	}
	imp_quat_normalize(q);
}

void imp_mat4_point(const float m[16], const float p[3], float out[3])
{
	float x = p[0], y = p[1], z = p[2];
	out[0] = m[0] * x + m[4] * y + m[8] * z + m[12];
	out[1] = m[1] * x + m[5] * y + m[9] * z + m[13];
	out[2] = m[2] * x + m[6] * y + m[10] * z + m[14];
}

void imp_quat_slerp(float out[4], const float a[4], const float b[4], float t)
{
	float bb[4] = {b[0], b[1], b[2], b[3]};
	float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
	if (d < 0) {
		d = -d;
		for (int i = 0; i < 4; i++)
			bb[i] = -bb[i];
	}
	float k0, k1;
	if (d > 0.9995f) {
		k0 = 1 - t;
		k1 = t;
	} else {
		float th = acosf(d), sn = sinf(th);
		k0 = sinf((1 - t) * th) / sn;
		k1 = sinf(t * th) / sn;
	}
	for (int i = 0; i < 4; i++)
		out[i] = a[i] * k0 + bb[i] * k1;
	imp_quat_normalize(out);
}

/* ------------------------------------------------------------------ */
/* init                                                                */

void imp_node_init(struct imp_node *n)
{
	memset(n, 0, sizeof(*n));
	n->parent = IMP_NONE;
	n->r[3] = 1;
	n->s[0] = n->s[1] = n->s[2] = 1;
	n->mesh = n->camera = n->light = n->skin = IMP_NONE;
	imp_mat4_identity(n->world);
}

void imp_tex_ref_init(struct imp_tex_ref *r)
{
	memset(r, 0, sizeof(*r));
	r->texture = IMP_NONE;
	r->scale = 1.0f;
	r->uv_scale[0] = r->uv_scale[1] = 1.0f;
}

void imp_material_init(struct imp_material *m)
{
	memset(m, 0, sizeof(*m));
	m->base_color[0] = m->base_color[1] = m->base_color[2] = m->base_color[3] = 1.0f;
	m->metallic = 1.0f;
	m->roughness = 1.0f;
	imp_tex_ref_init(&m->base_color_tex);
	imp_tex_ref_init(&m->metal_rough_tex);
	imp_tex_ref_init(&m->normal_tex);
	imp_tex_ref_init(&m->occlusion_tex);
	imp_tex_ref_init(&m->emissive_tex);
	m->alpha_mode = IMP_ALPHA_OPAQUE;
	m->alpha_cutoff = 0.5f;
}

/* ------------------------------------------------------------------ */
/* geometry helpers                                                    */

static inline void v3_sub(float o[3], const float a[3], const float b[3])
{
	o[0] = a[0] - b[0];
	o[1] = a[1] - b[1];
	o[2] = a[2] - b[2];
}

static inline void v3_cross(float o[3], const float a[3], const float b[3])
{
	float x = a[1] * b[2] - a[2] * b[1];
	float y = a[2] * b[0] - a[0] * b[2];
	float z = a[0] * b[1] - a[1] * b[0];
	o[0] = x;
	o[1] = y;
	o[2] = z;
}

static inline float v3_dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static inline void v3_norm(float v[3], float fx, float fy, float fz)
{
	float l = sqrtf(v3_dot(v, v));
	if (l > 1e-20f) {
		v[0] /= l;
		v[1] /= l;
		v[2] /= l;
	} else {
		v[0] = fx;
		v[1] = fy;
		v[2] = fz;
	}
}

void imp_prim_compute_bounds(struct imp_primitive *p)
{
	float mn[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, mx[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
	for (uint32_t i = 0; i < p->num_verts; i++) {
		const float *v = p->verts[i].pos;
		for (int k = 0; k < 3; k++) {
			if (v[k] < mn[k])
				mn[k] = v[k];
			if (v[k] > mx[k])
				mx[k] = v[k];
		}
	}
	if (!p->num_verts) {
		memset(mn, 0, sizeof(mn));
		memset(mx, 0, sizeof(mx));
	}
	memcpy(p->bmin, mn, sizeof(mn));
	memcpy(p->bmax, mx, sizeof(mx));
}

void imp_prim_flat_normals(struct imp_primitive *p)
{
	uint32_t n = p->num_indices;
	struct imp_vertex *nv = bmalloc(sizeof(struct imp_vertex) * (n ? n : 1));
	uint32_t *ncol = p->colors ? bmalloc(sizeof(uint32_t) * (n ? n : 1)) : NULL;
	uint16_t *nj = p->joints ? bmalloc(sizeof(uint16_t) * 4 * (n ? n : 1)) : NULL;
	float *nw = p->weights ? bmalloc(sizeof(float) * 4 * (n ? n : 1)) : NULL;
	for (uint32_t t = 0; t + 2 < n; t += 3) {
		uint32_t ia = p->indices[t], ib = p->indices[t + 1], ic = p->indices[t + 2];
		float e1[3], e2[3], fn[3];
		v3_sub(e1, p->verts[ib].pos, p->verts[ia].pos);
		v3_sub(e2, p->verts[ic].pos, p->verts[ia].pos);
		v3_cross(fn, e1, e2);
		v3_norm(fn, 0, 1, 0);
		uint32_t src[3] = {ia, ib, ic};
		for (int k = 0; k < 3; k++) {
			nv[t + k] = p->verts[src[k]];
			memcpy(nv[t + k].normal, fn, sizeof(fn));
			if (ncol)
				ncol[t + k] = p->colors[src[k]];
			if (nj)
				memcpy(nj + (t + k) * 4, p->joints + src[k] * 4, sizeof(uint16_t) * 4);
			if (nw)
				memcpy(nw + (t + k) * 4, p->weights + src[k] * 4, sizeof(float) * 4);
		}
	}
	bfree(p->verts);
	bfree(p->colors);
	bfree(p->joints);
	bfree(p->weights);
	p->verts = nv;
	p->colors = ncol;
	p->joints = nj;
	p->weights = nw;
	p->num_verts = n;
	for (uint32_t i = 0; i < n; i++)
		p->indices[i] = i;
}

void imp_prim_smooth_normals(struct imp_primitive *p)
{
	for (uint32_t i = 0; i < p->num_verts; i++)
		memset(p->verts[i].normal, 0, sizeof(float) * 3);
	for (uint32_t t = 0; t + 2 < p->num_indices; t += 3) {
		uint32_t ia = p->indices[t], ib = p->indices[t + 1], ic = p->indices[t + 2];
		float e1[3], e2[3], fn[3];
		v3_sub(e1, p->verts[ib].pos, p->verts[ia].pos);
		v3_sub(e2, p->verts[ic].pos, p->verts[ia].pos);
		v3_cross(fn, e1, e2); /* length = 2*area: area weighting */
		uint32_t src[3] = {ia, ib, ic};
		for (int k = 0; k < 3; k++) {
			float *nn = p->verts[src[k]].normal;
			nn[0] += fn[0];
			nn[1] += fn[1];
			nn[2] += fn[2];
		}
	}
	for (uint32_t i = 0; i < p->num_verts; i++)
		v3_norm(p->verts[i].normal, 0, 1, 0);
}

/* Per-vertex tangents (Lengyel): accumulate the UV-space tangent/bitangent of
 * every triangle, Gram-Schmidt against the normal, handedness in w. Matches
 * MikkTSpace closely for typical meshes with welded UV seams. */
void imp_prim_gen_tangents(struct imp_primitive *p)
{
	uint32_t nv = p->num_verts;
	if (!nv)
		return;
	float *tan = bzalloc(sizeof(float) * 6 * nv); /* t xyz, b xyz */
	for (uint32_t t = 0; t + 2 < p->num_indices; t += 3) {
		uint32_t i0 = p->indices[t], i1 = p->indices[t + 1], i2 = p->indices[t + 2];
		const struct imp_vertex *a = &p->verts[i0], *b = &p->verts[i1], *c = &p->verts[i2];
		float e1[3], e2[3];
		v3_sub(e1, b->pos, a->pos);
		v3_sub(e2, c->pos, a->pos);
		float du1 = b->uv[0] - a->uv[0], dv1 = b->uv[1] - a->uv[1];
		float du2 = c->uv[0] - a->uv[0], dv2 = c->uv[1] - a->uv[1];
		float det = du1 * dv2 - du2 * dv1;
		if (fabsf(det) < 1e-20f)
			continue;
		float r = 1.0f / det;
		float sd[3], td[3];
		for (int k = 0; k < 3; k++) {
			sd[k] = (e1[k] * dv2 - e2[k] * dv1) * r;
			td[k] = (e2[k] * du1 - e1[k] * du2) * r;
		}
		/* weight by triangle area in 3D so tiny slivers do not dominate */
		float cr[3];
		v3_cross(cr, e1, e2);
		float area = sqrtf(v3_dot(cr, cr));
		float sl = sqrtf(v3_dot(sd, sd)), tl = sqrtf(v3_dot(td, td));
		if (sl < 1e-20f || tl < 1e-20f)
			continue;
		uint32_t idx[3] = {i0, i1, i2};
		for (int v = 0; v < 3; v++) {
			float *T = tan + idx[v] * 6;
			for (int k = 0; k < 3; k++) {
				T[k] += sd[k] / sl * area;
				T[3 + k] += td[k] / tl * area;
			}
		}
	}
	for (uint32_t i = 0; i < nv; i++) {
		struct imp_vertex *v = &p->verts[i];
		float *T = tan + i * 6;
		const float *n = v->normal;
		float d = v3_dot(n, T);
		float tt[3] = {T[0] - n[0] * d, T[1] - n[1] * d, T[2] - n[2] * d};
		if (v3_dot(tt, tt) < 1e-20f) {
			/* no usable UV gradient: any vector perpendicular to the normal */
			float axis[3] = {fabsf(n[0]) < 0.9f ? 1.0f : 0.0f, fabsf(n[0]) < 0.9f ? 0.0f : 1.0f, 0};
			d = v3_dot(n, axis);
			tt[0] = axis[0] - n[0] * d;
			tt[1] = axis[1] - n[1] * d;
			tt[2] = axis[2] - n[2] * d;
		}
		v3_norm(tt, 1, 0, 0);
		float bc[3];
		v3_cross(bc, n, tt);
		v->tangent[0] = tt[0];
		v->tangent[1] = tt[1];
		v->tangent[2] = tt[2];
		v->tangent[3] = v3_dot(bc, T + 3) < 0.0f ? -1.0f : 1.0f;
	}
	bfree(tan);
	p->has_tangents = true;
}

void imp_prim_free(struct imp_primitive *p)
{
	bfree(p->verts);
	bfree(p->indices);
	bfree(p->colors);
	bfree(p->joints);
	bfree(p->weights);
	memset(p, 0, sizeof(*p));
}

/* ------------------------------------------------------------------ */
/* scene                                                               */

void imp_scene_free(struct imp_scene *s)
{
	if (!s)
		return;
	for (size_t i = 0; i < s->num_nodes; i++) {
		bfree(s->nodes[i].name);
		bfree(s->nodes[i].children);
	}
	bfree(s->nodes);
	bfree(s->roots);
	for (size_t i = 0; i < s->num_meshes; i++) {
		for (size_t j = 0; j < s->meshes[i].num_prims; j++)
			imp_prim_free(&s->meshes[i].prims[j]);
		bfree(s->meshes[i].prims);
		bfree(s->meshes[i].name);
	}
	bfree(s->meshes);
	for (size_t i = 0; i < s->num_materials; i++)
		bfree(s->materials[i].name);
	bfree(s->materials);
	bfree(s->textures);
	for (size_t i = 0; i < s->num_images; i++) {
		bfree(s->images[i].name);
		bfree(s->images[i].path);
		bfree(s->images[i].pixels);
	}
	bfree(s->images);
	for (size_t i = 0; i < s->num_cameras; i++)
		bfree(s->cameras[i].name);
	bfree(s->cameras);
	for (size_t i = 0; i < s->num_lights; i++)
		bfree(s->lights[i].name);
	bfree(s->lights);
	for (size_t i = 0; i < s->num_skins; i++) {
		bfree(s->skins[i].name);
		bfree(s->skins[i].joints);
		bfree(s->skins[i].inverse_bind);
	}
	bfree(s->skins);
	for (size_t i = 0; i < s->num_animations; i++) {
		struct imp_animation *a = &s->animations[i];
		for (size_t c = 0; c < a->num_channels; c++) {
			bfree(a->channels[c].times);
			bfree(a->channels[c].values);
		}
		bfree(a->channels);
		bfree(a->name);
	}
	bfree(s->animations);
	bfree(s->source_path);
	bfree(s->format);
	bfree(s->warnings);
	bfree(s);
}

static void update_world_rec(struct imp_scene *s, int idx, const float parent[16], int depth)
{
	struct imp_node *n = &s->nodes[idx];
	float local[16];
	if (depth > 256)
		return; /* cycles in a broken file */
	imp_mat4_from_trs(local, n->t, n->r, n->s);
	if (parent)
		imp_mat4_mul(n->world, parent, local);
	else
		memcpy(n->world, local, sizeof(local));
	for (size_t i = 0; i < n->num_children; i++)
		update_world_rec(s, n->children[i], n->world, depth + 1);
}

void imp_scene_update_world(struct imp_scene *s)
{
	for (size_t i = 0; i < s->num_roots; i++)
		update_world_rec(s, s->roots[i], NULL, 0);
}

static void scene_bounds(struct imp_scene *s, float mn[3], float mx[3])
{
	bool any = false;
	for (int k = 0; k < 3; k++) {
		mn[k] = FLT_MAX;
		mx[k] = -FLT_MAX;
	}
	for (size_t i = 0; i < s->num_nodes; i++) {
		const struct imp_node *n = &s->nodes[i];
		if (n->mesh == IMP_NONE)
			continue;
		const struct imp_mesh *m = &s->meshes[n->mesh];
		for (size_t j = 0; j < m->num_prims; j++) {
			const struct imp_primitive *p = &m->prims[j];
			if (!p->num_verts)
				continue;
			for (int c = 0; c < 8; c++) {
				float corner[3] = {(c & 1) ? p->bmax[0] : p->bmin[0], (c & 2) ? p->bmax[1] : p->bmin[1],
						   (c & 4) ? p->bmax[2] : p->bmin[2]};
				float w[3];
				imp_mat4_point(n->world, corner, w);
				for (int k = 0; k < 3; k++) {
					if (w[k] < mn[k])
						mn[k] = w[k];
					if (w[k] > mx[k])
						mx[k] = w[k];
				}
				any = true;
			}
		}
	}
	if (!any) {
		for (int k = 0; k < 3; k++)
			mn[k] = mx[k] = 0;
	}
}

/* Adds a synthetic root node that carries the up-axis / unit / fit transform. */
static void apply_root_transform(struct imp_ctx *ctx)
{
	struct imp_scene *s = ctx->scene;
	const struct imp_options *opt = ctx->opt;
	size_t ri = s->num_nodes;
	s->nodes = brealloc(s->nodes, sizeof(struct imp_node) * (s->num_nodes + 1));
	s->num_nodes++;
	struct imp_node *root = &s->nodes[ri];
	imp_node_init(root);
	root->name = bstrdup("import root");
	root->children = bmalloc(sizeof(int) * (s->num_roots ? s->num_roots : 1));
	root->num_children = s->num_roots;
	for (size_t i = 0; i < s->num_roots; i++) {
		root->children[i] = s->roots[i];
		s->nodes[s->roots[i]].parent = (int)ri;
	}
	bfree(s->roots);
	s->roots = bmalloc(sizeof(int));
	s->roots[0] = (int)ri;
	s->num_roots = 1;
	s->root_node = (int)ri;

	if (opt->up_axis == IMP_UP_Z) {
		/* Z-up -> Y-up: rotate -90 degrees about X */
		float h = -0.78539816339744830962f;
		root->r[0] = sinf(h);
		root->r[1] = 0;
		root->r[2] = 0;
		root->r[3] = cosf(h);
	}
	float sc = opt->scale > 0 ? opt->scale : 1.0f;
	root->s[0] = root->s[1] = root->s[2] = sc;
	imp_scene_update_world(s);

	float mn[3], mx[3];
	scene_bounds(s, mn, mx);
	if (opt->scale_to_fit) {
		float ext = fmaxf(mx[0] - mn[0], fmaxf(mx[1] - mn[1], mx[2] - mn[2]));
		float size = opt->fit_size > 0 ? opt->fit_size : 2.0f;
		if (ext > 1e-12f) {
			float f = size / ext;
			float c[3] = {(mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, (mn[2] + mx[2]) * 0.5f};
			if (opt->center_on_floor)
				c[1] = mn[1];
			for (int k = 0; k < 3; k++) {
				root->s[k] = sc * f;
				root->t[k] = -c[k] * f;
			}
			imp_scene_update_world(s);
			scene_bounds(s, mn, mx);
		}
	}
	memcpy(s->bmin, mn, sizeof(mn));
	memcpy(s->bmax, mx, sizeof(mx));
}

struct imp_scene *imp_load_file_ex(const char *path, const struct imp_options *opt_in, char **error,
				   struct imp_progress *prog)
{
	struct imp_options defopt;
	struct imp_ctx ctx = {0};
	double t0 = imp_now_ms();
	if (error)
		*error = NULL;
	if (!opt_in) {
		imp_options_default(&defopt);
		opt_in = &defopt;
	}
	ctx.opt = opt_in;
	ctx.prog = prog;
	if (!path || !*path) {
		if (error)
			*error = bstrdup("no file given");
		return NULL;
	}
	ctx.scene = bzalloc(sizeof(struct imp_scene));
	ctx.scene->root_node = IMP_NONE;
	ctx.scene->source_path = imp_join_path(NULL, path);

	/* base dir with trailing slash */
	{
		const char *p = ctx.scene->source_path;
		const char *slash = strrchr(p, '/');
		if (slash)
			ctx.base_dir = bstrdup_n(p, (size_t)(slash - p + 1));
		else
			ctx.base_dir = bstrdup("");
	}

	const char *ext = os_get_path_extension(path);
	bool ok = false;
	if (!os_file_exists(ctx.scene->source_path)) {
		imp_fail(&ctx, "file not found: %s", path);
	} else if (ext && (astrcmpi(ext, ".gltf") == 0 || astrcmpi(ext, ".glb") == 0)) {
		ok = imp_load_gltf(&ctx, ctx.scene->source_path);
	} else if (ext && astrcmpi(ext, ".obj") == 0) {
		ok = imp_load_obj(&ctx, ctx.scene->source_path);
	} else {
		imp_fail(&ctx, "unsupported file type '%s' (supported: .gltf .glb .obj)", ext ? ext : "");
	}

	if (ok && imp_cancelled(&ctx)) {
		imp_fail(&ctx, "cancelled");
		ok = false;
	}

	if (ok) {
		apply_root_transform(&ctx);
		struct imp_scene *s = ctx.scene;
		for (size_t i = 0; i < s->num_meshes; i++)
			for (size_t j = 0; j < s->meshes[i].num_prims; j++) {
				s->stats.triangles += s->meshes[i].prims[j].num_indices / 3;
				s->stats.vertices += s->meshes[i].prims[j].num_verts;
			}
		s->stats.total_ms = imp_now_ms() - t0;
		if (ctx.warnings.len)
			s->warnings = bstrdup(ctx.warnings.array);
		IMP_LOG(LOG_INFO,
			"loaded %s (%s): %llu tris, %llu verts, %zu meshes, %zu materials, %zu images, "
			"%zu nodes, %zu animations in %.1f ms (parse %.1f, geometry %.1f, images %.1f)",
			path, s->format ? s->format : "?", (unsigned long long)s->stats.triangles,
			(unsigned long long)s->stats.vertices, s->num_meshes, s->num_materials, s->num_images,
			s->num_nodes, s->num_animations, s->stats.total_ms, s->stats.parse_ms, s->stats.geometry_ms,
			s->stats.images_ms);
	} else {
		if (!ctx.error)
			ctx.error = bstrdup("unknown error");
		IMP_LOG(LOG_WARNING, "failed to load %s: %s", path, ctx.error);
		imp_scene_free(ctx.scene);
		ctx.scene = NULL;
	}

	dstr_free(&ctx.warnings);
	bfree(ctx.base_dir);
	if (error)
		*error = ctx.error;
	else
		bfree(ctx.error);
	return ctx.scene;
}

struct imp_scene *imp_load_file(const char *path, const struct imp_options *opt, char **error)
{
	return imp_load_file_ex(path, opt, error, NULL);
}
