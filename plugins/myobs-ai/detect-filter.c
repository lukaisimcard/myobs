/* AI Detect (myobs): object / face detection with tracking, overlays, masks, follow cam, zones and triggers.
 *
 * Models: EdgeYOLO tiny (COCO 80 classes, Apache-2.0) at three input sizes, YuNet faces (MIT), or a custom
 * YOLO-style ONNX file; ONNX Runtime on DirectML (GPU) or CPU in a worker thread fed from an async GPU readback.
 * Detections run every N frames; a SORT tracker (Kalman + Hungarian, detect-sort.c) predicts the boxes on every
 * video tick in between and gives them stable IDs. Outputs: overlay drawing, masks, follow-cam crop, zone rules
 * (scene switch, show/hide, recording, replay clip, signal), a JSON file, proc "get_detections" and signals. */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <math.h>
#include <string.h>
#include <ctype.h>

#include "detect-filter.h"

gs_effect_t *myobs_ai_detect_effect(void);

#define S(x) obs_module_text(x)

static const char *dt_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return S("AIDT.Name");
}

/* ------------------------------------------------------------------------- */
/* class presets */

static const int preset_people[] = {0};
static const int preset_animals[] = {14, 15, 16, 17, 18, 19, 20, 21, 22, 23};
static const int preset_vehicles[] = {1, 2, 3, 4, 5, 6, 7, 8};
static const int preset_faces[] = {DT_CLASS_FACE};

static void cls_key(char *buf, size_t n, int i)
{
	snprintf(buf, n, "cls_%d", i);
}

static void col_key(char *buf, size_t n, int i)
{
	snprintf(buf, n, "col_%d", i);
}

/* ------------------------------------------------------------------------- */
/* settings */

static void parse_custom_classes(const char *s, uint8_t *enabled)
{
	if (!s || !*s) {
		memset(enabled, 1, DT_MAX_CLASSES);
		return;
	}
	memset(enabled, 0, DT_MAX_CLASSES);
	while (*s) {
		while (*s && !isdigit((unsigned char)*s))
			s++;
		if (!*s)
			break;
		int a = atoi(s), b = a;
		while (isdigit((unsigned char)*s))
			s++;
		while (*s == ' ')
			s++;
		if (*s == '-') {
			s++;
			while (*s == ' ')
				s++;
			if (isdigit((unsigned char)*s)) {
				b = atoi(s);
				while (isdigit((unsigned char)*s))
					s++;
			}
		}
		for (int i = a; i <= b && i < DT_MAX_CLASSES; i++)
			if (i >= 0)
				enabled[i] = 1;
	}
}

static void load_sticker(struct detect_filter *f, const char *path)
{
	if ((f->sticker_path && path && strcmp(f->sticker_path, path) == 0) || (!f->sticker_path && (!path || !*path)))
		return;
	bfree(f->sticker_path);
	f->sticker_path = path && *path ? bstrdup(path) : NULL;
	obs_enter_graphics();
	gs_image_file_ex_free(&f->sticker);
	obs_leave_graphics();
	f->sticker_loaded = false;
	if (!f->sticker_path)
		return;
	gs_image_file_ex_init(&f->sticker, f->sticker_path, GS_IMAGE_ALPHA_STRAIGHT);
	obs_enter_graphics();
	gs_image_file_ex_init_texture(&f->sticker);
	obs_leave_graphics();
	f->sticker_loaded = f->sticker.loaded && f->sticker.texture;
	if (!f->sticker_loaded)
		blog(LOG_WARNING, "[myobs-ai] '%s': could not load sticker %s", obs_source_get_name(f->context),
		     f->sticker_path);
}

static void dt_update(void *data, obs_data_t *s)
{
	struct detect_filter *f = data;
	struct dt_params *p = bzalloc(sizeof(*p));
	p->model = (enum dt_model)obs_data_get_int(s, "model");
	snprintf(p->custom_path, sizeof(p->custom_path), "%s", obs_data_get_string(s, "custom_path"));
	p->custom_bgr = !obs_data_get_bool(s, "custom_rgb");
	p->custom_scale = obs_data_get_int(s, "custom_range") == 1 ? 1.0f / 255.0f : 1.0f;
	p->gpu = obs_data_get_int(s, "device") == 0;
	p->threshold = (float)obs_data_get_double(s, "threshold");
	p->nms = (float)obs_data_get_double(s, "nms");
	p->min_size = (float)obs_data_get_double(s, "min_size") / 100.0f;
	bool any_coco = false;
	if (p->model == DT_MODEL_CUSTOM) {
		parse_custom_classes(obs_data_get_string(s, "custom_classes"), p->enabled);
		p->objects = true;
		p->faces = false;
	} else {
		char k[32];
		for (int i = 0; i < DT_NUM_BUILTIN; i++) {
			cls_key(k, sizeof(k), i);
			p->enabled[i] = obs_data_get_bool(s, k) ? 1 : 0;
			if (i < DT_NUM_COCO && p->enabled[i])
				any_coco = true;
		}
		if (p->model == DT_MODEL_FACES) {
			p->objects = false;
			p->faces = true;
			p->enabled[DT_CLASS_FACE] = 1;
		} else {
			p->objects = any_coco;
			p->faces = p->enabled[DT_CLASS_FACE] != 0;
		}
	}
	f->mask_mode = (enum dt_mask)obs_data_get_int(s, "mask_mode");
	p->precise = obs_data_get_bool(s, "precise") && f->mask_mode != DT_MASK_NONE && f->mask_mode != DT_MASK_STICKER &&
		     p->model != DT_MODEL_CUSTOM && p->model != DT_MODEL_FACES && p->enabled[0];
	p->precise_max = (int)obs_data_get_int(s, "precise_max");

	const bool model_changed = p->model != f->params.model;
	pthread_mutex_lock(&f->mutex);
	f->params = *p;
	f->log_timing = obs_data_get_bool(s, "log_timing");
	pthread_mutex_unlock(&f->mutex);
	bfree(p);
	if (model_changed)
		sort_reset(&f->tracker);

	dt_load_custom_names(f, f->params.model == DT_MODEL_CUSTOM ? obs_data_get_string(s, "custom_names") : NULL);

	f->every_n = (int)obs_data_get_int(s, "every_n");
	if (f->every_n < 1)
		f->every_n = 1;
	f->proc_height = (int)obs_data_get_int(s, "proc_height");

	f->tracker_on = obs_data_get_bool(s, "tracker");
	f->min_hits = (int)obs_data_get_int(s, "min_hits");
	f->max_lost = (float)obs_data_get_double(s, "max_lost");
	f->tracker.min_hits = f->tracker_on ? (f->min_hits < 1 ? 1 : f->min_hits) : 1;
	f->tracker.max_lost = f->tracker_on ? f->max_lost : 0.0f;
	f->tracker.iou_min = (float)obs_data_get_double(s, "track_iou");

	f->show_boxes = obs_data_get_bool(s, "show_boxes");
	f->thickness = (int)obs_data_get_int(s, "thickness");
	f->corner_style = (int)obs_data_get_int(s, "corner_style");
	f->roundness = (float)obs_data_get_double(s, "roundness") / 100.0f;
	f->fill_alpha = (float)obs_data_get_double(s, "fill_alpha") / 100.0f;
	f->color_by = (enum dt_color_by)obs_data_get_int(s, "color_by");
	f->single_color = (uint32_t)obs_data_get_int(s, "single_color");
	f->show_labels = obs_data_get_bool(s, "show_labels");
	f->label_class = obs_data_get_bool(s, "label_class");
	f->label_conf = obs_data_get_bool(s, "label_conf");
	f->label_id = obs_data_get_bool(s, "label_id");
	f->label_size = (float)obs_data_get_double(s, "label_size");
	f->show_trails = obs_data_get_bool(s, "show_trails");
	f->trail_len = (float)obs_data_get_double(s, "trail_len");
	f->show_count = obs_data_get_bool(s, "show_count");
	f->count_pos = (int)obs_data_get_int(s, "count_pos");
	f->show_kps = obs_data_get_bool(s, "show_kps");
	f->show_colors = obs_data_get_bool(s, "show_colors");
	for (int i = 0; i < DT_NUM_BUILTIN; i++) {
		char k[32];
		col_key(k, sizeof(k), i);
		f->class_color[i] = (uint32_t)obs_data_get_int(s, k);
	}

	f->mask_shape = (enum dt_shape)obs_data_get_int(s, "mask_shape");
	f->mask_invert = obs_data_get_bool(s, "mask_invert");
	f->mask_expand = (float)obs_data_get_double(s, "mask_expand") / 100.0f;
	f->mask_feather = (float)obs_data_get_double(s, "mask_feather") / 100.0f;
	f->blur_strength = (int)obs_data_get_int(s, "blur");
	f->pixel_size = (int)obs_data_get_int(s, "pixel_size");
	f->mask_color = (uint32_t)obs_data_get_int(s, "mask_color");
	f->sticker_scale = (float)obs_data_get_double(s, "sticker_scale") / 100.0f;
	load_sticker(f, f->mask_mode == DT_MASK_STICKER ? obs_data_get_string(s, "sticker_path") : NULL);

	const bool follow = obs_data_get_bool(s, "follow");
	if (follow && !f->follow)
		f->cam_valid = false;
	f->follow = follow;
	f->target_mode = (enum dt_target)obs_data_get_int(s, "target_mode");
	f->target_id = (int)obs_data_get_int(s, "target_id");
	f->target_cls = (int)obs_data_get_int(s, "target_cls");
	f->obj_size = (float)obs_data_get_double(s, "obj_size") / 100.0f;
	if (f->obj_size < 0.05f)
		f->obj_size = 0.05f;
	f->padding = (float)obs_data_get_double(s, "padding") / 100.0f;
	f->max_zoom = (float)obs_data_get_double(s, "max_zoom");
	if (f->max_zoom < 1.0f)
		f->max_zoom = 1.0f;
	f->smoothing = (float)obs_data_get_double(s, "smoothing");
	f->dead_zone = (float)obs_data_get_double(s, "dead_zone") / 100.0f;
	f->zoom_out_lost = obs_data_get_bool(s, "zoom_out_lost");
	f->hold = (float)obs_data_get_double(s, "hold");

	for (int z = 0; z < DT_NUM_ZONES; z++) {
		char k[32];
		struct dt_zone *zn = &f->zones[z];
#define ZK(n) (snprintf(k, sizeof(k), "z%d_" n, z + 1), k)
		zn->enabled = obs_data_get_bool(s, ZK("enabled"));
		zn->show = obs_data_get_bool(s, ZK("show"));
		snprintf(zn->name, sizeof(zn->name), "%s", obs_data_get_string(s, ZK("name")));
		zn->x = (float)obs_data_get_double(s, ZK("x")) / 100.0f;
		zn->y = (float)obs_data_get_double(s, ZK("y")) / 100.0f;
		zn->w = (float)obs_data_get_double(s, ZK("w")) / 100.0f;
		zn->h = (float)obs_data_get_double(s, ZK("h")) / 100.0f;
		zn->color = (uint32_t)obs_data_get_int(s, ZK("color"));
#undef ZK
	}
	for (int r = 0; r < DT_NUM_RULES; r++) {
		char k[32];
		struct dt_rule *ru = &f->rules[r];
#define RK(n) (snprintf(k, sizeof(k), "r%d_" n, r + 1), k)
		bool en = obs_data_get_bool(s, RK("enabled"));
		if (en && !ru->enabled)
			ru->prev_cond = true; /* a count rule that is already true does not fire right away */
		ru->enabled = en;
		ru->zone = (int)obs_data_get_int(s, RK("zone"));
		ru->cls = (int)obs_data_get_int(s, RK("class"));
		ru->event = (enum dt_event)obs_data_get_int(s, RK("event"));
		ru->n = (int)obs_data_get_int(s, RK("n"));
		ru->action = (enum dt_action)obs_data_get_int(s, RK("action"));
		snprintf(ru->target, sizeof(ru->target), "%s", obs_data_get_string(s, RK("target")));
		ru->cooldown = (float)obs_data_get_double(s, RK("cooldown"));
#undef RK
	}

	f->json_on = obs_data_get_bool(s, "json_on");
	bfree(f->json_path);
	const char *jp = obs_data_get_string(s, "json_path");
	f->json_path = jp && *jp ? bstrdup(jp) : NULL;
	f->json_interval = (float)obs_data_get_double(s, "json_interval");
	f->emit_signal = obs_data_get_bool(s, "emit_signal");
}

/* ------------------------------------------------------------------------- */
/* lifecycle */

static void lock_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *key, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(key);
	struct detect_filter *f = data;
	if (!pressed)
		return;
	f->locked = !f->locked;
	blog(LOG_INFO, "[myobs-ai] '%s': follow cam %s", obs_source_get_name(f->context), f->locked ? "locked" : "unlocked");
}

static void dt_release(void *param);

static void *dt_create(obs_data_t *settings, obs_source_t *source)
{
	struct detect_filter *f = bzalloc(sizeof(*f));
	f->context = source;
	pthread_mutex_init_value(&f->mutex);
	pthread_mutex_init_value(&f->json_mutex);
	if (pthread_mutex_init(&f->mutex, NULL) != 0 || pthread_mutex_init(&f->json_mutex, NULL) != 0) {
		bfree(f);
		return NULL;
	}
	const size_t seg_bytes = (size_t)DT_SEG_TILES * DT_SEG_TILE * DT_SEG_TILE;
	f->res[0].seg = bzalloc(seg_bytes);
	f->res[1].seg = bzalloc(seg_bytes);
	f->seg_copy = bzalloc(seg_bytes);
	snprintf(f->device, sizeof(f->device), "%s", S("AI.Status.Starting"));
	sort_init(&f->tracker);
	f->params.model = (enum dt_model)-1;
	f->effect = myobs_ai_detect_effect();

	obs_enter_graphics();
	f->mask_rt = gs_texrender_create(GS_R8, GS_ZS_NONE);
	f->blur_a = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->blur_b = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->comp_rt = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->font_ok = ai_font_init(&f->font, "Segoe UI Semibold", 48, false);
	obs_leave_graphics();

	dt_update(f, settings);
	dt_output_register(f);
	f->hotkey = obs_hotkey_register_source(source, "myobs_ai_detect_lock", S("AIDT.LockHotkey"), lock_hotkey, f);
	ai_capture_init(&f->cap, source, dt_worker_process, f, "myobs-ai detect");
	ai_capture_set_release(&f->cap, dt_release);
	return f;
}

/* worker thread, hidden for a while: sessions and tensors are made again with the next frame */
static void dt_release(void *param)
{
	struct detect_filter *f = param;
	dt_worker_free(f);
	f->w.tensor_cap = f->w.tensor2_cap = 0;
}

static void dt_release_rt(gs_texrender_t **tr, enum gs_color_format format)
{
	gs_texrender_destroy(*tr);
	*tr = gs_texrender_create(format, GS_ZS_NONE);
}

static void dt_hide(void *data)
{
	struct detect_filter *f = data;
	ai_capture_hide(&f->cap);
	obs_enter_graphics();
	dt_release_rt(&f->mask_rt, GS_R8);
	dt_release_rt(&f->blur_a, GS_RGBA);
	dt_release_rt(&f->blur_b, GS_RGBA);
	dt_release_rt(&f->comp_rt, GS_RGBA);
	obs_leave_graphics();
}

static void dt_destroy(void *data)
{
	struct detect_filter *f = data;
	if (f->hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(f->hotkey);
	ai_capture_free(&f->cap); /* joins the worker */
	dt_worker_free(f);
	obs_enter_graphics();
	dt_render_free(f);
	gs_image_file_ex_free(&f->sticker);
	obs_leave_graphics();
	dt_load_custom_names(f, NULL);
	pthread_mutex_destroy(&f->mutex);
	pthread_mutex_destroy(&f->json_mutex);
	dstr_free(&f->json);
	bfree(f->res[0].seg);
	bfree(f->res[1].seg);
	bfree(f->seg_copy);
	bfree(f->sticker_path);
	bfree(f->json_path);
	bfree(f);
}

/* ------------------------------------------------------------------------- */
/* follow cam (same framing model as AI Face Framing: target crop, dead zone, exponential smoothing, hold) */

static void track_px_box(const struct detect_filter *f, const struct sort_track *t, float *x0, float *y0, float *x1,
			 float *y1)
{
	sort_track_box(t, x0, y0, x1, y1);
	*x0 *= (float)f->src_w;
	*x1 *= (float)f->src_w;
	*y0 *= (float)f->src_h;
	*y1 *= (float)f->src_h;
}

static float track_area(const struct sort_track *t)
{
	return t->kf[2].x * t->kf[3].x;
}

static const struct sort_track *find_track(const struct detect_filter *f, int id)
{
	for (int i = 0; i < f->tracker.n; i++)
		if (f->tracker.tracks[i].id == id && dt_track_visible(f, &f->tracker.tracks[i]))
			return &f->tracker.tracks[i];
	return NULL;
}

static const struct sort_track *pick_target(struct detect_filter *f)
{
	const struct sort_track *cur = f->follow_id ? find_track(f, f->follow_id) : NULL;
	const struct sort_track *best = NULL;
	float best_v = 0.0f;
	for (int i = 0; i < f->tracker.n; i++) {
		const struct sort_track *t = &f->tracker.tracks[i];
		if (!dt_track_visible(f, t))
			continue;
		float v;
		switch (f->target_mode) {
		case DT_TARGET_OLDEST:
			v = t->age;
			break;
		case DT_TARGET_CENTER: {
			float dx = t->kf[0].x - 0.5f, dy = t->kf[1].x - 0.5f;
			v = -(dx * dx + dy * dy);
			break;
		}
		case DT_TARGET_ID:
			v = t->id == f->target_id ? 1.0f : -1e9f;
			break;
		case DT_TARGET_CLASS:
			v = t->cls == f->target_cls ? track_area(t) : -1e9f;
			break;
		case DT_TARGET_BIGGEST:
		default:
			v = track_area(t);
			break;
		}
		if (v <= -1e8f)
			continue;
		if (!best || v > best_v) {
			best = t;
			best_v = v;
		}
	}
	if (f->target_mode == DT_TARGET_ID)
		return best;
	/* stay on the current target unless the best is clearly better */
	if (cur && best && cur != best) {
		bool keep = false;
		switch (f->target_mode) {
		case DT_TARGET_OLDEST:
			keep = true;
			break;
		case DT_TARGET_CENTER: {
			float dx = cur->kf[0].x - 0.5f, dy = cur->kf[1].x - 0.5f;
			keep = -(dx * dx + dy * dy) > best_v - 0.01f;
			break;
		}
		case DT_TARGET_CLASS:
			keep = cur->cls == f->target_cls && track_area(cur) * 1.4f > best_v;
			break;
		default:
			keep = track_area(cur) * 1.4f > best_v;
			break;
		}
		if (keep)
			best = cur;
	}
	return best;
}

static void follow_tick(struct detect_filter *f, float seconds)
{
	const float W = (float)f->src_w, H = (float)f->src_h, aspect = W / H;
	if (!f->cam_valid) {
		f->cam_x = f->tgt_x = 0.0f;
		f->cam_y = f->tgt_y = 0.0f;
		f->cam_w = f->tgt_w = W;
		f->cam_h = f->tgt_h = H;
		f->cam_valid = true;
		f->lost_for = 0.0f;
	}
	if (!f->locked) {
		bool found = false;
		float ux0 = 0, uy0 = 0, ux1 = 0, uy1 = 0, obj_h = 0;
		if (f->target_mode == DT_TARGET_ALL) {
			int n = 0;
			float sum_h = 0.0f;
			for (int i = 0; i < f->tracker.n; i++) {
				const struct sort_track *t = &f->tracker.tracks[i];
				if (!dt_track_visible(f, t))
					continue;
				float x0, y0, x1, y1;
				track_px_box(f, t, &x0, &y0, &x1, &y1);
				if (!n) {
					ux0 = x0;
					uy0 = y0;
					ux1 = x1;
					uy1 = y1;
				} else {
					ux0 = fminf(ux0, x0);
					uy0 = fminf(uy0, y0);
					ux1 = fmaxf(ux1, x1);
					uy1 = fmaxf(uy1, y1);
				}
				sum_h += y1 - y0;
				n++;
			}
			found = n > 0;
			obj_h = n ? sum_h / (float)n : 0.0f;
		} else {
			const struct sort_track *t = pick_target(f);
			f->follow_id = t ? t->id : 0;
			if (t) {
				track_px_box(f, t, &ux0, &uy0, &ux1, &uy1);
				obj_h = uy1 - uy0;
				found = true;
			}
		}
		if (found) {
			f->lost_for = 0.0f;
			float bw = ux1 - ux0, bh = uy1 - uy0;
			float ch = obj_h / f->obj_size;
			float need_h = bh * (1.0f + 2.0f * f->padding), need_w = bw * (1.0f + 2.0f * f->padding);
			if (need_h > ch)
				ch = need_h;
			if (need_w / aspect > ch)
				ch = need_w / aspect;
			float min_h = H / f->max_zoom;
			if (ch < min_h)
				ch = min_h;
			if (ch > H)
				ch = H;
			float cw = ch * aspect;
			float x = (ux0 + ux1) * 0.5f - cw * 0.5f, y = (uy0 + uy1) * 0.5f - ch * 0.5f;
			x = fminf(fmaxf(x, 0.0f), W - cw);
			y = fminf(fmaxf(y, 0.0f), H - ch);
			float dz = f->dead_zone;
			bool moved = fabsf((x + cw * 0.5f) - (f->tgt_x + f->tgt_w * 0.5f)) > dz * f->tgt_w ||
				     fabsf((y + ch * 0.5f) - (f->tgt_y + f->tgt_h * 0.5f)) > dz * f->tgt_h ||
				     fabsf(ch - f->tgt_h) > dz * 2.0f * f->tgt_h;
			if (moved) {
				f->tgt_x = x;
				f->tgt_y = y;
				f->tgt_w = cw;
				f->tgt_h = ch;
			}
		} else {
			f->lost_for += seconds;
			if (f->zoom_out_lost && f->lost_for >= f->hold) {
				f->tgt_x = f->tgt_y = 0.0f;
				f->tgt_w = W;
				f->tgt_h = H;
			}
		}
	}
	float k = f->smoothing <= 0.001f ? 1.0f : 1.0f - expf(-seconds / f->smoothing);
	f->cam_x += (f->tgt_x - f->cam_x) * k;
	f->cam_y += (f->tgt_y - f->cam_y) * k;
	f->cam_w += (f->tgt_w - f->cam_w) * k;
	f->cam_h += (f->tgt_h - f->cam_h) * k;
}

/* ------------------------------------------------------------------------- */
/* tick / render */

static void dt_tick(void *data, float seconds)
{
	struct detect_filter *f = data;
	f->ticks++;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t w = target ? obs_source_get_base_width(target) : 0, h = target ? obs_source_get_base_height(target) : 0;
	if (!w || !h)
		return;
	if (w != f->src_w || h != f->src_h) {
		f->src_w = w;
		f->src_h = h;
		f->cam_valid = false;
	}

	static struct dt_det dets[DT_MAX_DETS];
	int n = 0;
	bool fresh = false;
	pthread_mutex_lock(&f->mutex);
	if (f->has_ready) {
		f->has_ready = false;
		fresh = true;
		n = f->res[0].n;
		memcpy(dets, f->res[0].dets, sizeof(struct dt_det) * (size_t)n);
		if (f->res[0].seg_used > 0) {
			memcpy(f->seg_copy, f->res[0].seg, (size_t)DT_SEG_TILES * DT_SEG_TILE * DT_SEG_TILE);
			f->seg_dirty = true;
		}
		f->last_n = n;
		f->last_cap_w = f->res[0].cap_w;
		f->last_cap_h = f->res[0].cap_h;
	}
	pthread_mutex_unlock(&f->mutex);

	sort_predict(&f->tracker, seconds);
	if (fresh) {
		struct sort_box boxes[DT_MAX_DETS];
		for (int i = 0; i < n; i++) {
			boxes[i].x0 = dets[i].x0;
			boxes[i].y0 = dets[i].y0;
			boxes[i].x1 = dets[i].x1;
			boxes[i].y1 = dets[i].y1;
			boxes[i].score = dets[i].score;
			boxes[i].cls = dets[i].cls;
		}
		sort_update(&f->tracker, boxes, n);
		for (int i = 0; i < f->tracker.n; i++) {
			struct sort_track *t = &f->tracker.tracks[i];
			if (t->det < 0 || t->det >= n) {
				t->seg = -1;
				continue;
			}
			const struct dt_det *d = &dets[t->det];
			t->seg = d->seg;
			memcpy(t->crop, d->crop, sizeof(t->crop));
			t->has_kps = d->has_kps;
			if (d->has_kps)
				memcpy(t->kps, d->kps, sizeof(t->kps));
			if (!f->tracker_on) {
				/* raw detections: the box is the measurement, no motion model */
				const float z[4] = {(d->x0 + d->x1) * 0.5f, (d->y0 + d->y1) * 0.5f, d->x1 - d->x0, d->y1 - d->y0};
				for (int c = 0; c < 4; c++) {
					t->kf[c].x = z[c];
					t->kf[c].v = 0.0f;
				}
			}
		}
	}
	/* trails, sampled at 30 Hz */
	for (int i = 0; i < f->tracker.n; i++) {
		struct sort_track *t = &f->tracker.tracks[i];
		t->trail_t += seconds;
		if (t->trail_n == 0 || t->trail_t >= 1.0f / 30.0f) {
			t->trail_t = 0.0f;
			t->trail_head = (t->trail_head + 1) % SORT_TRAIL;
			t->trail_x[t->trail_head] = t->kf[0].x;
			t->trail_y[t->trail_head] = t->kf[1].x;
			if (t->trail_n < SORT_TRAIL)
				t->trail_n++;
		}
	}

	dt_rules_tick(f, fresh);
	dt_output_tick(f, fresh);
	if (f->follow)
		follow_tick(f, seconds);
}

static void dt_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct detect_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, OBS_COUNTOF(spaces), spaces);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy || space == GS_CS_709_EXTENDED || !f->effect) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	uint64_t t0 = os_gettime_ns();
	if (f->seg_dirty) {
		f->seg_dirty = false;
		const uint32_t sw = DT_SEG_TILES * DT_SEG_TILE, sh = DT_SEG_TILE;
		if (!f->seg_tex)
			f->seg_tex = gs_texture_create(sw, sh, GS_R8, 1, NULL, GS_DYNAMIC);
		if (f->seg_tex)
			gs_texture_set_image(f->seg_tex, f->seg_copy, sw, false);
	}
	int want_h = f->proc_height > 0 ? f->proc_height : dt_model_input_height(f->params.model);
	uint32_t pw, ph;
	const long miw = f->model_in_w, mih = f->model_in_h;
	if (f->proc_height <= 0 && miw > 0 && mih > 0) {
		/* the GPU does the letterbox resize: the worker then only converts bytes to floats */
		const float s = fminf((float)miw / (float)cx, (float)mih / (float)cy);
		pw = (uint32_t)floorf((float)cx * s);
		ph = (uint32_t)floorf((float)cy * s);
		pw = pw < 16 ? 16 : pw;
		ph = ph < 16 ? 16 : ph;
	} else {
		ai_capture_size(cx, cy, (uint32_t)want_h, &pw, &ph);
	}
	const bool feed = f->fed_tick != f->ticks && (f->frames++ % (uint64_t)f->every_n) == 0;
	f->fed_tick = f->ticks;
	gs_texture_t *src = ai_capture_render(&f->cap, cx, cy, pw, ph, feed);
	if (!src)
		return;
	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	dt_render(f, src, cx, cy);
	gs_enable_framebuffer_srgb(prev_srgb);
	double ms = (double)(os_gettime_ns() - t0) / 1e6;
	f->render_ms_avg = f->render_ms_avg <= 0.0 ? ms : f->render_ms_avg * 0.95 + ms * 0.05;
}

static enum gs_color_space dt_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred_spaces);
	struct detect_filter *f = data;
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space =
		obs_source_get_color_space(obs_filter_get_target(f->context), OBS_COUNTOF(spaces), spaces);
	return space == GS_CS_709_EXTENDED ? space : GS_CS_SRGB;
}

/* ------------------------------------------------------------------------- */
/* properties */

static bool contains_ci(const char *hay, const char *needle)
{
	if (!needle || !*needle)
		return true;
	size_t n = strlen(needle);
	for (; *hay; hay++) {
		size_t i = 0;
		while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
			i++;
		if (i == n)
			return true;
	}
	return false;
}

static void set_vis(obs_properties_t *props, const char *name, bool v)
{
	obs_property_t *p = obs_properties_get(props, name);
	if (p)
		obs_property_set_visible(p, v);
}

static bool refresh_visibility(obs_properties_t *props, obs_property_t *unused, obs_data_t *s)
{
	UNUSED_PARAMETER(unused);
	const enum dt_model model = (enum dt_model)obs_data_get_int(s, "model");
	const bool custom = model == DT_MODEL_CUSTOM, faces_only = model == DT_MODEL_FACES;
	set_vis(props, "custom_path", custom);
	set_vis(props, "custom_names", custom);
	set_vis(props, "custom_classes", custom);
	set_vis(props, "custom_rgb", custom);
	set_vis(props, "custom_range", custom);
	set_vis(props, "classes", !custom && !faces_only);

	const char *search = obs_data_get_string(s, "class_search");
	const bool colors = obs_data_get_bool(s, "show_colors");
	for (int i = 0; i < DT_NUM_BUILTIN; i++) {
		char k[32];
		bool match = contains_ci(dt_coco_names[i], search);
		cls_key(k, sizeof(k), i);
		set_vis(props, k, match);
		col_key(k, sizeof(k), i);
		set_vis(props, k, match && colors && obs_data_get_bool(s, (cls_key(k, sizeof(k), i), k)));
	}

	const int mm = (int)obs_data_get_int(s, "mask_mode");
	set_vis(props, "blur", mm == DT_MASK_BLUR);
	set_vis(props, "pixel_size", mm == DT_MASK_PIXELATE);
	set_vis(props, "mask_color", mm == DT_MASK_SOLID);
	set_vis(props, "sticker_path", mm == DT_MASK_STICKER);
	set_vis(props, "sticker_scale", mm == DT_MASK_STICKER);
	const bool shaped = mm != DT_MASK_NONE;
	set_vis(props, "mask_shape", shaped && mm != DT_MASK_STICKER);
	set_vis(props, "mask_invert", shaped && mm != DT_MASK_STICKER);
	set_vis(props, "mask_expand", shaped);
	set_vis(props, "mask_feather", shaped && mm != DT_MASK_STICKER);
	set_vis(props, "precise", shaped && mm != DT_MASK_STICKER && !custom && !faces_only);
	set_vis(props, "precise_max", shaped && mm != DT_MASK_STICKER && !custom && !faces_only &&
					      obs_data_get_bool(s, "precise"));

	const int tm = (int)obs_data_get_int(s, "target_mode");
	set_vis(props, "target_id", tm == DT_TARGET_ID);
	set_vis(props, "target_cls", tm == DT_TARGET_CLASS);
	set_vis(props, "hold", obs_data_get_bool(s, "zoom_out_lost"));

	set_vis(props, "single_color", obs_data_get_int(s, "color_by") == DT_COLOR_SINGLE);
	set_vis(props, "trail_len", obs_data_get_bool(s, "show_trails"));
	set_vis(props, "count_pos", obs_data_get_bool(s, "show_count"));
	set_vis(props, "min_hits", obs_data_get_bool(s, "tracker"));
	set_vis(props, "max_lost", obs_data_get_bool(s, "tracker"));
	set_vis(props, "track_iou", obs_data_get_bool(s, "tracker"));

	for (int r = 0; r < DT_NUM_RULES; r++) {
		char k[32], k2[32];
		snprintf(k, sizeof(k), "r%d_event", r + 1);
		int ev = (int)obs_data_get_int(s, k);
		snprintf(k2, sizeof(k2), "r%d_n", r + 1);
		set_vis(props, k2, ev == DT_EV_COUNT_GE || ev == DT_EV_COUNT_LT);
		snprintf(k, sizeof(k), "r%d_action", r + 1);
		int act = (int)obs_data_get_int(s, k);
		snprintf(k2, sizeof(k2), "r%d_target", r + 1);
		set_vis(props, k2, act == DT_ACT_SCENE || act == DT_ACT_SHOW || act == DT_ACT_HIDE || act == DT_ACT_TOGGLE);
	}
	set_vis(props, "json_path", obs_data_get_bool(s, "json_on"));
	set_vis(props, "json_interval", obs_data_get_bool(s, "json_on"));
	return true;
}

static bool apply_preset(void *data, const int *ids, size_t n, int mode)
{
	struct detect_filter *f = data;
	obs_data_t *s = obs_source_get_settings(f->context);
	char k[32];
	for (int i = 0; i < DT_NUM_BUILTIN; i++) {
		cls_key(k, sizeof(k), i);
		bool v = mode == 1 ? i < DT_NUM_COCO : false; /* 1 = all objects, 0 = none / preset */
		for (size_t j = 0; j < n; j++)
			if (ids[j] == i)
				v = true;
		obs_data_set_bool(s, k, v);
	}
	if (n == 1 && ids[0] == DT_CLASS_FACE && obs_data_get_int(s, "model") == DT_MODEL_CUSTOM)
		obs_data_set_int(s, "model", DT_MODEL_FACES);
	obs_source_update(f->context, s);
	obs_data_release(s);
	return true;
}

#define PRESET_CB(name, arr)                                                                \
	static bool name(obs_properties_t *props, obs_property_t *p, void *data)          \
	{                                                                                   \
		UNUSED_PARAMETER(props);                                                    \
		UNUSED_PARAMETER(p);                                                        \
		return apply_preset(data, arr, sizeof(arr) / sizeof(arr[0]), 0);            \
	}
PRESET_CB(preset_people_cb, preset_people)
PRESET_CB(preset_animals_cb, preset_animals)
PRESET_CB(preset_vehicles_cb, preset_vehicles)
PRESET_CB(preset_faces_cb, preset_faces)

static bool preset_all_cb(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	return apply_preset(data, NULL, 0, 1);
}

static bool preset_none_cb(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	return apply_preset(data, NULL, 0, 0);
}

static bool lock_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	lock_hotkey(data, OBS_INVALID_HOTKEY_ID, NULL, true);
	return true;
}

static bool refresh_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(p);
	struct detect_filter *f = data;
	obs_property_t *st = obs_properties_get(props, "status");
	if (st && f) {
		/* rebuild the status line */
		struct dstr d = {0};
		pthread_mutex_lock(&f->mutex);
		dstr_printf(&d, "%s: %s", S("AI.Status"), f->device);
		if (f->avg_total > 0.0)
			dstr_catf(&d, "\n%.1f ms per detection (%ux%u capture), %.1f detections/s, %d objects, %ld frames skipped (busy)",
				  f->avg_total, f->last_cap_w, f->last_cap_h, f->st_fps, f->last_n, f->st_dropped);
		if (f->last_trigger[0])
			dstr_catf(&d, "\n%s: %s", S("AIDT.LastTrigger"), f->last_trigger);
		pthread_mutex_unlock(&f->mutex);
		dstr_catf(&d, "\n%s: %.2f ms", S("AIDT.RenderMs"), f->render_ms_avg);
		if (f->follow && f->locked)
			dstr_catf(&d, ", %s", S("AIDT.Locked"));
		obs_property_set_description(st, d.array);
		dstr_free(&d);
	}
	return true;
}

static void add_class_list(obs_property_t *p, bool any)
{
	if (any)
		obs_property_list_add_int(p, S("AIDT.AnyClass"), -1);
	for (int i = 0; i < DT_NUM_BUILTIN; i++)
		obs_property_list_add_int(p, dt_coco_names[i], i);
}

static obs_properties_t *dt_properties(void *data)
{
	struct detect_filter *f = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_add_text(props, "status", S("AI.Status.Starting"), OBS_TEXT_INFO);
	obs_properties_add_button2(props, "refresh", S("AIDT.Refresh"), refresh_clicked, f);
	if (f)
		refresh_clicked(props, NULL, f);

	/* model */
	obs_properties_t *g = obs_properties_create();
	p = obs_properties_add_list(g, "model", S("AIDT.Model"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.Model.Small"), DT_MODEL_SMALL);
	obs_property_list_add_int(p, S("AIDT.Model.Medium"), DT_MODEL_MEDIUM);
	obs_property_list_add_int(p, S("AIDT.Model.Large"), DT_MODEL_LARGE);
	obs_property_list_add_int(p, S("AIDT.Model.Faces"), DT_MODEL_FACES);
	obs_property_list_add_int(p, S("AIDT.Model.Custom"), DT_MODEL_CUSTOM);
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_path(g, "custom_path", S("AIDT.CustomPath"), OBS_PATH_FILE, "ONNX (*.onnx)", NULL);
	obs_properties_add_path(g, "custom_names", S("AIDT.CustomNames"), OBS_PATH_FILE, "Text (*.txt *.names);;All (*.*)",
				NULL);
	obs_properties_add_text(g, "custom_classes", S("AIDT.CustomClasses"), OBS_TEXT_DEFAULT);
	obs_properties_add_bool(g, "custom_rgb", S("AIDT.CustomRGB"));
	p = obs_properties_add_list(g, "custom_range", S("AIDT.CustomRange"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "0 - 255", 0);
	obs_property_list_add_int(p, "0 - 1", 1);
	obs_properties_add_float_slider(g, "threshold", S("AIDT.Threshold"), 0.05, 0.95, 0.01);
	obs_properties_add_float_slider(g, "nms", S("AIDT.NMS"), 0.1, 0.9, 0.01);
	obs_properties_add_float_slider(g, "min_size", S("AIDT.MinSize"), 0.0, 50.0, 0.5);
	p = obs_properties_add_list(g, "device", S("AI.Device"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AI.Device.GPU"), 0);
	obs_property_list_add_int(p, S("AI.Device.CPU"), 1);
	p = obs_properties_add_list(g, "proc_height", S("AIDT.ProcHeight"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.ProcHeight.Auto"), 0);
	static const int heights[] = {240, 360, 480, 540, 720, 1080};
	for (size_t i = 0; i < sizeof(heights) / sizeof(heights[0]); i++) {
		char s[16];
		snprintf(s, sizeof(s), "%dp", heights[i]);
		obs_property_list_add_int(p, s, heights[i]);
	}
	obs_properties_add_int_slider(g, "every_n", S("AIDT.EveryN"), 1, 30, 1);
	obs_properties_add_bool(g, "log_timing", S("AI.LogTiming"));
	obs_properties_add_group(props, "grp_model", S("AIDT.Group.Model"), OBS_GROUP_NORMAL, g);

	/* classes */
	g = obs_properties_create();
	p = obs_properties_add_text(g, "class_search", S("AIDT.Search"), OBS_TEXT_DEFAULT);
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_button2(g, "preset_people", S("AIDT.Preset.People"), preset_people_cb, f);
	obs_properties_add_button2(g, "preset_animals", S("AIDT.Preset.Animals"), preset_animals_cb, f);
	obs_properties_add_button2(g, "preset_vehicles", S("AIDT.Preset.Vehicles"), preset_vehicles_cb, f);
	obs_properties_add_button2(g, "preset_faces", S("AIDT.Preset.Faces"), preset_faces_cb, f);
	obs_properties_add_button2(g, "preset_all", S("AIDT.Preset.All"), preset_all_cb, f);
	obs_properties_add_button2(g, "preset_none", S("AIDT.Preset.None"), preset_none_cb, f);
	p = obs_properties_add_bool(g, "show_colors", S("AIDT.ShowColors"));
	obs_property_set_modified_callback(p, refresh_visibility);
	for (int i = 0; i < DT_NUM_BUILTIN; i++) {
		char k[32];
		cls_key(k, sizeof(k), i);
		p = obs_properties_add_bool(g, k, dt_coco_names[i]);
		obs_property_set_modified_callback(p, refresh_visibility);
		col_key(k, sizeof(k), i);
		struct dstr d = {0};
		dstr_printf(&d, "    %s %s", dt_coco_names[i], S("AIDT.ColorSuffix"));
		obs_properties_add_color(g, k, d.array);
		dstr_free(&d);
	}
	obs_properties_add_group(props, "classes", S("AIDT.Group.Classes"), OBS_GROUP_NORMAL, g);

	/* tracker */
	g = obs_properties_create();
	p = obs_properties_add_bool(g, "tracker", S("AIDT.Tracker"));
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_int_slider(g, "min_hits", S("AIDT.MinHits"), 1, 10, 1);
	obs_properties_add_float_slider(g, "max_lost", S("AIDT.MaxLost"), 0.0, 10.0, 0.1);
	obs_properties_add_float_slider(g, "track_iou", S("AIDT.TrackIoU"), 0.01, 0.9, 0.01);
	obs_properties_add_group(props, "grp_tracker", S("AIDT.Group.Tracker"), OBS_GROUP_NORMAL, g);

	/* overlay */
	g = obs_properties_create();
	obs_properties_add_bool(g, "show_boxes", S("AIDT.ShowBoxes"));
	obs_properties_add_int_slider(g, "thickness", S("AIDT.Thickness"), 1, 20, 1);
	p = obs_properties_add_list(g, "corner_style", S("AIDT.CornerStyle"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.Corner.Full"), 0);
	obs_property_list_add_int(p, S("AIDT.Corner.Brackets"), 1);
	obs_properties_add_float_slider(g, "roundness", S("AIDT.Roundness"), 0.0, 100.0, 1.0);
	obs_properties_add_float_slider(g, "fill_alpha", S("AIDT.Fill"), 0.0, 100.0, 1.0);
	p = obs_properties_add_list(g, "color_by", S("AIDT.ColorBy"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.ColorBy.Class"), DT_COLOR_CLASS);
	obs_property_list_add_int(p, S("AIDT.ColorBy.Track"), DT_COLOR_TRACK);
	obs_property_list_add_int(p, S("AIDT.ColorBy.Single"), DT_COLOR_SINGLE);
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_color(g, "single_color", S("AIDT.SingleColor"));
	obs_properties_add_bool(g, "show_labels", S("AIDT.ShowLabels"));
	obs_properties_add_bool(g, "label_class", S("AIDT.LabelClass"));
	obs_properties_add_bool(g, "label_conf", S("AIDT.LabelConf"));
	obs_properties_add_bool(g, "label_id", S("AIDT.LabelId"));
	obs_properties_add_float_slider(g, "label_size", S("AIDT.LabelSize"), 1.0, 8.0, 0.1);
	p = obs_properties_add_bool(g, "show_trails", S("AIDT.ShowTrails"));
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_float_slider(g, "trail_len", S("AIDT.TrailLen"), 0.2, 2.0, 0.1);
	obs_properties_add_bool(g, "show_kps", S("AIDT.ShowKps"));
	p = obs_properties_add_bool(g, "show_count", S("AIDT.ShowCount"));
	obs_property_set_modified_callback(p, refresh_visibility);
	p = obs_properties_add_list(g, "count_pos", S("AIDT.CountPos"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.Pos.TL"), 0);
	obs_property_list_add_int(p, S("AIDT.Pos.TR"), 1);
	obs_property_list_add_int(p, S("AIDT.Pos.BL"), 2);
	obs_property_list_add_int(p, S("AIDT.Pos.BR"), 3);
	obs_properties_add_group(props, "grp_overlay", S("AIDT.Group.Overlay"), OBS_GROUP_NORMAL, g);

	/* masking */
	g = obs_properties_create();
	p = obs_properties_add_list(g, "mask_mode", S("AIDT.MaskMode"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.Mask.None"), DT_MASK_NONE);
	obs_property_list_add_int(p, S("AIDT.Mask.Blur"), DT_MASK_BLUR);
	obs_property_list_add_int(p, S("AIDT.Mask.Pixelate"), DT_MASK_PIXELATE);
	obs_property_list_add_int(p, S("AIDT.Mask.Solid"), DT_MASK_SOLID);
	obs_property_list_add_int(p, S("AIDT.Mask.Transparent"), DT_MASK_TRANSPARENT);
	obs_property_list_add_int(p, S("AIDT.Mask.Sticker"), DT_MASK_STICKER);
	obs_property_list_add_int(p, S("AIDT.Mask.Binary"), DT_MASK_BINARY);
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_int_slider(g, "blur", S("AIDT.BlurStrength"), 1, 100, 1);
	obs_properties_add_int_slider(g, "pixel_size", S("AIDT.PixelSize"), 2, 128, 1);
	obs_properties_add_color_alpha(g, "mask_color", S("AIDT.MaskColor"));
	obs_properties_add_path(g, "sticker_path", S("AIDT.StickerPath"), OBS_PATH_FILE,
				"Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp);;All (*.*)", NULL);
	obs_properties_add_float_slider(g, "sticker_scale", S("AIDT.StickerScale"), 20.0, 300.0, 1.0);
	p = obs_properties_add_list(g, "mask_shape", S("AIDT.MaskShape"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.Shape.Rect"), DT_SHAPE_RECT);
	obs_property_list_add_int(p, S("AIDT.Shape.Rounded"), DT_SHAPE_ROUNDED);
	obs_property_list_add_int(p, S("AIDT.Shape.Ellipse"), DT_SHAPE_ELLIPSE);
	obs_properties_add_bool(g, "mask_invert", S("AIDT.MaskInvert"));
	obs_properties_add_float_slider(g, "mask_expand", S("AIDT.MaskExpand"), -30.0, 100.0, 1.0);
	obs_properties_add_float_slider(g, "mask_feather", S("AIDT.MaskFeather"), 0.0, 100.0, 1.0);
	p = obs_properties_add_bool(g, "precise", S("AIDT.Precise"));
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_int_slider(g, "precise_max", S("AIDT.PreciseMax"), 1, DT_SEG_TILES, 1);
	obs_properties_add_group(props, "grp_mask", S("AIDT.Group.Mask"), OBS_GROUP_NORMAL, g);

	/* follow cam */
	g = obs_properties_create();
	obs_properties_add_button2(g, "lock", S("AIDT.Lock"), lock_clicked, f);
	p = obs_properties_add_list(g, "target_mode", S("AIDT.Target"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, S("AIDT.Target.Biggest"), DT_TARGET_BIGGEST);
	obs_property_list_add_int(p, S("AIDT.Target.Oldest"), DT_TARGET_OLDEST);
	obs_property_list_add_int(p, S("AIDT.Target.Center"), DT_TARGET_CENTER);
	obs_property_list_add_int(p, S("AIDT.Target.Id"), DT_TARGET_ID);
	obs_property_list_add_int(p, S("AIDT.Target.Class"), DT_TARGET_CLASS);
	obs_property_list_add_int(p, S("AIDT.Target.All"), DT_TARGET_ALL);
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_int(g, "target_id", S("AIDT.TargetId"), 1, 1000000, 1);
	p = obs_properties_add_list(g, "target_cls", S("AIDT.TargetClass"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	add_class_list(p, false);
	obs_properties_add_float_slider(g, "obj_size", S("AIDT.ObjSize"), 5.0, 100.0, 1.0);
	obs_properties_add_float_slider(g, "padding", S("AIDT.Padding"), 0.0, 200.0, 1.0);
	obs_properties_add_float_slider(g, "max_zoom", S("AIDT.MaxZoom"), 1.0, 8.0, 0.1);
	obs_properties_add_float_slider(g, "smoothing", S("AIDT.Smoothing"), 0.0, 3.0, 0.05);
	obs_properties_add_float_slider(g, "dead_zone", S("AIDT.DeadZone"), 0.0, 30.0, 0.5);
	p = obs_properties_add_bool(g, "zoom_out_lost", S("AIDT.ZoomOutLost"));
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_float_slider(g, "hold", S("AIDT.Hold"), 0.0, 10.0, 0.1);
	obs_properties_add_group(props, "follow", S("AIDT.Group.Follow"), OBS_GROUP_CHECKABLE, g);

	/* zones */
	g = obs_properties_create();
	for (int z = 0; z < DT_NUM_ZONES; z++) {
		obs_properties_t *zg = obs_properties_create();
		char k[32], gk[32];
		struct dstr d = {0};
#define ZK(n) (snprintf(k, sizeof(k), "z%d_" n, z + 1), k)
		obs_properties_add_text(zg, ZK("name"), S("AIDT.ZoneName"), OBS_TEXT_DEFAULT);
		obs_properties_add_float_slider(zg, ZK("x"), S("AIDT.ZoneX"), 0.0, 100.0, 0.5);
		obs_properties_add_float_slider(zg, ZK("y"), S("AIDT.ZoneY"), 0.0, 100.0, 0.5);
		obs_properties_add_float_slider(zg, ZK("w"), S("AIDT.ZoneW"), 0.0, 100.0, 0.5);
		obs_properties_add_float_slider(zg, ZK("h"), S("AIDT.ZoneH"), 0.0, 100.0, 0.5);
		obs_properties_add_bool(zg, ZK("show"), S("AIDT.ZoneShow"));
		obs_properties_add_color(zg, ZK("color"), S("AIDT.ZoneColor"));
		snprintf(gk, sizeof(gk), "z%d_enabled", z + 1);
		dstr_printf(&d, "%s %d", S("AIDT.Zone"), z + 1);
		obs_properties_add_group(g, gk, d.array, OBS_GROUP_CHECKABLE, zg);
		dstr_free(&d);
#undef ZK
	}
	obs_properties_add_group(props, "grp_zones", S("AIDT.Group.Zones"), OBS_GROUP_NORMAL, g);

	/* rules */
	g = obs_properties_create();
	for (int r = 0; r < DT_NUM_RULES; r++) {
		obs_properties_t *rg = obs_properties_create();
		char k[32], gk[32];
		struct dstr d = {0};
#define RK(n) (snprintf(k, sizeof(k), "r%d_" n, r + 1), k)
		p = obs_properties_add_list(rg, RK("zone"), S("AIDT.RuleZone"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, S("AIDT.WholeFrame"), 0);
		for (int z = 0; z < DT_NUM_ZONES; z++) {
			struct dstr zn = {0};
			dstr_printf(&zn, "%s %d", S("AIDT.Zone"), z + 1);
			obs_property_list_add_int(p, zn.array, z + 1);
			dstr_free(&zn);
		}
		p = obs_properties_add_list(rg, RK("class"), S("AIDT.RuleClass"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		add_class_list(p, true);
		p = obs_properties_add_list(rg, RK("event"), S("AIDT.RuleEvent"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, S("AIDT.Event.Enter"), DT_EV_ENTER);
		obs_property_list_add_int(p, S("AIDT.Event.Leave"), DT_EV_LEAVE);
		obs_property_list_add_int(p, S("AIDT.Event.CountGE"), DT_EV_COUNT_GE);
		obs_property_list_add_int(p, S("AIDT.Event.CountLT"), DT_EV_COUNT_LT);
		obs_property_set_modified_callback(p, refresh_visibility);
		obs_properties_add_int(rg, RK("n"), S("AIDT.RuleN"), 0, 100, 1);
		p = obs_properties_add_list(rg, RK("action"), S("AIDT.RuleAction"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, S("AIDT.Action.Signal"), DT_ACT_SIGNAL);
		obs_property_list_add_int(p, S("AIDT.Action.Scene"), DT_ACT_SCENE);
		obs_property_list_add_int(p, S("AIDT.Action.Show"), DT_ACT_SHOW);
		obs_property_list_add_int(p, S("AIDT.Action.Hide"), DT_ACT_HIDE);
		obs_property_list_add_int(p, S("AIDT.Action.Toggle"), DT_ACT_TOGGLE);
		obs_property_list_add_int(p, S("AIDT.Action.RecStart"), DT_ACT_REC_START);
		obs_property_list_add_int(p, S("AIDT.Action.RecStop"), DT_ACT_REC_STOP);
		obs_property_list_add_int(p, S("AIDT.Action.Replay"), DT_ACT_REPLAY_SAVE);
		obs_property_set_modified_callback(p, refresh_visibility);
		obs_properties_add_text(rg, RK("target"), S("AIDT.RuleTarget"), OBS_TEXT_DEFAULT);
		obs_properties_add_float_slider(rg, RK("cooldown"), S("AIDT.RuleCooldown"), 0.0, 600.0, 0.5);
		snprintf(gk, sizeof(gk), "r%d_enabled", r + 1);
		dstr_printf(&d, "%s %d", S("AIDT.Rule"), r + 1);
		obs_properties_add_group(g, gk, d.array, OBS_GROUP_CHECKABLE, rg);
		dstr_free(&d);
#undef RK
	}
	obs_properties_add_group(props, "grp_rules", S("AIDT.Group.Rules"), OBS_GROUP_NORMAL, g);

	/* output */
	g = obs_properties_create();
	p = obs_properties_add_bool(g, "json_on", S("AIDT.JsonOn"));
	obs_property_set_modified_callback(p, refresh_visibility);
	obs_properties_add_path(g, "json_path", S("AIDT.JsonPath"), OBS_PATH_FILE_SAVE, "JSON (*.json)", NULL);
	obs_properties_add_float_slider(g, "json_interval", S("AIDT.JsonInterval"), 0.0, 5.0, 0.05);
	obs_properties_add_bool(g, "emit_signal", S("AIDT.EmitSignal"));
	obs_properties_add_text(g, "api_info", S("AIDT.ApiInfo"), OBS_TEXT_INFO);
	obs_properties_add_group(props, "grp_output", S("AIDT.Group.Output"), OBS_GROUP_NORMAL, g);
	return props;
}

static void dt_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "model", DT_MODEL_MEDIUM);
	obs_data_set_default_int(s, "custom_range", 0);
	obs_data_set_default_double(s, "threshold", 0.5);
	obs_data_set_default_double(s, "nms", 0.45);
	obs_data_set_default_double(s, "min_size", 0.0);
	obs_data_set_default_int(s, "device", 0);
	obs_data_set_default_int(s, "proc_height", 0);
	obs_data_set_default_int(s, "every_n", 1);
	for (int i = 0; i < DT_NUM_BUILTIN; i++) {
		char k[32];
		cls_key(k, sizeof(k), i);
		obs_data_set_default_bool(s, k, i < DT_NUM_COCO);
		col_key(k, sizeof(k), i);
		obs_data_set_default_int(s, k, (long long)(dt_palette(i) | 0xFF000000));
	}
	obs_data_set_default_bool(s, "tracker", true);
	obs_data_set_default_int(s, "min_hits", 2);
	obs_data_set_default_double(s, "max_lost", 0.7);
	obs_data_set_default_double(s, "track_iou", 0.1);

	obs_data_set_default_bool(s, "show_boxes", true);
	obs_data_set_default_int(s, "thickness", 3);
	obs_data_set_default_int(s, "corner_style", 0);
	obs_data_set_default_double(s, "roundness", 12.0);
	obs_data_set_default_double(s, "fill_alpha", 0.0);
	obs_data_set_default_int(s, "color_by", DT_COLOR_CLASS);
	obs_data_set_default_int(s, "single_color", 0xFF00FF00);
	obs_data_set_default_bool(s, "show_labels", true);
	obs_data_set_default_bool(s, "label_class", true);
	obs_data_set_default_bool(s, "label_conf", true);
	obs_data_set_default_bool(s, "label_id", false);
	obs_data_set_default_double(s, "label_size", 2.2);
	obs_data_set_default_bool(s, "show_trails", false);
	obs_data_set_default_double(s, "trail_len", 1.0);
	obs_data_set_default_bool(s, "show_count", false);
	obs_data_set_default_int(s, "count_pos", 0);
	obs_data_set_default_bool(s, "show_kps", false);

	obs_data_set_default_int(s, "mask_mode", DT_MASK_NONE);
	obs_data_set_default_int(s, "blur", 50);
	obs_data_set_default_int(s, "pixel_size", 24);
	obs_data_set_default_int(s, "mask_color", 0xFF000000);
	obs_data_set_default_double(s, "sticker_scale", 110.0);
	obs_data_set_default_int(s, "mask_shape", DT_SHAPE_ROUNDED);
	obs_data_set_default_double(s, "mask_expand", 5.0);
	obs_data_set_default_double(s, "mask_feather", 10.0);
	obs_data_set_default_bool(s, "precise", false);
	obs_data_set_default_int(s, "precise_max", 4);

	obs_data_set_default_bool(s, "follow", false);
	obs_data_set_default_int(s, "target_mode", DT_TARGET_BIGGEST);
	obs_data_set_default_int(s, "target_id", 1);
	obs_data_set_default_int(s, "target_cls", 0);
	obs_data_set_default_double(s, "obj_size", 60.0);
	obs_data_set_default_double(s, "padding", 15.0);
	obs_data_set_default_double(s, "max_zoom", 3.0);
	obs_data_set_default_double(s, "smoothing", 0.6);
	obs_data_set_default_double(s, "dead_zone", 5.0);
	obs_data_set_default_bool(s, "zoom_out_lost", true);
	obs_data_set_default_double(s, "hold", 2.0);

	static const uint32_t zone_colors[DT_NUM_ZONES] = {0xFF3CC8FF, 0xFF50E07A, 0xFFFF8A4C, 0xFFE070E0};
	for (int z = 0; z < DT_NUM_ZONES; z++) {
		char k[32], name[32];
		snprintf(k, sizeof(k), "z%d_name", z + 1);
		snprintf(name, sizeof(name), "Zone %d", z + 1);
		obs_data_set_default_string(s, k, name);
		snprintf(k, sizeof(k), "z%d_x", z + 1);
		obs_data_set_default_double(s, k, 10.0 + 40.0 * (z % 2));
		snprintf(k, sizeof(k), "z%d_y", z + 1);
		obs_data_set_default_double(s, k, 10.0 + 40.0 * (z / 2));
		snprintf(k, sizeof(k), "z%d_w", z + 1);
		obs_data_set_default_double(s, k, 35.0);
		snprintf(k, sizeof(k), "z%d_h", z + 1);
		obs_data_set_default_double(s, k, 35.0);
		snprintf(k, sizeof(k), "z%d_show", z + 1);
		obs_data_set_default_bool(s, k, true);
		snprintf(k, sizeof(k), "z%d_color", z + 1);
		obs_data_set_default_int(s, k, zone_colors[z]);
	}
	for (int r = 0; r < DT_NUM_RULES; r++) {
		char k[32];
		snprintf(k, sizeof(k), "r%d_zone", r + 1);
		obs_data_set_default_int(s, k, 1);
		snprintf(k, sizeof(k), "r%d_class", r + 1);
		obs_data_set_default_int(s, k, 0);
		snprintf(k, sizeof(k), "r%d_n", r + 1);
		obs_data_set_default_int(s, k, 1);
		snprintf(k, sizeof(k), "r%d_cooldown", r + 1);
		obs_data_set_default_double(s, k, 5.0);
	}
	obs_data_set_default_double(s, "json_interval", 0.1);
	obs_data_set_default_bool(s, "emit_signal", true);
}

struct obs_source_info myobs_ai_detect_filter = {
	.id = "myobs_ai_detect_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = dt_get_name,
	.create = dt_create,
	.destroy = dt_destroy,
	.update = dt_update,
	.get_defaults = dt_defaults,
	.get_properties = dt_properties,
	.video_render = dt_video_render,
	.hide = dt_hide,
	.video_tick = dt_tick,
	.video_get_color_space = dt_get_color_space,
};
