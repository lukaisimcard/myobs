/* myobs-captions: offline live captions (whisper.cpp) */

#include "captions.h"

#include <obs-frontend-api.h>
#include <util/platform.h>
#include <whisper.h>

#include <stdlib.h>
#include <string.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("myobs-captions", "en-US")

bool cap_test_mode = false;

MODULE_EXPORT const char *obs_module_description(void)
{
	return "myobs Live Captions: offline speech to text with whisper.cpp";
}

/* MYOBS_CAPTIONS_TEST=record: record from 3 s to 25 s after loading so the .srt writer can be checked */
static pthread_t test_thread;
static bool test_thread_ok;
static os_event_t *test_stop;

static void ui_record(void *param)
{
	if (param)
		obs_frontend_recording_start();
	else
		obs_frontend_recording_stop();
}

static void *test_worker(void *unused)
{
	UNUSED_PARAMETER(unused);
	if (os_event_timedwait(test_stop, 3000) == 0)
		return NULL;
	blog(LOG_INFO, "[myobs-captions] test: starting recording");
	obs_queue_task(OBS_TASK_UI, ui_record, (void *)1, false);
	if (os_event_timedwait(test_stop, 22000) == 0)
		return NULL;
	blog(LOG_INFO, "[myobs-captions] test: stopping recording");
	obs_queue_task(OBS_TASK_UI, ui_record, NULL, false);
	return NULL;
}

static void test_event(enum obs_frontend_event event, void *unused)
{
	UNUSED_PARAMETER(unused);
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && !test_thread_ok) {
		os_event_init(&test_stop, OS_EVENT_TYPE_MANUAL);
		test_thread_ok = pthread_create(&test_thread, NULL, test_worker, NULL) == 0;
	} else if (event == OBS_FRONTEND_EVENT_EXIT && test_thread_ok) {
		os_event_signal(test_stop);
		pthread_join(test_thread, NULL);
		os_event_destroy(test_stop);
		test_thread_ok = false;
	}
}

bool obs_module_load(void)
{
	const char *t = getenv("MYOBS_CAPTIONS_TEST");
	cap_test_mode = t && *t && *t != '0';
	if (t && strcmp(t, "record") == 0)
		obs_frontend_add_event_callback(test_event, NULL);
	cap_bus_init();
	cap_srt_init();
	obs_register_source(&cap_filter_info);
	obs_register_source(&cap_source_info);
	blog(LOG_INFO, "[myobs-captions] loaded, whisper.cpp %s, %s", whisper_version(), whisper_print_system_info());
	return true;
}

void obs_module_unload(void)
{
	cap_source_free_graphics();
	cap_srt_free();
	cap_bus_free();
}
