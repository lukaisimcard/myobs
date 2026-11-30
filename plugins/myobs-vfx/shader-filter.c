/*
 * myobs Custom Shader filter
 *
 * Loads a shader from a file and applies it to the source. The file is
 * checked twice a second and recompiled automatically when it changes; on
 * compile errors the previous working shader keeps running and the error is
 * shown in the filter properties and the log.
 *
 * Two file styles are supported:
 *   - a full OBS .effect file with a "Draw" technique
 *   - a short shader that only defines
 *         float4 mainImage(VertData v_in) : TARGET
 *     (everything else, uniforms, sampler, vertex shader and technique, is
 *     added automatically)
 *
 * Uniforms provided (declare them in a full .effect to use them):
 *   texture2d image, float elapsed_time, float2 uv_size (pixels),
 *   float2 uv_pixel_interval (1/size), float rand_f (new per frame),
 *   float param1..param4 (sliders), float4 user_color
 *
 * Any other uniform (float, int, bool, float2, float3/float4 colors) is shown as a property
 * automatically. Annotations set the label and range, e.g.
 *   uniform float amount<string label = "Amount"; float minimum = 0.0; float maximum = 2.0;
 *                        float step = 0.01;> = 1.0;
 *
 * Built-in presets live in data/shaders/presets/*.shader; their first line "//! Name" is the
 * name shown in the Preset list. Pick "Custom file" to load your own.
 */

#include "vfx-common.h"
#include <sys/stat.h>
#include <util/dstr.h>
#include <util/threading.h>
#include <util/darray.h>

static const char *prelude = "uniform float4x4 ViewProj;\n"
			     "uniform texture2d image;\n"
			     "uniform float elapsed_time;\n"
			     "uniform float2 uv_size;\n"
			     "uniform float2 uv_pixel_interval;\n"
			     "uniform float rand_f;\n"
			     "uniform float param1;\n"
			     "uniform float param2;\n"
			     "uniform float param3;\n"
			     "uniform float param4;\n"
			     "uniform float4 user_color;\n"
			     "sampler_state textureSampler {\n"
			     "\tFilter = Linear;\n"
			     "\tAddressU = Clamp;\n"
			     "\tAddressV = Clamp;\n"
			     "};\n"
			     "struct VertData {\n"
			     "\tfloat4 pos : POSITION;\n"
			     "\tfloat2 uv : TEXCOORD0;\n"
			     "};\n"
			     "VertData VSDefault(VertData v_in)\n"
			     "{\n"
			     "\tVertData vert_out;\n"
			     "\tvert_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);\n"
			     "\tvert_out.uv = v_in.uv;\n"
			     "\treturn vert_out;\n"
			     "}\n";

/* number of lines added before the user code, for error messages */
static int prelude_lines(void)
{
	int n = 0;
	for (const char *c = prelude; *c; c++)
		n += *c == '\n';
	return n;
}

static const char *postlude = "\ntechnique Draw\n"
			      "{\n"
			      "\tpass\n"
			      "\t{\n"
			      "\t\tvertex_shader = VSDefault(v_in);\n"
			      "\t\tpixel_shader = mainImage(v_in);\n"
			      "\t}\n"
			      "}\n";

/* a user uniform exposed as a property */
struct uparam {
	char *name;
	char key[80];
	enum gs_shader_param_type type;
	char *label;
	float minv, maxv, step;
	float v[4]; /* float / vec2 / vec3 / vec4 */
	int i;
	bool b;
};

struct shader_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	char *path;
	time_t mtime;
	off_t fsize;
	float check_timer;
	bool force_reload;
	char *error;
	float time;
	float params[4];
	struct vec4 color;
	pthread_mutex_t error_mutex;

	pthread_mutex_t up_mutex;
	DARRAY(struct uparam) uparams;
};

static const char *builtin_params[] = {"ViewProj", "image",  "elapsed_time", "uv_size",    "uv_pixel_interval",
				       "rand_f",   "param1", "param2",       "param3",     "param4",
				       "user_color", NULL};

static bool is_builtin(const char *name)
{
	for (const char **b = builtin_params; *b; b++)
		if (strcmp(*b, name) == 0)
			return true;
	return false;
}

static void free_uparams(struct shader_filter *f)
{
	for (size_t i = 0; i < f->uparams.num; i++) {
		bfree(f->uparams.array[i].name);
		bfree(f->uparams.array[i].label);
	}
	da_free(f->uparams);
}

static float ann_float(gs_eparam_t *p, const char *name, float def)
{
	gs_eparam_t *a = gs_param_get_annotation_by_name(p, name);
	if (!a)
		return def;
	struct gs_effect_param_info info;
	gs_effect_get_param_info(a, &info);
	void *v = gs_effect_get_default_val(a);
	float r = def;
	if (v) {
		if (info.type == GS_SHADER_PARAM_FLOAT)
			r = *(float *)v;
		else if (info.type == GS_SHADER_PARAM_INT)
			r = (float)*(int *)v;
		bfree(v);
	}
	return r;
}

static char *ann_string(gs_eparam_t *p, const char *name)
{
	gs_eparam_t *a = gs_param_get_annotation_by_name(p, name);
	if (!a)
		return NULL;
	struct gs_effect_param_info info;
	gs_effect_get_param_info(a, &info);
	if (info.type != GS_SHADER_PARAM_STRING)
		return NULL;
	size_t size = gs_effect_get_default_val_size(a);
	char *v = gs_effect_get_default_val(a);
	if (!v)
		return NULL;
	char *r = bstrdup_n(v, size);
	bfree(v);
	return r;
}

static void key_part(char *dst, size_t n, const char *key, const char *suffix)
{
	snprintf(dst, n, "%s%s", key, suffix);
}

/* reads the current values of the uniforms from settings (call with up_mutex held) */
static void read_uparams(struct shader_filter *f, obs_data_t *s)
{
	char k[96];
	for (size_t i = 0; i < f->uparams.num; i++) {
		struct uparam *u = &f->uparams.array[i];
		switch (u->type) {
		case GS_SHADER_PARAM_FLOAT:
			u->v[0] = (float)obs_data_get_double(s, u->key);
			break;
		case GS_SHADER_PARAM_INT:
			u->i = (int)obs_data_get_int(s, u->key);
			break;
		case GS_SHADER_PARAM_BOOL:
			u->b = obs_data_get_bool(s, u->key);
			break;
		case GS_SHADER_PARAM_VEC2:
			key_part(k, sizeof(k), u->key, "_x");
			u->v[0] = (float)obs_data_get_double(s, k);
			key_part(k, sizeof(k), u->key, "_y");
			u->v[1] = (float)obs_data_get_double(s, k);
			break;
		case GS_SHADER_PARAM_VEC3:
		case GS_SHADER_PARAM_VEC4: {
			struct vec4 c;
			vec4_from_rgba(&c, (uint32_t)obs_data_get_int(s, u->key));
			u->v[0] = c.x;
			u->v[1] = c.y;
			u->v[2] = c.z;
			u->v[3] = c.w;
			break;
		}
		default:
			break;
		}
	}
}

/* Builds the exposed uniform list of a freshly compiled effect and registers setting defaults
 * from the shader's default values. Graphics must be entered. */
static void collect_uparams(struct shader_filter *f, gs_effect_t *e)
{
	DARRAY(struct uparam) list;
	da_init(list);
	obs_data_t *s = obs_source_get_settings(f->context);
	char k[96];

	const size_t n = gs_effect_get_num_params(e);
	for (size_t i = 0; i < n; i++) {
		gs_eparam_t *p = gs_effect_get_param_by_idx(e, i);
		struct gs_effect_param_info info;
		gs_effect_get_param_info(p, &info);
		if (!info.name || is_builtin(info.name))
			continue;
		if (info.type != GS_SHADER_PARAM_FLOAT && info.type != GS_SHADER_PARAM_INT &&
		    info.type != GS_SHADER_PARAM_BOOL && info.type != GS_SHADER_PARAM_VEC2 &&
		    info.type != GS_SHADER_PARAM_VEC3 && info.type != GS_SHADER_PARAM_VEC4)
			continue;

		struct uparam u = {0};
		u.name = bstrdup(info.name);
		snprintf(u.key, sizeof(u.key), "u_%s", info.name);
		u.type = info.type;
		u.label = ann_string(p, "label");
		if (!u.label)
			u.label = bstrdup(info.name);
		const bool is_int = info.type == GS_SHADER_PARAM_INT;
		u.minv = ann_float(p, "minimum", is_int ? 0.0f : 0.0f);
		u.maxv = ann_float(p, "maximum", is_int ? 100.0f : 1.0f);
		u.step = ann_float(p, "step", is_int ? 1.0f : 0.01f);
		if (u.maxv <= u.minv)
			u.maxv = u.minv + 1.0f;

		float def[4] = {0.0f, 0.0f, 0.0f, 1.0f};
		int defi = 0;
		bool defb = false;
		void *dv = gs_effect_get_default_val(p);
		size_t dsize = gs_effect_get_default_val_size(p);
		if (dv) {
			if (is_int && dsize >= sizeof(int))
				defi = *(int *)dv;
			else if (info.type == GS_SHADER_PARAM_BOOL && dsize >= sizeof(int))
				defb = *(int *)dv != 0;
			else
				memcpy(def, dv, dsize < sizeof(def) ? dsize : sizeof(def));
			bfree(dv);
		}

		switch (info.type) {
		case GS_SHADER_PARAM_FLOAT:
			obs_data_set_default_double(s, u.key, def[0]);
			break;
		case GS_SHADER_PARAM_INT:
			obs_data_set_default_int(s, u.key, defi);
			break;
		case GS_SHADER_PARAM_BOOL:
			obs_data_set_default_bool(s, u.key, defb);
			break;
		case GS_SHADER_PARAM_VEC2:
			key_part(k, sizeof(k), u.key, "_x");
			obs_data_set_default_double(s, k, def[0]);
			key_part(k, sizeof(k), u.key, "_y");
			obs_data_set_default_double(s, k, def[1]);
			break;
		default: {
			struct vec4 c;
			vec4_set(&c, def[0], def[1], def[2], info.type == GS_SHADER_PARAM_VEC3 ? 1.0f : def[3]);
			obs_data_set_default_int(s, u.key, vec4_to_rgba(&c));
			break;
		}
		}
		da_push_back(list, &u);
	}

	pthread_mutex_lock(&f->up_mutex);
	free_uparams(f);
	f->uparams.da = list.da;
	read_uparams(f, s);
	pthread_mutex_unlock(&f->up_mutex);
	obs_data_release(s);
	obs_source_update_properties(f->context);
}

static void apply_uparams(struct shader_filter *f, gs_effect_t *e)
{
	pthread_mutex_lock(&f->up_mutex);
	for (size_t i = 0; i < f->uparams.num; i++) {
		struct uparam *u = &f->uparams.array[i];
		gs_eparam_t *p = gs_effect_get_param_by_name(e, u->name);
		if (!p)
			continue;
		switch (u->type) {
		case GS_SHADER_PARAM_FLOAT:
			gs_effect_set_float(p, u->v[0]);
			break;
		case GS_SHADER_PARAM_INT:
			gs_effect_set_int(p, u->i);
			break;
		case GS_SHADER_PARAM_BOOL:
			gs_effect_set_bool(p, u->b);
			break;
		case GS_SHADER_PARAM_VEC2: {
			struct vec2 v;
			vec2_set(&v, u->v[0], u->v[1]);
			gs_effect_set_vec2(p, &v);
			break;
		}
		case GS_SHADER_PARAM_VEC3: {
			struct vec3 v;
			vec3_set(&v, u->v[0], u->v[1], u->v[2]);
			gs_effect_set_vec3(p, &v);
			break;
		}
		case GS_SHADER_PARAM_VEC4: {
			struct vec4 v;
			vec4_set(&v, u->v[0], u->v[1], u->v[2], u->v[3]);
			gs_effect_set_vec4(p, &v);
			break;
		}
		default:
			break;
		}
	}
	pthread_mutex_unlock(&f->up_mutex);
}

static const char *shader_get_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("CustomShader");
}

static void set_error(struct shader_filter *f, const char *err)
{
	pthread_mutex_lock(&f->error_mutex);
	bfree(f->error);
	f->error = err ? bstrdup(err) : NULL;
	pthread_mutex_unlock(&f->error_mutex);
}

/* true if a line starts with the keyword "technique" (comments may mention the word) */
static bool has_technique(const char *text)
{
	const char *p = text;
	while ((p = strstr(p, "technique")) != NULL) {
		const char *b = p;
		while (b > text && (b[-1] == ' ' || b[-1] == '\t'))
			b--;
		if ((b == text || b[-1] == '\n') && (p[9] == ' ' || p[9] == '\t'))
			return true;
		p += 9;
	}
	return false;
}

/* Compiles the file; keeps the old effect on failure. Must run with graphics entered. */
static void compile_shader(struct shader_filter *f)
{
	if (!f->path || !*f->path) {
		gs_effect_destroy(f->effect);
		f->effect = NULL;
		set_error(f, NULL);
		pthread_mutex_lock(&f->up_mutex);
		free_uparams(f);
		pthread_mutex_unlock(&f->up_mutex);
		return;
	}

	char *text = os_quick_read_utf8_file(f->path);
	if (!text) {
		set_error(f, "Could not read the shader file");
		blog(LOG_WARNING, "[myobs-vfx] custom shader: could not read '%s'", f->path);
		return;
	}

	struct dstr src = {0};
	bool wrapped = false;
	/* a file without a technique block is a mainImage-only shader */
	if (!has_technique(text)) {
		wrapped = true;
		dstr_copy(&src, prelude);
		dstr_cat(&src, text);
		dstr_cat(&src, postlude);
	} else {
		dstr_copy(&src, text);
	}
	bfree(text);

	char *errors = NULL;
	/* no filename: the effect must not be cached by libobs so it can be replaced */
	gs_effect_t *e = gs_effect_create(src.array, NULL, &errors);
	dstr_free(&src);

	if (e && !gs_effect_get_technique(e, "Draw")) {
		gs_effect_destroy(e);
		e = NULL;
		bfree(errors);
		errors = bstrdup("The effect has no technique named \"Draw\"");
	}

	if (e) {
		gs_effect_destroy(f->effect);
		f->effect = e;
		set_error(f, NULL);
		collect_uparams(f, e);
		blog(LOG_INFO, "[myobs-vfx] custom shader: loaded '%s'", f->path);
	} else {
		struct dstr msg = {0};
		dstr_copy(&msg, errors ? errors : "Unknown compile error");
		if (wrapped)
			dstr_catf(&msg, "\n(line numbers include %d header lines added before mainImage files)",
				  prelude_lines());
		set_error(f, msg.array);
		blog(LOG_WARNING, "[myobs-vfx] custom shader: '%s' failed to compile:\n%s", f->path, msg.array);
		dstr_free(&msg);
	}
	bfree(errors);
}

static bool file_changed(struct shader_filter *f)
{
	struct stat st;
	if (!f->path || !*f->path || os_stat(f->path, &st) != 0)
		return false;
	if (st.st_mtime != f->mtime || st.st_size != f->fsize) {
		f->mtime = st.st_mtime;
		f->fsize = st.st_size;
		return true;
	}
	return false;
}

static void shader_update(void *data, obs_data_t *s)
{
	struct shader_filter *f = data;
	const char *preset = obs_data_get_string(s, "preset");
	char *path;
	if (preset && *preset) {
		struct dstr rel = {0};
		dstr_printf(&rel, "shaders/presets/%s.shader", preset);
		path = obs_module_file(rel.array);
		dstr_free(&rel);
		if (!path)
			path = bstrdup("");
	} else {
		path = bstrdup(obs_data_get_string(s, "file"));
	}

	if (!f->path || strcmp(path, f->path) != 0) {
		bfree(f->path);
		f->path = path;
		path = NULL;
		f->mtime = 0;
		f->fsize = 0;
		f->force_reload = true;
	}
	bfree(path);

	pthread_mutex_lock(&f->up_mutex);
	read_uparams(f, s);
	pthread_mutex_unlock(&f->up_mutex);

	f->params[0] = (float)obs_data_get_double(s, "param1");
	f->params[1] = (float)obs_data_get_double(s, "param2");
	f->params[2] = (float)obs_data_get_double(s, "param3");
	f->params[3] = (float)obs_data_get_double(s, "param4");
	vfx_color_from_int(&f->color, obs_data_get_int(s, "user_color"));
}

static void *shader_create(obs_data_t *settings, obs_source_t *context)
{
	struct shader_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	pthread_mutex_init(&f->error_mutex, NULL);
	pthread_mutex_init(&f->up_mutex, NULL);
	da_init(f->uparams);
	shader_update(f, settings);
	return f;
}

static void shader_destroy(void *data)
{
	struct shader_filter *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f->path);
	bfree(f->error);
	free_uparams(f);
	pthread_mutex_destroy(&f->error_mutex);
	pthread_mutex_destroy(&f->up_mutex);
	bfree(f);
}

static void shader_tick(void *data, float seconds)
{
	struct shader_filter *f = data;

	f->time += seconds;
	if (f->time > 100000.0f)
		f->time -= 100000.0f;

	f->check_timer -= seconds;
	if (f->force_reload || f->check_timer <= 0.0f) {
		f->check_timer = 0.5f;
		const bool changed = file_changed(f);
		if (f->force_reload || changed) {
			f->force_reload = false;
			obs_enter_graphics();
			compile_shader(f);
			obs_leave_graphics();
		}
	}
}

static void set_param_float(gs_effect_t *e, const char *name, float v)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p)
		gs_effect_set_float(p, v);
}

static void set_param_vec2(gs_effect_t *e, const char *name, float x, float y)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (p) {
		struct vec2 v;
		vec2_set(&v, x, y);
		gs_effect_set_vec2(p, &v);
	}
}

static void shader_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct shader_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!f->effect || !cx || !cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	gs_effect_t *e = f->effect;
	set_param_float(e, "elapsed_time", f->time);
	set_param_vec2(e, "uv_size", (float)cx, (float)cy);
	set_param_vec2(e, "uv_pixel_interval", 1.0f / (float)cx, 1.0f / (float)cy);
	set_param_float(e, "rand_f", (float)rand() / (float)RAND_MAX);
	set_param_float(e, "param1", f->params[0]);
	set_param_float(e, "param2", f->params[1]);
	set_param_float(e, "param3", f->params[2]);
	set_param_float(e, "param4", f->params[3]);
	gs_eparam_t *pc = gs_effect_get_param_by_name(e, "user_color");
	if (pc)
		gs_effect_set_vec4(pc, &f->color);
	apply_uparams(f, e);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, e, cx, cy);
	gs_blend_state_pop();
}

static bool reload_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct shader_filter *f = data;
	if (f)
		f->force_reload = true;
	return false;
}

/* preset list: data/shaders/presets/*.shader, label from the first "//! Name" line */
static void add_presets(obs_property_t *list)
{
	char *dir = obs_module_file("shaders/presets");
	if (!dir)
		return;
	struct dstr pattern = {0};
	dstr_printf(&pattern, "%s/*.shader", dir);
	os_glob_t *g = NULL;
	if (os_glob(pattern.array, 0, &g) == 0) {
		for (size_t i = 0; i < g->gl_pathc; i++) {
			const char *path = g->gl_pathv[i].path;
			const char *base = strrchr(path, '/');
			const char *base2 = strrchr(path, '\\');
			if (!base || (base2 && base2 > base))
				base = base2;
			base = base ? base + 1 : path;
			char *key = bstrdup(base);
			char *dot = strrchr(key, '.');
			if (dot)
				*dot = 0;
			char *label = NULL;
			char *text = os_quick_read_utf8_file(path);
			if (text && strncmp(text, "//! ", 4) == 0) {
				size_t n = strcspn(text + 4, "\r\n");
				label = bstrdup_n(text + 4, n);
			}
			bfree(text);
			obs_property_list_add_string(list, label ? label : key, key);
			bfree(label);
			bfree(key);
		}
		os_globfree(g);
	}
	dstr_free(&pattern);
	bfree(dir);
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const char *preset = obs_data_get_string(s, "preset");
	const bool custom = !preset || !*preset;
	obs_property_set_visible(obs_properties_get(props, "file"), custom);
	obs_property_set_visible(obs_properties_get(props, "reload"), custom);
	for (int i = 1; i <= 4; i++) {
		char key[16];
		snprintf(key, sizeof(key), "param%d", i);
		obs_property_set_visible(obs_properties_get(props, key), custom);
	}
	obs_property_set_visible(obs_properties_get(props, "user_color"), custom);
	obs_property_set_visible(obs_properties_get(props, "help"), custom);
	return true;
}

static void add_uparam_props(struct shader_filter *f, obs_properties_t *props)
{
	char k[96], label[160];
	pthread_mutex_lock(&f->up_mutex);
	for (size_t i = 0; i < f->uparams.num; i++) {
		struct uparam *u = &f->uparams.array[i];
		switch (u->type) {
		case GS_SHADER_PARAM_FLOAT:
			obs_properties_add_float_slider(props, u->key, u->label, u->minv, u->maxv, u->step);
			break;
		case GS_SHADER_PARAM_INT:
			obs_properties_add_int_slider(props, u->key, u->label, (int)u->minv, (int)u->maxv,
						      u->step >= 1.0f ? (int)u->step : 1);
			break;
		case GS_SHADER_PARAM_BOOL:
			obs_properties_add_bool(props, u->key, u->label);
			break;
		case GS_SHADER_PARAM_VEC2:
			key_part(k, sizeof(k), u->key, "_x");
			snprintf(label, sizeof(label), "%s X", u->label);
			obs_properties_add_float_slider(props, k, label, u->minv, u->maxv, u->step);
			key_part(k, sizeof(k), u->key, "_y");
			snprintf(label, sizeof(label), "%s Y", u->label);
			obs_properties_add_float_slider(props, k, label, u->minv, u->maxv, u->step);
			break;
		case GS_SHADER_PARAM_VEC3:
			obs_properties_add_color(props, u->key, u->label);
			break;
		case GS_SHADER_PARAM_VEC4:
			obs_properties_add_color_alpha(props, u->key, u->label);
			break;
		default:
			break;
		}
	}
	pthread_mutex_unlock(&f->up_mutex);
}

static obs_properties_t *shader_properties(void *data)
{
	struct shader_filter *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, "preset", obs_module_text("Shader.Preset"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Shader.Preset.Custom"), "");
	add_presets(p);
	obs_property_set_modified_callback(p, preset_modified);

	char *examples = obs_module_file("shaders");
	obs_properties_add_path(props, "file", obs_module_text("Shader.File"), OBS_PATH_FILE,
				"Shaders (*.shader *.effect *.hlsl *.txt);;All files (*.*)", examples);
	bfree(examples);
	obs_properties_add_button2(props, "reload", obs_module_text("Shader.Reload"), reload_clicked, f);

	for (int i = 1; i <= 4; i++) {
		char key[16], label[32];
		snprintf(key, sizeof(key), "param%d", i);
		snprintf(label, sizeof(label), "Shader.Param%d", i);
		obs_properties_add_float_slider(props, key, obs_module_text(label), 0.0, 1.0, 0.01);
	}
	obs_properties_add_color_alpha(props, "user_color", obs_module_text("Shader.Color"));
	if (f)
		add_uparam_props(f, props);

	if (f) {
		pthread_mutex_lock(&f->error_mutex);
		if (f->error) {
			p = obs_properties_add_text(props, "error", f->error, OBS_TEXT_INFO);
			obs_property_text_set_info_type(p, OBS_TEXT_INFO_ERROR);
			obs_property_text_set_info_word_wrap(p, true);
		}
		pthread_mutex_unlock(&f->error_mutex);
	}
	p = obs_properties_add_text(props, "help", obs_module_text("Shader.Help"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	return props;
}

static void shader_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "preset", "");
	obs_data_set_default_string(s, "file", "");
	obs_data_set_default_double(s, "param1", 0.5);
	obs_data_set_default_double(s, "param2", 0.5);
	obs_data_set_default_double(s, "param3", 0.5);
	obs_data_set_default_double(s, "param4", 0.5);
	obs_data_set_default_int(s, "user_color", 0xFFFFFFFF);
}

struct obs_source_info myobs_shader_filter = {
	.id = "myobs_shader_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = shader_get_name,
	.create = shader_create,
	.destroy = shader_destroy,
	.update = shader_update,
	.video_tick = shader_tick,
	.video_render = shader_render,
	.get_properties = shader_properties,
	.get_defaults = shader_defaults,
};
