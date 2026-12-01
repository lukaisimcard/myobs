#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-filters", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs filters (upscaling, webcam enhance, webcam denoise, looks, shape masks, key light, blur pack, auto level audio)";
}

extern struct obs_source_info myobs_upscale_filter;
extern struct obs_source_info myobs_enhance_filter;
extern struct obs_source_info myobs_denoise_video_filter;
extern struct obs_source_info myobs_looks_filter;
extern struct obs_source_info myobs_shape_filter;
extern struct obs_source_info myobs_keylight_filter;
extern struct obs_source_info myobs_motionblur_filter;
extern struct obs_source_info myobs_greenscreen_filter;
extern struct obs_source_info myobs_particles_source;
extern struct obs_source_info myobs_autolevel_filter;
extern struct obs_source_info myobs_blur_filter;

bool obs_module_load(void)
{
	obs_register_source(&myobs_upscale_filter);
	obs_register_source(&myobs_enhance_filter);
	obs_register_source(&myobs_denoise_video_filter);
	obs_register_source(&myobs_looks_filter);
	obs_register_source(&myobs_shape_filter);
	obs_register_source(&myobs_keylight_filter);
	obs_register_source(&myobs_motionblur_filter);
	obs_register_source(&myobs_greenscreen_filter);
	obs_register_source(&myobs_particles_source);
	obs_register_source(&myobs_autolevel_filter);
	obs_register_source(&myobs_blur_filter);
	return true;
}
