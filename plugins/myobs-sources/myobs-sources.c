#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/threading.h>
#include "sources-common.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-sources", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs sources (Source Clone, Freeze, Instant Replay, Gradient, Timer)";
}

extern struct obs_source_info myobs_clone_source;
extern struct obs_source_info myobs_freeze_filter;
extern struct obs_source_info myobs_replay_source;
extern struct obs_source_info myobs_gradient_source;
extern struct obs_source_info myobs_timer_source;

gs_effect_t *myobs_sources_effect = NULL;

static pthread_mutex_t scene_mutex;
static obs_weak_source_t *preview_scene;
static obs_weak_source_t *program_scene;

static obs_source_t *get_weak(obs_weak_source_t *w)
{
	pthread_mutex_lock(&scene_mutex);
	obs_source_t *s = w ? obs_weak_source_get_source(w) : NULL;
	pthread_mutex_unlock(&scene_mutex);
	return s;
}

obs_source_t *myobs_sources_get_preview_scene(void)
{
	return get_weak(preview_scene);
}

obs_source_t *myobs_sources_get_program_scene(void)
{
	return get_weak(program_scene);
}

static void set_weak(obs_weak_source_t **w, obs_source_t *s)
{
	obs_weak_source_t *nw = s ? obs_source_get_weak_source(s) : NULL;
	pthread_mutex_lock(&scene_mutex);
	obs_weak_source_t *old = *w;
	*w = nw;
	pthread_mutex_unlock(&scene_mutex);
	obs_weak_source_release(old);
}

static void refresh_scenes(void)
{
	obs_source_t *program = obs_frontend_get_current_scene();
	obs_source_t *preview = obs_frontend_preview_program_mode_active() ? obs_frontend_get_current_preview_scene()
									    : NULL;
	set_weak(&program_scene, program);
	set_weak(&preview_scene, preview ? preview : program);
	obs_source_release(program);
	obs_source_release(preview);
}

static void frontend_event(enum obs_frontend_event event, void *data)
{
	UNUSED_PARAMETER(data);
	switch (event) {
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
	case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
	case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
	case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		refresh_scenes();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
	case OBS_FRONTEND_EVENT_EXIT:
		set_weak(&program_scene, NULL);
		set_weak(&preview_scene, NULL);
		break;
	default:
		break;
	}
}

bool obs_module_load(void)
{
	pthread_mutex_init(&scene_mutex, NULL);

	obs_enter_graphics();
	myobs_sources_effect = myobs_src_load_effect("sources.effect");
	obs_leave_graphics();

	obs_register_source(&myobs_clone_source);
	obs_register_source(&myobs_freeze_filter);
	obs_register_source(&myobs_replay_source);
	obs_register_source(&myobs_gradient_source);
	obs_register_source(&myobs_timer_source);

	obs_frontend_add_event_callback(frontend_event, NULL);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(frontend_event, NULL);
	set_weak(&program_scene, NULL);
	set_weak(&preview_scene, NULL);
	obs_enter_graphics();
	gs_effect_destroy(myobs_sources_effect);
	myobs_sources_effect = NULL;
	obs_leave_graphics();
	pthread_mutex_destroy(&scene_mutex);
}
