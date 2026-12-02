#include <graphics/graphics.h>
#include <util/bmem.h>
#include <string.h>
#include <errno.h>
#include "ai-capture.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static void *worker_main(void *data)
{
	struct ai_capture *c = data;
	os_set_thread_name(c->thread_name);
#ifdef _WIN32
	/* inference is background work: a game (or the encoder) goes first */
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
	for (;;) {
		/* wakes every second to see if a hidden filter's model can go */
		const int r = os_event_timedwait(c->event, 1000);
		if (c->stop)
			break;
		if (r != 0 && r != ETIMEDOUT)
			break;
		pthread_mutex_lock(&c->mutex);
		const bool job = c->busy;
		uint32_t w = c->w, h = c->h;
		const bool rel = !job && c->release && c->hidden && !c->released &&
				 os_gettime_ns() - c->hidden_ns >= AI_IDLE_RELEASE_NS;
		if (rel)
			c->released = true;
		pthread_mutex_unlock(&c->mutex);
		if (job) {
			if (w && h)
				c->process(c->param, c->buf, w, h, w * 4);
			pthread_mutex_lock(&c->mutex);
			c->busy = false;
			pthread_mutex_unlock(&c->mutex);
		}
		if (rel) {
			blog(LOG_INFO, "[myobs-ai] %s: hidden, model unloaded", c->thread_name);
			c->release(c->param);
		}
	}
	return NULL;
}

bool ai_capture_init(struct ai_capture *c, obs_source_t *context, ai_process_fn process, void *param,
		     const char *thread_name)
{
	memset(c, 0, sizeof(*c));
	c->context = context;
	c->process = process;
	c->param = param;
	c->thread_name = thread_name;
	pthread_mutex_init_value(&c->mutex);
	if (pthread_mutex_init(&c->mutex, NULL) != 0)
		return false;
	if (os_event_init(&c->event, OS_EVENT_TYPE_AUTO) != 0)
		return false;
	obs_enter_graphics();
	c->full = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	c->small = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	c->thread_ok = pthread_create(&c->thread, NULL, worker_main, c) == 0;
	if (!c->thread_ok)
		blog(LOG_ERROR, "[myobs-ai] could not start the worker thread");
	return true;
}

void ai_capture_free(struct ai_capture *c)
{
	if (c->thread_ok) {
		c->stop = true;
		os_event_signal(c->event);
		pthread_join(c->thread, NULL);
		c->thread_ok = false;
	}
	if (c->event)
		os_event_destroy(c->event);
	c->event = NULL;
	pthread_mutex_destroy(&c->mutex);
	obs_enter_graphics();
	gs_texrender_destroy(c->full);
	gs_texrender_destroy(c->small);
	gs_stagesurface_destroy(c->stage[0]);
	gs_stagesurface_destroy(c->stage[1]);
	obs_leave_graphics();
	bfree(c->buf);
	memset(c, 0, sizeof(*c));
}

void ai_capture_set_release(struct ai_capture *c, ai_release_fn release)
{
	pthread_mutex_lock(&c->mutex);
	c->release = release;
	pthread_mutex_unlock(&c->mutex);
}

/* video thread, like feed(): the capture buffer is only written there while the worker is not busy */
void ai_capture_hide(struct ai_capture *c)
{
	if (!c->full)
		return;
	obs_enter_graphics();
	gs_texrender_destroy(c->full);
	gs_texrender_destroy(c->small);
	c->full = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	c->small = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	for (int i = 0; i < 2; i++) {
		gs_stagesurface_destroy(c->stage[i]);
		c->stage[i] = NULL;
		c->staged[i] = false;
		c->stage_w[i] = c->stage_h[i] = 0;
	}
	obs_leave_graphics();

	pthread_mutex_lock(&c->mutex);
	if (!c->busy) {
		bfree(c->buf);
		c->buf = NULL;
		c->cap = 0;
		c->w = c->h = 0;
	}
	c->hidden = true;
	c->hidden_ns = os_gettime_ns();
	pthread_mutex_unlock(&c->mutex);
}

void ai_capture_size(uint32_t cx, uint32_t cy, uint32_t want_h, uint32_t *pw, uint32_t *ph)
{
	if (!want_h || want_h >= cy) {
		*pw = cx;
		*ph = cy;
		return;
	}
	uint32_t w = (uint32_t)((double)cx * (double)want_h / (double)cy + 0.5);
	w = (w + 1) & ~1u;
	*pw = w < 2 ? 2 : w;
	*ph = want_h < 2 ? 2 : want_h;
}

static void feed(struct ai_capture *c, int idx)
{
	pthread_mutex_lock(&c->mutex);
	c->hidden = false;
	c->released = false;
	pthread_mutex_unlock(&c->mutex);

	if (!c->staged[idx])
		return;
	c->staged[idx] = false;

	pthread_mutex_lock(&c->mutex);
	bool busy = c->busy;
	pthread_mutex_unlock(&c->mutex);
	if (busy) {
		os_atomic_inc_long(&c->dropped);
		return;
	}
	if (!c->thread_ok)
		return;

	uint8_t *data;
	uint32_t linesize;
	if (!gs_stagesurface_map(c->stage[idx], &data, &linesize))
		return;
	uint32_t w = c->stage_w[idx], h = c->stage_h[idx];
	size_t row = (size_t)w * 4, need = row * h;
	if (c->cap < need) {
		bfree(c->buf);
		c->buf = bmalloc(need);
		c->cap = need;
	}
	if (linesize == row) {
		memcpy(c->buf, data, need);
	} else {
		for (uint32_t y = 0; y < h; y++)
			memcpy(c->buf + row * y, data + (size_t)linesize * y, row);
	}
	gs_stagesurface_unmap(c->stage[idx]);

	pthread_mutex_lock(&c->mutex);
	c->w = w;
	c->h = h;
	c->busy = true;
	pthread_mutex_unlock(&c->mutex);
	os_event_signal(c->event);
}

static void draw_plain(gs_texture_t *tex, uint32_t w, uint32_t h)
{
	gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), tex);
	while (gs_effect_loop(e, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
}

static void stage_frame(struct ai_capture *c, gs_texture_t *tex, uint32_t cx, uint32_t cy, uint32_t pw, uint32_t ph,
			bool feed_frame)
{
	int cur = c->cur, prev = cur ^ 1;
	if (tex && feed_frame) {
		gs_texture_t *small = tex;
		if (pw != cx || ph != cy) {
			gs_texrender_reset(c->small);
			small = NULL;
			if (gs_texrender_begin(c->small, pw, ph)) {
				gs_ortho(0.0f, (float)pw, 0.0f, (float)ph, -100.0f, 100.0f);
				draw_plain(tex, pw, ph);
				gs_texrender_end(c->small);
				small = gs_texrender_get_texture(c->small);
			}
		}
		if (small) {
			if (!c->stage[cur] || c->stage_w[cur] != pw || c->stage_h[cur] != ph) {
				gs_stagesurface_destroy(c->stage[cur]);
				c->stage[cur] = gs_stagesurface_create(pw, ph, GS_RGBA);
				c->stage_w[cur] = pw;
				c->stage_h[cur] = ph;
			}
			if (c->stage[cur]) {
				gs_stage_texture(c->stage[cur], small);
				c->staged[cur] = true;
			}
		}
		c->cur = prev;
	}
}

gs_texture_t *ai_capture_render(struct ai_capture *c, uint32_t cx, uint32_t cy, uint32_t pw, uint32_t ph,
				bool feed_frame)
{
	if (!c->full || !c->small)
		return NULL;

	feed(c, c->cur ^ 1);

	if (!obs_source_process_filter_begin(c->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return NULL;
	gs_texrender_reset(c->full);
	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	bool ok = false;
	if (gs_texrender_begin(c->full, cx, cy)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		obs_source_process_filter_end(c->context, obs_get_base_effect(OBS_EFFECT_DEFAULT), cx, cy);
		gs_texrender_end(c->full);
		ok = true;
	} else {
		obs_source_process_filter_end(c->context, obs_get_base_effect(OBS_EFFECT_DEFAULT), 0, 0);
	}
	gs_texture_t *tex = ok ? gs_texrender_get_texture(c->full) : NULL;
	stage_frame(c, tex, cx, cy, pw, ph, feed_frame);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
	return tex;
}

gs_texture_t *ai_capture_render_source(struct ai_capture *c, obs_source_t *src, uint32_t cx, uint32_t cy, uint32_t pw,
				       uint32_t ph, bool feed_frame)
{
	if (!c->full || !c->small || !src)
		return NULL;

	feed(c, c->cur ^ 1);

	gs_texrender_reset(c->full);
	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	gs_texture_t *tex = NULL;
	if (gs_texrender_begin(c->full, cx, cy)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		obs_source_video_render(src);
		gs_texrender_end(c->full);
		tex = gs_texrender_get_texture(c->full);
	}
	stage_frame(c, tex, cx, cy, pw, ph, feed_frame);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
	return tex;
}
