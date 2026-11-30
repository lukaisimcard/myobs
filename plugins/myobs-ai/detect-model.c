/* AI Detect (myobs): worker thread. Object detection (EdgeYOLO, custom YOLO-style ONNX), face detection (YuNet),
 * class-aware NMS and per-person segmentation crops (MediaPipe selfie segmentation) for precise masks. */

#include <obs-module.h>
#include <util/platform.h>
#include <util/bmem.h>
#include <util/dstr.h>
#include <math.h>
#include <string.h>
#include <stdio.h>

#include "detect-filter.h"
#include "ai-imgproc.h"

char *myobs_ai_find_model(const char *file);

#define LOG_INTERVAL_NS 10000000000ULL
#define SEG_IN 256

const char *const dt_coco_names[DT_NUM_BUILTIN] = {
	"person",        "bicycle",      "car",           "motorcycle",    "airplane",     "bus",
	"train",         "truck",        "boat",          "traffic light", "fire hydrant", "stop sign",
	"parking meter", "bench",        "bird",          "cat",           "dog",          "horse",
	"sheep",         "cow",          "elephant",      "bear",          "zebra",        "giraffe",
	"backpack",      "umbrella",     "handbag",       "tie",           "suitcase",     "frisbee",
	"skis",          "snowboard",    "sports ball",   "kite",          "baseball bat", "baseball glove",
	"skateboard",    "surfboard",    "tennis racket", "bottle",        "wine glass",   "cup",
	"fork",          "knife",        "spoon",         "bowl",          "banana",       "apple",
	"sandwich",      "orange",       "broccoli",      "carrot",        "hot dog",      "pizza",
	"donut",         "cake",         "chair",         "couch",         "potted plant", "bed",
	"dining table",  "toilet",       "tv",            "laptop",        "mouse",        "remote",
	"keyboard",      "cell phone",   "microwave",     "oven",          "toaster",      "sink",
	"refrigerator",  "book",         "clock",         "vase",          "scissors",     "teddy bear",
	"hair drier",    "toothbrush",   "face"};

static const char *model_file(enum dt_model m)
{
	switch (m) {
	case DT_MODEL_SMALL:
		return "edgeyolo_tiny_lrelu_coco_256x416.onnx";
	case DT_MODEL_LARGE:
		return "edgeyolo_tiny_lrelu_coco_736x1280.onnx";
	case DT_MODEL_MEDIUM:
	default:
		return "edgeyolo_tiny_lrelu_coco_480x800.onnx";
	}
}

int dt_model_input_height(enum dt_model m)
{
	switch (m) {
	case DT_MODEL_SMALL:
		return 256;
	case DT_MODEL_LARGE:
		return 736;
	case DT_MODEL_FACES:
		return 360;
	case DT_MODEL_MEDIUM:
	case DT_MODEL_CUSTOM:
	default:
		return 480;
	}
}

const char *dt_class_name(const struct detect_filter *f, int cls)
{
	if (cls == DT_CLASS_FACE && (f->params.model != DT_MODEL_CUSTOM || cls >= f->custom_count))
		return "face";
	if (f->params.model == DT_MODEL_CUSTOM) {
		if (cls >= 0 && cls < f->custom_count)
			return f->custom_names[cls];
		static char buf[DT_MAX_CLASSES][12];
		if (cls >= 0 && cls < DT_MAX_CLASSES) {
			if (!buf[cls][0])
				snprintf(buf[cls], sizeof(buf[cls]), "class %d", cls);
			return buf[cls];
		}
		return "?";
	}
	return cls >= 0 && cls < DT_NUM_BUILTIN ? dt_coco_names[cls] : "?";
}

void dt_load_custom_names(struct detect_filter *f, const char *path)
{
	for (int i = 0; i < f->custom_count; i++)
		bfree(f->custom_names[i]);
	bfree(f->custom_names);
	f->custom_names = NULL;
	f->custom_count = 0;
	if (!path || !*path)
		return;
	char *text = os_quick_read_utf8_file(path);
	if (!text)
		return;
	f->custom_names = bzalloc(sizeof(char *) * DT_MAX_CLASSES);
	char *save = NULL;
	for (char *line = strtok_s(text, "\r\n", &save); line && f->custom_count < DT_MAX_CLASSES;
	     line = strtok_s(NULL, "\r\n", &save)) {
		while (*line == ' ' || *line == '\t')
			line++;
		size_t n = strlen(line);
		while (n && (line[n - 1] == ' ' || line[n - 1] == '\t'))
			line[--n] = 0;
		if (n)
			f->custom_names[f->custom_count++] = bstrdup(line);
	}
	bfree(text);
}

/* ------------------------------------------------------------------------- */
/* sessions */

static void set_device(struct detect_filter *f, const char *text)
{
	pthread_mutex_lock(&f->mutex);
	snprintf(f->device, sizeof(f->device), "%s", text);
	pthread_mutex_unlock(&f->mutex);
}

static int ovi_adapter(void)
{
	struct obs_video_info ovi;
	return obs_get_video_info(&ovi) ? (int)ovi.adapter : 0;
}

static struct ai_session *open_model(struct detect_filter *f, const char *file, bool absolute, bool gpu)
{
	if (!ai_ort_available()) {
		set_device(f, obs_module_text("AI.Status.NoRuntime"));
		return NULL;
	}
	char *path = absolute ? (os_file_exists(file) ? bstrdup(file) : NULL) : myobs_ai_find_model(file);
	if (!path) {
		struct dstr s = {0};
		dstr_printf(&s, "%s: %s", obs_module_text("AI.Status.NoModel"), file);
		set_device(f, s.array);
		dstr_free(&s);
		blog(LOG_WARNING, "[myobs-ai] '%s': model %s not found", obs_source_get_name(f->context), file);
		return NULL;
	}
	uint64_t t0 = os_gettime_ns();
	struct ai_session *s = ai_session_create(path, gpu, ovi_adapter(), 0);
	if (s)
		blog(LOG_INFO, "[myobs-ai] '%s': detection model %s on %s (loaded in %.0f ms)",
		     obs_source_get_name(f->context), path, s->device, (double)(os_gettime_ns() - t0) / 1e6);
	else {
		set_device(f, obs_module_text("AI.Status.Failed"));
		blog(LOG_WARNING, "[myobs-ai] '%s': could not open model %s", obs_source_get_name(f->context), path);
	}
	bfree(path);
	return s;
}

static bool ensure_det(struct detect_filter *f)
{
	struct dt_worker *w = &f->w;
	const struct dt_params *p = &w->p;
	const char *want = p->model == DT_MODEL_CUSTOM ? p->custom_path : model_file(p->model);
	bool same = w->det_model == p->model && w->det_gpu == p->gpu && strcmp(w->det_path, want) == 0;
	if (same && w->det)
		return true;
	if (same && w->det_failed)
		return false;
	ai_session_destroy(w->det);
	w->det = NULL;
	w->det_model = p->model;
	w->det_gpu = p->gpu;
	snprintf(w->det_path, sizeof(w->det_path), "%s", want);
	w->det_failed = true;
	if (!*want) {
		set_device(f, obs_module_text("AIDT.Status.NoCustom"));
		return false;
	}
	w->det = open_model(f, want, p->model == DT_MODEL_CUSTOM, p->gpu);
	if (!w->det || w->det->n_in < 1 || w->det->n_out < 1 || w->det->in_ndim[0] != 4) {
		if (w->det) {
			blog(LOG_WARNING, "[myobs-ai] '%s': %s has an unsupported input (need 1x3xHxW)",
			     obs_source_get_name(f->context), want);
			set_device(f, obs_module_text("AIDT.Status.BadModel"));
		}
		ai_session_destroy(w->det);
		w->det = NULL;
		return false;
	}
	w->det_failed = false;
	set_device(f, w->det->device);
	return true;
}

static bool ensure_simple(struct detect_filter *f, struct ai_session **s, bool *s_gpu, bool *failed, const char *file)
{
	const bool gpu = f->w.p.gpu;
	if (*s && *s_gpu == gpu)
		return true;
	if (!*s && *failed && *s_gpu == gpu)
		return false;
	ai_session_destroy(*s);
	*s_gpu = gpu;
	*failed = true;
	*s = open_model(f, file, false, gpu);
	if (!*s)
		return false;
	*failed = false;
	if (!f->w.det)
		set_device(f, (*s)->device);
	return true;
}

void dt_worker_free(struct detect_filter *f)
{
	ai_session_destroy(f->w.det);
	ai_session_destroy(f->w.face);
	ai_session_destroy(f->w.seg);
	f->w.det = f->w.face = f->w.seg = NULL;
	bfree(f->w.tensor);
	bfree(f->w.tensor2);
	f->w.tensor = f->w.tensor2 = NULL;
}

static float *grow(float *p, size_t *cap, size_t n)
{
	if (*cap >= n)
		return p;
	bfree(p);
	*cap = n;
	return bmalloc(n * sizeof(float));
}

/* ------------------------------------------------------------------------- */
/* preprocessing */

/* letterbox into a W x H planar tensor (top-left aligned, padded with pad), channel order RGB or BGR,
 * value = px * scale. Returns the resize factor (tensor px per capture px). */
static float letterbox(struct detect_filter *f, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride,
		       float *dst, uint32_t W, uint32_t H, bool bgr, float scale, float pad)
{
	float s = fminf((float)W / (float)w, (float)H / (float)h);
	uint32_t nw = (uint32_t)floorf((float)w * s), nh = (uint32_t)floorf((float)h * s);
	if (nw < 1)
		nw = 1;
	if (nh < 1)
		nh = 1;
	if (nw > W)
		nw = W;
	if (nh > H)
		nh = H;
	const size_t plane = (size_t)W * H;
	if (nw == w && nh == h) {
		/* the capture is already at the letterbox size (GPU resize): bytes to planar floats via a table */
		float lut[256];
		for (int i = 0; i < 256; i++)
			lut[i] = (float)i * scale;
		float *d0 = dst + plane * (size_t)(bgr ? 2 : 0), *d1 = dst + plane, *d2 = dst + plane * (size_t)(bgr ? 0 : 2);
		for (uint32_t y = 0; y < H; y++) {
			const size_t o = (size_t)y * W;
			uint32_t x = 0;
			if (y < h) {
				const uint8_t *px = rgba + (size_t)y * stride;
				for (; x < w; x++, px += 4) {
					d0[o + x] = lut[px[0]];
					d1[o + x] = lut[px[1]];
					d2[o + x] = lut[px[2]];
				}
			}
			for (; x < W; x++)
				d0[o + x] = d1[o + x] = d2[o + x] = pad;
		}
		return 1.0f;
	}
	f->w.tensor2 = grow(f->w.tensor2, &f->w.tensor2_cap, (size_t)nw * nh * 3);
	float *tmp = f->w.tensor2;
	ai_rgba_to_tensor(rgba, w, h, stride, tmp, nw, nh, true, scale, 0.0f);
	const size_t splane = (size_t)nw * nh;
	for (int c = 0; c < 3; c++) {
		float *d = dst + plane * (size_t)c;
		const float *sp = tmp + splane * (size_t)(bgr ? 2 - c : c);
		for (uint32_t y = 0; y < H; y++) {
			float *row = d + (size_t)y * W;
			if (y < nh) {
				memcpy(row, sp + (size_t)y * nw, nw * sizeof(float));
				for (uint32_t x = nw; x < W; x++)
					row[x] = pad;
			} else {
				for (uint32_t x = 0; x < W; x++)
					row[x] = pad;
			}
		}
	}
	return (float)nw / (float)w;
}

/* ------------------------------------------------------------------------- */
/* NMS */

static float det_iou(const struct dt_det *a, const struct dt_det *b)
{
	float ix = fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0);
	float iy = fminf(a->y1, b->y1) - fmaxf(a->y0, b->y0);
	if (ix <= 0.0f || iy <= 0.0f)
		return 0.0f;
	float in = ix * iy;
	float u = (a->x1 - a->x0) * (a->y1 - a->y0) + (b->x1 - b->x0) * (b->y1 - b->y0) - in;
	return u > 0.0f ? in / u : 0.0f;
}

#define CAND_MAX 1024

struct cands {
	struct dt_det d[CAND_MAX];
	int n;
};

static void cand_add(struct cands *c, const struct dt_det *d)
{
	if (c->n < CAND_MAX) {
		c->d[c->n++] = *d;
		return;
	}
	int worst = 0;
	for (int k = 1; k < c->n; k++)
		if (c->d[k].score < c->d[worst].score)
			worst = k;
	if (c->d[worst].score < d->score)
		c->d[worst] = *d;
}

static int cmp_score(const void *a, const void *b)
{
	float sa = ((const struct dt_det *)a)->score, sb = ((const struct dt_det *)b)->score;
	return sa < sb ? 1 : (sa > sb ? -1 : 0);
}

/* class-aware greedy NMS, appends the kept boxes to out */
static void nms(struct cands *c, float thr, struct dt_det *out, int *n_out, int max_out)
{
	qsort(c->d, (size_t)c->n, sizeof(struct dt_det), cmp_score);
	static __declspec(thread) bool removed[CAND_MAX];
	memset(removed, 0, sizeof(bool) * (size_t)c->n);
	for (int i = 0; i < c->n && *n_out < max_out; i++) {
		if (removed[i])
			continue;
		out[(*n_out)++] = c->d[i];
		for (int j = i + 1; j < c->n; j++)
			if (!removed[j] && c->d[j].cls == c->d[i].cls && det_iou(&c->d[i], &c->d[j]) > thr)
				removed[j] = true;
	}
}

static bool size_ok(const struct dt_params *p, const struct dt_det *d, uint32_t w, uint32_t h)
{
	if (p->min_size <= 0.0f)
		return true;
	float bw = (d->x1 - d->x0) * (float)w, bh = (d->y1 - d->y0) * (float)h;
	return fmaxf(bw, bh) >= p->min_size * (float)h;
}

/* ------------------------------------------------------------------------- */
/* object models */

static __declspec(thread) struct cands g_cands; /* per worker thread */

static void run_objects(struct detect_filter *f, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride,
			struct cands *c, double *ms_pre, double *ms_inf)
{
	struct dt_worker *wk = &f->w;
	const struct dt_params *p = &wk->p;
	struct ai_session *s = wk->det;
	int64_t ih = s->in_shape[0][2], iw = s->in_shape[0][3];
	if (ih <= 0 || ih > 4096)
		ih = 640;
	if (iw <= 0 || iw > 4096)
		iw = 640;
	const bool custom = p->model == DT_MODEL_CUSTOM;
	const bool bgr = custom ? p->custom_bgr : true;
	const float scale = custom ? p->custom_scale : 1.0f;
	f->model_in_w = (long)iw;
	f->model_in_h = (long)ih;

	uint64_t t0 = os_gettime_ns();
	wk->tensor = grow(wk->tensor, &wk->tensor_cap, (size_t)iw * ih * 3);
	const float sc = letterbox(f, rgba, w, h, stride, wk->tensor, (uint32_t)iw, (uint32_t)ih, bgr, scale,
				   114.0f * scale);
	int64_t shape[4] = {1, 3, ih, iw};
	OrtValue *in = ai_tensor_wrap(wk->tensor, shape, 4);
	uint64_t t1 = os_gettime_ns();
	*ms_pre += (double)(t1 - t0) / 1e6;
	if (!in)
		return;
	const char *in_name = s->in_names[0];
	const char *out_name = s->out_names[0];
	OrtValue *out = NULL;
	bool ok = ai_session_run(s, 1, &in_name, &in, 1, &out_name, &out);
	ai_value_free(in);
	*ms_inf += (double)(os_gettime_ns() - t1) / 1e6;
	if (!ok) {
		ai_value_free(out);
		return;
	}
	int64_t os_[4] = {0};
	size_t nd = 0;
	const float *o = ai_tensor_data(out, os_, &nd);
	if (!o || nd < 2) {
		ai_value_free(out);
		return;
	}
	/* [1, N, 5 + C] (EdgeYOLO / YOLOX / v5: cx cy w h obj cls...) or [1, 4 + C, N] (v8 style, no objectness) */
	int64_t A = nd == 3 ? os_[1] : os_[0], B = nd == 3 ? os_[2] : os_[1];
	bool transposed = false, has_obj = true;
	if (custom && A < B) {
		transposed = true;
		has_obj = false;
	}
	const int64_t N = transposed ? B : A, D = transposed ? A : B;
	const int nc = (int)(D - (has_obj ? 5 : 4));
	if (nc <= 0) {
		ai_value_free(out);
		return;
	}
	const float thr = p->threshold;
	const float inv = 1.0f / sc;
	/* normalized coordinates in some custom exports */
	bool norm = false;
	if (custom) {
		float mx = 0.0f;
		for (int64_t i = 0; i < N && i < 64; i++)
			mx = fmaxf(mx, transposed ? o[2 * N + i] : o[i * D + 2]);
		norm = mx > 0.0f && mx <= 1.01f;
	}
	for (int64_t i = 0; i < N; i++) {
#define AT(k) (transposed ? o[(int64_t)(k) * N + i] : o[i * D + (k)])
		float obj = has_obj ? AT(4) : 1.0f;
		if (obj < thr)
			continue;
		const int base = has_obj ? 5 : 4;
		int best = -1;
		float bs = 0.0f;
		for (int k = 0; k < nc && k < DT_MAX_CLASSES; k++) {
			if (!p->enabled[k])
				continue;
			float v = AT(base + k);
			if (v > bs) {
				bs = v;
				best = k;
			}
		}
		float score = obj * bs;
		if (best < 0 || score < thr)
			continue;
		float cx = AT(0), cy = AT(1), bw = AT(2), bh = AT(3);
#undef AT
		if (norm) {
			cx *= (float)iw;
			bw *= (float)iw;
			cy *= (float)ih;
			bh *= (float)ih;
		}
		struct dt_det d = {0};
		d.x0 = fmaxf(0.0f, (cx - bw * 0.5f) * inv / (float)w);
		d.y0 = fmaxf(0.0f, (cy - bh * 0.5f) * inv / (float)h);
		d.x1 = fminf(1.0f, (cx + bw * 0.5f) * inv / (float)w);
		d.y1 = fminf(1.0f, (cy + bh * 0.5f) * inv / (float)h);
		d.score = score;
		d.cls = best;
		d.seg = -1;
		if (d.x1 <= d.x0 || d.y1 <= d.y0 || !size_ok(p, &d, w, h))
			continue;
		cand_add(c, &d);
	}
	ai_value_free(out);
}

static void run_faces(struct detect_filter *f, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride,
		      struct cands *c, double *ms_pre, double *ms_inf)
{
	struct dt_worker *wk = &f->w;
	struct ai_session *s = wk->face;
	int64_t ih = s->in_shape[0][2] > 0 ? s->in_shape[0][2] : 640, iw = s->in_shape[0][3] > 0 ? s->in_shape[0][3] : 640;
	if (!wk->p.objects) {
		f->model_in_w = (long)iw;
		f->model_in_h = (long)ih;
	}
	uint64_t t0 = os_gettime_ns();
	wk->tensor = grow(wk->tensor, &wk->tensor_cap, (size_t)iw * ih * 3);
	const float sc = letterbox(f, rgba, w, h, stride, wk->tensor, (uint32_t)iw, (uint32_t)ih, true, 1.0f, 0.0f);
	int64_t shape[4] = {1, 3, ih, iw};
	OrtValue *in = ai_tensor_wrap(wk->tensor, shape, 4);
	uint64_t t1 = os_gettime_ns();
	*ms_pre += (double)(t1 - t0) / 1e6;
	if (!in)
		return;
	static const char *names[12] = {"cls_8", "cls_16", "cls_32", "obj_8",  "obj_16",  "obj_32",
					"bbox_8", "bbox_16", "bbox_32", "kps_8", "kps_16", "kps_32"};
	for (int i = 0; i < 12; i++)
		if (ai_session_output_index(s, names[i]) < 0) {
			ai_value_free(in);
			return;
		}
	OrtValue *outs[12] = {0};
	const char *in_name = s->in_names[0];
	bool ok = ai_session_run(s, 1, &in_name, &in, 12, names, outs);
	ai_value_free(in);
	*ms_inf += (double)(os_gettime_ns() - t1) / 1e6;
	const float thr = wk->p.threshold;
	const float inv = 1.0f / sc;
	struct cands *fc = &g_cands;
	fc->n = 0;
	for (int si = 0; ok && si < 3; si++) {
		const int stride_px = 8 << si;
		const int cols = (int)(iw / stride_px), rows = (int)(ih / stride_px);
		int64_t sh[4];
		size_t nd;
		const float *cls = ai_tensor_data(outs[si], sh, &nd);
		const float *obj = ai_tensor_data(outs[3 + si], sh, &nd);
		const float *bb = ai_tensor_data(outs[6 + si], sh, &nd);
		const float *kp = ai_tensor_data(outs[9 + si], sh, &nd);
		if (!cls || !obj || !bb || !kp)
			continue;
		for (int r = 0; r < rows; r++) {
			for (int col = 0; col < cols; col++) {
				const int idx = r * cols + col;
				float cs = fminf(fmaxf(cls[idx], 0.0f), 1.0f), os = fminf(fmaxf(obj[idx], 0.0f), 1.0f);
				float score = sqrtf(cs * os);
				if (score < thr)
					continue;
				float cx = ((float)col + bb[idx * 4 + 0]) * (float)stride_px;
				float cy = ((float)r + bb[idx * 4 + 1]) * (float)stride_px;
				float bw = expf(bb[idx * 4 + 2]) * (float)stride_px;
				float bh = expf(bb[idx * 4 + 3]) * (float)stride_px;
				struct dt_det d = {0};
				d.x0 = fmaxf(0.0f, (cx - bw * 0.5f) * inv / (float)w);
				d.y0 = fmaxf(0.0f, (cy - bh * 0.5f) * inv / (float)h);
				d.x1 = fminf(1.0f, (cx + bw * 0.5f) * inv / (float)w);
				d.y1 = fminf(1.0f, (cy + bh * 0.5f) * inv / (float)h);
				d.score = score;
				d.cls = DT_CLASS_FACE;
				d.seg = -1;
				d.has_kps = true;
				for (int k = 0; k < 5; k++) {
					d.kps[k * 2] = ((kp[idx * 10 + k * 2] + (float)col) * (float)stride_px) * inv / (float)w;
					d.kps[k * 2 + 1] =
						((kp[idx * 10 + k * 2 + 1] + (float)r) * (float)stride_px) * inv / (float)h;
				}
				if (d.x1 <= d.x0 || d.y1 <= d.y0 || !size_ok(&wk->p, &d, w, h))
					continue;
				cand_add(fc, &d);
			}
		}
	}
	for (int i = 0; i < 12; i++)
		ai_value_free(outs[i]);
	/* faces use their own NMS (0.3) and join the candidates already suppressed */
	struct dt_det kept[64];
	int nk = 0;
	nms(fc, 0.3f, kept, &nk, 64);
	for (int i = 0; i < nk; i++)
		cand_add(c, &kept[i]);
}

/* ------------------------------------------------------------------------- */
/* precise person masks: segmentation of a square crop around each (biggest first) person box */

static void sample_crop(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, float x0, float y0, float side,
			float *dst)
{
	const float step = side / (float)SEG_IN;
	for (int y = 0; y < SEG_IN; y++) {
		float sy = y0 + ((float)y + 0.5f) * step - 0.5f;
		int yi = (int)floorf(sy);
		float fy = sy - (float)yi;
		int ya = yi < 0 ? 0 : (yi >= (int)h ? (int)h - 1 : yi);
		int yb = yi + 1 < 0 ? 0 : (yi + 1 >= (int)h ? (int)h - 1 : yi + 1);
		const uint8_t *ra = rgba + (size_t)ya * stride, *rb = rgba + (size_t)yb * stride;
		for (int x = 0; x < SEG_IN; x++) {
			float sx = x0 + ((float)x + 0.5f) * step - 0.5f;
			int xi = (int)floorf(sx);
			float fx = sx - (float)xi;
			int xa = xi < 0 ? 0 : (xi >= (int)w ? (int)w - 1 : xi);
			int xb = xi + 1 < 0 ? 0 : (xi + 1 >= (int)w ? (int)w - 1 : xi + 1);
			float *o = dst + ((size_t)y * SEG_IN + x) * 3;
			for (int c = 0; c < 3; c++) {
				float a = ra[xa * 4 + c] + (ra[xb * 4 + c] - ra[xa * 4 + c]) * fx;
				float b = rb[xa * 4 + c] + (rb[xb * 4 + c] - rb[xa * 4 + c]) * fx;
				o[c] = (a + (b - a) * fy) * (1.0f / 255.0f);
			}
		}
	}
}

static double run_seg(struct detect_filter *f, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride,
		      struct dt_result *r)
{
	struct dt_worker *wk = &f->w;
	r->seg_used = 0;
	if (!wk->p.precise)
		return 0.0;
	if (!ensure_simple(f, &wk->seg, &wk->seg_gpu, &wk->seg_failed, "selfie_segmentation.onnx"))
		return 0.0;
	uint64_t t0 = os_gettime_ns();
	/* persons by area, biggest first */
	int order[DT_MAX_DETS], no = 0;
	for (int i = 0; i < r->n; i++)
		if (r->dets[i].cls == 0)
			order[no++] = i;
	for (int i = 1; i < no; i++) {
		int k = order[i], j = i - 1;
		float ak = (r->dets[k].x1 - r->dets[k].x0) * (r->dets[k].y1 - r->dets[k].y0);
		while (j >= 0 && (r->dets[order[j]].x1 - r->dets[order[j]].x0) * (r->dets[order[j]].y1 - r->dets[order[j]].y0) < ak) {
			order[j + 1] = order[j];
			j--;
		}
		order[j + 1] = k;
	}
	int max = wk->p.precise_max < DT_SEG_TILES ? wk->p.precise_max : DT_SEG_TILES;
	wk->tensor2 = grow(wk->tensor2, &wk->tensor2_cap, (size_t)SEG_IN * SEG_IN * 3);
	for (int oi = 0; oi < no && r->seg_used < max; oi++) {
		struct dt_det *d = &r->dets[order[oi]];
		float bx0 = d->x0 * (float)w, by0 = d->y0 * (float)h, bx1 = d->x1 * (float)w, by1 = d->y1 * (float)h;
		float side = fmaxf(bx1 - bx0, by1 - by0) * 1.15f;
		if (side < 8.0f)
			continue;
		float cx = (bx0 + bx1) * 0.5f, cy = (by0 + by1) * 0.5f;
		float sx0 = cx - side * 0.5f, sy0 = cy - side * 0.5f;
		sample_crop(rgba, w, h, stride, sx0, sy0, side, wk->tensor2);
		int64_t shape[4] = {1, SEG_IN, SEG_IN, 3};
		OrtValue *in = ai_tensor_wrap(wk->tensor2, shape, 4);
		if (!in)
			break;
		const char *in_name = wk->seg->in_names[0], *out_name = wk->seg->out_names[0];
		OrtValue *out = NULL;
		bool ok = ai_session_run(wk->seg, 1, &in_name, &in, 1, &out_name, &out);
		ai_value_free(in);
		int64_t os_[4];
		size_t nd = 0;
		const float *o = ok ? ai_tensor_data(out, os_, &nd) : NULL;
		if (!o || nd != 4 || os_[1] != SEG_IN || os_[2] != SEG_IN) {
			ai_value_free(out);
			break;
		}
		const int C = (int)os_[3];
		const int tile = r->seg_used;
		const size_t rowb = (size_t)DT_SEG_TILES * DT_SEG_TILE;
		double cover = 0.0;
		int cover_n = 0;
		const int tx0 = (int)((bx0 - sx0) / side * DT_SEG_TILE), tx1 = (int)((bx1 - sx0) / side * DT_SEG_TILE);
		const int ty0 = (int)((by0 - sy0) / side * DT_SEG_TILE), ty1 = (int)((by1 - sy0) / side * DT_SEG_TILE);
		for (int y = 0; y < DT_SEG_TILE; y++) {
			uint8_t *dst = r->seg + (size_t)y * rowb + (size_t)tile * DT_SEG_TILE;
			for (int x = 0; x < DT_SEG_TILE; x++) {
				float s = 0.0f;
				for (int dy = 0; dy < 2; dy++)
					for (int dx = 0; dx < 2; dx++)
						s += o[(((size_t)(y * 2 + dy)) * SEG_IN + (size_t)(x * 2 + dx)) * C];
				s *= 0.25f;
				s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
				dst[x] = (uint8_t)(s * 255.0f + 0.5f);
				if (x >= tx0 && x < tx1 && y >= ty0 && y < ty1) {
					cover += s;
					cover_n++;
				}
			}
		}
		ai_value_free(out);
		/* the segmenter missed this person (small, occluded, motion blur): a person fills a good part of
		 * its box, otherwise keep the plain box shape so nothing leaks */
		if (cover_n == 0 || cover / (double)cover_n < 0.25)
			continue;
		/* crop rectangle in box units */
		const float bw = bx1 - bx0, bh = by1 - by0;
		d->seg = tile;
		d->crop[0] = (sx0 - bx0) / bw;
		d->crop[1] = (sy0 - by0) / bh;
		d->crop[2] = (sx0 + side - bx0) / bw;
		d->crop[3] = (sy0 + side - by0) / bh;
		r->seg_used++;
	}
	return (double)(os_gettime_ns() - t0) / 1e6;
}

/* ------------------------------------------------------------------------- */

void dt_worker_process(void *param, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride)
{
	struct detect_filter *f = param;
	struct dt_worker *wk = &f->w;
	pthread_mutex_lock(&f->mutex);
	wk->p = f->params;
	bool log_timing = f->log_timing;
	pthread_mutex_unlock(&f->mutex);
	const struct dt_params *p = &wk->p;

	uint64_t t0 = os_gettime_ns();
	double ms_pre = 0.0, ms_inf = 0.0;
	static __declspec(thread) struct cands c;
	c.n = 0;
	bool any = false;
	if (p->objects && ensure_det(f)) {
		run_objects(f, rgba, w, h, stride, &c, &ms_pre, &ms_inf);
		any = true;
	}
	if (p->faces && ensure_simple(f, &wk->face, &wk->face_gpu, &wk->face_failed, "face_detection_yunet_2023mar.onnx")) {
		run_faces(f, rgba, w, h, stride, &c, &ms_pre, &ms_inf);
		any = true;
	}
	if (!any)
		return;
	uint64_t t1 = os_gettime_ns();
	struct dt_result *r = &f->res[1];
	r->n = 0;
	nms(&c, p->nms, r->dets, &r->n, DT_MAX_DETS);
	r->cap_w = w;
	r->cap_h = h;
	double ms_post = (double)(os_gettime_ns() - t1) / 1e6;
	double ms_seg = run_seg(f, rgba, w, h, stride, r);
	double total = (double)(os_gettime_ns() - t0) / 1e6;
	r->ms_pre = ms_pre;
	r->ms_inf = ms_inf;
	r->ms_post = ms_post;
	r->ms_seg = ms_seg;
	r->ms_total = total;

	uint64_t now = os_gettime_ns();
	pthread_mutex_lock(&f->mutex);
	struct dt_result tmp = f->res[0];
	f->res[0] = f->res[1];
	f->res[1] = tmp;
	f->has_ready = true;
	f->res_serial++;
	/* the first run includes model load and DirectML warm-up: keep it out of the timing stats */
	const bool warmup = total > 500.0 && (f->res_serial <= 2 || total > 20.0 * (f->avg_total > 0.0 ? f->avg_total : 1e9));
	if (!warmup) {
		f->st_pre += ms_pre;
		f->st_inf += ms_inf;
		f->st_post += ms_post;
		f->st_seg += ms_seg;
		f->st_total += total;
		if (total > f->st_max)
			f->st_max = total;
		f->st_count++;
		f->avg_total = f->avg_total <= 0.0 ? total : f->avg_total * 0.9 + total * 0.1;
	}
	f->st_window_count++;
	if (!f->st_last_ns)
		f->st_last_ns = now;
	bool flush = now - f->st_last_ns >= 2000000000ULL;
	double secs = (double)(now - f->st_last_ns) / 1e9;
	if (flush) {
		f->st_fps = (double)f->st_window_count / secs;
		f->st_window_count = 0;
		f->st_dropped = os_atomic_set_long(&f->cap.dropped, 0);
		f->st_last_ns = now;
	}
	pthread_mutex_unlock(&f->mutex);

	static __declspec(thread) uint64_t last_log;
	if (!last_log)
		last_log = now;
	if (now - last_log >= LOG_INTERVAL_NS) {
		pthread_mutex_lock(&f->mutex);
		uint64_t n = f->st_count;
		if (log_timing && n)
			blog(LOG_INFO,
			     "[myobs-ai] '%s': detect on %s, capture %ux%u: preprocess %.2f ms, inference %.2f ms, "
			     "nms %.2f ms, segmentation %.2f ms, total %.2f ms avg (%.2f max), %.1f detections/s, %d objects",
			     obs_source_get_name(f->context), f->device, w, h, f->st_pre / (double)n, f->st_inf / (double)n,
			     f->st_post / (double)n, f->st_seg / (double)n, f->st_total / (double)n, f->st_max, f->st_fps,
			     f->res[0].n);
		f->st_pre = f->st_inf = f->st_post = f->st_seg = f->st_total = f->st_max = 0.0;
		f->st_count = 0;
		pthread_mutex_unlock(&f->mutex);
		last_log = now;
	}
}
