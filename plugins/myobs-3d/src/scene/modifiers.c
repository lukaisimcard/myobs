/* myobs-3d modifier stack: CPU evaluation, (de)serialization, bake (see modifiers.h). */
#include "modifiers.h"
#include "m3d-math.h"
#include <graphics/image-file.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

static volatile long g_evals;

long m3d_modifiers_eval_count(void)
{
	return os_atomic_load_long(&g_evals);
}

double m3d_modifiers_time(void)
{
	/* video frame time: every render of one frame (preview, program, projectors) shares it */
	static uint64_t t0;
	uint64_t now = obs_get_video_frame_time();
	if (!now)
		now = os_gettime_ns();
	if (!t0 || now < t0)
		t0 = now;
	return (double)(now - t0) / 1e9;
}

/* ------------------------------------------------------------------ types */

static const char *k_names[M3D_MOD_COUNT] = {"baked",    "mirror", "array",    "subsurf",       "solidify", "bevel",
					     "displace", "smooth", "decimate", "simple_deform", "wave"};
static const char *k_labels[M3D_MOD_COUNT] = {"Applied Mesh", "Mirror",          "Array",           "Subdivision Surface",
					      "Solidify",     "Bevel",           "Displace",        "Smooth Normals",
					      "Decimate",     "Simple Deform",   "Wave"};

const char *m3d_modifier_type_name(int type)
{
	return type >= 0 && type < M3D_MOD_COUNT ? k_names[type] : "unknown";
}

const char *m3d_modifier_type_label(int type)
{
	return type >= 0 && type < M3D_MOD_COUNT ? k_labels[type] : "Unknown";
}

int m3d_modifier_type_from_name(const char *name)
{
	if (!name)
		return -1;
	for (int i = 0; i < M3D_MOD_COUNT; i++)
		if (strcmp(name, k_names[i]) == 0)
			return i;
	return -1;
}

void m3d_modifier_default(struct m3d_modifier *m, int type)
{
	memset(m, 0, sizeof(*m));
	m->type = type;
	m->enabled = true;
	m->show_viewport = true;
	m->expanded = true;
	m->axes = 1;
	m->merge = type == M3D_MOD_ARRAY ? 0.0f : 0.001f; /* array: 0 = keep copies separate */
	m->count = 2;
	m->offset[0] = 1.0f;
	m->levels = 1;
	m->render_levels = 2;
	m->thickness = 0.05f;
	m->shell_offset = -1.0f;
	m->width = type == M3D_MOD_WAVE ? 1.0f : 0.05f;
	m->segments = 1;
	m->angle = type == M3D_MOD_SIMPLE_DEFORM ? 45.0f : 30.0f;
	m->axis = 1;
	m->direction = type == M3D_MOD_WAVE ? 1 : 3;
	m->strength = 0.1f;
	m->scale = 0.5f;
	m->midlevel = 0.5f;
	m->factor = 0.5f;
	m->ratio = 0.5f;
	m->speed = 0.5f;
}

static struct m3d_mod_bake *bake_copy(const struct m3d_mod_bake *b)
{
	if (!b)
		return NULL;
	struct m3d_mod_bake *o = bzalloc(sizeof(*o));
	o->num_verts = b->num_verts;
	o->num_indices = b->num_indices;
	o->num_subs = b->num_subs;
	o->verts = bmemdup(b->verts, sizeof(*b->verts) * b->num_verts);
	o->indices = bmemdup(b->indices, sizeof(*b->indices) * b->num_indices);
	o->subs = bmemdup(b->subs, sizeof(*b->subs) * b->num_subs);
	return o;
}

static void bake_free(struct m3d_mod_bake *b)
{
	if (!b)
		return;
	bfree(b->verts);
	bfree(b->indices);
	bfree(b->subs);
	bfree(b);
}

void m3d_modifier_copy(struct m3d_modifier *dst, const struct m3d_modifier *src)
{
	*dst = *src;
	dst->texture = src->texture ? bstrdup(src->texture) : NULL;
	dst->bake = bake_copy(src->bake);
}

void m3d_modifier_free(struct m3d_modifier *m)
{
	bfree(m->texture);
	bake_free(m->bake);
	m->texture = NULL;
	m->bake = NULL;
}

void m3d_mesh_modifiers_free(struct m3d_mesh_data *md)
{
	for (size_t i = 0; i < md->modifiers.num; i++)
		m3d_modifier_free(&md->modifiers.array[i]);
	da_free(md->modifiers);
}

void m3d_mesh_modifiers_copy(struct m3d_mesh_data *dst, const struct m3d_mesh_data *src)
{
	da_init(dst->modifiers);
	for (size_t i = 0; i < src->modifiers.num; i++) {
		struct m3d_modifier *m = da_push_back_new(dst->modifiers);
		m3d_modifier_copy(m, &src->modifiers.array[i]);
	}
}

/* ------------------------------------------------------------------ base64 (bake blobs) */

static const char b64c[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char *b64_encode(const void *data, size_t n)
{
	const uint8_t *s = data;
	char *o = bmalloc((n + 2) / 3 * 4 + 1), *p = o;
	for (size_t i = 0; i < n; i += 3) {
		uint32_t v = (uint32_t)s[i] << 16;
		if (i + 1 < n)
			v |= (uint32_t)s[i + 1] << 8;
		if (i + 2 < n)
			v |= s[i + 2];
		*p++ = b64c[(v >> 18) & 63];
		*p++ = b64c[(v >> 12) & 63];
		*p++ = i + 1 < n ? b64c[(v >> 6) & 63] : '=';
		*p++ = i + 2 < n ? b64c[v & 63] : '=';
	}
	*p = 0;
	return o;
}

static uint8_t *b64_decode(const char *s, size_t *out_n)
{
	int8_t map[256];
	memset(map, -1, sizeof(map));
	for (int i = 0; i < 64; i++)
		map[(uint8_t)b64c[i]] = (int8_t)i;
	size_t len = s ? strlen(s) : 0;
	uint8_t *o = bmalloc(len / 4 * 3 + 3);
	size_t n = 0;
	uint32_t acc = 0;
	int bits = 0;
	for (size_t i = 0; i < len; i++) {
		int8_t v = map[(uint8_t)s[i]];
		if (v < 0)
			continue;
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			o[n++] = (uint8_t)(acc >> bits);
		}
	}
	*out_n = n;
	return o;
}

/* ------------------------------------------------------------------ save / load */

static obs_data_t *bake_save(const struct m3d_mod_bake *b)
{
	obs_data_t *d = obs_data_create();
	float *v = bmalloc(sizeof(float) * 8 * (b->num_verts ? b->num_verts : 1));
	for (uint32_t i = 0; i < b->num_verts; i++) {
		memcpy(&v[i * 8], b->verts[i].pos, 12);
		memcpy(&v[i * 8 + 3], b->verts[i].normal, 12);
		memcpy(&v[i * 8 + 6], b->verts[i].uv, 8);
	}
	char *s = b64_encode(v, sizeof(float) * 8 * b->num_verts);
	obs_data_set_string(d, "verts", s);
	bfree(s);
	bfree(v);
	s = b64_encode(b->indices, sizeof(uint32_t) * b->num_indices);
	obs_data_set_string(d, "indices", s);
	bfree(s);
	int32_t *sb = bmalloc(sizeof(int32_t) * 3 * (b->num_subs ? b->num_subs : 1));
	for (uint32_t i = 0; i < b->num_subs; i++) {
		sb[i * 3] = (int32_t)b->subs[i].first_index;
		sb[i * 3 + 1] = (int32_t)b->subs[i].num_indices;
		sb[i * 3 + 2] = b->subs[i].material;
	}
	s = b64_encode(sb, sizeof(int32_t) * 3 * b->num_subs);
	obs_data_set_string(d, "subs", s);
	bfree(s);
	bfree(sb);
	return d;
}

static struct m3d_mod_bake *bake_load(obs_data_t *d)
{
	size_t n;
	struct m3d_mod_bake *b = bzalloc(sizeof(*b));
	float *v = (float *)b64_decode(obs_data_get_string(d, "verts"), &n);
	b->num_verts = (uint32_t)(n / (sizeof(float) * 8));
	b->verts = bzalloc(sizeof(*b->verts) * (b->num_verts ? b->num_verts : 1));
	for (uint32_t i = 0; i < b->num_verts; i++) {
		memcpy(b->verts[i].pos, &v[i * 8], 12);
		memcpy(b->verts[i].normal, &v[i * 8 + 3], 12);
		memcpy(b->verts[i].uv, &v[i * 8 + 6], 8);
	}
	bfree(v);
	b->indices = (uint32_t *)b64_decode(obs_data_get_string(d, "indices"), &n);
	b->num_indices = (uint32_t)(n / 4 / 3 * 3);
	for (uint32_t i = 0; i < b->num_indices; i++)
		if (b->indices[i] >= b->num_verts)
			b->indices[i] = 0;
	int32_t *sb = (int32_t *)b64_decode(obs_data_get_string(d, "subs"), &n);
	b->num_subs = (uint32_t)(n / 12);
	b->subs = bzalloc(sizeof(*b->subs) * (b->num_subs ? b->num_subs : 1));
	for (uint32_t i = 0; i < b->num_subs; i++) {
		uint32_t first = (uint32_t)sb[i * 3], cnt = (uint32_t)sb[i * 3 + 1];
		if (first > b->num_indices)
			first = b->num_indices;
		if (cnt > b->num_indices - first)
			cnt = b->num_indices - first;
		b->subs[i].first_index = first;
		b->subs[i].num_indices = cnt;
		b->subs[i].material = sb[i * 3 + 2];
	}
	bfree(sb);
	return b;
}

obs_data_array_t *m3d_mesh_modifiers_save(const struct m3d_mesh_data *md)
{
	obs_data_array_t *arr = obs_data_array_create();
	for (size_t i = 0; i < md->modifiers.num; i++) {
		const struct m3d_modifier *m = &md->modifiers.array[i];
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "type", m3d_modifier_type_name(m->type));
		obs_data_set_bool(d, "enabled", m->enabled);
		obs_data_set_bool(d, "show_viewport", m->show_viewport);
		obs_data_set_bool(d, "expanded", m->expanded);
		if (m->type == M3D_MOD_BAKED) {
			if (m->bake) {
				obs_data_t *b = bake_save(m->bake);
				obs_data_set_obj(d, "bake", b);
				obs_data_release(b);
			}
		} else {
			struct vec3 off;
			vec3_set(&off, m->offset[0], m->offset[1], m->offset[2]);
			obs_data_set_int(d, "axes", m->axes);
			obs_data_set_double(d, "merge", m->merge);
			obs_data_set_int(d, "count", m->count);
			obs_data_set_vec3(d, "offset", &off);
			obs_data_set_int(d, "object", m->object);
			obs_data_set_int(d, "levels", m->levels);
			obs_data_set_int(d, "render_levels", m->render_levels);
			obs_data_set_double(d, "thickness", m->thickness);
			obs_data_set_double(d, "shell_offset", m->shell_offset);
			obs_data_set_double(d, "width", m->width);
			obs_data_set_int(d, "segments", m->segments);
			obs_data_set_double(d, "angle", m->angle);
			obs_data_set_int(d, "mode", m->mode);
			obs_data_set_int(d, "axis", m->axis);
			obs_data_set_int(d, "direction", m->direction);
			obs_data_set_double(d, "strength", m->strength);
			obs_data_set_double(d, "scale", m->scale);
			obs_data_set_double(d, "midlevel", m->midlevel);
			obs_data_set_string(d, "texture", m->texture ? m->texture : "");
			obs_data_set_double(d, "factor", m->factor);
			obs_data_set_double(d, "ratio", m->ratio);
			obs_data_set_double(d, "speed", m->speed);
		}
		obs_data_array_push_back(arr, d);
		obs_data_release(d);
	}
	return arr;
}

#define HAS(d, k) obs_data_has_user_value(d, k)
#define LB(k, f) \
	if (HAS(d, k))   \
	f = obs_data_get_bool(d, k)
#define LI(k, f) \
	if (HAS(d, k))   \
	f = (int)obs_data_get_int(d, k)
#define LF(k, f) \
	if (HAS(d, k))   \
	f = (float)obs_data_get_double(d, k)

void m3d_mesh_modifiers_load(struct m3d_mesh_data *md, obs_data_array_t *arr)
{
	m3d_mesh_modifiers_free(md);
	size_t n = arr ? obs_data_array_count(arr) : 0;
	for (size_t i = 0; i < n; i++) {
		obs_data_t *d = obs_data_array_item(arr, i);
		int type = m3d_modifier_type_from_name(obs_data_get_string(d, "type"));
		if (type < 0) {
			obs_data_release(d);
			continue;
		}
		struct m3d_modifier m;
		m3d_modifier_default(&m, type);
		LB("enabled", m.enabled);
		LB("show_viewport", m.show_viewport);
		LB("expanded", m.expanded);
		if (type == M3D_MOD_BAKED) {
			obs_data_t *b = obs_data_get_obj(d, "bake");
			if (b) {
				m.bake = bake_load(b);
				obs_data_release(b);
			}
			if (!m.bake || md->modifiers.num) { /* only valid as the first entry */
				m3d_modifier_free(&m);
				obs_data_release(d);
				continue;
			}
		} else {
			LI("axes", m.axes);
			LF("merge", m.merge);
			LI("count", m.count);
			if (HAS(d, "offset")) {
				struct vec3 off;
				obs_data_get_vec3(d, "offset", &off);
				m.offset[0] = off.x, m.offset[1] = off.y, m.offset[2] = off.z;
			}
			if (HAS(d, "object"))
				m.object = (m3d_id)obs_data_get_int(d, "object");
			LI("levels", m.levels);
			LI("render_levels", m.render_levels);
			LF("thickness", m.thickness);
			LF("shell_offset", m.shell_offset);
			LF("width", m.width);
			LI("segments", m.segments);
			LF("angle", m.angle);
			LI("mode", m.mode);
			LI("axis", m.axis);
			LI("direction", m.direction);
			LF("strength", m.strength);
			LF("scale", m.scale);
			LF("midlevel", m.midlevel);
			const char *tex = obs_data_get_string(d, "texture");
			m.texture = tex && *tex ? bstrdup(tex) : NULL;
			LF("factor", m.factor);
			LF("ratio", m.ratio);
			LF("speed", m.speed);
		}
		da_push_back(md->modifiers, &m);
		obs_data_release(d);
	}
}

/* ------------------------------------------------------------------ state / hash */

static bool mod_on(const struct m3d_modifier *m, bool viewport)
{
	if (m->type == M3D_MOD_BAKED)
		return m->bake != NULL;
	return viewport ? m->show_viewport : m->enabled;
}

bool m3d_modifiers_active(const struct m3d_mesh_data *md, bool viewport)
{
	for (size_t i = 0; i < md->modifiers.num; i++)
		if (mod_on(&md->modifiers.array[i], viewport))
			return true;
	return false;
}

bool m3d_modifiers_dynamic(const struct m3d_mesh_data *md, bool viewport)
{
	for (size_t i = 0; i < md->modifiers.num; i++) {
		const struct m3d_modifier *m = &md->modifiers.array[i];
		if (m->type == M3D_MOD_WAVE && mod_on(m, viewport) && fabsf(m->strength) > 0.0f && m->speed != 0.0f)
			return true;
	}
	return false;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
	const uint8_t *b = p;
	for (size_t i = 0; i < n; i++) {
		h ^= b[i];
		h *= 1099511628211ULL;
	}
	return h;
}
#define HV(x) h = fnv(h, &(x), sizeof(x))

static bool offset_matrix(m3d_scene *s, struct m3d_node *n, m3d_id obj, struct matrix4 *out)
{
	struct m3d_node *o = obj && obj != n->id && s ? m3d_scene_get_node(s, obj) : NULL;
	if (!o)
		return false;
	struct matrix4 inv;
	matrix4_inv(&inv, &n->world);
	matrix4_mul(out, &o->world, &inv);
	return true;
}

uint64_t m3d_modifiers_hash(m3d_scene *s, struct m3d_node *n, const m3d_asset *base, bool viewport, double time)
{
	uint64_t h = 1469598103934665603ULL;
	const struct m3d_mesh_data *md = &n->mesh;
	HV(base);
	HV(md->primitive);
	HV(md->segments);
	if (md->asset_path)
		h = fnv(h, md->asset_path, strlen(md->asset_path));
	HV(viewport);
	for (size_t i = 0; i < md->modifiers.num; i++) {
		const struct m3d_modifier *m = &md->modifiers.array[i];
		bool on = mod_on(m, viewport);
		HV(m->type);
		HV(on);
		if (!on)
			continue;
		if (m->type == M3D_MOD_BAKED) {
			HV(m->bake);
			HV(m->bake->num_verts);
			HV(m->bake->num_indices);
			continue;
		}
		HV(m->axes);
		HV(m->merge);
		HV(m->count);
		HV(m->offset);
		HV(m->object);
		HV(m->levels);
		HV(m->render_levels);
		HV(m->thickness);
		HV(m->shell_offset);
		HV(m->width);
		HV(m->segments);
		HV(m->angle);
		HV(m->mode);
		HV(m->axis);
		HV(m->direction);
		HV(m->strength);
		HV(m->scale);
		HV(m->midlevel);
		HV(m->factor);
		HV(m->ratio);
		HV(m->speed);
		if (m->texture)
			h = fnv(h, m->texture, strlen(m->texture));
		struct matrix4 om;
		if (m->type == M3D_MOD_ARRAY && offset_matrix(s, n, m->object, &om))
			HV(om);
	}
	if (m3d_modifiers_dynamic(md, viewport))
		HV(time);
	return h;
}

/* ------------------------------------------------------------------ small math */

typedef struct {
	float v[3];
} f3;
typedef struct {
	float v[2];
} f2;

static inline f3 F3(float x, float y, float z)
{
	f3 r = {{x, y, z}};
	return r;
}
static inline f3 add3(f3 a, f3 b)
{
	return F3(a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2]);
}
static inline f3 sub3(f3 a, f3 b)
{
	return F3(a.v[0] - b.v[0], a.v[1] - b.v[1], a.v[2] - b.v[2]);
}
static inline f3 mul3(f3 a, float s)
{
	return F3(a.v[0] * s, a.v[1] * s, a.v[2] * s);
}
static inline float dot3(f3 a, f3 b)
{
	return a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2];
}
static inline f3 cross3(f3 a, f3 b)
{
	return F3(a.v[1] * b.v[2] - a.v[2] * b.v[1], a.v[2] * b.v[0] - a.v[0] * b.v[2], a.v[0] * b.v[1] - a.v[1] * b.v[0]);
}
static inline float len3(f3 a)
{
	return sqrtf(dot3(a, a));
}
static inline f3 norm3(f3 a)
{
	float l = len3(a);
	return l > 1e-20f ? mul3(a, 1.0f / l) : F3(0, 0, 0);
}
static inline f3 axis_vec(int a)
{
	return F3(a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f);
}
static inline f2 lerp2(f2 a, f2 b, float t)
{
	f2 r = {{a.v[0] + (b.v[0] - a.v[0]) * t, a.v[1] + (b.v[1] - a.v[1]) * t}};
	return r;
}

static uint64_t mix64(uint64_t x)
{
	x ^= x >> 30;
	x *= 0xbf58476d1ce4e5b9ULL;
	x ^= x >> 27;
	x *= 0x94d049bb133111ebULL;
	x ^= x >> 31;
	return x;
}

/* open addressing map uint64 -> uint32 (sized once, never grows) */
struct hm {
	uint64_t *k;
	uint32_t *v;
	uint32_t mask;
};

static void hm_init(struct hm *h, size_t n)
{
	size_t cap = 64;
	while (cap < n * 2)
		cap <<= 1;
	h->k = bmalloc(cap * sizeof(uint64_t));
	h->v = bmalloc(cap * sizeof(uint32_t));
	memset(h->v, 0xff, cap * sizeof(uint32_t));
	h->mask = (uint32_t)(cap - 1);
}

static void hm_free(struct hm *h)
{
	bfree(h->k);
	bfree(h->v);
}

/* slot for key; *slot == UINT32_MAX when new (caller stores the value) */
static uint32_t *hm_get(struct hm *h, uint64_t key)
{
	for (uint32_t i = (uint32_t)mix64(key) & h->mask;; i = (i + 1) & h->mask) {
		if (h->v[i] == UINT32_MAX) {
			h->k[i] = key;
			return &h->v[i];
		}
		if (h->k[i] == key)
			return &h->v[i];
	}
}

static uint64_t pos_key(f3 p, float eps)
{
	int64_t q[3];
	for (int j = 0; j < 3; j++)
		q[j] = (int64_t)floor((double)p.v[j] / eps + 0.5);
	return mix64((uint64_t)q[0] * 0x9E3779B97F4A7C15ULL ^ mix64((uint64_t)q[1] ^ mix64((uint64_t)q[2] + 7)));
}

/* ------------------------------------------------------------------ polygon mesh */

struct pm {
	DARRAY(f3) pos;
	DARRAY(uint32_t) fs; /* face first corner */
	DARRAY(uint32_t) fn; /* face corner count */
	DARRAY(int) fm;      /* face material */
	DARRAY(uint32_t) cv; /* corner -> position */
	DARRAY(f2) uv;       /* corner uv */
};

static void pm_free(struct pm *m)
{
	da_free(m->pos);
	da_free(m->fs);
	da_free(m->fn);
	da_free(m->fm);
	da_free(m->cv);
	da_free(m->uv);
}

static uint32_t pm_add_pos(struct pm *m, f3 p)
{
	da_push_back(m->pos, &p);
	return (uint32_t)m->pos.num - 1;
}

static void pm_add_face(struct pm *m, int mat, uint32_t n, const uint32_t *v, const f2 *uv)
{
	uint32_t start = (uint32_t)m->cv.num;
	da_push_back(m->fs, &start);
	da_push_back(m->fn, &n);
	da_push_back(m->fm, &mat);
	for (uint32_t i = 0; i < n; i++) {
		da_push_back(m->cv, &v[i]);
		da_push_back(m->uv, &uv[i]);
	}
}

static inline uint32_t c_next(const struct pm *m, uint32_t f, uint32_t c)
{
	uint32_t s = m->fs.array[f], n = m->fn.array[f];
	return s + (c - s + 1) % n;
}
static inline uint32_t c_prev(const struct pm *m, uint32_t f, uint32_t c)
{
	uint32_t s = m->fs.array[f], n = m->fn.array[f];
	return s + (c - s + n - 1) % n;
}

static uint32_t *pm_corner_face(const struct pm *m)
{
	uint32_t *cf = bmalloc(sizeof(uint32_t) * (m->cv.num + 1));
	for (uint32_t f = 0; f < m->fs.num; f++)
		for (uint32_t k = 0; k < m->fn.array[f]; k++)
			cf[m->fs.array[f] + k] = f;
	return cf;
}

static f3 pm_face_normal(const struct pm *m, uint32_t f, float *area)
{
	f3 n = F3(0, 0, 0);
	uint32_t s = m->fs.array[f], cnt = m->fn.array[f];
	for (uint32_t k = 0; k < cnt; k++) {
		f3 a = m->pos.array[m->cv.array[s + k]], b = m->pos.array[m->cv.array[s + (k + 1) % cnt]];
		n.v[0] += (a.v[1] - b.v[1]) * (a.v[2] + b.v[2]);
		n.v[1] += (a.v[2] - b.v[2]) * (a.v[0] + b.v[0]);
		n.v[2] += (a.v[0] - b.v[0]) * (a.v[1] + b.v[1]);
	}
	if (area)
		*area = 0.5f * len3(n);
	return norm3(n);
}

static void pm_bounds(const struct pm *m, f3 *mn, f3 *mx)
{
	*mn = F3(1e30f, 1e30f, 1e30f);
	*mx = F3(-1e30f, -1e30f, -1e30f);
	for (size_t i = 0; i < m->cv.num; i++) {
		f3 p = m->pos.array[m->cv.array[i]];
		for (int j = 0; j < 3; j++) {
			mn->v[j] = fminf(mn->v[j], p.v[j]);
			mx->v[j] = fmaxf(mx->v[j], p.v[j]);
		}
	}
	if (!m->cv.num)
		*mn = *mx = F3(0, 0, 0);
}

/* vertex -> corners (CSR) */
struct vcsr {
	uint32_t *off, *list;
};

static void vcsr_build(struct vcsr *v, const struct pm *m)
{
	size_t np = m->pos.num;
	v->off = bzalloc(sizeof(uint32_t) * (np + 1));
	v->list = bmalloc(sizeof(uint32_t) * (m->cv.num + 1));
	for (size_t c = 0; c < m->cv.num; c++)
		v->off[m->cv.array[c] + 1]++;
	for (size_t i = 0; i < np; i++)
		v->off[i + 1] += v->off[i];
	uint32_t *fill = bmemdup(v->off, sizeof(uint32_t) * (np + 1));
	for (size_t c = 0; c < m->cv.num; c++)
		v->list[fill[m->cv.array[c]]++] = (uint32_t)c;
	bfree(fill);
}

static void vcsr_free(struct vcsr *v)
{
	bfree(v->off);
	bfree(v->list);
}

/* edges: corner c is the directed edge cv[c] -> cv[next(c)] */
struct edges {
	uint32_t num;
	uint32_t *c0, *c1; /* first / second corner using the edge (c1 = UINT32_MAX if none) */
	uint32_t *cnt;
	uint32_t *ce; /* corner -> edge */
};

static void edges_build(struct edges *E, const struct pm *m)
{
	size_t nc = m->cv.num;
	E->c0 = bmalloc(sizeof(uint32_t) * (nc + 1));
	E->c1 = bmalloc(sizeof(uint32_t) * (nc + 1));
	E->cnt = bzalloc(sizeof(uint32_t) * (nc + 1));
	E->ce = bmalloc(sizeof(uint32_t) * (nc + 1));
	E->num = 0;
	struct hm h;
	hm_init(&h, nc);
	for (uint32_t f = 0; f < m->fs.num; f++) {
		for (uint32_t k = 0; k < m->fn.array[f]; k++) {
			uint32_t c = m->fs.array[f] + k;
			uint32_t a = m->cv.array[c], b = m->cv.array[c_next(m, f, c)];
			uint64_t key = a < b ? ((uint64_t)a << 32 | b) : ((uint64_t)b << 32 | a);
			uint32_t *slot = hm_get(&h, key);
			if (*slot == UINT32_MAX) {
				*slot = E->num;
				E->c0[E->num] = c;
				E->c1[E->num] = UINT32_MAX;
				E->num++;
			}
			uint32_t e = *slot;
			if (E->cnt[e] == 1)
				E->c1[e] = c;
			E->cnt[e]++;
			E->ce[c] = e;
		}
	}
	hm_free(&h);
}

static void edges_free(struct edges *E)
{
	bfree(E->c0);
	bfree(E->c1);
	bfree(E->cnt);
	bfree(E->ce);
}

static float corner_angle(const struct pm *m, uint32_t f, uint32_t c)
{
	f3 p = m->pos.array[m->cv.array[c]];
	f3 a = norm3(sub3(m->pos.array[m->cv.array[c_prev(m, f, c)]], p));
	f3 b = norm3(sub3(m->pos.array[m->cv.array[c_next(m, f, c)]], p));
	return acosf(m3d_clampf(dot3(a, b), -1.0f, 1.0f));
}

/* smooth (angle weighted) vertex normals */
static f3 *pm_vertex_normals(const struct pm *m)
{
	f3 *vn = bzalloc(sizeof(f3) * (m->pos.num + 1));
	for (uint32_t f = 0; f < m->fs.num; f++) {
		f3 n = pm_face_normal(m, f, NULL);
		for (uint32_t k = 0; k < m->fn.array[f]; k++) {
			uint32_t c = m->fs.array[f] + k;
			uint32_t v = m->cv.array[c];
			vn[v] = add3(vn[v], mul3(n, corner_angle(m, f, c)));
		}
	}
	for (size_t i = 0; i < m->pos.num; i++)
		vn[i] = norm3(vn[i]);
	return vn;
}

/* merge coincident positions, drop repeated corners and degenerate faces */
static void pm_weld(struct pm *m, float eps)
{
	struct hm h;
	hm_init(&h, m->pos.num);
	uint32_t *remap = bmalloc(sizeof(uint32_t) * (m->pos.num + 1));
	for (uint32_t i = 0; i < m->pos.num; i++) {
		uint32_t *slot = hm_get(&h, pos_key(m->pos.array[i], eps));
		if (*slot == UINT32_MAX)
			*slot = i;
		remap[i] = *slot;
	}
	hm_free(&h);
	struct pm o = {0};
	o.pos = m->pos;
	da_init(m->pos);
	DARRAY(uint32_t) tv;
	DARRAY(f2) tu;
	da_init(tv);
	da_init(tu);
	for (uint32_t f = 0; f < m->fs.num; f++) {
		tv.num = tu.num = 0;
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		for (uint32_t k = 0; k < n; k++) {
			uint32_t v = remap[m->cv.array[s + k]];
			if (tv.num && tv.array[tv.num - 1] == v)
				continue;
			da_push_back(tv, &v);
			da_push_back(tu, &m->uv.array[s + k]);
		}
		while (tv.num > 1 && tv.array[0] == tv.array[tv.num - 1]) {
			tv.num--;
			tu.num--;
		}
		if (tv.num >= 3)
			pm_add_face(&o, m->fm.array[f], (uint32_t)tv.num, tv.array, tu.array);
	}
	da_free(tv);
	da_free(tu);
	bfree(remap);
	pm_free(m);
	*m = o;
}

/* removes face pairs with the same vertex set (internal walls left by welding touching copies) */
static void pm_drop_internal(struct pm *m)
{
	uint32_t nf = (uint32_t)m->fs.num;
	uint64_t *key = bmalloc(sizeof(uint64_t) * (nf + 1));
	struct hm h;
	hm_init(&h, nf);
	uint32_t *cnt = bzalloc(sizeof(uint32_t) * (nf + 1));
	uint32_t *id = bmalloc(sizeof(uint32_t) * (nf + 1));
	for (uint32_t f = 0; f < nf; f++) {
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		uint64_t sum = 0, x = 0;
		for (uint32_t k = 0; k < n; k++) {
			uint64_t v = mix64(m->cv.array[s + k] + 1);
			sum += v;
			x ^= v * 31;
		}
		key[f] = mix64(sum ^ (x << 1) ^ n);
		uint32_t *slot = hm_get(&h, key[f]);
		if (*slot == UINT32_MAX)
			*slot = f;
		id[f] = *slot;
		cnt[*slot]++;
	}
	hm_free(&h);
	bool any = false;
	for (uint32_t f = 0; f < nf && !any; f++)
		any = cnt[id[f]] > 1;
	if (any) {
		struct pm o = {0};
		o.pos = m->pos;
		da_init(m->pos);
		for (uint32_t f = 0; f < nf; f++)
			if (cnt[id[f]] == 1)
				pm_add_face(&o, m->fm.array[f], m->fn.array[f], &m->cv.array[m->fs.array[f]],
					    &m->uv.array[m->fs.array[f]]);
		pm_free(m);
		*m = o;
	}
	bfree(key);
	bfree(cnt);
	bfree(id);
}

/* merge coplanar triangle pairs into quads (better subdivision / bevel topology) */
static void pm_quadify(struct pm *m)
{
	struct edges E;
	edges_build(&E, m);
	uint32_t *cf = pm_corner_face(m);
	uint32_t nf = (uint32_t)m->fs.num;
	uint32_t *pair = bmalloc(sizeof(uint32_t) * (nf + 1)); /* f -> shared corner in f, or MAX */
	uint32_t *mate = bmalloc(sizeof(uint32_t) * (nf + 1));
	memset(pair, 0xff, sizeof(uint32_t) * (nf + 1));
	f3 *fnrm = bmalloc(sizeof(f3) * (nf + 1));
	for (uint32_t f = 0; f < nf; f++)
		fnrm[f] = pm_face_normal(m, f, NULL);
	for (uint32_t e = 0; e < E.num; e++) {
		if (E.cnt[e] != 2)
			continue;
		uint32_t ca = E.c0[e], cb = E.c1[e], fa = cf[ca], fb = cf[cb];
		if (fa == fb || m->fn.array[fa] != 3 || m->fn.array[fb] != 3 || pair[fa] != UINT32_MAX ||
		    pair[fb] != UINT32_MAX || m->fm.array[fa] != m->fm.array[fb])
			continue;
		if (dot3(fnrm[fa], fnrm[fb]) < 0.9995f)
			continue;
		/* the shared edge must be the longest edge (the diagonal) of both triangles */
		bool ok = true;
		uint32_t cs[2] = {ca, cb}, fs2[2] = {fa, fb};
		for (int t = 0; t < 2 && ok; t++) {
			uint32_t c = cs[t], f = fs2[t];
			float le = len3(sub3(m->pos.array[m->cv.array[c_next(m, f, c)]], m->pos.array[m->cv.array[c]]));
			for (uint32_t k = 0; k < 3; k++) {
				uint32_t c2 = m->fs.array[f] + k;
				float l2 = len3(sub3(m->pos.array[m->cv.array[c_next(m, f, c2)]], m->pos.array[m->cv.array[c2]]));
				if (l2 > le * 1.0001f)
					ok = false;
			}
		}
		if (!ok)
			continue;
		pair[fa] = ca;
		pair[fb] = cb;
		mate[fa] = fb;
		mate[fb] = fa;
	}
	struct pm o = {0};
	o.pos = m->pos;
	da_init(m->pos);
	for (uint32_t f = 0; f < nf; f++) {
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		if (pair[f] == UINT32_MAX) {
			pm_add_face(&o, m->fm.array[f], n, &m->cv.array[s], &m->uv.array[s]);
			continue;
		}
		uint32_t g = mate[f];
		if (g < f)
			continue; /* emitted with its mate */
		uint32_t c0 = pair[f], c1 = pair[g];
		uint32_t ca = c0, cbn = c_next(m, f, c0), cx = c_prev(m, f, c0), cy = c_prev(m, g, c1);
		uint32_t v[4] = {m->cv.array[cx], m->cv.array[ca], m->cv.array[cy], m->cv.array[cbn]};
		f2 uv[4] = {m->uv.array[cx], m->uv.array[ca], m->uv.array[cy], m->uv.array[cbn]};
		pm_add_face(&o, m->fm.array[f], 4, v, uv);
	}
	bfree(pair);
	bfree(mate);
	bfree(fnrm);
	bfree(cf);
	edges_free(&E);
	pm_free(m);
	*m = o;
}

static void pm_triangulate(struct pm *m)
{
	bool all = true;
	for (size_t f = 0; f < m->fs.num && all; f++)
		all = m->fn.array[f] == 3;
	if (all)
		return;
	struct pm o = {0};
	o.pos = m->pos;
	da_init(m->pos);
	for (uint32_t f = 0; f < m->fs.num; f++) {
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		for (uint32_t k = 1; k + 1 < n; k++) {
			uint32_t v[3] = {m->cv.array[s], m->cv.array[s + k], m->cv.array[s + k + 1]};
			f2 uv[3] = {m->uv.array[s], m->uv.array[s + k], m->uv.array[s + k + 1]};
			pm_add_face(&o, m->fm.array[f], 3, v, uv);
		}
	}
	pm_free(m);
	*m = o;
}

/* ------------------------------------------------------------------ input */

static void pm_add_tris(struct pm *m, struct hm *weld, const struct m3d_vertex *verts, uint32_t nv,
			const uint32_t *idx, uint32_t first, uint32_t count, int mat, const struct matrix4 *xf)
{
	for (uint32_t t = first; t + 3 <= first + count; t += 3) {
		uint32_t v[3];
		f2 uv[3];
		bool bad = false;
		for (int k = 0; k < 3; k++) {
			uint32_t i = idx[t + k];
			if (i >= nv) {
				bad = true;
				break;
			}
			f3 p;
			if (xf) {
				struct vec3 w;
				m3d_xform_pointf(&w, verts[i].pos, xf);
				p = F3(w.x, w.y, w.z);
			} else {
				p = F3(verts[i].pos[0], verts[i].pos[1], verts[i].pos[2]);
			}
			uint32_t *slot = hm_get(weld, pos_key(p, 1e-6f));
			if (*slot == UINT32_MAX)
				*slot = pm_add_pos(m, p);
			v[k] = *slot;
			uv[k].v[0] = verts[i].uv[0];
			uv[k].v[1] = verts[i].uv[1];
		}
		if (bad || v[0] == v[1] || v[1] == v[2] || v[0] == v[2])
			continue;
		pm_add_face(m, mat, 3, v, uv);
	}
}

static void pm_from_bake(struct pm *m, const struct m3d_mod_bake *b)
{
	struct hm h;
	hm_init(&h, b->num_verts);
	for (uint32_t s = 0; s < b->num_subs; s++)
		pm_add_tris(m, &h, b->verts, b->num_verts, b->indices, b->subs[s].first_index, b->subs[s].num_indices,
			    b->subs[s].material, NULL);
	hm_free(&h);
}

static void pm_from_asset(struct pm *m, const m3d_asset *a)
{
	size_t total = 0;
	for (uint32_t i = 0; i < a->num_meshes; i++)
		total += a->meshes[i].num_verts;
	struct hm h;
	hm_init(&h, total * (a->num_nodes ? 2 : 1));
	uint32_t count = a->num_nodes ? a->num_nodes : a->num_meshes;
	for (uint32_t k = 0; k < count; k++) {
		int mi = a->num_nodes ? a->nodes[k].mesh : (int)k;
		if (mi < 0 || (uint32_t)mi >= a->num_meshes)
			continue;
		const struct m3d_mesh *me = &a->meshes[mi];
		const struct matrix4 *xf = a->num_nodes ? (const struct matrix4 *)a->nodes[k].world : NULL;
		if (me->num_subs) {
			for (uint32_t s = 0; s < me->num_subs; s++)
				pm_add_tris(m, &h, me->verts, me->num_verts, me->indices, me->subs[s].first_index,
					    me->subs[s].num_indices, me->subs[s].material, xf);
		} else {
			pm_add_tris(m, &h, me->verts, me->num_verts, me->indices, 0, me->num_indices, -1, xf);
		}
	}
	hm_free(&h);
}

/* ------------------------------------------------------------------ output */

static void pm_to_mesh(const struct pm *m, float angle_deg, bool weighted, struct m3d_mesh *out)
{
	uint32_t nf = (uint32_t)m->fs.num, nc = (uint32_t)m->cv.num;
	f3 *fnrm = bmalloc(sizeof(f3) * (nf + 1));
	float *farea = bmalloc(sizeof(float) * (nf + 1));
	for (uint32_t f = 0; f < nf; f++)
		fnrm[f] = pm_face_normal(m, f, &farea[f]);
	uint32_t *cf = pm_corner_face(m);
	struct vcsr vc;
	vcsr_build(&vc, m);
	float lim = angle_deg >= 179.9f ? -2.0f : cosf(angle_deg * (float)M_PI / 180.0f);
	float *cw = bmalloc(sizeof(float) * (nc + 1));
	for (uint32_t c = 0; c < nc; c++)
		cw[c] = weighted ? farea[cf[c]] : corner_angle(m, cf[c], c);

	DARRAY(struct m3d_vertex) verts;
	da_init(verts);
	uint32_t *cout = bmalloc(sizeof(uint32_t) * (nc + 1));
	struct hm h;
	hm_init(&h, nc);
	for (uint32_t c = 0; c < nc; c++) {
		uint32_t f = cf[c], v = m->cv.array[c];
		f3 n = F3(0, 0, 0);
		for (uint32_t i = vc.off[v]; i < vc.off[v + 1]; i++) {
			uint32_t c2 = vc.list[i], g = cf[c2];
			if (g == f || dot3(fnrm[f], fnrm[g]) >= lim)
				n = add3(n, mul3(fnrm[g], cw[c2]));
		}
		n = norm3(n);
		if (dot3(n, n) < 0.5f)
			n = fnrm[f];
		if (dot3(n, n) < 0.5f)
			n = F3(0, 1, 0);
		int32_t q[3];
		for (int j = 0; j < 3; j++)
			q[j] = (int32_t)lrintf(n.v[j] * 30000.0f);
		f2 uv = m->uv.array[c];
		uint64_t key = mix64(v) ^ fnv(1469598103934665603ULL, q, sizeof(q)) ^ mix64(fnv(7, uv.v, sizeof(uv.v)));
		uint32_t *slot = hm_get(&h, key);
		if (*slot == UINT32_MAX) {
			struct m3d_vertex *o = da_push_back_new(verts);
			memcpy(o->pos, m->pos.array[v].v, 12);
			memcpy(o->normal, n.v, 12);
			memcpy(o->uv, uv.v, 8);
			*slot = (uint32_t)verts.num - 1;
		}
		cout[c] = *slot;
	}
	hm_free(&h);

	/* triangles grouped by material */
	DARRAY(uint32_t) idx;
	DARRAY(struct m3d_submesh) subs;
	DARRAY(int) mats;
	da_init(idx);
	da_init(subs);
	da_init(mats);
	for (uint32_t f = 0; f < nf; f++) {
		bool seen = false;
		for (size_t i = 0; i < mats.num && !seen; i++)
			seen = mats.array[i] == m->fm.array[f];
		if (!seen)
			da_push_back(mats, &m->fm.array[f]);
	}
	for (size_t mi = 0; mi < mats.num; mi++) {
		struct m3d_submesh sm = {(uint32_t)idx.num, 0, mats.array[mi]};
		for (uint32_t f = 0; f < nf; f++) {
			if (m->fm.array[f] != mats.array[mi])
				continue;
			uint32_t s = m->fs.array[f], n = m->fn.array[f];
			/* quads: split along the shorter diagonal */
			uint32_t r = 0;
			if (n == 4) {
				float d0 = len3(sub3(m->pos.array[m->cv.array[s]], m->pos.array[m->cv.array[s + 2]]));
				float d1 = len3(sub3(m->pos.array[m->cv.array[s + 1]], m->pos.array[m->cv.array[s + 3]]));
				r = d1 < d0 * 0.999f ? 1 : 0;
			}
			for (uint32_t k = 1; k + 1 < n; k++) {
				uint32_t t[3] = {cout[s + r], cout[s + (r + k) % n], cout[s + (r + k + 1) % n]};
				da_push_back_array(idx, t, 3);
			}
		}
		sm.num_indices = (uint32_t)idx.num - sm.first_index;
		if (sm.num_indices)
			da_push_back(subs, &sm);
	}
	out->verts = verts.array;
	out->num_verts = (uint32_t)verts.num;
	out->indices = idx.array;
	out->num_indices = (uint32_t)idx.num;
	out->subs = subs.array;
	out->num_subs = (uint32_t)subs.num;
	da_free(mats);
	bfree(cout);
	bfree(cw);
	vcsr_free(&vc);
	bfree(cf);
	bfree(fnrm);
	bfree(farea);
}

/* ------------------------------------------------------------------ modifiers */

struct ectx {
	m3d_scene *s;
	struct m3d_node *n;
	bool viewport;
	double time;
	float smooth_angle;
	bool weighted;
};

static void mod_mirror(struct pm *m, const struct m3d_modifier *md)
{
	for (int axis = 0; axis < 3; axis++) {
		if (!(md->axes & (1 << axis)))
			continue;
		uint32_t np = (uint32_t)m->pos.num, nf = (uint32_t)m->fs.num;
		uint32_t *map = bmalloc(sizeof(uint32_t) * (np + 1));
		float merge = fmaxf(md->merge, 0.0f);
		for (uint32_t i = 0; i < np; i++) {
			f3 p = m->pos.array[i];
			if (fabsf(p.v[axis]) <= merge) {
				m->pos.array[i].v[axis] = 0.0f;
				map[i] = i;
			} else {
				p.v[axis] = -p.v[axis];
				map[i] = pm_add_pos(m, p);
			}
		}
		DARRAY(uint32_t) tv;
		DARRAY(f2) tu;
		da_init(tv);
		da_init(tu);
		for (uint32_t f = 0; f < nf; f++) {
			uint32_t s = m->fs.array[f], n = m->fn.array[f];
			tv.num = tu.num = 0;
			bool moved = false;
			for (uint32_t k = n; k-- > 0;) {
				uint32_t v = map[m->cv.array[s + k]];
				moved |= v != m->cv.array[s + k];
				da_push_back(tv, &v);
				da_push_back(tu, &m->uv.array[s + k]);
			}
			if (moved) /* faces lying on the plane would only duplicate themselves */
				pm_add_face(m, m->fm.array[f], n, tv.array, tu.array);
		}
		da_free(tv);
		da_free(tu);
		bfree(map);
	}
}

static void mod_array(struct pm *m, const struct m3d_modifier *md, struct ectx *x)
{
	int count = md->count < 1 ? 1 : (md->count > 1000 ? 1000 : md->count);
	if (count <= 1)
		return;
	f3 mn, mx;
	pm_bounds(m, &mn, &mx);
	f3 t = F3(md->offset[0] * (mx.v[0] - mn.v[0]), md->offset[1] * (mx.v[1] - mn.v[1]),
		  md->offset[2] * (mx.v[2] - mn.v[2]));
	struct matrix4 om;
	bool obj = offset_matrix(x->s, x->n, md->object, &om);
	uint32_t np = (uint32_t)m->pos.num, nf = (uint32_t)m->fs.num;
	if ((uint64_t)nf * (uint64_t)count > 4000000ULL)
		return;
	f3 *cur = bmemdup(m->pos.array, sizeof(f3) * np);
	for (int k = 1; k < count; k++) {
		uint32_t base = (uint32_t)m->pos.num;
		for (uint32_t i = 0; i < np; i++) {
			f3 p = cur[i];
			if (obj) {
				struct vec3 w;
				m3d_xform_pointf(&w, p.v, &om);
				p = F3(w.x, w.y, w.z);
			}
			p = add3(p, t);
			cur[i] = p;
			pm_add_pos(m, p);
		}
		for (uint32_t f = 0; f < nf; f++) {
			uint32_t s = m->fs.array[f], n = m->fn.array[f];
			uint32_t v[64];
			f2 uv[64];
			if (n > 64)
				continue;
			for (uint32_t c = 0; c < n; c++) {
				v[c] = m->cv.array[s + c] + base;
				uv[c] = m->uv.array[s + c];
			}
			pm_add_face(m, m->fm.array[f], n, v, uv);
		}
	}
	bfree(cur);
	if (md->merge > 0.0f) {
		pm_weld(m, md->merge); /* joins copies that touch */
		pm_drop_internal(m);
	}
}

static void pm_subdivide(struct pm *m)
{
	struct edges E;
	edges_build(&E, m);
	uint32_t *cf = pm_corner_face(m);
	uint32_t np = (uint32_t)m->pos.num, nf = (uint32_t)m->fs.num, ne = E.num;
	f3 *P = m->pos.array;
	f3 *fp = bzalloc(sizeof(f3) * (nf + 1));
	f2 *fuv = bzalloc(sizeof(f2) * (nf + 1));
	f3 *fsum = bzalloc(sizeof(f3) * (np + 1)), *esum = bzalloc(sizeof(f3) * (np + 1)),
	   *bsum = bzalloc(sizeof(f3) * (np + 1));
	uint32_t *fcnt = bzalloc(sizeof(uint32_t) * (np + 1)), *ecnt = bzalloc(sizeof(uint32_t) * (np + 1)),
		 *bcnt = bzalloc(sizeof(uint32_t) * (np + 1));
	for (uint32_t f = 0; f < nf; f++) {
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		f3 c = F3(0, 0, 0);
		f2 u = {{0, 0}};
		for (uint32_t k = 0; k < n; k++) {
			c = add3(c, P[m->cv.array[s + k]]);
			u.v[0] += m->uv.array[s + k].v[0];
			u.v[1] += m->uv.array[s + k].v[1];
		}
		fp[f] = mul3(c, 1.0f / (float)n);
		fuv[f].v[0] = u.v[0] / (float)n;
		fuv[f].v[1] = u.v[1] / (float)n;
		for (uint32_t k = 0; k < n; k++) {
			uint32_t v = m->cv.array[s + k];
			fsum[v] = add3(fsum[v], fp[f]);
			fcnt[v]++;
		}
	}
	f3 *ep = bmalloc(sizeof(f3) * (ne + 1));
	for (uint32_t e = 0; e < ne; e++) {
		uint32_t c0 = E.c0[e], f0 = cf[c0];
		uint32_t a = m->cv.array[c0], b = m->cv.array[c_next(m, f0, c0)];
		f3 mid = mul3(add3(P[a], P[b]), 0.5f);
		esum[a] = add3(esum[a], mid);
		esum[b] = add3(esum[b], mid);
		ecnt[a]++;
		ecnt[b]++;
		if (E.cnt[e] == 2) {
			ep[e] = mul3(add3(add3(P[a], P[b]), add3(fp[f0], fp[cf[E.c1[e]]])), 0.25f);
		} else {
			ep[e] = mid;
			bsum[a] = add3(bsum[a], P[b]);
			bsum[b] = add3(bsum[b], P[a]);
			bcnt[a]++;
			bcnt[b]++;
		}
	}
	struct pm o = {0};
	for (uint32_t v = 0; v < np; v++) {
		f3 p = P[v], r;
		if (bcnt[v]) {
			r = bcnt[v] == 2 ? mul3(add3(mul3(p, 6.0f), bsum[v]), 0.125f) : p;
		} else if (ecnt[v] >= 3 && fcnt[v]) {
			float n = (float)ecnt[v];
			f3 Q = mul3(fsum[v], 1.0f / (float)fcnt[v]), R = mul3(esum[v], 1.0f / n);
			r = mul3(add3(add3(Q, mul3(R, 2.0f)), mul3(p, n - 3.0f)), 1.0f / n);
		} else {
			r = p;
		}
		pm_add_pos(&o, r);
	}
	for (uint32_t e = 0; e < ne; e++)
		pm_add_pos(&o, ep[e]);
	for (uint32_t f = 0; f < nf; f++)
		pm_add_pos(&o, fp[f]);
	for (uint32_t f = 0; f < nf; f++) {
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		for (uint32_t k = 0; k < n; k++) {
			uint32_t c = s + k, cn = c_next(m, f, c), cp = c_prev(m, f, c);
			uint32_t v[4] = {m->cv.array[c], np + E.ce[c], np + ne + f, np + E.ce[cp]};
			f2 uv[4] = {m->uv.array[c], lerp2(m->uv.array[c], m->uv.array[cn], 0.5f), fuv[f],
				    lerp2(m->uv.array[cp], m->uv.array[c], 0.5f)};
			pm_add_face(&o, m->fm.array[f], 4, v, uv);
		}
	}
	bfree(fp);
	bfree(fuv);
	bfree(fsum);
	bfree(esum);
	bfree(bsum);
	bfree(fcnt);
	bfree(ecnt);
	bfree(bcnt);
	bfree(ep);
	bfree(cf);
	edges_free(&E);
	pm_free(m);
	*m = o;
}

static void mod_subsurf(struct pm *m, const struct m3d_modifier *md, struct ectx *x)
{
	int levels = x->viewport ? md->levels : md->render_levels;
	levels = levels < 0 ? 0 : (levels > 4 ? 4 : levels);
	for (int i = 0; i < levels; i++) {
		if (m->cv.num * 4 > 8000000) /* guard against runaway geometry */
			break;
		pm_subdivide(m);
	}
}

static void mod_solidify(struct pm *m, const struct m3d_modifier *md)
{
	float t = md->thickness;
	if (fabsf(t) < 1e-7f)
		return;
	float off = m3d_clampf(md->shell_offset, -1.0f, 1.0f);
	float o1 = t * (1.0f + off) * 0.5f, o2 = -t * (1.0f - off) * 0.5f;
	f3 *vn = pm_vertex_normals(m);
	struct edges E;
	edges_build(&E, m);
	uint32_t *cf = pm_corner_face(m);
	uint32_t np = (uint32_t)m->pos.num, nf = (uint32_t)m->fs.num;
	for (uint32_t v = 0; v < np; v++) {
		f3 p = m->pos.array[v];
		m->pos.array[v] = add3(p, mul3(vn[v], o1));
		pm_add_pos(m, add3(p, mul3(vn[v], o2)));
	}
	DARRAY(uint32_t) tv;
	DARRAY(f2) tu;
	da_init(tv);
	da_init(tu);
	for (uint32_t f = 0; f < nf; f++) {
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		tv.num = tu.num = 0;
		for (uint32_t k = n; k-- > 0;) {
			uint32_t v = m->cv.array[s + k] + np;
			da_push_back(tv, &v);
			da_push_back(tu, &m->uv.array[s + k]);
		}
		pm_add_face(m, m->fm.array[f], n, tv.array, tu.array);
	}
	for (uint32_t e = 0; e < E.num; e++) {
		if (E.cnt[e] != 1)
			continue;
		uint32_t c0 = E.c0[e], f = cf[c0], cn = c_next(m, f, c0);
		uint32_t a = m->cv.array[c0], b = m->cv.array[cn];
		uint32_t v[4] = {b, a, a + np, b + np};
		f2 uv[4] = {m->uv.array[cn], m->uv.array[c0], m->uv.array[c0], m->uv.array[cn]};
		pm_add_face(m, m->fm.array[f], 4, v, uv);
	}
	da_free(tv);
	da_free(tu);
	bfree(cf);
	edges_free(&E);
	bfree(vn);
}

static f3 bez(f3 a, f3 c, f3 b, float t)
{
	float u = 1.0f - t;
	return add3(add3(mul3(a, u * u), mul3(c, 2.0f * u * t)), mul3(b, t * t));
}

static void mod_bevel(struct pm *m, const struct m3d_modifier *md)
{
	float W = md->width;
	if (W <= 1e-6f)
		return;
	int seg = md->segments < 1 ? 1 : (md->segments > 8 ? 8 : md->segments);
	float lim = cosf(m3d_clampf(md->angle, 0.0f, 180.0f) * (float)M_PI / 180.0f);
	struct edges E;
	edges_build(&E, m);
	uint32_t *cf = pm_corner_face(m);
	uint32_t nf = (uint32_t)m->fs.num, nc = (uint32_t)m->cv.num, np = (uint32_t)m->pos.num;
	f3 *fnrm = bmalloc(sizeof(f3) * (nf + 1));
	for (uint32_t f = 0; f < nf; f++)
		fnrm[f] = pm_face_normal(m, f, NULL);
	bool *bev = bzalloc(sizeof(bool) * (E.num + 1));
	for (uint32_t e = 0; e < E.num; e++)
		bev[e] = E.cnt[e] == 2 && dot3(fnrm[cf[E.c0[e]]], fnrm[cf[E.c1[e]]]) < lim;

	struct pm o = {0};
	/* corner points: face corners pulled away from beveled edges inside the face plane */
	uint32_t *cp = bmalloc(sizeof(uint32_t) * (nc + 1));
	for (uint32_t c = 0; c < nc; c++) {
		uint32_t f = cf[c], cpv = c_prev(m, f, c), cn = c_next(m, f, c);
		f3 v = m->pos.array[m->cv.array[c]];
		f3 du = sub3(m->pos.array[m->cv.array[cpv]], v), dw = sub3(m->pos.array[m->cv.array[cn]], v);
		float lu = len3(du), lw = len3(dw);
		f3 a = norm3(du), b = norm3(dw);
		float sn = len3(cross3(a, b));
		f3 p = v;
		if (sn > 1e-4f) {
			float s = (bev[E.ce[c]] ? W : 0.0f) / sn;  /* along a: distance from the next edge */
			float t = (bev[E.ce[cpv]] ? W : 0.0f) / sn; /* along b: distance from the previous edge */
			s = fminf(s, lu * 0.5f);
			t = fminf(t, lw * 0.5f);
			p = add3(add3(v, mul3(a, s)), mul3(b, t));
		}
		cp[c] = pm_add_pos(&o, p);
	}
	for (uint32_t f = 0; f < nf; f++) {
		uint32_t s = m->fs.array[f], n = m->fn.array[f];
		pm_add_face(&o, m->fm.array[f], n, &cp[s], &m->uv.array[s]);
	}
	/* edge strips: points per (edge, end, step), step 0 = c0 face side, es = c1 face side */
	uint32_t stride = (uint32_t)seg + 1;
	uint32_t *ept = bmalloc(sizeof(uint32_t) * ((size_t)E.num * 2 * stride + 1));
	uint8_t *es = bzalloc(E.num + 1);
	for (uint32_t e = 0; e < E.num; e++) {
		if (E.cnt[e] != 2)
			continue;
		uint32_t c0 = E.c0[e], c1 = E.c1[e], f = cf[c0], g = cf[c1];
		uint32_t c0n = c_next(m, f, c0), c1n = c_next(m, g, c1);
		/* end 0 = vertex cv[c0], end 1 = vertex cv[c0n] */
		uint32_t pf[2] = {cp[c0], cp[c0n]}, pg[2] = {cp[c1n], cp[c1]};
		uint32_t vv[2] = {m->cv.array[c0], m->cv.array[c0n]};
		int k = bev[e] ? seg : 1;
		es[e] = (uint8_t)k;
		f3 dir = norm3(sub3(m->pos.array[vv[1]], m->pos.array[vv[0]]));
		for (int end = 0; end < 2; end++) {
			uint32_t *row = &ept[((size_t)e * 2 + end) * stride];
			row[0] = pf[end];
			row[k] = pg[end];
			f3 A = o.pos.array[pf[end]], B = o.pos.array[pg[end]], V = m->pos.array[vv[end]];
			float da = dot3(sub3(A, V), dir), db = dot3(sub3(B, V), dir);
			f3 C = add3(V, mul3(dir, (da + db) * 0.5f));
			for (int j = 1; j < k; j++)
				row[j] = pm_add_pos(&o, bez(A, C, B, (float)j / (float)k));
		}
		f2 uf[2] = {m->uv.array[c0], m->uv.array[c0n]}, ug[2] = {m->uv.array[c1n], m->uv.array[c1]};
		uint32_t *r0 = &ept[((size_t)e * 2) * stride], *r1 = &ept[((size_t)e * 2 + 1) * stride];
		for (int j = 0; j < k; j++) {
			uint32_t v[4] = {r1[j], r0[j], r0[j + 1], r1[j + 1]};
			float t0 = (float)j / (float)k, t1 = (float)(j + 1) / (float)k;
			f2 uv[4] = {lerp2(uf[1], ug[1], t0), lerp2(uf[0], ug[0], t0), lerp2(uf[0], ug[0], t1),
				    lerp2(uf[1], ug[1], t1)};
			pm_add_face(&o, m->fm.array[f], 4, v, uv);
		}
	}
	/* vertex caps: walk around each closed vertex fan */
	struct vcsr vc;
	vcsr_build(&vc, m);
	DARRAY(uint32_t) ring;
	DARRAY(f2) ruv;
	da_init(ring);
	da_init(ruv);
	for (uint32_t v = 0; v < np; v++) {
		uint32_t deg = vc.off[v + 1] - vc.off[v];
		if (deg < 3)
			continue;
		uint32_t start = vc.list[vc.off[v]], c = start;
		ring.num = ruv.num = 0;
		bool closed = false;
		for (uint32_t guard = 0; guard <= deg; guard++) {
			uint32_t f = cf[c];
			da_push_back(ring, &cp[c]);
			da_push_back(ruv, &m->uv.array[c]);
			uint32_t e = E.ce[c];
			if (E.cnt[e] != 2)
				break;
			bool fside = E.c0[e] == c;
			uint32_t other = fside ? E.c1[e] : E.c0[e];
			int end = m->cv.array[E.c0[e]] == v ? 0 : 1;
			uint32_t *row = &ept[((size_t)e * 2 + end) * stride];
			int k = es[e];
			for (int j = 1; j < k; j++) {
				uint32_t idx = row[fside ? j : k - j];
				da_push_back(ring, &idx);
				da_push_back(ruv, &m->uv.array[c]);
			}
			c = c_next(m, cf[other], other); /* the corner at v in the other face */
			(void)f;
			if (c == start) {
				closed = true;
				break;
			}
		}
		if (!closed || ring.num < 3)
			continue;
		/* drop coincident neighbours */
		uint32_t w = 0;
		for (uint32_t i = 0; i < ring.num; i++) {
			f3 p = o.pos.array[ring.array[i]];
			if (w && len3(sub3(p, o.pos.array[ring.array[w - 1]])) < 1e-7f)
				continue;
			ring.array[w] = ring.array[i];
			ruv.array[w] = ruv.array[i];
			w++;
		}
		while (w > 1 && len3(sub3(o.pos.array[ring.array[0]], o.pos.array[ring.array[w - 1]])) < 1e-7f)
			w--;
		if (w < 3)
			continue;
		/* orient like the surrounding faces */
		f3 nn = F3(0, 0, 0), ref = F3(0, 0, 0);
		for (uint32_t i = 0; i < w; i++) {
			f3 a = o.pos.array[ring.array[i]], b = o.pos.array[ring.array[(i + 1) % w]];
			nn = add3(nn, cross3(a, b));
		}
		for (uint32_t i = vc.off[v]; i < vc.off[v + 1]; i++)
			ref = add3(ref, fnrm[cf[vc.list[i]]]);
		if (dot3(nn, ref) < 0.0f) {
			for (uint32_t i = 0; i < w / 2; i++) {
				uint32_t t = ring.array[i];
				ring.array[i] = ring.array[w - 1 - i];
				ring.array[w - 1 - i] = t;
				f2 tu = ruv.array[i];
				ruv.array[i] = ruv.array[w - 1 - i];
				ruv.array[w - 1 - i] = tu;
			}
		}
		pm_add_face(&o, m->fm.array[cf[start]], w, ring.array, ruv.array);
	}
	da_free(ring);
	da_free(ruv);
	vcsr_free(&vc);
	bfree(es);
	bfree(ept);
	bfree(cp);
	bfree(bev);
	bfree(fnrm);
	bfree(cf);
	edges_free(&E);
	pm_free(m);
	*m = o;
	pm_weld(m, 1e-6f); /* unbeveled edges close up again */
}

/* improved Perlin noise, 0..1 */
static int perm[512];
static void noise_init(void)
{
	static bool done;
	if (done)
		return;
	uint32_t s = 1337;
	for (int i = 0; i < 256; i++)
		perm[i] = i;
	for (int i = 255; i > 0; i--) {
		s = s * 1664525u + 1013904223u;
		int j = (int)((s >> 8) % (uint32_t)(i + 1));
		int t = perm[i];
		perm[i] = perm[j];
		perm[j] = t;
	}
	for (int i = 0; i < 256; i++)
		perm[256 + i] = perm[i];
	done = true;
}
static float fade(float t)
{
	return t * t * t * (t * (t * 6 - 15) + 10);
}
static float grad(int h, float x, float y, float z)
{
	h &= 15;
	float u = h < 8 ? x : y, v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
	return ((h & 1) ? -u : u) + ((h & 2) ? -v : v);
}
static float lerpf(float a, float b, float t)
{
	return a + (b - a) * t;
}
static float perlin(float x, float y, float z)
{
	int X = (int)floorf(x) & 255, Y = (int)floorf(y) & 255, Z = (int)floorf(z) & 255;
	x -= floorf(x), y -= floorf(y), z -= floorf(z);
	float u = fade(x), v = fade(y), w = fade(z);
	int A = perm[X] + Y, AA = perm[A] + Z, AB = perm[A + 1] + Z, B = perm[X + 1] + Y, BA = perm[B] + Z,
	    BB = perm[B + 1] + Z;
	return lerpf(lerpf(lerpf(grad(perm[AA], x, y, z), grad(perm[BA], x - 1, y, z), u),
			   lerpf(grad(perm[AB], x, y - 1, z), grad(perm[BB], x - 1, y - 1, z), u), v),
		     lerpf(lerpf(grad(perm[AA + 1], x, y, z - 1), grad(perm[BA + 1], x - 1, y, z - 1), u),
			   lerpf(grad(perm[AB + 1], x, y - 1, z - 1), grad(perm[BB + 1], x - 1, y - 1, z - 1), u), v),
		     w);
}
static float noise01(f3 p)
{
	float n = perlin(p.v[0], p.v[1], p.v[2]) + 0.5f * perlin(p.v[0] * 2.03f + 17.1f, p.v[1] * 2.03f, p.v[2] * 2.03f);
	return m3d_clampf(0.5f + n * 0.5f, 0.0f, 1.0f);
}

static void mod_displace(struct pm *m, const struct m3d_modifier *md)
{
	noise_init();
	gs_image_file_ex_t img = {0};
	bool tex = md->mode == 1 && md->texture && *md->texture;
	if (tex) {
		gs_image_file_ex_init(&img, md->texture, GS_IMAGE_ALPHA_STRAIGHT);
		tex = img.loaded && img.texture_data && img.cx && img.cy;
	}
	if (md->mode == 1 && !tex) {
		gs_image_file_ex_free(&img); /* no texture created: safe outside the graphics context */
		return;
	}
	f3 *vn = pm_vertex_normals(m);
	uint32_t np = (uint32_t)m->pos.num;
	f2 *vuv = bzalloc(sizeof(f2) * (np + 1));
	for (size_t c = 0; c < m->cv.num; c++)
		vuv[m->cv.array[c]] = m->uv.array[c];
	float sc = md->scale > 1e-4f ? md->scale : 1e-4f;
	for (uint32_t v = 0; v < np; v++) {
		f3 p = m->pos.array[v];
		float val;
		if (tex) {
			float u = vuv[v].v[0] - floorf(vuv[v].v[0]), w = vuv[v].v[1] - floorf(vuv[v].v[1]);
			uint32_t x = (uint32_t)(u * (float)img.cx) % img.cx, y = (uint32_t)(w * (float)img.cy) % img.cy;
			const uint8_t *px = img.texture_data + ((size_t)y * img.cx + x) * 4;
			val = ((float)px[0] + (float)px[1] + (float)px[2]) / 765.0f; /* RGBA or BGRA */
		} else {
			val = noise01(mul3(p, 1.0f / sc));
		}
		float d = (val - md->midlevel) * md->strength;
		f3 dir = md->direction >= 0 && md->direction < 3 ? axis_vec(md->direction)
								 : vn[v];
		m->pos.array[v] = add3(p, mul3(dir, d));
	}
	bfree(vuv);
	bfree(vn);
	gs_image_file_ex_free(&img);
}

/* quadric error metric edge collapse */
static void quadric_add(double *q, f3 n, float d, double w)
{
	double a = n.v[0], b = n.v[1], c = n.v[2], dd = d;
	q[0] += w * a * a, q[1] += w * a * b, q[2] += w * a * c, q[3] += w * a * dd;
	q[4] += w * b * b, q[5] += w * b * c, q[6] += w * b * dd;
	q[7] += w * c * c, q[8] += w * c * dd, q[9] += w * dd * dd;
}
static double quadric_err(const double *q, f3 p)
{
	double x = p.v[0], y = p.v[1], z = p.v[2];
	return q[0] * x * x + 2 * q[1] * x * y + 2 * q[2] * x * z + 2 * q[3] * x + q[4] * y * y + 2 * q[5] * y * z +
	       2 * q[6] * y + q[7] * z * z + 2 * q[8] * z + q[9];
}

struct ecand {
	double cost;
	uint32_t a, b;
	f3 p;
};
static int cmp_cand(const void *x, const void *y)
{
	const struct ecand *a = x, *b = y;
	return a->cost < b->cost ? -1 : (a->cost > b->cost ? 1 : 0);
}

static void mod_decimate(struct pm *m, const struct m3d_modifier *md)
{
	float ratio = m3d_clampf(md->ratio, 0.0f, 1.0f);
	if (ratio >= 0.999f)
		return;
	pm_triangulate(m);
	uint32_t target = (uint32_t)((float)m->fs.num * ratio);
	if (target < 4)
		target = 4;
	uint32_t np = (uint32_t)m->pos.num;
	double *Q = bmalloc(sizeof(double) * 10 * (np + 1));
	uint32_t *remap = bmalloc(sizeof(uint32_t) * (np + 1));
	bool *touched = bmalloc(np + 1);
	bool *border = bmalloc(np + 1);
	for (int pass = 0; pass < 40 && m->fs.num > target; pass++) {
		memset(Q, 0, sizeof(double) * 10 * (np + 1));
		for (uint32_t f = 0; f < m->fs.num; f++) {
			float area;
			f3 n = pm_face_normal(m, f, &area);
			float d = -dot3(n, m->pos.array[m->cv.array[m->fs.array[f]]]);
			for (uint32_t k = 0; k < 3; k++)
				quadric_add(&Q[m->cv.array[m->fs.array[f] + k] * 10], n, d, area + 1e-12);
		}
		struct edges E;
		edges_build(&E, m);
		uint32_t *cf = pm_corner_face(m);
		memset(border, 0, np + 1);
		for (uint32_t e = 0; e < E.num; e++)
			if (E.cnt[e] != 2) {
				uint32_t c = E.c0[e];
				border[m->cv.array[c]] = border[m->cv.array[c_next(m, cf[c], c)]] = true;
			}
		struct ecand *cand = bmalloc(sizeof(*cand) * (E.num + 1));
		uint32_t ncand = 0;
		for (uint32_t e = 0; e < E.num; e++) {
			uint32_t c = E.c0[e];
			uint32_t a = m->cv.array[c], b = m->cv.array[c_next(m, cf[c], c)];
			if (border[a] || border[b])
				continue;
			double q[10];
			for (int j = 0; j < 10; j++)
				q[j] = Q[a * 10 + j] + Q[b * 10 + j];
			f3 opts[3] = {m->pos.array[a], m->pos.array[b], mul3(add3(m->pos.array[a], m->pos.array[b]), 0.5f)};
			int best = 2;
			double bc = quadric_err(q, opts[2]);
			for (int j = 0; j < 2; j++) {
				double cst = quadric_err(q, opts[j]);
				if (cst < bc)
					bc = cst, best = j;
			}
			cand[ncand].cost = bc;
			cand[ncand].a = a;
			cand[ncand].b = b;
			cand[ncand].p = opts[best];
			ncand++;
		}
		qsort(cand, ncand, sizeof(*cand), cmp_cand);
		for (uint32_t i = 0; i < np; i++)
			remap[i] = i;
		memset(touched, 0, np + 1);
		long live = (long)m->fs.num;
		uint32_t collapsed = 0;
		for (uint32_t i = 0; i < ncand && live > (long)target; i++) {
			struct ecand *k = &cand[i];
			if (touched[k->a] || touched[k->b])
				continue;
			touched[k->a] = touched[k->b] = true;
			remap[k->b] = k->a;
			m->pos.array[k->a] = k->p;
			live -= 2;
			collapsed++;
		}
		bfree(cand);
		bfree(cf);
		edges_free(&E);
		if (!collapsed)
			break;
		for (size_t c = 0; c < m->cv.num; c++)
			m->cv.array[c] = remap[m->cv.array[c]];
		/* drop collapsed triangles */
		struct pm o = {0};
		o.pos = m->pos;
		da_init(m->pos);
		for (uint32_t f = 0; f < m->fs.num; f++) {
			uint32_t s = m->fs.array[f];
			uint32_t *v = &m->cv.array[s];
			if (v[0] == v[1] || v[1] == v[2] || v[0] == v[2])
				continue;
			pm_add_face(&o, m->fm.array[f], 3, v, &m->uv.array[s]);
		}
		pm_free(m);
		*m = o;
	}
	bfree(Q);
	bfree(remap);
	bfree(touched);
	bfree(border);
}

static void mod_simple_deform(struct pm *m, const struct m3d_modifier *md)
{
	int a = md->axis < 0 || md->axis > 2 ? 1 : md->axis, b = (a + 1) % 3, c = (a + 2) % 3;
	f3 mn, mx;
	pm_bounds(m, &mn, &mx);
	float lo = mn.v[a], L = mx.v[a] - mn.v[a], mid = (mn.v[a] + mx.v[a]) * 0.5f;
	if (L < 1e-6f)
		return;
	float ang = md->angle * (float)M_PI / 180.0f;
	for (size_t i = 0; i < m->pos.num; i++) {
		f3 p = m->pos.array[i];
		switch (md->mode) {
		case 0: { /* twist around the axis */
			float th = ang * (p.v[a] - mid) / L, cs = cosf(th), sn = sinf(th);
			float pb = p.v[b], pc = p.v[c];
			p.v[b] = pb * cs - pc * sn;
			p.v[c] = pb * sn + pc * cs;
			break;
		}
		case 1: { /* bend the axis toward +b */
			if (fabsf(ang) < 1e-5f)
				break;
			float R = L / ang, h = p.v[a] - mid, d = p.v[b], phi = h / R;
			p.v[a] = mid + (R - d) * sinf(phi);
			p.v[b] = R - (R - d) * cosf(phi);
			break;
		}
		case 2: { /* taper */
			float s = 1.0f + md->factor * (p.v[a] - lo) / L;
			p.v[b] *= s;
			p.v[c] *= s;
			break;
		}
		default: { /* stretch, volume preserving */
			float s = 1.0f + md->factor * (p.v[a] - lo) / L;
			if (s < 0.01f)
				s = 0.01f;
			float ps = 1.0f / sqrtf(s);
			p.v[a] = lo + (p.v[a] - lo) * s;
			p.v[b] *= ps;
			p.v[c] *= ps;
			break;
		}
		}
		m->pos.array[i] = p;
	}
}

static void mod_wave(struct pm *m, const struct m3d_modifier *md, struct ectx *x)
{
	float wl = md->width > 1e-4f ? md->width : 1e-4f;
	f3 *vn = md->direction == 3 ? pm_vertex_normals(m) : NULL;
	double ph = x->time * md->speed;
	for (size_t i = 0; i < m->pos.num; i++) {
		f3 p = m->pos.array[i];
		float d = md->mode == 1 ? p.v[0] : (md->mode == 2 ? p.v[2] : sqrtf(p.v[0] * p.v[0] + p.v[2] * p.v[2]));
		double arg = 2.0 * M_PI * ((double)d / wl - ph);
		float h = md->strength * (float)sin(arg);
		f3 dir = vn ? vn[i] : axis_vec(md->direction);
		m->pos.array[i] = add3(p, mul3(dir, h));
	}
	bfree(vn);
}

/* ------------------------------------------------------------------ evaluate */

static m3d_asset *asset_from_mesh(struct m3d_mesh *me)
{
	m3d_asset *a = m3d_asset_create();
	a->meshes = bzalloc(sizeof(*a->meshes));
	a->num_meshes = 1;
	a->meshes[0] = *me;
	a->meshes[0].name = bstrdup("modified");
	if (me->num_verts && me->num_indices)
		m3d_asset_compute_tangents(&a->meshes[0]);
	m3d_asset_finalize(a);
	return a;
}

static m3d_asset *asset_from_bake(const struct m3d_mod_bake *b)
{
	struct m3d_mesh me = {0};
	me.verts = bmemdup(b->verts, sizeof(*b->verts) * (b->num_verts ? b->num_verts : 1));
	me.num_verts = b->num_verts;
	me.indices = bmemdup(b->indices, sizeof(*b->indices) * (b->num_indices ? b->num_indices : 1));
	me.num_indices = b->num_indices;
	me.subs = bmemdup(b->subs, sizeof(*b->subs) * (b->num_subs ? b->num_subs : 1));
	me.num_subs = b->num_subs;
	return asset_from_mesh(&me);
}

m3d_asset *m3d_modifiers_evaluate(m3d_scene *s, struct m3d_node *n, const m3d_asset *base, bool viewport,
				  double time, int only)
{
	if (!n || n->kind != M3D_NODE_MESH)
		return NULL;
	struct m3d_mesh_data *md = &n->mesh;
	uint64_t t0 = os_gettime_ns();
	const struct m3d_mod_bake *bake = NULL;
	if (md->modifiers.num && md->modifiers.array[0].type == M3D_MOD_BAKED)
		bake = md->modifiers.array[0].bake;
	int nmods = 0;
	for (size_t i = 0; i < md->modifiers.num; i++) {
		const struct m3d_modifier *m = &md->modifiers.array[i];
		if (m->type == M3D_MOD_BAKED)
			continue;
		if (only >= 0 ? (int)i == only : mod_on(m, viewport))
			nmods++;
	}
	os_atomic_inc_long(&g_evals);
	if (!nmods) {
		if (bake)
			return asset_from_bake(bake);
		return NULL;
	}
	if (!bake && !base)
		return NULL;

	struct pm m = {0};
	if (bake)
		pm_from_bake(&m, bake);
	else
		pm_from_asset(&m, base);
	pm_quadify(&m);

	struct ectx x = {s, n, viewport, time, 30.0f, false};
	for (size_t i = 0; i < md->modifiers.num; i++) {
		const struct m3d_modifier *mod = &md->modifiers.array[i];
		if (mod->type == M3D_MOD_BAKED)
			continue;
		if (only >= 0 ? (int)i != only : !mod_on(mod, viewport))
			continue;
		switch (mod->type) {
		case M3D_MOD_MIRROR:
			mod_mirror(&m, mod);
			break;
		case M3D_MOD_ARRAY:
			mod_array(&m, mod, &x);
			break;
		case M3D_MOD_SUBSURF:
			mod_subsurf(&m, mod, &x);
			if ((viewport ? mod->levels : mod->render_levels) > 0)
				x.smooth_angle = 180.0f; /* subdivided surfaces shade smooth (a later Smooth overrides) */
			break;
		case M3D_MOD_SOLIDIFY:
			mod_solidify(&m, mod);
			break;
		case M3D_MOD_BEVEL:
			mod_bevel(&m, mod);
			break;
		case M3D_MOD_DISPLACE:
			mod_displace(&m, mod);
			break;
		case M3D_MOD_SMOOTH:
			x.smooth_angle = m3d_clampf(mod->angle, 0.0f, 180.0f);
			x.weighted = mod->mode == 1;
			break;
		case M3D_MOD_DECIMATE:
			mod_decimate(&m, mod);
			break;
		case M3D_MOD_SIMPLE_DEFORM:
			mod_simple_deform(&m, mod);
			break;
		case M3D_MOD_WAVE:
			mod_wave(&m, mod, &x);
			break;
		default:
			break;
		}
	}
	struct m3d_mesh me = {0};
	pm_to_mesh(&m, x.smooth_angle, x.weighted, &me);
	pm_free(&m);
	m3d_asset *a = asset_from_mesh(&me);
	if (!m3d_modifiers_dynamic(md, viewport) || only >= 0)
		blog(LOG_INFO, "[myobs-3d] modifiers: evaluated node %u (%s, %d modifier(s)) -> %u verts, %u tris in %.1f ms",
		     n->id, viewport ? "viewport" : "render", nmods, me.num_verts, me.num_indices / 3,
		     (double)(os_gettime_ns() - t0) / 1e6);
	else if (os_atomic_load_long(&g_evals) % 300 == 0)
		blog(LOG_INFO, "[myobs-3d] modifiers: %ld evaluations so far (animated stack on node %u)", os_atomic_load_long(&g_evals), n->id);
	return a;
}

bool m3d_modifiers_apply(m3d_scene *s, struct m3d_node *n, const m3d_asset *base, int index)
{
	if (!n || n->kind != M3D_NODE_MESH || index < 0 || (size_t)index >= n->mesh.modifiers.num)
		return false;
	if (n->mesh.modifiers.array[index].type == M3D_MOD_BAKED)
		return false;
	m3d_asset *a = m3d_modifiers_evaluate(s, n, base, true, m3d_modifiers_time(), index);
	if (!a || !a->num_meshes)
		return false;
	struct m3d_mesh *me = &a->meshes[0];
	struct m3d_mod_bake *b = bzalloc(sizeof(*b));
	b->verts = bmemdup(me->verts, sizeof(*me->verts) * (me->num_verts ? me->num_verts : 1));
	b->num_verts = me->num_verts;
	b->indices = bmemdup(me->indices, sizeof(*me->indices) * (me->num_indices ? me->num_indices : 1));
	b->num_indices = me->num_indices;
	b->subs = bmemdup(me->subs, sizeof(*me->subs) * (me->num_subs ? me->num_subs : 1));
	b->num_subs = me->num_subs;
	m3d_asset_release(a);

	struct m3d_modifier *mods = n->mesh.modifiers.array;
	m3d_modifier_free(&mods[index]);
	da_erase(n->mesh.modifiers, index);
	if (n->mesh.modifiers.num && n->mesh.modifiers.array[0].type == M3D_MOD_BAKED) {
		bake_free(n->mesh.modifiers.array[0].bake);
		n->mesh.modifiers.array[0].bake = b;
	} else {
		struct m3d_modifier bm;
		m3d_modifier_default(&bm, M3D_MOD_BAKED);
		bm.expanded = false;
		bm.bake = b;
		da_insert(n->mesh.modifiers, 0, &bm);
	}
	return true;
}
