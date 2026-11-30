#include <obs-module.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <string.h>
#include "ai-ort.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-ai", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs AI filters: background removal / blur / replace, low-light enhance, face framing, upscale, object detection and noise removal (ONNX Runtime, DirectML)";
}

extern struct obs_source_info myobs_ai_background_filter;
extern struct obs_source_info myobs_ai_lowlight_filter;
extern struct obs_source_info myobs_ai_face_filter;
extern struct obs_source_info myobs_ai_upscale_filter;
extern struct obs_source_info myobs_ai_denoise_filter;
extern struct obs_source_info myobs_ai_detect_filter;

static gs_effect_t *g_effect, *g_detect_effect;

gs_effect_t *myobs_ai_effect(void)
{
	return g_effect;
}

gs_effect_t *myobs_ai_detect_effect(void)
{
	return g_detect_effect;
}

/* data/models/<file>, or models/<file> next to the plugin DLL (build folder) */
char *myobs_ai_find_model(const char *file)
{
	struct dstr rel = {0};
	dstr_printf(&rel, "models/%s", file);
	char *path = obs_module_file(rel.array);
	dstr_free(&rel);
	if (path && os_file_exists(path))
		return path;
	bfree(path);

	const char *bin = obs_get_module_binary_path(obs_current_module());
	if (!bin)
		return NULL;
	struct dstr p = {0};
	dstr_copy(&p, bin);
	dstr_replace(&p, "\\", "/");
	const char *slash = strrchr(p.array, '/');
	if (slash)
		dstr_resize(&p, (size_t)(slash - p.array));
	dstr_catf(&p, "/models/%s", file);
	if (os_file_exists(p.array))
		return p.array;
	dstr_free(&p);
	return NULL;
}

bool obs_module_load(void)
{
	char *path = obs_module_file("ai.effect");
	obs_enter_graphics();
	char *err = NULL;
	g_effect = path ? gs_effect_create_from_file(path, &err) : NULL;
	obs_leave_graphics();
	if (!g_effect)
		blog(LOG_ERROR, "[myobs-ai] could not load ai.effect: %s", err ? err : "(missing)");
	bfree(err);
	bfree(path);

	path = obs_module_file("detect.effect");
	err = NULL;
	obs_enter_graphics();
	g_detect_effect = path ? gs_effect_create_from_file(path, &err) : NULL;
	obs_leave_graphics();
	if (!g_detect_effect)
		blog(LOG_ERROR, "[myobs-ai] could not load detect.effect: %s", err ? err : "(missing)");
	bfree(err);
	bfree(path);

	if (!ai_ort_init())
		blog(LOG_WARNING, "[myobs-ai] ONNX Runtime not available, the AI filters pass video through");

	obs_register_source(&myobs_ai_background_filter);
	obs_register_source(&myobs_ai_lowlight_filter);
	obs_register_source(&myobs_ai_face_filter);
	obs_register_source(&myobs_ai_upscale_filter);
	obs_register_source(&myobs_ai_denoise_filter);
	obs_register_source(&myobs_ai_detect_filter);
	return true;
}

void obs_module_unload(void)
{
	ai_ort_shutdown();
	obs_enter_graphics();
	gs_effect_destroy(g_effect);
	gs_effect_destroy(g_detect_effect);
	g_effect = NULL;
	g_detect_effect = NULL;
	obs_leave_graphics();
}
