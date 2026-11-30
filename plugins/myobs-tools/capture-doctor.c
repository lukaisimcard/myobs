/* Capture doctor (myobs): watches game/window/display capture sources that are on screen and
 * warns when one shows only black for several seconds, with plain-word fix hints.
 *
 * A worker thread wakes once per second, enters the graphics context, renders every visible
 * capture source into a tiny 128x72 texture and reads it back. A source whose size is > 0 but
 * whose pixels are all (near) black for BLACK_SECONDS seconds is reported once per session
 * (again after it recovered). Sources with size 0 (game not started, window not found) are
 * normal and not reported. */

#include <obs-module.h>
#include <util/threading.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <util/darray.h>
#include <string.h>
#include <stdlib.h>
#include "myobs-tools.h"

#define PROBE_W 128
#define PROBE_H 72
#define BLACK_LEVEL 10 /* max channel value (0..255) that still counts as black */
#define BLACK_SECONDS 5

struct watched {
	obs_weak_source_t *weak;
	int black_seconds;
	bool reported;
};

static struct {
	pthread_t thread;
	bool thread_ok;
	os_event_t *stop;
	DARRAY(struct watched) watched;
	gs_texrender_t *texrender;
	gs_stagesurf_t *stage;
	volatile bool enabled;
	char *extra_ids; /* test hook: MYOBS_CAPTURE_DOCTOR_IDS, comma separated extra source ids */
	int black_seconds;
} doc;

void myobs_capture_doctor_set_enabled(bool enabled)
{
	doc.enabled = enabled;
}

bool myobs_capture_doctor_enabled(void)
{
	return doc.enabled;
}

static bool is_capture_id(const char *id)
{
	if (!id)
		return false;
	if (strcmp(id, "game_capture") == 0 || strcmp(id, "window_capture") == 0 ||
	    strcmp(id, "monitor_capture") == 0)
		return true;
	if (doc.extra_ids) {
		const char *p = strstr(doc.extra_ids, id);
		size_t n = strlen(id);
		if (p && (p == doc.extra_ids || p[-1] == ',') && (p[n] == 0 || p[n] == ','))
			return true;
	}
	return false;
}

static const char *hint_key(const char *id)
{
	if (strcmp(id, "game_capture") == 0)
		return "CaptureDoctor.Hints.Game";
	if (strcmp(id, "window_capture") == 0)
		return "CaptureDoctor.Hints.Window";
	if (strcmp(id, "monitor_capture") == 0)
		return "CaptureDoctor.Hints.Display";
	return "CaptureDoctor.Hints.Other";
}

static struct watched *find_watched(obs_source_t *src)
{
	for (size_t i = 0; i < doc.watched.num; i++)
		if (obs_weak_source_references_source(doc.watched.array[i].weak, src))
			return &doc.watched.array[i];
	return NULL;
}

/* drop entries whose source is gone */
static void prune_watched(void)
{
	for (size_t i = doc.watched.num; i > 0; i--) {
		struct watched *w = &doc.watched.array[i - 1];
		obs_source_t *s = obs_weak_source_get_source(w->weak);
		if (s) {
			obs_source_release(s);
			continue;
		}
		obs_weak_source_release(w->weak);
		da_erase(doc.watched, i - 1);
	}
}

struct candidates {
	DARRAY(obs_source_t *) list;
};

static bool enum_capture(void *param, obs_source_t *src)
{
	struct candidates *c = param;
	if (!is_capture_id(obs_source_get_id(src)))
		return true;
	if (!obs_source_showing(src) || !obs_source_enabled(src))
		return true;
	obs_source_t *ref = obs_source_get_ref(src);
	if (ref)
		da_push_back(c->list, &ref);
	return true;
}

/* returns 1 = black, 0 = has content, -1 = could not check (size 0 etc.) */
static int probe_black(obs_source_t *src)
{
	uint32_t cx = obs_source_get_width(src);
	uint32_t cy = obs_source_get_height(src);
	if (!cx || !cy)
		return -1;

	int result = -1;
	obs_enter_graphics();
	if (!doc.texrender)
		doc.texrender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!doc.stage)
		doc.stage = gs_stagesurface_create(PROBE_W, PROBE_H, GS_RGBA);

	gs_texrender_reset(doc.texrender);
	if (gs_texrender_begin(doc.texrender, PROBE_W, PROBE_H)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		obs_source_video_render(src);
		gs_blend_state_pop();
		gs_texrender_end(doc.texrender);

		gs_stage_texture(doc.stage, gs_texrender_get_texture(doc.texrender));
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(doc.stage, &data, &linesize)) {
			int maxv = 0;
			for (uint32_t y = 0; y < PROBE_H; y++) {
				const uint8_t *row = data + (size_t)y * linesize;
				for (uint32_t x = 0; x < PROBE_W * 4; x++) {
					if ((x & 3) == 3)
						continue; /* alpha */
					if (row[x] > maxv)
						maxv = row[x];
				}
			}
			gs_stagesurface_unmap(doc.stage);
			result = maxv <= BLACK_LEVEL ? 1 : 0;
		}
	}
	obs_leave_graphics();
	return result;
}

static void check_source(obs_source_t *src)
{
	struct watched *w = find_watched(src);
	if (!w) {
		struct watched nw = {obs_source_get_weak_source(src), 0, false};
		da_push_back(doc.watched, &nw);
		w = &doc.watched.array[doc.watched.num - 1];
	}

	int black = probe_black(src);
	if (black != 1) {
		if (black == 0 && w->reported)
			blog(LOG_INFO, "[myobs] capture doctor: '%s' shows a picture again", obs_source_get_name(src));
		if (black == 0)
			w->reported = false;
		w->black_seconds = 0;
		return;
	}

	w->black_seconds++;
	if (w->reported || w->black_seconds < doc.black_seconds)
		return;
	w->reported = true;

	const char *id = obs_source_get_id(src);
	const char *name = obs_source_get_name(src);
	const char *hints = obs_module_text(hint_key(id));
	blog(LOG_WARNING, "[myobs] capture doctor: '%s' (%s, %ux%u) has been black for %d s", name, id,
	     obs_source_get_width(src), obs_source_get_height(src), w->black_seconds);
	/* hints are multi-line; log them line by line so they read well in the log */
	char *copy = bstrdup(hints);
	char *line = copy;
	while (line && *line) {
		char *nl = strchr(line, '\n');
		if (nl)
			*nl = 0;
		if (*line)
			blog(LOG_WARNING, "[myobs] capture doctor:   %s", line);
		line = nl ? nl + 1 : NULL;
	}
	bfree(copy);
	myobs_capture_doctor_notify(name, id, hints);
}

static void *doctor_thread(void *unused)
{
	UNUSED_PARAMETER(unused);
	os_set_thread_name("myobs capture doctor");

	while (os_event_timedwait(doc.stop, 1000) == ETIMEDOUT) {
		if (!doc.enabled)
			continue;

		struct candidates c;
		da_init(c.list);
		obs_enum_sources(enum_capture, &c);
		for (size_t i = 0; i < c.list.num; i++) {
			check_source(c.list.array[i]);
			obs_source_release(c.list.array[i]);
		}
		da_free(c.list);
		prune_watched();
	}
	return NULL;
}

void myobs_capture_doctor_load(void)
{
	memset(&doc, 0, sizeof(doc));
	da_init(doc.watched);
	doc.enabled = myobs_capture_doctor_enabled_saved();
	doc.black_seconds = BLACK_SECONDS;

	const char *ids = getenv("MYOBS_CAPTURE_DOCTOR_IDS");
	if (ids && *ids)
		doc.extra_ids = bstrdup(ids);
	const char *secs = getenv("MYOBS_CAPTURE_DOCTOR_SECONDS");
	if (secs && atoi(secs) > 0)
		doc.black_seconds = atoi(secs);

	if (os_event_init(&doc.stop, OS_EVENT_TYPE_MANUAL) != 0)
		return;
	doc.thread_ok = pthread_create(&doc.thread, NULL, doctor_thread, NULL) == 0;
	blog(LOG_INFO, "[myobs] capture doctor loaded (%s, black after %d s)", doc.enabled ? "on" : "off",
	     doc.black_seconds);
}

void myobs_capture_doctor_shutdown(void)
{
	if (doc.thread_ok) {
		os_event_signal(doc.stop);
		pthread_join(doc.thread, NULL);
		doc.thread_ok = false;
	}
	os_event_destroy(doc.stop);
	doc.stop = NULL;

	if (doc.texrender || doc.stage) {
		obs_enter_graphics();
		gs_texrender_destroy(doc.texrender);
		gs_stagesurface_destroy(doc.stage);
		obs_leave_graphics();
		doc.texrender = NULL;
		doc.stage = NULL;
	}
}

void myobs_capture_doctor_unload(void)
{
	myobs_capture_doctor_shutdown();

	for (size_t i = 0; i < doc.watched.num; i++)
		obs_weak_source_release(doc.watched.array[i].weak);
	da_free(doc.watched);
	bfree(doc.extra_ids);
	doc.extra_ids = NULL;
}
