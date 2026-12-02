#include <obs-module.h>
#include <util/threading.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <stdlib.h>
#include <graphics/image-file.h>
#include <graphics/vec4.h>
#include <dxgi.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include "nvvfx-load.h"
/* -------------------------------------------------------- */

#define do_log(level, format, ...) \
	blog(level, "[NVIDIA Video Effect: '%s'] " format, obs_source_get_name(filter->context), ##__VA_ARGS__)

#define warn(format, ...) do_log(LOG_WARNING, format, ##__VA_ARGS__)
#define info(format, ...) do_log(LOG_INFO, format, ##__VA_ARGS__)
#define error(format, ...) do_log(LOG_ERROR, format, ##__VA_ARGS__)

#ifdef _DEBUG
#define debug(format, ...) do_log(LOG_DEBUG, format, ##__VA_ARGS__)
#else
#define debug(format, ...)
#endif

/* -------------------------------------------------------- */
#define S_MODE "mode"
#define S_MODE_QUALITY 0
#define S_MODE_PERF 1
#define S_MODE_QUALITY_CHAIR 2
#define S_MODE_PERF_CHAIR 3
#define S_THRESHOLDFX "threshold"
#define S_THRESHOLDFX_DEFAULT 1.0
#define S_PROCESSING "processing_interval"

#define MT_ obs_module_text
#define TEXT_MODE MT_("Nvvfx.Method.Greenscreen.Mode")
#define TEXT_MODE_QUALITY MT_("Nvvfx.Method.Greenscreen.Quality")
#define TEXT_MODE_PERF MT_("Nvvfx.Method.Greenscreen.Performance")
#define TEXT_MODE_QUALITY_CHAIR MT_("Nvvfx.Method.Greenscreen.Quality.Chair")
#define TEXT_MODE_PERF_CHAIR MT_("Nvvfx.Method.Greenscreen.Performance.Chair")
#define TEXT_MODE_THRESHOLD MT_("Nvvfx.Method.Greenscreen.Threshold")
#define TEXT_DEPRECATION MT_("Nvvfx.OutdatedSDK")
#define TEXT_PROCESSING MT_("Nvvfx.Method.Greenscreen.Processing")
#define TEXT_PROCESSING_HINT MT_("Nvvfx.Method.Greenscreen.Processing.Hint")

/* myobs: mask post-processing & compositing (background removal only) */
#define S_PROC_SCALE "myobs_proc_scale"
#define S_MASK_SOFT "myobs_mask_softness"
#define S_TEMPORAL "myobs_temporal"
#define S_REFINE "myobs_refine"
#define S_FEATHER "myobs_feather"
#define S_EXPAND "myobs_expand"
#define S_DECON "myobs_decontaminate"
#define S_BG_MODE "myobs_bg_mode"
#define S_BG_COLOR "myobs_bg_color"
#define S_BG_BLUR "myobs_bg_blur"
#define S_BG_IMAGE "myobs_bg_image"
#define S_BG_SOURCE "myobs_bg_source"
#define S_LIGHTWRAP "myobs_light_wrap"
#define S_LIGHTWRAP_RADIUS "myobs_light_wrap_radius"

enum myobs_bg_mode { BG_NONE, BG_COLOR, BG_BLUR, BG_IMAGE, BG_SOURCE };

/* Blur & background blur FX */
#define S_STRENGTH "intensity"
#define S_STRENGTH_DEFAULT 0.5
#define TEXT_MODE_BLUR_STRENGTH MT_("Nvvfx.Method.Blur.Strength")

enum nvvfx_fx_id { S_FX_AIGS, S_FX_BLUR, S_FX_BG_BLUR };

bool nvvfx_loaded = false;

/* clang-format off */
struct myobs_prof {
	gs_timer_range_t *range[4];
	gs_timer_t *timer[4];
	gs_timer_t *pp_timer[4];
	bool used[4];
	bool pp_used[4];
	int idx, cur;
	double gpu_sum, cpu_sum, pp_sum;
	int n, cpu_n, masks;
};

struct nvvfx_data {
	obs_source_t *context;
	bool images_allocated;
	bool initial_render;
	volatile bool processing_stop;
	bool processed_frame;
	bool target_valid;
	bool got_new_frame;

	/* RTX SDK vars */
	NvVFX_Handle handle;
	CUstream stream;            // CUDA stream
	int mode;                   // 0 = quality, 1 = performance
	NvCVImage *src_img;         // src img in obs format (RGBA ?) on GPU
	NvCVImage *BGR_src_img;     // src img in BGR on GPU
	NvCVImage *A_dst_img;       // mask img on GPU
	NvCVImage *dst_img;         // Greenscreen: alpha mask texture; blur: texture initialized from d3d11 (RGBA, chunky, u8)
	unsigned int version;
	NvVFX_StateObjectHandle stateObjectHandle;

	/* alpha mask effect */
	gs_effect_t *effect;
	gs_texrender_t *render;
	gs_texrender_t *render_unorm;
	gs_texture_t *alpha_texture; // either alpha or blur
	uint32_t width;              // width of texture
	uint32_t height;             // height of texture
	enum gs_color_space space;
	gs_eparam_t *mask_param;
	gs_eparam_t *image_param;
	gs_eparam_t *threshold_param;
	gs_eparam_t *multiplier_param;
	float threshold;

	/* Every nth frame is processed through the FX (where n =
	 * processing_interval) so that the same mask is used for n consecutive
	 * frames. This is to alleviate the GPU load. Default: 1 (process every frame).
	 * Only used for AIGS.
	 */
	int processing_interval;
	int processing_counter;

	/* blur specific */
	enum nvvfx_fx_id filter_id;
	NvVFX_Handle handle_blur;
	float strength;              // from 0 to 1, default = 0.5
	NvCVImage *blur_BGR_dst_img; // dst img of blur FX (BGR, chunky, u8)
	NvCVImage *RGBA_dst_img;     // tmp img used to transfer to texture
	NvCVImage *blur_dst_img;     // dst img initialized from d3d11 texture (RGBA, chunky, u8)
	gs_texture_t *blur_texture;
	gs_eparam_t *blur_param;

	/* myobs: inference resolution (AIGS may run below source resolution) */
	uint32_t proc_width;
	uint32_t proc_height;
	float proc_scale;
	bool size_warned;

	/* myobs: mask post-processing, all at source resolution (R16F) */
	gs_texrender_t *mask_hist[2];
	int hist_cur;
	bool hist_valid;
	gs_texrender_t *mask_refine;
	gs_texrender_t *mask_fh;
	gs_texrender_t *mask_fv;
	gs_texture_t *final_mask;
	bool mask_updated;
	bool mask_valid;
	volatile bool pp_dirty;
	float mask_soft, temporal, refine, feather, expand, decon;

	/* myobs: background */
	int bg_mode;
	struct vec4 bg_color;
	float bg_blur;
	float lw_strength, lw_radius;
	gs_texrender_t *bg_down;
	gs_texrender_t *bg_tmp;
	gs_texrender_t *bg_src_render;
	gs_texture_t *bg_texture; /* texture used by the current frame */
	float bg_uvscale[2];
	gs_image_file_ex_t bg_image;
	char *bg_image_path;
	pthread_mutex_t bg_mutex;
	char *bg_source_name;  /* guarded by bg_mutex */
	bool bg_source_dirty;  /* guarded by bg_mutex */
	uint32_t bg_retry;
	obs_weak_source_t *bg_weak; /* graphics thread only */
	obs_source_t *bg_showing;   /* graphics thread only, inc_showing held */
	bool rendering_bg;
	struct myobs_prof *prof;

	/* myobs: inference worker (AIGS). The graphics thread copies the frame
	 * into the SDK input and copies finished masks out; NvVFX_Run runs on
	 * the worker. ai_state: 0 idle, 1 submitted, 2 mask ready, 3 failed.
	 * Only one side touches the SDK/stream at a time (state machine +
	 * run_mutex, which also guards NvVFX_Load from update/reset/resize). */
	bool async_ai;
	bool worker_valid;
	pthread_t worker;
	os_event_t *worker_event;
	pthread_mutex_t run_mutex;
	volatile long ai_state;
	volatile bool worker_exit;
	NvCV_Status ai_err;

	/* MYOBS_NV_STRESS test hook: a thread that keeps changing settings and
	 * the parent's file (resizes) like a user would, from a non-graphics
	 * thread */
	bool stress_valid;
	pthread_t stress;
	volatile bool stress_exit;

	struct {
		gs_eparam_t *prev, *srcimg, *bgtex, *blur_src, *texel, *proc_texel;
		gs_eparam_t *blur_dir, *blur_step, *blur_taps, *blur_tent;
		gs_eparam_t *mask_lo, *mask_hi, *temporal, *remap_center, *remap_scale;
		gs_eparam_t *refine, *refine_radius, *bg_color, *bg_mode, *bg_uvscale;
		gs_eparam_t *lw_strength, *lw_radius, *decon, *decon_radius;
	} p;
};
/* clang-format on */

static const char *nv_greenscreen_filter_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Nvvfx.Method.Greenscreen");
}

static const char *nv_blur_filter_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Nvvfx.Method.BlurFilter");
}

static const char *nv_background_blur_filter_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Nvvfx.Method.BackgroundBlurFilter");
}

/* myobs: settings of the mask post-processing and background (AIGS only).
 * Called from the UI thread; image (re)loading enters graphics so it can't
 * race with rendering. */
static void myobs_update(struct nvvfx_data *filter, obs_data_t *settings)
{
	int scale = (int)obs_data_get_int(settings, S_PROC_SCALE);
	filter->proc_scale = (float)(scale < 25 ? 25 : scale > 100 ? 100 : scale) / 100.0f;
	filter->mask_soft = (float)obs_data_get_double(settings, S_MASK_SOFT);
	filter->temporal = (float)obs_data_get_double(settings, S_TEMPORAL);
	filter->refine = (float)obs_data_get_double(settings, S_REFINE);
	filter->feather = (float)obs_data_get_double(settings, S_FEATHER);
	filter->expand = (float)obs_data_get_double(settings, S_EXPAND);
	filter->decon = (float)obs_data_get_double(settings, S_DECON);
	filter->bg_mode = (int)obs_data_get_int(settings, S_BG_MODE);
	filter->bg_blur = (float)obs_data_get_double(settings, S_BG_BLUR);
	filter->lw_strength = (float)obs_data_get_double(settings, S_LIGHTWRAP);
	filter->lw_radius = (float)obs_data_get_double(settings, S_LIGHTWRAP_RADIUS);

	struct vec4 c;
	vec4_from_rgba_srgb(&c, (uint32_t)obs_data_get_int(settings, S_BG_COLOR));
	c.x *= c.w;
	c.y *= c.w;
	c.z *= c.w;
	filter->bg_color = c;

	/* background image: loaded only while selected */
	const char *want = filter->bg_mode == BG_IMAGE ? obs_data_get_string(settings, S_BG_IMAGE) : "";
	if (!want)
		want = "";
	if (strcmp(want, filter->bg_image_path ? filter->bg_image_path : "") != 0) {
		gs_image_file_ex_t img = {0};
		if (*want)
			gs_image_file_ex_init(&img, want, GS_IMAGE_ALPHA_PREMULTIPLY_SRGB);
		obs_enter_graphics();
		if (*want)
			gs_image_file_ex_init_texture(&img);
		gs_image_file_ex_free(&filter->bg_image);
		filter->bg_image = img;
		obs_leave_graphics();
		bfree(filter->bg_image_path);
		filter->bg_image_path = bstrdup(want);
	}

	/* background source: resolved on the graphics thread (tick) */
	const char *name = filter->bg_mode == BG_SOURCE ? obs_data_get_string(settings, S_BG_SOURCE) : "";
	if (!name)
		name = "";
	pthread_mutex_lock(&filter->bg_mutex);
	if (strcmp(name, filter->bg_source_name ? filter->bg_source_name : "") != 0) {
		bfree(filter->bg_source_name);
		filter->bg_source_name = bstrdup(name);
		filter->bg_source_dirty = true;
	}
	pthread_mutex_unlock(&filter->bg_mutex);

	os_atomic_set_bool(&filter->pp_dirty, true);
}

static void nvvfx_filter_update(void *data, obs_data_t *settings)
{
	struct nvvfx_data *filter = (struct nvvfx_data *)data;
	NvCV_Status vfxErr;
	enum nvvfx_fx_id id = filter->filter_id;

	if (id == S_FX_AIGS)
		myobs_update(filter, settings);

	filter->threshold = (float)obs_data_get_double(settings, S_THRESHOLDFX);
	filter->processing_interval = (int)obs_data_get_int(settings, S_PROCESSING);
	float strength = (float)obs_data_get_double(settings, S_STRENGTH);
	if (id == S_FX_AIGS || id == S_FX_BG_BLUR) {
		int mode = id == S_FX_BG_BLUR ? (int)S_MODE_PERF : (int)obs_data_get_int(settings, S_MODE);
		if (filter->mode != mode) {
			filter->mode = mode;
			pthread_mutex_lock(&filter->run_mutex);
			vfxErr = NvVFX_SetU32(filter->handle, NVVFX_MODE, mode);
			vfxErr = NvVFX_Load(filter->handle);
			pthread_mutex_unlock(&filter->run_mutex);
			if (NVCV_SUCCESS != vfxErr)
				error("Error loading AI Greenscreen FX %i", vfxErr);
		}
	}
	if (id == S_FX_BLUR || id == S_FX_BG_BLUR) {
		if (filter->strength != strength) {
			filter->strength = strength;
			vfxErr = NvVFX_SetF32(filter->handle_blur, NVVFX_STRENGTH, filter->strength);
			vfxErr = NvVFX_Load(filter->handle_blur);
		}
	}
}

static void nvvfx_filter_actual_destroy(void *data)
{
	struct nvvfx_data *filter = (struct nvvfx_data *)data;
	if (!nvvfx_loaded) {
		pthread_mutex_destroy(&filter->bg_mutex);
		pthread_mutex_destroy(&filter->run_mutex);
		bfree(filter);
		return;
	}

	os_atomic_set_bool(&filter->processing_stop, true);

	/* myobs: stop the inference worker before the SDK objects go away */
	if (filter->stress_valid) {
		os_atomic_set_bool(&filter->stress_exit, true);
		pthread_join(filter->stress, NULL);
		filter->stress_valid = false;
	}
	if (filter->worker_valid) {
		os_atomic_set_bool(&filter->worker_exit, true);
		os_event_signal(filter->worker_event);
		pthread_join(filter->worker, NULL);
		filter->worker_valid = false;
	}
	os_event_destroy(filter->worker_event);
	pthread_mutex_destroy(&filter->run_mutex);

	/* myobs resources */
	obs_enter_graphics();
	for (int i = 0; i < 2; i++)
		gs_texrender_destroy(filter->mask_hist[i]);
	gs_texrender_destroy(filter->mask_refine);
	gs_texrender_destroy(filter->mask_fh);
	gs_texrender_destroy(filter->mask_fv);
	gs_texrender_destroy(filter->bg_down);
	gs_texrender_destroy(filter->bg_tmp);
	gs_texrender_destroy(filter->bg_src_render);
	gs_image_file_ex_free(&filter->bg_image);
	if (filter->prof) {
		for (int i = 0; i < 4; i++) {
			gs_timer_range_destroy(filter->prof->range[i]);
			gs_timer_destroy(filter->prof->timer[i]);
			gs_timer_destroy(filter->prof->pp_timer[i]);
		}
		bfree(filter->prof);
	}
	obs_leave_graphics();
	if (filter->bg_showing) {
		obs_source_dec_showing(filter->bg_showing);
		obs_source_release(filter->bg_showing);
	}
	obs_weak_source_release(filter->bg_weak);
	bfree(filter->bg_image_path);
	bfree(filter->bg_source_name);
	pthread_mutex_destroy(&filter->bg_mutex);

	if (filter->images_allocated) {
		obs_enter_graphics();
		if (filter->filter_id == S_FX_AIGS)
			gs_texture_destroy(filter->alpha_texture);
		else
			gs_texture_destroy(filter->blur_texture);

		gs_texrender_destroy(filter->render);
		gs_texrender_destroy(filter->render_unorm);
		obs_leave_graphics();
		NvCVImage_Destroy(filter->src_img);
		NvCVImage_Destroy(filter->BGR_src_img);
		NvCVImage_Destroy(filter->A_dst_img);
		NvCVImage_Destroy(filter->dst_img);
		if (filter->filter_id != S_FX_AIGS) {
			NvCVImage_Destroy(filter->blur_BGR_dst_img);
			NvCVImage_Destroy(filter->RGBA_dst_img);
			NvCVImage_Destroy(filter->blur_dst_img);
		}
	}

	if (filter->handle) {
		if (filter->stateObjectHandle) {
			NvVFX_DeallocateState(filter->handle, filter->stateObjectHandle);
		}
		NvVFX_DestroyEffect(filter->handle);
	}
	if (filter->handle_blur) {
		NvVFX_DestroyEffect(filter->handle_blur);
	}
	if (filter->stream)
		NvVFX_CudaStreamDestroy(filter->stream);

	if (filter->effect) {
		obs_enter_graphics();
		gs_effect_destroy(filter->effect);
		obs_leave_graphics();
	}

	bfree(filter);
}

static void nvvfx_filter_destroy(void *data)
{
	obs_queue_task(OBS_TASK_GRAPHICS, nvvfx_filter_actual_destroy, data, false);
}

static void *log_nverror_destroy(struct nvvfx_data *filter, NvCV_Status vfxErr)
{
	const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
	error("Error creating NVIDIA Video FX; error %i: %s", vfxErr, errString);
	nvvfx_filter_destroy(filter);
	return NULL;
}

//---------------------------------------------------------------------------//
// filter creation //

static bool nvvfx_filter_create_internal(struct nvvfx_data *filter)
{
	NvCV_Status vfxErr;
	enum nvvfx_fx_id id = filter->filter_id;
	/* 1. Create FX */
	switch (id) {
	case S_FX_AIGS:
		vfxErr = NvVFX_CreateEffect(NVVFX_FX_GREEN_SCREEN, &filter->handle);
		break;
	case S_FX_BLUR:
		vfxErr = NvVFX_CreateEffect(NVVFX_FX_BGBLUR, &filter->handle_blur);
		break;
	case S_FX_BG_BLUR:
		vfxErr = NvVFX_CreateEffect(NVVFX_FX_GREEN_SCREEN, &filter->handle);
		if (NVCV_SUCCESS != vfxErr)
			log_nverror_destroy(filter, vfxErr);
		vfxErr = NvVFX_CreateEffect(NVVFX_FX_BGBLUR, &filter->handle_blur);
		break;
	default:
		return false;
	}
	if (NVCV_SUCCESS != vfxErr)
		log_nverror_destroy(filter, vfxErr);
	/* debug */
#ifdef _DEBUG
	if (id == S_FX_AIGS || id == S_FX_BG_BLUR) {
		const char *info2;
		vfxErr = NvVFX_GetString(filter->handle, NVVFX_INFO, &info2);
		blog(LOG_DEBUG, "aigs fx settings :%s", info2);
	}
	if (id == S_FX_BLUR || id == S_FX_BG_BLUR) {
		const char *info;
		vfxErr = NvVFX_GetString(filter->handle_blur, NVVFX_INFO, &info);
		blog(LOG_DEBUG, "blur fx settings :%s", info);
	}
#endif
	/* 2. Set models path & initialize CudaStream */
	vfxErr = NvVFX_CudaStreamCreate(&filter->stream);
	if (NVCV_SUCCESS != vfxErr)
		log_nverror_destroy(filter, vfxErr);

	if (id == S_FX_AIGS || id == S_FX_BG_BLUR) {
		char buffer[MAX_PATH];
		char modelDir[MAX_PATH];
		nvvfx_get_sdk_path(buffer, MAX_PATH);
		size_t max_len = sizeof(buffer) / sizeof(char);
		snprintf(modelDir, max_len, "%s\\models", buffer);
		vfxErr = NvVFX_SetString(filter->handle, NVVFX_MODEL_DIRECTORY, modelDir);
		vfxErr = NvVFX_SetCudaStream(filter->handle, NVVFX_CUDA_STREAM, filter->stream);
		if (NVCV_SUCCESS != vfxErr)
			log_nverror_destroy(filter, vfxErr);
	}

	if (id == S_FX_BLUR || id == S_FX_BG_BLUR) {
		vfxErr = NvVFX_SetCudaStream(filter->handle_blur, NVVFX_CUDA_STREAM, filter->stream);
		if (NVCV_SUCCESS != vfxErr)
			log_nverror_destroy(filter, vfxErr);
	}
	return true;
}

static void nvvfx_logger_callback(void *data, const char *msg)
{
	UNUSED_PARAMETER(data);
	blog(LOG_ERROR, "[NVIDIA Video Effect: '%s']", msg);
}

/* myobs: inference worker. Sleeps on an auto-reset event, runs one
 * NvVFX_Run per submitted frame (the graphics thread enqueued the input
 * copy on the same CUDA stream before signalling, so it is ordered), then
 * publishes the result through ai_state. */
static void *nvvfx_worker_thread(void *data)
{
	struct nvvfx_data *filter = data;
	os_set_thread_name("myobs-nvvfx-ai");
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

	for (;;) {
		os_event_wait(filter->worker_event);
		if (os_atomic_load_bool(&filter->worker_exit))
			break;

		pthread_mutex_lock(&filter->run_mutex);
		if (os_atomic_load_long(&filter->ai_state) == 1) {
			NvCV_Status err = NvVFX_Run(filter->handle, 0 /* sync on this thread */);
			filter->ai_err = err;
			os_atomic_set_long(&filter->ai_state, err == NVCV_SUCCESS ? 2 : 3);
		}
		pthread_mutex_unlock(&filter->run_mutex);
	}
	return NULL;
}

static void *nvvfx_stress_thread(void *data)
{
	struct nvvfx_data *filter = data;
	const char *fa = getenv("MYOBS_NV_STRESS_A");
	const char *fb = getenv("MYOBS_NV_STRESS_B");
	const char *img = getenv("MYOBS_NV_STRESS_IMG");
	uint32_t i = 0;
	os_sleep_ms(3000);
	while (!os_atomic_load_bool(&filter->stress_exit)) {
		obs_data_t *s = obs_data_create();
		obs_data_set_int(s, S_MODE, i % 4);
		obs_data_set_double(s, S_THRESHOLDFX, (i % 3) ? 1.0 : 0.6);
		obs_data_set_int(s, S_PROCESSING, 1 + i % 3);
		obs_data_set_int(s, S_PROC_SCALE, (i / 2) % 2 ? 50 : 100);
		obs_data_set_double(s, S_TEMPORAL, (i % 2) * 0.6);
		obs_data_set_double(s, S_REFINE, ((i + 1) % 2) * 0.8);
		obs_data_set_double(s, S_FEATHER, (double)(i % 5));
		obs_data_set_double(s, S_EXPAND, (double)(i % 7) - 3.0);
		obs_data_set_double(s, S_DECON, (i % 3) * 0.5);
		obs_data_set_int(s, S_BG_MODE, i % 5);
		obs_data_set_string(s, S_BG_IMAGE, img ? img : "");
		obs_data_set_string(s, S_BG_SOURCE, "AltBg");
		obs_data_set_double(s, S_LIGHTWRAP, (i % 2) * 0.5);
		obs_source_update(filter->context, s);
		obs_data_release(s);

		obs_source_t *parent = obs_filter_get_parent(filter->context);
		if (parent && fa && fb && i % 3 == 0) {
			obs_data_t *ps = obs_data_create();
			obs_data_set_string(ps, "file", (i / 3) % 2 ? fb : fa);
			obs_source_update(parent, ps);
			obs_data_release(ps);
		}
		if (i % 20 == 0)
			info("stress iteration %u", i);
		i++;
		os_sleep_ms(120);
	}
	return NULL;
}

static void *nvvfx_filter_create(obs_data_t *settings, obs_source_t *context, enum nvvfx_fx_id id)
{
	struct nvvfx_data *filter = (struct nvvfx_data *)bzalloc(sizeof(*filter));
	pthread_mutex_init(&filter->bg_mutex, NULL);
	pthread_mutex_init(&filter->run_mutex, NULL);
	filter->proc_scale = 1.0f;
	if (id == S_FX_AIGS && getenv("MYOBS_NV_PROFILE"))
		filter->prof = bzalloc(sizeof(struct myobs_prof));
	if (!nvvfx_loaded) {
		nvvfx_filter_destroy(filter);
		return NULL;
	}

	NvCV_Status vfxErr;
	filter->context = context;
	filter->mode = -1; // should be 0 or 1; -1 triggers an update
	filter->images_allocated = false;
	filter->processed_frame = true; // start processing when false
	filter->width = 0;
	filter->height = 0;
	filter->initial_render = false;
	os_atomic_set_bool(&filter->processing_stop, false);
	filter->processing_interval = 1;
	filter->processing_counter = 0;
	// set nvvfx_fx_id
	filter->filter_id = id;
	// blur specific
	filter->strength = -1;

#ifdef _DEBUG
	/* sanity check of sdk version */
	if (NvVFX_GetVersion(&filter->version) == NVCV_SUCCESS) {
		uint8_t major = (filter->version >> 24) & 0xff;
		uint8_t minor = (filter->version >> 16) & 0x00ff;
		uint8_t build = (filter->version >> 8) & 0x0000ff;
		uint8_t revision = (filter->version >> 0) & 0x000000ff;
	}
#endif
	/* 1. Create FX */
	/* 2. Set models path & initialize CudaStream */
	if (!nvvfx_filter_create_internal(filter))
		return NULL;

	/* 3. Load effect. */
	char *effect_path = obs_module_file(id != S_FX_AIGS ? "rtx_blur.effect" : "rtx_greenscreen.effect");
	obs_enter_graphics();
	filter->effect = gs_effect_create_from_file(effect_path, NULL);
	bfree(effect_path);
	if (filter->effect) {
		if (id == S_FX_AIGS) {
			filter->threshold_param = gs_effect_get_param_by_name(filter->effect, "threshold");
		} else {
			filter->blur_param = gs_effect_get_param_by_name(filter->effect, "blurred");
		}
		filter->mask_param = gs_effect_get_param_by_name(filter->effect, "mask");
		filter->image_param = gs_effect_get_param_by_name(filter->effect, "image");
		filter->multiplier_param = gs_effect_get_param_by_name(filter->effect, "multiplier");
		if (id == S_FX_AIGS) {
#define GETP(n) filter->p.n = gs_effect_get_param_by_name(filter->effect, #n)
			GETP(prev);
			GETP(srcimg);
			GETP(bgtex);
			GETP(blur_src);
			GETP(texel);
			GETP(proc_texel);
			GETP(blur_dir);
			GETP(blur_step);
			GETP(blur_taps);
			GETP(blur_tent);
			GETP(mask_lo);
			GETP(mask_hi);
			GETP(temporal);
			GETP(remap_center);
			GETP(remap_scale);
			GETP(refine);
			GETP(refine_radius);
			GETP(bg_color);
			GETP(bg_mode);
			GETP(bg_uvscale);
			GETP(lw_strength);
			GETP(lw_radius);
			GETP(decon);
			GETP(decon_radius);
#undef GETP
		}
	}
	obs_leave_graphics();

	/* 4. Allocate state for the AIGS & background blur */
	if (get_lib_version() >= MIN_VFX_LOGGER_VERSION && id != S_FX_BLUR) {
		vfxErr = NvVFX_AllocateState(filter->handle, &filter->stateObjectHandle);
		if (NVCV_SUCCESS != vfxErr)
			return log_nverror_destroy(filter, vfxErr);
		vfxErr = NvVFX_SetStateObjectHandleArray(filter->handle, NVVFX_STATE, &filter->stateObjectHandle);
		if (NVCV_SUCCESS != vfxErr)
			return log_nverror_destroy(filter, vfxErr);
	}

	if (!filter->effect) {
		nvvfx_filter_destroy(filter);
		return NULL;
	}

	nvvfx_filter_update(filter, settings);

	/* Setup NVIDIA logger */
	if (get_lib_version() >= MIN_VFX_LOGGER_VERSION)
		vfxErr = NvVFX_ConfigureLogger(NVCV_LOG_ERROR, NULL, &nvvfx_logger_callback, filter);

	/* myobs: AI off the graphics thread (MYOBS_NV_SYNC=1 forces the old path) */
	if (id == S_FX_AIGS && !getenv("MYOBS_NV_SYNC") && os_event_init(&filter->worker_event, OS_EVENT_TYPE_AUTO) == 0) {
		if (pthread_create(&filter->worker, NULL, nvvfx_worker_thread, filter) == 0) {
			filter->worker_valid = true;
			filter->async_ai = true;
		} else {
			warn("could not start the inference thread, running synchronously");
		}
	}
	if (id == S_FX_AIGS && getenv("MYOBS_NV_STRESS") &&
	    pthread_create(&filter->stress, NULL, nvvfx_stress_thread, filter) == 0)
		filter->stress_valid = true;

	return filter;
}

static void *nv_greenscreen_filter_create(obs_data_t *settings, obs_source_t *context)
{
	return nvvfx_filter_create(settings, context, S_FX_AIGS);
}

static void *nv_blur_filter_create(obs_data_t *settings, obs_source_t *context)
{
	return nvvfx_filter_create(settings, context, S_FX_BLUR);
}

static void *nv_background_blur_filter_create(obs_data_t *settings, obs_source_t *context)
{
	return nvvfx_filter_create(settings, context, S_FX_BG_BLUR);
}

static void nvvfx_filter_reset(void *data, calldata_t *calldata)
{
	struct nvvfx_data *filter = (struct nvvfx_data *)data;
	NvCV_Status vfxErr;

	os_atomic_set_bool(&filter->processing_stop, true);
	// [A] first destroy
	if (filter->handle) {
		if (filter->stateObjectHandle) {
			NvVFX_DeallocateState(filter->handle, filter->stateObjectHandle);
		}
		NvVFX_DestroyEffect(filter->handle);
	}
	if (filter->handle_blur) {
		NvVFX_DestroyEffect(filter->handle_blur);
	}
	if (filter->stream) {
		NvVFX_CudaStreamDestroy(filter->stream);
	}

	// [B] recreate
	/* 1. Create FX */
	/* 2. Set models path & initialize CudaStream */
	if (!nvvfx_filter_create_internal(filter))
		return;

	/* 3. load FX */
	if (filter->filter_id != S_FX_BLUR) {
		vfxErr = NvVFX_SetU32(filter->handle, NVVFX_MODE, filter->mode);
		if (NVCV_SUCCESS != vfxErr)
			error("Error loading NVIDIA Video FX %i", vfxErr);
		// reallocate state object
		vfxErr = NvVFX_AllocateState(filter->handle, &filter->stateObjectHandle);
		vfxErr = NvVFX_SetStateObjectHandleArray(filter->handle, NVVFX_STATE, &filter->stateObjectHandle);
		vfxErr = NvVFX_Load(filter->handle);
		if (NVCV_SUCCESS != vfxErr)
			error("Error loading NVIDIA Video FX %i", vfxErr);
	}
	if (filter->filter_id != S_FX_AIGS) {
		vfxErr = NvVFX_SetF32(filter->handle_blur, NVVFX_STRENGTH, filter->strength);
		if (NVCV_SUCCESS != vfxErr)
			error("Error loading NVIDIA Video FX %i", vfxErr);
		vfxErr = NvVFX_Load(filter->handle_blur);
		if (NVCV_SUCCESS != vfxErr)
			error("Error loading blur FX %i", vfxErr);
	}

	filter->images_allocated = false;
	os_atomic_set_bool(&filter->processing_stop, false);
}

//---------------------------------------------------------------------------//
// intialization of images //

static bool create_alpha_texture(struct nvvfx_data *filter)
{
	NvCV_Status vfxErr;
	uint32_t width = filter->proc_width;
	uint32_t height = filter->proc_height;

	/* 1. create alpha texture */
	if (filter->alpha_texture) {
		gs_texture_destroy(filter->alpha_texture);
	}
	filter->alpha_texture = gs_texture_create(width, height, GS_A8, 1, NULL, 0);
	if (filter->alpha_texture == NULL) {
		error("Alpha texture couldn't be created");
		return false;
	}
	struct ID3D11Texture2D *d11texture = (struct ID3D11Texture2D *)gs_texture_get_obj(filter->alpha_texture);

	/* 2. Create NvCVImage which will hold final alpha texture. */
	if (!filter->dst_img)
		NvCVImage_Create(width, height, NVCV_A, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1, &filter->dst_img);
	vfxErr = NvCVImage_InitFromD3D11Texture(filter->dst_img, d11texture);
	if (vfxErr != NVCV_SUCCESS) {
		const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
		error("Error passing dst ID3D11Texture to img; error %i: %s", vfxErr, errString);
		return false;
	}

	return true;
}

static bool create_blur_texture(struct nvvfx_data *filter)
{
	NvCV_Status vfxErr;
	uint32_t width = filter->proc_width;
	uint32_t height = filter->proc_height;

	/* 1. Create blur texture */
	if (filter->blur_texture) {
		gs_texture_destroy(filter->blur_texture);
	}
	filter->blur_texture = gs_texture_create(width, height, GS_RGBA_UNORM, 1, NULL, 0);
	if (filter->blur_texture == NULL) {
		error("Blur texture couldn't be created");
		return false;
	}
	struct ID3D11Texture2D *d11texture = (struct ID3D11Texture2D *)gs_texture_get_obj(filter->blur_texture);

	/* 2. Create NvCVImage which will hold final blur texture */
	if (!filter->blur_dst_img)
		NvCVImage_Create(width, height, NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1, &filter->blur_dst_img);
	vfxErr = NvCVImage_InitFromD3D11Texture(filter->blur_dst_img, d11texture);
	if (vfxErr != NVCV_SUCCESS) {
		const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
		error("Error passing dst ID3D11Texture to img; error %i: %s", vfxErr, errString);
		return false;
	}

	return true;
}

static bool create_texrenders(struct nvvfx_data *filter)
{
	if (filter->render)
		gs_texrender_destroy(filter->render);
	filter->render = gs_texrender_create(gs_get_format_from_space(filter->space), GS_ZS_NONE);
	if (!filter->render) {
		error("Failed to create render texrenderer");
		return false;
	}
	if (filter->render_unorm)
		gs_texrender_destroy(filter->render_unorm);
	filter->render_unorm = gs_texrender_create(GS_BGRA_UNORM, GS_ZS_NONE);
	if (!filter->render_unorm) {
		error("Failed to create render_unorm texrenderer");
		return false;
	}

	return true;
}

static bool init_blur_images(struct nvvfx_data *filter)
{
	uint32_t width = filter->proc_width;
	uint32_t height = filter->proc_height;
	enum nvvfx_fx_id id = filter->filter_id;

	/* 1. Create and allocate Blur BGR NvCVimage (blur FX dst) */
	NvCVImage_Create(width, height, NVCV_BGR, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1, &filter->blur_BGR_dst_img);
	NvCVImage_Alloc(filter->blur_BGR_dst_img, width, height, NVCV_BGR, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1);

	/* 2. Create dst NvCVImage */
	if (filter->RGBA_dst_img) {
		NvCVImage_Realloc(filter->RGBA_dst_img, width, height, NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1);
	} else {
		NvCVImage_Create(width, height, NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1, &filter->RGBA_dst_img);
		NvCVImage_Alloc(filter->RGBA_dst_img, width, height, NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1);
	}

	/* 3. Set input & output images for nv blur FX */
	NvVFX_SetImage(filter->handle_blur, NVVFX_INPUT_IMAGE, filter->BGR_src_img);
	if (id != S_FX_BLUR)
		NvVFX_SetImage(filter->handle_blur, NVVFX_INPUT_IMAGE_1, filter->A_dst_img);
	else
		NvVFX_SetImage(filter->handle_blur, NVVFX_INPUT_IMAGE_1, NULL);

	NvVFX_SetImage(filter->handle_blur, NVVFX_OUTPUT_IMAGE, filter->blur_BGR_dst_img);

	if (NvVFX_Load(filter->handle_blur) != NVCV_SUCCESS) {
		error("Error loading blur FX");
		return false;
	}

	return true;
}

static void init_images_locked(struct nvvfx_data *filter)
{
	NvCV_Status vfxErr;
	/* NV images run at the inference resolution (equal to the source
	 * resolution unless AIGS processes at a lower resolution) */
	uint32_t width = filter->proc_width;
	uint32_t height = filter->proc_height;

	filter->final_mask = NULL;
	filter->mask_valid = false;
	filter->mask_updated = false;
	filter->hist_valid = false;
	filter->bg_texture = NULL;

	/* 1. Create alpha texture & associated NvCVImage */
	if (filter->filter_id == S_FX_BG_BLUR || filter->filter_id == S_FX_AIGS) {
		if (!create_alpha_texture(filter))
			goto fail;
	}
	/* 2. Create blur texture & associated NvCVImage */
	if (filter->filter_id == S_FX_BG_BLUR || filter->filter_id == S_FX_BLUR) {
		if (!create_blur_texture(filter))
			goto fail;
	}
	/* 3. Create texrenders */
	if (!create_texrenders(filter))
		goto fail;

	/* 4. Create and allocate BGR NvCVImage (alpha mask FX src) */
	if (filter->BGR_src_img) {
		NvCVImage_Realloc(filter->BGR_src_img, width, height, NVCV_BGR, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1);
	} else {
		NvCVImage_Create(width, height, NVCV_BGR, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1, &filter->BGR_src_img);
		NvCVImage_Alloc(filter->BGR_src_img, width, height, NVCV_BGR, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1);
	}

	/* 5. Create and allocate Alpha NvCVimage (mask fx dst). */
	if (filter->A_dst_img) {
		NvCVImage_Realloc(filter->A_dst_img, width, height, NVCV_A, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1);
	} else {
		NvCVImage_Create(width, height, NVCV_A, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1, &filter->A_dst_img);
		NvCVImage_Alloc(filter->A_dst_img, width, height, NVCV_A, NVCV_U8, NVCV_CHUNKY, NVCV_GPU, 1);
	}

	/* 6. Init blur images */
	if (filter->filter_id == S_FX_BLUR || filter->filter_id == S_FX_BG_BLUR) {
		if (!init_blur_images(filter))
			goto fail;
	}

	/* 7. Pass settings for AIGS (AI Greenscreen) FX */
	if (filter->filter_id == S_FX_BG_BLUR || filter->filter_id == S_FX_AIGS) {
		NvVFX_SetImage(filter->handle, NVVFX_INPUT_IMAGE, filter->BGR_src_img);
		NvVFX_SetImage(filter->handle, NVVFX_OUTPUT_IMAGE, filter->A_dst_img);
		if (width)
			NvVFX_SetU32(filter->handle, NVVFX_MAX_INPUT_WIDTH, width);
		if (height)
			NvVFX_SetU32(filter->handle, NVVFX_MAX_INPUT_HEIGHT, height);
		vfxErr = NvVFX_Load(filter->handle);
		if (NVCV_SUCCESS != vfxErr)
			error("Error loading AI Greenscreen FX %i", vfxErr);
	}
	filter->images_allocated = true;
	return;
fail:
	error("Error during allocation of images");
	os_atomic_set_bool(&filter->processing_stop, true);
	return;
}

/* Re-allocation waits for an in-flight inference and drops its result */
static void init_images(struct nvvfx_data *filter)
{
	pthread_mutex_lock(&filter->run_mutex);
	init_images_locked(filter);
	os_atomic_set_long(&filter->ai_state, 0);
	pthread_mutex_unlock(&filter->run_mutex);
}

//---------------------------------------------------------------------------//
// video processing functions //
enum nvvfx_run_mode { SYNC, ASYNC };
static bool process_texture(struct nvvfx_data *filter);

/* myobs: graphics thread half 1: D3D source texture -> SDK input (CUDA, async) */
static bool submit_src(struct nvvfx_data *filter)
{
	NvCV_Status vfxErr = NvCVImage_MapResource(filter->src_img, filter->stream);
	if (vfxErr != NVCV_SUCCESS) {
		error("Error mapping resource for source texture; error %i : %s", vfxErr,
		      NvCV_GetErrorStringFromCode(vfxErr));
		return false;
	}
	vfxErr = NvCVImage_Transfer(filter->src_img, filter->BGR_src_img, 1.0f, filter->stream, NULL);
	NvCV_Status unmapErr = NvCVImage_UnmapResource(filter->src_img, filter->stream);
	if (vfxErr != NVCV_SUCCESS || unmapErr != NVCV_SUCCESS) {
		error("Error converting src to BGR img; error %i/%i", vfxErr, unmapErr);
		return false;
	}
	return true;
}

/* myobs: graphics thread half 2: finished SDK mask -> D3D alpha texture.
 * Unmap orders the copy before any later D3D work that samples it. */
static bool consume_mask(struct nvvfx_data *filter)
{
	NvCV_Status vfxErr = NvCVImage_MapResource(filter->dst_img, filter->stream);
	if (vfxErr != NVCV_SUCCESS) {
		error("Error mapping resource for dst texture; error %i: %s", vfxErr,
		      NvCV_GetErrorStringFromCode(vfxErr));
		return false;
	}
	vfxErr = NvCVImage_Transfer(filter->A_dst_img, filter->dst_img, 1.0f, filter->stream, NULL);
	NvCV_Status unmapErr = NvCVImage_UnmapResource(filter->dst_img, filter->stream);
	if (vfxErr != NVCV_SUCCESS || unmapErr != NVCV_SUCCESS) {
		error("Error transferring mask to alpha texture; error %i/%i", vfxErr, unmapErr);
		return false;
	}
	return true;
}

/* myobs: async AI step for one frame. Returns false only on a fatal error.
 * Consumes a finished mask first (so its copy is queued before the next
 * inference can overwrite the SDK output), then submits a new frame if the
 * worker is idle. Never waits for the AI. */
static bool process_async(struct nvvfx_data *filter, bool want_submit)
{
	long st = os_atomic_load_long(&filter->ai_state);
	if (st == 2) {
		if (pthread_mutex_trylock(&filter->run_mutex) != 0)
			return true; /* update() is reloading the model, next frame */
		if (consume_mask(filter)) {
			filter->mask_updated = true;
			if (filter->prof)
				filter->prof->masks++;
		}
		pthread_mutex_unlock(&filter->run_mutex);
		os_atomic_set_long(&filter->ai_state, 0);
		st = 0;
	} else if (st == 3) {
		NvCV_Status err = filter->ai_err;
		error("Error running the AIGS FX; error %i: %s", err, NvCV_GetErrorStringFromCode(err));
		pthread_mutex_lock(&filter->run_mutex);
		os_atomic_set_long(&filter->ai_state, 0);
		if (err == NVCV_ERR_CUDA)
			nvvfx_filter_reset(filter, NULL);
		pthread_mutex_unlock(&filter->run_mutex);
		return true;
	}

	if (st == 0 && want_submit) {
		/* the worker is idle, so the stream/SDK are ours; trylock only
		 * fails while update() reloads the model: skip this frame then */
		if (pthread_mutex_trylock(&filter->run_mutex) != 0)
			return true;
		bool ok = submit_src(filter);
		pthread_mutex_unlock(&filter->run_mutex);
		if (!ok)
			return false;
		os_atomic_set_long(&filter->ai_state, 1);
		os_event_signal(filter->worker_event);
	}
	return true;
}

static bool process_texture(struct nvvfx_data *filter)
{
	enum nvvfx_fx_id id = filter->filter_id;
	CUstream process_stream = filter->stream;

	/* 1. Map src img holding texture. */
	NvCV_Status vfxErr = NvCVImage_MapResource(filter->src_img, process_stream);
	if (vfxErr != NVCV_SUCCESS) {
		const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
		error("Error mapping resource for source texture; error %i : %s", vfxErr, errString);
		goto fail;
	}

	/* 2. Convert to BGR. */
	vfxErr = NvCVImage_Transfer(filter->src_img, filter->BGR_src_img, 1.0f, process_stream, NULL);
	if (vfxErr != NVCV_SUCCESS) {
		const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
		error("Error converting src to BGR img; error %i: %s", vfxErr, errString);
		goto fail;
	}
	vfxErr = NvCVImage_UnmapResource(filter->src_img, process_stream);
	if (vfxErr != NVCV_SUCCESS) {
		const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
		error("Error unmapping resource for src texture; error %i: %s", vfxErr, errString);
		goto fail;
	}

	/* 3. Run AIGS (AI Greenscreen) fx */
	if (id != S_FX_BLUR) {
		vfxErr = NvVFX_Run(filter->handle, SYNC);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error running the AIGS FX; error %i: %s", vfxErr, errString);
			if (vfxErr == NVCV_ERR_CUDA)
				nvvfx_filter_reset(filter, NULL);
		} else {
			filter->mask_updated = true;
		}

		/* 4. Map dst alpha texture before transfer from dst img provided by AIGS FX */
		vfxErr = NvCVImage_MapResource(filter->dst_img, filter->stream);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error mapping resource for dst texture; error %i: %s", vfxErr, errString);
			goto fail;
		}

		vfxErr = NvCVImage_Transfer(filter->A_dst_img, filter->dst_img, 1.0f, filter->stream, NULL);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error transferring mask to alpha texture; error %i: %s ", vfxErr, errString);
			goto fail;
		}

		vfxErr = NvCVImage_UnmapResource(filter->dst_img, filter->stream);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error unmapping resource for dst texture; error %i: %s", vfxErr, errString);
			goto fail;
		}
	}
	/* 5. BLUR FX */
	if (id != S_FX_AIGS) {
		/* 5a. Run BLUR FX except for AIGS */
		vfxErr = NvVFX_Run(filter->handle_blur, SYNC);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error running the BLUR FX; error %i: %s", vfxErr, errString);
			if (vfxErr == NVCV_ERR_CUDA)
				nvvfx_filter_reset(filter, NULL);
		}
		/* 5b. Transfer blur result to an intermediate dst [RGBA, chunky, u8] */
		vfxErr = NvCVImage_Transfer(filter->blur_BGR_dst_img, filter->RGBA_dst_img, 1.0f, filter->stream, NULL);
		if (vfxErr != NVCV_SUCCESS) {
			error("Error transferring blurred to intermediate img [RGBA, chunky, u8], error %i, ", vfxErr);
			goto fail;
		}

		/* 5c. Map blur dst texture before transfer from dst img provided by FX */
		vfxErr = NvCVImage_MapResource(filter->blur_dst_img, filter->stream);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error mapping resource for dst texture; error %i: %s", vfxErr, errString);
			goto fail;
		}

		vfxErr = NvCVImage_Transfer(filter->RGBA_dst_img, filter->blur_dst_img, 1.0f, filter->stream, NULL);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error transferring mask to alpha texture; error %i: %s ", vfxErr, errString);
			goto fail;
		}

		vfxErr = NvCVImage_UnmapResource(filter->blur_dst_img, filter->stream);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error unmapping resource for dst texture; error %i: %s", vfxErr, errString);
			goto fail;
		}
	}

	return true;
fail:
	os_atomic_set_bool(&filter->processing_stop, true);
	return false;
}

static struct obs_source_frame *nvvfx_filter_video(void *data, struct obs_source_frame *frame)
{
	struct nvvfx_data *filter = (struct nvvfx_data *)data;
	filter->got_new_frame = true;
	return frame;
}

/* myobs: background source management (graphics thread) */
static void myobs_bg_source_release(struct nvvfx_data *filter)
{
	if (filter->bg_showing) {
		obs_source_dec_showing(filter->bg_showing);
		obs_source_release(filter->bg_showing);
		filter->bg_showing = NULL;
	}
}

static void myobs_bg_source_tick(struct nvvfx_data *filter, obs_source_t *parent)
{
	pthread_mutex_lock(&filter->bg_mutex);
	/* also retry (about once a second) while the named source does not exist yet */
	if (filter->bg_source_dirty || (!filter->bg_weak && filter->bg_source_name && *filter->bg_source_name &&
					++filter->bg_retry % 60 == 0)) {
		filter->bg_source_dirty = false;
		obs_weak_source_release(filter->bg_weak);
		filter->bg_weak = NULL;
		if (filter->bg_source_name && *filter->bg_source_name) {
			obs_source_t *s = obs_get_source_by_name(filter->bg_source_name);
			if (s) {
				filter->bg_weak = obs_source_get_weak_source(s);
				obs_source_release(s);
			}
		}
	}
	pthread_mutex_unlock(&filter->bg_mutex);

	obs_source_t *s = filter->bg_mode == BG_SOURCE && filter->bg_weak ? obs_weak_source_get_source(filter->bg_weak)
										  : NULL;
	if (s == parent) {
		obs_source_release(s);
		s = NULL;
	}
	if (s != filter->bg_showing) {
		myobs_bg_source_release(filter);
		if (s) {
			filter->bg_showing = obs_source_get_ref(s);
			obs_source_inc_showing(filter->bg_showing);
		}
	}
	obs_source_release(s);
}

static void nvvfx_filter_tick(void *data, float t)
{
	UNUSED_PARAMETER(t);

	struct nvvfx_data *filter = (struct nvvfx_data *)data;

	if (filter->processing_stop) {
		return;
	}
	if (!obs_filter_get_target(filter->context)) {
		return;
	}
	obs_source_t *target = obs_filter_get_target(filter->context);

	filter->target_valid = true;

	const uint32_t cx = obs_source_get_base_width(target);
	const uint32_t cy = obs_source_get_base_height(target);

	// initially the sizes are 0
	if (!cx || !cy) {
		filter->target_valid = false;
		return;
	}

	/* minimum size supported by SDK is (512,288) */
	if (filter->filter_id != S_FX_BLUR) {
		filter->target_valid = cx >= 512 && cy >= 288;
		if (!filter->target_valid) {
			if (!filter->size_warned)
				error("Size must be larger than (512,288)");
			filter->size_warned = true;
			return;
		}
		filter->size_warned = false;
	}

	/* myobs: zero cost while the source is not shown anywhere */
	obs_source_t *parent = obs_filter_get_parent(filter->context);
	if (parent && !obs_source_showing(parent)) {
		myobs_bg_source_release(filter);
		return;
	}

	/* myobs: optional lower inference resolution (never below SDK min) */
	uint32_t pw = cx, ph = cy;
	if (filter->filter_id == S_FX_AIGS && filter->proc_scale < 0.999f) {
		float s = filter->proc_scale;
		s = fmaxf(s, 512.0f / (float)cx);
		s = fmaxf(s, 288.0f / (float)cy);
		if (s < 0.999f) {
			pw = (uint32_t)((float)cx * s + 0.5f);
			ph = (uint32_t)((float)cy * s + 0.5f);
			pw = pw < 512 ? 512 : pw;
			ph = ph < 288 ? 288 : ph;
		}
	}

	if (cx != filter->width || cy != filter->height || pw != filter->proc_width || ph != filter->proc_height) {
		filter->images_allocated = false;
		filter->width = cx;
		filter->height = cy;
		filter->proc_width = pw;
		filter->proc_height = ph;
	}
	if (!filter->images_allocated) {
		obs_enter_graphics();
		init_images(filter);
		obs_leave_graphics();
		filter->initial_render = false;
	}

	if (filter->filter_id == S_FX_AIGS)
		myobs_bg_source_tick(filter, parent);

	filter->processed_frame = false;
}

static const char *get_tech_name_and_multiplier(enum gs_color_space current_space, enum gs_color_space source_space,
						float *multiplier)
{
	const char *tech_name = "Draw";
	*multiplier = 1.f;

	switch (source_space) {
	case GS_CS_SRGB:
	case GS_CS_SRGB_16F:
		if (current_space == GS_CS_709_SCRGB) {
			tech_name = "DrawMultiply";
			*multiplier = obs_get_video_sdr_white_level() / 80.0f;
		}
		break;
	case GS_CS_709_EXTENDED:
		switch (current_space) {
		case GS_CS_SRGB:
		case GS_CS_SRGB_16F:
			tech_name = "DrawTonemap";
			break;
		case GS_CS_709_SCRGB:
			tech_name = "DrawMultiply";
			*multiplier = obs_get_video_sdr_white_level() / 80.0f;
		}
		break;
	case GS_CS_709_SCRGB:
		switch (current_space) {
		case GS_CS_SRGB:
		case GS_CS_SRGB_16F:
			tech_name = "DrawMultiplyTonemap";
			*multiplier = 80.0f / obs_get_video_sdr_white_level();
			break;
		case GS_CS_709_EXTENDED:
			tech_name = "DrawMultiply";
			*multiplier = 80.0f / obs_get_video_sdr_white_level();
		}
	}

	return tech_name;
}

/* ---------------- myobs: mask post-processing & background ---------------- */

static inline gs_texrender_t *myobs_tr(gs_texrender_t **tr, enum gs_color_format fmt)
{
	if (!*tr)
		*tr = gs_texrender_create(fmt, GS_ZS_NONE);
	return *tr;
}

/* One fullscreen-triangle pass into a texrender (textures are only
 * re-created by libobs when the size changes) */
static gs_texture_t *myobs_pass(struct nvvfx_data *filter, gs_texrender_t *tr, uint32_t w, uint32_t h,
				const char *tech)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return NULL;
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_load_vertexbuffer(NULL);
	gs_load_indexbuffer(NULL);
	while (gs_effect_loop(filter->effect, tech))
		gs_draw(GS_TRIS, 0, 3);
	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

static void myobs_set_blur(struct nvvfx_data *filter, gs_texture_t *src, float radius_px, float dx, float dy,
			   bool tent)
{
	float taps = ceilf(radius_px);
	taps = taps < 1.0f ? 1.0f : taps > 16.0f ? 16.0f : taps;
	struct vec2 dir;
	vec2_set(&dir, dx, dy);
	gs_effect_set_texture(filter->p.blur_src, src);
	gs_effect_set_vec2(filter->p.blur_dir, &dir);
	gs_effect_set_float(filter->p.blur_step, radius_px / taps);
	gs_effect_set_float(filter->p.blur_taps, taps);
	gs_effect_set_float(filter->p.blur_tent, tent ? 1.0f : 0.0f);
}

/* Runs only when a new AI mask arrived or settings changed:
 * threshold/contrast + temporal -> color-aware refine -> erode/expand + feather */
static void myobs_process_mask(struct nvvfx_data *filter, bool fresh)
{
	const uint32_t w = filter->width, h = filter->height;
	gs_texture_t *src = gs_texrender_get_texture(filter->render);
	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)w, 1.0f / (float)h);

	gs_blend_state_push();
	gs_enable_blending(false);
	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);

	/* note: every technique end clears all effect params, so each pass
	 * sets everything it reads right before drawing */

	/* 1. threshold/contrast + adaptive temporal smoothing (ping-pong) */
	const int cur = filter->hist_cur ^ 1;
	const bool use_prev = fresh && filter->hist_valid && filter->temporal > 0.0f;
	float hi = fminf(filter->threshold, 0.95f);
	float lo = hi - fmaxf(filter->mask_soft, 0.005f);
	gs_effect_set_texture(filter->mask_param, filter->alpha_texture);
	gs_effect_set_texture(filter->p.prev,
			      use_prev ? gs_texrender_get_texture(filter->mask_hist[filter->hist_cur]) : NULL);
	gs_effect_set_float(filter->p.mask_lo, lo);
	gs_effect_set_float(filter->p.mask_hi, hi);
	gs_effect_set_float(filter->p.temporal, use_prev ? filter->temporal : 0.0f);
	gs_texture_t *m = myobs_pass(filter, myobs_tr(&filter->mask_hist[cur], GS_R16F), w, h, "Prep");
	if (!m)
		goto done;
	if (fresh || !filter->hist_valid) {
		filter->hist_cur = cur;
		filter->hist_valid = true;
	}

	/* 2. color-aware edge refinement, also upsamples low-res inference */
	if (filter->refine > 0.0f) {
		float up = (float)w / (float)filter->proc_width;
		gs_effect_set_texture(filter->p.blur_src, m);
		gs_effect_set_vec2(filter->p.texel, &texel);
		gs_effect_set_texture_srgb(filter->p.srcimg, src);
		gs_effect_set_float(filter->p.refine, filter->refine);
		gs_effect_set_float(filter->p.refine_radius, fmaxf(3.0f, 2.0f * up));
		gs_texture_t *r = myobs_pass(filter, myobs_tr(&filter->mask_refine, GS_R16F), w, h, "Refine");
		if (r)
			m = r;
	}

	/* 3. erode/expand + feather: box blur gives a linear ramp of width 2R
	 * around the edge, then the 0.5 contour is moved by E px and the ramp
	 * is rescaled to 2F px */
	if (filter->feather > 0.0f || filter->expand != 0.0f) {
		const float F = fmaxf(filter->feather, 0.5f);
		const float E = filter->expand;
		const float R = F + fabsf(E);
		myobs_set_blur(filter, m, R, texel.x, 0.0f, false);
		gs_texture_t *fh = myobs_pass(filter, myobs_tr(&filter->mask_fh, GS_R16F), w, h, "Blur");
		if (fh) {
			myobs_set_blur(filter, fh, R, 0.0f, texel.y, false);
			gs_effect_set_float(filter->p.remap_center, 0.5f - E / (2.0f * R));
			gs_effect_set_float(filter->p.remap_scale, R / F);
			gs_texture_t *fv =
				myobs_pass(filter, myobs_tr(&filter->mask_fv, GS_R16F), w, h, "BlurRemap");
			if (fv)
				m = fv;
		}
	}

	filter->final_mask = m;
done:
	gs_enable_framebuffer_srgb(prev_srgb);
	gs_blend_state_pop();
}

/* Per processed frame: prepare the background texture */
static void myobs_process_bg(struct nvvfx_data *filter)
{
	filter->bg_texture = NULL;
	filter->bg_uvscale[0] = filter->bg_uvscale[1] = 1.0f;

	const uint32_t w = filter->width, h = filter->height;
	uint32_t bw = 0, bh = 0;

	switch (filter->bg_mode) {
	case BG_BLUR: {
		if (!filter->final_mask)
			return;
		const uint32_t lw = (w + 3) / 4, lh = (h + 3) / 4;
		struct vec2 texel;
		vec2_set(&texel, 1.0f / (float)w, 1.0f / (float)h);

		gs_blend_state_push();
		gs_enable_blending(false);
		const bool prev_srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(false);

		gs_effect_set_vec2(filter->p.texel, &texel);
		gs_effect_set_texture_srgb(filter->p.srcimg, gs_texrender_get_texture(filter->render));
		gs_effect_set_texture(filter->mask_param, filter->final_mask);
		gs_texture_t *d = myobs_pass(filter, myobs_tr(&filter->bg_down, GS_RGBA16F), lw, lh, "BgDown");
		const float r = fmaxf(filter->bg_blur * 0.25f, 0.5f);
		if (d) {
			myobs_set_blur(filter, d, r, 1.0f / (float)lw, 0.0f, true);
			gs_texture_t *t = myobs_pass(filter, myobs_tr(&filter->bg_tmp, GS_RGBA16F), lw, lh, "Blur");
			if (t) {
				myobs_set_blur(filter, t, r, 0.0f, 1.0f / (float)lh, true);
				filter->bg_texture = myobs_pass(filter, filter->bg_down, lw, lh, "Blur");
			}
		}

		gs_enable_framebuffer_srgb(prev_srgb);
		gs_blend_state_pop();
		return;
	}
	case BG_IMAGE:
		filter->bg_texture = filter->bg_image.texture;
		bw = filter->bg_image.cx;
		bh = filter->bg_image.cy;
		break;
	case BG_SOURCE: {
		obs_source_t *s = filter->bg_showing;
		if (!s)
			return;
		bw = obs_source_get_width(s);
		bh = obs_source_get_height(s);
		if (!bw || !bh)
			return;
		gs_texrender_t *tr = myobs_tr(&filter->bg_src_render, GS_RGBA);
		gs_texrender_reset(tr);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		if (gs_texrender_begin_with_color_space(tr, bw, bh, GS_CS_SRGB)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)bw, 0.0f, (float)bh, -100.0f, 100.0f);
			filter->rendering_bg = true;
			obs_source_video_render(s);
			filter->rendering_bg = false;
			gs_texrender_end(tr);
			filter->bg_texture = gs_texrender_get_texture(tr);
		}
		gs_blend_state_pop();
		break;
	}
	default:
		return;
	}

	/* cover: fill the frame, crop the background, keep its aspect */
	if (filter->bg_texture && bw && bh) {
		const float ab = (float)bw / (float)bh, ao = (float)w / (float)h;
		if (ab > ao)
			filter->bg_uvscale[0] = ao / ab;
		else
			filter->bg_uvscale[1] = ab / ao;
	}
}

/* Final composite uniforms: processed mask, decontamination, background, light wrap */
static void myobs_set_draw_params(struct nvvfx_data *filter)
{
	const float w = (float)filter->width, h = (float)filter->height;
	struct vec2 texel, uvs;
	vec2_set(&texel, 1.0f / w, 1.0f / h);
	vec2_set(&uvs, filter->bg_uvscale[0], filter->bg_uvscale[1]);

	gs_effect_set_texture(filter->mask_param, filter->final_mask);
	gs_effect_set_texture_srgb(filter->p.srcimg, gs_texrender_get_texture(filter->render));
	gs_effect_set_vec2(filter->p.texel, &texel);

	const float up = w / (float)filter->proc_width;
	const float edge = fmaxf(fmaxf(filter->feather + fabsf(filter->expand) + 1.0f, 2.0f * up), 3.0f);
	gs_effect_set_float(filter->p.decon, filter->decon);
	gs_effect_set_float(filter->p.decon_radius, edge);

	float mode = 0.0f;
	switch (filter->bg_mode) {
	case BG_COLOR:
		mode = 1.0f;
		break;
	case BG_IMAGE:
		/* re-read: the image may be swapped by update() between renders */
		filter->bg_texture = filter->bg_image.texture;
		mode = filter->bg_texture ? 2.0f : 0.0f;
		break;
	case BG_SOURCE:
		mode = filter->bg_texture ? 2.0f : 0.0f;
		break;
	case BG_BLUR:
		mode = filter->bg_texture ? 3.0f : 0.0f;
		break;
	}
	gs_effect_set_float(filter->p.bg_mode, mode);
	gs_effect_set_vec4(filter->p.bg_color, &filter->bg_color);
	gs_effect_set_vec2(filter->p.bg_uvscale, &uvs);
	if (mode >= 3.0f)
		gs_effect_set_texture(filter->p.bgtex, filter->bg_texture);
	else
		gs_effect_set_texture_srgb(filter->p.bgtex, filter->bg_texture);
	gs_effect_set_float(filter->p.lw_strength, mode > 0.0f ? filter->lw_strength : 0.0f);
	gs_effect_set_float(filter->p.lw_radius, filter->lw_radius);
}

static void draw_greenscreen_blur(struct nvvfx_data *filter, bool has_blur)
{
	const enum gs_color_space source_space = filter->space;
	float multiplier;
	const char *technique = get_tech_name_and_multiplier(gs_get_color_space(), source_space, &multiplier);
	const enum gs_color_format format = gs_get_format_from_space(source_space);

	if (obs_source_process_filter_begin_with_color_space(filter->context, format, source_space,
							     OBS_ALLOW_DIRECT_RENDERING)) {
		gs_effect_set_texture(filter->mask_param, filter->alpha_texture);
		if (has_blur) {
			gs_effect_set_texture_srgb(filter->blur_param, filter->blur_texture);
		} else {
			gs_effect_set_float(filter->threshold_param, min(filter->threshold, 0.95f));
		}
		if (filter->filter_id == S_FX_AIGS)
			myobs_set_draw_params(filter);
		gs_effect_set_texture_srgb(filter->image_param, gs_texrender_get_texture(filter->render));
		gs_effect_set_float(filter->multiplier_param, multiplier);

		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

		obs_source_process_filter_tech_end(filter->context, filter->effect, 0, 0, technique);

		gs_blend_state_pop();
	}
}

static void nvvfx_filter_render(void *data, gs_effect_t *effect, bool has_blur)
{
	NvCV_Status vfxErr;
	struct nvvfx_data *filter = (struct nvvfx_data *)data;

	if (filter->processing_stop || (has_blur && filter->strength == 0) || filter->rendering_bg) {
		obs_source_skip_video_filter(filter->context);
		return;
	}

	obs_source_t *const target = obs_filter_get_target(filter->context);
	obs_source_t *const parent = obs_filter_get_parent(filter->context);

	/* Skip if processing of a frame hasn't yet started */
	if (!filter->target_valid || !target || !parent) {
		obs_source_skip_video_filter(filter->context);
		return;
	}

	/* Render processed image from earlier in the frame */
	if (filter->processed_frame) {
		draw_greenscreen_blur(filter, has_blur);
		return;
	}

	/* 1. Render to retrieve texture. */
	if (!filter->render) {
		obs_source_skip_video_filter(filter->context);
		return;
	}

	const uint32_t target_flags = obs_source_get_output_flags(target);
	const uint32_t parent_flags = obs_source_get_output_flags(parent);

	bool custom_draw = (target_flags & OBS_SOURCE_CUSTOM_DRAW) != 0;
	bool async = (target_flags & OBS_SOURCE_ASYNC) != 0;

	const enum gs_color_space preferred_spaces[] = {
		GS_CS_SRGB,
		GS_CS_SRGB_16F,
		GS_CS_709_EXTENDED,
	};

	const enum gs_color_space source_space =
		obs_source_get_color_space(target, OBS_COUNTOF(preferred_spaces), preferred_spaces);

	enum nvvfx_fx_id id = filter->filter_id;
	if (id == S_FX_BLUR && (source_space == GS_CS_709_EXTENDED || source_space == GS_CS_709_SCRGB)) {
		obs_source_skip_video_filter(filter->context);
		return;
	}

	if (filter->space != source_space) {
		filter->space = source_space;
		init_images(filter);
		filter->initial_render = false;
	}

	gs_texrender_t *const render = filter->render;

	/* myobs: decide up front whether this frame goes to the AI */
	const bool frame_ready = !async || filter->got_new_frame;
	const bool interval_hit = has_blur || filter->processing_counter % filter->processing_interval == 0;
	const long ai_before = filter->async_ai ? os_atomic_load_long(&filter->ai_state) : 0;
	const bool want_process = frame_ready && interval_hit && ai_before != 1;
	/* myobs: no mask yet (start, resize, reload): do this one frame
	 * synchronously so the output never blinks empty */
	const bool sync_now = filter->async_ai && !filter->mask_valid && ai_before != 1;
	const bool need_unorm = !filter->initial_render || want_process || sync_now;
	gs_texrender_reset(render);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

	if (gs_texrender_begin_with_color_space(render, filter->width, filter->height, source_space)) {
		struct vec4 clear_color;
		vec4_zero(&clear_color);
		gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);

		gs_ortho(0.0f, (float)filter->width, 0.0f, (float)filter->height, -100.0f, 100.0f);

		if (target == parent && !custom_draw && !async)
			obs_source_default_render(target);
		else
			obs_source_video_render(target);

		gs_texrender_end(render);

		gs_texrender_t *const render_unorm = filter->render_unorm;
		/* myobs: the inference copy is only needed when a frame will be
		 * submitted (skipped frames, busy worker) */
		if (need_unorm) {
		gs_texrender_reset(render_unorm);
		if (gs_texrender_begin_with_color_space(render_unorm, filter->proc_width, filter->proc_height,
							GS_CS_SRGB)) {
			const bool previous = gs_framebuffer_srgb_enabled();
			gs_enable_framebuffer_srgb(true);
			gs_enable_blending(false);

			gs_ortho(0.0f, (float)filter->proc_width, 0.0f, (float)filter->proc_height, -100.0f, 100.0f);

			const char *tech_name = "ConvertUnorm";
			float multiplier = 1.f;
			switch (source_space) {
			case GS_CS_709_EXTENDED:
				tech_name = "ConvertUnormTonemap";
				break;
			case GS_CS_709_SCRGB:
				tech_name = "ConvertUnormMultiplyTonemap";
				multiplier = 80.0f / obs_get_video_sdr_white_level();
			}

			gs_effect_set_texture_srgb(filter->image_param, gs_texrender_get_texture(render));
			gs_effect_set_float(filter->multiplier_param, multiplier);
			if (filter->p.proc_texel) {
				struct vec2 pt;
				vec2_set(&pt, 1.0f / (float)filter->proc_width, 1.0f / (float)filter->proc_height);
				gs_effect_set_vec2(filter->p.proc_texel, &pt);
			}

			gs_load_vertexbuffer(NULL);
			gs_load_indexbuffer(NULL);

			while (gs_effect_loop(filter->effect, tech_name)) {
				gs_draw(GS_TRIS, 0, 3);
			}

			gs_texrender_end(render_unorm);

			gs_enable_blending(true);
			gs_enable_framebuffer_srgb(previous);
		}
		}
	}

	gs_blend_state_pop();

	/* 2. Initialize src_texture (only at startup or reset) */
	if (!filter->initial_render) {
		struct ID3D11Texture2D *d11texture2 =
			(struct ID3D11Texture2D *)gs_texture_get_obj(gs_texrender_get_texture(filter->render_unorm));
		if (!d11texture2) {
			error("Couldn't retrieve d3d11texture2d.");
			return;
		}

		if (!filter->src_img) {
			vfxErr = NvCVImage_Create(filter->proc_width, filter->proc_height, NVCV_BGRA, NVCV_U8,
						  NVCV_CHUNKY, NVCV_GPU, 1, &filter->src_img);
			if (vfxErr != NVCV_SUCCESS) {
				const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
				error("Error creating src img; error %i: %s", vfxErr, errString);
				os_atomic_set_bool(&filter->processing_stop, true);
				return;
			}
		}

		vfxErr = NvCVImage_InitFromD3D11Texture(filter->src_img, d11texture2);
		if (vfxErr != NVCV_SUCCESS) {
			const char *errString = NvCV_GetErrorStringFromCode(vfxErr);
			error("Error passing src ID3D11Texture to img; error %i: %s", vfxErr, errString);
			os_atomic_set_bool(&filter->processing_stop, true);
			return;
		}

		filter->initial_render = true;
	}

	/* 3. Process FX (outputs a mask) & draw. */
	if (filter->initial_render && filter->images_allocated) {
		bool draw = true;
		if (sync_now) {
			pthread_mutex_lock(&filter->run_mutex);
			os_atomic_set_long(&filter->ai_state, 0);
			draw = process_texture(filter);
			pthread_mutex_unlock(&filter->run_mutex);
			if (frame_ready) {
				filter->processing_counter = 1;
				filter->got_new_frame = false;
			}
		} else if (filter->async_ai) {
			/* myobs: AI runs on the worker; composite the latest mask */
			if (!process_async(filter, want_process)) {
				os_atomic_set_bool(&filter->processing_stop, true);
				draw = false;
			}
			const bool submitted = want_process && ai_before != 1 &&
					       os_atomic_load_long(&filter->ai_state) == 1;
			if (frame_ready) {
				if (!interval_hit)
					filter->processing_counter++;
				else if (submitted)
					filter->processing_counter = 1;
				if (submitted || !interval_hit)
					filter->got_new_frame = false;
			}
		} else if (!async || filter->got_new_frame) {
			if (!has_blur) {
				if (filter->processing_counter % filter->processing_interval == 0) {
					draw = process_texture(filter);
					filter->processing_counter = 1;
				} else {
					filter->processing_counter++;
				}
			} else {
				draw = process_texture(filter);
			}
			filter->got_new_frame = false;
		}

		if (filter->prof) {
			gs_timer_begin(filter->prof->pp_timer[filter->prof->cur]);
			filter->prof->pp_used[filter->prof->cur] = true;
		}
		if (draw && id == S_FX_AIGS) {
			if (filter->mask_updated)
				filter->mask_valid = true;
			if (filter->mask_updated ||
			    (filter->mask_valid && (os_atomic_load_bool(&filter->pp_dirty) || !filter->final_mask))) {
				bool fresh = filter->mask_updated;
				filter->mask_updated = false;
				os_atomic_set_bool(&filter->pp_dirty, false);
				myobs_process_mask(filter, fresh);
			}
			myobs_process_bg(filter);
			draw = filter->final_mask != NULL;
		}

		if (draw) {
			draw_greenscreen_blur(filter, has_blur);
			filter->processed_frame = true;
		} else if (id == S_FX_AIGS && filter->async_ai && !filter->processing_stop) {
			/* first mask not ready yet: draw nothing rather than the
			 * unmasked source */
		} else if (id == S_FX_AIGS) {
			obs_source_skip_video_filter(filter->context);
		}
		if (filter->prof)
			gs_timer_end(filter->prof->pp_timer[filter->prof->cur]);
	} else {
		obs_source_skip_video_filter(filter->context);
	}
	UNUSED_PARAMETER(effect);
}

static void nv_greenscreen_filter_render(void *data, gs_effect_t *effect)
{
	struct nvvfx_data *filter = (struct nvvfx_data *)data;
	struct myobs_prof *pr = filter->prof;
	if (!pr || filter->processed_frame) {
		nvvfx_filter_render(data, effect, false);
		return;
	}

	/* MYOBS_NV_PROFILE=1: GPU (D3D timestamp) + CPU ms of the processing
	 * render, read back 3 frames later so it never stalls */
	const int slot = pr->idx++ & 3;
	if (pr->used[slot]) {
		bool disjoint = true;
		uint64_t freq = 0, ticks = 0;
		if (gs_timer_range_get_data(pr->range[slot], &disjoint, &freq) && !disjoint && freq &&
		    gs_timer_get_data(pr->timer[slot], &ticks)) {
			pr->gpu_sum += (double)ticks * 1000.0 / (double)freq;
			if (pr->pp_used[slot] && gs_timer_get_data(pr->pp_timer[slot], &ticks))
				pr->pp_sum += (double)ticks * 1000.0 / (double)freq;
			pr->n++;
		}
	}
	if (!pr->range[slot]) {
		pr->range[slot] = gs_timer_range_create();
		pr->timer[slot] = gs_timer_create();
		pr->pp_timer[slot] = gs_timer_create();
	}
	pr->cur = slot;
	pr->pp_used[slot] = false;
	gs_timer_range_begin(pr->range[slot]);
	gs_timer_begin(pr->timer[slot]);
	const uint64_t t0 = os_gettime_ns();
	nvvfx_filter_render(data, effect, false);
	pr->cpu_sum += (double)(os_gettime_ns() - t0) / 1e6;
	pr->cpu_n++;
	gs_timer_end(pr->timer[slot]);
	gs_timer_range_end(pr->range[slot]);
	pr->used[slot] = true;

	if (pr->cpu_n >= 300) {
		info("profile %ux%u (AI %ux%u): total %.3f ms/frame GPU, %.3f ms CPU (graphics thread); myobs passes + composite %.3f ms GPU; %d new masks, async %d",
		     filter->width, filter->height, filter->proc_width, filter->proc_height,
		     pr->n ? pr->gpu_sum / pr->n : 0.0, pr->cpu_sum / pr->cpu_n, pr->n ? pr->pp_sum / pr->n : 0.0, pr->masks, (int)filter->async_ai);
		pr->masks = 0;
		pr->gpu_sum = pr->cpu_sum = pr->pp_sum = 0.0;
		pr->n = pr->cpu_n = 0;
	}
}

static void nv_blur_filter_render(void *data, gs_effect_t *effect)
{
	nvvfx_filter_render(data, effect, true);
}

static enum gs_color_space nvvfx_filter_get_color_space(void *data, size_t count,
							const enum gs_color_space *preferred_spaces)
{
	const enum gs_color_space potential_spaces[] = {
		GS_CS_SRGB,
		GS_CS_SRGB_16F,
		GS_CS_709_EXTENDED,
	};

	struct nvvfx_data *const filter = data;
	const enum gs_color_space source_space = obs_source_get_color_space(
		obs_filter_get_target(filter->context), OBS_COUNTOF(potential_spaces), potential_spaces);

	enum gs_color_space space = source_space;
	for (size_t i = 0; i < count; ++i) {
		space = preferred_spaces[i];
		if (space == source_space)
			break;
	}

	return space;
}

static bool myobs_bg_mode_changed(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	int mode = (int)obs_data_get_int(settings, S_BG_MODE);
	obs_property_set_visible(obs_properties_get(props, S_BG_COLOR), mode == BG_COLOR);
	obs_property_set_visible(obs_properties_get(props, S_BG_BLUR), mode == BG_BLUR);
	obs_property_set_visible(obs_properties_get(props, S_BG_IMAGE), mode == BG_IMAGE);
	obs_property_set_visible(obs_properties_get(props, S_BG_SOURCE), mode == BG_SOURCE);
	obs_property_set_visible(obs_properties_get(props, S_LIGHTWRAP), mode != BG_NONE);
	obs_property_set_visible(obs_properties_get(props, S_LIGHTWRAP_RADIUS), mode != BG_NONE);
	return true;
}

struct myobs_enum_ctx {
	obs_property_t *list;
	obs_source_t *parent;
};

static bool myobs_add_source(void *data, obs_source_t *source)
{
	struct myobs_enum_ctx *ctx = data;
	if (source == ctx->parent)
		return true;
	if ((obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO) == 0)
		return true;
	const char *name = obs_source_get_name(source);
	if (name && *name)
		obs_property_list_add_string(ctx->list, name, name);
	return true;
}

static void myobs_properties(struct nvvfx_data *filter, obs_properties_t *props)
{
	obs_property_t *p = obs_properties_add_list(props, S_PROC_SCALE, MT_("Myobs.Nvvfx.ProcScale"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, MT_("Myobs.Nvvfx.ProcScale.Full"), 100);
	obs_property_list_add_int(p, "50%", 50);
	obs_property_set_long_description(p, MT_("Myobs.Nvvfx.ProcScale.Hint"));

	obs_properties_t *mask = obs_properties_create();
	obs_properties_add_float_slider(mask, S_MASK_SOFT, MT_("Myobs.Nvvfx.Softness"), 0.01, 0.5, 0.01);
	p = obs_properties_add_float_slider(mask, S_TEMPORAL, MT_("Myobs.Nvvfx.Temporal"), 0.0, 0.95, 0.05);
	obs_property_set_long_description(p, MT_("Myobs.Nvvfx.Temporal.Hint"));
	p = obs_properties_add_float_slider(mask, S_REFINE, MT_("Myobs.Nvvfx.Refine"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, MT_("Myobs.Nvvfx.Refine.Hint"));
	p = obs_properties_add_float_slider(mask, S_EXPAND, MT_("Myobs.Nvvfx.Expand"), -30.0, 30.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(mask, S_FEATHER, MT_("Myobs.Nvvfx.Feather"), 0.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(mask, S_DECON, MT_("Myobs.Nvvfx.Decontaminate"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, MT_("Myobs.Nvvfx.Decontaminate.Hint"));
	obs_properties_add_group(props, "myobs_mask_group", MT_("Myobs.Nvvfx.MaskGroup"), OBS_GROUP_NORMAL, mask);

	obs_properties_t *bg = obs_properties_create();
	p = obs_properties_add_list(bg, S_BG_MODE, MT_("Myobs.Nvvfx.Bg"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, MT_("Myobs.Nvvfx.Bg.None"), BG_NONE);
	obs_property_list_add_int(p, MT_("Myobs.Nvvfx.Bg.Color"), BG_COLOR);
	obs_property_list_add_int(p, MT_("Myobs.Nvvfx.Bg.Blur"), BG_BLUR);
	obs_property_list_add_int(p, MT_("Myobs.Nvvfx.Bg.Image"), BG_IMAGE);
	obs_property_list_add_int(p, MT_("Myobs.Nvvfx.Bg.Source"), BG_SOURCE);
	obs_property_set_modified_callback(p, myobs_bg_mode_changed);
	obs_properties_add_color_alpha(bg, S_BG_COLOR, MT_("Myobs.Nvvfx.Bg.ColorValue"));
	p = obs_properties_add_float_slider(bg, S_BG_BLUR, MT_("Myobs.Nvvfx.Bg.BlurRadius"), 1.0, 128.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_path(bg, S_BG_IMAGE, MT_("Myobs.Nvvfx.Bg.ImageFile"), OBS_PATH_FILE,
				"Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp *.tga);;All files (*.*)", NULL);
	p = obs_properties_add_list(bg, S_BG_SOURCE, MT_("Myobs.Nvvfx.Bg.SourceName"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, "", "");
	struct myobs_enum_ctx ctx = {p, filter ? obs_filter_get_parent(filter->context) : NULL};
	obs_enum_sources(myobs_add_source, &ctx);
	obs_enum_scenes(myobs_add_source, &ctx);
	p = obs_properties_add_float_slider(bg, S_LIGHTWRAP, MT_("Myobs.Nvvfx.LightWrap"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, MT_("Myobs.Nvvfx.LightWrap.Hint"));
	p = obs_properties_add_float_slider(bg, S_LIGHTWRAP_RADIUS, MT_("Myobs.Nvvfx.LightWrapRadius"), 1.0, 40.0,
					    1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_group(props, "myobs_bg_group", MT_("Myobs.Nvvfx.BgGroup"), OBS_GROUP_NORMAL, bg);
}

static obs_properties_t *nvvfx_filter_properties(void *data)
{
	struct nvvfx_data *filter = (struct nvvfx_data *)data;
	obs_properties_t *props = obs_properties_create();
	if (filter->filter_id != S_FX_AIGS) {
		obs_property_t *strength =
			obs_properties_add_float_slider(props, S_STRENGTH, TEXT_MODE_BLUR_STRENGTH, 0, 1, 0.05);
	} else {
		obs_property_t *mode =
			obs_properties_add_list(props, S_MODE, TEXT_MODE, OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(mode, TEXT_MODE_QUALITY, S_MODE_QUALITY);
		obs_property_list_add_int(mode, TEXT_MODE_PERF, S_MODE_PERF);
		obs_property_list_add_int(mode, TEXT_MODE_QUALITY_CHAIR, S_MODE_QUALITY_CHAIR);
		obs_property_list_add_int(mode, TEXT_MODE_PERF_CHAIR, S_MODE_PERF_CHAIR);
		obs_property_t *threshold =
			obs_properties_add_float_slider(props, S_THRESHOLDFX, TEXT_MODE_THRESHOLD, 0, 1, 0.05);
		obs_property_t *partial = obs_properties_add_int_slider(props, S_PROCESSING, TEXT_PROCESSING, 1, 8, 1);
		obs_property_set_long_description(partial, TEXT_PROCESSING_HINT);
		myobs_properties(filter, props);
	}
	unsigned int version = get_lib_version();
	if (version && version < MIN_VFX_SDK_VERSION) {
		obs_property_t *warning = obs_properties_add_text(props, "deprecation", NULL, OBS_TEXT_INFO);
		obs_property_text_set_info_type(warning, OBS_TEXT_INFO_WARNING);
		obs_property_set_long_description(warning, TEXT_DEPRECATION);
	}

	return props;
}

static void nvvfx_filter_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_MODE, S_MODE_QUALITY);
	obs_data_set_default_double(settings, S_THRESHOLDFX, S_THRESHOLDFX_DEFAULT);
	obs_data_set_default_int(settings, S_PROCESSING, 1);
	obs_data_set_default_double(settings, S_STRENGTH, S_STRENGTH_DEFAULT);
	/* myobs: all off by default (identical output to upstream) */
	obs_data_set_default_int(settings, S_PROC_SCALE, 100);
	obs_data_set_default_double(settings, S_MASK_SOFT, 0.1);
	obs_data_set_default_double(settings, S_TEMPORAL, 0.0);
	obs_data_set_default_double(settings, S_REFINE, 0.0);
	obs_data_set_default_double(settings, S_FEATHER, 0.0);
	obs_data_set_default_double(settings, S_EXPAND, 0.0);
	obs_data_set_default_double(settings, S_DECON, 0.0);
	obs_data_set_default_int(settings, S_BG_MODE, BG_NONE);
	obs_data_set_default_int(settings, S_BG_COLOR, 0xFF00B140);
	obs_data_set_default_double(settings, S_BG_BLUR, 32.0);
	obs_data_set_default_double(settings, S_LIGHTWRAP, 0.0);
	obs_data_set_default_double(settings, S_LIGHTWRAP_RADIUS, 10.0);
}

bool load_nvidia_vfx(void)
{
	unsigned int version = get_lib_version();
	uint8_t major = (version >> 24) & 0xff;
	uint8_t minor = (version >> 16) & 0x00ff;
	uint8_t build = (version >> 8) & 0x0000ff;
	uint8_t revision = (version >> 0) & 0x000000ff;
	if (version) {
		blog(LOG_INFO, "[NVIDIA VIDEO FX]: NVIDIA VIDEO FX version: %i.%i.%i.%i", major, minor, build,
		     revision);
		if (version < MIN_VFX_SDK_VERSION) {
			blog(LOG_INFO,
			     "[NVIDIA VIDEO FX]: NVIDIA VIDEO Effects SDK is outdated. Please update both audio & video SDK.");
		}
	}
	if (!load_nv_vfx_libs(version)) {
		blog(LOG_INFO, "[NVIDIA VIDEO FX]: FX disabled, redistributable not found or could not be loaded.");
		return false;
	}

#define LOAD_SYM_FROM_LIB(sym, lib, dll)                                                                 \
	if (!(sym = (sym##_t)GetProcAddress(lib, #sym))) {                                               \
		DWORD err = GetLastError();                                                              \
		printf("[NVIDIA VIDEO FX]: Couldn't load " #sym " from " dll ": %lu (0x%lx)", err, err); \
		goto unload_everything;                                                                  \
	}

#define LOAD_SYM(sym) LOAD_SYM_FROM_LIB(sym, nv_videofx, "NVVideoEffects.dll")
	LOAD_SYM(NvVFX_GetVersion);
	LOAD_SYM(NvVFX_CreateEffect);
	LOAD_SYM(NvVFX_DestroyEffect);
	LOAD_SYM(NvVFX_SetU32);
	LOAD_SYM(NvVFX_SetS32);
	LOAD_SYM(NvVFX_SetF32);
	LOAD_SYM(NvVFX_SetF64);
	LOAD_SYM(NvVFX_SetU64);
	LOAD_SYM(NvVFX_SetObject);
	LOAD_SYM(NvVFX_SetCudaStream);
	LOAD_SYM(NvVFX_SetImage);
	LOAD_SYM(NvVFX_SetString);
	LOAD_SYM(NvVFX_GetU32);
	LOAD_SYM(NvVFX_GetS32);
	LOAD_SYM(NvVFX_GetF32);
	LOAD_SYM(NvVFX_GetF64);
	LOAD_SYM(NvVFX_GetU64);
	LOAD_SYM(NvVFX_GetObject);
	LOAD_SYM(NvVFX_GetCudaStream);
	LOAD_SYM(NvVFX_GetImage);
	LOAD_SYM(NvVFX_GetString);
	LOAD_SYM(NvVFX_Run);
	LOAD_SYM(NvVFX_Load);
	LOAD_SYM(NvVFX_CudaStreamCreate);
	LOAD_SYM(NvVFX_CudaStreamDestroy);
	LOAD_SYM(NvVFX_SetStateObjectHandleArray);
	LOAD_SYM(NvVFX_AllocateState);
	LOAD_SYM(NvVFX_DeallocateState);
	LOAD_SYM(NvVFX_ResetState);
	LOAD_SYM(NvVFX_ConfigureLogger);
#undef LOAD_SYM

#define LOAD_SYM(sym) LOAD_SYM_FROM_LIB(sym, nv_cvimage, "NVCVImage.dll")
	LOAD_SYM(NvCV_GetErrorStringFromCode);
	LOAD_SYM(NvCVImage_Init);
	LOAD_SYM(NvCVImage_Alloc);
	LOAD_SYM(NvCVImage_Realloc);
	LOAD_SYM(NvCVImage_Create);
	LOAD_SYM(NvCVImage_Destroy);
	LOAD_SYM(NvCVImage_Transfer);
	LOAD_SYM(NvCVImage_MapResource);
	LOAD_SYM(NvCVImage_UnmapResource);
	LOAD_SYM(NvCVImage_InitFromD3D11Texture);
#undef LOAD_SYM

	int err;
	NvVFX_Handle h = NULL;

	/* load the effect to check if the GPU is supported */
	err = NvVFX_CreateEffect(NVVFX_FX_GREEN_SCREEN, &h);
	if (err != NVCV_SUCCESS) {
		if (err == NVCV_ERR_UNSUPPORTEDGPU) {
			blog(LOG_INFO, "[NVIDIA VIDEO FX]: disabled, unsupported GPU");
		} else {
			blog(LOG_ERROR, "[NVIDIA VIDEO FX]: disabled, error %i", err);
		}
		goto unload_everything;
	}
	NvVFX_DestroyEffect(h);
	nvvfx_loaded = true;
	blog(LOG_INFO, "[NVIDIA VIDEO FX]: enabled, redistributable found");
	return true;

unload_everything:
	nvvfx_loaded = false;
	blog(LOG_INFO, "[NVIDIA VIDEO FX]: disabled, redistributable not found");
	release_vfx_lib();
	return false;
}

void unload_nvidia_vfx(void)
{
	release_vfx_lib();
}

struct obs_source_info nvidia_greenscreen_filter_info = {
	.id = "nv_greenscreen_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = nv_greenscreen_filter_name,
	.create = nv_greenscreen_filter_create,
	.destroy = nvvfx_filter_destroy,
	.get_defaults = nvvfx_filter_defaults,
	.get_properties = nvvfx_filter_properties,
	.update = nvvfx_filter_update,
	.filter_video = nvvfx_filter_video,
	.video_render = nv_greenscreen_filter_render,
	.video_tick = nvvfx_filter_tick,
	.video_get_color_space = nvvfx_filter_get_color_space,
};

struct obs_source_info nvidia_blur_filter_info = {
	.id = "nv_blur_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = nv_blur_filter_name,
	.create = nv_blur_filter_create,
	.destroy = nvvfx_filter_destroy,
	.get_defaults = nvvfx_filter_defaults,
	.get_properties = nvvfx_filter_properties,
	.update = nvvfx_filter_update,
	.filter_video = nvvfx_filter_video,
	.video_render = nv_blur_filter_render,
	.video_tick = nvvfx_filter_tick,
	.video_get_color_space = nvvfx_filter_get_color_space,
};

struct obs_source_info nvidia_background_blur_filter_info = {
	.id = "nv_background_blur_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = nv_background_blur_filter_name,
	.create = nv_background_blur_filter_create,
	.destroy = nvvfx_filter_destroy,
	.get_defaults = nvvfx_filter_defaults,
	.get_properties = nvvfx_filter_properties,
	.update = nvvfx_filter_update,
	.filter_video = nvvfx_filter_video,
	.video_render = nv_blur_filter_render,
	.video_tick = nvvfx_filter_tick,
	.video_get_color_space = nvvfx_filter_get_color_space,
};
