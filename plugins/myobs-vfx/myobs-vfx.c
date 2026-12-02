#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-vfx", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs VFX (3D, transitions, visual effects)";
}

extern struct obs_source_info myobs_transform3d_filter;
extern struct obs_source_info myobs_glitch_filter;
extern struct obs_source_info myobs_vhs_filter;
extern struct obs_source_info myobs_pixelate_filter;
extern struct obs_source_info myobs_retro_fx_filter;
extern struct obs_source_info myobs_bloom_filter;
extern struct obs_source_info myobs_shake_filter;
extern struct obs_source_info myobs_shader_filter;
extern struct obs_source_info myobs_cube_transition;
extern struct obs_source_info myobs_flip_transition;
extern struct obs_source_info myobs_zoom_transition;
extern struct obs_source_info myobs_audio_visualizer;
extern struct obs_source_info myobs_move_transition;
extern struct obs_source_info myobs_pagecurl_transition;
extern struct obs_source_info myobs_shatter_transition;
extern struct obs_source_info myobs_animate_filter;
extern struct obs_source_info myobs_move_source_filter;
extern struct obs_source_info myobs_move_value_filter;
extern struct obs_source_info myobs_scale_sound_filter;
extern struct obs_source_info myobs_mouse_zoom_filter;
extern struct obs_source_info myobs_sgs_filter;
extern struct obs_source_info myobs_scene_transition;
extern struct obs_source_info myobs_timewarp_filter;
extern struct obs_source_info myobs_advmask_filter;
extern struct obs_source_info myobs_shapes3d_filter;
extern struct obs_source_info myobs_depth3d_filter;
extern struct obs_source_info myobs_holo3d_filter;
extern struct obs_source_info myobs_tunnel3d_filter;
extern struct obs_source_info myobs_fold3d_filter;
extern struct obs_source_info myobs_fold3d_transition;
extern struct obs_source_info myobs_stereo3d_filter;

bool obs_module_load(void)
{
	obs_register_source(&myobs_transform3d_filter);
	obs_register_source(&myobs_glitch_filter);
	obs_register_source(&myobs_vhs_filter);
	obs_register_source(&myobs_pixelate_filter);
	obs_register_source(&myobs_retro_fx_filter);
	obs_register_source(&myobs_bloom_filter);
	obs_register_source(&myobs_shake_filter);
	obs_register_source(&myobs_shader_filter);
	obs_register_source(&myobs_cube_transition);
	obs_register_source(&myobs_flip_transition);
	obs_register_source(&myobs_zoom_transition);
	obs_register_source(&myobs_audio_visualizer);
	obs_register_source(&myobs_move_transition);
	obs_register_source(&myobs_pagecurl_transition);
	obs_register_source(&myobs_shatter_transition);
	obs_register_source(&myobs_animate_filter);
	obs_register_source(&myobs_move_source_filter);
	obs_register_source(&myobs_move_value_filter);
	obs_register_source(&myobs_scale_sound_filter);
	obs_register_source(&myobs_mouse_zoom_filter);
	obs_register_source(&myobs_sgs_filter);
	obs_register_source(&myobs_scene_transition);
	obs_register_source(&myobs_timewarp_filter);
	obs_register_source(&myobs_advmask_filter);
	obs_register_source(&myobs_shapes3d_filter);
	obs_register_source(&myobs_depth3d_filter);
	obs_register_source(&myobs_holo3d_filter);
	obs_register_source(&myobs_tunnel3d_filter);
	obs_register_source(&myobs_fold3d_filter);
	obs_register_source(&myobs_fold3d_transition);
	obs_register_source(&myobs_stereo3d_filter);
	return true;
}

void vfx_scratch_free_all(void);

void obs_module_unload(void)
{
	vfx_scratch_free_all();
}
