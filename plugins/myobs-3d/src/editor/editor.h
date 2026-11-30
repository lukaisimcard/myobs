/* myobs 3D Studio editor entry points, called by the engine module (src/myobs-3d.c). */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void m3d_editor_load(void);   /* obs_module_load, after the 3D Scene source is registered */
void m3d_editor_unload(void); /* obs_module_unload */

#ifdef __cplusplus
}
#endif
