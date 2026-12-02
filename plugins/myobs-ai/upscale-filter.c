/* AI Upscale (myobs): real-time super resolution for low-resolution sources with Real-ESRGAN general x4 v3
 * (SRVGGNetCompact, BSD-3-Clause) on ONNX Runtime (DirectML or CPU). The source is read back asynchronously, capped
 * to a maximum network input size so it stays live, upscaled x4 in a worker thread, and the result is uploaded and
 * blended with a plain bilinear upscale ("detail" amount) at the chosen output scale. */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/vec4.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <math.h>
#include <string.h>

#include "ai-ort.h"
#include "ai-imgproc.h"
#include "ai-capture.h"

gs_effect_t *myobs_ai_effect(void);
char *myobs_ai_find_model(const char *file);

#define LOG_INTERVAL_NS 10000000000ULL

struct sr_filter {
	obs_source_t *context;
	struct ai_capture cap;
	gs_texture_t *sr_tex;
	uint32_t tex_w, tex_h;
	float amount;
	int scale, max_h, every_n;
	uint64_t frames, ticks, fed_tick;

	pthread_mutex_t mutex;
	bool gpu, log_timing;
	uint8_t *ready; /* RGBA, ready_w x ready_h */
	uint32_t ready_w, ready_h;
	size_t ready_cap;
	bool has_ready;
	char device[160];
	double last_ms;

	/* worker */
	struct ai_session *session;
	bool session_gpu, session_failed;
	float *tensor;
	size_t tensor_cap;
	uint8_t *back;
	size_t back_cap;
	uint64_t st_ns, st_inf_ns, st_count, st_last;
	uint32_t st_w, st_h;
};

static const char *sr_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("AISR.Name");
}

static bool sr_ensure_session(struct sr_filter *f, bool gpu)
{
	if (f->session && f->session_gpu == gpu)
		return true;
	if (!f->session && f->session_failed && f->session_gpu == gpu)
		return false;
	ai_session_destroy(f->session);
	f->session = NULL;
	f->session_gpu = gpu;
	f->session_failed = true;
	char *path = myobs_ai_find_model("realesr-general-x4v3.onnx");
	if (!path || !ai_ort_available()) {
		bfree(path);
		return false;
	}
	struct obs_video_info ovi;
	int adapter = obs_get_video_info(&ovi) ? (int)ovi.adapter : 0;
	f->session = ai_session_create(path, gpu, adapter, 0);
	bfree(path);
	if (!f->session)
		return false;
	f->session_failed = false;
	blog(LOG_INFO, "[myobs-ai] '%s': upscaler on %s", obs_source_get_name(f->context), f->session->device);
	pthread_mutex_lock(&f->mutex);
	snprintf(f->device, sizeof(f->device), "%s", f->session->device);
	pthread_mutex_unlock(&f->mutex);
	return true;
}

static inline uint8_t to_u8(float v)
{
	v = v * 255.0f + 0.5f;
	return v <= 0.0f ? 0 : (v >= 255.0f ? 255 : (uint8_t)v);
}

static void sr_process(void *param, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride)
{
	struct sr_filter *f = param;
	pthread_mutex_lock(&f->mutex);
	bool gpu = f->gpu, log_timing = f->log_timing;
	pthread_mutex_unlock(&f->mutex);
	if (!sr_ensure_session(f, gpu))
		return;

	uint64_t t0 = os_gettime_ns();
	size_t n = (size_t)w * h;
	if (f->tensor_cap < n * 3) {
		bfree(f->tensor);
		f->tensor = bmalloc(n * 3 * sizeof(float));
		f->tensor_cap = n * 3;
	}
	ai_rgba_to_tensor(rgba, w, h, stride, f->tensor, w, h, true, 1.0f / 255.0f, 0.0f);
	int64_t shape[4] = {1, 3, h, w};
	OrtValue *in = ai_tensor_wrap(f->tensor, shape, 4), *out = NULL;
	if (!in)
		return;
	const char *in_name = f->session->in_names[0], *out_name = f->session->out_names[0];
	uint64_t ti = os_gettime_ns();
	bool ok = ai_session_run(f->session, 1, &in_name, &in, 1, &out_name, &out);
	f->st_inf_ns += os_gettime_ns() - ti;
	ai_value_free(in);
	int64_t os[4];
	size_t nd = 0;
	const float *o = ok ? ai_tensor_data(out, os, &nd) : NULL;
	if (!o || nd != 4 || os[1] != 3 || os[2] < h || os[3] < w) {
		ai_value_free(out);
		return;
	}
	const uint32_t ow = (uint32_t)os[3], oh = (uint32_t)os[2];
	const size_t on = (size_t)ow * oh;
	if (f->back_cap < on * 4) {
		bfree(f->back);
		f->back = bmalloc(on * 4);
		f->back_cap = on * 4;
	}
	const float *r = o, *g = o + on, *b = o + 2 * on;
	uint8_t *d = f->back;
	for (size_t i = 0; i < on; i++, d += 4) {
		d[0] = to_u8(r[i]);
		d[1] = to_u8(g[i]);
		d[2] = to_u8(b[i]);
		d[3] = 255;
	}
	ai_value_free(out);
	uint64_t dt = os_gettime_ns() - t0;

	pthread_mutex_lock(&f->mutex);
	uint8_t *t = f->ready;
	size_t tcap = f->ready_cap;
	f->ready = f->back;
	f->ready_cap = f->back_cap;
	f->ready_w = ow;
	f->ready_h = oh;
	f->has_ready = true;
	f->last_ms = (double)dt / 1e6;
	pthread_mutex_unlock(&f->mutex);
	f->back = t;
	f->back_cap = tcap;

	f->st_ns += dt;
	f->st_count++;
	f->st_w = w;
	f->st_h = h;
	uint64_t now = os_gettime_ns();
	if (!f->st_last)
		f->st_last = now;
	if (now - f->st_last >= LOG_INTERVAL_NS) {
		if (log_timing && f->st_count)
			blog(LOG_INFO,
			     "[myobs-ai] '%s': upscale on %s, %ux%u -> %ux%u: inference %.2f ms avg, total %.2f ms avg, %llu frames, %ld dropped (%.1fs)",
			     obs_source_get_name(f->context), f->session->device, w, h, ow, oh,
			     (double)f->st_inf_ns / (double)f->st_count / 1e6, (double)f->st_ns / (double)f->st_count / 1e6,
			     (unsigned long long)f->st_count, os_atomic_set_long(&f->cap.dropped, 0),
			     (double)(now - f->st_last) / 1e9);
		f->st_ns = f->st_inf_ns = f->st_count = 0;
		f->st_last = now;
	}
}

/* worker thread, hidden for a while: the session is made again with the next frame */
static void sr_release(void *param)
{
	struct sr_filter *f = param;
	ai_session_destroy(f->session);
	f->session = NULL;
	f->session_failed = false;
	bfree(f->tensor);
	bfree(f->back);
	f->tensor = NULL;
	f->back = NULL;
	f->tensor_cap = f->back_cap = 0;
}

/* the texture is uploaded again from the last result when shown */
static void sr_hide(void *data)
{
	struct sr_filter *f = data;
	ai_capture_hide(&f->cap);
	obs_enter_graphics();
	gs_texture_destroy(f->sr_tex);
	obs_leave_graphics();
	f->sr_tex = NULL;
	f->tex_w = f->tex_h = 0;
	pthread_mutex_lock(&f->mutex);
	if (f->ready && f->ready_w && f->ready_h)
		f->has_ready = true;
	pthread_mutex_unlock(&f->mutex);
}

static void sr_update(void *data, obs_data_t *settings)
{
	struct sr_filter *f = data;
	pthread_mutex_lock(&f->mutex);
	f->gpu = obs_data_get_int(settings, "device") == 0;
	f->log_timing = obs_data_get_bool(settings, "log_timing");
	pthread_mutex_unlock(&f->mutex);
	f->amount = (float)obs_data_get_double(settings, "amount");
	f->scale = (int)obs_data_get_int(settings, "scale");
	if (f->scale < 1 || f->scale > 4)
		f->scale = 2;
	f->max_h = (int)obs_data_get_int(settings, "max_input");
	if (f->max_h < 64)
		f->max_h = 64;
	f->every_n = (int)obs_data_get_int(settings, "every_n");
	if (f->every_n < 1)
		f->every_n = 1;
}

static void *sr_create(obs_data_t *settings, obs_source_t *source)
{
	struct sr_filter *f = bzalloc(sizeof(*f));
	f->context = source;
	pthread_mutex_init_value(&f->mutex);
	if (pthread_mutex_init(&f->mutex, NULL) != 0) {
		bfree(f);
		return NULL;
	}
	snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Starting"));
	sr_update(f, settings);
	ai_capture_init(&f->cap, source, sr_process, f, "myobs-ai upscale");
	ai_capture_set_release(&f->cap, sr_release);
	return f;
}

static void sr_destroy(void *data)
{
	struct sr_filter *f = data;
	ai_capture_free(&f->cap);
	ai_session_destroy(f->session);
	obs_enter_graphics();
	gs_texture_destroy(f->sr_tex);
	obs_leave_graphics();
	pthread_mutex_destroy(&f->mutex);
	bfree(f->tensor);
	bfree(f->back);
	bfree(f->ready);
	bfree(f);
}

static void sr_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(seconds);
	struct sr_filter *f = data;
	f->ticks++;
}

static uint32_t sr_width(void *data)
{
	struct sr_filter *f = data;
	obs_source_t *t = obs_filter_get_target(f->context);
	return t ? obs_source_get_base_width(t) * (uint32_t)f->scale : 0;
}

static uint32_t sr_height(void *data)
{
	struct sr_filter *f = data;
	obs_source_t *t = obs_filter_get_target(f->context);
	return t ? obs_source_get_base_height(t) * (uint32_t)f->scale : 0;
}

static void sr_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct sr_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, OBS_COUNTOF(spaces), spaces);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	gs_effect_t *e = myobs_ai_effect();
	if (!cx || !cy || space == GS_CS_709_EXTENDED || !e) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	pthread_mutex_lock(&f->mutex);
	if (f->has_ready) {
		if (!f->sr_tex || f->tex_w != f->ready_w || f->tex_h != f->ready_h) {
			gs_texture_destroy(f->sr_tex);
			f->sr_tex = gs_texture_create(f->ready_w, f->ready_h, GS_RGBA, 1, NULL, GS_DYNAMIC);
			f->tex_w = f->ready_w;
			f->tex_h = f->ready_h;
		}
		if (f->sr_tex)
			gs_texture_set_image(f->sr_tex, f->ready, f->ready_w * 4, false);
		f->has_ready = false;
	}
	pthread_mutex_unlock(&f->mutex);

	uint32_t pw, ph;
	ai_capture_size(cx, cy, (uint32_t)f->max_h, &pw, &ph);
	/* the network works on multiples of 4 for clean pixel shuffle edges */
	pw = pw & ~3u;
	ph = ph & ~3u;
	if (pw < 8 || ph < 8) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	const bool feed = f->fed_tick != f->ticks && (f->frames++ % (uint64_t)f->every_n) == 0;
	f->fed_tick = f->ticks;
	gs_texture_t *src = ai_capture_render(&f->cap, cx, cy, pw, ph, feed);
	if (!src)
		return;

	const uint32_t ow = cx * (uint32_t)f->scale, oh = cy * (uint32_t)f->scale;
	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	if (f->sr_tex) {
		struct vec4 amt;
		vec4_set(&amt, f->amount, 0.0f, 0.0f, 0.0f);
		gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), src);
		gs_effect_set_texture(gs_effect_get_param_by_name(e, "bgtex"), f->sr_tex);
		gs_effect_set_vec4(gs_effect_get_param_by_name(e, "gain_amount"), &amt);
		while (gs_effect_loop(e, "Detail"))
			gs_draw_sprite(NULL, 0, ow, oh);
	} else {
		gs_effect_t *d = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_effect_set_texture(gs_effect_get_param_by_name(d, "image"), src);
		gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
		while (gs_effect_loop(d, "Draw"))
			gs_draw_sprite(src, 0, ow, oh);
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
}

static enum gs_color_space sr_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct sr_filter *f = data;
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space =
		obs_source_get_color_space(obs_filter_get_target(f->context), OBS_COUNTOF(spaces), spaces);
	return space == GS_CS_709_EXTENDED ? space : GS_CS_SRGB;
}

static obs_properties_t *sr_properties(void *data)
{
	struct sr_filter *f = data;
	obs_properties_t *props = obs_properties_create();
	if (f) {
		struct dstr st = {0};
		pthread_mutex_lock(&f->mutex);
		dstr_printf(&st, "%s: %s", obs_module_text("AI.Status"), f->device);
		if (f->last_ms > 0.0)
			dstr_catf(&st, ", %.1f ms/frame", f->last_ms);
		pthread_mutex_unlock(&f->mutex);
		obs_properties_add_text(props, "status", st.array, OBS_TEXT_INFO);
		dstr_free(&st);
	}
	obs_property_t *p = obs_properties_add_list(props, "scale", obs_module_text("AISR.Scale"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "1x", 1);
	obs_property_list_add_int(p, "2x", 2);
	obs_property_list_add_int(p, "3x", 3);
	obs_property_list_add_int(p, "4x", 4);
	p = obs_properties_add_list(props, "max_input", obs_module_text("AISR.MaxInput"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	const int sizes[] = {144, 180, 240, 270, 360, 480, 540, 720};
	for (size_t i = 0; i < OBS_COUNTOF(sizes); i++) {
		char s[16];
		snprintf(s, sizeof(s), "%dp", sizes[i]);
		obs_property_list_add_int(p, s, sizes[i]);
	}
	obs_properties_add_float_slider(props, "amount", obs_module_text("AISR.Amount"), 0.0, 1.0, 0.01);
	p = obs_properties_add_list(props, "device", obs_module_text("AI.Device"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AI.Device.GPU"), 0);
	obs_property_list_add_int(p, obs_module_text("AI.Device.CPU"), 1);
	obs_properties_add_int_slider(props, "every_n", obs_module_text("AI.EveryN"), 1, 10, 1);
	obs_properties_add_bool(props, "log_timing", obs_module_text("AI.LogTiming"));
	return props;
}

static void sr_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "scale", 2);
	obs_data_set_default_int(settings, "max_input", 180);
	obs_data_set_default_double(settings, "amount", 1.0);
	obs_data_set_default_int(settings, "device", 0);
	obs_data_set_default_int(settings, "every_n", 1);
	obs_data_set_default_bool(settings, "log_timing", false);
}

struct obs_source_info myobs_ai_upscale_filter = {
	.id = "myobs_ai_upscale_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = sr_get_name,
	.create = sr_create,
	.destroy = sr_destroy,
	.update = sr_update,
	.get_defaults = sr_defaults,
	.get_properties = sr_properties,
	.get_width = sr_width,
	.get_height = sr_height,
	.video_render = sr_render,
	.hide = sr_hide,
	.video_tick = sr_tick,
	.video_get_color_space = sr_get_color_space,
};
