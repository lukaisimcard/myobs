#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-record", "en-US")

extern struct obs_source_info myobs_source_record_filter;

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs record (Source Record filter)";
}

bool obs_module_load(void)
{
	obs_register_source(&myobs_source_record_filter);
	return true;
}
