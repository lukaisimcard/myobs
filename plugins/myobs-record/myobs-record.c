#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-record", "en-US")

extern struct obs_source_info myobs_source_record_filter;
extern struct obs_source_info myobs_lower_third;

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs record (Source Record filter, Lower Third source)";
}

bool obs_module_load(void)
{
	obs_register_source(&myobs_source_record_filter);
	obs_register_source(&myobs_lower_third);
	return true;
}
