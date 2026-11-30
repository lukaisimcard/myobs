/* myobs-3d: Blender-like 3D scenes for myobs (engine + model import + 3D Studio editor) */
#include <obs-module.h>
#include "myobs3d.h"
#include "render/renderer.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-3d", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs 3D: scenes with models, OBS source layers, lights, shadows and a 3D Studio editor";
}

extern struct obs_source_info m3d_scene_source_info;

/* editor lane hooks (src/editor). Weak on MSVC via /alternatename so the plugin links without them. */
void m3d_editor_load(void);
void m3d_editor_unload(void);
void m3d_editor_load_stub(void) {}
void m3d_editor_unload_stub(void) {}
#if defined(_MSC_VER)
#pragma comment(linker, "/alternatename:m3d_editor_load=m3d_editor_load_stub")
#pragma comment(linker, "/alternatename:m3d_editor_unload=m3d_editor_unload_stub")
#endif

bool obs_module_load(void)
{
	m3d_asset_register_builtin_loaders();
	obs_register_source(&m3d_scene_source_info);
	m3d_editor_load();
	return true;
}

void obs_module_unload(void)
{
	m3d_editor_unload();
	m3d_render_module_free();
	m3d_asset_cache_free();
}
