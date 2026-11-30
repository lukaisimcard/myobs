/* myobs-3d: built-in model loaders (import lane). glTF 2.0 / GLB and OBJ via src/import. */
#include "asset/asset.h"
#include "import/m3d-import.h"
#include "import/import-internal.h"

#include <util/threading.h>
#include <util/platform.h>
#include <string.h>
#include <math.h>

static struct imp_options g_opts;
static bool g_opts_init = false;
static pthread_mutex_t g_opts_mutex = PTHREAD_MUTEX_INITIALIZER;

void m3d_import_set_default_options(const struct imp_options *opt)
{
	pthread_mutex_lock(&g_opts_mutex);
	if (opt)
		g_opts = *opt;
	else
		imp_options_default(&g_opts);
	g_opts_init = true;
	pthread_mutex_unlock(&g_opts_mutex);
}

void m3d_import_get_default_options(struct imp_options *opt)
{
	pthread_mutex_lock(&g_opts_mutex);
	if (!g_opts_init) {
		imp_options_default(&g_opts);
		g_opts_init = true;
	}
	*opt = g_opts;
	pthread_mutex_unlock(&g_opts_mutex);
}

/* ------------------------------------------------------------------ */
/* imp_scene -> m3d_asset                                              */

struct tex_map {
	int *idx; /* per image: [linear, srgb] -> m3d texture index */
};

static int get_texture(m3d_asset *a, struct imp_scene *s, struct tex_map *map, const struct imp_tex_ref *ref,
		       bool srgb)
{
	if (ref->texture == IMP_NONE || ref->texture >= (int)s->num_textures)
		return -1;
	int img = s->textures[ref->texture].image;
	if (img == IMP_NONE || img >= (int)s->num_images)
		return -1;
	int *slot = &map->idx[img * 2 + (srgb ? 1 : 0)];
	if (*slot != -2)
		return *slot;

	struct imp_image *im = &s->images[img];
	if (!im->decoded && !im->path) {
		*slot = -1;
		return -1;
	}
	struct m3d_texture *t = &a->textures[a->num_textures];
	memset(t, 0, sizeof(*t));
	t->srgb = srgb;
	if (im->decoded && (im->pixels || map->idx[img * 2 + (srgb ? 0 : 1)] >= 0)) {
		size_t bytes = (size_t)im->width * im->height * 4;
		int other = map->idx[img * 2 + (srgb ? 0 : 1)];
		if (im->pixels) {
			/* move (first user of the image) */
			t->rgba = im->pixels;
			im->pixels = NULL;
		} else {
			/* same image used as color and as data: second copy */
			t->rgba = bmalloc(bytes);
			memcpy(t->rgba, a->textures[other].rgba, bytes);
		}
		t->width = im->width;
		t->height = im->height;
	} else if (im->path) {
		t->path = bstrdup(im->path); /* engine loads it (format stb did not know) */
	}
	*slot = (int)a->num_textures++;
	return *slot;
}

m3d_asset *m3d_import_scene_to_asset(struct imp_scene *s)
{
	m3d_asset *a = m3d_asset_create();
	if (!a)
		return NULL;
	if (!a->path && s->source_path)
		a->path = bstrdup(s->source_path);

	/* textures: at most 2 variants per image */
	struct tex_map map;
	map.idx = bmalloc(sizeof(int) * 2 * (s->num_images ? s->num_images : 1));
	for (size_t i = 0; i < 2 * s->num_images; i++)
		map.idx[i] = -2;
	a->textures = bzalloc(sizeof(struct m3d_texture) * (2 * s->num_images + 1));

	a->num_materials = (uint32_t)s->num_materials;
	a->materials = bzalloc(sizeof(struct m3d_asset_material) * (s->num_materials ? s->num_materials : 1));
	for (size_t i = 0; i < s->num_materials; i++) {
		const struct imp_material *im = &s->materials[i];
		struct m3d_asset_material *m = &a->materials[i];
		m3d_material_init_asset(m);
		m->name = bstrdup(im->name ? im->name : "");
		memcpy(m->base_color, im->base_color, sizeof(float) * 4);
		m->metallic = im->metallic;
		m->roughness = im->roughness;
		memcpy(m->emissive, im->emissive, sizeof(float) * 3);
		m->alpha_mode = im->alpha_mode == IMP_ALPHA_MASK    ? M3D_ALPHA_MASK
				: im->alpha_mode == IMP_ALPHA_BLEND ? M3D_ALPHA_BLEND
								    : M3D_ALPHA_OPAQUE;
		m->alpha_cutoff = im->alpha_cutoff;
		m->double_sided = im->double_sided;
		m->unlit = im->unlit;
		m->base_tex = get_texture(a, s, &map, &im->base_color_tex, true);
		m->mr_tex = get_texture(a, s, &map, &im->metal_rough_tex, false);
		m->normal_tex = get_texture(a, s, &map, &im->normal_tex, false);
		m->normal_scale = im->normal_tex.scale;
		m->emissive_tex = get_texture(a, s, &map, &im->emissive_tex, true);
	}
	bfree(map.idx);
	/* release decoded pixels that no material used */
	for (size_t i = 0; i < s->num_images; i++) {
		bfree(s->images[i].pixels);
		s->images[i].pixels = NULL;
	}

	/* meshes: primitives become submeshes of one m3d_mesh */
	a->num_meshes = (uint32_t)s->num_meshes;
	a->meshes = bzalloc(sizeof(struct m3d_mesh) * (s->num_meshes ? s->num_meshes : 1));
	for (size_t i = 0; i < s->num_meshes; i++) {
		struct imp_mesh *im = &s->meshes[i];
		struct m3d_mesh *m = &a->meshes[i];
		m->name = bstrdup(im->name ? im->name : "mesh");
		bool tangents = false;
		uint64_t nv = 0, ni = 0;
		for (size_t j = 0; j < im->num_prims; j++) {
			tangents |= im->prims[j].has_tangents;
			nv += im->prims[j].num_verts;
			ni += im->prims[j].num_indices;
		}
		if (nv > UINT32_MAX || ni > UINT32_MAX) {
			blog(LOG_WARNING, "[myobs-3d import] mesh '%s' too large, skipped", m->name);
			continue;
		}
		if (tangents)
			for (size_t j = 0; j < im->num_prims; j++)
				if (!im->prims[j].has_tangents)
					imp_prim_gen_tangents(&im->prims[j]);
		m->has_tangents = tangents;
		m->num_subs = (uint32_t)im->num_prims;
		m->subs = bzalloc(sizeof(struct m3d_submesh) * (im->num_prims ? im->num_prims : 1));

		typedef char vertex_layout_check[sizeof(struct m3d_vertex) == sizeof(struct imp_vertex) ? 1 : -1];
		(void)sizeof(vertex_layout_check);
		if (im->num_prims == 1) {
			/* move, no copy */
			struct imp_primitive *p = &im->prims[0];
			m->verts = (struct m3d_vertex *)p->verts;
			m->num_verts = p->num_verts;
			m->indices = p->indices;
			m->num_indices = p->num_indices;
			m->subs[0].first_index = 0;
			m->subs[0].num_indices = p->num_indices;
			m->subs[0].material = p->material;
			p->verts = NULL;
			p->indices = NULL;
		} else {
			m->verts = bmalloc(sizeof(struct m3d_vertex) * (nv ? nv : 1));
			m->indices = bmalloc(sizeof(uint32_t) * (ni ? ni : 1));
			uint32_t vo = 0, io = 0;
			for (size_t j = 0; j < im->num_prims; j++) {
				struct imp_primitive *p = &im->prims[j];
				memcpy(m->verts + vo, p->verts, sizeof(struct m3d_vertex) * p->num_verts);
				for (uint32_t k = 0; k < p->num_indices; k++)
					m->indices[io + k] = p->indices[k] + vo;
				m->subs[j].first_index = io;
				m->subs[j].num_indices = p->num_indices;
				m->subs[j].material = p->material;
				vo += p->num_verts;
				io += p->num_indices;
				bfree(p->verts);
				bfree(p->indices);
				p->verts = NULL;
				p->indices = NULL;
			}
			m->num_verts = vo;
			m->num_indices = io;
		}
		for (uint32_t j = 0; j < m->num_subs; j++)
			if (m->subs[j].material >= (int)a->num_materials)
				m->subs[j].material = -1;
	}

	/* nodes (TRS, parent links); cameras / lights are empty nodes here */
	a->num_nodes = (uint32_t)s->num_nodes;
	a->nodes = bzalloc(sizeof(struct m3d_asset_node) * (s->num_nodes ? s->num_nodes : 1));
	for (size_t i = 0; i < s->num_nodes; i++) {
		const struct imp_node *in = &s->nodes[i];
		struct m3d_asset_node *n = &a->nodes[i];
		n->name = bstrdup(in->name ? in->name : "");
		n->parent = in->parent;
		memcpy(n->translation, in->t, sizeof(float) * 3);
		memcpy(n->rotation, in->r, sizeof(float) * 4);
		memcpy(n->scale, in->s, sizeof(float) * 3);
		n->mesh = in->mesh;
	}
	return a;
}

m3d_asset *m3d_import_load_asset(const char *path, const struct imp_options *opt, char **err)
{
	struct imp_options o;
	if (!opt) {
		m3d_import_get_default_options(&o);
		opt = &o;
	}
	struct imp_scene *s = imp_load_file(path, opt, err);
	if (!s)
		return NULL;
	double t0 = imp_now_ms();
	m3d_asset *a = m3d_import_scene_to_asset(s);
	double conv = imp_now_ms() - t0;
	blog(LOG_INFO, "[myobs-3d import] %s: asset built in %.1f ms (%u meshes, %u textures)", path, conv,
	     a ? a->num_meshes : 0, a ? a->num_textures : 0);
	imp_scene_free(s);
	if (!a && err && !*err)
		*err = bstrdup("could not create the asset");
	return a;
}

static m3d_asset *builtin_loader(const char *path, char **err)
{
	return m3d_import_load_asset(path, NULL, err);
}

void m3d_asset_register_builtin_loaders(void)
{
	m3d_asset_register_loader("gltf;glb;obj", builtin_loader);
}

/* ------------------------------------------------------------------ */
/* async job                                                           */

struct m3d_import_job {
	pthread_t thread;
	bool thread_ok;
	char *path;
	struct imp_options opt;
	volatile long cancel;
	volatile long done;
	volatile float progress;
	const char *volatile stage;
	m3d_asset *asset;
	char *error;
	double ms;
};

static void *m3d_job_thread(void *param)
{
	struct m3d_import_job *job = param;
	os_set_thread_name("myobs-3d: model import");
	double t0 = imp_now_ms();
	struct imp_progress prog = {&job->cancel, &job->progress, &job->stage};
	char *err = NULL;
	struct imp_scene *s = imp_load_file_ex(job->path, &job->opt, &err, &prog);
	if (s && !job->cancel) {
		job->stage = "building";
		job->asset = m3d_import_scene_to_asset(s);
		if (job->asset)
			m3d_asset_finalize(job->asset);
	}
	imp_scene_free(s);
	job->error = err;
	job->ms = imp_now_ms() - t0;
	job->stage = job->asset ? "done" : "failed";
	os_atomic_set_long(&job->done, 1);
	return NULL;
}

m3d_import_job *m3d_import_job_start(const char *path, const struct imp_options *opt)
{
	struct m3d_import_job *job = bzalloc(sizeof(*job));
	job->path = bstrdup(path ? path : "");
	if (opt)
		job->opt = *opt;
	else
		m3d_import_get_default_options(&job->opt);
	job->stage = "queued";
	if (pthread_create(&job->thread, NULL, m3d_job_thread, job) == 0) {
		job->thread_ok = true;
	} else {
		job->error = bstrdup("could not start the import thread");
		job->done = 1;
	}
	return job;
}

bool m3d_import_job_done(m3d_import_job *job)
{
	return !job || os_atomic_load_long(&job->done) != 0;
}

float m3d_import_job_progress(m3d_import_job *job, const char **stage)
{
	if (!job)
		return 1.0f;
	if (stage)
		*stage = job->stage;
	return job->progress;
}

m3d_asset *m3d_import_job_take(m3d_import_job *job)
{
	if (!m3d_import_job_done(job) || !job)
		return NULL;
	m3d_asset *a = job->asset;
	job->asset = NULL;
	return a;
}

const char *m3d_import_job_error(m3d_import_job *job)
{
	return m3d_import_job_done(job) && job ? job->error : NULL;
}

double m3d_import_job_ms(m3d_import_job *job)
{
	return job ? job->ms : 0;
}

void m3d_import_job_destroy(m3d_import_job *job)
{
	if (!job)
		return;
	os_atomic_set_long(&job->cancel, 1);
	if (job->thread_ok)
		pthread_join(job->thread, NULL);
	if (job->asset)
		m3d_asset_free(job->asset);
	bfree(job->error);
	bfree(job->path);
	bfree(job);
}

/* ------------------------------------------------------------------ */
/* cameras / lights as scene nodes                                     */

static void world_to_transform(const float w[16], struct m3d_transform *t)
{
	float tr[3], q[4], sc[3];
	imp_mat4_decompose(w, tr, q, sc);
	vec3_set(&t->pos, tr[0], tr[1], tr[2]);
	/* direct assignment: libobs quat_set stores lanes reversed */
	t->rot.x = q[0];
	t->rot.y = q[1];
	t->rot.z = q[2];
	t->rot.w = q[3];
	vec3_set(&t->scale, 1, 1, 1);
}

size_t m3d_import_add_scene_extras(m3d_scene *scene, m3d_id parent, const char *path, const struct imp_options *opt)
{
	struct imp_options o;
	if (opt)
		o = *opt;
	else
		m3d_import_get_default_options(&o);
	o.load_textures = false;
	const char *ext = os_get_path_extension(path);
	if (!ext || (astrcmpi(ext, ".gltf") && astrcmpi(ext, ".glb")))
		return 0;
	char *err = NULL;
	struct imp_scene *s = imp_load_file(path, &o, &err);
	bfree(err);
	if (!s)
		return 0;
	float extent = fmaxf(s->bmax[0] - s->bmin[0], fmaxf(s->bmax[1] - s->bmin[1], s->bmax[2] - s->bmin[2]));
	size_t added = 0;
	m3d_scene_lock(scene);
	for (size_t i = 0; i < s->num_nodes; i++) {
		const struct imp_node *n = &s->nodes[i];
		if (n->light != IMP_NONE && n->light < (int)s->num_lights) {
			const struct imp_light *l = &s->lights[n->light];
			enum m3d_light_type type = l->type == IMP_LIGHT_DIRECTIONAL ? M3D_LIGHT_DIRECTIONAL
						   : l->type == IMP_LIGHT_SPOT      ? M3D_LIGHT_SPOT
										    : M3D_LIGHT_POINT;
			m3d_id id = m3d_scene_add_light(scene, type, l->name && *l->name ? l->name : n->name, parent);
			struct m3d_node *sn = m3d_scene_get_node(scene, id);
			if (sn) {
				world_to_transform(n->world, &sn->local);
				vec3_set(&sn->light.color, l->color[0], l->color[1], l->color[2]);
				/* glTF: lux (directional) / candela (point, spot); engine: plain multiplier */
				float inten = l->intensity;
				if (type != M3D_LIGHT_DIRECTIONAL)
					inten = fminf(inten, 1000.0f);
				else
					inten = fminf(inten, 20.0f);
				sn->light.intensity = inten;
				sn->light.range = l->range > 0 ? l->range : fmaxf(10.0f, extent * 2.0f);
				if (type == M3D_LIGHT_SPOT) {
					sn->light.inner_cone = l->inner_cone * 57.29578f;
					sn->light.outer_cone = l->outer_cone * 57.29578f;
				}
				m3d_scene_changed(scene, M3D_CHANGE_NODE, id);
				added++;
			}
		}
		if (n->camera != IMP_NONE && n->camera < (int)s->num_cameras) {
			const struct imp_camera *c = &s->cameras[n->camera];
			m3d_id id = m3d_scene_add_camera(scene, c->name && *c->name ? c->name : n->name, parent);
			struct m3d_node *sn = m3d_scene_get_node(scene, id);
			if (sn) {
				world_to_transform(n->world, &sn->local);
				if (c->type == IMP_CAMERA_ORTHO) {
					sn->camera.projection = M3D_PROJ_ORTHO;
					sn->camera.ortho_size = c->ymag;
				} else {
					sn->camera.projection = M3D_PROJ_PERSPECTIVE;
					sn->camera.fov = c->yfov * 57.29578f;
				}
				if (c->znear > 0)
					sn->camera.znear = c->znear;
				if (c->zfar > 0)
					sn->camera.zfar = c->zfar;
				m3d_scene_changed(scene, M3D_CHANGE_NODE, id);
				added++;
			}
		}
	}
	if (added)
		m3d_scene_changed(scene, M3D_CHANGE_STRUCTURE, 0);
	m3d_scene_unlock(scene);
	imp_scene_free(s);
	return added;
}

/* ------------------------------------------------------------------ */
/* animation                                                           */

struct m3d_import_anim {
	struct imp_scene *scene; /* animations + rest pose nodes (geometry freed) */
	struct imp_node *pose;   /* scratch copy */
};

m3d_import_anim *m3d_import_anim_load(const char *path, const struct imp_options *opt)
{
	struct imp_options o;
	if (opt)
		o = *opt;
	else
		m3d_import_get_default_options(&o);
	o.load_textures = false;
	char *err = NULL;
	struct imp_scene *s = imp_load_file(path, &o, &err);
	bfree(err);
	if (!s)
		return NULL;
	if (!s->num_animations) {
		imp_scene_free(s);
		return NULL;
	}
	/* geometry is not needed */
	for (size_t i = 0; i < s->num_meshes; i++)
		for (size_t j = 0; j < s->meshes[i].num_prims; j++)
			imp_prim_free(&s->meshes[i].prims[j]);
	struct m3d_import_anim *a = bzalloc(sizeof(*a));
	a->scene = s;
	a->pose = bmalloc(sizeof(struct imp_node) * s->num_nodes);
	return a;
}

size_t m3d_import_anim_count(m3d_import_anim *a)
{
	return a ? a->scene->num_animations : 0;
}

const char *m3d_import_anim_name(m3d_import_anim *a, size_t idx)
{
	return a && idx < a->scene->num_animations ? a->scene->animations[idx].name : NULL;
}

float m3d_import_anim_duration(m3d_import_anim *a, size_t idx)
{
	return a && idx < a->scene->num_animations ? a->scene->animations[idx].duration : 0;
}

void m3d_import_anim_apply(m3d_import_anim *a, size_t idx, float t, bool loop, m3d_asset *asset)
{
	if (!a || !asset || idx >= a->scene->num_animations)
		return;
	struct imp_scene *s = a->scene;
	memcpy(a->pose, s->nodes, sizeof(struct imp_node) * s->num_nodes);
	imp_anim_sample(&s->animations[idx], t, loop, a->pose, s->num_nodes);
	size_t n = asset->num_nodes < s->num_nodes ? asset->num_nodes : s->num_nodes;
	for (size_t i = 0; i < n; i++) {
		memcpy(asset->nodes[i].translation, a->pose[i].t, sizeof(float) * 3);
		memcpy(asset->nodes[i].rotation, a->pose[i].r, sizeof(float) * 4);
		memcpy(asset->nodes[i].scale, a->pose[i].s, sizeof(float) * 3);
	}
}

void m3d_import_anim_free(m3d_import_anim *a)
{
	if (!a)
		return;
	imp_scene_free(a->scene);
	bfree(a->pose);
	bfree(a);
}
