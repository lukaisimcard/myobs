/* AI Face Framing (myobs): automatic pan/zoom that keeps the face (or all faces) framed.
 * Detection: Ultra-Light-Fast-Generic-Face-Detector (RFB-320, MIT) on ONNX Runtime (DirectML or CPU) in a worker
 * thread fed from an async GPU readback, so the render thread never waits for the model.
 * Framing runs every video tick: target crop from the detections (face size, headroom, fit-all), a dead zone so the
 * camera does not chase small movements, exponential smoothing, zoom-out when the face is lost, and a lock
 * hotkey that freezes the current framing. */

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

#define FD_W 320
#define FD_H 240
#define FD_MAX 16
#define LOG_INTERVAL_NS 10000000000ULL

struct box {
	float x0, y0, x1, y1, score;
};

struct rectf {
	float x, y, w, h; /* source pixels */
};

struct face_filter {
	obs_source_t *context;
	struct ai_capture cap;
	obs_hotkey_id hotkey;

	/* settings (graphics thread) */
	float face_size, headroom, smoothing, dead_zone, max_zoom, hold, padding;
	bool fit_all, zoom_out_lost;
	int every_n;
	uint64_t frames, ticks, fed_tick;

	/* framing state (graphics thread) */
	struct rectf cur, target;
	bool have_cur;
	float lost_for;
	uint32_t src_w, src_h;
	volatile bool locked;

	/* shared with the worker */
	pthread_mutex_t mutex;
	bool gpu, log_timing;
	float threshold;
	struct box faces[FD_MAX];
	int n_faces;
	uint64_t faces_serial, used_serial;
	char device[160];
	double last_ms;

	/* worker */
	struct ai_session *session;
	bool session_gpu, session_failed;
	float *tensor;
	uint64_t st_ns, st_inf_ns, st_count, st_last;
};

static const char *ff_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("AIFF.Name");
}

static bool ff_ensure_session(struct face_filter *f, bool gpu)
{
	if (f->session && f->session_gpu == gpu)
		return true;
	if (!f->session && f->session_failed && f->session_gpu == gpu)
		return false;
	ai_session_destroy(f->session);
	f->session = NULL;
	f->session_gpu = gpu;
	f->session_failed = true;
	char *path = myobs_ai_find_model("ultraface-rfb-320.onnx");
	if (!path || !ai_ort_available()) {
		bfree(path);
		return false;
	}
	struct obs_video_info ovi;
	int adapter = obs_get_video_info(&ovi) ? (int)ovi.adapter : 0;
	f->session = ai_session_create(path, gpu, adapter, 1);
	bfree(path);
	if (!f->session || f->session->n_out < 2)
		return false;
	f->session_failed = false;
	blog(LOG_INFO, "[myobs-ai] '%s': face detector on %s", obs_source_get_name(f->context), f->session->device);
	pthread_mutex_lock(&f->mutex);
	snprintf(f->device, sizeof(f->device), "%s", f->session->device);
	pthread_mutex_unlock(&f->mutex);
	return true;
}

static float iou(const struct box *a, const struct box *b)
{
	float ix = fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0);
	float iy = fminf(a->y1, b->y1) - fmaxf(a->y0, b->y0);
	if (ix <= 0.0f || iy <= 0.0f)
		return 0.0f;
	float in = ix * iy;
	float ua = (a->x1 - a->x0) * (a->y1 - a->y0) + (b->x1 - b->x0) * (b->y1 - b->y0) - in;
	return ua > 0.0f ? in / ua : 0.0f;
}

static void ff_process(void *param, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride)
{
	struct face_filter *f = param;
	pthread_mutex_lock(&f->mutex);
	bool gpu = f->gpu, log_timing = f->log_timing;
	float thr = f->threshold;
	pthread_mutex_unlock(&f->mutex);
	if (!ff_ensure_session(f, gpu))
		return;

	uint64_t t0 = os_gettime_ns();
	/* (x - 127) / 128, RGB, CHW */
	ai_rgba_to_tensor(rgba, w, h, stride, f->tensor, FD_W, FD_H, true, 1.0f / 128.0f, -127.0f / 128.0f);
	int64_t shape[4] = {1, 3, FD_H, FD_W};
	OrtValue *in = ai_tensor_wrap(f->tensor, shape, 4);
	if (!in)
		return;
	int si = ai_session_output_index(f->session, "scores"), bi = ai_session_output_index(f->session, "boxes");
	if (si < 0 || bi < 0) {
		si = 0;
		bi = 1;
	}
	const char *in_name = f->session->in_names[0];
	const char *out_names[2] = {f->session->out_names[si], f->session->out_names[bi]};
	OrtValue *outs[2] = {NULL, NULL};
	uint64_t ti = os_gettime_ns();
	bool ok = ai_session_run(f->session, 1, &in_name, &in, 2, out_names, outs);
	f->st_inf_ns += os_gettime_ns() - ti;
	ai_value_free(in);
	int64_t ss[4], bs[4];
	size_t sn = 0, bn = 0;
	const float *sc = ok ? ai_tensor_data(outs[0], ss, &sn) : NULL;
	const float *bx = ok ? ai_tensor_data(outs[1], bs, &bn) : NULL;
	if (!sc || !bx || sn != 3 || bn != 3 || ss[1] != bs[1] || ss[2] != 2 || bs[2] != 4) {
		ai_value_free(outs[0]);
		ai_value_free(outs[1]);
		return;
	}

	/* candidates above the threshold, then greedy NMS (best first) */
	struct box cand[256];
	int nc = 0;
	for (int64_t i = 0; i < ss[1]; i++) {
		float s = sc[i * 2 + 1];
		if (s < thr)
			continue;
		struct box b = {bx[i * 4], bx[i * 4 + 1], bx[i * 4 + 2], bx[i * 4 + 3], s};
		if (b.x1 <= b.x0 || b.y1 <= b.y0)
			continue;
		if (nc < 256) {
			cand[nc++] = b;
		} else {
			int worst = 0;
			for (int k = 1; k < nc; k++)
				if (cand[k].score < cand[worst].score)
					worst = k;
			if (cand[worst].score < s)
				cand[worst] = b;
		}
	}
	ai_value_free(outs[0]);
	ai_value_free(outs[1]);

	struct box keep[FD_MAX];
	int nk = 0;
	bool used[256] = {0};
	while (nk < FD_MAX) {
		int best = -1;
		for (int k = 0; k < nc; k++)
			if (!used[k] && (best < 0 || cand[k].score > cand[best].score))
				best = k;
		if (best < 0)
			break;
		used[best] = true;
		keep[nk++] = cand[best];
		for (int k = 0; k < nc; k++)
			if (!used[k] && iou(&cand[k], &cand[best]) > 0.3f)
				used[k] = true;
	}
	uint64_t dt = os_gettime_ns() - t0;

	pthread_mutex_lock(&f->mutex);
	memcpy(f->faces, keep, sizeof(struct box) * (size_t)nk);
	f->n_faces = nk;
	f->faces_serial++;
	f->last_ms = (double)dt / 1e6;
	pthread_mutex_unlock(&f->mutex);

	f->st_ns += dt;
	f->st_count++;
	uint64_t now = os_gettime_ns();
	if (!f->st_last)
		f->st_last = now;
	if (now - f->st_last >= LOG_INTERVAL_NS) {
		if (log_timing && f->st_count)
			blog(LOG_INFO,
			     "[myobs-ai] '%s': face detection on %s: inference %.2f ms avg, total %.2f ms avg, %llu frames, %d face(s), %ld dropped",
			     obs_source_get_name(f->context), f->session->device,
			     (double)f->st_inf_ns / (double)f->st_count / 1e6, (double)f->st_ns / (double)f->st_count / 1e6,
			     (unsigned long long)f->st_count, nk, os_atomic_set_long(&f->cap.dropped, 0));
		f->st_ns = f->st_inf_ns = f->st_count = 0;
		f->st_last = now;
	}
}

static void ff_lock_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *key, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(key);
	struct face_filter *f = data;
	if (!pressed)
		return;
	f->locked = !f->locked;
	blog(LOG_INFO, "[myobs-ai] '%s': framing %s", obs_source_get_name(f->context),
	     f->locked ? "locked" : "unlocked");
}

static bool ff_lock_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	ff_lock_hotkey(data, OBS_INVALID_HOTKEY_ID, NULL, true);
	return false;
}

/* worker thread, hidden for a while: the session is made again with the next frame */
static void ff_release(void *param)
{
	struct face_filter *f = param;
	ai_session_destroy(f->session);
	f->session = NULL;
	f->session_failed = false;
}

static void ff_hide(void *data)
{
	struct face_filter *f = data;
	ai_capture_hide(&f->cap);
}

static void ff_update(void *data, obs_data_t *settings)
{
	struct face_filter *f = data;
	pthread_mutex_lock(&f->mutex);
	f->gpu = obs_data_get_int(settings, "device") == 0;
	f->log_timing = obs_data_get_bool(settings, "log_timing");
	f->threshold = (float)obs_data_get_double(settings, "threshold");
	pthread_mutex_unlock(&f->mutex);
	f->face_size = (float)obs_data_get_double(settings, "face_size") / 100.0f;
	f->headroom = (float)obs_data_get_double(settings, "headroom") / 100.0f;
	f->smoothing = (float)obs_data_get_double(settings, "smoothing");
	f->dead_zone = (float)obs_data_get_double(settings, "dead_zone") / 100.0f;
	f->max_zoom = (float)obs_data_get_double(settings, "max_zoom");
	f->hold = (float)obs_data_get_double(settings, "hold");
	f->padding = (float)obs_data_get_double(settings, "padding") / 100.0f;
	f->fit_all = obs_data_get_int(settings, "framing") == 1;
	f->zoom_out_lost = obs_data_get_bool(settings, "zoom_out_lost");
	f->every_n = (int)obs_data_get_int(settings, "every_n");
	if (f->every_n < 1)
		f->every_n = 1;
	if (f->face_size < 0.05f)
		f->face_size = 0.05f;
	if (f->max_zoom < 1.0f)
		f->max_zoom = 1.0f;
}

static void *ff_create(obs_data_t *settings, obs_source_t *source)
{
	struct face_filter *f = bzalloc(sizeof(*f));
	f->context = source;
	pthread_mutex_init_value(&f->mutex);
	if (pthread_mutex_init(&f->mutex, NULL) != 0) {
		bfree(f);
		return NULL;
	}
	f->tensor = bmalloc((size_t)FD_W * FD_H * 3 * sizeof(float));
	snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Starting"));
	ff_update(f, settings);
	f->hotkey = obs_hotkey_register_source(source, "myobs_ai_face_lock", obs_module_text("AIFF.LockHotkey"),
					       ff_lock_hotkey, f);
	ai_capture_init(&f->cap, source, ff_process, f, "myobs-ai face");
	ai_capture_set_release(&f->cap, ff_release);
	return f;
}

static void ff_destroy(void *data)
{
	struct face_filter *f = data;
	if (f->hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(f->hotkey);
	ai_capture_free(&f->cap);
	ai_session_destroy(f->session);
	pthread_mutex_destroy(&f->mutex);
	bfree(f->tensor);
	bfree(f);
}

/* crop with the source aspect ratio, at most max_zoom, kept inside the source */
static struct rectf fit_crop(const struct face_filter *f, float cx, float top, float h)
{
	const float W = (float)f->src_w, H = (float)f->src_h, aspect = W / H;
	float min_h = H / f->max_zoom;
	if (h < min_h)
		h = min_h;
	if (h > H)
		h = H;
	struct rectf r = {cx - h * aspect * 0.5f, top, h * aspect, h};
	if (r.x < 0.0f)
		r.x = 0.0f;
	if (r.x + r.w > W)
		r.x = W - r.w;
	if (r.y < 0.0f)
		r.y = 0.0f;
	if (r.y + r.h > H)
		r.y = H - r.h;
	return r;
}

static struct rectf full_frame(const struct face_filter *f)
{
	struct rectf r = {0.0f, 0.0f, (float)f->src_w, (float)f->src_h};
	return r;
}

static void ff_tick(void *data, float seconds)
{
	struct face_filter *f = data;
	f->ticks++;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t w = target ? obs_source_get_base_width(target) : 0, h = target ? obs_source_get_base_height(target) : 0;
	if (!w || !h)
		return;
	if (w != f->src_w || h != f->src_h) {
		f->src_w = w;
		f->src_h = h;
		f->cur = f->target = full_frame(f);
		f->have_cur = true;
	}

	struct box faces[FD_MAX];
	int n = 0;
	bool fresh = false;
	pthread_mutex_lock(&f->mutex);
	if (f->faces_serial != f->used_serial) {
		f->used_serial = f->faces_serial;
		n = f->n_faces;
		memcpy(faces, f->faces, sizeof(struct box) * (size_t)n);
		fresh = true;
	}
	pthread_mutex_unlock(&f->mutex);

	if (fresh && !f->locked) {
		if (n > 0) {
			f->lost_for = 0.0f;
			const float W = (float)w, H = (float)h;
			/* the largest face, or the union of all faces */
			int best = 0;
			for (int i = 1; i < n; i++)
				if ((faces[i].x1 - faces[i].x0) * (faces[i].y1 - faces[i].y0) >
				    (faces[best].x1 - faces[best].x0) * (faces[best].y1 - faces[best].y0))
					best = i;
			struct box u = faces[best];
			float face_h = (u.y1 - u.y0) * H;
			if (f->fit_all) {
				float sum_h = 0.0f;
				for (int i = 0; i < n; i++) {
					u.x0 = fminf(u.x0, faces[i].x0);
					u.y0 = fminf(u.y0, faces[i].y0);
					u.x1 = fmaxf(u.x1, faces[i].x1);
					u.y1 = fmaxf(u.y1, faces[i].y1);
					sum_h += (faces[i].y1 - faces[i].y0) * H;
				}
				face_h = sum_h / (float)n;
			}
			const float ux0 = u.x0 * W, ux1 = u.x1 * W, uy0 = u.y0 * H, uy1 = u.y1 * H;
			/* zoom: the (average) face is face_size of the frame height; fit all faces horizontally with
			 * padding on both sides, and vertically below the headroom */
			float ch = face_h / f->face_size;
			float pad = face_h * f->padding;
			float need_w = (ux1 - ux0) + 2.0f * pad;
			if (need_w / (W / H) > ch)
				ch = need_w / (W / H);
			float need_h = (uy1 - uy0) / fmaxf(0.2f, 1.0f - f->headroom - 0.25f);
			if (need_h > ch)
				ch = need_h;
			float top = uy0 - f->headroom * fminf(ch, H);
			struct rectf t = fit_crop(f, (ux0 + ux1) * 0.5f, top, ch);

			/* dead zone: keep the current target while the new one is close to it */
			const struct rectf *o = &f->target;
			float dz = f->dead_zone;
			bool moved = fabsf((t.x + t.w * 0.5f) - (o->x + o->w * 0.5f)) > dz * o->w ||
				     fabsf((t.y + t.h * 0.5f) - (o->y + o->h * 0.5f)) > dz * o->h ||
				     fabsf(t.h - o->h) > dz * 2.0f * o->h;
			if (moved)
				f->target = t;
		}
	}
	if (!f->locked) {
		bool none = false;
		pthread_mutex_lock(&f->mutex);
		none = f->n_faces == 0 && f->faces_serial > 0;
		pthread_mutex_unlock(&f->mutex);
		if (none) {
			f->lost_for += seconds;
			if (f->zoom_out_lost && f->lost_for >= f->hold)
				f->target = full_frame(f);
		}
	}

	/* exponential approach (frame-rate independent); smoothing = time constant in seconds */
	float k = f->smoothing <= 0.001f ? 1.0f : 1.0f - expf(-seconds / f->smoothing);
	f->cur.x += (f->target.x - f->cur.x) * k;
	f->cur.y += (f->target.y - f->cur.y) * k;
	f->cur.w += (f->target.w - f->cur.w) * k;
	f->cur.h += (f->target.h - f->cur.h) * k;
}

static void ff_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct face_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	const bool feed = f->fed_tick != f->ticks && (f->frames++ % (uint64_t)f->every_n) == 0;
	f->fed_tick = f->ticks;
	gs_texture_t *src = ai_capture_render(&f->cap, cx, cy, FD_W, FD_H, feed);
	if (!src)
		return;

	struct rectf r = f->have_cur && f->src_w == cx && f->src_h == cy ? f->cur : (struct rectf){0, 0, (float)cx, (float)cy};
	if (r.w < 1.0f || r.h < 1.0f)
		r = (struct rectf){0, 0, (float)cx, (float)cy};
	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_effect_t *e = myobs_ai_effect();
	if (e) {
		/* draw exactly cx x cy (filters render straight into the parent, nothing clips for us) */
		struct vec4 xf;
		vec4_set(&xf, r.w / (float)cx, r.h / (float)cy, r.x / (float)cx, r.y / (float)cy);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), src);
		gs_effect_set_vec4(gs_effect_get_param_by_name(e, "uvxf"), &xf);
		while (gs_effect_loop(e, "Crop"))
			gs_draw_sprite(NULL, 0, cx, cy);
	} else {
		gs_effect_t *d = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
		gs_effect_set_texture(gs_effect_get_param_by_name(d, "image"), src);
		while (gs_effect_loop(d, "Draw"))
			gs_draw_sprite(src, 0, cx, cy);
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
}

static enum gs_color_space ff_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	UNUSED_PARAMETER(data);
	return GS_CS_SRGB;
}

static obs_properties_t *ff_properties(void *data)
{
	struct face_filter *f = data;
	obs_properties_t *props = obs_properties_create();
	if (f) {
		struct dstr st = {0};
		pthread_mutex_lock(&f->mutex);
		dstr_printf(&st, "%s: %s", obs_module_text("AI.Status"), f->device);
		if (f->last_ms > 0.0)
			dstr_catf(&st, ", %.1f ms/detection, %d face(s)", f->last_ms, f->n_faces);
		pthread_mutex_unlock(&f->mutex);
		if (f->locked)
			dstr_catf(&st, ", %s", obs_module_text("AIFF.Locked"));
		obs_properties_add_text(props, "status", st.array, OBS_TEXT_INFO);
		dstr_free(&st);
	}
	obs_properties_add_button2(props, "lock", obs_module_text("AIFF.Lock"), ff_lock_clicked, f);
	obs_property_t *p = obs_properties_add_list(props, "framing", obs_module_text("AIFF.Framing"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AIFF.Framing.Largest"), 0);
	obs_property_list_add_int(p, obs_module_text("AIFF.Framing.All"), 1);
	obs_properties_add_float_slider(props, "face_size", obs_module_text("AIFF.FaceSize"), 5.0, 80.0, 1.0);
	obs_properties_add_float_slider(props, "headroom", obs_module_text("AIFF.Headroom"), 0.0, 40.0, 1.0);
	obs_properties_add_float_slider(props, "padding", obs_module_text("AIFF.Padding"), 0.0, 300.0, 5.0);
	obs_properties_add_float_slider(props, "max_zoom", obs_module_text("AIFF.MaxZoom"), 1.0, 6.0, 0.1);
	obs_properties_add_float_slider(props, "smoothing", obs_module_text("AIFF.Smoothing"), 0.0, 3.0, 0.05);
	obs_properties_add_float_slider(props, "dead_zone", obs_module_text("AIFF.DeadZone"), 0.0, 30.0, 0.5);
	obs_properties_add_bool(props, "zoom_out_lost", obs_module_text("AIFF.ZoomOutLost"));
	obs_properties_add_float_slider(props, "hold", obs_module_text("AIFF.Hold"), 0.0, 10.0, 0.1);
	obs_properties_add_float_slider(props, "threshold", obs_module_text("AIFF.Threshold"), 0.3, 0.99, 0.01);
	p = obs_properties_add_list(props, "device", obs_module_text("AI.Device"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AI.Device.GPU"), 0);
	obs_property_list_add_int(p, obs_module_text("AI.Device.CPU"), 1);
	obs_properties_add_int_slider(props, "every_n", obs_module_text("AI.EveryN"), 1, 10, 1);
	obs_properties_add_bool(props, "log_timing", obs_module_text("AI.LogTiming"));
	return props;
}

static void ff_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "framing", 0);
	obs_data_set_default_double(settings, "face_size", 28.0);
	obs_data_set_default_double(settings, "headroom", 12.0);
	obs_data_set_default_double(settings, "padding", 100.0);
	obs_data_set_default_double(settings, "max_zoom", 3.0);
	obs_data_set_default_double(settings, "smoothing", 0.6);
	obs_data_set_default_double(settings, "dead_zone", 6.0);
	obs_data_set_default_bool(settings, "zoom_out_lost", true);
	obs_data_set_default_double(settings, "hold", 2.0);
	obs_data_set_default_double(settings, "threshold", 0.7);
	obs_data_set_default_int(settings, "device", 0);
	obs_data_set_default_int(settings, "every_n", 2);
	obs_data_set_default_bool(settings, "log_timing", false);
}

struct obs_source_info myobs_ai_face_filter = {
	.id = "myobs_ai_face_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = ff_get_name,
	.create = ff_create,
	.destroy = ff_destroy,
	.update = ff_update,
	.get_defaults = ff_defaults,
	.get_properties = ff_properties,
	.video_render = ff_render,
	.hide = ff_hide,
	.video_tick = ff_tick,
	.video_get_color_space = ff_get_color_space,
};
