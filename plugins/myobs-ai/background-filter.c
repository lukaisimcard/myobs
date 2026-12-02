/* AI Background (myobs): person segmentation / matting on ONNX Runtime (DirectML GPU or CPU) with
 * remove / blur / replace-with-image-or-color / green-screen output.
 *
 * Pipeline per fed frame: GPU downscale -> staged readback (previous frame, never stalls) -> worker thread:
 * model inference, temporal smoothing, threshold curve, guided-filter edge refine at capture resolution ->
 * R8 mask -> uploaded on the render thread and composited by shaders (mask feathering, halo-free weighted blur). */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/image-file.h>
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

enum bg_mode { MODE_BLUR, MODE_REMOVE, MODE_COLOR, MODE_IMAGE, MODE_GREEN, MODE_MASK };
enum decode { DEC_SOFTMAX2, DEC_DIRECT, DEC_PROB2, DEC_MULTICLASS, DEC_RVM };

struct model_desc {
	const char *id;
	const char *file;
	const char *text;
	bool chw;
	float scale, bias;
	enum decode dec;
	bool matte; /* outputs an alpha matte rather than a class probability */
};

static const struct model_desc models[] = {
	{"mediapipe", "mediapipe.onnx", "AIBG.Model.MediaPipe", false, 1.0f / 255.0f, 0.0f, DEC_SOFTMAX2, false},
	{"selfie", "selfie_segmentation.onnx", "AIBG.Model.Selfie", false, 1.0f / 255.0f, 0.0f, DEC_DIRECT, false},
	{"multiclass", "selfie_multiclass_256x256.onnx", "AIBG.Model.Multiclass", false, 2.0f / 255.0f, -1.0f,
	 DEC_MULTICLASS, false},
	{"pphumanseg", "pphumanseg_fp32.onnx", "AIBG.Model.PPHumanSeg", true, 2.0f / 255.0f, -1.0f, DEC_PROB2, false},
#if MYOBS_AI_HAVE_RVM
	{"rvm", "rvm_mobilenetv3_fp32.onnx", "AIBG.Model.RVM", true, 1.0f / 255.0f, 0.0f, DEC_RVM, true},
#endif
};
#define NUM_MODELS (sizeof(models) / sizeof(models[0]))

static const struct model_desc *find_model(const char *id)
{
	for (size_t i = 0; i < NUM_MODELS; i++)
		if (id && strcmp(models[i].id, id) == 0)
			return &models[i];
	return &models[0];
}

struct params {
	const struct model_desc *model;
	bool gpu;
	int adapter; /* -1 = the one OBS renders on */
	int threads;
	float threshold, smoothing;
	bool refine;
	int refine_radius;
};

struct bg_filter {
	obs_source_t *context;
	struct ai_capture cap;

	/* render thread */
	gs_texture_t *mask_tex;
	uint32_t mask_w, mask_h;
	gs_texrender_t *blur_a, *blur_b;
	gs_image_file_ex_t image;
	bool image_loaded;
	char *image_path;
	uint64_t frames;
	uint64_t ticks, fed_tick;
	enum bg_mode mode;
	int blur_strength;
	uint32_t color, key_color;
	bool invert;
	float feather;
	int proc_height, every_n;
	bool log_timing;

	/* shared with the worker, under mutex */
	pthread_mutex_t mutex;
	struct params pending;
	uint8_t *ready;
	size_t ready_cap;
	uint32_t ready_w, ready_h;
	bool has_ready;
	char device[160];
	double last_ms;

	/* worker only */
	struct params cur;
	struct ai_session *session;
	const struct model_desc *session_model;
	bool session_gpu;
	int session_adapter, session_threads;
	bool session_failed;
	float *tensor;
	size_t tensor_cap;
	float *prob, *prev, *gray, *work;
	size_t img_cap;
	bool prev_valid;
	uint8_t *back;
	size_t back_cap;
	OrtValue *rec[4];
	uint32_t rec_w, rec_h;

	uint64_t st_inf_ns, st_total_ns, st_max_ns, st_count, st_last;
	uint32_t st_iw, st_ih, st_w, st_h;
};

static const char *bg_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("AIBG.Name");
}

static void *grow(void *p, size_t *cap, size_t need)
{
	if (*cap >= need)
		return p;
	bfree(p);
	*cap = need;
	return bmalloc(need);
}

/* ------------------------------------------------------------------------- */
/* worker */

static void free_rec(struct bg_filter *f)
{
	for (int i = 0; i < 4; i++) {
		ai_value_free(f->rec[i]);
		f->rec[i] = NULL;
	}
	f->rec_w = f->rec_h = 0;
}

static bool ensure_session(struct bg_filter *f)
{
	const struct params *p = &f->cur;
	int adapter = p->adapter;
	if (adapter < 0) {
		struct obs_video_info ovi;
		adapter = obs_get_video_info(&ovi) ? (int)ovi.adapter : 0;
	}
	if (f->session && f->session_model == p->model && f->session_gpu == p->gpu &&
	    f->session_adapter == adapter && f->session_threads == p->threads)
		return true;
	if (!f->session && f->session_failed && f->session_model == p->model && f->session_gpu == p->gpu &&
	    f->session_adapter == adapter && f->session_threads == p->threads)
		return false;

	free_rec(f);
	ai_session_destroy(f->session);
	f->session = NULL;
	f->prev_valid = false;
	f->session_model = p->model;
	f->session_gpu = p->gpu;
	f->session_adapter = adapter;
	f->session_threads = p->threads;
	f->session_failed = false;

	if (!ai_ort_available()) {
		f->session_failed = true;
		pthread_mutex_lock(&f->mutex);
		snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.NoRuntime"));
		pthread_mutex_unlock(&f->mutex);
		return false;
	}
	char *path = myobs_ai_find_model(p->model->file);
	if (!path) {
		blog(LOG_WARNING, "[myobs-ai] '%s': model file %s not found", obs_source_get_name(f->context),
		     p->model->file);
		f->session_failed = true;
		pthread_mutex_lock(&f->mutex);
		snprintf(f->device, sizeof(f->device), "%s: %s", obs_module_text("AI.Status.NoModel"), p->model->file);
		pthread_mutex_unlock(&f->mutex);
		return false;
	}
	uint64_t t0 = os_gettime_ns();
	f->session = ai_session_create(path, p->gpu, adapter, p->threads);
	bfree(path);
	if (!f->session) {
		f->session_failed = true;
		pthread_mutex_lock(&f->mutex);
		snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Failed"));
		pthread_mutex_unlock(&f->mutex);
		return false;
	}
	blog(LOG_INFO, "[myobs-ai] '%s': model %s on %s (loaded in %.0f ms)", obs_source_get_name(f->context),
	     p->model->id, f->session->device, (double)(os_gettime_ns() - t0) / 1e6);
	pthread_mutex_lock(&f->mutex);
	snprintf(f->device, sizeof(f->device), "%s", f->session->device);
	pthread_mutex_unlock(&f->mutex);
	return true;
}

static float sigmoid(float x)
{
	return 1.0f / (1.0f + expf(-x));
}

/* runs the model on the capture, returns the foreground probability at (*ow, *oh) in f->tensor-independent
 * memory owned by *out (release with ai_value_free) or NULL */
static const float *infer(struct bg_filter *f, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride,
			  uint32_t *ow, uint32_t *oh, OrtValue **outs, size_t *nouts, float **owned)
{
	struct ai_session *s = f->session;
	const struct model_desc *m = f->cur.model;
	uint32_t iw, ih;
	*owned = NULL;

	if (m->dec == DEC_RVM) {
		/* at most 512 px on the long side (the refiner runs at this size), multiples of 16 */
		float sc = fminf(1.0f, 512.0f / (float)(w > h ? w : h));
		iw = ((uint32_t)((float)w * sc) / 16) * 16;
		ih = ((uint32_t)((float)h * sc) / 16) * 16;
		if (iw < 64)
			iw = 64;
		if (ih < 64)
			ih = 64;
	} else if (s->in_ndim[0] == 4) {
		ih = (uint32_t)(m->chw ? s->in_shape[0][2] : s->in_shape[0][1]);
		iw = (uint32_t)(m->chw ? s->in_shape[0][3] : s->in_shape[0][2]);
	} else {
		return NULL;
	}
	if (!iw || !ih || iw > 4096 || ih > 4096)
		return NULL;
	f->st_iw = iw;
	f->st_ih = ih;

	f->tensor = grow(f->tensor, &f->tensor_cap, (size_t)iw * ih * 3 * sizeof(float));
	ai_rgba_to_tensor(rgba, w, h, stride, f->tensor, iw, ih, m->chw, m->scale, m->bias);

	int64_t shape[4] = {1, m->chw ? 3 : ih, m->chw ? ih : iw, m->chw ? iw : 3};
	OrtValue *in_vals[6] = {0};
	const char *in_names[6], *out_names[5];
	size_t n_in = 1, n_out = 1;
	in_vals[0] = ai_tensor_wrap(f->tensor, shape, 4);
	if (!in_vals[0])
		return NULL;

	static float zero[1] = {0.0f};
	float ratio[1];
	if (m->dec == DEC_RVM) {
		if (f->rec_w != iw || f->rec_h != ih)
			free_rec(f);
		static const char *rin[4] = {"r1i", "r2i", "r3i", "r4i"};
		static const char *rout[4] = {"r1o", "r2o", "r3o", "r4o"};
		int64_t one[4] = {1, 1, 1, 1};
		in_names[0] = "src";
		for (int i = 0; i < 4; i++) {
			in_names[1 + i] = rin[i];
			in_vals[1 + i] = f->rec[i] ? f->rec[i] : ai_tensor_wrap(zero, one, 4);
		}
		/* internal resolution around 256-384 px (the RVM authors' recommendation) */
		float mx = (float)(iw > ih ? iw : ih);
		ratio[0] = fminf(1.0f, 384.0f / mx);
		int64_t rshape[1] = {1};
		in_names[5] = "downsample_ratio";
		in_vals[5] = ai_tensor_wrap(ratio, rshape, 1);
		n_in = 6;
		out_names[0] = "pha";
		for (int i = 0; i < 4; i++)
			out_names[1 + i] = rout[i];
		n_out = 5;
	} else {
		in_names[0] = s->in_names[0];
		out_names[0] = s->out_names[0];
	}

	uint64_t t0 = os_gettime_ns();
	bool ok = true;
	for (size_t i = 0; i < n_in; i++)
		ok = ok && in_vals[i];
	if (ok)
		ok = ai_session_run(s, n_in, in_names, in_vals, n_out, out_names, outs);
	f->st_inf_ns += os_gettime_ns() - t0;
	*nouts = n_out;

	ai_value_free(in_vals[0]);
	if (m->dec == DEC_RVM) {
		for (int i = 0; i < 4; i++)
			if (in_vals[1 + i] != f->rec[i])
				ai_value_free(in_vals[1 + i]);
		ai_value_free(in_vals[5]);
		if (ok) {
			for (int i = 0; i < 4; i++) {
				ai_value_free(f->rec[i]);
				f->rec[i] = outs[1 + i];
				outs[1 + i] = NULL;
			}
			f->rec_w = iw;
			f->rec_h = ih;
		} else {
			free_rec(f);
		}
	}
	if (!ok)
		return NULL;

	int64_t os[4] = {0};
	size_t nd = 0;
	float *o = ai_tensor_data(outs[0], os, &nd);
	if (!o || nd != 4)
		return NULL;

	if (m->dec == DEC_RVM) {
		*oh = (uint32_t)os[2];
		*ow = (uint32_t)os[3];
		return o;
	}
	/* NHWC outputs */
	const uint32_t H = (uint32_t)os[1], W = (uint32_t)os[2], C = (uint32_t)os[3];
	const size_t n = (size_t)W * H;
	*oh = H;
	*ow = W;
	if (m->dec == DEC_DIRECT && C == 1)
		return o;
	float *p = bmalloc(n * sizeof(float));
	*owned = p;
	for (size_t i = 0; i < n; i++) {
		const float *v = o + i * C;
		switch (m->dec) {
		case DEC_SOFTMAX2:
			p[i] = C >= 2 ? sigmoid(v[1] - v[0]) : sigmoid(v[0]);
			break;
		case DEC_PROB2:
			p[i] = C >= 2 ? v[1] : v[0];
			break;
		case DEC_MULTICLASS: {
			float mx = v[0];
			for (uint32_t c = 1; c < C; c++)
				mx = fmaxf(mx, v[c]);
			float sum = 0.0f, bg = 0.0f;
			for (uint32_t c = 0; c < C; c++) {
				float e = expf(v[c] - mx);
				sum += e;
				if (c == 0)
					bg = e;
			}
			p[i] = 1.0f - bg / sum;
			break;
		}
		default:
			p[i] = v[0];
		}
	}
	return p;
}

static void bg_process(void *param, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride)
{
	struct bg_filter *f = param;
	pthread_mutex_lock(&f->mutex);
	f->cur = f->pending;
	pthread_mutex_unlock(&f->mutex);

	if (!ensure_session(f))
		return;

	uint64_t t0 = os_gettime_ns();
	OrtValue *outs[5] = {0};
	size_t nouts = 0;
	float *owned = NULL;
	uint32_t ow = 0, oh = 0;
	const float *raw = infer(f, rgba, w, h, stride, &ow, &oh, outs, &nouts, &owned);
	if (!raw || !ow || !oh) {
		for (size_t i = 0; i < 5; i++)
			ai_value_free(outs[i]);
		bfree(owned);
		return;
	}

	const size_t n = (size_t)w * h;
	const uint32_t gs = h >= 270 ? 2 : 1;
	size_t need = (n * 3 + ai_fast_guided_work(w, h, gs)) * sizeof(float);
	if (f->img_cap < need) {
		bfree(f->prob);
		f->prob = bmalloc(need);
		f->img_cap = need;
		f->prev_valid = false;
	}
	float *p = f->prob, *prev = p + n, *gray = prev + n, *work = gray + n;
	if (f->st_w != w || f->st_h != h)
		f->prev_valid = false;

	ai_resize_f32(raw, ow, oh, p, w, h);
	for (size_t i = 0; i < 5; i++)
		ai_value_free(outs[i]);
	bfree(owned);

	/* temporal smoothing (exponential, on the probability) */
	const float s = f->cur.smoothing;
	if (f->prev_valid && s > 0.0f) {
		for (size_t i = 0; i < n; i++)
			p[i] = prev[i] * s + p[i] * (1.0f - s);
	}
	memcpy(prev, p, n * sizeof(float));
	f->prev_valid = true;

	/* threshold curve: segmentation models get a steep ramp around the threshold, mattes a gentle one */
	const float th = f->cur.threshold;
	const float k = f->cur.model->matte ? 1.0f : 5.0f;
	for (size_t i = 0; i < n; i++) {
		float v = (p[i] - th) * k + 0.5f;
		p[i] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
	}

	if (f->cur.refine) {
		ai_rgba_to_gray(rgba, w, h, stride, gray);
		int r = (int)lroundf((float)f->cur.refine_radius * (float)h / 360.0f);
		if (r < 1)
			r = 1;
		ai_fast_guided_filter(gray, p, p, w, h, r, 1e-3f, gs, work);
	}

	f->back = grow(f->back, &f->back_cap, n);
	for (size_t i = 0; i < n; i++)
		f->back[i] = (uint8_t)(p[i] * 255.0f + 0.5f);

	uint64_t dt = os_gettime_ns() - t0;
	pthread_mutex_lock(&f->mutex);
	uint8_t *tb = f->ready;
	size_t tc = f->ready_cap;
	f->ready = f->back;
	f->ready_cap = f->back_cap;
	f->back = tb;
	f->back_cap = tc;
	f->ready_w = w;
	f->ready_h = h;
	f->has_ready = true;
	f->last_ms = (double)dt / 1e6;
	const bool log_timing = f->log_timing;
	pthread_mutex_unlock(&f->mutex);

	f->st_total_ns += dt;
	f->st_count++;
	if (dt > f->st_max_ns)
		f->st_max_ns = dt;
	f->st_w = w;
	f->st_h = h;
	uint64_t now = os_gettime_ns();
	if (!f->st_last)
		f->st_last = now;
	if (now - f->st_last >= LOG_INTERVAL_NS) {
		if (log_timing && f->st_count)
			blog(LOG_INFO,
			     "[myobs-ai] '%s': %s on %s, net %ux%u, mask %ux%u: inference %.2f ms avg, total %.2f ms avg "
			     "(%.2f max), %llu masks, %ld frames dropped (%.1fs)",
			     obs_source_get_name(f->context), f->cur.model->id, f->session ? f->session->device : "?",
			     f->st_iw, f->st_ih, w, h, (double)f->st_inf_ns / (double)f->st_count / 1e6,
			     (double)f->st_total_ns / (double)f->st_count / 1e6, (double)f->st_max_ns / 1e6,
			     (unsigned long long)f->st_count, os_atomic_set_long(&f->cap.dropped, 0),
			     (double)(now - f->st_last) / 1e9);
		f->st_inf_ns = f->st_total_ns = f->st_max_ns = f->st_count = 0;
		f->st_last = now;
	}
}

/* ------------------------------------------------------------------------- */

static void load_image(struct bg_filter *f, const char *path)
{
	if (f->image_path && path && strcmp(f->image_path, path) == 0)
		return;
	bfree(f->image_path);
	f->image_path = path && *path ? bstrdup(path) : NULL;

	obs_enter_graphics();
	gs_image_file_ex_free(&f->image);
	obs_leave_graphics();
	f->image_loaded = false;
	if (!f->image_path)
		return;
	gs_image_file_ex_init(&f->image, f->image_path, GS_IMAGE_ALPHA_STRAIGHT);
	obs_enter_graphics();
	gs_image_file_ex_init_texture(&f->image);
	obs_leave_graphics();
	f->image_loaded = f->image.loaded && f->image.texture;
	if (!f->image_loaded)
		blog(LOG_WARNING, "[myobs-ai] '%s': could not load background image %s",
		     obs_source_get_name(f->context), f->image_path);
}

static void bg_update(void *data, obs_data_t *settings)
{
	struct bg_filter *f = data;
	struct params p;
	p.model = find_model(obs_data_get_string(settings, "model"));
	p.gpu = obs_data_get_int(settings, "device") == 0;
	p.adapter = (int)obs_data_get_int(settings, "adapter");
	p.threads = (int)obs_data_get_int(settings, "threads");
	p.threshold = (float)obs_data_get_double(settings, "threshold");
	p.smoothing = (float)obs_data_get_double(settings, "smoothing");
	p.refine = obs_data_get_bool(settings, "refine");
	p.refine_radius = (int)obs_data_get_int(settings, "refine_radius");

	pthread_mutex_lock(&f->mutex);
	f->pending = p;
	f->log_timing = obs_data_get_bool(settings, "log_timing");
	pthread_mutex_unlock(&f->mutex);

	f->mode = (enum bg_mode)obs_data_get_int(settings, "mode");
	f->blur_strength = (int)obs_data_get_int(settings, "blur");
	f->color = (uint32_t)obs_data_get_int(settings, "color");
	f->key_color = (uint32_t)obs_data_get_int(settings, "key_color");
	f->invert = obs_data_get_bool(settings, "invert");
	f->feather = (float)obs_data_get_double(settings, "feather");
	f->proc_height = (int)obs_data_get_int(settings, "proc_height");
	f->every_n = (int)obs_data_get_int(settings, "every_n");
	if (f->every_n < 1)
		f->every_n = 1;
	load_image(f, f->mode == MODE_IMAGE ? obs_data_get_string(settings, "image") : NULL);
}

/* worker thread, hidden for a while: the session and buffers are made again with the next frame. The last mask
 * stays, so a re-shown source is never drawn unmasked while the model loads. */
static void bg_release(void *param)
{
	struct bg_filter *f = param;
	free_rec(f);
	ai_session_destroy(f->session);
	f->session = NULL;
	f->session_failed = false;
	f->prev_valid = false;
	bfree(f->tensor);
	bfree(f->prob);
	bfree(f->back);
	f->tensor = NULL;
	f->prob = NULL;
	f->back = NULL;
	f->tensor_cap = f->img_cap = f->back_cap = 0;
}

static void bg_hide(void *data)
{
	struct bg_filter *f = data;
	ai_capture_hide(&f->cap);
	obs_enter_graphics();
	gs_texrender_destroy(f->blur_a);
	gs_texrender_destroy(f->blur_b);
	f->blur_a = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->blur_b = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	obs_leave_graphics();
}

static void *bg_create(obs_data_t *settings, obs_source_t *source)
{
	struct bg_filter *f = bzalloc(sizeof(*f));
	f->context = source;
	pthread_mutex_init_value(&f->mutex);
	if (pthread_mutex_init(&f->mutex, NULL) != 0) {
		bfree(f);
		return NULL;
	}
	snprintf(f->device, sizeof(f->device), "%s", obs_module_text("AI.Status.Starting"));
	obs_enter_graphics();
	f->blur_a = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->blur_b = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	obs_leave_graphics();
	bg_update(f, settings);
	ai_capture_init(&f->cap, source, bg_process, f, "myobs-ai background");
	ai_capture_set_release(&f->cap, bg_release);
	return f;
}

static void bg_destroy(void *data)
{
	struct bg_filter *f = data;
	ai_capture_free(&f->cap); /* joins the worker */
	free_rec(f);
	ai_session_destroy(f->session);
	obs_enter_graphics();
	gs_texture_destroy(f->mask_tex);
	gs_texrender_destroy(f->blur_a);
	gs_texrender_destroy(f->blur_b);
	gs_image_file_ex_free(&f->image);
	obs_leave_graphics();
	pthread_mutex_destroy(&f->mutex);
	bfree(f->image_path);
	bfree(f->tensor);
	bfree(f->prob);
	bfree(f->back);
	bfree(f->ready);
	bfree(f);
}

static void upload_mask(struct bg_filter *f)
{
	pthread_mutex_lock(&f->mutex);
	if (f->has_ready) {
		if (!f->mask_tex || f->mask_w != f->ready_w || f->mask_h != f->ready_h) {
			gs_texture_destroy(f->mask_tex);
			f->mask_tex = gs_texture_create(f->ready_w, f->ready_h, GS_R8, 1, NULL, GS_DYNAMIC);
			f->mask_w = f->ready_w;
			f->mask_h = f->ready_h;
		}
		if (f->mask_tex)
			gs_texture_set_image(f->mask_tex, f->ready, f->ready_w, false);
		f->has_ready = false;
	}
	pthread_mutex_unlock(&f->mutex);
}

static void set_common(gs_effect_t *e, gs_texture_t *src, struct bg_filter *f)
{
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), src);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "mask"), f->mask_tex);
	float fe = 0.01f + f->feather * 0.49f;
	gs_effect_set_float(gs_effect_get_param_by_name(e, "lo"), 0.5f - fe);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "hi"), 0.5f + fe);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "invert"), f->invert ? 1.0f : 0.0f);
}

static void draw_tech(gs_effect_t *e, const char *tech, uint32_t w, uint32_t h)
{
	gs_technique_t *t = gs_effect_get_technique(e, tech);
	size_t passes = gs_technique_begin(t);
	for (size_t i = 0; i < passes; i++) {
		if (gs_technique_begin_pass(t, i)) {
			gs_draw_sprite(NULL, 0, w, h);
			gs_technique_end_pass(t);
		}
	}
	gs_technique_end(t);
}

/* halo-free background blur: background-weighted downsample, separable gaussian, normalized in the composite */
static gs_texture_t *render_blur(struct bg_filter *f, gs_effect_t *e, gs_texture_t *src, uint32_t cx, uint32_t cy)
{
	float radius = (float)f->blur_strength / 100.0f * (float)cy * 0.08f;
	if (radius < 1.0f)
		radius = 1.0f;
	uint32_t d = 1;
	while (radius / (float)d > 12.0f && d < 32)
		d *= 2;
	uint32_t dw = (cx + d - 1) / d, dh = (cy + d - 1) / d;
	if (dw < 1)
		dw = 1;
	if (dh < 1)
		dh = 1;
	const float step = radius / (float)d / 12.0f;
	struct vec2 texel;

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

	gs_texrender_reset(f->blur_a);
	if (!gs_texrender_begin(f->blur_a, dw, dh)) {
		gs_blend_state_pop();
		return NULL;
	}
	gs_ortho(0.0f, (float)dw, 0.0f, (float)dh, -100.0f, 100.0f);
	set_common(e, src, f);
	draw_tech(e, "Weight", dw, dh);
	gs_texrender_end(f->blur_a);

	gs_texrender_reset(f->blur_b);
	if (gs_texrender_begin(f->blur_b, dw, dh)) {
		gs_ortho(0.0f, (float)dw, 0.0f, (float)dh, -100.0f, 100.0f);
		gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), gs_texrender_get_texture(f->blur_a));
		vec2_set(&texel, step / (float)dw, 0.0f);
		gs_effect_set_vec2(gs_effect_get_param_by_name(e, "texel"), &texel);
		draw_tech(e, "Blur", dw, dh);
		gs_texrender_end(f->blur_b);
	}
	gs_texrender_reset(f->blur_a);
	if (gs_texrender_begin(f->blur_a, dw, dh)) {
		gs_ortho(0.0f, (float)dw, 0.0f, (float)dh, -100.0f, 100.0f);
		gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), gs_texrender_get_texture(f->blur_b));
		vec2_set(&texel, 0.0f, step / (float)dh);
		gs_effect_set_vec2(gs_effect_get_param_by_name(e, "texel"), &texel);
		draw_tech(e, "Blur", dw, dh);
		gs_texrender_end(f->blur_a);
	}
	gs_blend_state_pop();
	return gs_texrender_get_texture(f->blur_a);
}

static void draw_plain(gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(e, "Draw"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
}

static void bg_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(seconds);
	struct bg_filter *f = data;
	f->ticks++; /* capture at most once per video frame (preview + program may render twice) */
}

static void bg_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct bg_filter *f = data;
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

	uint32_t pw, ph;
	ai_capture_size(cx, cy, (uint32_t)f->proc_height, &pw, &ph);
	upload_mask(f);
	const bool feed = f->fed_tick != f->ticks && (f->frames++ % (uint64_t)f->every_n) == 0;
	f->fed_tick = f->ticks;
	gs_texture_t *src = ai_capture_render(&f->cap, cx, cy, pw, ph, feed);
	if (!src)
		return;

	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);

	if (!f->mask_tex) {
		draw_plain(src, cx, cy);
		gs_enable_framebuffer_srgb(prev_srgb);
		return;
	}

	const char *tech = "Remove";
	struct vec4 col;
	switch (f->mode) {
	case MODE_BLUR: {
		gs_texture_t *b = render_blur(f, e, src, cx, cy);
		if (b) {
			gs_effect_set_texture(gs_effect_get_param_by_name(e, "bgtex"), b);
			tech = "BlurComposite";
		}
		break;
	}
	case MODE_IMAGE:
		if (f->image_loaded) {
			float ia = (float)f->image.cx / (float)f->image.cy, ta = (float)cx / (float)cy;
			struct vec4 xf;
			if (ia > ta)
				vec4_set(&xf, ta / ia, 1.0f, (1.0f - ta / ia) * 0.5f, 0.0f);
			else
				vec4_set(&xf, 1.0f, ia / ta, 0.0f, (1.0f - ia / ta) * 0.5f);
			gs_effect_set_vec4(gs_effect_get_param_by_name(e, "uvxf"), &xf);
			gs_effect_set_texture(gs_effect_get_param_by_name(e, "bgtex"), f->image.texture);
			tech = "ImageComposite";
			break;
		}
		/* no image: fall back to the color */
		vec4_from_rgba(&col, f->color);
		gs_effect_set_vec4(gs_effect_get_param_by_name(e, "color"), &col);
		tech = "ColorComposite";
		break;
	case MODE_COLOR:
		vec4_from_rgba(&col, f->color);
		gs_effect_set_vec4(gs_effect_get_param_by_name(e, "color"), &col);
		tech = "ColorComposite";
		break;
	case MODE_GREEN:
		vec4_from_rgba(&col, f->key_color | 0xFF000000);
		gs_effect_set_vec4(gs_effect_get_param_by_name(e, "color"), &col);
		tech = "ColorComposite";
		break;
	case MODE_MASK:
		tech = "Mask";
		break;
	case MODE_REMOVE:
	default:
		break;
	}

	set_common(e, src, f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	draw_tech(e, tech, cx, cy);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
}

static enum gs_color_space bg_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct bg_filter *f = data;
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space =
		obs_source_get_color_space(obs_filter_get_target(f->context), OBS_COUNTOF(spaces), spaces);
	return space == GS_CS_709_EXTENDED ? space : GS_CS_SRGB;
}

/* ------------------------------------------------------------------------- */
/* properties */

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const int mode = (int)obs_data_get_int(settings, "mode");
	obs_property_set_visible(obs_properties_get(props, "blur"), mode == MODE_BLUR);
	obs_property_set_visible(obs_properties_get(props, "color"), mode == MODE_COLOR || mode == MODE_IMAGE);
	obs_property_set_visible(obs_properties_get(props, "image"), mode == MODE_IMAGE);
	obs_property_set_visible(obs_properties_get(props, "key_color"), mode == MODE_GREEN);
	return true;
}

static bool device_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const bool gpu = obs_data_get_int(settings, "device") == 0;
	obs_property_set_visible(obs_properties_get(props, "adapter"), gpu);
	obs_property_set_visible(obs_properties_get(props, "threads"), !gpu);
	return true;
}

static obs_properties_t *bg_properties(void *data)
{
	struct bg_filter *f = data;
	obs_properties_t *props = obs_properties_create();

	if (f) {
		struct dstr st = {0};
		pthread_mutex_lock(&f->mutex);
		dstr_printf(&st, "%s: %s", obs_module_text("AI.Status"), f->device);
		if (f->last_ms > 0.0)
			dstr_catf(&st, ", %.1f ms/mask", f->last_ms);
		pthread_mutex_unlock(&f->mutex);
		obs_properties_add_text(props, "status", st.array, OBS_TEXT_INFO);
		dstr_free(&st);
	}

	obs_property_t *p = obs_properties_add_list(props, "mode", obs_module_text("AIBG.Mode"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AIBG.Mode.Blur"), MODE_BLUR);
	obs_property_list_add_int(p, obs_module_text("AIBG.Mode.Remove"), MODE_REMOVE);
	obs_property_list_add_int(p, obs_module_text("AIBG.Mode.Color"), MODE_COLOR);
	obs_property_list_add_int(p, obs_module_text("AIBG.Mode.Image"), MODE_IMAGE);
	obs_property_list_add_int(p, obs_module_text("AIBG.Mode.Green"), MODE_GREEN);
	obs_property_list_add_int(p, obs_module_text("AIBG.Mode.Mask"), MODE_MASK);
	obs_property_set_modified_callback(p, mode_modified);

	obs_properties_add_int_slider(props, "blur", obs_module_text("AIBG.Blur"), 1, 100, 1);
	obs_properties_add_color_alpha(props, "color", obs_module_text("AIBG.Color"));
	obs_properties_add_path(props, "image", obs_module_text("AIBG.Image"), OBS_PATH_FILE,
				"Images (*.png *.jpg *.jpeg *.bmp *.tga *.webp *.gif);;All files (*.*)", NULL);
	obs_properties_add_color(props, "key_color", obs_module_text("AIBG.KeyColor"));
	obs_properties_add_bool(props, "invert", obs_module_text("AIBG.Invert"));

	p = obs_properties_add_list(props, "model", obs_module_text("AIBG.Model"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	for (size_t i = 0; i < NUM_MODELS; i++)
		obs_property_list_add_string(p, obs_module_text(models[i].text), models[i].id);

	p = obs_properties_add_list(props, "device", obs_module_text("AI.Device"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AI.Device.GPU"), 0);
	obs_property_list_add_int(p, obs_module_text("AI.Device.CPU"), 1);
	obs_property_set_modified_callback(p, device_modified);

	p = obs_properties_add_list(props, "adapter", obs_module_text("AI.Adapter"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AI.Adapter.Auto"), -1);
	for (int i = 0; i < 8; i++) {
		char name[128];
		ai_adapter_name(i, name, sizeof(name));
		if (!name[0])
			break;
		struct dstr s = {0};
		dstr_printf(&s, "%d: %s", i, name);
		obs_property_list_add_int(p, s.array, i);
		dstr_free(&s);
	}
	obs_properties_add_int(props, "threads", obs_module_text("AI.Threads"), 0, 32, 1);

	obs_properties_add_float_slider(props, "threshold", obs_module_text("AIBG.Threshold"), 0.05, 0.95, 0.01);
	obs_properties_add_float_slider(props, "feather", obs_module_text("AIBG.Feather"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, "smoothing", obs_module_text("AIBG.Smoothing"), 0.0, 0.95, 0.01);
	obs_properties_add_bool(props, "refine", obs_module_text("AIBG.Refine"));
	obs_properties_add_int_slider(props, "refine_radius", obs_module_text("AIBG.RefineRadius"), 1, 16, 1);

	p = obs_properties_add_list(props, "proc_height", obs_module_text("AI.ProcHeight"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	static const int heights[] = {144, 216, 288, 360, 432, 540, 720};
	for (size_t i = 0; i < sizeof(heights) / sizeof(heights[0]); i++) {
		char s[16];
		snprintf(s, sizeof(s), "%dp", heights[i]);
		obs_property_list_add_int(p, s, heights[i]);
	}
	obs_properties_add_int_slider(props, "every_n", obs_module_text("AI.EveryN"), 1, 10, 1);
	obs_properties_add_bool(props, "log_timing", obs_module_text("AI.LogTiming"));
	return props;
}

static void bg_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "mode", MODE_BLUR);
	obs_data_set_default_int(settings, "blur", 40);
	obs_data_set_default_int(settings, "color", 0xFF202020);
	obs_data_set_default_int(settings, "key_color", 0x00FF00);
	obs_data_set_default_string(settings, "model", "mediapipe");
	obs_data_set_default_int(settings, "device", 0);
	obs_data_set_default_int(settings, "adapter", -1);
	obs_data_set_default_int(settings, "threads", 0);
	obs_data_set_default_double(settings, "threshold", 0.5);
	obs_data_set_default_double(settings, "feather", 0.2);
	obs_data_set_default_double(settings, "smoothing", 0.5);
	obs_data_set_default_bool(settings, "refine", true);
	obs_data_set_default_int(settings, "refine_radius", 4);
	obs_data_set_default_int(settings, "proc_height", 360);
	obs_data_set_default_int(settings, "every_n", 1);
	obs_data_set_default_bool(settings, "log_timing", false);
}

struct obs_source_info myobs_ai_background_filter = {
	.id = "myobs_ai_background_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = bg_get_name,
	.create = bg_create,
	.destroy = bg_destroy,
	.update = bg_update,
	.get_defaults = bg_defaults,
	.get_properties = bg_properties,
	.video_render = bg_render,
	.hide = bg_hide,
	.video_tick = bg_tick,
	.video_get_color_space = bg_get_color_space,
};
