#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-vfx", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs VFX (3D, transitions, visual effects)";
}

bool obs_module_load(void)
{
	/* register sources, filters and transitions here */
	return true;
}
