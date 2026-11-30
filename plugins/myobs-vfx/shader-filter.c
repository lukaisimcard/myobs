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
 */

#include "vfx-common.h"
#include <sys/stat.h>
#include <util/dstr.h>
#include <util/threading.h>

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
};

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
	const char *path = obs_data_get_string(s, "file");

	if (!f->path || strcmp(path, f->path) != 0) {
		bfree(f->path);
		f->path = bstrdup(path);
		f->mtime = 0;
		f->fsize = 0;
		f->force_reload = true;
	}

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
	pthread_mutex_destroy(&f->error_mutex);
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

static obs_properties_t *shader_properties(void *data)
{
	struct shader_filter *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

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
