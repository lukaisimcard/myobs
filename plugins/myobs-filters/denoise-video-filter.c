/*
 * myobs Webcam Denoise filter
 *
 * High quality GPU denoise for grainy webcams (see data/denoise.effect for the passes):
 *   1. temporal, motion adaptive: the frame is blended with the previous denoised frame where the
 *      3x3 means agree within the noise level; moving areas keep the current frame and the history
 *      is clamped to the current 3x3 range, so hands and faces do not ghost or trail.
 *   2. spatial: edge preserving 5x5 bilateral on luma, sized from the noise left after step 1
 *      (moving areas get full strength), and a wider bilateral on half size chroma.
 *   3. detail restore: cored unsharp on luma so skin and hair do not go plastic.
 * The noise level is estimated every 0.5 s from flat areas (Immerkaer operator on a 64x36 grid of
 * cells, read back through a tiny staging surface) or set by hand.
 *
 * The engine (myobs_denoise_*) is shared with Webcam Enhance, whose denoise slider drives it.
 *
 * Debug: MYOBS_DENOISE_PROFILE=1 logs the GPU time of the passes and the noise estimate.
 *        MYOBS_DENOISE_DUMP=<dir> writes input and output frames 150..229 (every 2nd) as PPM.
 */

#include "myobs-common.h"
#include "denoise-core.h"

#include <stdlib.h>
#include <math.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/dstr.h>

#define EST_W 64
#define EST_H 36
#define EST_INTERVAL_NS 500000000ULL
#define N_TIMERS 4

struct myobs_denoise {
	const char *log_name;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_prev, *p_chroma, *p_texel, *p_sigma, *p_temporal, *p_motion, *p_have_prev,
		*p_spatial, *p_chroma_k, *p_detail, *p_ycocg_out, *p_cell;

	gs_texrender_t *temporal_rt; /* T */
	gs_texrender_t *chroma_rt;   /* C, half size */
	gs_texrender_t *hist[2];     /* D ping-pong, D[cur] is the output and next history */
	int cur;
	bool history_valid;
	bool out_valid;
	uint32_t cx, cy;
	uint64_t last_frame_ts;
	/* async sources: frames delivered (filter_video) and the count when the output was made */
	volatile long async_frames;
	long async_done;
	bool async_seen;

	/* settings */
	struct myobs_denoise_params p;
	float temporal_y, temporal_c, spatial_k, chroma_k, detail, motion_lo;

	/* noise estimate */
	gs_texrender_t *est_rt;
	gs_stagesurf_t *est_stage;
	bool est_pending;
	uint64_t est_last_ns;
	bool est_valid;
	int est_count;
	float est_sigma_y, est_sigma_c;
	float est_ys[EST_W * EST_H], est_cs[EST_W * EST_H];

	/* debug */
	bool profile;
	gs_timer_range_t *t_range[N_TIMERS];
	gs_timer_t *t_timer[N_TIMERS];
	bool t_used[N_TIMERS];
	int t_next;
	double t_sum_ms;
	int t_count;
	char *dump_dir;
	uint64_t frames;
	gs_texrender_t *dump_in, *dump_out;
	gs_stagesurf_t *dump_stage;
};

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

struct myobs_denoise *myobs_denoise_create(const char *log_name)
{
	gs_effect_t *e = myobs_load_effect("denoise.effect");
	if (!e)
		return NULL;

	struct myobs_denoise *d = bzalloc(sizeof(*d));
	d->log_name = log_name;
	d->effect = e;
	d->p_image = gs_effect_get_param_by_name(e, "image");
	d->p_prev = gs_effect_get_param_by_name(e, "prev_image");
	d->p_chroma = gs_effect_get_param_by_name(e, "chroma_image");
	d->p_texel = gs_effect_get_param_by_name(e, "texel");
	d->p_sigma = gs_effect_get_param_by_name(e, "sigma");
	d->p_temporal = gs_effect_get_param_by_name(e, "temporal");
	d->p_motion = gs_effect_get_param_by_name(e, "motion_lo");
	d->p_have_prev = gs_effect_get_param_by_name(e, "have_prev");
	d->p_spatial = gs_effect_get_param_by_name(e, "spatial_k");
	d->p_chroma_k = gs_effect_get_param_by_name(e, "chroma_k");
	d->p_detail = gs_effect_get_param_by_name(e, "detail");
	d->p_ycocg_out = gs_effect_get_param_by_name(e, "ycocg_out");
	d->p_cell = gs_effect_get_param_by_name(e, "cell");

	d->temporal_rt = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	d->chroma_rt = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	d->hist[0] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	d->hist[1] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	d->est_rt = gs_texrender_create(GS_RGBA32F, GS_ZS_NONE);
	d->est_stage = gs_stagesurface_create(EST_W, EST_H, GS_RGBA32F);

	const char *prof = getenv("MYOBS_DENOISE_PROFILE");
	d->profile = prof && *prof && *prof != '0';
	if (d->profile) {
		for (int i = 0; i < N_TIMERS; i++) {
			d->t_range[i] = gs_timer_range_create();
			d->t_timer[i] = gs_timer_create();
		}
	}
	const char *dump = getenv("MYOBS_DENOISE_DUMP");
	if (dump && *dump) {
		d->dump_dir = bstrdup(dump);
		os_mkdirs(dump);
	}
	return d;
}

void myobs_denoise_destroy(struct myobs_denoise *d)
{
	if (!d)
		return;
	gs_effect_destroy(d->effect);
	gs_texrender_destroy(d->temporal_rt);
	gs_texrender_destroy(d->chroma_rt);
	gs_texrender_destroy(d->hist[0]);
	gs_texrender_destroy(d->hist[1]);
	gs_texrender_destroy(d->est_rt);
	gs_stagesurface_destroy(d->est_stage);
	for (int i = 0; i < N_TIMERS; i++) {
		if (d->t_range[i])
			gs_timer_range_destroy(d->t_range[i]);
		if (d->t_timer[i])
			gs_timer_destroy(d->t_timer[i]);
	}
	gs_texrender_destroy(d->dump_in);
	gs_texrender_destroy(d->dump_out);
	gs_stagesurface_destroy(d->dump_stage);
	bfree(d->dump_dir);
	bfree(d);
}

void myobs_denoise_set(struct myobs_denoise *d, const struct myobs_denoise_params *p)
{
	d->p = *p;
	const float t = clampf(p->temporal, 0.0f, 100.0f) / 100.0f;
	const float c = clampf(p->chroma, 0.0f, 100.0f) / 100.0f;
	d->temporal_y = t * 0.94f;
	/* chroma noise is low frequency and blotchy: blend it harder over time */
	d->temporal_c = t > 0.0f ? d->temporal_y + (0.97f - d->temporal_y) * c : 0.0f;
	d->spatial_k = clampf(p->spatial, 0.0f, 100.0f) / 100.0f * 2.5f;
	d->chroma_k = c * 3.0f;
	d->detail = clampf(p->detail, 0.0f, 100.0f) / 100.0f * 1.5f;
	/* sensitivity 0..100 -> motion starts at 3.5 .. 1.5 noise sigmas of the 3x3 mean */
	d->motion_lo = 3.5f - clampf(p->motion, 0.0f, 100.0f) / 100.0f * 2.0f;
	if (d->temporal_y <= 0.0f)
		d->history_valid = false;
	/* show the new settings even when the source is paused */
	d->out_valid = false;
}

bool myobs_denoise_active(const struct myobs_denoise *d)
{
	return d->temporal_y > 0.0f || d->spatial_k > 0.0f || d->chroma_k > 0.0f || d->detail > 0.0f;
}

void myobs_denoise_reset(struct myobs_denoise *d)
{
	d->history_valid = false;
	d->out_valid = false;
}

static void release_rt(gs_texrender_t **rt, enum gs_color_format format)
{
	gs_texrender_destroy(*rt);
	*rt = gs_texrender_create(format, GS_ZS_NONE);
}

void myobs_denoise_release(struct myobs_denoise *d)
{
	myobs_denoise_reset(d);
	d->cx = d->cy = 0;
	release_rt(&d->temporal_rt, GS_RGBA16F);
	release_rt(&d->chroma_rt, GS_RGBA16F);
	release_rt(&d->hist[0], GS_RGBA16F);
	release_rt(&d->hist[1], GS_RGBA16F);
	gs_texrender_destroy(d->dump_in);
	gs_texrender_destroy(d->dump_out);
	gs_stagesurface_destroy(d->dump_stage);
	d->dump_in = d->dump_out = NULL;
	d->dump_stage = NULL;
}

static void current_sigma(struct myobs_denoise *d, struct vec2 *out)
{
	float sy, sc;
	if (d->p.auto_noise && d->est_valid) {
		sy = d->est_sigma_y;
		sc = d->est_sigma_c;
	} else {
		sy = d->p.noise_level / 255.0f;
		sc = sy;
	}
	vec2_set(out, clampf(sy, 0.5f / 255.0f, 40.0f / 255.0f), clampf(sc, 0.5f / 255.0f, 40.0f / 255.0f));
}

static void set_common(struct myobs_denoise *d, uint32_t cx, uint32_t cy)
{
	struct vec2 v;
	vec2_set(&v, 1.0f / (float)cx, 1.0f / (float)cy);
	gs_effect_set_vec2(d->p_texel, &v);
	current_sigma(d, &v);
	gs_effect_set_vec2(d->p_sigma, &v);
	vec2_set(&v, d->temporal_y, d->temporal_c);
	gs_effect_set_vec2(d->p_temporal, &v);
	gs_effect_set_float(d->p_motion, d->motion_lo);
	gs_effect_set_float(d->p_spatial, d->spatial_k);
	gs_effect_set_float(d->p_chroma_k, d->chroma_k);
	gs_effect_set_float(d->p_detail, d->detail);
	gs_effect_set_float(d->p_ycocg_out, 1.0f);
}

static bool begin_rt(gs_texrender_t *rt, uint32_t w, uint32_t h, uint32_t ortho_w, uint32_t ortho_h)
{
	gs_texrender_reset(rt);
	if (!gs_texrender_begin(rt, w, h))
		return false;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)ortho_w, 0.0f, (float)ortho_h, -100.0f, 100.0f);
	return true;
}

/* draws `tex` (cx x cy) with technique `tech` into rt (w x h). Effect parameter values are cleared when a
 * technique ends, so the common ones are set again for every pass. */
static bool pass(struct myobs_denoise *d, gs_texrender_t *rt, uint32_t w, uint32_t h, gs_texture_t *tex,
		 const char *tech, uint32_t cx, uint32_t cy)
{
	if (!begin_rt(rt, w, h, cx, cy))
		return false;
	set_common(d, cx, cy);
	gs_effect_set_texture(d->p_image, tex);
	while (gs_effect_loop(d->effect, tech))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_texrender_end(rt);
	return true;
}

/* renders the filter target with `tech` into rt (w x h) */
static bool source_pass(struct myobs_denoise *d, obs_source_t *filter, gs_texrender_t *rt, uint32_t w, uint32_t h,
			const char *tech, uint32_t cx, uint32_t cy)
{
	if (!obs_source_process_filter_begin(filter, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return false;
	if (!begin_rt(rt, w, h, cx, cy)) {
		obs_source_process_filter_tech_end(filter, d->effect, cx, cy, tech);
		return false;
	}
	set_common(d, cx, cy);
	obs_source_process_filter_tech_end(filter, d->effect, cx, cy, tech);
	gs_texrender_end(rt);
	return true;
}

static int cmp_float(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : (x > y ? 1 : 0);
}

static void read_estimate(struct myobs_denoise *d)
{
	uint8_t *data;
	uint32_t linesize;
	d->est_pending = false;
	if (!gs_stagesurface_map(d->est_stage, &data, &linesize))
		return;
	int n = 0;
	for (int y = 0; y < EST_H; y++) {
		const float *row = (const float *)(data + (size_t)y * linesize);
		for (int x = 0; x < EST_W; x++) {
			const float *px = row + x * 4;
			/* clipped shadows and highlights hide the noise */
			if (px[2] < 0.06f || px[2] > 0.94f)
				continue;
			d->est_ys[n] = px[0];
			d->est_cs[n] = px[1];
			n++;
		}
	}
	gs_stagesurface_unmap(d->est_stage);
	if (n < 32)
		return;

	/* flat cells only measure noise, textured cells measure more: take the 20th percentile and correct
	 * for the spread of a 64 sample mean (|L| of Gaussian noise has a coefficient of variation ~0.75) */
	qsort(d->est_ys, n, sizeof(float), cmp_float);
	qsort(d->est_cs, n, sizeof(float), cmp_float);
	const float corr = 1.0f / (1.0f - 0.84f * 0.75f / 8.0f);
	const float sy = d->est_ys[n / 5] * corr;
	const float sc = d->est_cs[n / 5] * corr;
	if (!d->est_valid) {
		d->est_sigma_y = sy;
		d->est_sigma_c = sc;
		d->est_valid = true;
	} else {
		d->est_sigma_y += (sy - d->est_sigma_y) * 0.3f;
		d->est_sigma_c += (sc - d->est_sigma_c) * 0.3f;
	}
	if (d->profile && (d->est_count++ % 20) == 0)
		blog(LOG_INFO, "[%s] noise estimate: luma sigma %.2f, chroma sigma %.2f (8 bit steps, %d cells)",
		     d->log_name, d->est_sigma_y * 255.0f, d->est_sigma_c * 255.0f, n);
}

static void estimate(struct myobs_denoise *d, obs_source_t *filter, uint32_t cx, uint32_t cy)
{
	if (d->est_pending)
		read_estimate(d);
	if (!d->p.auto_noise || cx < EST_W * 4 || cy < EST_H * 4)
		return;
	const uint64_t now = os_gettime_ns();
	if (d->est_valid && now - d->est_last_ns < EST_INTERVAL_NS)
		return;
	d->est_last_ns = now;

	struct vec2 cell;
	vec2_set(&cell, 1.0f / EST_W, 1.0f / EST_H);
	gs_effect_set_vec2(d->p_cell, &cell);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	const bool ok = source_pass(d, filter, d->est_rt, EST_W, EST_H, "Estimate", cx, cy);
	gs_blend_state_pop();
	if (ok) {
		gs_stage_texture(d->est_stage, gs_texrender_get_texture(d->est_rt));
		d->est_pending = true; /* mapped on the next frame, so the GPU never stalls */
	}
}

static void write_ppm(struct myobs_denoise *d, gs_texture_t *tex, uint32_t cx, uint32_t cy, const char *kind)
{
	if (!d->dump_stage || gs_stagesurface_get_width(d->dump_stage) != cx ||
	    gs_stagesurface_get_height(d->dump_stage) != cy) {
		gs_stagesurface_destroy(d->dump_stage);
		d->dump_stage = gs_stagesurface_create(cx, cy, GS_RGBA);
	}
	gs_stage_texture(d->dump_stage, tex);
	uint8_t *data;
	uint32_t linesize;
	if (!gs_stagesurface_map(d->dump_stage, &data, &linesize))
		return;
	struct dstr path = {0};
	dstr_printf(&path, "%s/%s_%04d.ppm", d->dump_dir, kind, (int)d->frames);
	FILE *f = os_fopen(path.array, "wb");
	if (f) {
		fprintf(f, "P6\n%u %u\n255\n", cx, cy);
		uint8_t *line = bmalloc((size_t)cx * 3);
		for (uint32_t y = 0; y < cy; y++) {
			const uint8_t *s = data + (size_t)y * linesize;
			for (uint32_t x = 0; x < cx; x++) {
				line[x * 3 + 0] = s[x * 4 + 0];
				line[x * 3 + 1] = s[x * 4 + 1];
				line[x * 3 + 2] = s[x * 4 + 2];
			}
			fwrite(line, 1, (size_t)cx * 3, f);
		}
		bfree(line);
		fclose(f);
	}
	gs_stagesurface_unmap(d->dump_stage);
	dstr_free(&path);
}

static void draw_final(struct myobs_denoise *d, gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	if (!tex)
		return;
	set_common(d, cx, cy);
	gs_effect_set_texture(d->p_image, tex);
	while (gs_effect_loop(d->effect, "Final"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_effect_set_texture(d->p_image, NULL);
}

static void dump_frame(struct myobs_denoise *d, obs_source_t *filter, uint32_t cx, uint32_t cy)
{
	if (d->frames < 150 || d->frames >= 230 || (d->frames & 1))
		return;
	if (!d->dump_in) {
		d->dump_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		d->dump_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	}
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	if (source_pass(d, filter, d->dump_in, cx, cy, "Copy", cx, cy))
		write_ppm(d, gs_texrender_get_texture(d->dump_in), cx, cy, "in");
	if (begin_rt(d->dump_out, cx, cy, cx, cy)) {
		draw_final(d, gs_texrender_get_texture(d->hist[d->cur]), cx, cy);
		gs_texrender_end(d->dump_out);
		write_ppm(d, gs_texrender_get_texture(d->dump_out), cx, cy, "out");
	}
	if (d->frames == 200 && begin_rt(d->dump_out, cx, cy, cx, cy)) {
		draw_final(d, gs_texrender_get_texture(d->temporal_rt), cx, cy);
		gs_texrender_end(d->dump_out);
		write_ppm(d, gs_texrender_get_texture(d->dump_out), cx, cy, "temporal");
	}
	gs_blend_state_pop();
}

static void profile_collect(struct myobs_denoise *d, uint32_t cx, uint32_t cy)
{
	for (int i = 0; i < N_TIMERS; i++) {
		if (!d->t_used[i])
			continue;
		bool disjoint = false;
		uint64_t freq = 0, ticks = 0;
		if (!gs_timer_range_get_data(d->t_range[i], &disjoint, &freq))
			continue;
		if (!gs_timer_get_data(d->t_timer[i], &ticks))
			continue;
		d->t_used[i] = false;
		if (disjoint || !freq)
			continue;
		d->t_sum_ms += (double)ticks * 1000.0 / (double)freq;
		if (++d->t_count == 240) {
			blog(LOG_INFO, "[%s] GPU %.3f ms per frame at %ux%u (avg of %d frames)", d->log_name,
			     d->t_sum_ms / d->t_count, cx, cy, d->t_count);
			d->t_sum_ms = 0.0;
			d->t_count = 0;
		}
	}
}

void myobs_denoise_new_frame(struct myobs_denoise *d)
{
	os_atomic_inc_long(&d->async_frames);
}

bool myobs_denoise_process(struct myobs_denoise *d, obs_source_t *filter, uint32_t cx, uint32_t cy)
{
	const uint64_t ts = obs_get_video_frame_time();
	const bool same_size = d->cx == cx && d->cy == cy;
	if (ts == d->last_frame_ts && d->out_valid && same_size)
		return true;
	/* async source repeating its frame (30 fps camera, 60 fps canvas): blending the same noise again would
	 * weaken the temporal filter, so the last result is shown again (and no GPU time is spent) */
	const long frames = os_atomic_load_long(&d->async_frames);
	if (frames)
		d->async_seen = true;
	if (d->async_seen && frames == d->async_done && d->out_valid && same_size) {
		d->last_frame_ts = ts;
		return true;
	}
	d->async_done = frames;

	int slot = -1;
	if (d->profile) {
		profile_collect(d, cx, cy);
		if (!d->t_used[d->t_next]) {
			slot = d->t_next;
			d->t_next = (d->t_next + 1) % N_TIMERS;
			gs_timer_range_begin(d->t_range[slot]);
			gs_timer_begin(d->t_timer[slot]);
		}
	}

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

	estimate(d, filter, cx, cy);

	const bool have_prev = d->history_valid && same_size && d->temporal_y > 0.0f;
	gs_texture_t *prev = have_prev ? gs_texrender_get_texture(d->hist[d->cur]) : NULL;
	gs_effect_set_texture(d->p_prev, prev);
	gs_effect_set_float(d->p_have_prev, prev ? 1.0f : 0.0f);

	bool ok = source_pass(d, filter, d->temporal_rt, cx, cy, "Temporal", cx, cy);
	gs_effect_set_texture(d->p_prev, NULL);

	gs_texture_t *t = ok ? gs_texrender_get_texture(d->temporal_rt) : NULL;
	ok = t != NULL;
	if (ok && d->chroma_k > 0.0f)
		ok = pass(d, d->chroma_rt, (cx + 1) / 2, (cy + 1) / 2, t, "ChromaHalf", cx, cy);
	const int next = d->cur ^ 1;
	if (ok) {
		gs_effect_set_texture(d->p_chroma,
				      d->chroma_k > 0.0f ? gs_texrender_get_texture(d->chroma_rt) : NULL);
		ok = pass(d, d->hist[next], cx, cy, t, "Spatial", cx, cy);
		gs_effect_set_texture(d->p_chroma, NULL);
	}
	gs_effect_set_texture(d->p_image, NULL);
	gs_blend_state_pop();

	if (slot >= 0) {
		gs_timer_end(d->t_timer[slot]);
		gs_timer_range_end(d->t_range[slot]);
		d->t_used[slot] = true;
	}

	if (!ok) {
		d->history_valid = false;
		d->out_valid = false;
		return false;
	}
	d->out_valid = true;
	d->cur = next;
	d->history_valid = d->temporal_y > 0.0f;
	d->cx = cx;
	d->cy = cy;
	d->last_frame_ts = ts;
	d->frames++;
	if (d->dump_dir)
		dump_frame(d, filter, cx, cy);
	return true;
}

gs_texture_t *myobs_denoise_texture(struct myobs_denoise *d)
{
	return gs_texrender_get_texture(d->hist[d->cur]);
}

void myobs_denoise_draw(struct myobs_denoise *d, uint32_t cx, uint32_t cy)
{
	draw_final(d, myobs_denoise_texture(d), cx, cy);
}

/* ------------------------------------------------------------------------------------------ */

#define S_STRENGTH "strength"
#define S_APPLIED "applied_strength"
#define S_TEMPORAL "temporal"
#define S_SPATIAL "spatial"
#define S_CHROMA "chroma"
#define S_DETAIL "detail"
#define S_MOTION "motion_sensitivity"
#define S_AUTO "auto_noise"
#define S_NOISE "noise_level"

struct denoise_preset {
	const char *id;
	double temporal, spatial, chroma, detail;
};

static const struct denoise_preset presets[] = {
	{"low", 50.0, 30.0, 50.0, 25.0},
	{"medium", 75.0, 50.0, 75.0, 35.0},
	{"high", 90.0, 75.0, 90.0, 45.0},
};

struct denoise_filter {
	obs_source_t *context;
	struct myobs_denoise *dn;
};

static const char *denoise_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Denoise");
}

static void denoise_update(void *data, obs_data_t *settings)
{
	struct denoise_filter *f = data;
	struct myobs_denoise_params p = {
		.temporal = (float)obs_data_get_double(settings, S_TEMPORAL),
		.spatial = (float)obs_data_get_double(settings, S_SPATIAL),
		.chroma = (float)obs_data_get_double(settings, S_CHROMA),
		.detail = (float)obs_data_get_double(settings, S_DETAIL),
		.motion = (float)obs_data_get_double(settings, S_MOTION),
		.auto_noise = obs_data_get_bool(settings, S_AUTO),
		.noise_level = (float)obs_data_get_double(settings, S_NOISE),
	};
	myobs_denoise_set(f->dn, &p);
}

static void denoise_destroy(void *data)
{
	struct denoise_filter *f = data;
	obs_enter_graphics();
	myobs_denoise_destroy(f->dn);
	obs_leave_graphics();
	bfree(f);
}

static void *denoise_create(obs_data_t *settings, obs_source_t *context)
{
	obs_enter_graphics();
	struct myobs_denoise *dn = myobs_denoise_create("myobs Webcam Denoise");
	obs_leave_graphics();
	if (!dn)
		return NULL;
	struct denoise_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	f->dn = dn;
	denoise_update(f, settings);
	return f;
}

static void denoise_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct denoise_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || myobs_source_is_hdr(f->context) || !myobs_denoise_active(f->dn)) {
		myobs_denoise_reset(f->dn);
		obs_source_skip_video_filter(f->context);
		return;
	}
	if (!myobs_denoise_process(f->dn, f->context, cx, cy)) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	myobs_denoise_draw(f->dn, cx, cy);
	gs_blend_state_pop();
}

static struct obs_source_frame *denoise_filter_video(void *data, struct obs_source_frame *frame)
{
	struct denoise_filter *f = data;
	myobs_denoise_new_frame(f->dn);
	return frame;
}

static void denoise_hide(void *data)
{
	struct denoise_filter *f = data;
	obs_enter_graphics();
	myobs_denoise_release(f->dn);
	obs_leave_graphics();
}

static bool strength_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	const char *s = obs_data_get_string(settings, S_STRENGTH);
	const char *applied = obs_data_get_string(settings, S_APPLIED);
	if (strcmp(s, applied) == 0)
		return false;
	for (size_t i = 0; i < OBS_COUNTOF(presets); i++) {
		if (strcmp(presets[i].id, s) != 0)
			continue;
		obs_data_set_double(settings, S_TEMPORAL, presets[i].temporal);
		obs_data_set_double(settings, S_SPATIAL, presets[i].spatial);
		obs_data_set_double(settings, S_CHROMA, presets[i].chroma);
		obs_data_set_double(settings, S_DETAIL, presets[i].detail);
	}
	obs_data_set_string(settings, S_APPLIED, s);
	return true;
}

static bool auto_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	obs_property_set_visible(obs_properties_get(props, S_NOISE), !obs_data_get_bool(settings, S_AUTO));
	return true;
}

static obs_property_t *pct_slider(obs_properties_t *props, const char *key, const char *text)
{
	obs_property_t *p = obs_properties_add_float_slider(props, key, obs_module_text(text), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	return p;
}

static obs_properties_t *denoise_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	char key[64];

	p = obs_properties_add_list(props, S_STRENGTH, obs_module_text("Denoise.Strength"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	for (size_t i = 0; i < OBS_COUNTOF(presets); i++) {
		snprintf(key, sizeof(key), "Denoise.Strength.%s", presets[i].id);
		obs_property_list_add_string(p, obs_module_text(key), presets[i].id);
	}
	obs_property_list_add_string(p, obs_module_text("Denoise.Strength.custom"), "custom");
	obs_property_set_long_description(p, obs_module_text("Denoise.Strength.Help"));
	obs_property_set_modified_callback(p, strength_modified);

	pct_slider(props, S_TEMPORAL, "Denoise.Temporal");
	pct_slider(props, S_SPATIAL, "Denoise.Spatial");
	pct_slider(props, S_CHROMA, "Denoise.Chroma");
	pct_slider(props, S_DETAIL, "Denoise.Detail");
	pct_slider(props, S_MOTION, "Denoise.Motion");
	p = obs_properties_add_bool(props, S_AUTO, obs_module_text("Denoise.Auto"));
	obs_property_set_long_description(p, obs_module_text("Denoise.Auto.Help"));
	obs_property_set_modified_callback(p, auto_modified);
	obs_properties_add_float_slider(props, S_NOISE, obs_module_text("Denoise.NoiseLevel"), 1.0, 40.0, 0.5);
	return props;
}

static void denoise_defaults(obs_data_t *settings)
{
	const struct denoise_preset *d = &presets[1];
	obs_data_set_default_string(settings, S_STRENGTH, d->id);
	obs_data_set_default_string(settings, S_APPLIED, d->id);
	obs_data_set_default_double(settings, S_TEMPORAL, d->temporal);
	obs_data_set_default_double(settings, S_SPATIAL, d->spatial);
	obs_data_set_default_double(settings, S_CHROMA, d->chroma);
	obs_data_set_default_double(settings, S_DETAIL, d->detail);
	obs_data_set_default_double(settings, S_MOTION, 50.0);
	obs_data_set_default_bool(settings, S_AUTO, true);
	obs_data_set_default_double(settings, S_NOISE, 8.0);
}

struct obs_source_info myobs_denoise_video_filter = {
	.id = "myobs_denoise_video_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = denoise_get_name,
	.create = denoise_create,
	.destroy = denoise_destroy,
	.update = denoise_update,
	.video_render = denoise_render,
	.filter_video = denoise_filter_video,
	.hide = denoise_hide,
	.get_properties = denoise_properties,
	.get_defaults = denoise_defaults,
};
