#pragma once

/* AI Detect (myobs): shared state of the detection filter (detect-*.c). */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/image-file.h>
#include <util/threading.h>
#include <util/dstr.h>

#include "ai-ort.h"
#include "ai-capture.h"
#include "ai-font.h"
#include "detect-sort.h"

#define DT_NUM_COCO 80
#define DT_CLASS_FACE 80
#define DT_NUM_BUILTIN 81 /* COCO + face (YuNet) */
#define DT_MAX_CLASSES 1024
#define DT_MAX_DETS 128
#define DT_SEG_TILES 8
#define DT_SEG_TILE 128
#define DT_NUM_ZONES 4
#define DT_NUM_RULES 4

extern const char *const dt_coco_names[DT_NUM_BUILTIN];

enum dt_model { DT_MODEL_SMALL, DT_MODEL_MEDIUM, DT_MODEL_LARGE, DT_MODEL_FACES, DT_MODEL_CUSTOM };
enum dt_mask { DT_MASK_NONE, DT_MASK_BLUR, DT_MASK_PIXELATE, DT_MASK_SOLID, DT_MASK_TRANSPARENT, DT_MASK_STICKER,
	       DT_MASK_BINARY };
enum dt_shape { DT_SHAPE_RECT, DT_SHAPE_ROUNDED, DT_SHAPE_ELLIPSE };
enum dt_color_by { DT_COLOR_CLASS, DT_COLOR_TRACK, DT_COLOR_SINGLE };
enum dt_target { DT_TARGET_BIGGEST, DT_TARGET_OLDEST, DT_TARGET_CENTER, DT_TARGET_ID, DT_TARGET_CLASS, DT_TARGET_ALL };
enum dt_event { DT_EV_ENTER, DT_EV_LEAVE, DT_EV_COUNT_GE, DT_EV_COUNT_LT };
enum dt_action { DT_ACT_SIGNAL, DT_ACT_SCENE, DT_ACT_SHOW, DT_ACT_HIDE, DT_ACT_TOGGLE, DT_ACT_REC_START,
		 DT_ACT_REC_STOP, DT_ACT_REPLAY_SAVE };

/* detection in normalized frame coordinates (0..1) */
struct dt_det {
	float x0, y0, x1, y1, score;
	int cls;
	int seg;        /* segmentation tile or -1 */
	float crop[4];  /* segmentation crop relative to the box: x0, y0, x1, y1 in box units */
	float kps[10];  /* face landmarks (normalized) */
	bool has_kps;
};

/* settings the worker needs (copied under the mutex for each frame) */
struct dt_params {
	enum dt_model model;
	char custom_path[512];
	bool custom_bgr;
	float custom_scale; /* pixel * scale (1 or 1/255) */
	bool gpu;
	float threshold, nms, min_size;
	bool faces;   /* run YuNet (face class enabled or face model) */
	bool objects; /* run the object model */
	bool precise; /* segment person boxes */
	int precise_max;
	int num_classes;
	uint8_t enabled[DT_MAX_CLASSES];
};

struct dt_result {
	struct dt_det dets[DT_MAX_DETS];
	int n;
	uint8_t *seg; /* DT_SEG_TILES * DT_SEG_TILE * DT_SEG_TILE, tiles side by side */
	int seg_used;
	uint32_t cap_w, cap_h;
	double ms_pre, ms_inf, ms_post, ms_seg, ms_total;
};

struct dt_zone {
	bool enabled, show;
	char name[64];
	float x, y, w, h;
	uint32_t color;
	int count;
};

struct dt_rule {
	bool enabled;
	int zone; /* 0 = whole frame, 1..4 */
	int cls;  /* -1 = any enabled class */
	enum dt_event event;
	int n;
	enum dt_action action;
	char target[256];
	float cooldown;
	uint64_t last_fire_ns;
	bool prev_cond; /* count rules fire on the rising edge */
	int fired;
};

struct dt_worker {
	struct ai_session *det, *face, *seg;
	enum dt_model det_model;
	char det_path[512];
	bool det_gpu, face_gpu, seg_gpu;
	bool det_failed, face_failed, seg_failed;
	float *tensor, *tensor2;
	size_t tensor_cap, tensor2_cap;
	struct dt_params p;
	char custom_names_loaded;
};

struct detect_filter {
	obs_source_t *context;
	struct ai_capture cap;
	obs_hotkey_id hotkey;

	/* worker side (under mutex: params, ready result, stats) */
	pthread_mutex_t mutex;
	struct dt_params params;
	struct dt_result res[2]; /* [0] ready for the graphics thread, [1] worker back buffer */
	bool has_ready;
	uint64_t res_serial;
	char device[200];
	double st_pre, st_inf, st_post, st_seg, st_total, st_max;
	double st_fps, avg_total;
	uint64_t st_count, st_last_ns, st_window_count;
	long st_dropped;
	bool log_timing;
	struct dt_worker w;

	/* custom model class names */
	char **custom_names;
	int custom_count;

	/* graphics thread */
	struct sort_tracker tracker;
	uint64_t frames, ticks, fed_tick;
	uint32_t src_w, src_h;
	int every_n, proc_height;
	volatile long model_in_w, model_in_h; /* set by the worker once the detector is open: capture at exactly that fit */
	bool tracker_on;
	float max_lost;
	int min_hits;
	uint64_t last_tick_ns;
	double tick_ms;
	uint8_t *seg_copy;
	bool seg_dirty;
	double render_ms, render_ms_avg;
	int last_n;
	uint32_t last_cap_w, last_cap_h;
	bool show_colors;

	/* overlay */
	bool show_boxes, show_labels, label_class, label_conf, label_id, show_trails, show_count, show_kps;
	int thickness, corner_style; /* 0 full, 1 corners */
	float roundness, fill_alpha, label_size, trail_len;
	enum dt_color_by color_by;
	uint32_t single_color;
	uint32_t class_color[DT_NUM_BUILTIN];
	int count_pos;

	/* masking */
	enum dt_mask mask_mode;
	enum dt_shape mask_shape;
	bool mask_invert;
	float mask_expand, mask_feather;
	int blur_strength, pixel_size;
	uint32_t mask_color;
	float sticker_scale;
	char *sticker_path;
	gs_image_file_ex_t sticker;
	bool sticker_loaded;

	/* follow cam */
	bool follow;
	enum dt_target target_mode;
	int target_id, target_cls;
	float obj_size, padding, smoothing, dead_zone, max_zoom, hold;
	bool zoom_out_lost;
	volatile bool locked;
	float cam_x, cam_y, cam_w, cam_h, tgt_x, tgt_y, tgt_w, tgt_h;
	bool cam_valid;
	float lost_for;
	int follow_id;

	/* zones / rules */
	struct dt_zone zones[DT_NUM_ZONES];
	struct dt_rule rules[DT_NUM_RULES];
	/* tracks inside each area last tick: [0] whole frame, [1..4] zones */
	int zin_id[DT_NUM_ZONES + 1][SORT_MAX_TRACKS], zin_cls[DT_NUM_ZONES + 1][SORT_MAX_TRACKS];
	int zin_n[DT_NUM_ZONES + 1];
	uint64_t triggers_fired;
	char last_trigger[160];

	/* output */
	bool json_on;
	char *json_path;
	float json_interval;
	uint64_t json_last_ns;
	pthread_mutex_t json_mutex;
	struct dstr json; /* latest detections JSON (proc handler) */
	bool emit_signal;

	/* textures */
	gs_texture_t *seg_tex;
	gs_texrender_t *mask_rt, *blur_a, *blur_b, *comp_rt;
	gs_vertbuffer_t *vb;
	size_t vb_cap;
	struct ai_font font;
	bool font_ok;
	gs_effect_t *effect;
};

/* detect-model.c (worker thread) */
void dt_worker_process(void *param, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride);
void dt_worker_free(struct detect_filter *f);
int dt_model_input_height(enum dt_model m);
const char *dt_class_name(const struct detect_filter *f, int cls);
void dt_load_custom_names(struct detect_filter *f, const char *path);

/* detect-render.c (graphics thread) */
void dt_render(struct detect_filter *f, gs_texture_t *src, uint32_t cx, uint32_t cy);
void dt_render_free(struct detect_filter *f);
uint32_t dt_palette(int i);
uint32_t dt_obj_color(const struct detect_filter *f, const struct sort_track *t);
uint32_t dt_class_color(const struct detect_filter *f, int cls);
bool dt_track_visible(const struct detect_filter *f, const struct sort_track *t);

/* detect-rules.c (graphics thread) */
void dt_rules_tick(struct detect_filter *f, bool fresh);
void dt_output_tick(struct detect_filter *f, bool fresh);
void dt_output_register(struct detect_filter *f);
const char *dt_rule_event_name(enum dt_event e);
