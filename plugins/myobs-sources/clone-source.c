/*
 * Source Clone (myobs)
 *
 * Shows another source, a scene, the Program output or the Preview scene.
 * The clone is its own source, so it can have its own filters, crop, freeze
 * and delay while the original stays untouched.
 *
 * - Recursion guard: a clone that ends up inside what it clones never
 *   recurses. It shows the previous frame instead ("mirror"), or nothing.
 * - State passthrough: the original can count as shown and/or active when
 *   the clone is, so media sources play and browser sources run even when
 *   the original sits in a scene that is not live.
 * - Freeze: checkbox and hotkey hold the current frame.
 * - Delay: a GPU ring buffer shows the source N ms late (with optional
 *   reduced buffer resolution to save VRAM).
 */

#include "sources-common.h"
#include <util/threading.h>
#include <util/util_uint64.h>
#include <util/dstr.h>

#define S_TYPE "clone_type"
#define S_SOURCE "source"
#define S_AUDIO "clone_audio"
#define S_PASSTHROUGH "passthrough"
#define S_CROP_L "crop_left"
#define S_CROP_T "crop_top"
#define S_CROP_R "crop_right"
#define S_CROP_B "crop_bottom"
#define S_FROZEN "frozen"
#define S_DELAY "delay_ms"
#define S_DELAY_AUDIO "delay_audio"
#define S_BUFFER_SCALE "buffer_scale"
#define S_RECURSION "recursion"

enum clone_type {
	CLONE_SOURCE = 0,
	CLONE_PROGRAM = 1,       /* final program output (with transitions) */
	CLONE_PROGRAM_SCENE = 2, /* current program scene */
	CLONE_PREVIEW_SCENE = 3, /* studio mode preview scene (program scene otherwise) */
};

enum passthrough {
	PASS_NONE = 0,
	PASS_SHOWING = 1,
	PASS_ACTIVE = 2,
};

#define MAX_DELAY_MS 10000

struct clone_frame {
	gs_texrender_t *tr;
	enum gs_color_space space;
	uint64_t ts;
	uint32_t src_cx, src_cy; /* source size */
	uint32_t tex_cx, tex_cy; /* stored size (scaled) */
	bool valid;
};

struct clone_source {
	obs_source_t *self;

	/* settings */
	int type;
	char *name;
	bool audio;
	int passthrough;
	int crop_l, crop_t, crop_r, crop_b;
	volatile bool frozen;
	uint32_t delay_ms;
	bool delay_audio;
	int buffer_scale;
	bool mirror;

	/* target */
	pthread_mutex_t mutex;
	obs_weak_source_t *target_weak; /* resolved CLONE_SOURCE target */
	float resolve_timer;
	obs_source_t *active_child; /* strong ref while registered as active child */
	obs_source_t *showing_ref;  /* strong ref while we hold a showing ref on it */
	obs_source_t *audio_ref;    /* strong ref while our audio capture callback is attached */
	bool is_showing;
	bool mixer_state_set;

	/* rendering (graphics thread) */
	struct clone_frame *frames;
	size_t cap;
	size_t count;
	size_t head;    /* newest frame */
	size_t display; /* frame being shown */
	size_t writing; /* frame being written, SIZE_MAX if none */
	uint64_t last_capture_ts;
	bool rendering;
	bool force_buffer; /* recursion seen: use the buffer so the mirror works */
	uint32_t live_cx, live_cy;
	/* copy of the shown frame's size and space, readable from any thread */
	volatile bool disp_valid;
	uint32_t disp_cx, disp_cy;
	enum gs_color_space disp_space;

	obs_hotkey_id freeze_hotkey;
};

static const char *clone_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Clone");
}

/* ---- target resolution ------------------------------------------------ */

static obs_source_t *clone_get_target(struct clone_source *c)
{
	switch (c->type) {
	case CLONE_SOURCE: {
		pthread_mutex_lock(&c->mutex);
		obs_source_t *s = c->target_weak ? obs_weak_source_get_source(c->target_weak) : NULL;
		pthread_mutex_unlock(&c->mutex);
		if (s == c->self) {
			obs_source_release(s);
			s = NULL;
		}
		return s;
	}
	case CLONE_PROGRAM_SCENE:
		return myobs_sources_get_program_scene();
	case CLONE_PREVIEW_SCENE:
		return myobs_sources_get_preview_scene();
	default:
		return NULL;
	}
}

struct find_ctx {
	obs_source_t *needle;
	bool found;
};

static void find_in_tree(obs_source_t *parent, obs_source_t *child, void *param)
{
	UNUSED_PARAMETER(parent);
	struct find_ctx *ctx = param;
	if (child == ctx->needle)
		ctx->found = true;
}

/* true if `self` is inside `target`'s tree (cloning it would loop) */
static bool would_loop(obs_source_t *self, obs_source_t *target)
{
	if (!target)
		return false;
	if (target == self)
		return true;
	struct find_ctx ctx = {self, false};
	obs_source_enum_full_tree(target, find_in_tree, &ctx);
	return ctx.found;
}

static void clone_audio_cb(void *param, obs_source_t *source, const struct audio_data *data, bool muted);

/* Brings active child, showing ref and audio callback in line with the
 * settings and the current target. Not called from the render path. */
static void clone_apply_links(struct clone_source *c)
{
	obs_source_t *target = c->type == CLONE_SOURCE ? clone_get_target(c) : NULL;
	const bool loops = would_loop(c->self, target);

	obs_source_t *want_active = (!loops && c->passthrough == PASS_ACTIVE) ? target : NULL;
	obs_source_t *want_showing = (!loops && c->passthrough == PASS_SHOWING && c->is_showing) ? target : NULL;
	obs_source_t *want_audio = NULL;
	if (c->audio && target && (obs_source_get_output_flags(target) & OBS_SOURCE_AUDIO) &&
	    !(obs_source_get_output_flags(target) & OBS_SOURCE_COMPOSITE) && obs_source_audio_active(target))
		want_audio = target;

	pthread_mutex_lock(&c->mutex);
	obs_source_t *old_active = c->active_child != want_active ? c->active_child : NULL;
	obs_source_t *old_showing = c->showing_ref != want_showing ? c->showing_ref : NULL;
	obs_source_t *old_audio = c->audio_ref != want_audio ? c->audio_ref : NULL;
	bool add_active = c->active_child != want_active && want_active;
	bool add_showing = c->showing_ref != want_showing && want_showing;
	bool add_audio = c->audio_ref != want_audio && want_audio;
	if (old_active || add_active)
		c->active_child = NULL;
	if (old_showing || add_showing)
		c->showing_ref = NULL;
	if (old_audio || add_audio)
		c->audio_ref = NULL;
	pthread_mutex_unlock(&c->mutex);

	if (old_active) {
		obs_source_remove_active_child(c->self, old_active);
		obs_source_release(old_active);
	}
	if (old_showing) {
		obs_source_dec_showing(old_showing);
		obs_source_release(old_showing);
	}
	if (old_audio) {
		obs_source_remove_audio_capture_callback(old_audio, clone_audio_cb, c);
		obs_source_release(old_audio);
	}

	if (add_active) {
		if (obs_source_add_active_child(c->self, want_active)) {
			pthread_mutex_lock(&c->mutex);
			c->active_child = obs_source_get_ref(want_active);
			pthread_mutex_unlock(&c->mutex);
		}
	}
	if (add_showing) {
		obs_source_inc_showing(want_showing);
		pthread_mutex_lock(&c->mutex);
		c->showing_ref = obs_source_get_ref(want_showing);
		pthread_mutex_unlock(&c->mutex);
	}
	if (add_audio) {
		pthread_mutex_lock(&c->mutex);
		c->audio_ref = obs_source_get_ref(want_audio);
		pthread_mutex_unlock(&c->mutex);
		obs_source_add_audio_capture_callback(want_audio, clone_audio_cb, c);
	}

	/* only show the clone in the mixer when it really carries audio */
	const bool has_audio = want_audio != NULL;
	obs_data_t *priv = obs_source_get_private_settings(c->self);
	const bool was_hidden = obs_data_get_bool(priv, "mixer_hidden");
	if (was_hidden == has_audio || !c->mixer_state_set) {
		obs_data_set_bool(priv, "mixer_hidden", !has_audio);
		obs_source_set_audio_active(c->self, has_audio);
		c->mixer_state_set = true;
	}
	obs_data_release(priv);
	obs_source_release(target);
}

static void clone_resolve(struct clone_source *c)
{
	obs_source_t *s = (c->type == CLONE_SOURCE && c->name && *c->name) ? obs_get_source_by_name(c->name) : NULL;
	obs_weak_source_t *w = s && s != c->self ? obs_source_get_weak_source(s) : NULL;
	pthread_mutex_lock(&c->mutex);
	obs_weak_source_t *old = c->target_weak;
	c->target_weak = w;
	pthread_mutex_unlock(&c->mutex);
	obs_weak_source_release(old);
	obs_source_release(s);
}

static void clone_audio_cb(void *param, obs_source_t *source, const struct audio_data *data, bool muted)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(muted); /* the clone has its own mixer entry, so it plays even if the original is muted */
	struct clone_source *c = param;
	if (!c->audio)
		return;
	struct obs_audio_info oai;
	if (!obs_get_audio_info(&oai))
		return;
	struct obs_source_audio out = {0};
	for (size_t i = 0; i < MAX_AV_PLANES; i++)
		out.data[i] = data->data[i];
	out.frames = data->frames;
	out.speakers = oai.speakers;
	out.format = AUDIO_FORMAT_FLOAT_PLANAR;
	out.samples_per_sec = oai.samples_per_sec;
	out.timestamp = data->timestamp;
	obs_source_output_audio(c->self, &out);
}

/* ---- buffer ----------------------------------------------------------- */

static void free_frames(struct clone_source *c)
{
	for (size_t i = 0; i < c->cap; i++)
		gs_texrender_destroy(c->frames[i].tr);
	bfree(c->frames);
	c->frames = NULL;
	c->cap = c->count = c->head = c->display = 0;
	c->writing = SIZE_MAX;
	c->disp_valid = false;
}

static size_t wanted_cap(struct clone_source *c)
{
	if (!c->delay_ms)
		return 2;
	struct obs_video_info ovi;
	uint64_t interval = 16666667;
	if (obs_get_video_info(&ovi) && ovi.fps_num)
		interval = util_mul_div64(ovi.fps_den, 1000000000ULL, ovi.fps_num);
	return (size_t)((uint64_t)c->delay_ms * 1000000ULL / interval) + 3;
}

static bool clone_use_buffer(struct clone_source *c)
{
	return c->type == CLONE_PROGRAM || c->delay_ms || c->frozen || c->force_buffer || c->crop_l || c->crop_t ||
	       c->crop_r || c->crop_b;
}

static void pick_display(struct clone_source *c, uint64_t now)
{
	if (!c->count)
		return;
	if (!c->delay_ms) {
		c->display = c->head;
		return;
	}
	const uint64_t delay = (uint64_t)c->delay_ms * 1000000ULL;
	const uint64_t want = now > delay ? now - delay : 0;
	/* newest frame not newer than now - delay; the oldest if none is old enough yet */
	size_t best = (c->head + c->cap - (c->count - 1)) % c->cap;
	for (size_t n = 0; n < c->count; n++) {
		size_t i = (c->head + c->cap - n) % c->cap;
		if (c->frames[i].valid && c->frames[i].ts <= want) {
			best = i;
			break;
		}
	}
	c->display = best;
}

/* Captures one frame (target, or the main texture when target is NULL). */
static void capture_frame(struct clone_source *c, obs_source_t *target)
{
	if (!c->frames || !c->cap)
		return;
	uint32_t cx, cy;
	gs_texture_t *main_tex = NULL;
	if (target) {
		cx = obs_source_get_width(target);
		cy = obs_source_get_height(target);
	} else {
		main_tex = obs_get_main_texture();
		if (!main_tex)
			return;
		cx = gs_texture_get_width(main_tex);
		cy = gs_texture_get_height(main_tex);
	}
	if (!cx || !cy)
		return;

	uint32_t tcx = cx, tcy = cy;
	if (c->delay_ms && c->buffer_scale < 100) {
		tcx = (uint32_t)((uint64_t)cx * c->buffer_scale / 100);
		tcy = (uint32_t)((uint64_t)cy * c->buffer_scale / 100);
		if (tcx < 1)
			tcx = 1;
		if (tcy < 1)
			tcy = 1;
	}

	size_t slot = c->count ? (c->head + 1) % c->cap : 0;
	if (c->count && slot == c->display && c->count > 1)
		/* never overwrite what is on screen; drop the oldest instead of it */
		slot = (slot + 1) % c->cap;
	struct clone_frame *f = &c->frames[slot];
	c->writing = slot;
	bool ok;
	if (target) {
		c->rendering = true;
		ok = myobs_src_capture(&f->tr, target, cx, cy, tcx, tcy, &f->space);
		c->rendering = false;
	} else {
		const enum gs_color_space space = gs_texture_get_color_format(main_tex) == GS_RGBA16F
							  ? GS_CS_709_EXTENDED
							  : GS_CS_SRGB;
		ok = myobs_src_capture_texture(&f->tr, main_tex, space, tcx, tcy);
		f->space = space;
	}
	c->writing = SIZE_MAX;
	if (!ok)
		return;
	f->ts = obs_get_video_frame_time();
	f->src_cx = cx;
	f->src_cy = cy;
	f->tex_cx = tcx;
	f->tex_cy = tcy;
	f->valid = true;
	c->head = slot;
	if (c->count < c->cap)
		c->count++;
}

static void clone_maybe_capture(struct clone_source *c, obs_source_t *target)
{
	const uint64_t now = obs_get_video_frame_time();
	if (c->last_capture_ts == now || c->rendering)
		return;
	if (c->frozen && c->count)
		return;
	c->last_capture_ts = now;
	capture_frame(c, target);
	pick_display(c, now);
	if (c->count && c->frames[c->display].valid) {
		c->disp_cx = c->frames[c->display].src_cx;
		c->disp_cy = c->frames[c->display].src_cy;
		c->disp_space = c->frames[c->display].space;
		c->disp_valid = true;
	}
}

/* main view finished: capture the Program output, or keep a delay buffer fed while hidden */
static void clone_main_rendered(void *param)
{
	struct clone_source *c = param;
	if (c->type == CLONE_PROGRAM) {
		clone_maybe_capture(c, NULL);
		return;
	}
	if (!c->delay_ms)
		return;
	obs_source_t *target = clone_get_target(c);
	if (target && !would_loop(c->self, target))
		clone_maybe_capture(c, target);
	obs_source_release(target);
}

static void draw_frame(struct clone_source *c, size_t idx)
{
	struct clone_frame *f = &c->frames[idx];
	if (!f->valid || idx == c->writing)
		return;
	gs_texture_t *tex = gs_texrender_get_texture(f->tr);
	if (!tex)
		return;
	const double sx = (double)f->tex_cx / f->src_cx, sy = (double)f->tex_cy / f->src_cy;
	int out_cx = (int)f->src_cx - c->crop_l - c->crop_r;
	int out_cy = (int)f->src_cy - c->crop_t - c->crop_b;
	if (out_cx <= 0 || out_cy <= 0)
		return;
	uint32_t x = (uint32_t)(c->crop_l * sx + 0.5), y = (uint32_t)(c->crop_t * sy + 0.5);
	uint32_t w = (uint32_t)(out_cx * sx + 0.5), h = (uint32_t)(out_cy * sy + 0.5);
	if (w < 1)
		w = 1;
	if (h < 1)
		h = 1;
	if (x + w > f->tex_cx || y + h > f->tex_cy)
		return;
	myobs_src_draw(tex, f->space, x, y, w, h, (uint32_t)out_cx, (uint32_t)out_cy);
}

static void clone_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct clone_source *c = data;

	if (c->rendering) {
		/* we are inside our own output: never recurse */
		if (!c->force_buffer && c->type != CLONE_PROGRAM) {
			c->force_buffer = true;
			blog(LOG_INFO, "[myobs-sources] clone '%s' is inside what it clones, recursion stopped",
			     obs_source_get_name(c->self));
		}
		if (c->mirror && c->count)
			draw_frame(c, c->display);
		return;
	}

	if (!clone_use_buffer(c)) {
		obs_source_t *target = clone_get_target(c);
		if (target) {
			c->rendering = true;
			obs_source_video_render(target);
			c->rendering = false;
		}
		obs_source_release(target);
		return;
	}

	if (c->type != CLONE_PROGRAM) {
		obs_source_t *target = clone_get_target(c);
		if (target)
			clone_maybe_capture(c, target);
		obs_source_release(target);
	}
	if (c->count)
		draw_frame(c, c->display);
}

static void clone_tick(void *data, float seconds)
{
	struct clone_source *c = data;

	if (c->type == CLONE_SOURCE) {
		c->resolve_timer -= seconds;
		if (c->resolve_timer <= 0.0f) {
			c->resolve_timer = 1.0f;
			obs_source_t *t = clone_get_target(c);
			bool missing = !t;
			bool relink = false;
			pthread_mutex_lock(&c->mutex);
			/* target came back (or was replaced) since the links were made */
			if (t && c->passthrough == PASS_ACTIVE && c->active_child != t)
				relink = true;
			if (t && c->audio && c->audio_ref != t && (obs_source_get_output_flags(t) & OBS_SOURCE_AUDIO))
				relink = true;
			pthread_mutex_unlock(&c->mutex);
			obs_source_release(t);
			if (missing) {
				clone_resolve(c);
				t = clone_get_target(c);
				relink = !!t;
				obs_source_release(t);
			}
			if (relink)
				clone_apply_links(c);
		}
	}

	uint32_t cx = 0, cy = 0;
	if (c->type == CLONE_PROGRAM) {
		struct obs_video_info ovi;
		if (obs_get_video_info(&ovi)) {
			cx = ovi.base_width;
			cy = ovi.base_height;
		}
	} else {
		obs_source_t *t = clone_get_target(c);
		if (t && !c->rendering) {
			cx = obs_source_get_width(t);
			cy = obs_source_get_height(t);
		}
		obs_source_release(t);
	}
	c->live_cx = cx;
	c->live_cy = cy;
}

static uint32_t clone_size(struct clone_source *c, bool width)
{
	uint32_t base;
	if (clone_use_buffer(c) && c->disp_valid)
		base = width ? c->disp_cx : c->disp_cy;
	else
		base = width ? c->live_cx : c->live_cy;
	int crop = width ? c->crop_l + c->crop_r : c->crop_t + c->crop_b;
	return (int)base > crop ? base - (uint32_t)crop : 0;
}

static uint32_t clone_width(void *data)
{
	return clone_size(data, true);
}

static uint32_t clone_height(void *data)
{
	return clone_size(data, false);
}

static enum gs_color_space clone_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	struct clone_source *c = data;
	enum gs_color_space have = GS_CS_SRGB;
	if (clone_use_buffer(c) && c->disp_valid) {
		have = c->disp_space;
	} else if (!c->rendering) {
		obs_source_t *t = clone_get_target(c);
		if (t) {
			c->rendering = true;
			have = obs_source_get_color_space(t, count, preferred);
			c->rendering = false;
		}
		obs_source_release(t);
	}
	return myobs_src_pick_space(have, count, preferred);
}

static void clone_enum_active(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct clone_source *c = data;
	pthread_mutex_lock(&c->mutex);
	obs_source_t *child = c->active_child ? obs_source_get_ref(c->active_child) : NULL;
	pthread_mutex_unlock(&c->mutex);
	if (child) {
		cb(c->self, child, param);
		obs_source_release(child);
	}
}

static void clone_show(void *data)
{
	struct clone_source *c = data;
	c->is_showing = true;
	if (c->passthrough == PASS_SHOWING)
		clone_apply_links(c);
}

static void clone_hide(void *data)
{
	struct clone_source *c = data;
	c->is_showing = false;
	if (c->showing_ref)
		clone_apply_links(c);
}

static void set_frozen(struct clone_source *c, bool frozen)
{
	c->frozen = frozen;
	obs_data_t *s = obs_source_get_settings(c->self);
	obs_data_set_bool(s, S_FROZEN, frozen);
	obs_data_release(s);
}

static void clone_freeze_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		set_frozen(data, !((struct clone_source *)data)->frozen);
}

static void clone_update(void *data, obs_data_t *settings)
{
	struct clone_source *c = data;
	const int old_type = c->type;
	const uint32_t old_delay = c->delay_ms;
	const int old_scale = c->buffer_scale;

	c->type = (int)obs_data_get_int(settings, S_TYPE);
	bfree(c->name);
	c->name = bstrdup(obs_data_get_string(settings, S_SOURCE));
	c->audio = obs_data_get_bool(settings, S_AUDIO);
	c->passthrough = (int)obs_data_get_int(settings, S_PASSTHROUGH);
	c->crop_l = (int)obs_data_get_int(settings, S_CROP_L);
	c->crop_t = (int)obs_data_get_int(settings, S_CROP_T);
	c->crop_r = (int)obs_data_get_int(settings, S_CROP_R);
	c->crop_b = (int)obs_data_get_int(settings, S_CROP_B);
	c->frozen = obs_data_get_bool(settings, S_FROZEN);
	int64_t d = obs_data_get_int(settings, S_DELAY);
	c->delay_ms = (uint32_t)(d < 0 ? 0 : d > MAX_DELAY_MS ? MAX_DELAY_MS : d);
	c->delay_audio = obs_data_get_bool(settings, S_DELAY_AUDIO);
	c->buffer_scale = (int)obs_data_get_int(settings, S_BUFFER_SCALE);
	if (c->buffer_scale < 10 || c->buffer_scale > 100)
		c->buffer_scale = 100;
	c->mirror = obs_data_get_int(settings, S_RECURSION) == 0;
	c->force_buffer = false;
	c->resolve_timer = 1.0f;

	clone_resolve(c);
	clone_apply_links(c);

	if (c->delay_audio)
		obs_source_set_sync_offset(c->self, (int64_t)c->delay_ms * 1000000);

	/* main view hook: Program capture and feeding a delay buffer while hidden */
	const bool want_cb = c->type == CLONE_PROGRAM || c->delay_ms;
	const bool had_cb = old_type == CLONE_PROGRAM || old_delay;
	if (want_cb && !had_cb)
		obs_add_main_rendered_callback(clone_main_rendered, c);
	else if (!want_cb && had_cb)
		obs_remove_main_rendered_callback(clone_main_rendered, c);

	obs_enter_graphics();
	const size_t cap = wanted_cap(c);
	if (cap != c->cap || old_type != c->type || old_delay != c->delay_ms || old_scale != c->buffer_scale) {
		free_frames(c);
		c->frames = bzalloc(sizeof(struct clone_frame) * cap);
		c->cap = cap;
		c->last_capture_ts = 0;
	}
	obs_leave_graphics();
}

static void *clone_create(obs_data_t *settings, obs_source_t *source)
{
	struct clone_source *c = bzalloc(sizeof(*c));
	c->self = source;
	c->writing = SIZE_MAX;
	c->type = -1; /* so update sees a change */
	pthread_mutex_init(&c->mutex, NULL);
	c->freeze_hotkey = obs_hotkey_register_source(source, "myobs_clone.freeze", obs_module_text("Clone.FreezeHotkey"),
						      clone_freeze_hotkey, c);
	clone_update(c, settings);
	return c;
}

static void clone_destroy(void *data)
{
	struct clone_source *c = data;
	obs_hotkey_unregister(c->freeze_hotkey);
	if (c->type == CLONE_PROGRAM || c->delay_ms)
		obs_remove_main_rendered_callback(clone_main_rendered, c);

	c->audio = false;
	c->passthrough = PASS_NONE;
	c->type = CLONE_PROGRAM; /* resolves no target: drops every link */
	clone_apply_links(c);

	obs_enter_graphics();
	free_frames(c);
	obs_leave_graphics();
	obs_weak_source_release(c->target_weak);
	pthread_mutex_destroy(&c->mutex);
	bfree(c->name);
	bfree(c);
}

static bool type_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const int type = (int)obs_data_get_int(settings, S_TYPE);
	const bool src = type == CLONE_SOURCE;
	obs_property_set_visible(obs_properties_get(props, S_SOURCE), src);
	obs_property_set_visible(obs_properties_get(props, S_AUDIO), src);
	obs_property_set_visible(obs_properties_get(props, S_PASSTHROUGH), src);
	return true;
}

static bool delay_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const bool on = obs_data_get_int(settings, S_DELAY) > 0;
	obs_property_set_visible(obs_properties_get(props, S_BUFFER_SCALE), on);
	obs_property_set_visible(obs_properties_get(props, S_DELAY_AUDIO), on);
	return true;
}

static bool freeze_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct clone_source *c = data;
	set_frozen(c, !c->frozen);
	return true; /* refresh: the checkbox follows */
}

static obs_properties_t *clone_properties(void *data)
{
	struct clone_source *c = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_TYPE, obs_module_text("Clone.Type"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Clone.Type.Source"), CLONE_SOURCE);
	obs_property_list_add_int(p, obs_module_text("Clone.Type.Program"), CLONE_PROGRAM);
	obs_property_list_add_int(p, obs_module_text("Clone.Type.ProgramScene"), CLONE_PROGRAM_SCENE);
	obs_property_list_add_int(p, obs_module_text("Clone.Type.Preview"), CLONE_PREVIEW_SCENE);
	obs_property_set_modified_callback(p, type_modified);

	p = obs_properties_add_list(props, S_SOURCE, obs_module_text("Clone.Source"), OBS_COMBO_TYPE_EDITABLE,
				    OBS_COMBO_FORMAT_STRING);
	myobs_src_fill_list(p, c ? c->self : NULL);

	obs_properties_add_bool(props, S_AUDIO, obs_module_text("Clone.Audio"));

	p = obs_properties_add_list(props, S_PASSTHROUGH, obs_module_text("Clone.Passthrough"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Clone.Passthrough.None"), PASS_NONE);
	obs_property_list_add_int(p, obs_module_text("Clone.Passthrough.Showing"), PASS_SHOWING);
	obs_property_list_add_int(p, obs_module_text("Clone.Passthrough.Active"), PASS_ACTIVE);
	obs_property_set_long_description(p, obs_module_text("Clone.Passthrough.Tip"));

	obs_properties_t *crop = obs_properties_create();
	obs_properties_add_int(crop, S_CROP_L, obs_module_text("Clone.CropLeft"), 0, 16384, 1);
	obs_properties_add_int(crop, S_CROP_T, obs_module_text("Clone.CropTop"), 0, 16384, 1);
	obs_properties_add_int(crop, S_CROP_R, obs_module_text("Clone.CropRight"), 0, 16384, 1);
	obs_properties_add_int(crop, S_CROP_B, obs_module_text("Clone.CropBottom"), 0, 16384, 1);
	obs_properties_add_group(props, "crop_group", obs_module_text("Clone.Crop"), OBS_GROUP_NORMAL, crop);

	obs_properties_add_bool(props, S_FROZEN, obs_module_text("Clone.Frozen"));
	obs_properties_add_button2(props, "freeze_toggle", obs_module_text("Clone.FreezeToggle"), freeze_clicked, data);

	p = obs_properties_add_int_slider(props, S_DELAY, obs_module_text("Clone.Delay"), 0, MAX_DELAY_MS, 10);
	obs_property_int_set_suffix(p, " ms");
	obs_property_set_long_description(p, obs_module_text("Clone.Delay.Tip"));
	obs_property_set_modified_callback(p, delay_modified);
	p = obs_properties_add_list(props, S_BUFFER_SCALE, obs_module_text("Clone.BufferScale"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "100%", 100);
	obs_property_list_add_int(p, "75%", 75);
	obs_property_list_add_int(p, "50%", 50);
	obs_property_list_add_int(p, "25%", 25);
	obs_properties_add_bool(props, S_DELAY_AUDIO, obs_module_text("Clone.DelayAudio"));

	p = obs_properties_add_list(props, S_RECURSION, obs_module_text("Clone.Recursion"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Clone.Recursion.Mirror"), 0);
	obs_property_list_add_int(p, obs_module_text("Clone.Recursion.Nothing"), 1);
	obs_property_set_long_description(p, obs_module_text("Clone.Recursion.Tip"));
	return props;
}

static void clone_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_TYPE, CLONE_SOURCE);
	obs_data_set_default_bool(settings, S_AUDIO, true);
	obs_data_set_default_int(settings, S_PASSTHROUGH, PASS_ACTIVE);
	obs_data_set_default_int(settings, S_DELAY, 0);
	obs_data_set_default_int(settings, S_BUFFER_SCALE, 100);
	obs_data_set_default_int(settings, S_RECURSION, 0);
}

struct obs_source_info myobs_clone_source = {
	.id = "myobs_clone_source",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_AUDIO | OBS_SOURCE_SRGB |
			OBS_SOURCE_DO_NOT_DUPLICATE,
	.icon_type = OBS_ICON_TYPE_CUSTOM,
	.get_name = clone_get_name,
	.create = clone_create,
	.destroy = clone_destroy,
	.update = clone_update,
	.get_defaults = clone_defaults,
	.get_properties = clone_properties,
	.video_tick = clone_tick,
	.video_render = clone_render,
	.get_width = clone_width,
	.get_height = clone_height,
	.video_get_color_space = clone_color_space,
	.enum_active_sources = clone_enum_active,
	.show = clone_show,
	.hide = clone_hide,
};
