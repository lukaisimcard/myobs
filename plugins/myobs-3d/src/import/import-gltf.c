/* myobs-3d import: glTF 2.0 (.gltf + .bin + images, .glb) via cgltf */
#include "import-internal.h"

#include <util/platform.h>
#include <string.h>
#include <math.h>

#define CGLTF_IMPLEMENTATION
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4100 4244 4267 4456 4701 4996)
#endif
#include "../../deps/cgltf/cgltf.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

/* ------------------------------------------------------------------ */
/* file io with UTF-8 paths (cgltf's default uses fopen, ANSI on Windows) */

static cgltf_result file_read(const struct cgltf_memory_options *mem, const struct cgltf_file_options *fo,
			      const char *path, cgltf_size *size, void **data)
{
	UNUSED_PARAMETER(mem);
	UNUSED_PARAMETER(fo);
	FILE *f = os_fopen(path, "rb");
	if (!f)
		return cgltf_result_file_not_found;
	int64_t len = os_fgetsize(f);
	if (len < 0) {
		fclose(f);
		return cgltf_result_io_error;
	}
	void *buf = bmalloc((size_t)len + 1);
	size_t got = fread(buf, 1, (size_t)len, f);
	fclose(f);
	if (got != (size_t)len) {
		bfree(buf);
		return cgltf_result_io_error;
	}
	*size = (cgltf_size)len;
	*data = buf;
	return cgltf_result_success;
}

static void file_release(const struct cgltf_memory_options *mem, const struct cgltf_file_options *fo, void *data)
{
	UNUSED_PARAMETER(mem);
	UNUSED_PARAMETER(fo);
	bfree(data);
}

static void *mem_alloc(void *user, cgltf_size size)
{
	UNUSED_PARAMETER(user);
	return bmalloc(size ? size : 1);
}

static void mem_free(void *user, void *ptr)
{
	UNUSED_PARAMETER(user);
	bfree(ptr);
}

static const char *result_str(cgltf_result r)
{
	switch (r) {
	case cgltf_result_success:
		return "success";
	case cgltf_result_data_too_short:
		return "data too short (truncated file?)";
	case cgltf_result_unknown_format:
		return "unknown format (not glTF)";
	case cgltf_result_invalid_json:
		return "invalid JSON";
	case cgltf_result_invalid_gltf:
		return "invalid glTF";
	case cgltf_result_invalid_options:
		return "invalid options";
	case cgltf_result_file_not_found:
		return "file not found (missing .bin or image?)";
	case cgltf_result_io_error:
		return "I/O error";
	case cgltf_result_out_of_memory:
		return "out of memory";
	case cgltf_result_legacy_gltf:
		return "glTF 1.0 is not supported (convert to glTF 2.0)";
	default:
		return "error";
	}
}

/* ------------------------------------------------------------------ */

#define IDX(arr, ptr) ((ptr) ? (int)((ptr) - (arr)) : IMP_NONE)

static enum imp_wrap conv_wrap(cgltf_int w)
{
	switch (w) {
	case 33071:
		return IMP_WRAP_CLAMP;
	case 33648:
		return IMP_WRAP_MIRROR;
	default:
		return IMP_WRAP_REPEAT;
	}
}

static void conv_tex_view(cgltf_data *d, const cgltf_texture_view *v, struct imp_tex_ref *out, struct imp_ctx *ctx,
			  const char *what)
{
	imp_tex_ref_init(out);
	if (!v->texture)
		return;
	out->texture = IDX(d->textures, v->texture);
	out->texcoord = v->texcoord;
	out->scale = v->scale;
	if (v->has_transform) {
		out->has_transform = true;
		out->offset[0] = v->transform.offset[0];
		out->offset[1] = v->transform.offset[1];
		out->uv_scale[0] = v->transform.scale[0];
		out->uv_scale[1] = v->transform.scale[1];
		out->rotation = v->transform.rotation;
		if (v->transform.has_texcoord)
			out->texcoord = v->transform.texcoord;
	}
	if (out->texcoord != 0)
		imp_warn(ctx, "%s texture uses TEXCOORD_%d, only TEXCOORD_0 is supported", what, out->texcoord);
}

static void mark_srgb(struct imp_scene *s, const struct imp_tex_ref *r)
{
	if (r->texture == IMP_NONE || r->texture >= (int)s->num_textures)
		return;
	int img = s->textures[r->texture].image;
	if (img != IMP_NONE && img < (int)s->num_images)
		s->images[img].srgb = true;
}

static bool load_materials(struct imp_ctx *ctx, cgltf_data *d)
{
	struct imp_scene *s = ctx->scene;
	s->num_materials = d->materials_count;
	s->materials = bzalloc(sizeof(struct imp_material) * (d->materials_count ? d->materials_count : 1));
	for (size_t i = 0; i < d->materials_count; i++) {
		const cgltf_material *src = &d->materials[i];
		struct imp_material *m = &s->materials[i];
		imp_material_init(m);
		m->name = imp_strdup(src->name);
		if (src->has_pbr_metallic_roughness) {
			const cgltf_pbr_metallic_roughness *p = &src->pbr_metallic_roughness;
			memcpy(m->base_color, p->base_color_factor, sizeof(float) * 4);
			m->metallic = p->metallic_factor;
			m->roughness = p->roughness_factor;
			conv_tex_view(d, &p->base_color_texture, &m->base_color_tex, ctx, "base color");
			conv_tex_view(d, &p->metallic_roughness_texture, &m->metal_rough_tex, ctx, "metallic-roughness");
		} else if (src->has_pbr_specular_glossiness) {
			/* legacy KHR_materials_pbrSpecularGlossiness: approximate with diffuse */
			const cgltf_pbr_specular_glossiness *p = &src->pbr_specular_glossiness;
			memcpy(m->base_color, p->diffuse_factor, sizeof(float) * 4);
			m->metallic = 0.0f;
			m->roughness = 1.0f - p->glossiness_factor;
			conv_tex_view(d, &p->diffuse_texture, &m->base_color_tex, ctx, "diffuse");
			imp_warn(ctx, "material '%s' uses KHR_materials_pbrSpecularGlossiness (approximated)",
				 src->name ? src->name : "");
		}
		conv_tex_view(d, &src->normal_texture, &m->normal_tex, ctx, "normal");
		conv_tex_view(d, &src->occlusion_texture, &m->occlusion_tex, ctx, "occlusion");
		conv_tex_view(d, &src->emissive_texture, &m->emissive_tex, ctx, "emissive");
		float es = src->has_emissive_strength ? src->emissive_strength.emissive_strength : 1.0f;
		for (int k = 0; k < 3; k++)
			m->emissive[k] = src->emissive_factor[k] * es;
		switch (src->alpha_mode) {
		case cgltf_alpha_mode_mask:
			m->alpha_mode = IMP_ALPHA_MASK;
			break;
		case cgltf_alpha_mode_blend:
			m->alpha_mode = IMP_ALPHA_BLEND;
			break;
		default:
			m->alpha_mode = IMP_ALPHA_OPAQUE;
		}
		m->alpha_cutoff = src->alpha_cutoff;
		m->double_sided = src->double_sided != 0;
		m->unlit = src->unlit != 0;
		mark_srgb(s, &m->base_color_tex);
		mark_srgb(s, &m->emissive_tex);
		m->shininess = 0;
	}
	return true;
}

static bool load_textures(struct imp_ctx *ctx, cgltf_data *d)
{
	struct imp_scene *s = ctx->scene;

	s->num_images = d->images_count;
	s->images = bzalloc(sizeof(struct imp_image) * (d->images_count ? d->images_count : 1));
	ctx->image_srcs = bzalloc(sizeof(struct imp_image_src) * (d->images_count ? d->images_count : 1));
	for (size_t i = 0; i < d->images_count; i++) {
		const cgltf_image *src = &d->images[i];
		struct imp_image *img = &s->images[i];
		img->name = imp_strdup(src->name ? src->name : src->uri);
		if (src->buffer_view) {
			const cgltf_buffer_view *bv = src->buffer_view;
			const uint8_t *base = bv->data ? (const uint8_t *)bv->data
						       : (bv->buffer && bv->buffer->data
								  ? (const uint8_t *)bv->buffer->data + bv->offset
								  : NULL);
			ctx->image_srcs[i].data = base;
			ctx->image_srcs[i].size = bv->size;
			if (!base)
				imp_warn(ctx, "image %zu: buffer not loaded", i);
		} else if (src->uri && strncmp(src->uri, "data:", 5) == 0) {
			/* base64 data uri: decoded later by imp_decode_images from path==NULL + src */
			const char *comma = strchr(src->uri, ',');
			if (comma && strstr(src->uri, ";base64")) {
				const char *b64 = comma + 1;
				size_t len = strlen(b64);
				size_t size = len / 4 * 3;
				if (len >= 1 && b64[len - 1] == '=')
					size--;
				if (len >= 2 && b64[len - 2] == '=')
					size--;
				cgltf_options o = {0};
				o.memory.alloc_func = mem_alloc;
				o.memory.free_func = mem_free;
				void *out = NULL;
				if (cgltf_load_buffer_base64(&o, size, b64, &out) == cgltf_result_success) {
					/* owned by the image source, freed in imp_decode_images via pixels path */
					ctx->image_srcs[i].data = out;
					ctx->image_srcs[i].size = size;
					img->path = NULL;
					/* remember ownership: path "data:" marker */
					img->name = img->name ? img->name : bstrdup("data uri");
					/* stash owned pointer for freeing: reuse path as tag */
					img->path = bstrdup("\x01owned");
				} else {
					imp_warn(ctx, "image %zu: bad base64 data uri", i);
				}
			} else {
				imp_warn(ctx, "image %zu: unsupported data uri", i);
			}
		} else if (src->uri) {
			img->path = imp_join_path(ctx->base_dir, src->uri);
		}
	}

	s->num_textures = d->textures_count;
	s->textures = bzalloc(sizeof(struct imp_texture) * (d->textures_count ? d->textures_count : 1));
	for (size_t i = 0; i < d->textures_count; i++) {
		const cgltf_texture *src = &d->textures[i];
		struct imp_texture *t = &s->textures[i];
		t->image = IDX(d->images, src->image);
		if (t->image == IMP_NONE && src->has_basisu)
			imp_warn(ctx, "texture %zu: KTX2/Basis Universal (KHR_texture_basisu) is not supported", i);
		t->mipmaps = true;
		if (src->sampler) {
			t->wrap_s = conv_wrap(src->sampler->wrap_s);
			t->wrap_t = conv_wrap(src->sampler->wrap_t);
			t->mag_filter = src->sampler->mag_filter == 9728 ? IMP_FILTER_NEAREST : IMP_FILTER_LINEAR;
			cgltf_int mf = src->sampler->min_filter;
			t->min_filter = (mf == 9728 || mf == 9984 || mf == 9986) ? IMP_FILTER_NEAREST
										 : IMP_FILTER_LINEAR;
			t->mipmaps = !(mf == 9728 || mf == 9729);
		}
	}
	return true;
}

/* ------------------------------------------------------------------ */
/* geometry                                                            */

static float *unpack(const cgltf_accessor *acc, size_t want_comp)
{
	size_t n = cgltf_num_components(acc->type);
	if (n != want_comp)
		return NULL;
	size_t total = acc->count * n;
	float *out = bmalloc(sizeof(float) * (total ? total : 1));
	if (cgltf_accessor_unpack_floats(acc, out, total) != total) {
		bfree(out);
		return NULL;
	}
	return out;
}

static bool build_primitive(struct imp_ctx *ctx, cgltf_data *d, const cgltf_primitive *src,
			    struct imp_primitive *p, const char *mesh_name)
{
	const cgltf_accessor *pos = NULL, *nrm = NULL, *tan = NULL, *uv = NULL, *col = NULL, *jnt = NULL,
			     *wgt = NULL;
	for (size_t a = 0; a < src->attributes_count; a++) {
		const cgltf_attribute *at = &src->attributes[a];
		switch (at->type) {
		case cgltf_attribute_type_position:
			pos = at->data;
			break;
		case cgltf_attribute_type_normal:
			nrm = at->data;
			break;
		case cgltf_attribute_type_tangent:
			tan = at->data;
			break;
		case cgltf_attribute_type_texcoord:
			if (at->index == 0)
				uv = at->data;
			break;
		case cgltf_attribute_type_color:
			if (at->index == 0)
				col = at->data;
			break;
		case cgltf_attribute_type_joints:
			if (at->index == 0)
				jnt = at->data;
			break;
		case cgltf_attribute_type_weights:
			if (at->index == 0)
				wgt = at->data;
			break;
		default:
			break;
		}
	}
	p->material = IDX(d->materials, src->material);
	if (!pos || !pos->count) {
		imp_warn(ctx, "mesh '%s': primitive without POSITION skipped", mesh_name);
		return false;
	}
	if (pos->count > 0xFFFFFFF0u) {
		imp_warn(ctx, "mesh '%s': too many vertices", mesh_name);
		return false;
	}

	uint32_t nv = (uint32_t)pos->count;
	float *P = unpack(pos, 3);
	float *N = nrm && nrm->count == pos->count ? unpack(nrm, 3) : NULL;
	float *T = tan && tan->count == pos->count ? unpack(tan, 4) : NULL;
	float *UV = uv && uv->count == pos->count ? unpack(uv, 2) : NULL;
	if (!P) {
		imp_warn(ctx, "mesh '%s': could not read POSITION", mesh_name);
		return false;
	}

	p->num_verts = nv;
	p->verts = bmalloc(sizeof(struct imp_vertex) * nv);
	for (uint32_t i = 0; i < nv; i++) {
		struct imp_vertex *v = &p->verts[i];
		memcpy(v->pos, P + i * 3, sizeof(float) * 3);
		if (N)
			memcpy(v->normal, N + i * 3, sizeof(float) * 3);
		else
			v->normal[0] = v->normal[2] = 0, v->normal[1] = 1;
		if (UV)
			memcpy(v->uv, UV + i * 2, sizeof(float) * 2);
		else
			v->uv[0] = v->uv[1] = 0;
		if (T)
			memcpy(v->tangent, T + i * 4, sizeof(float) * 4);
		else
			v->tangent[0] = 1, v->tangent[1] = v->tangent[2] = 0, v->tangent[3] = 1;
	}
	p->has_tangents = T != NULL;
	bfree(P);
	bfree(N);
	bfree(T);
	bfree(UV);

	if (col && col->count == pos->count) {
		size_t nc = cgltf_num_components(col->type);
		if (nc == 3 || nc == 4) {
			p->colors = bmalloc(sizeof(uint32_t) * nv);
			for (uint32_t i = 0; i < nv; i++) {
				float c[4] = {1, 1, 1, 1};
				cgltf_accessor_read_float(col, i, c, nc);
				uint32_t r = 0;
				for (int k = 0; k < 4; k++) {
					float x = c[k] < 0 ? 0 : (c[k] > 1 ? 1 : c[k]);
					r |= (uint32_t)(x * 255.0f + 0.5f) << (k * 8);
				}
				p->colors[i] = r;
			}
		}
	}
	if (jnt && wgt && jnt->count == pos->count && wgt->count == pos->count &&
	    cgltf_num_components(jnt->type) == 4 && cgltf_num_components(wgt->type) == 4) {
		p->joints = bmalloc(sizeof(uint16_t) * 4 * nv);
		p->weights = unpack(wgt, 4);
		for (uint32_t i = 0; i < nv; i++) {
			cgltf_uint j[4] = {0};
			cgltf_accessor_read_uint(jnt, i, j, 4);
			for (int k = 0; k < 4; k++)
				p->joints[i * 4 + k] = (uint16_t)j[k];
		}
		if (!p->weights) {
			bfree(p->joints);
			p->joints = NULL;
		}
	}

	/* indices -> triangle list */
	uint32_t *idx = NULL;
	size_t ni = 0;
	if (src->indices) {
		ni = src->indices->count;
		idx = bmalloc(sizeof(uint32_t) * (ni ? ni : 1));
		cgltf_accessor_unpack_indices(src->indices, idx, sizeof(uint32_t), ni);
	} else {
		ni = nv;
		idx = bmalloc(sizeof(uint32_t) * (ni ? ni : 1));
		for (uint32_t i = 0; i < nv; i++)
			idx[i] = i;
	}
	for (size_t i = 0; i < ni; i++) {
		if (idx[i] >= nv) {
			imp_warn(ctx, "mesh '%s': index out of range (clamped)", mesh_name);
			for (size_t k = i; k < ni; k++)
				if (idx[k] >= nv)
					idx[k] = 0;
			break;
		}
	}

	if (src->type == cgltf_primitive_type_triangles) {
		p->indices = idx;
		p->num_indices = (uint32_t)(ni / 3 * 3);
	} else if (src->type == cgltf_primitive_type_triangle_strip ||
		   src->type == cgltf_primitive_type_triangle_fan) {
		size_t nt = ni >= 3 ? ni - 2 : 0;
		p->indices = bmalloc(sizeof(uint32_t) * (nt ? nt * 3 : 1));
		for (size_t t = 0; t < nt; t++) {
			uint32_t *o = p->indices + t * 3;
			if (src->type == cgltf_primitive_type_triangle_fan) {
				o[0] = idx[t + 1];
				o[1] = idx[t + 2];
				o[2] = idx[0];
			} else if (t & 1) {
				o[0] = idx[t + 1];
				o[1] = idx[t];
				o[2] = idx[t + 2];
			} else {
				o[0] = idx[t];
				o[1] = idx[t + 1];
				o[2] = idx[t + 2];
			}
		}
		p->num_indices = (uint32_t)(nt * 3);
		bfree(idx);
	} else {
		imp_warn(ctx, "mesh '%s': points/lines primitives are not supported (skipped)", mesh_name);
		bfree(idx);
		return false;
	}

	if (!nrm)
		imp_prim_flat_normals(p); /* glTF spec: flat normals when NORMAL is missing */

	bool normal_map = p->material != IMP_NONE && p->material < (int)ctx->scene->num_materials &&
			  ctx->scene->materials[p->material].normal_tex.texture != IMP_NONE;
	if (!p->has_tangents && normal_map && ctx->opt->generate_tangents && UV != NULL)
		imp_prim_gen_tangents(p);
	else if (!p->has_tangents && normal_map && ctx->opt->generate_tangents && uv)
		imp_prim_gen_tangents(p);

	imp_prim_compute_bounds(p);
	return true;
}

static bool load_meshes(struct imp_ctx *ctx, cgltf_data *d)
{
	struct imp_scene *s = ctx->scene;
	size_t total = 0, done = 0;
	for (size_t i = 0; i < d->meshes_count; i++)
		total += d->meshes[i].primitives_count;

	s->num_meshes = d->meshes_count;
	s->meshes = bzalloc(sizeof(struct imp_mesh) * (d->meshes_count ? d->meshes_count : 1));
	for (size_t i = 0; i < d->meshes_count; i++) {
		const cgltf_mesh *src = &d->meshes[i];
		struct imp_mesh *m = &s->meshes[i];
		char fallback[32];
		snprintf(fallback, sizeof(fallback), "mesh %zu", i);
		m->name = bstrdup(src->name ? src->name : fallback);
		m->prims = bzalloc(sizeof(struct imp_primitive) * (src->primitives_count ? src->primitives_count : 1));
		for (size_t j = 0; j < src->primitives_count; j++) {
			if (imp_cancelled(ctx))
				return false;
			const cgltf_primitive *ps = &src->primitives[j];
			if (ps->has_draco_mesh_compression) {
				imp_fail(ctx, "mesh '%s' uses Draco compression (KHR_draco_mesh_compression), "
					      "which is not supported; re-export without Draco",
					 m->name);
				return false;
			}
			if (ps->targets_count)
				imp_warn(ctx, "mesh '%s': morph targets ignored", m->name);
			struct imp_primitive *p = &m->prims[m->num_prims];
			if (build_primitive(ctx, d, ps, p, m->name))
				m->num_prims++;
			else
				imp_prim_free(p);
			done++;
			imp_set_progress(ctx, "geometry", 0.1f + 0.5f * (float)done / (float)(total ? total : 1));
		}
	}
	return true;
}

/* ------------------------------------------------------------------ */
/* scene graph, cameras, lights, skins, animations                     */

static void load_nodes(struct imp_ctx *ctx, cgltf_data *d)
{
	struct imp_scene *s = ctx->scene;
	s->num_nodes = d->nodes_count;
	s->nodes = bzalloc(sizeof(struct imp_node) * (d->nodes_count + 1));
	for (size_t i = 0; i < d->nodes_count; i++) {
		const cgltf_node *src = &d->nodes[i];
		struct imp_node *n = &s->nodes[i];
		imp_node_init(n);
		if (src->name) {
			n->name = bstrdup(src->name);
		} else {
			char buf[32];
			snprintf(buf, sizeof(buf), "node %zu", i);
			n->name = bstrdup(buf);
		}
		n->parent = IDX(d->nodes, src->parent);
		if (src->children_count) {
			n->children = bmalloc(sizeof(int) * src->children_count);
			for (size_t c = 0; c < src->children_count; c++)
				n->children[c] = IDX(d->nodes, src->children[c]);
			n->num_children = src->children_count;
		}
		if (src->has_matrix) {
			imp_mat4_decompose(src->matrix, n->t, n->r, n->s);
		} else {
			if (src->has_translation)
				memcpy(n->t, src->translation, sizeof(float) * 3);
			if (src->has_rotation) {
				memcpy(n->r, src->rotation, sizeof(float) * 4);
				imp_quat_normalize(n->r);
			}
			if (src->has_scale)
				memcpy(n->s, src->scale, sizeof(float) * 3);
		}
		n->mesh = IDX(d->meshes, src->mesh);
		n->camera = IDX(d->cameras, src->camera);
		n->light = IDX(d->lights, src->light);
		n->skin = IDX(d->skins, src->skin);
		if (src->has_mesh_gpu_instancing)
			imp_warn(ctx, "node '%s': EXT_mesh_gpu_instancing ignored (one instance)", n->name);
	}

	/* roots: default scene, else first scene, else all parentless nodes */
	const cgltf_scene *sc = d->scene ? d->scene : (d->scenes_count ? &d->scenes[0] : NULL);
	if (sc && sc->nodes_count) {
		s->roots = bmalloc(sizeof(int) * sc->nodes_count);
		for (size_t i = 0; i < sc->nodes_count; i++)
			s->roots[i] = IDX(d->nodes, sc->nodes[i]);
		s->num_roots = sc->nodes_count;
	} else {
		s->roots = bmalloc(sizeof(int) * (d->nodes_count ? d->nodes_count : 1));
		for (size_t i = 0; i < d->nodes_count; i++)
			if (!d->nodes[i].parent)
				s->roots[s->num_roots++] = (int)i;
	}
	if (d->scenes_count > 1)
		imp_warn(ctx, "file has %zu scenes, importing '%s'", d->scenes_count,
			 sc && sc->name ? sc->name : "the default scene");
}

static void load_cameras_lights(struct imp_ctx *ctx, cgltf_data *d)
{
	struct imp_scene *s = ctx->scene;
	s->num_cameras = d->cameras_count;
	s->cameras = bzalloc(sizeof(struct imp_camera) * (d->cameras_count ? d->cameras_count : 1));
	for (size_t i = 0; i < d->cameras_count; i++) {
		const cgltf_camera *src = &d->cameras[i];
		struct imp_camera *c = &s->cameras[i];
		c->name = imp_strdup(src->name ? src->name : "camera");
		if (src->type == cgltf_camera_type_orthographic) {
			c->type = IMP_CAMERA_ORTHO;
			c->xmag = src->data.orthographic.xmag;
			c->ymag = src->data.orthographic.ymag;
			c->znear = src->data.orthographic.znear;
			c->zfar = src->data.orthographic.zfar;
		} else {
			c->type = IMP_CAMERA_PERSPECTIVE;
			c->yfov = src->data.perspective.yfov;
			c->aspect = src->data.perspective.has_aspect_ratio ? src->data.perspective.aspect_ratio : 0;
			c->znear = src->data.perspective.znear;
			c->zfar = src->data.perspective.has_zfar ? src->data.perspective.zfar : 0;
		}
	}
	s->num_lights = d->lights_count;
	s->lights = bzalloc(sizeof(struct imp_light) * (d->lights_count ? d->lights_count : 1));
	for (size_t i = 0; i < d->lights_count; i++) {
		const cgltf_light *src = &d->lights[i];
		struct imp_light *l = &s->lights[i];
		l->name = imp_strdup(src->name ? src->name : "light");
		l->type = src->type == cgltf_light_type_directional ? IMP_LIGHT_DIRECTIONAL
			  : src->type == cgltf_light_type_spot      ? IMP_LIGHT_SPOT
								    : IMP_LIGHT_POINT;
		memcpy(l->color, src->color, sizeof(float) * 3);
		l->intensity = src->intensity;
		l->range = src->range;
		l->inner_cone = src->spot_inner_cone_angle;
		l->outer_cone = src->spot_outer_cone_angle;
	}
}

static void load_skins(struct imp_ctx *ctx, cgltf_data *d)
{
	struct imp_scene *s = ctx->scene;
	s->num_skins = d->skins_count;
	s->skins = bzalloc(sizeof(struct imp_skin) * (d->skins_count ? d->skins_count : 1));
	for (size_t i = 0; i < d->skins_count; i++) {
		const cgltf_skin *src = &d->skins[i];
		struct imp_skin *k = &s->skins[i];
		k->name = imp_strdup(src->name);
		k->num_joints = src->joints_count;
		k->joints = bmalloc(sizeof(int) * (src->joints_count ? src->joints_count : 1));
		k->inverse_bind = bmalloc(sizeof(float) * 16 * (src->joints_count ? src->joints_count : 1));
		for (size_t j = 0; j < src->joints_count; j++) {
			k->joints[j] = IDX(d->nodes, src->joints[j]);
			if (!src->inverse_bind_matrices ||
			    !cgltf_accessor_read_float(src->inverse_bind_matrices, j, k->inverse_bind + j * 16, 16))
				imp_mat4_identity(k->inverse_bind + j * 16);
		}
		k->skeleton = IDX(d->nodes, src->skeleton);
	}
}

static void load_animations(struct imp_ctx *ctx, cgltf_data *d)
{
	struct imp_scene *s = ctx->scene;
	s->num_animations = d->animations_count;
	s->animations = bzalloc(sizeof(struct imp_animation) * (d->animations_count ? d->animations_count : 1));
	for (size_t i = 0; i < d->animations_count; i++) {
		const cgltf_animation *src = &d->animations[i];
		struct imp_animation *a = &s->animations[i];
		char fallback[32];
		snprintf(fallback, sizeof(fallback), "animation %zu", i);
		a->name = bstrdup(src->name ? src->name : fallback);
		a->channels = bzalloc(sizeof(struct imp_anim_channel) * (src->channels_count ? src->channels_count : 1));
		for (size_t c = 0; c < src->channels_count; c++) {
			const cgltf_animation_channel *ch = &src->channels[c];
			const cgltf_animation_sampler *sm = ch->sampler;
			if (!ch->target_node || !sm || !sm->input || !sm->output)
				continue;
			enum imp_anim_path path;
			int comps;
			switch (ch->target_path) {
			case cgltf_animation_path_type_translation:
				path = IMP_ANIM_T;
				comps = 3;
				break;
			case cgltf_animation_path_type_rotation:
				path = IMP_ANIM_R;
				comps = 4;
				break;
			case cgltf_animation_path_type_scale:
				path = IMP_ANIM_S;
				comps = 3;
				break;
			default:
				continue; /* morph weights not supported */
			}
			size_t nk = sm->input->count;
			size_t per = sm->interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1;
			if (!nk || sm->output->count < nk * per)
				continue;
			struct imp_anim_channel *o = &a->channels[a->num_channels];
			o->node = IDX(d->nodes, ch->target_node);
			o->path = path;
			o->components = comps;
			o->interp = sm->interpolation == cgltf_interpolation_type_step	       ? IMP_INTERP_STEP
				    : sm->interpolation == cgltf_interpolation_type_cubic_spline ? IMP_INTERP_CUBIC
												  : IMP_INTERP_LINEAR;
			o->num_keys = nk;
			o->times = bmalloc(sizeof(float) * nk);
			cgltf_accessor_unpack_floats(sm->input, o->times, nk);
			o->values = bmalloc(sizeof(float) * nk * per * comps);
			/* unpack_floats handles normalized integer rotations */
			cgltf_accessor_unpack_floats(sm->output, o->values, nk * per * comps);
			if (o->times[nk - 1] > a->duration)
				a->duration = o->times[nk - 1];
			a->num_channels++;
		}
	}
}

/* ------------------------------------------------------------------ */

bool imp_load_gltf(struct imp_ctx *ctx, const char *path)
{
	struct imp_scene *s = ctx->scene;
	double t0 = imp_now_ms();
	cgltf_options opts = {0};
	opts.memory.alloc_func = mem_alloc;
	opts.memory.free_func = mem_free;
	opts.file.read = file_read;
	opts.file.release = file_release;
	cgltf_data *d = NULL;

	imp_set_progress(ctx, "parsing", 0.0f);
	cgltf_result r = cgltf_parse_file(&opts, path, &d);
	if (r != cgltf_result_success) {
		imp_fail(ctx, "glTF parse failed: %s", result_str(r));
		return false;
	}
	s->format = bstrdup(d->file_type == cgltf_file_type_glb ? "glb" : "gltf");

	for (size_t i = 0; i < d->extensions_required_count; i++) {
		const char *e = d->extensions_required[i];
		if (strcmp(e, "KHR_texture_transform") && strcmp(e, "KHR_materials_unlit") &&
		    strcmp(e, "KHR_lights_punctual") && strcmp(e, "KHR_materials_emissive_strength") &&
		    strcmp(e, "KHR_mesh_quantization") && strcmp(e, "KHR_materials_pbrSpecularGlossiness")) {
			imp_fail(ctx, "glTF requires unsupported extension %s", e);
			cgltf_free(d);
			return false;
		}
	}

	r = cgltf_load_buffers(&opts, d, path);
	if (r != cgltf_result_success) {
		imp_fail(ctx, "glTF buffers failed to load: %s", result_str(r));
		cgltf_free(d);
		return false;
	}
	r = cgltf_validate(d);
	if (r != cgltf_result_success) {
		imp_fail(ctx, "glTF validation failed: %s", result_str(r));
		cgltf_free(d);
		return false;
	}
	s->stats.parse_ms = imp_now_ms() - t0;
	imp_set_progress(ctx, "geometry", 0.1f);

	double t1 = imp_now_ms();
	load_textures(ctx, d);
	load_materials(ctx, d);
	bool ok = load_meshes(ctx, d);
	if (ok) {
		load_nodes(ctx, d);
		load_cameras_lights(ctx, d);
		load_skins(ctx, d);
		load_animations(ctx, d);
		if (d->skins_count)
			imp_warn(ctx, "skinning: %zu skin(s) imported as data, meshes render in bind pose",
				 d->skins_count);
	}
	s->stats.geometry_ms = imp_now_ms() - t1;

	if (ok && ctx->opt->load_textures) {
		double t2 = imp_now_ms();
		imp_set_progress(ctx, "images", 0.6f);
		imp_decode_images(ctx);
		s->stats.images_ms = imp_now_ms() - t2;
	}

	/* free owned base64 image data */
	for (size_t i = 0; i < s->num_images; i++) {
		if (s->images[i].path && s->images[i].path[0] == '\x01') {
			bfree((void *)ctx->image_srcs[i].data);
			bfree(s->images[i].path);
			s->images[i].path = NULL;
		}
	}
	bfree(ctx->image_srcs);
	ctx->image_srcs = NULL;
	cgltf_free(d);
	imp_set_progress(ctx, "done", 1.0f);
	return ok;
}

/* Cheap JSON-only parse: number of nodes carrying a camera / light, -1 on error. */
int imp_gltf_count_extras(const char *path, int *num_cameras)
{
	cgltf_options opts = {0};
	opts.memory.alloc_func = mem_alloc;
	opts.memory.free_func = mem_free;
	opts.file.read = file_read;
	opts.file.release = file_release;
	cgltf_data *d = NULL;
	if (cgltf_parse_file(&opts, path, &d) != cgltf_result_success)
		return -1;
	int n = 0, cams = 0;
	for (size_t i = 0; i < d->nodes_count; i++) {
		if (d->nodes[i].camera)
			cams++;
		if (d->nodes[i].camera || d->nodes[i].light)
			n++;
	}
	if (num_cameras)
		*num_cameras = cams;
	cgltf_free(d);
	return n;
}
