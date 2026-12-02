#include "asset.h"
#include <obs-module.h>
#include <ctype.h>
#include "scene/scene.h"
#include "scene/m3d-math.h"
#include <util/darray.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/bmem.h>

/* a cached model nobody uses is freed after this long (an undo / re-add within it does not reload) */
#define M3D_ASSET_IDLE_NS (30ULL * 1000000000ULL)

/* ---- loader registry ---- */

struct loader {
	char ext[16];
	m3d_asset_loader_fn fn;
};

static DARRAY(struct loader) loaders;
static struct dstr exts_str;

void m3d_asset_register_loader(const char *exts, m3d_asset_loader_fn fn)
{
	if (!exts || !fn)
		return;
	const char *p = exts;
	while (*p) {
		const char *e = strchr(p, ';');
		size_t len = e ? (size_t)(e - p) : strlen(p);
		if (len > 0 && len < 16) {
			struct loader l = {{0}, fn};
			for (size_t i = 0; i < len; i++)
				l.ext[i] = (char)tolower((unsigned char)p[i]);
			bool replaced = false;
			for (size_t i = 0; i < loaders.num; i++)
				if (strcmp(loaders.array[i].ext, l.ext) == 0) {
					loaders.array[i].fn = fn;
					replaced = true;
				}
			if (!replaced) {
				da_push_back(loaders, &l);
				if (exts_str.len)
					dstr_cat(&exts_str, ";");
				dstr_cat(&exts_str, l.ext);
			}
		}
		p += len;
		if (*p == ';')
			p++;
	}
}

const char *m3d_asset_supported_exts(void)
{
	return exts_str.array ? exts_str.array : "";
}

static m3d_asset_loader_fn find_loader(const char *path)
{
	const char *dot = strrchr(path, '.');
	if (!dot)
		return NULL;
	char ext[16] = {0};
	for (size_t i = 0; i < 15 && dot[1 + i]; i++)
		ext[i] = (char)tolower((unsigned char)dot[1 + i]);
	for (size_t i = 0; i < loaders.num; i++)
		if (strcmp(loaders.array[i].ext, ext) == 0)
			return loaders.array[i].fn;
	return NULL;
}

/* ---- create / free ---- */

m3d_asset *m3d_asset_create(void)
{
	m3d_asset *a = bzalloc(sizeof(*a));
	a->refs = 1;
	return a;
}

void m3d_material_init_asset(struct m3d_asset_material *m)
{
	memset(m, 0, sizeof(*m));
	m->base_color[0] = m->base_color[1] = m->base_color[2] = m->base_color[3] = 1.0f;
	m->base_tex = m->mr_tex = m->normal_tex = m->emissive_tex = -1;
	m->metallic = 0.0f; /* glTF default is 1, but most OBJ/STL-like content looks better at 0 */
	m->roughness = 0.6f;
	m->normal_scale = 1.0f;
	m->alpha_cutoff = 0.5f;
}

static void free_gpu(m3d_asset *a)
{
	for (uint32_t i = 0; i < a->num_meshes; i++) {
		gs_vertexbuffer_destroy(a->meshes[i].vb);
		gs_indexbuffer_destroy(a->meshes[i].ib);
		a->meshes[i].vb = NULL;
		a->meshes[i].ib = NULL;
	}
	for (uint32_t i = 0; i < a->num_textures; i++) {
		gs_texture_destroy(a->textures[i].tex);
		a->textures[i].tex = NULL;
	}
	a->gpu_ready = false;
}

void m3d_asset_free(m3d_asset *a)
{
	if (!a)
		return;
	bool gpu = false;
	for (uint32_t i = 0; i < a->num_meshes && !gpu; i++)
		gpu = a->meshes[i].vb || a->meshes[i].ib;
	for (uint32_t i = 0; i < a->num_textures && !gpu; i++)
		gpu = a->textures[i].tex != NULL;
	if (gpu) {
		obs_enter_graphics();
		free_gpu(a);
		obs_leave_graphics();
	}
	for (uint32_t i = 0; i < a->num_meshes; i++) {
		struct m3d_mesh *m = &a->meshes[i];
		bfree(m->name);
		bfree(m->verts);
		bfree(m->indices);
		bfree(m->subs);
	}
	bfree(a->meshes);
	for (uint32_t i = 0; i < a->num_materials; i++)
		bfree(a->materials[i].name);
	bfree(a->materials);
	for (uint32_t i = 0; i < a->num_textures; i++) {
		struct m3d_texture *t = &a->textures[i];
		bfree(t->path);
		bfree(t->data);
		bfree(t->mime);
		bfree(t->rgba);
		bfree(t->mips);
	}
	bfree(a->textures);
	for (uint32_t i = 0; i < a->num_nodes; i++)
		bfree(a->nodes[i].name);
	bfree(a->nodes);
	bfree(a->path);
	bfree(a);
}

void m3d_asset_addref(m3d_asset *a)
{
	if (a)
		os_atomic_inc_long(&a->refs);
}

void m3d_asset_release(m3d_asset *a)
{
	if (a && os_atomic_dec_long(&a->refs) == 0)
		m3d_asset_free(a);
}

/* ---- helpers ---- */

void m3d_asset_compute_normals(struct m3d_mesh *mesh)
{
	bool missing = false;
	for (uint32_t i = 0; i < mesh->num_verts && !missing; i++) {
		const float *n = mesh->verts[i].normal;
		missing = n[0] == 0.0f && n[1] == 0.0f && n[2] == 0.0f;
	}
	if (!missing)
		return;
	for (uint32_t t = 0; t + 2 < mesh->num_indices; t += 3) {
		uint32_t i0 = mesh->indices[t], i1 = mesh->indices[t + 1], i2 = mesh->indices[t + 2];
		if (i0 >= mesh->num_verts || i1 >= mesh->num_verts || i2 >= mesh->num_verts)
			continue;
		const float *a = mesh->verts[i0].pos, *b = mesh->verts[i1].pos, *c = mesh->verts[i2].pos;
		float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
		float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
		float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
		uint32_t ids[3] = {i0, i1, i2};
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 3; j++)
				mesh->verts[ids[k]].normal[j] += n[j];
	}
	for (uint32_t i = 0; i < mesh->num_verts; i++) {
		float *n = mesh->verts[i].normal;
		float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (l > 1e-20f) {
			n[0] /= l, n[1] /= l, n[2] /= l;
		} else {
			n[0] = 0, n[1] = 1, n[2] = 0;
		}
	}
}

void m3d_asset_compute_tangents(struct m3d_mesh *mesh)
{
	uint32_t nv = mesh->num_verts;
	float *tan = bzalloc(sizeof(float) * 6 * nv); /* tangent xyz + bitangent xyz */
	for (uint32_t t = 0; t + 2 < mesh->num_indices; t += 3) {
		uint32_t id[3] = {mesh->indices[t], mesh->indices[t + 1], mesh->indices[t + 2]};
		if (id[0] >= nv || id[1] >= nv || id[2] >= nv)
			continue;
		const struct m3d_vertex *v0 = &mesh->verts[id[0]], *v1 = &mesh->verts[id[1]], *v2 = &mesh->verts[id[2]];
		float e1[3], e2[3];
		for (int j = 0; j < 3; j++) {
			e1[j] = v1->pos[j] - v0->pos[j];
			e2[j] = v2->pos[j] - v0->pos[j];
		}
		float du1 = v1->uv[0] - v0->uv[0], dv1 = v1->uv[1] - v0->uv[1];
		float du2 = v2->uv[0] - v0->uv[0], dv2 = v2->uv[1] - v0->uv[1];
		float det = du1 * dv2 - du2 * dv1;
		if (fabsf(det) < 1e-20f)
			continue;
		float r = 1.0f / det;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 3; j++) {
				tan[id[k] * 6 + j] += (e1[j] * dv2 - e2[j] * dv1) * r;
				tan[id[k] * 6 + 3 + j] += (e2[j] * du1 - e1[j] * du2) * r;
			}
	}
	for (uint32_t i = 0; i < nv; i++) {
		float *n = mesh->verts[i].normal, *tt = &tan[i * 6], *bb = &tan[i * 6 + 3];
		float d = n[0] * tt[0] + n[1] * tt[1] + n[2] * tt[2];
		float x = tt[0] - n[0] * d, y = tt[1] - n[1] * d, z = tt[2] - n[2] * d;
		float l = sqrtf(x * x + y * y + z * z);
		if (l < 1e-20f) {
			/* any perpendicular */
			if (fabsf(n[0]) < 0.9f)
				x = 0, y = -n[2], z = n[1];
			else
				x = n[2], y = 0, z = -n[0];
			l = sqrtf(x * x + y * y + z * z);
			if (l < 1e-20f)
				l = 1, x = 1;
		}
		x /= l, y /= l, z /= l;
		float cx = n[1] * z - n[2] * y, cy = n[2] * x - n[0] * z, cz = n[0] * y - n[1] * x;
		float w = (cx * bb[0] + cy * bb[1] + cz * bb[2]) < 0.0f ? -1.0f : 1.0f;
		float *o = mesh->verts[i].tangent;
		o[0] = x, o[1] = y, o[2] = z, o[3] = w;
	}
	bfree(tan);
	mesh->has_tangents = true;
}

static void node_world(m3d_asset *a, uint32_t i, int depth, uint8_t *done)
{
	struct m3d_asset_node *n = &a->nodes[i];
	if (done[i] || depth > 256)
		return;
	struct vec3 pos, scale;
	struct quat q;
	vec3_set(&pos, n->translation[0], n->translation[1], n->translation[2]);
	vec3_set(&scale, n->scale[0], n->scale[1], n->scale[2]);
	m3d_quat_set(&q, n->rotation[0], n->rotation[1], n->rotation[2], n->rotation[3]);
	if (quat_dot(&q, &q) < 1e-12f)
		quat_identity(&q);
	quat_norm(&q, &q);
	struct matrix4 l, w;
	m3d_trs(&l, &pos, &q, &scale);
	if (n->parent >= 0 && (uint32_t)n->parent < a->num_nodes && (uint32_t)n->parent != i) {
		done[i] = 2; /* in progress: breaks cycles */
		node_world(a, (uint32_t)n->parent, depth + 1, done);
		struct matrix4 pw;
		memcpy(&pw, a->nodes[n->parent].world, sizeof(pw));
		matrix4_mul(&w, &l, &pw);
	} else {
		w = l;
	}
	memcpy(n->world, &w, sizeof(w));
	done[i] = 1;
}

void m3d_asset_finalize(m3d_asset *a)
{
	float amn[3] = {1e30f, 1e30f, 1e30f}, amx[3] = {-1e30f, -1e30f, -1e30f};
	for (uint32_t i = 0; i < a->num_meshes; i++) {
		struct m3d_mesh *m = &a->meshes[i];
		if (!m->num_subs && m->num_indices) {
			m->subs = bzalloc(sizeof(*m->subs));
			m->num_subs = 1;
			m->subs[0].num_indices = m->num_indices;
			m->subs[0].material = a->num_materials ? 0 : -1;
		}
		m3d_asset_compute_normals(m);
		float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
		for (uint32_t v = 0; v < m->num_verts; v++)
			for (int j = 0; j < 3; j++) {
				mn[j] = fminf(mn[j], m->verts[v].pos[j]);
				mx[j] = fmaxf(mx[j], m->verts[v].pos[j]);
			}
		if (!m->num_verts)
			memset(mn, 0, sizeof(mn)), memset(mx, 0, sizeof(mx));
		memcpy(m->aabb_min, mn, sizeof(mn));
		memcpy(m->aabb_max, mx, sizeof(mx));
	}
	/* normal maps need tangents */
	for (uint32_t i = 0; i < a->num_meshes; i++) {
		struct m3d_mesh *m = &a->meshes[i];
		if (m->has_tangents)
			continue;
		bool needs = false;
		for (uint32_t s = 0; s < m->num_subs && !needs; s++) {
			int mi = m->subs[s].material;
			needs = mi >= 0 && (uint32_t)mi < a->num_materials && a->materials[mi].normal_tex >= 0;
		}
		if (needs)
			m3d_asset_compute_tangents(m);
	}
	if (a->num_nodes) {
		uint8_t *done = bzalloc(a->num_nodes);
		for (uint32_t i = 0; i < a->num_nodes; i++)
			node_world(a, i, 0, done);
		bfree(done);
		for (uint32_t i = 0; i < a->num_nodes; i++) {
			int mi = a->nodes[i].mesh;
			if (mi < 0 || (uint32_t)mi >= a->num_meshes)
				continue;
			struct vec3 wmn, wmx;
			m3d_aabb_xform(&wmn, &wmx, a->meshes[mi].aabb_min, a->meshes[mi].aabb_max,
				       (struct matrix4 *)a->nodes[i].world);
			for (int j = 0; j < 3; j++) {
				amn[j] = fminf(amn[j], wmn.ptr[j]);
				amx[j] = fmaxf(amx[j], wmx.ptr[j]);
			}
		}
	} else {
		for (uint32_t i = 0; i < a->num_meshes; i++)
			for (int j = 0; j < 3; j++) {
				amn[j] = fminf(amn[j], a->meshes[i].aabb_min[j]);
				amx[j] = fmaxf(amx[j], a->meshes[i].aabb_max[j]);
			}
	}
	if (amn[0] > amx[0]) {
		memset(amn, 0, sizeof(amn));
		memset(amx, 0, sizeof(amx));
	}
	memcpy(a->aabb_min, amn, sizeof(amn));
	memcpy(a->aabb_max, amx, sizeof(amx));
}

/* CPU mip chain (box filter) for 4-byte formats. libobs GS_BUILD_MIPMAPS with initial data passes only level 0
 * to CreateTexture2D(MipLevels = 0), which makes the driver read past the array and crash. */
static uint8_t *build_mips(const uint8_t *px, uint32_t w, uint32_t h, uint32_t *levels)
{
	uint32_t n = 1, tw = w, th = h;
	size_t total = 0;
	while (tw > 1 || th > 1) {
		tw = tw > 1 ? tw / 2 : 1;
		th = th > 1 ? th / 2 : 1;
		total += (size_t)tw * th * 4;
		n++;
	}
	*levels = n;
	if (n <= 1)
		return NULL;
	uint8_t *out = bmalloc(total);
	const uint8_t *src = px;
	uint32_t sw = w, sh = h;
	uint8_t *dst = out;
	for (uint32_t l = 1; l < n; l++) {
		uint32_t dw = sw > 1 ? sw / 2 : 1, dh = sh > 1 ? sh / 2 : 1;
		for (uint32_t y = 0; y < dh; y++) {
			uint32_t y0 = y * 2 < sh ? y * 2 : sh - 1, y1 = y * 2 + 1 < sh ? y * 2 + 1 : y0;
			const uint8_t *r0 = src + (size_t)y0 * sw * 4, *r1 = src + (size_t)y1 * sw * 4;
			uint8_t *o = dst + (size_t)y * dw * 4;
			for (uint32_t x = 0; x < dw; x++) {
				uint32_t x0 = x * 2 < sw ? x * 2 : sw - 1, x1 = x * 2 + 1 < sw ? x * 2 + 1 : x0;
				for (int c = 0; c < 4; c++)
					o[x * 4 + c] = (uint8_t)((r0[x0 * 4 + c] + r0[x1 * 4 + c] + r1[x0 * 4 + c] +
								  r1[x1 * 4 + c] + 2) >> 2);
			}
		}
		src = dst;
		dst += (size_t)dw * dh * 4;
		sw = dw;
		sh = dh;
	}
	return out;
}

static bool fmt_is_4byte(enum gs_color_format f)
{
	return f == GS_RGBA || f == GS_BGRA || f == GS_BGRX || f == GS_RGBA_UNORM || f == GS_BGRA_UNORM ||
	       f == GS_BGRX_UNORM;
}

/* creates a texture from level 0 + optional packed mips (graphics thread) */
static gs_texture_t *create_tex(uint32_t w, uint32_t h, enum gs_color_format fmt, const uint8_t *px, const uint8_t *mips,
				uint32_t levels)
{
	if (!mips || levels <= 1) {
		const uint8_t *d = px;
		return gs_texture_create(w, h, fmt, 1, &d, 0);
	}
	const uint8_t **data = bmalloc(sizeof(uint8_t *) * levels);
	data[0] = px;
	const uint8_t *p = mips;
	uint32_t lw = w, lh = h;
	for (uint32_t l = 1; l < levels; l++) {
		lw = lw > 1 ? lw / 2 : 1;
		lh = lh > 1 ? lh / 2 : 1;
		data[l] = p;
		p += (size_t)lw * lh * 4;
	}
	gs_texture_t *t = gs_texture_create(w, h, fmt, levels, data, 0);
	bfree((void *)data);
	return t;
}

/* CPU decode of textures (any thread) so the graphics thread only uploads */
static void decode_textures(m3d_asset *a)
{
	for (uint32_t i = 0; i < a->num_textures; i++) {
		struct m3d_texture *t = &a->textures[i];
		if (t->rgba && !t->mips && !t->failed && t->width && t->height &&
		    fmt_is_4byte(t->gs_format ? (enum gs_color_format)t->gs_format : GS_RGBA))
			t->mips = build_mips(t->rgba, t->width, t->height, &t->num_levels);
	}
	for (uint32_t i = 0; i < a->num_textures; i++) {
		struct m3d_texture *t = &a->textures[i];
		if (t->rgba || t->failed)
			continue;
		char *file = NULL;
		if (t->data && t->data_size) {
			const char *ext = "png";
			if (t->mime && strstr(t->mime, "jpeg"))
				ext = "jpg";
			else if (t->mime && strstr(t->mime, "webp"))
				ext = "webp";
			struct dstr name = {0};
			dstr_printf(&name, "texcache/%08x_%u.%s", (uint32_t)(uintptr_t)t ^ (uint32_t)os_gettime_ns(), i, ext);
			file = obs_module_config_path(name.array);
			dstr_free(&name);
			char *dir = obs_module_config_path("texcache");
			os_mkdirs(dir);
			bfree(dir);
			FILE *f = os_fopen(file, "wb");
			if (f) {
				fwrite(t->data, 1, t->data_size, f);
				fclose(f);
			}
		}
		const char *src = file ? file : t->path;
		enum gs_color_format fmt = GS_RGBA;
		uint32_t cx = 0, cy = 0;
		uint8_t *px = src ? gs_create_texture_file_data(src, &fmt, &cx, &cy) : NULL;
		if (file) {
			os_unlink(file);
			bfree(file);
		}
		/* the encoded bytes are only needed for this decode */
		bfree(t->data);
		t->data = NULL;
		t->data_size = 0;
		if (!px || !cx || !cy) {
			bfree(px);
			t->failed = true;
			if (src)
				blog(LOG_WARNING, "[myobs-3d] texture could not be decoded: %s", t->path ? t->path : "(embedded)");
			continue;
		}
		t->rgba = px;
		t->width = cx;
		t->height = cy;
		t->gs_format = fmt;
		if (fmt_is_4byte(fmt))
			t->mips = build_mips(px, cx, cy, &t->num_levels);
	}
}

m3d_asset *m3d_asset_load(const char *path, char **err)
{
	if (err)
		*err = NULL;
	m3d_asset_loader_fn fn = path ? find_loader(path) : NULL;
	m3d_asset *a = NULL;
	char *e = NULL;
	if (fn)
		a = fn(path, &e);
	else
		e = bstrdup("no loader for this file type");
	if (!a) {
		blog(LOG_WARNING, "[myobs-3d] could not load '%s': %s", path ? path : "", e ? e : "unknown error");
		a = m3d_asset_create_primitive(M3D_PRIM_CUBE, 1);
		a->is_placeholder = true;
	}
	if (err)
		*err = e;
	else
		bfree(e);
	if (!a->path && path)
		a->path = bstrdup(path);
	m3d_asset_finalize(a);
	decode_textures(a);
	return a;
}

/* ---- GPU ---- */

void m3d_asset_upload(m3d_asset *a)
{
	if (!a || a->gpu_ready)
		return;
	for (uint32_t i = 0; i < a->num_meshes; i++) {
		struct m3d_mesh *m = &a->meshes[i];
		if (m->vb || !m->num_verts || !m->num_indices)
			continue;
		struct gs_vb_data *vd = gs_vbdata_create();
		vd->num = m->num_verts;
		vd->points = bmalloc(sizeof(struct vec3) * m->num_verts);
		vd->normals = bmalloc(sizeof(struct vec3) * m->num_verts);
		vd->num_tex = 2;
		vd->tvarray = bzalloc(sizeof(struct gs_tvertarray) * 2);
		vd->tvarray[0].width = 2;
		vd->tvarray[0].array = bmalloc(sizeof(struct vec2) * m->num_verts);
		vd->tvarray[1].width = 4;
		vd->tvarray[1].array = bmalloc(sizeof(struct vec4) * m->num_verts);
		struct vec2 *uv = vd->tvarray[0].array;
		struct vec4 *tg = vd->tvarray[1].array;
		for (uint32_t v = 0; v < m->num_verts; v++) {
			const struct m3d_vertex *s = &m->verts[v];
			vec3_set(&vd->points[v], s->pos[0], s->pos[1], s->pos[2]);
			vec3_set(&vd->normals[v], s->normal[0], s->normal[1], s->normal[2]);
			vec2_set(&uv[v], s->uv[0], s->uv[1]);
			if (m->has_tangents)
				vec4_set(&tg[v], s->tangent[0], s->tangent[1], s->tangent[2], s->tangent[3]);
			else
				vec4_zero(&tg[v]);
		}
		m->vb = gs_vertexbuffer_create(vd, 0);
		uint32_t *idx = bmemdup(m->indices, sizeof(uint32_t) * m->num_indices);
		for (uint32_t k = 0; k < m->num_indices; k++)
			if (idx[k] >= m->num_verts)
				idx[k] = 0;
		m->ib = gs_indexbuffer_create(GS_UNSIGNED_LONG, idx, m->num_indices, 0);
	}
	for (uint32_t i = 0; i < a->num_textures; i++) {
		struct m3d_texture *t = &a->textures[i];
		if (t->tex || !t->rgba || !t->width || !t->height)
			continue;
		enum gs_color_format fmt = t->gs_format ? (enum gs_color_format)t->gs_format : GS_RGBA;
		t->tex = create_tex(t->width, t->height, fmt, t->rgba, t->mips, t->num_levels);
		if (!t->tex)
			t->failed = true;
		/* libobs keeps its own copy of the levels (device rebuild) and nothing re-uploads an asset:
		 * the decoded pixels and the CPU mip chain are not needed any more */
		bfree(t->rgba);
		bfree(t->mips);
		t->rgba = NULL;
		t->mips = NULL;
		bfree(t->data);
		t->data = NULL;
		t->data_size = 0;
	}
	a->gpu_ready = true;
}

/* ---- cache ---- */

struct cache_entry {
	char *key;
	m3d_asset *asset; /* NULL while loading */
	bool loading;
	uint64_t idle_since; /* ns: only the cache holds the asset since then (0 = in use) */
};

static pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER;
static DARRAY(struct cache_entry) cache;

struct tex_entry {
	char *path;
	gs_texture_t *tex;
};
static DARRAY(struct tex_entry) tex_cache;

static struct cache_entry *cache_find(const char *key)
{
	for (size_t i = 0; i < cache.num; i++)
		if (strcmp(cache.array[i].key, key) == 0)
			return &cache.array[i];
	return NULL;
}

m3d_asset *m3d_asset_cache_get(const char *path)
{
	if (!path || !*path)
		return NULL;
	pthread_mutex_lock(&cache_mutex);
	struct cache_entry *e = cache_find(path);
	if (e && e->asset) {
		m3d_asset *a = e->asset;
		e->idle_since = 0;
		m3d_asset_addref(a);
		pthread_mutex_unlock(&cache_mutex);
		return a;
	}
	pthread_mutex_unlock(&cache_mutex);

	m3d_asset *a = m3d_asset_load(path, NULL);

	pthread_mutex_lock(&cache_mutex);
	e = cache_find(path);
	if (e && e->asset) { /* someone else finished first */
		m3d_asset *other = e->asset;
		e->idle_since = 0;
		m3d_asset_addref(other);
		pthread_mutex_unlock(&cache_mutex);
		m3d_asset_release(a);
		return other;
	}
	if (!e) {
		struct cache_entry ne = {bstrdup(path), NULL, false, 0};
		e = da_push_back_new(cache);
		*e = ne;
	}
	e->asset = a;
	e->loading = false;
	m3d_asset_addref(a); /* cache ref */
	pthread_mutex_unlock(&cache_mutex);
	return a;
}

static void *load_thread(void *param)
{
	char *path = param;
	os_set_thread_name("myobs-3d: asset load");
	m3d_asset *a = m3d_asset_cache_get(path);
	m3d_asset_release(a);
	bfree(path);
	return NULL;
}

m3d_asset *m3d_asset_cache_get_async(const char *path)
{
	if (!path || !*path)
		return NULL;
	pthread_mutex_lock(&cache_mutex);
	struct cache_entry *e = cache_find(path);
	if (e && e->asset) {
		m3d_asset *a = e->asset;
		e->idle_since = 0;
		m3d_asset_addref(a);
		pthread_mutex_unlock(&cache_mutex);
		return a;
	}
	if (!e) {
		e = da_push_back_new(cache);
		e->key = bstrdup(path);
		e->loading = true;
		pthread_t th;
		if (pthread_create(&th, NULL, load_thread, bstrdup(path)) == 0)
			pthread_detach(th);
	}
	pthread_mutex_unlock(&cache_mutex);
	return NULL;
}

m3d_asset *m3d_asset_cache_primitive(int prim, int segments)
{
	char key[64];
	snprintf(key, sizeof(key), "prim:%s:%d", m3d_primitive_name(prim), segments);
	pthread_mutex_lock(&cache_mutex);
	struct cache_entry *e = cache_find(key);
	m3d_asset *a = NULL;
	if (e && e->asset) {
		a = e->asset;
	} else {
		a = m3d_asset_create_primitive(prim, segments);
		m3d_asset_finalize(a);
		a->path = bstrdup(key);
		e = da_push_back_new(cache);
		e->key = bstrdup(key);
		e->asset = a; /* the cache keeps the creation ref */
	}
	m3d_asset_addref(a);
	pthread_mutex_unlock(&cache_mutex);
	return a;
}

void m3d_asset_cache_trim(void)
{
	static uint64_t last;
	uint64_t now = os_gettime_ns();
	if (now - last < 1000000000ULL)
		return;
	last = now;
	m3d_asset_cache_trim_now(now);
}

size_t m3d_asset_cache_models(void)
{
	size_t n = 0;
	pthread_mutex_lock(&cache_mutex);
	for (size_t i = 0; i < cache.num; i++)
		if (cache.array[i].asset && strncmp(cache.array[i].key, "prim:", 5) != 0)
			n++;
	pthread_mutex_unlock(&cache_mutex);
	return n;
}

void m3d_asset_cache_trim_now(uint64_t now)
{
	m3d_asset *drop[16];
	size_t n = 0;
	pthread_mutex_lock(&cache_mutex);
	for (size_t i = cache.num; i-- > 0 && n < 16;) {
		struct cache_entry *e = &cache.array[i];
		if (!e->asset || e->loading || strncmp(e->key, "prim:", 5) == 0)
			continue;
		/* every other reference is taken under cache_mutex (get) or from a live holder */
		if (os_atomic_load_long(&e->asset->refs) > 1) {
			e->idle_since = 0;
			continue;
		}
		if (!e->idle_since) {
			e->idle_since = now;
			continue;
		}
		if (now < e->idle_since || now - e->idle_since < M3D_ASSET_IDLE_NS)
			continue;
		drop[n++] = e->asset;
		bfree(e->key);
		da_erase(cache, i);
	}
	pthread_mutex_unlock(&cache_mutex);
	for (size_t i = 0; i < n; i++) {
		blog(LOG_INFO, "[myobs-3d] unused model freed: %s", drop[i]->path ? drop[i]->path : "");
		m3d_asset_release(drop[i]);
	}
}

void m3d_asset_cache_invalidate(const char *path)
{
	if (!path)
		return;
	pthread_mutex_lock(&cache_mutex);
	for (size_t i = 0; i < cache.num; i++) {
		if (strcmp(cache.array[i].key, path) == 0 && !cache.array[i].loading) {
			m3d_asset_release(cache.array[i].asset);
			bfree(cache.array[i].key);
			da_erase(cache, i);
			break;
		}
	}
	pthread_mutex_unlock(&cache_mutex);
}

gs_texture_t *m3d_texture_cache_get(const char *path)
{
	if (!path || !*path)
		return NULL;
	for (size_t i = 0; i < tex_cache.num; i++)
		if (strcmp(tex_cache.array[i].path, path) == 0)
			return tex_cache.array[i].tex;
	enum gs_color_format fmt = GS_RGBA;
	uint32_t cx = 0, cy = 0;
	uint8_t *px = gs_create_texture_file_data(path, &fmt, &cx, &cy);
	gs_texture_t *tex = NULL;
	if (px && cx && cy) {
		uint32_t levels = 1;
		uint8_t *mips = fmt_is_4byte(fmt) ? build_mips(px, cx, cy, &levels) : NULL;
		tex = create_tex(cx, cy, fmt, px, mips, levels);
		bfree(mips);
	} else {
		blog(LOG_WARNING, "[myobs-3d] texture could not be loaded: %s", path);
	}
	bfree(px);
	struct tex_entry te = {bstrdup(path), tex};
	da_push_back(tex_cache, &te); /* also caches failures so we do not retry each frame */
	return tex;
}

void m3d_texture_cache_clear(void)
{
	if (!tex_cache.num)
		return;
	size_t n = tex_cache.num;
	for (size_t i = 0; i < n; i++) {
		gs_texture_destroy(tex_cache.array[i].tex);
		bfree(tex_cache.array[i].path);
	}
	da_free(tex_cache);
	blog(LOG_INFO, "[myobs-3d] %zu cached image textures freed (no 3D scene on screen)", n);
}

void m3d_asset_cache_free(void)
{
	pthread_mutex_lock(&cache_mutex);
	for (size_t i = 0; i < cache.num; i++) {
		m3d_asset_release(cache.array[i].asset);
		bfree(cache.array[i].key);
	}
	da_free(cache);
	pthread_mutex_unlock(&cache_mutex);
	if (tex_cache.num) {
		obs_enter_graphics();
		for (size_t i = 0; i < tex_cache.num; i++) {
			gs_texture_destroy(tex_cache.array[i].tex);
			bfree(tex_cache.array[i].path);
		}
		obs_leave_graphics();
	}
	da_free(tex_cache);
	da_free(loaders);
	dstr_free(&exts_str);
}
