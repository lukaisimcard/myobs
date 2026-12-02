#pragma once

#include <obs-module.h>
#include <util/threading.h>
#include <util/platform.h>

/* Shared render/capture/worker plumbing of the AI filters:
 * - renders the filter target at full size into a texrender (returned for compositing)
 * - every fed frame is also downscaled on the GPU and staged; the frame staged on the previous render is mapped
 *   (no GPU stall) and handed to a worker thread, or dropped if the worker is still busy. */

typedef void (*ai_process_fn)(void *param, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride);
typedef void (*ai_release_fn)(void *param);

/* a hidden filter frees its model session after this long (re-shown sooner: nothing is reloaded) */
#define AI_IDLE_RELEASE_NS 10000000000ULL

struct ai_capture {
	obs_source_t *context;
	gs_texrender_t *full, *small;
	gs_stagesurf_t *stage[2];
	bool staged[2];
	uint32_t stage_w[2], stage_h[2];
	int cur;

	pthread_t thread;
	bool thread_ok;
	os_event_t *event;
	volatile bool stop;
	pthread_mutex_t mutex;
	bool busy;
	uint8_t *buf;
	size_t cap;
	uint32_t w, h;
	ai_process_fn process;
	void *param;
	volatile long dropped;
	const char *thread_name;

	/* idle release (under mutex): see ai_capture_hide */
	ai_release_fn release;
	bool hidden, released;
	uint64_t hidden_ns;
};

bool ai_capture_init(struct ai_capture *c, obs_source_t *context, ai_process_fn process, void *param,
		     const char *thread_name);
void ai_capture_free(struct ai_capture *c);

/* release(param) runs on the worker thread once the filter was hidden for AI_IDLE_RELEASE_NS; it frees the model
 * session and worker buffers, process() makes them again with the next frame */
void ai_capture_set_release(struct ai_capture *c, ai_release_fn release);
/* call from the filter's .hide: frees the capture textures and staging surfaces now, starts the idle timer */
void ai_capture_hide(struct ai_capture *c);

/* call from video_render. pw/ph: capture size for the worker; feed=false skips capturing this frame.
 * Returns the full-size source texture (GS_RGBA, straight alpha) or NULL if the filter must be skipped. */
gs_texture_t *ai_capture_render(struct ai_capture *c, uint32_t cx, uint32_t cy, uint32_t pw, uint32_t ph,
				bool feed);

/* same for a source that is not a filter: renders src (any source, e.g. a camera) at cx x cy */
gs_texture_t *ai_capture_render_source(struct ai_capture *c, obs_source_t *src, uint32_t cx, uint32_t cy, uint32_t pw,
				       uint32_t ph, bool feed);

/* capture size that keeps the aspect ratio for a given height (even width, at most the source size) */
void ai_capture_size(uint32_t cx, uint32_t cy, uint32_t want_h, uint32_t *pw, uint32_t *ph);
