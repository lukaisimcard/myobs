#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-tools", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs tools (multistream, capture doctor)";
}

bool obs_module_load(void)
{
	/* tools register here */
	return true;
}
