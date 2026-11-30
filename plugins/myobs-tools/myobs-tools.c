#include <obs-module.h>
#include "myobs-tools.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-tools", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs tools (multistream, capture doctor)";
}

bool obs_module_load(void)
{
	myobs_multistream_load();
	myobs_capture_doctor_ui_load();
	myobs_capture_doctor_load();
	return true;
}

void obs_module_unload(void)
{
	myobs_capture_doctor_unload();
	myobs_multistream_unload();
}
