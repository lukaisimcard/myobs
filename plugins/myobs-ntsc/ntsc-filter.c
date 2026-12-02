/*
 * NTSC / VHS (ntsc-rs) (myobs): live video filter running the real ntsc-rs effect core.
 *
 * Pipeline (render thread never waits on the CPU effect):
 *   frame N:   source -> texrender at the processing size -> gs_stage_texture(stage[cur])
 *   frame N+1: map stage[cur] (the GPU had a frame to finish the copy) -> copy to the worker's input buffer
 *              if the worker is idle, otherwise drop this frame
 *   worker:    ntsc_process_rgba (ntsc-rs on its rayon pool) -> swaps into the "ready" buffer
 *   render:    newest ready buffer -> gs_texture_set_image -> drawn stretched to the source size
 *
 * Every ntsc-rs setting is exposed as an OBS property generated from the ntsc-rs setting descriptors, so the
 * OBS setting names are the ntsc-rs preset JSON keys and presets made in the ntsc-rs app load 1:1.
 */
#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "ntsc-ffi.h"

#define S_PROC_HEIGHT "myobs_proc_height"
#define S_BUILTIN "myobs_builtin_preset"
#define S_IMPORT_PATH "myobs_import_path"
#define S_EXPORT_PATH "myobs_export_path"
#define S_LOG_TIMING "myobs_log_timing"

#define LOG_INTERVAL_NS 10000000000ULL

/* ------------------------------------------------------------------------- */
/* descriptor cache */

static struct ntsc_desc *g_descs;
static uint32_t g_ndescs;

void myobs_ntsc_init_descs(void)
{
	g_ndescs = ntsc_desc_count();
	g_descs = bzalloc(sizeof(*g_descs) * (g_ndescs ? g_ndescs : 1));
	for (uint32_t i = 0; i < g_ndescs; i++)
		ntsc_desc_get(i, &g_descs[i]);
}

void myobs_ntsc_free_descs(void)
{
	bfree(g_descs);
	g_descs = NULL;
	g_ndescs = 0;
}

/* OBS value <-> ntsc-rs value. Percentages are shown as 0-100 in OBS. */
static double obs_to_ntsc(obs_data_t *data, const struct ntsc_desc *d)
{
	switch (d->kind) {
	case NTSC_KIND_ENUM:
	case NTSC_KIND_INT:
		return (double)obs_data_get_int(data, d->name);
	case NTSC_KIND_PERCENT:
		return obs_data_get_double(data, d->name) / 100.0;
	case NTSC_KIND_FLOAT:
		return obs_data_get_double(data, d->name);
	default:
		return obs_data_get_bool(data, d->name) ? 1.0 : 0.0;
	}
}

static void ntsc_to_obs(obs_data_t *data, const struct ntsc_desc *d, double v, bool as_default)
{
	switch (d->kind) {
	case NTSC_KIND_ENUM:
	case NTSC_KIND_INT:
		if (as_default)
			obs_data_set_default_int(data, d->name, (long long)llround(v));
		else
			obs_data_set_int(data, d->name, (long long)llround(v));
		break;
	case NTSC_KIND_PERCENT:
		if (as_default)
			obs_data_set_default_double(data, d->name, v * 100.0);
		else
			obs_data_set_double(data, d->name, v * 100.0);
		break;
	case NTSC_KIND_FLOAT:
		/* through float so the OBS value matches the f32 ntsc-rs value exactly */
		if (as_default)
			obs_data_set_default_double(data, d->name, (double)(float)v);
		else
			obs_data_set_double(data, d->name, (double)(float)v);
		break;
	default:
		if (as_default)
			obs_data_set_default_bool(data, d->name, v != 0.0);
		else
			obs_data_set_bool(data, d->name, v != 0.0);
		break;
	}
}

static ntsc_settings *settings_from_obs(obs_data_t *data)
{
	ntsc_settings *s = ntsc_settings_new();
	for (uint32_t i = 0; i < g_ndescs; i++)
		ntsc_settings_set(s, i, obs_to_ntsc(data, &g_descs[i]));
	return s;
}

static void settings_to_obs(obs_data_t *data, const ntsc_settings *s, bool as_default)
{
	for (uint32_t i = 0; i < g_ndescs; i++)
		ntsc_to_obs(data, &g_descs[i], ntsc_settings_get(s, i), as_default);
}

/* ------------------------------------------------------------------------- */
/* built-in presets: overrides on top of the ntsc-rs defaults, in ntsc-rs preset units */

struct builtin_preset {
	const char *name_key;
	const char *json;
};

static const struct builtin_preset builtin_presets[] = {
	{"NTSC.Preset.Default", "{}"},
	{"NTSC.Preset.Broadcast",
	 "{\"vhs_settings\":false,\"head_switching\":false,\"tracking_noise\":false,"
	 "\"composite_noise_intensity\":0.015,\"snow_intensity\":0.00005,\"chroma_noise_intensity\":0.03,"
	 "\"luma_smear\":0.2,\"chroma_demodulation\":4}"},
	{"NTSC.Preset.VhsSp",
	 "{\"vhs_settings\":true,\"vhs_tape_speed\":1,\"tracking_noise\":false,\"head_switching\":true,"
	 "\"head_switching_height\":6,\"snow_intensity\":0.0001,\"vhs_chroma_loss\":0.00001,"
	 "\"vhs_edge_wave\":0.3,\"chroma_noise_intensity\":0.06}"},
	{"NTSC.Preset.VhsEp",
	 "{\"vhs_settings\":true,\"vhs_tape_speed\":3,\"vhs_chroma_loss\":0.0004,\"tracking_noise\":true,"
	 "\"tracking_noise_height\":16,\"tracking_noise_wave_intensity\":25,\"tracking_noise_snow_intensity\":0.08,"
	 "\"snow_intensity\":0.004,\"composite_noise_intensity\":0.09,\"chroma_noise_intensity\":0.25,"
	 "\"vhs_edge_wave\":1.2,\"chroma_phase_noise_intensity\":0.008,\"chroma_delay_horizontal\":1.5,"
	 "\"luma_smear\":0.6}"},
	{"NTSC.Preset.Camcorder",
	 "{\"vhs_settings\":true,\"vhs_tape_speed\":2,\"luma_smear\":0.8,\"vhs_sharpen_enabled\":true,"
	 "\"vhs_sharpen\":0.6,\"vhs_chroma_vert_blend\":true,\"head_switching\":true,\"head_switching_height\":10,"
	 "\"head_switching_horizontal_shift\":40,\"tracking_noise\":false,\"chroma_delay_horizontal\":2,"
	 "\"chroma_delay_vertical\":1,\"ringing_scale\":2}"},
	{"NTSC.Preset.Dying",
	 "{\"vhs_settings\":true,\"vhs_tape_speed\":3,\"vhs_chroma_loss\":0.003,\"tracking_noise\":true,"
	 "\"tracking_noise_height\":48,\"tracking_noise_wave_intensity\":45,\"tracking_noise_snow_intensity\":0.3,"
	 "\"tracking_noise_noise_intensity\":0.5,\"snow_intensity\":0.3,\"composite_noise_intensity\":0.2,"
	 "\"chroma_noise_intensity\":0.6,\"vhs_edge_wave\":3,\"vhs_edge_wave_speed\":8,"
	 "\"chroma_phase_noise_intensity\":0.03,\"chroma_phase_error\":0.1,\"head_switching_height\":14,"
	 "\"head_switching_horizontal_shift\":120,\"luma_smear\":0.9}"},
};
#define NUM_BUILTIN (sizeof(builtin_presets) / sizeof(builtin_presets[0]))

/* ------------------------------------------------------------------------- */

struct ntsc_filter {
	obs_source_t *context;

	/* graphics (render thread only) */
	gs_texrender_t *texrender;
	gs_stagesurf_t *stage[2];
	bool staged[2];
	uint32_t staged_w[2], staged_h[2];
	uint64_t staged_frame[2];
	int stage_cur;
	gs_texture_t *out_tex;
	uint32_t out_w, out_h;

	volatile long proc_height;
	volatile bool log_timing;
	uint64_t frame_counter; /* video ticks, drives temporal noise */
	uint64_t last_render_ts;

	/* worker */
	pthread_t thread;
	bool thread_ok;
	os_event_t *job_event;
	volatile bool stop;
	pthread_mutex_t mutex;
	bool busy; /* worker owns in_buf while busy */
	uint8_t *in_buf;
	size_t in_cap;
	uint32_t in_w, in_h, in_stride;
	uint64_t in_frame;
	uint8_t *back_buf, *ready_buf;
	size_t back_cap, ready_cap;
	uint32_t ready_w, ready_h;
	bool ready;
	ntsc_settings *pending_settings;
	ntsc_settings *work_settings; /* worker only */
	ntsc_processor *proc;

	/* stats (worker, under mutex) */
	uint64_t stat_ns, stat_max_ns, stat_count, stat_dropped, stat_last_log;
	uint32_t stat_w, stat_h;

	char *status; /* last preset import/export message */
};

static const char *ntsc_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("NTSC.Name");
}

static void ensure_buf(uint8_t **buf, size_t *cap, size_t need)
{
	if (*cap < need) {
		bfree(*buf);
		*buf = bmalloc(need);
		*cap = need;
	}
}

static void *worker_main(void *data)
{
	struct ntsc_filter *f = data;
	os_set_thread_name("myobs-ntsc worker");

	while (os_event_wait(f->job_event) == 0) {
		if (f->stop)
			break;

		pthread_mutex_lock(&f->mutex);
		if (f->pending_settings) {
			ntsc_settings_free(f->work_settings);
			f->work_settings = f->pending_settings;
			f->pending_settings = NULL;
		}
		uint32_t w = f->in_w, h = f->in_h, stride = f->in_stride;
		uint64_t frame = f->in_frame;
		pthread_mutex_unlock(&f->mutex);

		bool ok = false;
		uint64_t dt = 0;
		if (f->work_settings && w >= 2 && h >= 2) {
			ensure_buf(&f->back_buf, &f->back_cap, (size_t)w * h * 4);
			uint64_t t0 = os_gettime_ns();
			ok = ntsc_process_rgba(f->proc, f->work_settings, f->in_buf, stride, f->back_buf, w * 4, w, h,
					       frame);
			dt = os_gettime_ns() - t0;
		}

		pthread_mutex_lock(&f->mutex);
		if (ok) {
			uint8_t *tb = f->ready_buf;
			size_t tc = f->ready_cap;
			f->ready_buf = f->back_buf;
			f->ready_cap = f->back_cap;
			f->back_buf = tb;
			f->back_cap = tc;
			f->ready_w = w;
			f->ready_h = h;
			f->ready = true;

			f->stat_ns += dt;
			f->stat_count++;
			if (dt > f->stat_max_ns)
				f->stat_max_ns = dt;
			f->stat_w = w;
			f->stat_h = h;
		}
		f->busy = false;

		uint64_t now = os_gettime_ns();
		if (!f->stat_last_log)
			f->stat_last_log = now;
		if (now - f->stat_last_log >= LOG_INTERVAL_NS) {
			if (f->log_timing && f->stat_count)
				blog(LOG_INFO,
				     "[myobs-ntsc] '%s': %ux%u, %.2f ms/frame avg, %.2f ms max, %llu frames processed, %llu dropped (%.1fs)",
				     obs_source_get_name(f->context), f->stat_w, f->stat_h,
				     (double)f->stat_ns / (double)f->stat_count / 1e6, (double)f->stat_max_ns / 1e6,
				     (unsigned long long)f->stat_count, (unsigned long long)f->stat_dropped,
				     (double)(now - f->stat_last_log) / 1e9);
			f->stat_ns = f->stat_max_ns = f->stat_count = f->stat_dropped = 0;
			f->stat_last_log = now;
		}
		pthread_mutex_unlock(&f->mutex);
	}
	return NULL;
}

static void ntsc_update(void *data, obs_data_t *settings)
{
	struct ntsc_filter *f = data;
	ntsc_settings *s = settings_from_obs(settings);

	pthread_mutex_lock(&f->mutex);
	ntsc_settings_free(f->pending_settings);
	f->pending_settings = s;
	pthread_mutex_unlock(&f->mutex);

	os_atomic_set_long(&f->proc_height, (long)obs_data_get_int(settings, S_PROC_HEIGHT));
	f->log_timing = obs_data_get_bool(settings, S_LOG_TIMING);
}

static void ntsc_destroy(void *data)
{
	struct ntsc_filter *f = data;

	if (f->thread_ok) {
		f->stop = true;
		os_event_signal(f->job_event);
		pthread_join(f->thread, NULL);
	}
	if (f->job_event)
		os_event_destroy(f->job_event);
	pthread_mutex_destroy(&f->mutex);

	obs_enter_graphics();
	gs_texrender_destroy(f->texrender);
	gs_stagesurface_destroy(f->stage[0]);
	gs_stagesurface_destroy(f->stage[1]);
	gs_texture_destroy(f->out_tex);
	obs_leave_graphics();

	ntsc_settings_free(f->pending_settings);
	ntsc_settings_free(f->work_settings);
	ntsc_processor_free(f->proc);
	bfree(f->in_buf);
	bfree(f->back_buf);
	bfree(f->ready_buf);
	bfree(f->status);
	bfree(f);
}

static void *ntsc_create(obs_data_t *settings, obs_source_t *source)
{
	struct ntsc_filter *f = bzalloc(sizeof(*f));
	f->context = source;
	pthread_mutex_init_value(&f->mutex);
	if (pthread_mutex_init(&f->mutex, NULL) != 0 || os_event_init(&f->job_event, OS_EVENT_TYPE_AUTO) != 0) {
		bfree(f);
		return NULL;
	}
	f->proc = ntsc_processor_new();

	obs_enter_graphics();
	f->texrender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	ntsc_update(f, settings);

	f->thread_ok = pthread_create(&f->thread, NULL, worker_main, f) == 0;
	if (!f->thread_ok)
		blog(LOG_ERROR, "[myobs-ntsc] could not start the worker thread");
	return f;
}

static void run_test_hooks(struct ntsc_filter *f);

static void ntsc_tick(void *data, float seconds)
{
	struct ntsc_filter *f = data;
	UNUSED_PARAMETER(seconds);
	if (++f->frame_counter == 30)
		run_test_hooks(f);
}

static void proc_size(struct ntsc_filter *f, uint32_t cx, uint32_t cy, uint32_t *pw, uint32_t *ph)
{
	long want = os_atomic_load_long(&f->proc_height);
	if (want <= 0 || (uint32_t)want >= cy) {
		*pw = cx;
		*ph = cy;
		return;
	}
	uint32_t h = (uint32_t)want;
	uint32_t w = (uint32_t)((double)cx * (double)h / (double)cy + 0.5);
	w = (w + 1) & ~1u;
	*pw = w < 2 ? 2 : w;
	*ph = h;
}

/* hand the frame staged last time to the worker (or drop it if the worker is still busy) */
static void feed_worker(struct ntsc_filter *f, int idx)
{
	if (!f->staged[idx])
		return;
	f->staged[idx] = false;

	pthread_mutex_lock(&f->mutex);
	bool busy = f->busy;
	if (busy)
		f->stat_dropped++;
	pthread_mutex_unlock(&f->mutex);
	if (busy || !f->thread_ok)
		return;

	uint8_t *data;
	uint32_t linesize;
	if (!gs_stagesurface_map(f->stage[idx], &data, &linesize))
		return;
	uint32_t w = f->staged_w[idx], h = f->staged_h[idx];
	size_t row = (size_t)w * 4;
	ensure_buf(&f->in_buf, &f->in_cap, row * h);
	if (linesize == row) {
		memcpy(f->in_buf, data, row * h);
	} else {
		for (uint32_t y = 0; y < h; y++)
			memcpy(f->in_buf + row * y, data + (size_t)linesize * y, row);
	}
	gs_stagesurface_unmap(f->stage[idx]);

	pthread_mutex_lock(&f->mutex);
	f->in_w = w;
	f->in_h = h;
	f->in_stride = (uint32_t)row;
	f->in_frame = f->staged_frame[idx];
	f->busy = true;
	pthread_mutex_unlock(&f->mutex);
	os_event_signal(f->job_event);
}

static void upload_ready(struct ntsc_filter *f)
{
	pthread_mutex_lock(&f->mutex);
	if (f->ready) {
		if (!f->out_tex || f->out_w != f->ready_w || f->out_h != f->ready_h) {
			gs_texture_destroy(f->out_tex);
			f->out_tex = gs_texture_create(f->ready_w, f->ready_h, GS_RGBA, 1, NULL, GS_DYNAMIC);
			f->out_w = f->ready_w;
			f->out_h = f->ready_h;
		}
		if (f->out_tex)
			gs_texture_set_image(f->out_tex, f->ready_buf, f->ready_w * 4, false);
		f->ready = false;
	}
	pthread_mutex_unlock(&f->mutex);
}

static void draw_tex(gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *img = gs_effect_get_param_by_name(e, "image");
	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_effect_set_texture(img, tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(e, "Draw"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
}

static void ntsc_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct ntsc_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, OBS_COUNTOF(spaces), spaces);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy || space == GS_CS_709_EXTENDED || !f->texrender) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	uint32_t pw, ph;
	proc_size(f, cx, cy, &pw, &ph);

	/* rendered again in the same frame (preview + projector, a scene used twice):
	 * draw what we have instead of staging and feeding the worker again */
	const uint64_t ts = obs_get_video_frame_time();
	if (ts == f->last_render_ts) {
		gs_texture_t *again = f->out_tex ? f->out_tex : gs_texrender_get_texture(f->texrender);
		if (again) {
			draw_tex(again, cx, cy);
			return;
		}
	}
	f->last_render_ts = ts;

	/* 1. newest processed frame -> output texture */
	upload_ready(f);

	/* 2. frame staged last render -> worker */
	int cur = f->stage_cur, prev = cur ^ 1;
	feed_worker(f, prev);

	/* 3. render the source at the processing size and stage it */
	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;
	gs_texrender_reset(f->texrender);
	bool rendered = false;
	if (gs_texrender_begin(f->texrender, pw, ph)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		obs_source_process_filter_end(f->context, obs_get_base_effect(OBS_EFFECT_DEFAULT), cx, cy);
		gs_blend_state_pop();
		gs_texrender_end(f->texrender);
		rendered = true;
	} else {
		obs_source_process_filter_end(f->context, obs_get_base_effect(OBS_EFFECT_DEFAULT), 0, 0);
	}

	gs_texture_t *src_tex = rendered ? gs_texrender_get_texture(f->texrender) : NULL;
	if (src_tex) {
		if (!f->stage[cur] || f->staged_w[cur] != pw || f->staged_h[cur] != ph) {
			gs_stagesurface_destroy(f->stage[cur]);
			f->stage[cur] = gs_stagesurface_create(pw, ph, GS_RGBA);
			f->staged_w[cur] = pw;
			f->staged_h[cur] = ph;
		}
		if (f->stage[cur]) {
			gs_stage_texture(f->stage[cur], src_tex);
			f->staged[cur] = true;
			f->staged_frame[cur] = f->frame_counter;
		}
	}
	f->stage_cur = prev;

	/* 4. draw (unprocessed low-res frame until the first processed one arrives) */
	if (f->out_tex)
		draw_tex(f->out_tex, cx, cy);
	else if (src_tex)
		draw_tex(src_tex, cx, cy);
}

/* Not shown anywhere: free the GPU textures, the staging surfaces and, when the worker is idle, the frame
 * buffers and the processor state. Everything is made again on the next render. Runs on the video thread, the
 * same thread as feed_worker, so the worker cannot be handed a new job meanwhile. */
static void ntsc_hide(void *data)
{
	struct ntsc_filter *f = data;

	obs_enter_graphics();
	gs_texrender_destroy(f->texrender);
	f->texrender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	for (int i = 0; i < 2; i++) {
		gs_stagesurface_destroy(f->stage[i]);
		f->stage[i] = NULL;
		f->staged[i] = false;
		f->staged_w[i] = f->staged_h[i] = 0;
	}
	gs_texture_destroy(f->out_tex);
	f->out_tex = NULL;
	f->out_w = f->out_h = 0;
	obs_leave_graphics();
	f->last_render_ts = 0;

	pthread_mutex_lock(&f->mutex);
	if (!f->busy) {
		bfree(f->in_buf);
		bfree(f->back_buf);
		bfree(f->ready_buf);
		f->in_buf = f->back_buf = f->ready_buf = NULL;
		f->in_cap = f->back_cap = f->ready_cap = 0;
		f->ready = false;
		ntsc_processor_free(f->proc);
		f->proc = ntsc_processor_new();
	}
	pthread_mutex_unlock(&f->mutex);
}

static enum gs_color_space ntsc_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct ntsc_filter *f = data;
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space =
		obs_source_get_color_space(obs_filter_get_target(f->context), OBS_COUNTOF(spaces), spaces);
	return space == GS_CS_709_EXTENDED ? space : GS_CS_SRGB;
}

/* ------------------------------------------------------------------------- */
/* presets */

static void set_status(struct ntsc_filter *f, const char *fmt, const char *arg)
{
	struct dstr s = {0};
	dstr_printf(&s, fmt, arg ? arg : "");
	bfree(f->status);
	f->status = s.array;
}

static void apply_ntsc_settings(struct ntsc_filter *f, const ntsc_settings *s)
{
	obs_data_t *d = obs_data_create();
	settings_to_obs(d, s, false);
	obs_source_update(f->context, d);
	obs_data_release(d);
}

static bool builtin_apply_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct ntsc_filter *f = data;
	if (!f)
		return false;
	obs_data_t *cur = obs_source_get_settings(f->context);
	long long idx = obs_data_get_int(cur, S_BUILTIN);
	obs_data_release(cur);
	if (idx < 0 || idx >= (long long)NUM_BUILTIN)
		return false;

	ntsc_settings *s = ntsc_settings_new();
	obs_data_t *ov = obs_data_create_from_json(builtin_presets[idx].json);
	for (uint32_t i = 0; i < g_ndescs; i++) {
		if (!ov || !obs_data_has_user_value(ov, g_descs[i].name))
			continue;
		obs_data_item_t *it = obs_data_item_byname(ov, g_descs[i].name);
		double v = 0.0;
		if (obs_data_item_gettype(it) == OBS_DATA_BOOLEAN)
			v = obs_data_item_get_bool(it) ? 1.0 : 0.0;
		else if (obs_data_item_numtype(it) == OBS_DATA_NUM_INT)
			v = (double)obs_data_item_get_int(it);
		else
			v = obs_data_item_get_double(it);
		obs_data_item_release(&it);
		ntsc_settings_set(s, i, v);
	}
	obs_data_release(ov);
	apply_ntsc_settings(f, s);
	ntsc_settings_free(s);
	set_status(f, obs_module_text("NTSC.Status.Applied"), obs_module_text(builtin_presets[idx].name_key));
	return true;
}

static bool import_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct ntsc_filter *f = data;
	if (!f)
		return false;
	obs_data_t *cur = obs_source_get_settings(f->context);
	char *path = bstrdup(obs_data_get_string(cur, S_IMPORT_PATH));
	obs_data_release(cur);

	if (!path || !*path) {
		set_status(f, obs_module_text("NTSC.Status.NoFile"), NULL);
		bfree(path);
		return true;
	}
	char *text = os_quick_read_utf8_file(path);
	if (!text) {
		set_status(f, obs_module_text("NTSC.Status.ReadFailed"), path);
		bfree(path);
		return true;
	}
	char *err = NULL;
	ntsc_settings *s = ntsc_settings_from_json(text, &err);
	if (s) {
		apply_ntsc_settings(f, s);
		ntsc_settings_free(s);
		set_status(f, obs_module_text("NTSC.Status.Loaded"), path);
		blog(LOG_INFO, "[myobs-ntsc] loaded ntsc-rs preset %s", path);
	} else {
		set_status(f, obs_module_text("NTSC.Status.ParseFailed"), err ? err : "?");
		blog(LOG_WARNING, "[myobs-ntsc] could not load preset %s: %s", path, err ? err : "?");
	}
	ntsc_string_free(err);
	bfree(text);
	bfree(path);
	return true;
}

static bool export_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct ntsc_filter *f = data;
	if (!f)
		return false;
	obs_data_t *cur = obs_source_get_settings(f->context);
	struct dstr path = {0};
	dstr_copy(&path, obs_data_get_string(cur, S_EXPORT_PATH));
	ntsc_settings *s = settings_from_obs(cur);
	obs_data_release(cur);

	if (dstr_is_empty(&path)) {
		set_status(f, obs_module_text("NTSC.Status.NoFile"), NULL);
	} else {
		if (!dstr_find_i(&path, ".json"))
			dstr_cat(&path, ".json");
		char *json = ntsc_settings_to_json(s);
		if (json && os_quick_write_utf8_file(path.array, json, strlen(json), false))
			set_status(f, obs_module_text("NTSC.Status.Saved"), path.array);
		else
			set_status(f, obs_module_text("NTSC.Status.WriteFailed"), path.array);
		ntsc_string_free(json);
	}
	ntsc_settings_free(s);
	dstr_free(&path);
	return true;
}

static obs_properties_t *ntsc_properties(void *data);

static size_t count_props(obs_properties_t *props)
{
	size_t n = 0;
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		n++;
		if (obs_property_get_type(p) == OBS_PROPERTY_GROUP)
			n += count_props(obs_property_group_content(p));
	}
	return n;
}

/* Test hooks (private test runs): MYOBS_NTSC_TEST_BUILTIN=<index>, MYOBS_NTSC_TEST_IMPORT=<preset.json>,
 * MYOBS_NTSC_TEST_EXPORT=<out.json>, run once on the 30th tick in that order, through the same code as the buttons. */
static void run_test_hooks(struct ntsc_filter *f)
{
	const char *b = getenv("MYOBS_NTSC_TEST_BUILTIN"), *imp = getenv("MYOBS_NTSC_TEST_IMPORT"),
		   *out = getenv("MYOBS_NTSC_TEST_EXPORT");
	if (!b && !imp && !out)
		return;
	obs_properties_t *props = ntsc_properties(f);
	size_t found = 0;
	for (uint32_t i = 0; i < g_ndescs; i++)
		found += obs_properties_get(props, g_descs[i].name) != NULL;
	blog(LOG_INFO, "[myobs-ntsc] test properties: %zu total, %zu of %u ntsc-rs settings present",
	     count_props(props), found, g_ndescs);
	obs_properties_destroy(props);
	obs_data_t *d = obs_data_create();
	if (b)
		obs_data_set_int(d, S_BUILTIN, atoi(b));
	if (imp)
		obs_data_set_string(d, S_IMPORT_PATH, imp);
	if (out)
		obs_data_set_string(d, S_EXPORT_PATH, out);
	obs_source_update(f->context, d);
	obs_data_release(d);
	if (b)
		builtin_apply_clicked(NULL, NULL, f);
	if (imp)
		import_clicked(NULL, NULL, f);
	if (out) {
		export_clicked(NULL, NULL, f);
		blog(LOG_INFO, "[myobs-ntsc] test export: %s", f->status ? f->status : "?");
	}
}

/* ------------------------------------------------------------------------- */
/* properties */

static void add_desc_prop(obs_properties_t *props, const struct ntsc_desc *d, uint32_t index,
			  obs_properties_t **group_props)
{
	obs_property_t *p = NULL;
	switch (d->kind) {
	case NTSC_KIND_ENUM:
		p = obs_properties_add_list(props, d->name, d->label, OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		for (uint32_t o = 0; o < d->num_options; o++) {
			const char *label = NULL, *desc = NULL;
			uint32_t v = 0;
			if (ntsc_desc_option(index, o, &label, &desc, &v))
				obs_property_list_add_int(p, label, v);
		}
		break;
	case NTSC_KIND_PERCENT:
		if (d->logarithmic)
			p = obs_properties_add_float(props, d->name, d->label, 0.0, 100.0, 0.01);
		else
			p = obs_properties_add_float_slider(props, d->name, d->label, 0.0, 100.0, 0.1);
		obs_property_float_set_suffix(p, " %");
		break;
	case NTSC_KIND_INT:
		if (d->max - d->min > 1000.0)
			p = obs_properties_add_int(props, d->name, d->label, (int)d->min, (int)d->max, 1);
		else
			p = obs_properties_add_int_slider(props, d->name, d->label, (int)d->min, (int)d->max, 1);
		break;
	case NTSC_KIND_FLOAT:
		if (d->logarithmic) {
			p = obs_properties_add_float(props, d->name, d->label, d->min, d->max, 0.000001);
		} else {
			double range = d->max - d->min;
			double step = range <= 1.0 ? 0.001 : range <= 10.0 ? 0.01 : 0.1;
			p = obs_properties_add_float_slider(props, d->name, d->label, d->min, d->max, step);
		}
		break;
	case NTSC_KIND_BOOL:
		p = obs_properties_add_bool(props, d->name, d->label);
		break;
	case NTSC_KIND_GROUP: {
		obs_properties_t *sub = obs_properties_create();
		group_props[index] = sub;
		p = obs_properties_add_group(props, d->name, d->label, OBS_GROUP_CHECKABLE, sub);
		break;
	}
	}
	if (p && d->description)
		obs_property_set_long_description(p, d->description);
}

static obs_properties_t *ntsc_properties(void *data)
{
	struct ntsc_filter *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	/* Presets */
	obs_properties_t *pre = obs_properties_create();
	p = obs_properties_add_list(pre, S_BUILTIN, obs_module_text("NTSC.BuiltinPreset"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	for (size_t i = 0; i < NUM_BUILTIN; i++)
		obs_property_list_add_int(p, obs_module_text(builtin_presets[i].name_key), (long long)i);
	obs_properties_add_button2(pre, "myobs_builtin_apply", obs_module_text("NTSC.ApplyPreset"), builtin_apply_clicked, f);
	obs_properties_add_path(pre, S_IMPORT_PATH, obs_module_text("NTSC.ImportPath"), OBS_PATH_FILE,
				"ntsc-rs preset (*.json);;All files (*.*)", NULL);
	obs_properties_add_button2(pre, "myobs_import", obs_module_text("NTSC.Import"), import_clicked, f);
	obs_properties_add_path(pre, S_EXPORT_PATH, obs_module_text("NTSC.ExportPath"), OBS_PATH_FILE_SAVE,
				"ntsc-rs preset (*.json)", NULL);
	obs_properties_add_button2(pre, "myobs_export", obs_module_text("NTSC.Export"), export_clicked, f);
	if (f && f->status)
		obs_properties_add_text(pre, "myobs_status", f->status, OBS_TEXT_INFO);
	obs_properties_add_group(props, "myobs_presets", obs_module_text("NTSC.Presets"), OBS_GROUP_NORMAL, pre);

	/* Performance */
	obs_properties_t *perf = obs_properties_create();
	p = obs_properties_add_list(perf, S_PROC_HEIGHT, obs_module_text("NTSC.ProcHeight"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "240p", 240);
	obs_property_list_add_int(p, "360p", 360);
	obs_property_list_add_int(p, obs_module_text("NTSC.ProcHeight.480"), 480);
	obs_property_list_add_int(p, "576p (PAL)", 576);
	obs_property_list_add_int(p, "720p", 720);
	obs_property_list_add_int(p, "1080p", 1080);
	obs_property_list_add_int(p, obs_module_text("NTSC.ProcHeight.Native"), 0);
	obs_property_set_long_description(p, obs_module_text("NTSC.ProcHeight.Tip"));
	obs_properties_add_bool(perf, S_LOG_TIMING, obs_module_text("NTSC.LogTiming"));
	obs_properties_add_group(props, "myobs_perf", obs_module_text("NTSC.Performance"), OBS_GROUP_NORMAL, perf);

	/* ntsc-rs settings, same order and groups as the ntsc-rs app */
	obs_properties_t **group_props = bzalloc(sizeof(*group_props) * (g_ndescs ? g_ndescs : 1));
	for (uint32_t i = 0; i < g_ndescs; i++) {
		const struct ntsc_desc *d = &g_descs[i];
		obs_properties_t *parent = d->parent >= 0 && group_props[d->parent] ? group_props[d->parent] : props;
		add_desc_prop(parent, d, i, group_props);
	}
	bfree(group_props);

	obs_properties_add_text(props, "myobs_credit", obs_module_text("NTSC.Credit"), OBS_TEXT_INFO);
	return props;
}

static void ntsc_defaults(obs_data_t *settings)
{
	ntsc_settings *s = ntsc_settings_new();
	settings_to_obs(settings, s, true);
	ntsc_settings_free(s);
	obs_data_set_default_int(settings, S_PROC_HEIGHT, 480);
	obs_data_set_default_int(settings, S_BUILTIN, 0);
	obs_data_set_default_bool(settings, S_LOG_TIMING, true);
}

struct obs_source_info myobs_ntsc_filter = {
	.id = "myobs_ntsc_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = ntsc_get_name,
	.create = ntsc_create,
	.destroy = ntsc_destroy,
	.update = ntsc_update,
	.get_defaults = ntsc_defaults,
	.get_properties = ntsc_properties,
	.video_tick = ntsc_tick,
	.video_render = ntsc_render,
	.hide = ntsc_hide,
	.video_get_color_space = ntsc_get_color_space,
};
