#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-filters", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs filters (upscaling and effects)";
}

extern struct obs_source_info myobs_upscale_filter;

bool obs_module_load(void)
{
	obs_register_source(&myobs_upscale_filter);
	return true;
}
