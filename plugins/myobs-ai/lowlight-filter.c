/* AI Low-light Enhance (myobs): semantic-guided low-light enhancement network (SGZ, 324x180, MIT) on ONNX
 * Runtime. The network runs at its native size; its result is turned into a smooth per-pixel RGB gain map that is
 * upsampled and applied to the full-resolution source on the GPU, so no detail is lost to the small net size. */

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

#define LL_W 324
#define LL_H 180
#define LOG_INTERVAL_NS 10000000000ULL

struct ll_filter {
	obs_source_t *context;
	struct ai_capture cap;
	gs_texture_t *gain_tex;
	float strength;
	int every_n;
	uint64_t frames, ticks, fed_tick;

	pthread_mutex_t mutex;
	bool gpu, log_timing;
	float *ready; /* LL_W * LL_H * 4 */
	bool has_ready;
	char device[160];
	double last_ms;

	/* worker */
	struct ai_session *session;
	bool session_gpu, session_failed;
	float *tensor, *gain, *plane, *tmp;
	float *back;
	uint64_t st_ns, st_inf_ns, st_count, st_last;
};

static const char *ll_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("AILL.Name");
}

static bool ll_ensure_session(struct ll_filter *f, bool gpu)
{
	if (f->session && f->session_gpu == gpu)
		return true;
	if (!f->session && f->session_failed && f->session_gpu == gpu)
		return false;
	ai_session_destroy(f->session);
	f->session = NULL;
	f->session_gpu = gpu;
	f->session_failed = true;
	char *path = myobs_ai_find_model("semantic_guided_llie_180x324.onnx");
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
	blog(LOG_INFO, "[myobs-ai] '%s': low-light model on %s", obs_source_get_name(f->context), f->session->device);
	pthread_mutex_lock(&f->mutex);
	snprintf(f->device, sizeof(f->device), "%s", f->session->device);
	pthread_mutex_unlock(&f->mutex);
	return true;
}

static void ll_process(void *param, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride)
{
	struct ll_filter *f = param;
	pthread_mutex_lock(&f->mutex);
	bool gpu = f->gpu, log_timing = f->log_timing;
	pthread_mutex_unlock(&f->mutex);
	if (!ll_ensure_session(f, gpu))
		return;

	const size_t n = (size_t)LL_W * LL_H;
	uint64_t t0 = os_gettime_ns();
	ai_rgba_to_tensor(rgba, w, h, stride, f->tensor, LL_W, LL_H, true, 1.0f / 255.0f, 0.0f);
	int64_t shape[4] = {1, 3, LL_H, LL_W};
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
	if (!o || nd != 4 || os[2] != LL_H || os[3] != LL_W) {
		ai_value_free(out);
		return;
	}

	/* gain = enhanced / input per channel, smoothed so it only carries illumination, not texture */
	for (int c = 0; c < 3; c++) {
		const float *src = f->tensor + c * n, *enh = o + c * n;
		for (size_t i = 0; i < n; i++) {
			float g = (enh[i] + 0.02f) / (src[i] + 0.02f);
			f->plane[i] = g < 0.5f ? 0.5f : (g > 8.0f ? 8.0f : g);
		}
		ai_box_filter(f->plane, f->gain + c * n, LL_W, LL_H, 3, f->tmp);
	}
	ai_value_free(out);
	for (size_t i = 0; i < n; i++) {
		f->back[i * 4] = f->gain[i];
		f->back[i * 4 + 1] = f->gain[n + i];
		f->back[i * 4 + 2] = f->gain[2 * n + i];
		f->back[i * 4 + 3] = 1.0f;
	}
	uint64_t dt = os_gettime_ns() - t0;

	pthread_mutex_lock(&f->mutex);
	float *t = f->ready;
	f->ready = f->back;
	f->back = t;
	f->has_ready = true;
	f->last_ms = (double)dt / 1e6;
	pthread_mutex_unlock(&f->mutex);

	f->st_ns += dt;
	f->st_count++;
	uint64_t now = os_gettime_ns();
	if (!f->st_last)
		f->st_last = now;
	if (now - f->st_last >= LOG_INTERVAL_NS) {
		if (log_timing && f->st_count)
			blog(LOG_INFO, "[myobs-ai] '%s': low-light on %s: inference %.2f ms avg, total %.2f ms avg, %llu frames",
			     obs_source_get_name(f->context), f->session->device,
			     (double)f->st_inf_ns / (double)f->st_count / 1e6, (double)f->st_ns / (double)f->st_count / 1e6,
			     (unsigned long long)f->st_count);
		f->st_ns = f->st_inf_ns = f->st_count = 0;
		f->st_last = now;
	}
}

/* worker thread, hidden for a while: the session is made again with the next frame */
static void ll_release(void *param)
{
	struct ll_filter *f = param;
	ai_session_destroy(f->session);
	f->session = NULL;
	f->session_failed = false;
}

static void ll_update(void *data, obs_data_t *settings)
{
	struct ll_filter *f = data;
	pthread_mutex_lock(&f->mutex);
	f->gpu = obs_data_get_int(settings, "device") == 0;
	f->log_timing = obs_data_get_bool(settings, "log_timing");
	pthread_mutex_unlock(&f->mutex);
	f->strength = (float)obs_data_get_double(settings, "strength");
	f->every_n = (int)obs_data_get_int(settings, "every_n");
	if (f->every_n < 1)
		f->every_n = 1;
}

static void *ll_create(obs_data_t *settings, obs_source_t *source)
{
	struct ll_filter *f = bzalloc(sizeof(*f));
	f->context = source;
	pthread_mutex_init_value(&f->mutex);
	if (pthread_mutex_init(&f->mutex, NULL) != 0) {
		bfree(f);
		return NULL;
	}
	const size_t n = (size_t)LL_W * LL_H;
	f->tensor = bmalloc(n * 3 * sizeof(float));
	f->gain = bmalloc(n * 3 * sizeof(float));
	f->plane = bmalloc(n * sizeof(float));
	f->tmp = bmalloc(LL_W * sizeof(float));
	f->back = bmalloc(n * 4 * sizeof(float));
	f->ready = bmalloc(n * 4 * sizeof(float));
	snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Starting"));
	ll_update(f, settings);
	ai_capture_init(&f->cap, source, ll_process, f, "myobs-ai low-light");
	ai_capture_set_release(&f->cap, ll_release);
	return f;
}

static void ll_destroy(void *data)
{
	struct ll_filter *f = data;
	ai_capture_free(&f->cap);
	ai_session_destroy(f->session);
	obs_enter_graphics();
	gs_texture_destroy(f->gain_tex);
	obs_leave_graphics();
	pthread_mutex_destroy(&f->mutex);
	bfree(f->tensor);
	bfree(f->gain);
	bfree(f->plane);
	bfree(f->tmp);
	bfree(f->back);
	bfree(f->ready);
	bfree(f);
}

static void ll_hide(void *data)
{
	struct ll_filter *f = data;
	ai_capture_hide(&f->cap);
}

static void ll_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(seconds);
	struct ll_filter *f = data;
	f->ticks++;
}

static void ll_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct ll_filter *f = data;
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
		if (!f->gain_tex)
			f->gain_tex = gs_texture_create(LL_W, LL_H, GS_RGBA32F, 1, NULL, GS_DYNAMIC);
		if (f->gain_tex)
			gs_texture_set_image(f->gain_tex, (const uint8_t *)f->ready, LL_W * 4 * sizeof(float), false);
		f->has_ready = false;
	}
	pthread_mutex_unlock(&f->mutex);

	uint32_t pw = cx < LL_W * 2 ? cx : LL_W * 2, ph = cy < LL_H * 2 ? cy : LL_H * 2;
	const bool feed = f->fed_tick != f->ticks && (f->frames++ % (uint64_t)f->every_n) == 0;
	f->fed_tick = f->ticks;
	gs_texture_t *src = ai_capture_render(&f->cap, cx, cy, pw, ph, feed);
	if (!src)
		return;

	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	if (f->gain_tex) {
		struct vec4 amt;
		vec4_set(&amt, f->strength, 0.0f, 0.0f, 0.0f);
		gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), src);
		gs_effect_set_texture(gs_effect_get_param_by_name(e, "bgtex"), f->gain_tex);
		gs_effect_set_vec4(gs_effect_get_param_by_name(e, "gain_amount"), &amt);
		while (gs_effect_loop(e, "Gain"))
			gs_draw_sprite(NULL, 0, cx, cy);
	} else {
		gs_effect_t *d = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_effect_set_texture(gs_effect_get_param_by_name(d, "image"), src);
		gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
		while (gs_effect_loop(d, "Draw"))
			gs_draw_sprite(src, 0, cx, cy);
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
}

static enum gs_color_space ll_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct ll_filter *f = data;
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space =
		obs_source_get_color_space(obs_filter_get_target(f->context), OBS_COUNTOF(spaces), spaces);
	return space == GS_CS_709_EXTENDED ? space : GS_CS_SRGB;
}

static obs_properties_t *ll_properties(void *data)
{
	struct ll_filter *f = data;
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
	obs_properties_add_float_slider(props, "strength", obs_module_text("AILL.Strength"), 0.0, 1.0, 0.01);
	obs_property_t *p = obs_properties_add_list(props, "device", obs_module_text("AI.Device"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AI.Device.GPU"), 0);
	obs_property_list_add_int(p, obs_module_text("AI.Device.CPU"), 1);
	obs_properties_add_int_slider(props, "every_n", obs_module_text("AI.EveryN"), 1, 10, 1);
	obs_properties_add_bool(props, "log_timing", obs_module_text("AI.LogTiming"));
	return props;
}

static void ll_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, "strength", 0.8);
	obs_data_set_default_int(settings, "device", 0);
	obs_data_set_default_int(settings, "every_n", 2);
	obs_data_set_default_bool(settings, "log_timing", false);
}

struct obs_source_info myobs_ai_lowlight_filter = {
	.id = "myobs_ai_lowlight_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = ll_get_name,
	.create = ll_create,
	.destroy = ll_destroy,
	.update = ll_update,
	.get_defaults = ll_defaults,
	.get_properties = ll_properties,
	.video_render = ll_render,
	.hide = ll_hide,
	.video_tick = ll_tick,
	.video_get_color_space = ll_get_color_space,
};
