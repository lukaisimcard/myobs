/*
 * Instant Replay (myobs) source
 *
 * Keeps the last N seconds of a source (or the Program output) in a GPU
 * ring buffer. A hotkey plays them back, in slow motion if wanted
 * (0.1x to 2x, with frame blending so slow motion stays smooth), once or
 * looped. Buffering pauses during playback so the replay stays intact.
 *
 * VRAM: frames are stored at a reduced resolution and frame rate (both
 * configurable). The properties show the estimated memory use.
 */

#include "sources-common.h"
#include <util/threading.h>
#include <util/util_uint64.h>
#include <util/dstr.h>
#include <math.h>

#define S_TYPE "replay_type"
#define S_SOURCE "source"
#define S_DURATION "duration"
#define S_FPS "capture_fps"
#define S_SCALE "scale"
#define S_SPEED "speed"
#define S_LOOP "loop"
#define S_BLEND "blend"
#define S_IDLE "idle"
#define S_PLAY_ON_SHOW "play_on_show"
#define S_KEEP_ACTIVE "keep_active"

enum { REPLAY_SOURCE = 0, REPLAY_PROGRAM = 1 };
enum { IDLE_TRANSPARENT = 0, IDLE_LAST_FRAME = 1, IDLE_LIVE = 2 };

struct replay_frame {
	gs_texrender_t *tr;
	enum gs_color_space space;
	uint64_t ts;
	uint32_t src_cx, src_cy;
	bool valid;
};

struct replay_source {
	obs_source_t *self;

	/* settings */
	int type;
	char *name;
	int duration;
	int fps;
	int scale;
	float speed;
	bool loop;
	bool blend;
	int idle;
	bool play_on_show;
	bool keep_active;

	pthread_mutex_t mutex; /* frames + play state; taken after the graphics lock */
	obs_weak_source_t *target_weak;
	obs_source_t *active_ref;
	pthread_mutex_t active_mutex;
	float resolve_timer;

	struct replay_frame *frames;
	size_t cap, count, head;
	uint64_t last_capture_ts;
	uint64_t interval_ns;

	/* playback */
	volatile bool req_play, req_stop, req_pause;
	bool playing, paused, has_played;
	size_t play_start, play_count, cursor;
	uint64_t play_base_ts, play_len;
	double play_pos; /* ns since the first replay frame */
	size_t last_shown;
	bool rendering;

	uint32_t out_cx, out_cy;

	obs_hotkey_id hk_play, hk_stop, hk_pause;
	float test_t;
};

static const char *replay_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Replay");
}

static obs_source_t *replay_target(struct replay_source *r)
{
	if (r->type != REPLAY_SOURCE)
		return NULL;
	pthread_mutex_lock(&r->mutex);
	obs_source_t *s = r->target_weak ? obs_weak_source_get_source(r->target_weak) : NULL;
	pthread_mutex_unlock(&r->mutex);
	if (s == r->self) {
		obs_source_release(s);
		s = NULL;
	}
	return s;
}

static void set_active_ref(struct replay_source *r, obs_source_t *want)
{
	pthread_mutex_lock(&r->active_mutex);
	if (r->active_ref == want) {
		pthread_mutex_unlock(&r->active_mutex);
		return;
	}
	if (r->active_ref) {
		obs_source_dec_active(r->active_ref);
		obs_source_release(r->active_ref);
		r->active_ref = NULL;
	}
	if (want) {
		obs_source_inc_active(want);
		r->active_ref = obs_source_get_ref(want);
	}
	pthread_mutex_unlock(&r->active_mutex);
}

static void replay_resolve(struct replay_source *r)
{
	obs_source_t *s = (r->type == REPLAY_SOURCE && r->name && *r->name) ? obs_get_source_by_name(r->name) : NULL;
	if (s == r->self) {
		obs_source_release(s);
		s = NULL;
	}
	obs_weak_source_t *w = s ? obs_source_get_weak_source(s) : NULL;
	pthread_mutex_lock(&r->mutex);
	obs_weak_source_t *old = r->target_weak;
	r->target_weak = w;
	pthread_mutex_unlock(&r->mutex);
	obs_weak_source_release(old);
	set_active_ref(r, r->keep_active ? s : NULL);
	obs_source_release(s);
}

static void free_frames(struct replay_source *r)
{
	for (size_t i = 0; i < r->cap; i++)
		gs_texrender_destroy(r->frames[i].tr);
	bfree(r->frames);
	r->frames = NULL;
	r->cap = r->count = r->head = 0;
	r->playing = false;
	r->has_played = false;
}

static uint64_t video_interval(void)
{
	struct obs_video_info ovi;
	if (obs_get_video_info(&ovi) && ovi.fps_num)
		return util_mul_div64(ovi.fps_den, 1000000000ULL, ovi.fps_num);
	return 16666667;
}

/* ---- capture (graphics thread, after the main view rendered) ---------- */

static void replay_capture(struct replay_source *r)
{
	if (!r->frames || r->playing)
		return;
	const uint64_t now = obs_get_video_frame_time();
	if (r->last_capture_ts && now - r->last_capture_ts + r->interval_ns / 2 < r->interval_ns)
		return;

	obs_source_t *target = NULL;
	gs_texture_t *main_tex = NULL;
	uint32_t cx, cy;
	if (r->type == REPLAY_PROGRAM) {
		main_tex = obs_get_main_texture();
		if (!main_tex)
			return;
		cx = gs_texture_get_width(main_tex);
		cy = gs_texture_get_height(main_tex);
	} else {
		target = replay_target(r);
		if (!target)
			return;
		cx = obs_source_get_width(target);
		cy = obs_source_get_height(target);
	}
	if (!cx || !cy) {
		obs_source_release(target);
		return;
	}
	uint32_t tcx = (uint32_t)((uint64_t)cx * r->scale / 100), tcy = (uint32_t)((uint64_t)cy * r->scale / 100);
	if (tcx < 1)
		tcx = 1;
	if (tcy < 1)
		tcy = 1;

	pthread_mutex_lock(&r->mutex);
	const size_t slot = r->count ? (r->head + 1) % r->cap : 0;
	struct replay_frame *f = &r->frames[slot];
	bool ok;
	f->valid = false;
	if (target) {
		r->rendering = true;
		ok = myobs_src_capture(&f->tr, target, cx, cy, tcx, tcy, &f->space);
		r->rendering = false;
	} else {
		f->space = gs_texture_get_color_format(main_tex) == GS_RGBA16F ? GS_CS_709_EXTENDED : GS_CS_SRGB;
		ok = myobs_src_capture_texture(&f->tr, main_tex, f->space, tcx, tcy);
	}
	if (ok) {
		f->ts = now;
		f->src_cx = cx;
		f->src_cy = cy;
		f->valid = true;
		r->head = slot;
		if (r->count < r->cap)
			r->count++;
		r->last_capture_ts = now;
	}
	pthread_mutex_unlock(&r->mutex);
	obs_source_release(target);
}

static void replay_main_rendered(void *param)
{
	replay_capture(param);
}

/* ---- playback --------------------------------------------------------- */

static void start_play(struct replay_source *r)
{
	if (r->count < 2)
		return;
	r->play_count = r->count;
	r->play_start = (r->head + r->cap - (r->count - 1)) % r->cap;
	r->play_base_ts = r->frames[r->play_start].ts;
	r->play_len = r->frames[r->head].ts - r->play_base_ts;
	r->play_pos = 0.0;
	r->cursor = 0;
	r->playing = true;
	r->paused = false;
	r->has_played = true;
	r->last_shown = r->play_start;
	blog(LOG_INFO, "[myobs-sources] replay '%s': playing %.1f s (%zu frames) at %.2fx",
	     obs_source_get_name(r->self), (double)r->play_len / 1e9, r->play_count, r->speed);
}

static void stop_play(struct replay_source *r)
{
	if (!r->playing)
		return;
	r->playing = false;
	r->paused = false;
	/* new frames continue after the replayed ones */
	r->last_capture_ts = 0;
}

static inline size_t play_index(struct replay_source *r, size_t i)
{
	return (r->play_start + i) % r->cap;
}

static void replay_tick(void *data, float seconds)
{
	struct replay_source *r = data;
	if (myobs_src_test_mode() && r->test_t < 4.0f && (r->test_t += seconds) >= 4.0f)
		r->req_play = true;

	if (r->type == REPLAY_SOURCE) {
		r->resolve_timer -= seconds;
		if (r->resolve_timer <= 0.0f) {
			r->resolve_timer = 1.0f;
			obs_source_t *t = replay_target(r);
			if (!t || (r->keep_active && r->active_ref != t))
				replay_resolve(r);
			obs_source_release(t);
		}
	}

	pthread_mutex_lock(&r->mutex);
	if (r->req_stop) {
		r->req_stop = false;
		stop_play(r);
	}
	if (r->req_play) {
		r->req_play = false;
		stop_play(r);
		start_play(r);
	}
	if (r->req_pause) {
		r->req_pause = false;
		if (r->playing)
			r->paused = !r->paused;
	}
	if (r->playing && !r->paused) {
		r->play_pos += (double)seconds * 1e9 * r->speed;
		if (r->play_pos > (double)r->play_len) {
			if (r->loop) {
				r->play_pos = r->play_len ? fmod(r->play_pos, (double)r->play_len) : 0.0;
				r->cursor = 0;
			} else {
				r->last_shown = play_index(r, r->play_count - 1);
				stop_play(r);
			}
		}
	}
	if (r->playing) {
		while (r->cursor + 1 < r->play_count &&
		       (double)(r->frames[play_index(r, r->cursor + 1)].ts - r->play_base_ts) <= r->play_pos)
			r->cursor++;
		r->last_shown = play_index(r, r->cursor);
	}

	/* reported size: what is shown, else the live source */
	uint32_t cx = 0, cy = 0;
	if (r->playing || (r->idle == IDLE_LAST_FRAME && r->has_played)) {
		if (r->frames && r->frames[r->last_shown].valid) {
			cx = r->frames[r->last_shown].src_cx;
			cy = r->frames[r->last_shown].src_cy;
		}
	} else if (r->count && r->frames[r->head].valid) {
		cx = r->frames[r->head].src_cx;
		cy = r->frames[r->head].src_cy;
	}
	pthread_mutex_unlock(&r->mutex);

	if (!cx || !cy) {
		if (r->type == REPLAY_PROGRAM) {
			struct obs_video_info ovi;
			if (obs_get_video_info(&ovi)) {
				cx = ovi.base_width;
				cy = ovi.base_height;
			}
		} else {
			obs_source_t *t = replay_target(r);
			if (t && !r->rendering) {
				cx = obs_source_get_width(t);
				cy = obs_source_get_height(t);
			}
			obs_source_release(t);
		}
	}
	r->out_cx = cx;
	r->out_cy = cy;
}

static void draw_scaled_mix(gs_texture_t *a, gs_texture_t *b, float t, uint32_t out_cx, uint32_t out_cy)
{
	const uint32_t cx = gs_texture_get_width(a), cy = gs_texture_get_height(a);
	gs_matrix_push();
	gs_matrix_scale3f((float)out_cx / (float)cx, (float)out_cy / (float)cy, 1.0f);
	myobs_src_draw_mix(a, b, t, cx, cy);
	gs_matrix_pop();
}

static void draw_one(struct replay_frame *f)
{
	gs_texture_t *tex = f->valid ? gs_texrender_get_texture(f->tr) : NULL;
	if (tex)
		myobs_src_draw(tex, f->space, 0, 0, gs_texture_get_width(tex), gs_texture_get_height(tex), f->src_cx,
			       f->src_cy);
}

static void replay_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct replay_source *r = data;
	if (r->rendering)
		return;

	pthread_mutex_lock(&r->mutex);
	if (r->playing && r->frames) {
		struct replay_frame *a = &r->frames[play_index(r, r->cursor)];
		struct replay_frame *b = r->cursor + 1 < r->play_count ? &r->frames[play_index(r, r->cursor + 1)] : NULL;
		float t = 0.0f;
		if (b && b->ts > a->ts)
			t = (float)((r->play_pos - (double)(a->ts - r->play_base_ts)) / (double)(b->ts - a->ts));
		gs_texture_t *ta = a->valid ? gs_texrender_get_texture(a->tr) : NULL;
		gs_texture_t *tb = b && b->valid ? gs_texrender_get_texture(b->tr) : NULL;
		if (r->blend && ta && tb && t > 0.01f && a->space == GS_CS_SRGB && b->space == GS_CS_SRGB &&
		    gs_texture_get_width(ta) == gs_texture_get_width(tb) &&
		    gs_texture_get_height(ta) == gs_texture_get_height(tb))
			draw_scaled_mix(ta, tb, t > 1.0f ? 1.0f : t, a->src_cx, a->src_cy);
		else
			draw_one(t > 0.5f && b ? b : a);
		pthread_mutex_unlock(&r->mutex);
		return;
	}
	if (r->idle == IDLE_LAST_FRAME && r->has_played && r->frames) {
		draw_one(&r->frames[r->last_shown]);
		pthread_mutex_unlock(&r->mutex);
		return;
	}
	if (r->idle == IDLE_LIVE && r->type == REPLAY_PROGRAM && r->count) {
		draw_one(&r->frames[r->head]);
		pthread_mutex_unlock(&r->mutex);
		return;
	}
	pthread_mutex_unlock(&r->mutex);

	if (r->idle == IDLE_LIVE) {
		obs_source_t *t = replay_target(r);
		if (t) {
			r->rendering = true;
			obs_source_video_render(t);
			r->rendering = false;
		}
		obs_source_release(t);
	}
}

static uint32_t replay_width(void *data)
{
	return ((struct replay_source *)data)->out_cx;
}

static uint32_t replay_height(void *data)
{
	return ((struct replay_source *)data)->out_cy;
}

static void hk_play(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		((struct replay_source *)data)->req_play = true;
}

static void hk_stop(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		((struct replay_source *)data)->req_stop = true;
}

static void hk_pause(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		((struct replay_source *)data)->req_pause = true;
}

static void replay_activate(void *data)
{
	struct replay_source *r = data;
	if (r->play_on_show)
		r->req_play = true;
}

static void replay_deactivate(void *data)
{
	struct replay_source *r = data;
	if (r->play_on_show)
		r->req_stop = true;
}

static void replay_update(void *data, obs_data_t *settings)
{
	struct replay_source *r = data;
	const int old_type = r->type, old_duration = r->duration, old_fps = r->fps, old_scale = r->scale;
	char *old_name = r->name;

	r->type = (int)obs_data_get_int(settings, S_TYPE);
	r->name = bstrdup(obs_data_get_string(settings, S_SOURCE));
	r->duration = (int)obs_data_get_int(settings, S_DURATION);
	if (r->duration < 1)
		r->duration = 1;
	if (r->duration > 120)
		r->duration = 120;
	r->fps = (int)obs_data_get_int(settings, S_FPS);
	r->scale = (int)obs_data_get_int(settings, S_SCALE);
	if (r->scale < 10 || r->scale > 100)
		r->scale = 50;
	r->speed = (float)obs_data_get_double(settings, S_SPEED);
	if (r->speed < 0.05f)
		r->speed = 0.05f;
	r->loop = obs_data_get_bool(settings, S_LOOP);
	r->blend = obs_data_get_bool(settings, S_BLEND);
	r->idle = (int)obs_data_get_int(settings, S_IDLE);
	r->play_on_show = obs_data_get_bool(settings, S_PLAY_ON_SHOW);
	r->keep_active = obs_data_get_bool(settings, S_KEEP_ACTIVE);
	r->resolve_timer = 1.0f;

	const bool reset = old_type != r->type || old_duration != r->duration || old_fps != r->fps ||
			   old_scale != r->scale || !old_name || strcmp(old_name, r->name) != 0;
	bfree(old_name);

	replay_resolve(r);

	const uint64_t vint = video_interval();
	uint64_t interval = r->fps > 0 ? 1000000000ULL / (uint64_t)r->fps : vint;
	if (interval < vint)
		interval = vint;

	if (reset) {
		obs_enter_graphics();
		pthread_mutex_lock(&r->mutex);
		free_frames(r);
		r->interval_ns = interval;
		r->cap = (size_t)((uint64_t)r->duration * 1000000000ULL / interval) + 2;
		r->frames = bzalloc(sizeof(struct replay_frame) * r->cap);
		r->last_capture_ts = 0;
		pthread_mutex_unlock(&r->mutex);
		obs_leave_graphics();
	}
}

static void *replay_create(obs_data_t *settings, obs_source_t *source)
{
	struct replay_source *r = bzalloc(sizeof(*r));
	r->self = source;
	r->type = -1;
	pthread_mutex_init(&r->mutex, NULL);
	pthread_mutex_init(&r->active_mutex, NULL);
	r->hk_play = obs_hotkey_register_source(source, "myobs_replay.play", obs_module_text("Replay.Play"), hk_play, r);
	r->hk_stop = obs_hotkey_register_source(source, "myobs_replay.stop", obs_module_text("Replay.Stop"), hk_stop, r);
	r->hk_pause =
		obs_hotkey_register_source(source, "myobs_replay.pause", obs_module_text("Replay.Pause"), hk_pause, r);
	replay_update(r, settings);
	obs_add_main_rendered_callback(replay_main_rendered, r);
	return r;
}

static void replay_destroy(void *data)
{
	struct replay_source *r = data;
	obs_remove_main_rendered_callback(replay_main_rendered, r);
	obs_hotkey_unregister(r->hk_play);
	obs_hotkey_unregister(r->hk_stop);
	obs_hotkey_unregister(r->hk_pause);
	set_active_ref(r, NULL);
	obs_enter_graphics();
	free_frames(r);
	obs_leave_graphics();
	obs_weak_source_release(r->target_weak);
	pthread_mutex_destroy(&r->mutex);
	pthread_mutex_destroy(&r->active_mutex);
	bfree(r->name);
	bfree(r);
}

static bool play_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	((struct replay_source *)data)->req_play = true;
	return false;
}

static bool stop_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	((struct replay_source *)data)->req_stop = true;
	return false;
}

static bool type_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const bool src = obs_data_get_int(settings, S_TYPE) == REPLAY_SOURCE;
	obs_property_set_visible(obs_properties_get(props, S_SOURCE), src);
	obs_property_set_visible(obs_properties_get(props, S_KEEP_ACTIVE), src);
	return true;
}

static obs_properties_t *replay_properties(void *data)
{
	struct replay_source *r = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_TYPE, obs_module_text("Replay.Type"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Clone.Type.Source"), REPLAY_SOURCE);
	obs_property_list_add_int(p, obs_module_text("Clone.Type.Program"), REPLAY_PROGRAM);
	obs_property_set_modified_callback(p, type_modified);

	p = obs_properties_add_list(props, S_SOURCE, obs_module_text("Clone.Source"), OBS_COMBO_TYPE_EDITABLE,
				    OBS_COMBO_FORMAT_STRING);
	myobs_src_fill_list(p, r ? r->self : NULL);
	obs_properties_add_bool(props, S_KEEP_ACTIVE, obs_module_text("Replay.KeepActive"));

	p = obs_properties_add_int_slider(props, S_DURATION, obs_module_text("Replay.Duration"), 1, 120, 1);
	obs_property_int_set_suffix(p, " s");
	p = obs_properties_add_list(props, S_FPS, obs_module_text("Replay.Fps"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Replay.Fps.Full"), 0);
	obs_property_list_add_int(p, "30", 30);
	obs_property_list_add_int(p, "24", 24);
	obs_property_list_add_int(p, "15", 15);
	p = obs_properties_add_list(props, S_SCALE, obs_module_text("Replay.Scale"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "100%", 100);
	obs_property_list_add_int(p, "75%", 75);
	obs_property_list_add_int(p, "50%", 50);
	obs_property_list_add_int(p, "33%", 33);
	obs_property_list_add_int(p, "25%", 25);

	p = obs_properties_add_float_slider(props, S_SPEED, obs_module_text("Replay.Speed"), 0.1, 2.0, 0.05);
	obs_property_float_set_suffix(p, "x");
	obs_properties_add_bool(props, S_LOOP, obs_module_text("Replay.Loop"));
	obs_properties_add_bool(props, S_BLEND, obs_module_text("Replay.Blend"));
	p = obs_properties_add_list(props, S_IDLE, obs_module_text("Replay.Idle"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Replay.Idle.Transparent"), IDLE_TRANSPARENT);
	obs_property_list_add_int(p, obs_module_text("Replay.Idle.LastFrame"), IDLE_LAST_FRAME);
	obs_property_list_add_int(p, obs_module_text("Replay.Idle.Live"), IDLE_LIVE);
	obs_properties_add_bool(props, S_PLAY_ON_SHOW, obs_module_text("Replay.PlayOnShow"));

	obs_properties_add_button2(props, "play", obs_module_text("Replay.Play"), play_clicked, data);
	obs_properties_add_button2(props, "stop", obs_module_text("Replay.Stop"), stop_clicked, data);

	if (r) {
		uint32_t cx = r->out_cx, cy = r->out_cy;
		const double frames = (double)r->cap;
		const double mb = (double)cx * r->scale / 100.0 * cy * r->scale / 100.0 * 4.0 * frames / (1024.0 * 1024.0);
		struct dstr s = {0};
		dstr_printf(&s, obs_module_text("Replay.Memory"), (int)(mb + 0.5), (int)frames);
		obs_properties_add_text(props, "memory_info", s.array, OBS_TEXT_INFO);
		dstr_free(&s);
	}
	return props;
}

static void replay_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_TYPE, REPLAY_SOURCE);
	obs_data_set_default_int(settings, S_DURATION, 10);
	obs_data_set_default_int(settings, S_FPS, 30);
	obs_data_set_default_int(settings, S_SCALE, 50);
	obs_data_set_default_double(settings, S_SPEED, 0.5);
	obs_data_set_default_bool(settings, S_LOOP, false);
	obs_data_set_default_bool(settings, S_BLEND, true);
	obs_data_set_default_int(settings, S_IDLE, IDLE_LAST_FRAME);
	obs_data_set_default_bool(settings, S_PLAY_ON_SHOW, true);
	obs_data_set_default_bool(settings, S_KEEP_ACTIVE, true);
}

static enum gs_color_space replay_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(data);
	return myobs_src_pick_space(GS_CS_SRGB, count, preferred);
}

struct obs_source_info myobs_replay_source = {
	.id = "myobs_replay_source",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB | OBS_SOURCE_DO_NOT_DUPLICATE,
	.icon_type = OBS_ICON_TYPE_MEDIA,
	.get_name = replay_get_name,
	.create = replay_create,
	.destroy = replay_destroy,
	.update = replay_update,
	.get_defaults = replay_defaults,
	.get_properties = replay_properties,
	.video_tick = replay_tick,
	.video_render = replay_render,
	.get_width = replay_width,
	.get_height = replay_height,
	.activate = replay_activate,
	.deactivate = replay_deactivate,
	.video_get_color_space = replay_color_space,
};
