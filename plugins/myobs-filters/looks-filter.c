/*
 * myobs Looks filter
 *
 * One-click color looks (Cinematic, Film, Teal & Orange, Cyberpunk, Noir,
 * Warm, Cool, Vintage, Bleach bypass) computed in a shader, so no LUT files
 * are needed. Intensity blends with the original, and a split view shows
 * before (left) and after (right) for comparing.
 *
 * The "Custom .cube LUT" look loads a user .cube file (3D LUTs, and 1D
 * LUTs which are expanded to 3D) into a volume texture.
 */

#include "myobs-common.h"
#include <util/platform.h>
#include <util/darray.h>

#define S_LOOK "look"
#define S_LUT_PATH "lut_path"
#define LOOK_CUSTOM_LUT 100
#define LUT_MAX_SIZE 256
#define LUT_1D_EXPAND 33
#define S_INTENSITY "intensity"
#define S_SPLIT "split"
#define S_SPLIT_POS "split_pos"

struct looks_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_look, *p_intensity, *p_split, *p_split_pos, *p_line_width, *p_lut, *p_lut_scale, *p_lut_offset;

	gs_texture_t *lut;
	char *lut_path;
	struct vec3 lut_scale, lut_offset;

	int look;
	float intensity;
	bool split;
	float split_pos;
};

static const char *looks_names[] = {"Cinematic", "Film",    "TealOrange", "Cyberpunk", "Noir",
				    "Warm",      "Cool",    "Vintage",    "Bleach"};

static const char *looks_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Looks");
}

/* Parses a .cube file into RGBA float texels (red fastest) for a size^3 volume.
 * 1D LUTs are expanded to a 3D LUT. Returns NULL on failure. */
static float *load_cube(const char *path, uint32_t *out_size, struct vec3 *dmin, struct vec3 *dmax)
{
	FILE *file = os_fopen(path, "rb");
	if (!file) {
		blog(LOG_WARNING, "[myobs-filters] Looks: cannot open LUT '%s'", path);
		return NULL;
	}

	unsigned size_1d = 0, size_3d = 0;
	vec3_set(dmin, 0.0f, 0.0f, 0.0f);
	vec3_set(dmax, 1.0f, 1.0f, 1.0f);
	DARRAY(struct vec3) values;
	da_init(values);

	char line[512];
	while (fgets(line, sizeof(line), file)) {
		float a, b, c;
		unsigned u;
		if (line[0] == '#')
			continue;
		if (sscanf(line, "%f %f %f", &a, &b, &c) == 3) {
			struct vec3 *v = da_push_back_new(values);
			vec3_set(v, a, b, c);
		} else if (sscanf(line, "DOMAIN_MIN %f %f %f", &a, &b, &c) == 3) {
			vec3_set(dmin, a, b, c);
		} else if (sscanf(line, "DOMAIN_MAX %f %f %f", &a, &b, &c) == 3) {
			vec3_set(dmax, a, b, c);
		} else if (sscanf(line, "LUT_1D_SIZE %u", &u) == 1) {
			size_1d = u;
		} else if (sscanf(line, "LUT_3D_SIZE %u", &u) == 1) {
			size_3d = u;
		}
	}
	fclose(file);

	float *out = NULL;
	if (dmin->x >= dmax->x || dmin->y >= dmax->y || dmin->z >= dmax->z) {
		blog(LOG_WARNING, "[myobs-filters] Looks: invalid DOMAIN in '%s'", path);
	} else if (size_3d >= 2 && size_3d <= LUT_MAX_SIZE && values.num == (size_t)size_3d * size_3d * size_3d) {
		out = bmalloc(values.num * 4 * sizeof(float));
		for (size_t i = 0; i < values.num; i++) {
			out[i * 4 + 0] = values.array[i].x;
			out[i * 4 + 1] = values.array[i].y;
			out[i * 4 + 2] = values.array[i].z;
			out[i * 4 + 3] = 1.0f;
		}
		*out_size = size_3d;
	} else if (size_1d >= 2 && size_1d <= 65536 && values.num == size_1d) {
		/* expand per channel curves into a 3D LUT over the same domain */
		const uint32_t n = LUT_1D_EXPAND;
		out = bmalloc((size_t)n * n * n * 4 * sizeof(float));
		float curve[3][LUT_1D_EXPAND];
		for (uint32_t i = 0; i < n; i++) {
			const float t = (float)i / (float)(n - 1) * (float)(size_1d - 1);
			const uint32_t i0 = (uint32_t)t;
			const uint32_t i1 = i0 + 1 < size_1d ? i0 + 1 : i0;
			const float fr = t - (float)i0;
			const struct vec3 *v0 = &values.array[i0], *v1 = &values.array[i1];
			curve[0][i] = v0->x + (v1->x - v0->x) * fr;
			curve[1][i] = v0->y + (v1->y - v0->y) * fr;
			curve[2][i] = v0->z + (v1->z - v0->z) * fr;
		}
		for (uint32_t b = 0; b < n; b++)
			for (uint32_t g = 0; g < n; g++)
				for (uint32_t r = 0; r < n; r++) {
					float *t = out + (((size_t)b * n + g) * n + r) * 4;
					t[0] = curve[0][r];
					t[1] = curve[1][g];
					t[2] = curve[2][b];
					t[3] = 1.0f;
				}
		*out_size = n;
	} else {
		blog(LOG_WARNING, "[myobs-filters] Looks: '%s' is not a valid .cube LUT (%zu values)", path,
		     values.num);
	}

	da_free(values);
	return out;
}

static void looks_load_lut(struct looks_filter *f, const char *path)
{
	if (!path || !*path)
		path = NULL;
	if ((!path && !f->lut_path) || (path && f->lut_path && strcmp(path, f->lut_path) == 0))
		return;

	bfree(f->lut_path);
	f->lut_path = path ? bstrdup(path) : NULL;

	uint32_t size = 0;
	struct vec3 dmin, dmax;
	float *texels = path ? load_cube(path, &size, &dmin, &dmax) : NULL;

	obs_enter_graphics();
	gs_voltexture_destroy(f->lut);
	f->lut = NULL;
	if (texels) {
		const uint8_t *planes[1] = {(const uint8_t *)texels};
		f->lut = gs_voltexture_create(size, size, size, GS_RGBA32F, 1, planes, 0);
	}
	obs_leave_graphics();

	if (texels) {
		/* uvw = (c - dmin) / (dmax - dmin) * (n - 1) / n + 0.5 / n */
		const float n = (float)size;
		vec3_set(&f->lut_scale, (n - 1.0f) / n / (dmax.x - dmin.x), (n - 1.0f) / n / (dmax.y - dmin.y),
			 (n - 1.0f) / n / (dmax.z - dmin.z));
		vec3_set(&f->lut_offset, 0.5f / n - dmin.x * f->lut_scale.x, 0.5f / n - dmin.y * f->lut_scale.y,
			 0.5f / n - dmin.z * f->lut_scale.z);
		blog(LOG_INFO, "[myobs-filters] Looks: loaded LUT '%s' (%ux%ux%u)", path, size, size, size);
		bfree(texels);
	}
}

static void looks_update(void *data, obs_data_t *settings)
{
	struct looks_filter *f = data;
	f->look = (int)obs_data_get_int(settings, S_LOOK);
	looks_load_lut(f, f->look == LOOK_CUSTOM_LUT ? obs_data_get_string(settings, S_LUT_PATH) : NULL);
	f->intensity = (float)obs_data_get_double(settings, S_INTENSITY) / 100.0f;
	f->split = obs_data_get_bool(settings, S_SPLIT);
	f->split_pos = (float)obs_data_get_double(settings, S_SPLIT_POS) / 100.0f;
}

static void looks_destroy(void *data)
{
	struct looks_filter *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_voltexture_destroy(f->lut);
	obs_leave_graphics();
	bfree(f->lut_path);
	bfree(f);
}

static void *looks_create(obs_data_t *settings, obs_source_t *context)
{
	struct looks_filter *f = bzalloc(sizeof(*f));
	f->context = context;

	obs_enter_graphics();
	f->effect = myobs_load_effect("looks.effect");
	if (f->effect) {
		f->p_look = gs_effect_get_param_by_name(f->effect, "look");
		f->p_intensity = gs_effect_get_param_by_name(f->effect, "intensity");
		f->p_split = gs_effect_get_param_by_name(f->effect, "split_enabled");
		f->p_split_pos = gs_effect_get_param_by_name(f->effect, "split_pos");
		f->p_line_width = gs_effect_get_param_by_name(f->effect, "line_width");
		f->p_lut = gs_effect_get_param_by_name(f->effect, "lut");
		f->p_lut_scale = gs_effect_get_param_by_name(f->effect, "lut_scale");
		f->p_lut_offset = gs_effect_get_param_by_name(f->effect, "lut_offset");
	}
	obs_leave_graphics();

	if (!f->effect) {
		looks_destroy(f);
		return NULL;
	}

	looks_update(f, settings);
	return f;
}

static void looks_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct looks_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;

	if (!cx || myobs_source_is_hdr(f->context)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	/* nothing to draw: no grading (intensity 0 or a custom look without a LUT) and no split line */
	if (!f->split && (f->intensity <= 0.0f || (f->look == LOOK_CUSTOM_LUT && !f->lut))) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	gs_effect_set_int(f->p_look, f->look);
	gs_effect_set_float(f->p_intensity, f->intensity);
	gs_effect_set_float(f->p_split, f->split ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_split_pos, f->split_pos);
	gs_effect_set_float(f->p_line_width, 1.0f / (float)cx);

	const char *tech = "Draw";
	if (f->look == LOOK_CUSTOM_LUT) {
		if (f->lut) {
			gs_effect_set_texture(f->p_lut, f->lut);
			gs_effect_set_vec3(f->p_lut_scale, &f->lut_scale);
			gs_effect_set_vec3(f->p_lut_offset, &f->lut_offset);
			tech = "DrawLUT";
		} else {
			tech = "Split"; /* no LUT loaded: pass through (keeps the split line) */
		}
	}

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_tech_end(f->context, f->effect, 0, 0, tech);
	gs_blend_state_pop();
}

static bool split_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	obs_property_set_visible(obs_properties_get(props, S_SPLIT_POS), obs_data_get_bool(settings, S_SPLIT));
	return true;
}

static bool look_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	obs_property_set_visible(obs_properties_get(props, S_LUT_PATH),
				 obs_data_get_int(settings, S_LOOK) == LOOK_CUSTOM_LUT);
	return true;
}

static obs_properties_t *looks_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	char key[64];

	p = obs_properties_add_list(props, S_LOOK, obs_module_text("Looks.Look"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	for (size_t i = 0; i < OBS_COUNTOF(looks_names); i++) {
		snprintf(key, sizeof(key), "Looks.%s", looks_names[i]);
		obs_property_list_add_int(p, obs_module_text(key), (long long)i);
	}
	obs_property_list_add_int(p, obs_module_text("Looks.CustomLUT"), LOOK_CUSTOM_LUT);
	obs_property_set_modified_callback(p, look_modified);

	struct looks_filter *f = data;
	char *dir = NULL;
	if (f && f->lut_path) {
		const char *slash = strrchr(f->lut_path, '/');
		const char *bslash = strrchr(f->lut_path, '\\');
		if (bslash > slash)
			slash = bslash;
		if (slash)
			dir = bstrdup_n(f->lut_path, (size_t)(slash - f->lut_path));
	}
	obs_properties_add_path(props, S_LUT_PATH, obs_module_text("Looks.LUTFile"), OBS_PATH_FILE,
				"Cube LUT (*.cube);;All files (*.*)", dir);
	bfree(dir);

	p = obs_properties_add_float_slider(props, S_INTENSITY, obs_module_text("Looks.Intensity"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_bool(props, S_SPLIT, obs_module_text("Looks.Split"));
	obs_property_set_modified_callback(p, split_modified);
	p = obs_properties_add_float_slider(props, S_SPLIT_POS, obs_module_text("Looks.SplitPos"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	return props;
}

static void looks_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_LOOK, 0);
	obs_data_set_default_double(settings, S_INTENSITY, 100.0);
	obs_data_set_default_bool(settings, S_SPLIT, false);
	obs_data_set_default_double(settings, S_SPLIT_POS, 50.0);
}

struct obs_source_info myobs_looks_filter = {
	.id = "myobs_looks_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = looks_get_name,
	.create = looks_create,
	.destroy = looks_destroy,
	.update = looks_update,
	.video_render = looks_render,
	.get_properties = looks_properties,
	.get_defaults = looks_defaults,
};
