#include "vfx3d-common.h"
#include <util/dstr.h>
#include <util/platform.h>
#include <stdio.h>

/* ---- presets ---------------------------------------------------------------------- */

obs_property_t *vfx3d_add_presets(obs_properties_t *props, const struct vfx3d_preset *presets)
{
	obs_property_t *p = obs_properties_add_list(props, "preset", obs_module_text("V3D.Preset"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("V3D.Preset.Custom"), 0);
	for (int i = 0; presets[i].name_key; i++)
		obs_property_list_add_int(p, obs_module_text(presets[i].name_key), i + 1);
	obs_property_set_long_description(p, obs_module_text("V3D.Preset.Desc"));
	return p;
}

static void set_value(obs_data_t *s, const char *key, const char *val)
{
	obs_data_item_t *it = obs_data_item_byname(s, key);
	enum obs_data_type type = it ? obs_data_item_gettype(it) : OBS_DATA_NULL;

	if (type == OBS_DATA_BOOLEAN || (!it && (!strcmp(val, "true") || !strcmp(val, "false")))) {
		obs_data_set_bool(s, key, !strcmp(val, "true") || !strcmp(val, "1"));
	} else if (type == OBS_DATA_NUMBER) {
		if (obs_data_item_numtype(it) == OBS_DATA_NUM_INT)
			obs_data_set_int(s, key, (long long)strtod(val, NULL));
		else
			obs_data_set_double(s, key, strtod(val, NULL));
	} else if (type == OBS_DATA_STRING) {
		obs_data_set_string(s, key, val);
	} else {
		char *end = NULL;
		double d = strtod(val, &end);
		if (end && end != val && !*end)
			obs_data_set_double(s, key, d);
		else
			obs_data_set_string(s, key, val);
	}
	obs_data_item_release(&it);
}

void vfx3d_apply_preset_if_changed(obs_data_t *s, const struct vfx3d_preset *presets)
{
	const long long idx = obs_data_get_int(s, "preset");
	if (idx == obs_data_get_int(s, "preset_last"))
		return;
	obs_data_set_int(s, "preset_last", idx);

	int count = 0;
	while (presets[count].name_key)
		count++;
	if (idx <= 0 || idx > count)
		return;

	/* back to defaults, keeping the preset choice and the audio react setup */
	for (obs_data_item_t *it = obs_data_first(s); it; obs_data_item_next(&it)) {
		const char *name = obs_data_item_get_name(it);
		if (!strcmp(name, "preset") || !strcmp(name, "preset_last") || !strncmp(name, "ar_", 3))
			continue;
		obs_data_item_unset_user_value(it);
	}

	char **pairs = strlist_split(presets[idx - 1].spec, ';', false);
	for (char **p = pairs; p && *p; p++) {
		char *eq = strchr(*p, '=');
		if (!eq)
			continue;
		*eq = 0;
		set_value(s, *p, eq + 1);
	}
	strlist_free(pairs);
}

/* ---- camera ----------------------------------------------------------------------- */

float vfx3d_camera_begin(uint32_t cx, uint32_t cy, float fov_deg, float dist_mul)
{
	if (fov_deg < 1.0f)
		fov_deg = 1.0f;
	if (dist_mul < 0.05f)
		dist_mul = 0.05f;
	const float d = ((float)cy * 0.5f) / tanf(VFX_RAD(fov_deg) * 0.5f);
	const float D = d * dist_mul;
	gs_projection_push();
	gs_perspective(fov_deg, (float)cx / (float)cy, fmaxf(D * 0.01f, 1.0f), D * 20.0f + d * 20.0f);
	gs_matrix_push();
	gs_matrix_identity();
	gs_matrix_scale3f(1.0f, 1.0f, -1.0f);
	gs_matrix_translate3f(0.0f, 0.0f, D);
	return d;
}

void vfx3d_camera_end(void)
{
	gs_matrix_pop();
	gs_projection_pop();
}

static void rx(struct vec3 *v, float a)
{
	float c = cosf(a), s = sinf(a), y = v->y, z = v->z;
	v->y = y * c - z * s;
	v->z = y * s + z * c;
}

static void ry(struct vec3 *v, float a)
{
	float c = cosf(a), s = sinf(a), x = v->x, z = v->z;
	v->x = x * c + z * s;
	v->z = -x * s + z * c;
}

static void rz(struct vec3 *v, float a)
{
	float c = cosf(a), s = sinf(a), x = v->x, y = v->y;
	v->x = x * c - y * s;
	v->y = x * s + y * c;
}

void vfx3d_rot_matrix(struct matrix4 *m, float pitch, float yaw, float roll, float scale)
{
	struct vec3 b[3];
	vec3_set(&b[0], 1.0f, 0.0f, 0.0f);
	vec3_set(&b[1], 0.0f, 1.0f, 0.0f);
	vec3_set(&b[2], 0.0f, 0.0f, 1.0f);
	for (int i = 0; i < 3; i++) {
		rz(&b[i], VFX_RAD(roll));
		rx(&b[i], VFX_RAD(pitch));
		ry(&b[i], VFX_RAD(yaw));
		vec3_mulf(&b[i], &b[i], scale);
	}
	vec4_set(&m->x, b[0].x, b[0].y, b[0].z, 0.0f);
	vec4_set(&m->y, b[1].x, b[1].y, b[1].z, 0.0f);
	vec4_set(&m->z, b[2].x, b[2].y, b[2].z, 0.0f);
	vec4_set(&m->t, 0.0f, 0.0f, 0.0f, 1.0f);
}

/* ---- meshes ----------------------------------------------------------------------- */

void vfx3d_mesh_free(struct vfx3d_mesh *m)
{
	if (m->vb)
		gs_vertexbuffer_destroy(m->vb);
	if (m->ib)
		gs_indexbuffer_destroy(m->ib);
	memset(m, 0, sizeof(*m));
}

void vfx3d_mesh_build(struct vfx3d_mesh *m, uint32_t n, const struct vec3 *pts, const struct vec3 *nrm,
		      const struct vec2 *uv, const struct vec4 *t1, const uint32_t *idx, uint32_t num_idx,
		      uint32_t flags)
{
	vfx3d_mesh_free(m);
	struct gs_vb_data *vbd = gs_vbdata_create();
	vbd->num = n;
	vbd->points = bmemdup(pts, sizeof(struct vec3) * n);
	vbd->normals = nrm ? bmemdup(nrm, sizeof(struct vec3) * n) : bzalloc(sizeof(struct vec3) * n);
	vbd->num_tex = 2;
	vbd->tvarray = bzalloc(sizeof(struct gs_tvertarray) * 2);
	vbd->tvarray[0].width = 2;
	vbd->tvarray[0].array = uv ? bmemdup(uv, sizeof(struct vec2) * n) : bzalloc(sizeof(struct vec2) * n);
	vbd->tvarray[1].width = 4;
	vbd->tvarray[1].array = t1 ? bmemdup(t1, sizeof(struct vec4) * n) : bzalloc(sizeof(struct vec4) * n);
	m->vb = gs_vertexbuffer_create(vbd, flags);
	m->ib = gs_indexbuffer_create(GS_UNSIGNED_LONG, bmemdup(idx, sizeof(uint32_t) * num_idx), num_idx, 0);
	m->num_indices = num_idx;
}

void vfx3d_mesh_grid(struct vfx3d_mesh *m, uint32_t nx, uint32_t ny, uint32_t faces, uint32_t flags)
{
	if (faces < 1)
		faces = 1;
	const uint32_t per = (nx + 1) * (ny + 1);
	const uint32_t n = per * faces;
	const uint32_t ni = nx * ny * 6 * faces;
	struct vec3 *pts = bmalloc(sizeof(struct vec3) * n);
	struct vec2 *uv = bmalloc(sizeof(struct vec2) * n);
	uint32_t *idx = bmalloc(sizeof(uint32_t) * ni);
	uint32_t k = 0, q = 0;

	for (uint32_t f = 0; f < faces; f++) {
		const uint32_t base = f * per;
		for (uint32_t y = 0; y <= ny; y++) {
			for (uint32_t x = 0; x <= nx; x++) {
				const float u = (float)x / (float)nx, v = (float)y / (float)ny;
				vec3_set(&pts[k], u, v, (float)f);
				vec2_set(&uv[k], u, v);
				k++;
			}
		}
		for (uint32_t y = 0; y < ny; y++) {
			for (uint32_t x = 0; x < nx; x++) {
				const uint32_t a = base + y * (nx + 1) + x, b = a + 1, c = a + nx + 1, d = c + 1;
				idx[q++] = a;
				idx[q++] = b;
				idx[q++] = c;
				idx[q++] = b;
				idx[q++] = d;
				idx[q++] = c;
			}
		}
	}
	vfx3d_mesh_build(m, n, pts, NULL, uv, NULL, idx, ni, flags);
	bfree(pts);
	bfree(uv);
	bfree(idx);
}

void vfx3d_mesh_draw(struct vfx3d_mesh *m)
{
	if (!m->vb || !m->ib)
		return;
	gs_load_vertexbuffer(m->vb);
	gs_load_indexbuffer(m->ib);
	gs_draw(GS_TRIS, 0, m->num_indices);
	gs_load_indexbuffer(NULL);
	gs_load_vertexbuffer(NULL);
}

/* ---- misc ------------------------------------------------------------------------- */

obs_property_t *vfx3d_slider(obs_properties_t *props, const char *key, const char *text_key, double min,
			     double max, double step, const char *suffix)
{
	obs_property_t *p = obs_properties_add_float_slider(props, key, obs_module_text(text_key), min, max, step);
	if (suffix)
		obs_property_float_set_suffix(p, suffix);
	return p;
}

void vfx3d_fullscreen(gs_effect_t *e, const char *technique, uint32_t cx, uint32_t cy)
{
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	while (gs_effect_loop(e, technique))
		gs_draw_sprite(NULL, 0, cx, cy);
}

/* ---- fake depth ------------------------------------------------------------------- */

bool vfx3d_depth_init(struct vfx3d_depth *d)
{
	memset(d, 0, sizeof(*d));
	d->effect = vfx_load_effect("vfx3d_depth.effect");
	d->tr_a = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	d->tr_b = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	return d->effect != NULL;
}

void vfx3d_depth_free(struct vfx3d_depth *d)
{
	gs_effect_destroy(d->effect);
	gs_texrender_destroy(d->tr_a);
	gs_texrender_destroy(d->tr_b);
	memset(d, 0, sizeof(*d));
}

void vfx3d_depth_release(struct vfx3d_depth *d)
{
	vfx_texrender_release(&d->tr_a, GS_ZS_NONE);
	vfx_texrender_release(&d->tr_b, GS_ZS_NONE);
}

static bool depth_pass(struct vfx3d_depth *d, gs_texrender_t *tr, const char *tech, gs_texture_t *src,
		       float sx, float sy, const struct vfx3d_depth_params *p)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, d->w, d->h))
		return false;
	gs_effect_t *e = d->effect;
	vfx3d_set_tex(e, "image", src);
	vfx3d_set_vec2(e, "texel", sx, sy);
	vfx3d_set_int(e, "dsource", p->source);
	vfx3d_set_float(e, "contrast", p->contrast);
	vfx3d_set_float(e, "bias", p->bias);
	vfx3d_set_float(e, "invert", p->invert ? 1.0f : 0.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	vfx3d_fullscreen(e, tech, d->w, d->h);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

gs_texture_t *vfx3d_depth_build(struct vfx3d_depth *d, gs_texture_t *src, uint32_t cx, uint32_t cy,
				const struct vfx3d_depth_params *p)
{
	if (!d->effect || !src)
		return NULL;
	int div = p->res_div < 1 ? 4 : p->res_div;
	d->w = cx / (uint32_t)div;
	d->h = cy / (uint32_t)div;
	if (d->w < 8)
		d->w = 8;
	if (d->h < 8)
		d->h = 8;

	/* extract (box filtered downsample) */
	if (!depth_pass(d, d->tr_a, "Extract", src, 1.0f / (float)cx, 1.0f / (float)cy, p))
		return NULL;
	gs_texture_t *t = gs_texrender_get_texture(d->tr_a);
	const float r = p->blur * 6.0f;
	if (r > 0.01f) {
		for (int i = 0; i < 2; i++) {
			const float rr = i == 0 ? r : r * 0.5f;
			if (!depth_pass(d, d->tr_b, "Blur", t, rr / (float)d->w, 0.0f, p))
				return t;
			t = gs_texrender_get_texture(d->tr_b);
			if (!depth_pass(d, d->tr_a, "Blur", t, 0.0f, rr / (float)d->h, p))
				return t;
			t = gs_texrender_get_texture(d->tr_a);
		}
	}
	return t;
}

void vfx3d_depth_add_properties(obs_properties_t *props)
{
	obs_property_t *p = obs_properties_add_list(props, "depth_source", obs_module_text("V3D.DepthSource"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("V3D.DepthSource.Luma"), VFX3D_DEPTH_LUMA);
	obs_property_list_add_int(p, obs_module_text("V3D.DepthSource.Alpha"), VFX3D_DEPTH_ALPHA);
	obs_property_list_add_int(p, obs_module_text("V3D.DepthSource.Mix"), VFX3D_DEPTH_MIX);
	obs_property_list_add_int(p, obs_module_text("V3D.DepthSource.Center"), VFX3D_DEPTH_CENTER);
	obs_property_set_long_description(p, obs_module_text("V3D.DepthSource.Desc"));
	vfx3d_slider(props, "depth_blur", "V3D.DepthBlur", 0.0, 100.0, 1.0, "%");
	vfx3d_slider(props, "depth_contrast", "V3D.DepthContrast", 0.2, 4.0, 0.05, "x");
	vfx3d_slider(props, "depth_bias", "V3D.DepthBias", -100.0, 100.0, 1.0, "%");
	obs_properties_add_bool(props, "depth_invert", obs_module_text("V3D.DepthInvert"));
}

void vfx3d_depth_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "depth_source", VFX3D_DEPTH_MIX);
	obs_data_set_default_double(s, "depth_blur", 35.0);
	obs_data_set_default_double(s, "depth_contrast", 1.2);
	obs_data_set_default_double(s, "depth_bias", 0.0);
	obs_data_set_default_bool(s, "depth_invert", false);
}

void vfx3d_depth_read(struct vfx3d_depth_params *p, obs_data_t *s)
{
	p->source = (int)obs_data_get_int(s, "depth_source");
	p->blur = (float)obs_data_get_double(s, "depth_blur") / 100.0f;
	p->contrast = (float)obs_data_get_double(s, "depth_contrast");
	p->bias = (float)obs_data_get_double(s, "depth_bias") / 100.0f;
	p->invert = obs_data_get_bool(s, "depth_invert");
	p->res_div = 4;
}

/* ---- test hooks ------------------------------------------------------------------- */

static float dump_times[16];
static int dump_count = -1;

static void parse_times(void)
{
	if (dump_count >= 0)
		return;
	dump_count = 0;
	const char *env = getenv("MYOBS_VFX3D_TIMES");
	if (!env || !*env)
		env = "2,3.5,5";
	char **parts = strlist_split(env, ',', false);
	for (char **p = parts; p && *p && dump_count < 16; p++)
		dump_times[dump_count++] = (float)strtod(*p, NULL);
	strlist_free(parts);
}

void vfx3d_debug_init(struct vfx3d_debug *d)
{
	memset(d, 0, sizeof(*d));
	const char *dir = getenv("MYOBS_VFX3D_DUMP");
	if (!dir || !*dir)
		return;
	d->on = true;
	d->dir = bstrdup(dir);
	os_mkdirs(dir);
	parse_times();
}

void vfx3d_debug_free(struct vfx3d_debug *d)
{
	if (!d->on)
		return;
	for (int i = 0; i < 4; i++) {
		if (d->range[i])
			gs_timer_range_destroy(d->range[i]);
		if (d->timer[i])
			gs_timer_destroy(d->timer[i]);
	}
	if (d->stage)
		gs_stagesurface_destroy(d->stage);
	bfree(d->dir);
	memset(d, 0, sizeof(*d));
}

void vfx3d_debug_tick(struct vfx3d_debug *d, float seconds)
{
	if (d->on)
		d->t += seconds;
}

static int active_slot = -1;

void vfx3d_debug_begin(struct vfx3d_debug *d)
{
	if (!d->on)
		return;
	int s = d->slot;
	if (!d->range[s]) {
		d->range[s] = gs_timer_range_create();
		d->timer[s] = gs_timer_create();
	}
	if (d->pending[s] || !d->range[s] || !d->timer[s] || active_slot >= 0)
		return;
	gs_timer_range_begin(d->range[s]);
	gs_timer_begin(d->timer[s]);
	active_slot = s;
}

static void write_tga(const char *path, const uint8_t *data, uint32_t linesize, uint32_t w, uint32_t h)
{
	FILE *f = os_fopen(path, "wb");
	if (!f)
		return;
	uint8_t hdr[18] = {0};
	hdr[2] = 2;
	hdr[12] = (uint8_t)(w & 0xFF);
	hdr[13] = (uint8_t)(w >> 8);
	hdr[14] = (uint8_t)(h & 0xFF);
	hdr[15] = (uint8_t)(h >> 8);
	hdr[16] = 32;
	hdr[17] = 0x28;
	fwrite(hdr, 1, 18, f);
	uint8_t *row = bmalloc(w * 4);
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *src = data + (size_t)y * linesize;
		for (uint32_t x = 0; x < w; x++) {
			row[x * 4 + 0] = src[x * 4 + 2];
			row[x * 4 + 1] = src[x * 4 + 1];
			row[x * 4 + 2] = src[x * 4 + 0];
			row[x * 4 + 3] = src[x * 4 + 3];
		}
		fwrite(row, 1, w * 4, f);
	}
	bfree(row);
	fclose(f);
}

void vfx3d_debug_end(struct vfx3d_debug *d, obs_source_t *filter, gs_texture_t *out, uint32_t cx, uint32_t cy)
{
	if (!d->on)
		return;
	const char *name = obs_source_get_name(filter);
	if (active_slot == d->slot) {
		gs_timer_end(d->timer[d->slot]);
		gs_timer_range_end(d->range[d->slot]);
		d->pending[d->slot] = true;
		d->slot = (d->slot + 1) % 4;
		active_slot = -1;
	}
	for (int i = 0; i < 4; i++) {
		if (!d->pending[i])
			continue;
		bool disjoint = false;
		uint64_t freq = 0, ticks = 0;
		if (!gs_timer_range_get_data(d->range[i], &disjoint, &freq) || !gs_timer_get_data(d->timer[i], &ticks))
			continue;
		d->pending[i] = false;
		if (disjoint || !freq)
			continue;
		const double ms = (double)ticks * 1000.0 / (double)freq;
		d->sum_ms += ms;
		if (ms > d->max_ms)
			d->max_ms = ms;
		if (++d->samples >= 120) {
			blog(LOG_INFO, "[myobs-vfx3d] timing '%s' %ux%u: gpu avg %.3f ms, max %.3f ms", name, cx, cy,
			     d->sum_ms / d->samples, d->max_ms);
			d->sum_ms = d->max_ms = 0.0;
			d->samples = 0;
		}
	}

	if (!out || d->next_dump >= dump_count || d->t < dump_times[d->next_dump])
		return;
	if (d->stage && (gs_stagesurface_get_width(d->stage) != cx || gs_stagesurface_get_height(d->stage) != cy)) {
		gs_stagesurface_destroy(d->stage);
		d->stage = NULL;
	}
	if (!d->stage)
		d->stage = gs_stagesurface_create(cx, cy, GS_RGBA);
	if (!d->stage)
		return;
	gs_stage_texture(d->stage, out);
	uint8_t *data;
	uint32_t ls;
	if (gs_stagesurface_map(d->stage, &data, &ls)) {
		struct dstr path = {0};
		dstr_printf(&path, "%s/%s_%d.tga", d->dir, name, d->next_dump);
		for (char *c = path.array + strlen(d->dir) + 1; *c; c++)
			if (*c == ' ' || *c == ':' || *c == '\\' || *c == '/' || *c == '(' || *c == ')')
				*c = '_';
		write_tga(path.array, data, ls, cx, cy);
		blog(LOG_INFO, "[myobs-vfx3d] dumped %s (t=%.2f)", path.array, d->t);
		dstr_free(&path);
		gs_stagesurface_unmap(d->stage);
	}
	d->next_dump++;
}
