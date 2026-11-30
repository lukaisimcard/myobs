#include <obs-module.h>
#include "ntsc-ffi.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-ntsc", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs NTSC / VHS filter (ntsc-rs)";
}

extern struct obs_source_info myobs_ntsc_filter;
void myobs_ntsc_init_descs(void);
void myobs_ntsc_free_descs(void);

bool obs_module_load(void)
{
	myobs_ntsc_init_descs();
	obs_register_source(&myobs_ntsc_filter);
	blog(LOG_INFO, "[myobs-ntsc] loaded, %s, %u settings", ntsc_version(), ntsc_desc_count());
	return true;
}

void obs_module_unload(void)
{
	myobs_ntsc_free_descs();
}
