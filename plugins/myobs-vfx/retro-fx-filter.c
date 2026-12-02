/*
 * myobs Retro Effects: one filter with a drop down of retro looks.
 *
 *   Chromatic aberration, frame skip, interlace, posterize, dither, CRT, NTSC, cathode boot,
 *   matrix rain, retro codec, VHS, bloom, scanlines, digital glitch, analog glitch, pixelate
 *   and live datamosh.
 *
 * Shaders: data/retrofx.effect (one effect shared by all instances, uniforms cached).
 * Single pass looks render straight through obs_source_process_filter_tech_end. Looks with
 * state (frame skip, interlace combing, retro codec, datamosh) own small persistent targets and
 * advance them once per video tick, so extra views (projectors, multiview) do not speed them
 * up. Bloom / NTSC passes use the shared scratch targets. Everything is freed on hide or when
 * another look is picked.
 *
 * Datamosh: block motion search on quarter resolution frames (16 samples per candidate,
 * logarithmic search, one pixel per block), then the mosh buffer is warped by the motion and
 * only a low frequency residual of the real change leaks in. About 0.3 ms at 1080p.
 */

#include "vfx-common.h"
#include "vfx-audio.h"
#include "vfx3d-common.h"

enum rfx_kind {
	RFX_CA,
	RFX_SKIP,
	RFX_INTERLACE,
	RFX_POSTERIZE,
	RFX_DITHER,
	RFX_CRT,
	RFX_NTSC,
	RFX_BOOT,
	RFX_MATRIX,
	RFX_CODEC,
	RFX_VHS,
	RFX_BLOOM,
	RFX_SCAN,
	RFX_DGLITCH,
	RFX_AGLITCH,
	RFX_PIXELATE,
	RFX_DATAMOSH,
	RFX_COUNT
};

static const char *kind_names[RFX_COUNT] = {
	"RFX.CA",      "RFX.Skip",  "RFX.Interlace", "RFX.Posterize", "RFX.Dither",  "RFX.CRT",
	"RFX.NTSC",    "RFX.Boot",  "RFX.Matrix",    "RFX.Codec",     "RFX.VHS",     "RFX.Bloom",
	"RFX.Scan",    "RFX.DGlitch", "RFX.AGlitch", "RFX.Pixelate",  "RFX.Datamosh",
};

static const char *group_keys[RFX_COUNT] = {
	"g_ca",   "g_skip", "g_il",  "g_po",  "g_di", "g_crt", "g_nt", "g_cb", "g_mx",
	"g_rc",   "g_vh",   "g_bl",  "g_sc",  "g_dg", "g_ag",  "g_px", "g_dm",
};

/* ------------------------------------------------------------------ */
/* shared effect, glyph atlas and uniform cache                       */

static gs_effect_t *g_effect;
static gs_texture_t *g_glyphs;
static long g_refs;

struct pcache {
	const char *name;
	gs_eparam_t *p;
};
static struct pcache g_pc[256];
static size_t g_pc_n;

static gs_eparam_t *ep(const char *name)
{
	for (size_t i = 0; i < g_pc_n; i++)
		if (g_pc[i].name == name)
			return g_pc[i].p;
	gs_eparam_t *p = gs_effect_get_param_by_name(g_effect, name);
	if (g_pc_n < sizeof(g_pc) / sizeof(g_pc[0])) {
		g_pc[g_pc_n].name = name;
		g_pc[g_pc_n].p = p;
		g_pc_n++;
	}
	return p;
}

static inline void sf(const char *n, float v)
{
	gs_eparam_t *p = ep(n);
	if (p)
		gs_effect_set_float(p, v);
}

static inline void sv2(const char *n, float x, float y)
{
	gs_eparam_t *p = ep(n);
	if (p) {
		struct vec2 v;
		vec2_set(&v, x, y);
		gs_effect_set_vec2(p, &v);
	}
}

static inline void sv3(const char *n, float x, float y, float z)
{
	gs_eparam_t *p = ep(n);
	if (p) {
		struct vec3 v;
		vec3_set(&v, x, y, z);
		gs_effect_set_vec3(p, &v);
	}
}

static inline void sv4(const char *n, const struct vec4 *v)
{
	gs_eparam_t *p = ep(n);
	if (p)
		gs_effect_set_vec4(p, v);
}

static inline void sv4f(const char *n, float x, float y, float z, float w)
{
	struct vec4 v;
	vec4_set(&v, x, y, z, w);
	sv4(n, &v);
}

static inline void stex(const char *n, gs_texture_t *t)
{
	gs_eparam_t *p = ep(n);
	if (p)
		gs_effect_set_texture(p, t);
}

/* 5x7 font rows (bit 4 = left). 0..27 katakana style, 28..37 digits, 38..63 A-Z */
static const uint8_t font57[64][7] = {
	{0x1F, 0x01, 0x05, 0x06, 0x04, 0x04, 0x08}, {0x01, 0x02, 0x04, 0x0C, 0x14, 0x04, 0x04},
	{0x04, 0x1F, 0x11, 0x11, 0x01, 0x02, 0x04}, {0x00, 0x1F, 0x04, 0x04, 0x04, 0x04, 0x1F},
	{0x02, 0x1F, 0x02, 0x06, 0x0A, 0x12, 0x02}, {0x08, 0x1F, 0x09, 0x09, 0x09, 0x09, 0x12},
	{0x04, 0x1F, 0x04, 0x1F, 0x04, 0x04, 0x04}, {0x00, 0x0F, 0x09, 0x11, 0x01, 0x02, 0x0C},
	{0x08, 0x0F, 0x12, 0x02, 0x02, 0x02, 0x04}, {0x00, 0x1F, 0x01, 0x01, 0x01, 0x01, 0x1F},
	{0x0A, 0x1F, 0x0A, 0x0A, 0x02, 0x04, 0x08}, {0x00, 0x18, 0x01, 0x19, 0x01, 0x02, 0x1C},
	{0x00, 0x1F, 0x01, 0x02, 0x04, 0x0A, 0x11}, {0x08, 0x1F, 0x09, 0x0A, 0x08, 0x08, 0x07},
	{0x00, 0x11, 0x11, 0x09, 0x01, 0x02, 0x0C}, {0x00, 0x0F, 0x09, 0x15, 0x03, 0x02, 0x0C},
	{0x02, 0x1C, 0x04, 0x1F, 0x04, 0x04, 0x08}, {0x00, 0x15, 0x15, 0x15, 0x01, 0x02, 0x04},
	{0x0E, 0x00, 0x1F, 0x04, 0x04, 0x04, 0x08}, {0x08, 0x08, 0x08, 0x0C, 0x0A, 0x08, 0x08},
	{0x04, 0x04, 0x1F, 0x04, 0x04, 0x08, 0x10}, {0x00, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x1F},
	{0x00, 0x1F, 0x01, 0x0A, 0x04, 0x0A, 0x10}, {0x04, 0x1F, 0x02, 0x04, 0x0E, 0x15, 0x04},
	{0x00, 0x00, 0x0A, 0x0A, 0x11, 0x11, 0x11}, {0x10, 0x10, 0x1F, 0x10, 0x10, 0x10, 0x0F},
	{0x00, 0x1F, 0x01, 0x01, 0x01, 0x02, 0x0C}, {0x04, 0x1F, 0x04, 0x04, 0x15, 0x15, 0x04},
	/* 0-9 */
	{0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
	{0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
	{0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
	{0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
	{0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
	/* A-Z */
	{0x0E, 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11}, {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
	{0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C},
	{0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},
	{0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
	{0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C},
	{0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F},
	{0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11},
	{0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
	{0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
	{0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
	{0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04},
	{0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11},
	{0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F},
};

#define GLYPH_PX 32

static bool font_on(int g, int cx, int cy)
{
	if (cx < 0 || cx > 4 || cy < 0 || cy > 6)
		return false;
	return (font57[g][cy] >> (4 - cx)) & 1;
}

static float seg_dist(float px, float py, float ax, float ay, float bx, float by)
{
	const float dx = bx - ax, dy = by - ay;
	const float l2 = dx * dx + dy * dy;
	float t = l2 > 0.0f ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0.0f;
	t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
	const float ex = ax + dx * t - px, ey = ay + dy * t - py;
	return sqrtf(ex * ex + ey * ey);
}

/* Builds a stroke font distance field: on cells are joined to their neighbours by capsules,
 * so the glyphs scale smoothly and glow. */
static gs_texture_t *build_glyphs(void)
{
	const uint32_t w = 64 * GLYPH_PX, h = GLYPH_PX;
	uint8_t *px = bzalloc(w * h);
	const float cell = 3.6f, ox = (GLYPH_PX - cell * 4.0f) * 0.5f, oy = (GLYPH_PX - cell * 6.0f) * 0.5f;
	const float radius = 1.25f;

	for (int g = 0; g < 64; g++) {
		float segs[96][4];
		int ns = 0;
		for (int y = 0; y < 7; y++) {
			for (int x = 0; x < 5; x++) {
				if (!font_on(g, x, y))
					continue;
				const float ax = ox + x * cell, ay = oy + y * cell;
				bool linked = false;
				const bool r = font_on(g, x + 1, y), d = font_on(g, x, y + 1);
				if (r && ns < 96) {
					segs[ns][0] = ax, segs[ns][1] = ay, segs[ns][2] = ax + cell, segs[ns][3] = ay;
					ns++;
				}
				if (d && ns < 96) {
					segs[ns][0] = ax, segs[ns][1] = ay, segs[ns][2] = ax, segs[ns][3] = ay + cell;
					ns++;
				}
				if (font_on(g, x + 1, y + 1) && !r && !d && ns < 96) {
					segs[ns][0] = ax, segs[ns][1] = ay, segs[ns][2] = ax + cell, segs[ns][3] = ay + cell;
					ns++;
				}
				if (font_on(g, x - 1, y + 1) && !font_on(g, x - 1, y) && !d && ns < 96) {
					segs[ns][0] = ax, segs[ns][1] = ay, segs[ns][2] = ax - cell, segs[ns][3] = ay + cell;
					ns++;
				}
				linked = r || d || font_on(g, x - 1, y) || font_on(g, x, y - 1);
				if (!linked && ns < 96) {
					segs[ns][0] = segs[ns][2] = ax;
					segs[ns][1] = segs[ns][3] = ay;
					ns++;
				}
			}
		}
		for (uint32_t y = 0; y < h; y++) {
			for (uint32_t x = 0; x < GLYPH_PX; x++) {
				const float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
				float d = 1e9f;
				for (int s = 0; s < ns; s++) {
					const float sd = seg_dist(fx, fy, segs[s][0], segs[s][1], segs[s][2], segs[s][3]);
					if (sd < d)
						d = sd;
				}
				float v = 0.5f - (d - radius) / 7.0f;
				v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
				px[y * w + (uint32_t)g * GLYPH_PX + x] = (uint8_t)(v * 255.0f + 0.5f);
			}
		}
	}
	const uint8_t *data[1] = {px};
	gs_texture_t *t = gs_texture_create(w, h, GS_R8, 1, data, 0);
	bfree(px);
	return t;
}

static bool shared_acquire(void)
{
	if (g_refs++ > 0)
		return g_effect != NULL;
	g_effect = vfx_load_effect("retrofx.effect");
	g_pc_n = 0;
	if (g_effect)
		g_glyphs = build_glyphs();
	return g_effect != NULL;
}

static void shared_release(void)
{
	if (--g_refs > 0)
		return;
	gs_effect_destroy(g_effect);
	gs_texture_destroy(g_glyphs);
	g_effect = NULL;
	g_glyphs = NULL;
	g_pc_n = 0;
}

/* ------------------------------------------------------------------ */
/* palettes (dither)                                                  */

struct palette {
	int n;
	uint32_t c[16];
};

static const struct palette palettes[] = {
	{0, {0}},                                     /* RGB levels */
	{2, {0}},                                     /* two custom colours */
	{2, {0x000000, 0xFFFFFF}},                    /* Mac 1-bit */
	{4, {0x000000, 0x55FFFF, 0xFF55FF, 0xFFFFFF}}, /* CGA */
	{4, {0x0F380F, 0x306230, 0x8BAC0F, 0x9BBC0F}}, /* Game Boy */
	{4, {0x000000, 0x4D2600, 0xB36B00, 0xFFB000}}, /* amber monitor */
	{4, {0x001100, 0x0A4D12, 0x1FA82E, 0x5CFF6A}}, /* green monitor */
	{16,
	 {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA, 0x555555, 0x5555FF,
	  0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF}}, /* EGA */
	{16,
	 {0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xC0C0C0, 0x808080, 0xFF0000,
	  0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF}}, /* Windows 3.1 */
	{16,
	 {0x000000, 0xFFFFFF, 0x68372B, 0x70A4B2, 0x6F3D86, 0x588D43, 0x352879, 0xB8C76F, 0x6F4F25, 0x433900,
	  0x9A6759, 0x444444, 0x6C6C6C, 0x9AD284, 0x6C5EB5, 0x959595}}, /* C64 */
	{15,
	 {0x000000, 0x0000D7, 0xD70000, 0xD700D7, 0x00D700, 0x00D7D7, 0xD7D700, 0xD7D7D7, 0x0000FF, 0xFF0000,
	  0xFF00FF, 0x00FF00, 0x00FFFF, 0xFFFF00, 0xFFFFFF}}, /* ZX Spectrum */
	{16,
	 {0x000000, 0x1D2B53, 0x7E2553, 0x008751, 0xAB5236, 0x5F574F, 0xC2C3C7, 0xFFF1E8, 0xFF004D, 0xFFA300,
	  0xFFEC27, 0x00E436, 0x29ADFF, 0x83769C, 0xFF77A8, 0xFFCCAA}}, /* PICO-8 */
};
#define NUM_PALETTES (sizeof(palettes) / sizeof(palettes[0]))

/* ------------------------------------------------------------------ */

struct rfx {
	obs_source_t *context;
	enum rfx_kind kind, last_kind;
	float time, seed;
	bool tick_pending;
	obs_hotkey_id hk;
	bool trigger;

	/* persistent targets (frame state) */
	gs_texrender_t *tr_pp[2]; /* frame skip hold / interlace fields / datamosh buffer */
	int pp;
	gs_texrender_t *tr_small[2]; /* codec decoded / datamosh small frames */
	int sp;
	gs_texrender_t *tr_motion;
	gs_texrender_t *tr_strip; /* posterize source palette */
	gs_texture_t *pal_tex;
	bool pal_dirty;
	uint32_t st_cx, st_cy; /* size the state belongs to */
	bool have_pp, have_small, have_motion;
	bool alloc;

	/* chromatic aberration */
	int ca_mode;
	float ca_r[2], ca_g[2], ca_b[2], ca_lens[3], ca_cx, ca_cy, ca_falloff;
	bool ca_spectral;

	/* frame skip */
	int skip_mode, skip_frames;
	float skip_fps, skip_jitter, skip_acc;
	int skip_count, skip_target;
	bool skip_capture;

	/* interlace */
	float il_thick, il_bright, il_alpha;
	bool il_comb, il_alt;
	float il_field;

	/* posterize */
	int po_mode;
	float po_levels, po_dither, po_smooth;
	struct vec4 po_c1, po_c2;
	obs_weak_source_t *po_src;
	char *po_src_name;

	/* dither */
	float di_size, di_levels, di_contrast, di_gamma, di_strength;
	int di_pattern, di_palette;
	bool di_mono, di_snap;
	uint32_t di_c1, di_c2;

	/* crt */
	int crt_mask;
	float crt_mask_str, crt_mask_size, crt_lines, crt_scan, crt_curve, crt_corner, crt_vig;
	float crt_bloom, crt_bloom_thr, crt_black, crt_white, crt_boost;
	int crt_bloom_size;
	bool crt_border;

	/* ntsc */
	float nt_sw, nt_tune, nt_noise, nt_ring, nt_ring_dist, nt_ghost, nt_ghost_dist, nt_bleed, nt_cdelay;
	float nt_sat, nt_bright, nt_tint;
	bool nt_crawl;
	float nt_frame;

	/* cathode boot */
	int cb_mode;
	float cb_progress, cb_vend, cb_hend, cb_th, cb_tv, cb_glow, cb_duration;
	struct vec4 cb_glow_col, cb_bg;
	float cb_p, cb_target;
	bool was_showing;

	/* matrix */
	int mx_set;
	float mx_size, mx_speed, mx_trail, mx_density, mx_min, mx_head, mx_flicker, mx_black, mx_white, mx_glow;
	bool mx_src, mx_mirror;
	struct vec4 mx_color, mx_bg;

	/* retro codec */
	float rc_scale, rc_levels, rc_quality, rc_skip, rc_dither;
	int rc_key, rc_frame;

	/* vhs */
	float vh_jmin, vh_jmax, vh_jdmin, vh_jdmax, vh_jimin, vh_jimax;
	float vh_wprob, vh_wsize, vh_wdur, vh_pop;
	float vh_hs1, vh_hs1a, vh_hs2, vh_hs2off, vh_hs2a, vh_bleed, vh_cshift, vh_soft, vh_noise, vh_sat, vh_track;
	float vh_jt, vh_jleft, vh_jsize, vh_jx, vh_jy;
	bool vh_jon;
	float vh_wt, vh_wleft, vh_wy, vh_wlen;

	/* bloom */
	int bl_mode, bl_size;
	float bl_thr, bl_knee, bl_intensity, bl_w[3];
	struct vec4 bl_tint;

	/* scanlines */
	int sc_profile;
	float sc_period, sc_speed, sc_int, sc_angle, sc_keep;

	/* digital glitch */
	float dg_amount, dg_disp, dg_bw[2], dg_bh[2], dg_int[2], dg_drift, dg_dh[2], dg_corrupt;
	bool dg_rgb;

	/* analog glitch */
	float ag_disp, ag_w1[3], ag_w2[4], ag_int, ag_line, ag_ialpha, ag_drift, ag_desat;

	/* pixelate */
	float px_size, px_gap;
	int px_shape;
	bool px_avg;

	/* datamosh */
	int dm_block, dm_mode;
	float dm_range, dm_amp, dm_resid, dm_intra, dm_leak, dm_key, dm_burst;
	bool dm_repeat, dm_smooth, dm_beat;
	float dm_key_t, dm_burst_left;
	bool dm_reset, dm_bursting;

	/* audio react */
	struct vfx_audio audio;
	float ar_amount, ar_value;
	bool ar_hit;

	/* test hook: MYOBS_VFX3D_DUMP=<dir> dumps the output and logs gpu ms */
	struct vfx3d_debug dbg;
	gs_texrender_t *dbg_tr;
};

static const char *rfx_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("RFX");
}

static float getf(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k);
}

static float pct(obs_data_t *s, const char *k)
{
	return (float)obs_data_get_double(s, k) / 100.0f;
}

static float frand(void)
{
	return (float)rand() / (float)RAND_MAX;
}

static float frange(float a, float b)
{
	return a + (b - a) * frand();
}

static void color_vec(struct vec4 *v, obs_data_t *s, const char *k)
{
	vfx_color_from_int(v, obs_data_get_int(s, k));
}

static void rfx_update(void *data, obs_data_t *s)
{
	struct rfx *f = data;
	int k = (int)obs_data_get_int(s, "effect");
	f->kind = (k >= 0 && k < RFX_COUNT) ? (enum rfx_kind)k : RFX_CRT;

	f->ar_amount = pct(s, "ar_amount");
	vfx_audio_update(&f->audio, s);

	/* chromatic aberration */
	f->ca_mode = (int)obs_data_get_int(s, "ca_mode");
	const char *ch[3][2] = {{"ca_r_dist", "ca_r_ang"}, {"ca_g_dist", "ca_g_ang"}, {"ca_b_dist", "ca_b_ang"}};
	float *dst[3] = {f->ca_r, f->ca_g, f->ca_b};
	for (int i = 0; i < 3; i++) {
		const float d = getf(s, ch[i][0]), a = VFX_RAD(getf(s, ch[i][1]));
		dst[i][0] = d * cosf(a);
		dst[i][1] = -d * sinf(a);
	}
	f->ca_lens[0] = getf(s, "ca_lens_r");
	f->ca_lens[1] = getf(s, "ca_lens_g");
	f->ca_lens[2] = getf(s, "ca_lens_b");
	f->ca_cx = pct(s, "ca_cx");
	f->ca_cy = pct(s, "ca_cy");
	f->ca_falloff = getf(s, "ca_falloff");
	f->ca_spectral = obs_data_get_bool(s, "ca_spectral");

	/* frame skip */
	f->skip_mode = (int)obs_data_get_int(s, "skip_mode");
	f->skip_frames = (int)obs_data_get_int(s, "skip_frames");
	f->skip_fps = getf(s, "skip_fps");
	f->skip_jitter = pct(s, "skip_jitter");

	/* interlace */
	f->il_thick = getf(s, "il_thick");
	f->il_bright = pct(s, "il_bright");
	f->il_alpha = pct(s, "il_alpha");
	f->il_comb = obs_data_get_bool(s, "il_comb");
	f->il_alt = obs_data_get_bool(s, "il_alt");

	/* posterize */
	f->po_mode = (int)obs_data_get_int(s, "po_mode");
	f->po_levels = getf(s, "po_levels");
	f->po_dither = pct(s, "po_dither");
	f->po_smooth = pct(s, "po_smooth");
	color_vec(&f->po_c1, s, "po_c1");
	color_vec(&f->po_c2, s, "po_c2");
	const char *src = obs_data_get_string(s, "po_source");
	if (!f->po_src_name || strcmp(f->po_src_name, src) != 0) {
		bfree(f->po_src_name);
		f->po_src_name = bstrdup(src);
		obs_weak_source_release(f->po_src);
		f->po_src = NULL;
		obs_source_t *o = *src ? obs_get_source_by_name(src) : NULL;
		if (o) {
			f->po_src = obs_source_get_weak_source(o);
			obs_source_release(o);
		}
	}

	/* dither */
	f->di_size = getf(s, "di_size");
	f->di_levels = getf(s, "di_levels");
	f->di_pattern = (int)obs_data_get_int(s, "di_pattern");
	f->di_palette = (int)obs_data_get_int(s, "di_palette");
	if (f->di_palette < 0 || f->di_palette >= (int)NUM_PALETTES)
		f->di_palette = 0;
	f->di_mono = obs_data_get_bool(s, "di_mono");
	f->di_snap = obs_data_get_bool(s, "di_snap");
	f->di_contrast = pct(s, "di_contrast");
	f->di_gamma = getf(s, "di_gamma");
	f->di_strength = pct(s, "di_strength");
	f->di_c1 = (uint32_t)obs_data_get_int(s, "di_c1");
	f->di_c2 = (uint32_t)obs_data_get_int(s, "di_c2");
	f->pal_dirty = true;

	/* crt */
	f->crt_mask = (int)obs_data_get_int(s, "crt_mask");
	f->crt_mask_str = pct(s, "crt_mask_str");
	f->crt_mask_size = getf(s, "crt_mask_size");
	f->crt_lines = getf(s, "crt_lines");
	f->crt_scan = pct(s, "crt_scan");
	f->crt_curve = pct(s, "crt_curve");
	f->crt_corner = pct(s, "crt_corner") * 0.25f;
	f->crt_vig = pct(s, "crt_vig");
	f->crt_bloom = pct(s, "crt_bloom");
	f->crt_bloom_thr = pct(s, "crt_bloom_thr");
	f->crt_bloom_size = (int)obs_data_get_int(s, "crt_bloom_size");
	f->crt_black = pct(s, "crt_black");
	f->crt_white = pct(s, "crt_white");
	f->crt_boost = pct(s, "crt_boost");
	f->crt_border = obs_data_get_bool(s, "crt_border");

	/* ntsc */
	f->nt_sw = getf(s, "nt_res");
	f->nt_tune = pct(s, "nt_tune");
	f->nt_noise = pct(s, "nt_noise");
	f->nt_ring = pct(s, "nt_ring");
	f->nt_ring_dist = getf(s, "nt_ring_dist");
	f->nt_ghost = pct(s, "nt_ghost");
	f->nt_ghost_dist = getf(s, "nt_ghost_dist");
	f->nt_bleed = getf(s, "nt_bleed");
	f->nt_cdelay = getf(s, "nt_cdelay");
	f->nt_sat = pct(s, "nt_sat");
	f->nt_bright = pct(s, "nt_bright");
	f->nt_tint = VFX_RAD(getf(s, "nt_tint"));
	f->nt_crawl = obs_data_get_bool(s, "nt_crawl");

	/* cathode boot */
	f->cb_mode = (int)obs_data_get_int(s, "cb_mode");
	f->cb_progress = pct(s, "cb_progress");
	f->cb_vend = pct(s, "cb_vend");
	f->cb_hend = pct(s, "cb_hend");
	if (f->cb_hend < f->cb_vend)
		f->cb_hend = f->cb_vend;
	f->cb_th = getf(s, "cb_th");
	f->cb_tv = getf(s, "cb_tv");
	f->cb_glow = getf(s, "cb_glow");
	f->cb_duration = getf(s, "cb_duration");
	color_vec(&f->cb_glow_col, s, "cb_glow_col");
	color_vec(&f->cb_bg, s, "cb_bg");

	/* matrix */
	f->mx_set = (int)obs_data_get_int(s, "mx_set");
	f->mx_size = getf(s, "mx_size");
	f->mx_speed = getf(s, "mx_speed");
	f->mx_trail = getf(s, "mx_trail");
	f->mx_density = pct(s, "mx_density");
	f->mx_min = pct(s, "mx_min");
	f->mx_head = pct(s, "mx_head");
	f->mx_flicker = getf(s, "mx_flicker");
	f->mx_black = pct(s, "mx_black");
	f->mx_white = pct(s, "mx_white");
	f->mx_glow = pct(s, "mx_glow");
	f->mx_src = obs_data_get_bool(s, "mx_src");
	f->mx_mirror = obs_data_get_bool(s, "mx_mirror");
	color_vec(&f->mx_color, s, "mx_color");
	color_vec(&f->mx_bg, s, "mx_bg");

	/* retro codec */
	f->rc_scale = getf(s, "rc_scale");
	f->rc_levels = getf(s, "rc_levels");
	f->rc_quality = pct(s, "rc_quality");
	f->rc_skip = pct(s, "rc_skip");
	f->rc_key = (int)obs_data_get_int(s, "rc_key");
	f->rc_dither = pct(s, "rc_dither");

	/* vhs */
	f->vh_jmin = getf(s, "vh_jmin");
	f->vh_jmax = getf(s, "vh_jmax");
	f->vh_jdmin = getf(s, "vh_jdmin");
	f->vh_jdmax = getf(s, "vh_jdmax");
	f->vh_jimin = getf(s, "vh_jimin");
	f->vh_jimax = getf(s, "vh_jimax");
	f->vh_wprob = pct(s, "vh_wprob");
	f->vh_wsize = pct(s, "vh_wsize");
	f->vh_wdur = getf(s, "vh_wdur");
	f->vh_pop = pct(s, "vh_pop");
	f->vh_hs1 = getf(s, "vh_hs1");
	f->vh_hs1a = pct(s, "vh_hs1a");
	f->vh_hs2 = getf(s, "vh_hs2");
	f->vh_hs2off = getf(s, "vh_hs2off");
	f->vh_hs2a = pct(s, "vh_hs2a");
	f->vh_bleed = getf(s, "vh_bleed");
	f->vh_cshift = getf(s, "vh_cshift");
	f->vh_soft = pct(s, "vh_soft");
	f->vh_noise = pct(s, "vh_noise");
	f->vh_sat = pct(s, "vh_sat");
	f->vh_track = getf(s, "vh_track");

	/* bloom */
	f->bl_mode = (int)obs_data_get_int(s, "bl_mode");
	f->bl_size = (int)obs_data_get_int(s, "bl_size");
	f->bl_thr = pct(s, "bl_thr");
	f->bl_knee = pct(s, "bl_knee");
	f->bl_intensity = pct(s, "bl_intensity");
	f->bl_w[0] = pct(s, "bl_wr");
	f->bl_w[1] = pct(s, "bl_wg");
	f->bl_w[2] = pct(s, "bl_wb");
	color_vec(&f->bl_tint, s, "bl_tint");

	/* scanlines */
	f->sc_profile = (int)obs_data_get_int(s, "sc_profile");
	f->sc_period = getf(s, "sc_period");
	f->sc_speed = getf(s, "sc_speed");
	f->sc_int = pct(s, "sc_int");
	f->sc_angle = VFX_RAD(getf(s, "sc_angle"));
	f->sc_keep = pct(s, "sc_keep");

	/* digital glitch */
	f->dg_amount = pct(s, "dg_amount");
	f->dg_disp = getf(s, "dg_disp");
	f->dg_bw[0] = getf(s, "dg_bw_min");
	f->dg_bw[1] = fmaxf(getf(s, "dg_bw_max"), f->dg_bw[0]);
	f->dg_bh[0] = getf(s, "dg_bh_min");
	f->dg_bh[1] = fmaxf(getf(s, "dg_bh_max"), f->dg_bh[0]);
	f->dg_int[0] = getf(s, "dg_int_min");
	f->dg_int[1] = fmaxf(getf(s, "dg_int_max"), f->dg_int[0]);
	f->dg_drift = getf(s, "dg_drift");
	f->dg_dh[0] = getf(s, "dg_dh_min");
	f->dg_dh[1] = fmaxf(getf(s, "dg_dh_max"), f->dg_dh[0]);
	f->dg_corrupt = pct(s, "dg_corrupt");
	f->dg_rgb = obs_data_get_bool(s, "dg_rgb");

	/* analog glitch */
	f->ag_disp = getf(s, "ag_disp");
	f->ag_w1[0] = getf(s, "ag_w1_speed");
	f->ag_w1[1] = getf(s, "ag_w1_scale");
	f->ag_w1[2] = pct(s, "ag_w1_thr");
	f->ag_w2[0] = getf(s, "ag_w2_speed");
	f->ag_w2[1] = getf(s, "ag_w2_scale");
	f->ag_w2[2] = pct(s, "ag_w2_thr");
	f->ag_w2[3] = pct(s, "ag_w2_inf");
	f->ag_int = pct(s, "ag_int");
	f->ag_line = pct(s, "ag_line");
	f->ag_ialpha = pct(s, "ag_ialpha");
	f->ag_drift = getf(s, "ag_drift");
	f->ag_desat = pct(s, "ag_desat");

	/* pixelate */
	f->px_size = getf(s, "px_size");
	f->px_gap = pct(s, "px_gap");
	f->px_shape = (int)obs_data_get_int(s, "px_shape");
	f->px_avg = obs_data_get_bool(s, "px_avg");

	/* datamosh */
	f->dm_block = (int)obs_data_get_int(s, "dm_block");
	if (f->dm_block != 8 && f->dm_block != 16 && f->dm_block != 32)
		f->dm_block = 16;
	f->dm_mode = (int)obs_data_get_int(s, "dm_mode");
	f->dm_range = getf(s, "dm_range");
	f->dm_amp = pct(s, "dm_amp");
	f->dm_resid = pct(s, "dm_resid");
	f->dm_intra = pct(s, "dm_intra");
	f->dm_leak = pct(s, "dm_leak");
	f->dm_key = getf(s, "dm_key");
	f->dm_burst = getf(s, "dm_burst");
	f->dm_repeat = obs_data_get_bool(s, "dm_repeat");
	f->dm_smooth = obs_data_get_bool(s, "dm_smooth");
	f->dm_beat = obs_data_get_bool(s, "dm_beat");
}

static void release_state(struct rfx *f)
{
	vfx_texrender_release(&f->tr_pp[0], GS_ZS_NONE);
	vfx_texrender_release(&f->tr_pp[1], GS_ZS_NONE);
	vfx_texrender_release(&f->tr_small[0], GS_ZS_NONE);
	vfx_texrender_release(&f->tr_small[1], GS_ZS_NONE);
	vfx_texrender_release(&f->tr_motion, GS_ZS_NONE);
	vfx_texrender_release(&f->tr_strip, GS_ZS_NONE);
	f->have_pp = f->have_small = f->have_motion = false;
	f->alloc = false;
}

static void rfx_destroy(void *data)
{
	struct rfx *f = data;
	obs_hotkey_unregister(f->hk);
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	for (int i = 0; i < 2; i++) {
		gs_texrender_destroy(f->tr_pp[i]);
		gs_texrender_destroy(f->tr_small[i]);
	}
	gs_texrender_destroy(f->tr_motion);
	gs_texrender_destroy(f->tr_strip);
	gs_texture_destroy(f->pal_tex);
	gs_texrender_destroy(f->dbg_tr);
	vfx3d_debug_free(&f->dbg);
	shared_release();
	obs_leave_graphics();
	obs_weak_source_release(f->po_src);
	bfree(f->po_src_name);
	bfree(f);
}

static void rfx_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct rfx *f = data;
	if (pressed)
		f->trigger = true;
}

static void *rfx_create(obs_data_t *settings, obs_source_t *context)
{
	struct rfx *f = bzalloc(sizeof(*f));
	f->context = context;
	f->seed = (float)(rand() % 1000) / 10.0f;
	f->last_kind = RFX_COUNT;
	vfx3d_debug_init(&f->dbg);
	vfx_audio_init(&f->audio);
	vfx_audio_set_owner(&f->audio, context);

	obs_enter_graphics();
	const bool ok = shared_acquire();
	for (int i = 0; i < 2; i++) {
		f->tr_pp[i] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		f->tr_small[i] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	}
	f->tr_motion = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->tr_strip = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->pal_tex = gs_texture_create(16, 1, GS_RGBA, 1, NULL, GS_DYNAMIC);
	obs_leave_graphics();

	if (!ok) {
		rfx_destroy(f);
		return NULL;
	}
	f->hk = obs_hotkey_register_source(context, "myobs_vfx.retro_trigger", obs_module_text("RFX.Hotkey"),
					   rfx_hotkey, f);
	rfx_update(f, settings);
	f->cb_p = f->cb_mode == 1 ? 1.0f : 0.0f;
	f->cb_target = 0.0f;
	return f;
}

static void rfx_hide(void *data)
{
	struct rfx *f = data;
	obs_enter_graphics();
	release_state(f);
	obs_leave_graphics();
}

/* ------------------------------------------------------------------ */
/* tick: all time based state advances once per frame                  */

static void vhs_tick(struct rfx *f, float dt, float a)
{
	/* frame jitter events: wait a random interval, then bounce for a random period */
	if (f->vh_jmax > 0.0f) {
		f->vh_jleft -= dt;
		if (f->vh_jon) {
			const float sz = f->vh_jsize * (1.0f + 2.0f * a);
			f->vh_jx = (frand() - 0.5f) * sz * 0.5f;
			f->vh_jy = (frand() - 0.5f) * 2.0f * sz;
			if (f->vh_jleft <= 0.0f) {
				f->vh_jon = false;
				f->vh_jleft = frange(f->vh_jimin, fmaxf(f->vh_jimax, f->vh_jimin));
			}
		} else {
			f->vh_jx = f->vh_jy = 0.0f;
			if (f->vh_jleft <= 0.0f || a > 0.6f) {
				f->vh_jon = true;
				f->vh_jsize = frange(f->vh_jmin, fmaxf(f->vh_jmax, f->vh_jmin));
				f->vh_jleft = frange(f->vh_jdmin, fmaxf(f->vh_jdmax, f->vh_jdmin));
			}
		}
	} else {
		f->vh_jx = f->vh_jy = 0.0f;
	}

	/* tape wrinkle */
	if (f->vh_wleft > 0.0f) {
		f->vh_wleft -= dt;
		f->vh_wt += dt;
		f->vh_wy += dt * 0.05f;
	} else if (f->vh_wprob > 0.0f && frand() < f->vh_wprob * dt * 2.0f) {
		f->vh_wlen = fmaxf(f->vh_wdur, 0.05f);
		f->vh_wleft = f->vh_wlen;
		f->vh_wt = 0.0f;
		f->vh_wy = frand();
	}
}

static void rfx_tick(void *data, float seconds)
{
	struct rfx *f = data;
	vfx3d_debug_tick(&f->dbg, seconds);
	f->ar_hit = vfx_audio_tick(&f->audio, seconds, &f->ar_value);
	const float a = f->ar_amount * f->ar_value;
	f->tick_pending = true;
	f->time += seconds;
	if (f->time > 3600.0f)
		f->time -= 3600.0f;

	const bool trig = f->trigger;
	f->trigger = false;

	switch (f->kind) {
	case RFX_SKIP:
		if (f->skip_mode == 1) {
			f->skip_acc += seconds;
			const float per = 1.0f / fmaxf(f->skip_fps * (1.0f - 0.5f * fminf(a, 1.0f)), 0.5f);
			if (f->skip_acc >= per) {
				f->skip_acc = fmodf(f->skip_acc, per) * (1.0f - f->skip_jitter * frand());
				f->skip_capture = true;
			}
		} else if (++f->skip_count > f->skip_target) {
			f->skip_count = 0;
			const int extra = (int)(f->skip_jitter * (float)f->skip_frames * frand() + 0.5f) +
					  (int)(a * 4.0f);
			f->skip_target = f->skip_frames + extra;
			f->skip_capture = true;
		}
		break;
	case RFX_INTERLACE:
		if (f->il_alt)
			f->il_field = f->il_field > 0.5f ? 0.0f : 1.0f;
		break;
	case RFX_NTSC:
		if (f->nt_crawl)
			f->nt_frame = f->nt_frame > 0.5f ? 0.0f : 1.0f;
		break;
	case RFX_BOOT: {
		obs_source_t *parent = obs_filter_get_parent(f->context);
		const bool showing = parent && obs_source_showing(parent);
		if (f->cb_mode == 1 && showing && !f->was_showing) {
			f->cb_p = 1.0f; /* power on each time the source shows up */
			f->cb_target = 0.0f;
		}
		f->was_showing = showing;
		if (trig || (f->ar_hit && f->audio.enabled))
			f->cb_target = f->cb_target > 0.5f ? 0.0f : 1.0f;
		const float step = seconds / fmaxf(f->cb_duration, 0.05f);
		if (f->cb_p < f->cb_target)
			f->cb_p = fminf(f->cb_p + step, f->cb_target);
		else if (f->cb_p > f->cb_target)
			f->cb_p = fmaxf(f->cb_p - step, f->cb_target);
		break;
	}
	case RFX_CODEC:
		break;
	case RFX_VHS:
		vhs_tick(f, seconds, a);
		break;
	case RFX_DATAMOSH:
		if (f->dm_mode == 0) {
			if (trig) {
				f->dm_reset = true;
			} else if (f->dm_key > 0.0f) {
				f->dm_key_t += seconds;
				if (f->dm_key_t >= f->dm_key) {
					f->dm_key_t = 0.0f;
					f->dm_reset = true;
				}
			}
		} else {
			if (trig || (f->dm_beat && f->ar_hit)) {
				if (!f->dm_bursting)
					f->dm_reset = true;
				f->dm_bursting = true;
				f->dm_burst_left = f->dm_burst;
			}
			if (f->dm_bursting) {
				f->dm_burst_left -= seconds;
				if (f->dm_burst_left <= 0.0f)
					f->dm_bursting = false;
			}
		}
		break;
	default:
		break;
	}
}

/* ------------------------------------------------------------------ */
/* render helpers                                                     */

static bool rpass(gs_texrender_t *tr, const char *tech, gs_texture_t *img, uint32_t w, uint32_t h)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return false;
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(false);
	stex("image", img);
	while (gs_effect_loop(g_effect, tech))
		gs_draw_sprite(img, 0, w, h);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

static void rdraw(const char *tech, gs_texture_t *img, uint32_t cx, uint32_t cy)
{
	stex("image", img);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(g_effect, tech))
		gs_draw_sprite(img, 0, cx, cy);
	gs_blend_state_pop();
}

static void common_params(struct rfx *f, uint32_t cx, uint32_t cy)
{
	sv2("dim", (float)cx, (float)cy);
	sf("time", f->time);
	sf("seed", f->seed);
}

/* Bloom chain: bright pass at 1/2, dual filter down to 1/2^levels and back up. Returns the
 * blurred texture; all targets it used are in tr[] (put them back after drawing). */
#define BLOOM_MAX 6
static gs_texture_t *bloom_chain(gs_texture_t *src, uint32_t cx, uint32_t cy, int levels, float thr, float knee,
				 int mode, const float *w, gs_texrender_t **tr, int *ntr)
{
	*ntr = 0;
	if (levels < 1)
		levels = 1;
	if (levels > BLOOM_MAX)
		levels = BLOOM_MAX;
	uint32_t lw[BLOOM_MAX], lh[BLOOM_MAX];
	gs_texrender_t *down[BLOOM_MAX] = {0};
	for (int i = 0; i < levels; i++) {
		lw[i] = (cx >> (i + 1)) ? (cx >> (i + 1)) : 1;
		lh[i] = (cy >> (i + 1)) ? (cy >> (i + 1)) : 1;
	}

	sf("bl_thr", thr);
	sf("bl_knee", knee);
	sf("bl_mode", (float)mode);
	if (mode == 0)
		sv3("bl_weights", 0.299f, 0.587f, 0.114f);
	else
		sv3("bl_weights", w[0], w[1], w[2]);

	down[0] = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, lw[0], lh[0]);
	if (!down[0])
		return NULL;
	tr[(*ntr)++] = down[0];
	sv2("texel", 0.5f / (float)cx, 0.5f / (float)cy);
	if (!rpass(down[0], "BloomBright", src, lw[0], lh[0]))
		return NULL;

	for (int i = 1; i < levels; i++) {
		down[i] = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, lw[i], lh[i]);
		if (!down[i])
			return NULL;
		tr[(*ntr)++] = down[i];
		sv2("texel", 1.0f / (float)lw[i - 1], 1.0f / (float)lh[i - 1]);
		if (!rpass(down[i], "KawaseDown", gs_texrender_get_texture(down[i - 1]), lw[i], lh[i]))
			return NULL;
	}
	gs_texture_t *cur = gs_texrender_get_texture(down[levels - 1]);
	for (int i = levels - 2; i >= 0; i--) {
		gs_texrender_t *up = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, lw[i], lh[i]);
		if (!up)
			return NULL;
		tr[(*ntr)++] = up;
		sv2("texel", 0.5f / (float)lw[i + 1], 0.5f / (float)lh[i + 1]);
		if (!rpass(up, "KawaseUp", cur, lw[i], lh[i]))
			return NULL;
		cur = gs_texrender_get_texture(up);
	}
	return cur;
}

static void put_all(gs_texrender_t **tr, int n)
{
	for (int i = 0; i < n; i++)
		vfx_scratch_put(tr[i]);
}

static void upload_palette(struct rfx *f)
{
	if (!f->pal_dirty || !f->pal_tex)
		return;
	f->pal_dirty = false;
	uint8_t px[16 * 4] = {0};
	const struct palette *p = &palettes[f->di_palette];
	for (int i = 0; i < 16; i++) {
		uint32_t c = 0;
		if (f->di_palette == 1) {
			/* OBS colour ints are 0xAABBGGRR */
			const uint32_t v = i == 0 ? f->di_c1 : f->di_c2;
			c = ((v & 0xFF) << 16) | (v & 0xFF00) | ((v >> 16) & 0xFF);
		} else if (i < p->n) {
			c = p->c[i];
		}
		px[i * 4 + 0] = (uint8_t)(c >> 16);
		px[i * 4 + 1] = (uint8_t)(c >> 8);
		px[i * 4 + 2] = (uint8_t)c;
		px[i * 4 + 3] = 255;
	}
	gs_texture_set_image(f->pal_tex, px, 16 * 4, false);
}

static void render_strip(struct rfx *f)
{
	obs_source_t *src = f->po_src ? obs_weak_source_get_source(f->po_src) : NULL;
	if (!src)
		return;
	obs_source_t *parent = obs_filter_get_parent(f->context);
	const uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	if (src != parent && w && h) {
		gs_texrender_reset(f->tr_strip);
		if (gs_texrender_begin(f->tr_strip, 256, 1)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			/* the strip is the horizontal centre line of the source */
			gs_ortho(0.0f, (float)w, (float)h * 0.5f - 0.5f, (float)h * 0.5f + 0.5f, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			obs_source_video_render(src);
			gs_blend_state_pop();
			gs_texrender_end(f->tr_strip);
			f->alloc = true;
		}
	}
	obs_source_release(src);
}

/* ------------------------------------------------------------------ */
/* single pass looks: params                                          */

static bool single_pass_params(struct rfx *f, uint32_t cx, uint32_t cy, const char **tech)
{
	const float a = f->ar_amount * f->ar_value;
	switch (f->kind) {
	case RFX_CA: {
		const float k = 1.0f + 3.0f * a;
		*tech = "CA";
		sf("ca_mode", (float)f->ca_mode);
		if (f->ca_mode == 0) {
			sv2("ca_r", f->ca_r[0] * k, f->ca_r[1] * k);
			sv2("ca_g", f->ca_g[0] * k, f->ca_g[1] * k);
			sv2("ca_b", f->ca_b[0] * k, f->ca_b[1] * k);
		} else {
			sv2("ca_r", f->ca_lens[0] * k, 0.0f);
			sv2("ca_g", f->ca_lens[1] * k, 0.0f);
			sv2("ca_b", f->ca_lens[2] * k, 0.0f);
		}
		sv2("ca_center", f->ca_cx, f->ca_cy);
		sf("ca_falloff", f->ca_falloff);
		sf("ca_spectral", f->ca_spectral ? 1.0f : 0.0f);
		return true;
	}
	case RFX_INTERLACE:
		*tech = "Interlace";
		sf("il_thick", f->il_thick);
		sf("il_bright", fminf(f->il_bright + a * 0.5f, 1.0f));
		sf("il_alpha", f->il_alpha);
		sf("il_field", f->il_field);
		sf("il_comb", 0.0f);
		return true;
	case RFX_POSTERIZE:
		*tech = "Posterize";
		sf("po_levels", fmaxf(f->po_levels * (1.0f - 0.6f * fminf(a, 1.0f)), 2.0f));
		sf("po_mode", (float)f->po_mode);
		sv4("po_c1", &f->po_c1);
		sv4("po_c2", &f->po_c2);
		sf("po_dither", f->po_dither);
		sf("po_smooth", f->po_smooth);
		return true;
	case RFX_DITHER:
		*tech = "Dither";
		upload_palette(f);
		stex("pal_tex", f->pal_tex);
		sf("di_size", f->di_size * (1.0f + 2.0f * a));
		sf("di_levels", f->di_levels);
		sf("di_pattern", (float)f->di_pattern);
		sf("di_pal_count", (float)palettes[f->di_palette].n);
		sf("di_mono", f->di_mono ? 1.0f : 0.0f);
		sf("di_contrast", f->di_contrast);
		sf("di_gamma", f->di_gamma);
		sf("di_strength", f->di_strength);
		sf("di_snap", f->di_snap ? 1.0f : 0.0f);
		return true;
	case RFX_BOOT:
		*tech = "Boot";
		sf("cb_p", f->cb_mode == 0 ? f->cb_progress : f->cb_p);
		sf("cb_vend", f->cb_vend);
		sf("cb_hend", f->cb_hend);
		sf("cb_th", f->cb_th);
		sf("cb_tv", f->cb_tv);
		sf("cb_glow", f->cb_glow);
		sv4("cb_glow_col", &f->cb_glow_col);
		sv4("cb_bg", &f->cb_bg);
		return true;
	case RFX_MATRIX: {
		static const float sets[7][2] = {{0, 38}, {28, 10}, {28, 2}, {28, 16}, {38, 26}, {28, 36}, {0, 28}};
		const int si = (f->mx_set >= 0 && f->mx_set < 7) ? f->mx_set : 0;
		*tech = "Matrix";
		stex("glyph_tex", g_glyphs);
		sf("mx_cell", fmaxf(f->mx_size, 4.0f));
		sf("mx_speed", f->mx_speed * (1.0f + a));
		sf("mx_trail", f->mx_trail);
		sf("mx_density", f->mx_density);
		sf("mx_min", f->mx_min);
		sf("mx_head", f->mx_head);
		sf("mx_flicker", f->mx_flicker);
		sf("mx_src", f->mx_src ? 1.0f : 0.0f);
		sv4("mx_color", &f->mx_color);
		sv4("mx_bg", &f->mx_bg);
		sf("mx_black", f->mx_black);
		sf("mx_white", f->mx_white);
		sf("mx_glow", f->mx_glow * (1.0f + a));
		sf("mx_set_start", sets[si][0]);
		sf("mx_set_count", sets[si][1]);
		sf("mx_mirror", f->mx_mirror ? 1.0f : 0.0f);
		return true;
	}
	case RFX_VHS: {
		*tech = "VHS";
		sv2("vh_jitter", f->vh_jx, f->vh_jy);
		float wr = 0.0f;
		if (f->vh_wleft > 0.0f)
			wr = sinf((float)M_PI * fminf(f->vh_wt / f->vh_wlen, 1.0f));
		sv4f("vh_wrinkle", wr, fmodf(f->vh_wy, 1.0f), fmaxf(f->vh_wsize * 0.5f, 0.005f), f->vh_wt * 9.0f);
		sf("vh_pop", fminf(f->vh_pop + a, 2.0f));
		sf("vh_hs1", f->vh_hs1);
		sf("vh_hs1a", f->vh_hs1a);
		sf("vh_hs2", f->vh_hs2);
		sf("vh_hs2off", f->vh_hs2off);
		sf("vh_hs2a", f->vh_hs2a);
		sf("vh_bleed", f->vh_bleed);
		sf("vh_cshift", f->vh_cshift);
		sf("vh_soft", f->vh_soft);
		sf("vh_noise", fminf(f->vh_noise + 0.5f * a, 1.5f));
		sf("vh_sat", f->vh_sat);
		sf("vh_track", f->vh_track * (1.0f + 3.0f * a));
		return true;
	}
	case RFX_SCAN:
		*tech = "Scanlines";
		sf("sc_period", f->sc_period);
		sf("sc_speed", f->sc_speed * (1.0f + 2.0f * a));
		sf("sc_int", fminf(f->sc_int + 0.5f * a, 1.0f));
		sf("sc_profile", (float)f->sc_profile);
		sf("sc_angle", f->sc_angle);
		sf("sc_keep", f->sc_keep);
		return true;
	case RFX_DGLITCH:
		*tech = "DGlitch";
		sf("dg_amount", fminf(f->dg_amount + a, 1.0f));
		sf("dg_disp", f->dg_disp * (1.0f + a));
		sv2("dg_bw", f->dg_bw[0], f->dg_bw[1]);
		sv2("dg_bh", f->dg_bh[0], f->dg_bh[1]);
		sv2("dg_rate", f->dg_int[0], f->dg_int[1]);
		sf("dg_drift", f->dg_drift * (1.0f + 2.0f * a));
		sv2("dg_dh", f->dg_dh[0], f->dg_dh[1]);
		sf("dg_corrupt", f->dg_corrupt);
		sf("dg_rgb", f->dg_rgb ? 1.0f : 0.0f);
		return true;
	case RFX_AGLITCH:
		*tech = "AGlitch";
		sf("ag_disp", f->ag_disp * (1.0f + a));
		sv3("ag_w1", f->ag_w1[0], f->ag_w1[1], fmaxf(f->ag_w1[2] - 0.5f * a, 0.0f));
		sv4f("ag_w2", f->ag_w2[0], f->ag_w2[1], fmaxf(f->ag_w2[2] - 0.5f * a, 0.0f), f->ag_w2[3]);
		sf("ag_int", f->ag_int);
		sf("ag_line", f->ag_line);
		sf("ag_ialpha", f->ag_ialpha);
		sf("ag_drift", f->ag_drift);
		sf("ag_desat", f->ag_desat);
		return true;
	case RFX_PIXELATE:
		*tech = "Pixelate";
		sf("px_size", f->px_size * (1.0f + 3.0f * a));
		sf("px_gap", f->px_gap);
		sf("px_shape", (float)f->px_shape);
		sf("px_avg", f->px_avg ? 1.0f : 0.0f);
		return true;
	default:
		break;
	}
	UNUSED_PARAMETER(cx);
	UNUSED_PARAMETER(cy);
	return false;
}

/* true if the current settings leave the picture untouched: skip the filter (zero cost) */
static bool rfx_is_noop(struct rfx *f)
{
	const bool audio = f->audio.enabled && f->ar_amount > 0.0f;
	switch (f->kind) {
	case RFX_BOOT:
		return (f->cb_mode == 0 ? f->cb_progress : f->cb_p) <= 0.0f;
	case RFX_SKIP:
		return f->skip_mode == 0 && f->skip_frames == 0 && f->skip_jitter <= 0.0f && !audio;
	case RFX_BLOOM:
		return f->bl_intensity <= 0.0f && !audio;
	case RFX_SCAN:
		return f->sc_int <= 0.0f && !audio;
	case RFX_DGLITCH:
		return f->dg_amount <= 0.0f && !audio;
	case RFX_PIXELATE:
		return f->px_size <= 1.0f && f->px_gap <= 0.0f && !audio;
	case RFX_DATAMOSH:
		return f->dm_mode == 1 && !f->dm_bursting;
	default:
		return false;
	}
}

/* ------------------------------------------------------------------ */
/* multi pass / stateful looks                                        */

static void render_skip(struct rfx *f, uint32_t cx, uint32_t cy)
{
	if (f->skip_capture || !f->have_pp || f->st_cx != cx || f->st_cy != cy) {
		f->skip_capture = false;
		if (vfx_render_input(f->context, f->tr_pp[0], cx, cy)) {
			f->have_pp = true;
			f->alloc = true;
			f->st_cx = cx;
			f->st_cy = cy;
		}
	}
	gs_texture_t *t = gs_texrender_get_texture(f->tr_pp[0]);
	if (f->have_pp && t)
		vfx_draw_texture(t, cx, cy);
}

static void render_interlace_comb(struct rfx *f, uint32_t cx, uint32_t cy)
{
	/* fields: the other lines show the previous frame (motion combing). The input is rendered
	 * straight into a ping-pong pair, so the previous frame costs no copy. */
	gs_texture_t *cur;
	if (f->tick_pending || !f->have_pp || f->st_cx != cx || f->st_cy != cy) {
		f->pp ^= 1;
		if (!vfx_render_input(f->context, f->tr_pp[f->pp], cx, cy))
			return;
		f->have_pp = true;
		f->alloc = true;
		f->st_cx = cx;
		f->st_cy = cy;
	}
	cur = gs_texrender_get_texture(f->tr_pp[f->pp]);
	gs_texture_t *prev = gs_texrender_get_texture(f->tr_pp[f->pp ^ 1]);
	if (!cur)
		return;
	const char *tech;
	single_pass_params(f, cx, cy, &tech);
	common_params(f, cx, cy);
	sf("il_comb", prev ? 1.0f : 0.0f);
	stex("aux_tex", prev ? prev : cur);
	rdraw("Interlace", cur, cx, cy);
}

static void render_codec(struct rfx *f, uint32_t cx, uint32_t cy)
{
	const float scale = fmaxf(f->rc_scale, 1.0f);
	uint32_t sw = (uint32_t)((float)cx / scale), sh = (uint32_t)((float)cy / scale);
	sw = sw < 4 ? 4 : sw;
	sh = sh < 4 ? 4 : sh;
	const bool resized = f->st_cx != sw || f->st_cy != sh;

	if (f->tick_pending || !f->have_small || resized) {
		gs_texrender_t *tr_in;
		gs_texture_t *in = vfx_render_input_scratch(f->context, &tr_in, cx, cy, 0);
		if (!in)
			return;
		gs_texrender_t *tr_s = vfx_scratch_get(GS_RGBA, GS_ZS_NONE, sw, sh);
		if (tr_s) {
			common_params(f, sw, sh);
			sv2("texel", scale * 0.25f / (float)cx, scale * 0.25f / (float)cy);
			if (rpass(tr_s, "Down", in, sw, sh)) {
				gs_texture_t *small = gs_texrender_get_texture(tr_s);
				const bool key = resized || !f->have_small || (f->rc_key > 0 && f->rc_frame % f->rc_key == 0);
				f->rc_frame++;
				gs_texture_t *prev = key ? small : gs_texrender_get_texture(f->tr_small[f->sp]);
				sv2("sdim", (float)sw, (float)sh);
				sf("rc_levels", f->rc_levels);
				sf("rc_solid", (1.0f - f->rc_quality) * 0.35f + 0.005f);
				sf("rc_skip", f->rc_skip * 0.12f);
				sf("rc_key", key ? 1.0f : 0.0f);
				sf("rc_dither", f->rc_dither);
				stex("aux_tex", prev ? prev : small);
				if (rpass(f->tr_small[f->sp ^ 1], "Codec", small, sw, sh)) {
					f->sp ^= 1;
					f->have_small = true;
					f->alloc = true;
					f->st_cx = sw;
					f->st_cy = sh;
				}
			}
			vfx_scratch_put(tr_s);
		}
		vfx_scratch_put(tr_in);
	}
	gs_texture_t *out = gs_texrender_get_texture(f->tr_small[f->sp]);
	if (f->have_small && out)
		rdraw("DrawPoint", out, cx, cy);
}

static void render_datamosh(struct rfx *f, uint32_t cx, uint32_t cy)
{
	gs_texrender_t *tr_in;
	gs_texture_t *in = vfx_render_input_scratch(f->context, &tr_in, cx, cy, 0);
	if (!in)
		return;

	const uint32_t sw = cx / 4 > 0 ? cx / 4 : 1, sh = cy / 4 > 0 ? cy / 4 : 1;
	const float bs = (float)f->dm_block / 4.0f; /* block size in small pixels */
	const uint32_t mw = (uint32_t)ceilf((float)sw / bs), mh = (uint32_t)ceilf((float)sh / bs);
	const bool resized = f->st_cx != cx || f->st_cy != cy;

	if (f->tick_pending || !f->have_pp || resized) {
		common_params(f, cx, cy);
		sv2("texel", 1.0f / (float)cx, 1.0f / (float)cy);
		gs_texrender_t *cur_tr = f->tr_small[f->sp ^ 1];
		bool ok = rpass(cur_tr, "Down", in, sw, sh);
		gs_texture_t *cur_s = ok ? gs_texrender_get_texture(cur_tr) : NULL;
		gs_texture_t *prev_s = gs_texrender_get_texture(f->tr_small[f->sp]);

		if (ok && (f->dm_reset || resized || !f->have_pp || !f->have_small || !prev_s)) {
			/* keyframe: the mosh buffer becomes the current picture */
			f->dm_reset = false;
			if (rpass(f->tr_pp[f->pp], "Draw", in, cx, cy)) {
				f->have_pp = true;
				f->have_small = true;
				f->have_motion = false;
				f->st_cx = cx;
				f->st_cy = cy;
				f->alloc = true;
				f->sp ^= 1;
			}
		} else if (ok) {
			sv2("sdim", (float)sw, (float)sh);
			sv2("mdim", (float)mw, (float)mh);
			sf("dm_bs", bs);
			sf("dm_range", fmaxf(f->dm_range / 4.0f, 1.0f));
			if (!(f->dm_repeat && f->have_motion)) {
				stex("aux_tex", prev_s);
				f->have_motion = rpass(f->tr_motion, f->dm_block == 8 ? "DmMotion2" : "DmMotion", cur_s, mw, mh);
			}
			const float a = f->ar_amount * f->ar_value;
			sf("dm_amp", f->dm_amp * (1.0f + 2.0f * a));
			/* repeat (bloom): only the frozen motion repeats, a live residual on stale vectors turns to mush */
			sf("dm_resid", f->dm_repeat ? 0.0f : f->dm_resid);
			sf("dm_intra", f->dm_intra * 0.25f);
			sf("dm_leak", f->dm_leak * 0.2f);
			sf("dm_smooth", f->dm_smooth ? 1.0f : 0.0f);
			stex("aux_tex", gs_texrender_get_texture(f->tr_pp[f->pp]));
			stex("aux2_tex", gs_texrender_get_texture(f->tr_motion));
			stex("aux3_tex", cur_s);
			stex("pal_tex", prev_s);
			/* libobs clears every effect value after each technique: set the shared ones again */
			sv2("dim", (float)cx, (float)cy);
			sv2("sdim", (float)sw, (float)sh);
			sv2("mdim", (float)mw, (float)mh);
			sf("dm_bs", bs);
			if (f->have_motion && rpass(f->tr_pp[f->pp ^ 1], "DmMosh", in, cx, cy))
				f->pp ^= 1;
			f->sp ^= 1;
		}
	}

	gs_texture_t *out = gs_texrender_get_texture(f->tr_pp[f->pp]);
	vfx_draw_texture(f->have_pp && out ? out : in, cx, cy);
	vfx_scratch_put(tr_in);
}

static void render_crt(struct rfx *f, uint32_t cx, uint32_t cy)
{
	gs_texrender_t *tr_in;
	gs_texture_t *in = vfx_render_input_scratch(f->context, &tr_in, cx, cy, 0);
	if (!in)
		return;
	const float a = f->ar_amount * f->ar_value;
	gs_texrender_t *tr[BLOOM_MAX * 2];
	int ntr = 0;
	gs_texture_t *bloom = NULL;
	if (f->crt_bloom > 0.0f || a > 0.0f) {
		static const float w[3] = {0.299f, 0.587f, 0.114f};
		bloom = bloom_chain(in, cx, cy, f->crt_bloom_size, f->crt_bloom_thr, 0.5f, 0, w, tr, &ntr);
	}
	common_params(f, cx, cy);
	stex("aux_tex", bloom ? bloom : in);
	sf("crt_curve", f->crt_curve);
	sf("crt_corner", f->crt_corner);
	sf("crt_vig", f->crt_vig);
	sf("crt_mask", (float)f->crt_mask);
	sf("crt_mask_str", f->crt_mask_str);
	sf("crt_mask_size", f->crt_mask_size);
	sf("crt_lines", f->crt_lines);
	sf("crt_scan", f->crt_scan);
	sf("crt_bloom", bloom ? f->crt_bloom + a : 0.0f);
	sf("crt_black", f->crt_black);
	sf("crt_white", f->crt_white);
	sf("crt_boost", f->crt_boost);
	sf("crt_border", f->crt_border ? 1.0f : 0.0f);
	rdraw("CRT", in, cx, cy);
	put_all(tr, ntr);
	vfx_scratch_put(tr_in);
}

static void render_bloom(struct rfx *f, uint32_t cx, uint32_t cy)
{
	gs_texrender_t *tr_in;
	gs_texture_t *in = vfx_render_input_scratch(f->context, &tr_in, cx, cy, 0);
	if (!in)
		return;
	const float a = f->ar_amount * f->ar_value;
	gs_texrender_t *tr[BLOOM_MAX * 2];
	int ntr = 0;
	gs_texture_t *bloom = bloom_chain(in, cx, cy, f->bl_size, f->bl_thr, f->bl_knee, f->bl_mode, f->bl_w, tr, &ntr);
	if (bloom) {
		common_params(f, cx, cy);
		stex("aux_tex", bloom);
		sf("bl_intensity", f->bl_intensity * (1.0f + 3.0f * a));
		sv4("bl_tint", &f->bl_tint);
		rdraw("BloomCombine", in, cx, cy);
	} else {
		vfx_draw_texture(in, cx, cy);
	}
	put_all(tr, ntr);
	vfx_scratch_put(tr_in);
}

static bool ntsc_params(struct rfx *f, uint32_t cx, uint32_t cy, uint32_t sw, float a)
{
	common_params(f, cx, cy);
	sf("nt_sw", (float)sw);
	sf("nt_freq", 0.25f);
	sf("nt_phase", f->nt_tune * (float)M_PI * 0.5f);
	sf("nt_frame", f->nt_frame);
	sf("nt_noise", f->nt_noise + 0.5f * a);
	sf("nt_tune", f->nt_tune);
	sf("nt_bleed", fminf(f->nt_bleed, 16.0f));
	sf("nt_cdelay", f->nt_cdelay);
	sf("nt_ring", f->nt_ring);
	sf("nt_ring_dist", f->nt_ring_dist);
	sf("nt_ghost", f->nt_ghost);
	sf("nt_ghost_dist", f->nt_ghost_dist);
	sf("nt_sat", f->nt_sat);
	sf("nt_bright", f->nt_bright);
	sf("nt_tint", f->nt_tint);
	return true;
}

static void render_ntsc(struct rfx *f, uint32_t cx, uint32_t cy)
{
	gs_texrender_t *tr_in;
	gs_texture_t *in = vfx_render_input_scratch(f->context, &tr_in, cx, cy, 0);
	if (!in)
		return;
	const float a = f->ar_amount * f->ar_value;
	uint32_t sw = (uint32_t)fmaxf(f->nt_sw, 64.0f);
	if (sw > cx * 2)
		sw = cx * 2;
	gs_texrender_t *sig = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, sw, cy);
	if (sig && ntsc_params(f, cx, cy, sw, a) && rpass(sig, "NtscEncode", in, sw, cy)) {
		/* every technique end clears the effect params: set them again for the decode */
		ntsc_params(f, cx, cy, sw, a);
		stex("aux_tex", gs_texrender_get_texture(sig));
		rdraw("NtscDecode", in, cx, cy);
	} else {
		vfx_draw_texture(in, cx, cy);
	}
	if (sig)
		vfx_scratch_put(sig);
	vfx_scratch_put(tr_in);
}

static void rfx_render_inner(struct rfx *f)
{
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (f->kind != f->last_kind) {
		/* another look: drop the state of the old one */
		release_state(f);
		f->last_kind = f->kind;
		f->st_cx = f->st_cy = 0;
		f->dm_reset = true;
	}

	if (!cx || !cy || !g_effect || rfx_is_noop(f)) {
		/* idle (e.g. datamosh between bursts): give the persistent targets back */
		if (f->alloc)
			release_state(f);
		obs_source_skip_video_filter(f->context);
		f->tick_pending = false;
		return;
	}

	switch (f->kind) {
	case RFX_SKIP:
		render_skip(f, cx, cy);
		break;
	case RFX_CRT:
		render_crt(f, cx, cy);
		break;
	case RFX_NTSC:
		render_ntsc(f, cx, cy);
		break;
	case RFX_CODEC:
		render_codec(f, cx, cy);
		break;
	case RFX_BLOOM:
		render_bloom(f, cx, cy);
		break;
	case RFX_DATAMOSH:
		render_datamosh(f, cx, cy);
		break;
	case RFX_INTERLACE:
		if (f->il_comb) {
			render_interlace_comb(f, cx, cy);
			break;
		}
		/* fall through */
	default: {
		bool strip = false;
		if (f->kind == RFX_POSTERIZE && f->po_mode == 3) {
			render_strip(f);
			strip = gs_texrender_get_texture(f->tr_strip) != NULL;
		}
		if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
			break;
		const char *tech = "Draw";
		single_pass_params(f, cx, cy, &tech);
		common_params(f, cx, cy);
		if (f->kind == RFX_POSTERIZE && f->po_mode == 3) {
			if (strip)
				stex("aux_tex", gs_texrender_get_texture(f->tr_strip));
			else
				sf("po_mode", 1.0f);
		}
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_process_filter_tech_end(f->context, g_effect, cx, cy, tech);
		gs_blend_state_pop();
		break;
	}
	}
	f->tick_pending = false;
}

/* ------------------------------------------------------------------ */
static void rfx_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct rfx *f = data;
	obs_source_t *target = f->dbg.on ? obs_filter_get_target(f->context) : NULL;
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy) {
		rfx_render_inner(f);
		return;
	}
	/* test hook: render into a texture so it can be timed and dumped */
	if (!f->dbg_tr)
		f->dbg_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(f->dbg_tr);
	vfx3d_debug_begin(&f->dbg);
	if (gs_texrender_begin(f->dbg_tr, cx, cy)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		rfx_render_inner(f);
		gs_texrender_end(f->dbg_tr);
	}
	gs_texture_t *t = gs_texrender_get_texture(f->dbg_tr);
	vfx3d_debug_end(&f->dbg, f->context, t, cx, cy);
	if (t)
		vfx_draw_texture(t, cx, cy);
}

/* properties                                                         */

static obs_property_t *slider(obs_properties_t *props, const char *key, const char *text, double min, double max,
			      double step, const char *suffix)
{
	obs_property_t *p = obs_properties_add_float_slider(props, key, obs_module_text(text), min, max, step);
	if (suffix)
		obs_property_float_set_suffix(p, suffix);
	return p;
}

static obs_property_t *list(obs_properties_t *props, const char *key, const char *text)
{
	return obs_properties_add_list(props, key, obs_module_text(text), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
}

static void item(obs_property_t *p, const char *text, long long v)
{
	obs_property_list_add_int(p, obs_module_text(text), v);
}

static obs_properties_t *group(obs_properties_t *props, enum rfx_kind k)
{
	obs_properties_t *g = obs_properties_create();
	obs_properties_add_group(props, group_keys[k], obs_module_text(kind_names[k]), OBS_GROUP_NORMAL, g);
	return g;
}

static bool effect_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int k = (int)obs_data_get_int(s, "effect");
	for (int i = 0; i < RFX_COUNT; i++)
		obs_property_set_visible(obs_properties_get(props, group_keys[i]), i == k);
	const int ca = (int)obs_data_get_int(s, "ca_mode");
	const char *manual[] = {"ca_r_dist", "ca_r_ang", "ca_g_dist", "ca_g_ang", "ca_b_dist", "ca_b_ang"};
	const char *lens[] = {"ca_lens_r", "ca_lens_g", "ca_lens_b", "ca_cx", "ca_cy", "ca_falloff"};
	for (int i = 0; i < 6; i++) {
		obs_property_set_visible(obs_properties_get(props, manual[i]), ca == 0);
		obs_property_set_visible(obs_properties_get(props, lens[i]), ca == 1);
	}
	const int sm = (int)obs_data_get_int(s, "skip_mode");
	obs_property_set_visible(obs_properties_get(props, "skip_frames"), sm == 0);
	obs_property_set_visible(obs_properties_get(props, "skip_fps"), sm == 1);
	const int po = (int)obs_data_get_int(s, "po_mode");
	obs_property_set_visible(obs_properties_get(props, "po_c1"), po == 2);
	obs_property_set_visible(obs_properties_get(props, "po_c2"), po == 2);
	obs_property_set_visible(obs_properties_get(props, "po_source"), po == 3);
	const int dp = (int)obs_data_get_int(s, "di_palette");
	obs_property_set_visible(obs_properties_get(props, "di_levels"), dp == 0);
	obs_property_set_visible(obs_properties_get(props, "di_c1"), dp == 1);
	obs_property_set_visible(obs_properties_get(props, "di_c2"), dp == 1);
	obs_property_set_visible(obs_properties_get(props, "di_strength"), dp != 0);
	const int cb = (int)obs_data_get_int(s, "cb_mode");
	obs_property_set_visible(obs_properties_get(props, "cb_progress"), cb == 0);
	obs_property_set_visible(obs_properties_get(props, "cb_duration"), cb != 0);
	const int bm = (int)obs_data_get_int(s, "bl_mode");
	obs_property_set_visible(obs_properties_get(props, "bl_wr"), bm == 2);
	obs_property_set_visible(obs_properties_get(props, "bl_wg"), bm == 2);
	obs_property_set_visible(obs_properties_get(props, "bl_wb"), bm == 2);
	obs_property_set_visible(obs_properties_get(props, "mx_color"), !obs_data_get_bool(s, "mx_src"));
	const int dm = (int)obs_data_get_int(s, "dm_mode");
	obs_property_set_visible(obs_properties_get(props, "dm_key"), dm == 0);
	obs_property_set_visible(obs_properties_get(props, "dm_burst"), dm == 1);
	obs_property_set_visible(obs_properties_get(props, "dm_beat"), dm == 1);
	return true;
}

static bool add_source_name(void *param, obs_source_t *src)
{
	obs_property_t *p = param;
	const uint32_t flags = obs_source_get_output_flags(src);
	if (flags & OBS_SOURCE_VIDEO) {
		const char *n = obs_source_get_name(src);
		obs_property_list_add_string(p, n, n);
	}
	return true;
}

static bool trigger_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct rfx *f = data;
	f->trigger = true;
	return false;
}

static void rfx_audio_props(obs_properties_t *g)
{
	slider(g, "ar_amount", "AudioReact.Amount", 0.0, 200.0, 1.0, "%");
}

static obs_properties_t *rfx_props(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = list(props, "effect", "RFX.Effect");
	for (int i = 0; i < RFX_COUNT; i++)
		item(p, kind_names[i], i);
	obs_property_set_modified_callback(p, effect_modified);

	/* chromatic aberration */
	obs_properties_t *g = group(props, RFX_CA);
	p = list(g, "ca_mode", "RFX.CA.Mode");
	item(p, "RFX.CA.Manual", 0);
	item(p, "RFX.CA.Lens", 1);
	obs_property_set_modified_callback(p, effect_modified);
	slider(g, "ca_r_dist", "RFX.CA.RDist", 0.0, 60.0, 0.1, " px");
	slider(g, "ca_r_ang", "RFX.CA.RAng", -180.0, 180.0, 1.0, "\xC2\xB0");
	slider(g, "ca_g_dist", "RFX.CA.GDist", 0.0, 60.0, 0.1, " px");
	slider(g, "ca_g_ang", "RFX.CA.GAng", -180.0, 180.0, 1.0, "\xC2\xB0");
	slider(g, "ca_b_dist", "RFX.CA.BDist", 0.0, 60.0, 0.1, " px");
	slider(g, "ca_b_ang", "RFX.CA.BAng", -180.0, 180.0, 1.0, "\xC2\xB0");
	slider(g, "ca_lens_r", "RFX.CA.LensR", -60.0, 60.0, 0.1, " px");
	slider(g, "ca_lens_g", "RFX.CA.LensG", -60.0, 60.0, 0.1, " px");
	slider(g, "ca_lens_b", "RFX.CA.LensB", -60.0, 60.0, 0.1, " px");
	slider(g, "ca_cx", "RFX.CA.CX", 0.0, 100.0, 0.5, "%");
	slider(g, "ca_cy", "RFX.CA.CY", 0.0, 100.0, 0.5, "%");
	slider(g, "ca_falloff", "RFX.CA.Falloff", 0.25, 4.0, 0.05, NULL);
	obs_properties_add_bool(g, "ca_spectral", obs_module_text("RFX.CA.Spectral"));

	/* frame skip */
	g = group(props, RFX_SKIP);
	p = list(g, "skip_mode", "RFX.Skip.Mode");
	item(p, "RFX.Skip.Frames", 0);
	item(p, "RFX.Skip.FPS", 1);
	obs_property_set_modified_callback(p, effect_modified);
	obs_properties_add_int_slider(g, "skip_frames", obs_module_text("RFX.Skip.Count"), 0, 60, 1);
	slider(g, "skip_fps", "RFX.Skip.Rate", 1.0, 60.0, 0.5, " fps");
	slider(g, "skip_jitter", "RFX.Skip.Jitter", 0.0, 100.0, 1.0, "%");

	/* interlace */
	g = group(props, RFX_INTERLACE);
	slider(g, "il_thick", "RFX.IL.Thick", 1.0, 32.0, 1.0, " px");
	slider(g, "il_bright", "RFX.IL.Bright", 0.0, 100.0, 1.0, "%");
	slider(g, "il_alpha", "RFX.IL.Alpha", 0.0, 100.0, 1.0, "%");
	obs_properties_add_bool(g, "il_comb", obs_module_text("RFX.IL.Comb"));
	obs_properties_add_bool(g, "il_alt", obs_module_text("RFX.IL.Alt"));

	/* posterize */
	g = group(props, RFX_POSTERIZE);
	slider(g, "po_levels", "RFX.PO.Levels", 2.0, 32.0, 1.0, NULL);
	p = list(g, "po_mode", "RFX.PO.Mode");
	item(p, "RFX.PO.Mode.RGB", 0);
	item(p, "RFX.PO.Mode.Luma", 1);
	item(p, "RFX.PO.Mode.Gradient", 2);
	item(p, "RFX.PO.Mode.Source", 3);
	obs_property_set_modified_callback(p, effect_modified);
	obs_properties_add_color_alpha(g, "po_c1", obs_module_text("RFX.PO.C1"));
	obs_properties_add_color_alpha(g, "po_c2", obs_module_text("RFX.PO.C2"));
	p = obs_properties_add_list(g, "po_source", obs_module_text("RFX.PO.Source"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, "", "");
	obs_enum_sources(add_source_name, p);
	obs_enum_scenes(add_source_name, p);
	slider(g, "po_dither", "RFX.PO.Dither", 0.0, 100.0, 1.0, "%");
	slider(g, "po_smooth", "RFX.PO.Smooth", 0.0, 100.0, 1.0, "%");

	/* dither */
	g = group(props, RFX_DITHER);
	p = list(g, "di_palette", "RFX.DI.Palette");
	const char *pal_names[] = {"RFX.DI.Pal.RGB",   "RFX.DI.Pal.Custom", "RFX.DI.Pal.Mac", "RFX.DI.Pal.CGA",
				   "RFX.DI.Pal.GB",    "RFX.DI.Pal.Amber",  "RFX.DI.Pal.Green", "RFX.DI.Pal.EGA",
				   "RFX.DI.Pal.Win31", "RFX.DI.Pal.C64",    "RFX.DI.Pal.ZX",   "RFX.DI.Pal.PICO8"};
	for (int i = 0; i < (int)NUM_PALETTES; i++)
		item(p, pal_names[i], i);
	obs_property_set_modified_callback(p, effect_modified);
	slider(g, "di_levels", "RFX.DI.Levels", 2.0, 16.0, 1.0, NULL);
	obs_properties_add_color(g, "di_c1", obs_module_text("RFX.DI.C1"));
	obs_properties_add_color(g, "di_c2", obs_module_text("RFX.DI.C2"));
	p = list(g, "di_pattern", "RFX.DI.Pattern");
	item(p, "RFX.DI.Bayer2", 0);
	item(p, "RFX.DI.Bayer4", 1);
	item(p, "RFX.DI.Bayer8", 2);
	item(p, "RFX.DI.Halftone", 3);
	item(p, "RFX.DI.Blue", 4);
	item(p, "RFX.DI.White", 5);
	slider(g, "di_size", "RFX.DI.Size", 1.0, 16.0, 1.0, " px");
	slider(g, "di_strength", "RFX.DI.Strength", 0.0, 200.0, 1.0, "%");
	slider(g, "di_contrast", "RFX.DI.Contrast", 0.0, 300.0, 1.0, "%");
	slider(g, "di_gamma", "RFX.DI.Gamma", 0.2, 3.0, 0.05, NULL);
	obs_properties_add_bool(g, "di_mono", obs_module_text("RFX.DI.Mono"));
	obs_properties_add_bool(g, "di_snap", obs_module_text("RFX.DI.Snap"));

	/* crt */
	g = group(props, RFX_CRT);
	p = list(g, "crt_mask", "RFX.CRT.Mask");
	const char *masks[] = {"RFX.CRT.M.None",    "RFX.CRT.M.ApRGB",   "RFX.CRT.M.ApBGR",  "RFX.CRT.M.ApMG",
			       "RFX.CRT.M.ApRGBX",  "RFX.CRT.M.SlotRGB", "RFX.CRT.M.SlotMG", "RFX.CRT.M.Shadow",
			       "RFX.CRT.M.DotGrid", "RFX.CRT.M.Lottes",  "RFX.CRT.M.LCD",    "RFX.CRT.M.Mono"};
	for (int i = 0; i < 12; i++)
		item(p, masks[i], i);
	slider(g, "crt_mask_str", "RFX.CRT.MaskStr", 0.0, 100.0, 1.0, "%");
	slider(g, "crt_mask_size", "RFX.CRT.MaskSize", 1.0, 8.0, 1.0, " px");
	slider(g, "crt_boost", "RFX.CRT.Boost", 0.0, 150.0, 1.0, "%");
	slider(g, "crt_lines", "RFX.CRT.Lines", 0.0, 1080.0, 1.0, NULL);
	slider(g, "crt_scan", "RFX.CRT.Scan", 0.0, 100.0, 1.0, "%");
	slider(g, "crt_bloom", "RFX.CRT.Bloom", 0.0, 200.0, 1.0, "%");
	slider(g, "crt_bloom_thr", "RFX.CRT.BloomThr", 0.0, 100.0, 1.0, "%");
	obs_properties_add_int_slider(g, "crt_bloom_size", obs_module_text("RFX.CRT.BloomSize"), 1, 6, 1);
	slider(g, "crt_curve", "RFX.CRT.Curve", 0.0, 100.0, 1.0, "%");
	slider(g, "crt_corner", "RFX.CRT.Corner", 0.0, 100.0, 1.0, "%");
	slider(g, "crt_vig", "RFX.CRT.Vig", 0.0, 100.0, 1.0, "%");
	slider(g, "crt_black", "RFX.CRT.Black", 0.0, 50.0, 0.5, "%");
	slider(g, "crt_white", "RFX.CRT.White", 50.0, 100.0, 0.5, "%");
	obs_properties_add_bool(g, "crt_border", obs_module_text("RFX.CRT.Border"));

	/* ntsc */
	g = group(props, RFX_NTSC);
	slider(g, "nt_res", "RFX.NT.Res", 160.0, 1280.0, 1.0, " px");
	slider(g, "nt_tune", "RFX.NT.Tune", -100.0, 100.0, 1.0, "%");
	slider(g, "nt_noise", "RFX.NT.Noise", 0.0, 100.0, 1.0, "%");
	slider(g, "nt_bleed", "RFX.NT.Bleed", 1.0, 16.0, 1.0, NULL);
	slider(g, "nt_cdelay", "RFX.NT.CDelay", -8.0, 8.0, 0.5, NULL);
	slider(g, "nt_ring", "RFX.NT.Ring", 0.0, 200.0, 1.0, "%");
	slider(g, "nt_ring_dist", "RFX.NT.RingDist", 1.0, 8.0, 0.5, NULL);
	slider(g, "nt_ghost", "RFX.NT.Ghost", 0.0, 100.0, 1.0, "%");
	slider(g, "nt_ghost_dist", "RFX.NT.GhostDist", 2.0, 64.0, 1.0, NULL);
	slider(g, "nt_sat", "RFX.NT.Sat", 0.0, 200.0, 1.0, "%");
	slider(g, "nt_bright", "RFX.NT.Bright", 0.0, 200.0, 1.0, "%");
	slider(g, "nt_tint", "RFX.NT.Tint", -180.0, 180.0, 1.0, "\xC2\xB0");
	obs_properties_add_bool(g, "nt_crawl", obs_module_text("RFX.NT.Crawl"));

	/* cathode boot */
	g = group(props, RFX_BOOT);
	p = list(g, "cb_mode", "RFX.CB.Mode");
	item(p, "RFX.CB.Manual", 0);
	item(p, "RFX.CB.OnShow", 1);
	item(p, "RFX.CB.Toggle", 2);
	obs_property_set_modified_callback(p, effect_modified);
	slider(g, "cb_progress", "RFX.CB.Progress", 0.0, 100.0, 0.1, "%");
	slider(g, "cb_duration", "RFX.CB.Duration", 0.1, 5.0, 0.05, " s");
	slider(g, "cb_vend", "RFX.CB.VEnd", 0.0, 100.0, 1.0, "%");
	slider(g, "cb_hend", "RFX.CB.HEnd", 0.0, 100.0, 1.0, "%");
	slider(g, "cb_th", "RFX.CB.TH", 1.0, 40.0, 0.5, " px");
	slider(g, "cb_tv", "RFX.CB.TV", 1.0, 40.0, 0.5, " px");
	slider(g, "cb_glow", "RFX.CB.Glow", 0.0, 100.0, 0.5, " px");
	obs_properties_add_color_alpha(g, "cb_glow_col", obs_module_text("RFX.CB.GlowCol"));
	obs_properties_add_color_alpha(g, "cb_bg", obs_module_text("RFX.CB.Bg"));

	/* matrix */
	g = group(props, RFX_MATRIX);
	p = list(g, "mx_set", "RFX.MX.Set");
	item(p, "RFX.MX.Set.Matrix", 0);
	item(p, "RFX.MX.Set.Digits", 1);
	item(p, "RFX.MX.Set.Binary", 2);
	item(p, "RFX.MX.Set.Hex", 3);
	item(p, "RFX.MX.Set.Letters", 4);
	item(p, "RFX.MX.Set.Alnum", 5);
	item(p, "RFX.MX.Set.Kana", 6);
	slider(g, "mx_size", "RFX.MX.Size", 6.0, 96.0, 1.0, " px");
	slider(g, "mx_speed", "RFX.MX.Speed", 0.0, 60.0, 0.5, NULL);
	slider(g, "mx_trail", "RFX.MX.Trail", 2.0, 60.0, 1.0, NULL);
	slider(g, "mx_density", "RFX.MX.Density", 0.0, 100.0, 1.0, "%");
	slider(g, "mx_min", "RFX.MX.Min", 0.0, 100.0, 1.0, "%");
	slider(g, "mx_head", "RFX.MX.Head", 0.0, 300.0, 1.0, "%");
	slider(g, "mx_flicker", "RFX.MX.Flicker", 0.0, 30.0, 0.5, "/s");
	slider(g, "mx_glow", "RFX.MX.Glow", 0.0, 200.0, 1.0, "%");
	slider(g, "mx_black", "RFX.MX.Black", 0.0, 100.0, 1.0, "%");
	slider(g, "mx_white", "RFX.MX.White", 0.0, 100.0, 1.0, "%");
	p = obs_properties_add_bool(g, "mx_src", obs_module_text("RFX.MX.Src"));
	obs_property_set_modified_callback(p, effect_modified);
	obs_properties_add_color(g, "mx_color", obs_module_text("RFX.MX.Color"));
	obs_properties_add_color_alpha(g, "mx_bg", obs_module_text("RFX.MX.Bg"));
	obs_properties_add_bool(g, "mx_mirror", obs_module_text("RFX.MX.Mirror"));

	/* retro codec */
	g = group(props, RFX_CODEC);
	slider(g, "rc_scale", "RFX.RC.Scale", 1.0, 16.0, 0.5, "x");
	slider(g, "rc_levels", "RFX.RC.Levels", 2.0, 32.0, 1.0, NULL);
	slider(g, "rc_quality", "RFX.RC.Quality", 0.0, 100.0, 1.0, "%");
	slider(g, "rc_skip", "RFX.RC.Skip", 0.0, 100.0, 1.0, "%");
	obs_properties_add_int_slider(g, "rc_key", obs_module_text("RFX.RC.Key"), 0, 300, 1);
	slider(g, "rc_dither", "RFX.RC.Dither", 0.0, 100.0, 1.0, "%");

	/* vhs */
	g = group(props, RFX_VHS);
	slider(g, "vh_jmin", "RFX.VH.JMin", 0.0, 40.0, 0.5, " px");
	slider(g, "vh_jmax", "RFX.VH.JMax", 0.0, 40.0, 0.5, " px");
	slider(g, "vh_jdmin", "RFX.VH.JDMin", 0.0, 3.0, 0.05, " s");
	slider(g, "vh_jdmax", "RFX.VH.JDMax", 0.0, 3.0, 0.05, " s");
	slider(g, "vh_jimin", "RFX.VH.JIMin", 0.0, 30.0, 0.1, " s");
	slider(g, "vh_jimax", "RFX.VH.JIMax", 0.0, 30.0, 0.1, " s");
	slider(g, "vh_wprob", "RFX.VH.WProb", 0.0, 100.0, 1.0, "%");
	slider(g, "vh_wsize", "RFX.VH.WSize", 1.0, 60.0, 1.0, "%");
	slider(g, "vh_wdur", "RFX.VH.WDur", 0.05, 3.0, 0.05, " s");
	slider(g, "vh_pop", "RFX.VH.Pop", 0.0, 100.0, 1.0, "%");
	slider(g, "vh_hs1", "RFX.VH.HS1", 0.0, 60.0, 1.0, " px");
	slider(g, "vh_hs1a", "RFX.VH.HS1A", 0.0, 100.0, 1.0, "%");
	slider(g, "vh_hs2", "RFX.VH.HS2", 0.0, 30.0, 1.0, " px");
	slider(g, "vh_hs2off", "RFX.VH.HS2Off", 0.0, 120.0, 1.0, " px");
	slider(g, "vh_hs2a", "RFX.VH.HS2A", 0.0, 100.0, 1.0, "%");
	slider(g, "vh_bleed", "RFX.VH.Bleed", 0.0, 24.0, 0.5, " px");
	slider(g, "vh_cshift", "RFX.VH.CShift", -12.0, 12.0, 0.5, " px");
	slider(g, "vh_soft", "RFX.VH.Soft", 0.0, 100.0, 1.0, "%");
	slider(g, "vh_noise", "RFX.VH.Noise", 0.0, 100.0, 1.0, "%");
	slider(g, "vh_sat", "RFX.VH.Sat", 0.0, 200.0, 1.0, "%");
	slider(g, "vh_track", "RFX.VH.Track", 0.0, 10.0, 0.1, " px");

	/* bloom */
	g = group(props, RFX_BLOOM);
	slider(g, "bl_intensity", "RFX.BL.Intensity", 0.0, 400.0, 1.0, "%");
	slider(g, "bl_thr", "RFX.BL.Thr", 0.0, 100.0, 1.0, "%");
	slider(g, "bl_knee", "RFX.BL.Knee", 0.0, 100.0, 1.0, "%");
	obs_properties_add_int_slider(g, "bl_size", obs_module_text("RFX.BL.Size"), 1, 6, 1);
	p = list(g, "bl_mode", "RFX.BL.Mode");
	item(p, "RFX.BL.Mode.Luma", 0);
	item(p, "RFX.BL.Mode.Channels", 1);
	item(p, "RFX.BL.Mode.Custom", 2);
	obs_property_set_modified_callback(p, effect_modified);
	slider(g, "bl_wr", "RFX.BL.WR", 0.0, 100.0, 1.0, "%");
	slider(g, "bl_wg", "RFX.BL.WG", 0.0, 100.0, 1.0, "%");
	slider(g, "bl_wb", "RFX.BL.WB", 0.0, 100.0, 1.0, "%");
	obs_properties_add_color(g, "bl_tint", obs_module_text("RFX.BL.Tint"));

	/* scanlines */
	g = group(props, RFX_SCAN);
	p = list(g, "sc_profile", "RFX.SC.Profile");
	item(p, "RFX.SC.Sine", 0);
	item(p, "RFX.SC.Square", 1);
	item(p, "RFX.SC.Saw", 2);
	item(p, "RFX.SC.Smooth", 3);
	item(p, "RFX.SC.Triangle", 4);
	slider(g, "sc_period", "RFX.SC.Period", 1.0, 200.0, 0.5, " px");
	slider(g, "sc_speed", "RFX.SC.Speed", -500.0, 500.0, 1.0, " px/s");
	slider(g, "sc_int", "RFX.SC.Int", 0.0, 100.0, 1.0, "%");
	slider(g, "sc_angle", "RFX.SC.Angle", -90.0, 90.0, 1.0, "\xC2\xB0");
	slider(g, "sc_keep", "RFX.SC.Keep", 0.0, 100.0, 1.0, "%");

	/* digital glitch */
	g = group(props, RFX_DGLITCH);
	slider(g, "dg_amount", "RFX.DG.Amount", 0.0, 100.0, 1.0, "%");
	slider(g, "dg_disp", "RFX.DG.Disp", 0.0, 400.0, 1.0, " px");
	slider(g, "dg_bw_min", "RFX.DG.BWMin", 4.0, 1000.0, 1.0, " px");
	slider(g, "dg_bw_max", "RFX.DG.BWMax", 4.0, 2000.0, 1.0, " px");
	slider(g, "dg_bh_min", "RFX.DG.BHMin", 1.0, 400.0, 1.0, " px");
	slider(g, "dg_bh_max", "RFX.DG.BHMax", 1.0, 600.0, 1.0, " px");
	slider(g, "dg_int_min", "RFX.DG.IntMin", 0.02, 2.0, 0.01, " s");
	slider(g, "dg_int_max", "RFX.DG.IntMax", 0.02, 4.0, 0.01, " s");
	slider(g, "dg_drift", "RFX.DG.Drift", 0.0, 100.0, 0.5, " px");
	slider(g, "dg_dh_min", "RFX.DG.DHMin", 1.0, 400.0, 1.0, " px");
	slider(g, "dg_dh_max", "RFX.DG.DHMax", 1.0, 600.0, 1.0, " px");
	slider(g, "dg_corrupt", "RFX.DG.Corrupt", 0.0, 100.0, 1.0, "%");
	obs_properties_add_bool(g, "dg_rgb", obs_module_text("RFX.DG.RGB"));

	/* analog glitch */
	g = group(props, RFX_AGLITCH);
	slider(g, "ag_disp", "RFX.AG.Disp", 0.0, 300.0, 1.0, " px");
	slider(g, "ag_w1_speed", "RFX.AG.W1Speed", 0.0, 20.0, 0.1, NULL);
	slider(g, "ag_w1_scale", "RFX.AG.W1Scale", 0.5, 60.0, 0.5, NULL);
	slider(g, "ag_w1_thr", "RFX.AG.W1Thr", 0.0, 100.0, 1.0, "%");
	slider(g, "ag_w2_speed", "RFX.AG.W2Speed", 0.0, 20.0, 0.1, NULL);
	slider(g, "ag_w2_scale", "RFX.AG.W2Scale", 0.5, 60.0, 0.5, NULL);
	slider(g, "ag_w2_thr", "RFX.AG.W2Thr", 0.0, 100.0, 1.0, "%");
	slider(g, "ag_w2_inf", "RFX.AG.W2Inf", 0.0, 100.0, 1.0, "%");
	slider(g, "ag_int", "RFX.AG.Int", 0.0, 100.0, 1.0, "%");
	slider(g, "ag_line", "RFX.AG.Line", 0.0, 100.0, 1.0, "%");
	slider(g, "ag_ialpha", "RFX.AG.IAlpha", 0.0, 100.0, 1.0, "%");
	slider(g, "ag_drift", "RFX.AG.Drift", 0.0, 60.0, 0.5, " px");
	slider(g, "ag_desat", "RFX.AG.Desat", 0.0, 100.0, 1.0, "%");

	/* pixelate */
	g = group(props, RFX_PIXELATE);
	slider(g, "px_size", "RFX.PX.Size", 1.0, 256.0, 1.0, " px");
	slider(g, "px_gap", "RFX.PX.Gap", 0.0, 80.0, 1.0, "%");
	p = list(g, "px_shape", "RFX.PX.Shape");
	item(p, "RFX.PX.Square", 0);
	item(p, "RFX.PX.Round", 1);
	item(p, "RFX.PX.Diamond", 2);
	obs_properties_add_bool(g, "px_avg", obs_module_text("RFX.PX.Avg"));

	/* datamosh */
	g = group(props, RFX_DATAMOSH);
	p = list(g, "dm_mode", "RFX.DM.Mode");
	item(p, "RFX.DM.Continuous", 0);
	item(p, "RFX.DM.Burst", 1);
	obs_property_set_modified_callback(p, effect_modified);
	slider(g, "dm_key", "RFX.DM.Key", 0.0, 30.0, 0.1, " s");
	slider(g, "dm_burst", "RFX.DM.BurstLen", 0.1, 10.0, 0.1, " s");
	obs_properties_add_bool(g, "dm_beat", obs_module_text("RFX.DM.Beat"));
	p = list(g, "dm_block", "RFX.DM.Block");
	obs_property_list_add_int(p, "8 px", 8);
	obs_property_list_add_int(p, "16 px", 16);
	obs_property_list_add_int(p, "32 px", 32);
	slider(g, "dm_range", "RFX.DM.Range", 4.0, 64.0, 1.0, " px");
	slider(g, "dm_amp", "RFX.DM.Amp", 0.0, 400.0, 1.0, "%");
	slider(g, "dm_resid", "RFX.DM.Resid", 0.0, 100.0, 1.0, "%");
	slider(g, "dm_intra", "RFX.DM.Intra", 0.0, 100.0, 1.0, "%");
	slider(g, "dm_leak", "RFX.DM.Leak", 0.0, 100.0, 1.0, "%");
	obs_properties_add_bool(g, "dm_repeat", obs_module_text("RFX.DM.Repeat"));
	obs_properties_add_bool(g, "dm_smooth", obs_module_text("RFX.DM.Smooth"));

	obs_properties_add_button2(props, "trigger", obs_module_text("RFX.Trigger"), trigger_clicked, data);
	vfx_audio_add_properties(props, rfx_audio_props);
	return props;
}

static void rfx_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "effect", RFX_CRT);

	obs_data_set_default_int(s, "ca_mode", 1);
	obs_data_set_default_double(s, "ca_r_dist", 4.0);
	obs_data_set_default_double(s, "ca_r_ang", 0.0);
	obs_data_set_default_double(s, "ca_g_dist", 0.0);
	obs_data_set_default_double(s, "ca_g_ang", 0.0);
	obs_data_set_default_double(s, "ca_b_dist", 4.0);
	obs_data_set_default_double(s, "ca_b_ang", 180.0);
	obs_data_set_default_double(s, "ca_lens_r", 6.0);
	obs_data_set_default_double(s, "ca_lens_g", 0.0);
	obs_data_set_default_double(s, "ca_lens_b", -6.0);
	obs_data_set_default_double(s, "ca_cx", 50.0);
	obs_data_set_default_double(s, "ca_cy", 50.0);
	obs_data_set_default_double(s, "ca_falloff", 1.5);
	obs_data_set_default_bool(s, "ca_spectral", true);

	obs_data_set_default_int(s, "skip_mode", 0);
	obs_data_set_default_int(s, "skip_frames", 3);
	obs_data_set_default_double(s, "skip_fps", 12.0);
	obs_data_set_default_double(s, "skip_jitter", 0.0);

	obs_data_set_default_double(s, "il_thick", 2.0);
	obs_data_set_default_double(s, "il_bright", 30.0);
	obs_data_set_default_double(s, "il_alpha", 0.0);
	obs_data_set_default_bool(s, "il_comb", true);
	obs_data_set_default_bool(s, "il_alt", true);

	obs_data_set_default_double(s, "po_levels", 5.0);
	obs_data_set_default_int(s, "po_mode", 0);
	obs_data_set_default_int(s, "po_c1", 0xFF3A1A10);
	obs_data_set_default_int(s, "po_c2", 0xFF9CF0FF);
	obs_data_set_default_double(s, "po_dither", 0.0);
	obs_data_set_default_double(s, "po_smooth", 0.0);

	obs_data_set_default_int(s, "di_palette", 0);
	obs_data_set_default_double(s, "di_levels", 2.0);
	obs_data_set_default_int(s, "di_c1", 0xFF201010);
	obs_data_set_default_int(s, "di_c2", 0xFFD0F0F0);
	obs_data_set_default_int(s, "di_pattern", 2);
	obs_data_set_default_double(s, "di_size", 2.0);
	obs_data_set_default_double(s, "di_strength", 100.0);
	obs_data_set_default_double(s, "di_contrast", 100.0);
	obs_data_set_default_double(s, "di_gamma", 1.0);
	obs_data_set_default_bool(s, "di_mono", false);
	obs_data_set_default_bool(s, "di_snap", true);

	obs_data_set_default_int(s, "crt_mask", 1);
	obs_data_set_default_double(s, "crt_mask_str", 45.0);
	obs_data_set_default_double(s, "crt_mask_size", 1.0);
	obs_data_set_default_double(s, "crt_boost", 35.0);
	obs_data_set_default_double(s, "crt_lines", 360.0);
	obs_data_set_default_double(s, "crt_scan", 70.0);
	obs_data_set_default_double(s, "crt_bloom", 35.0);
	obs_data_set_default_double(s, "crt_bloom_thr", 55.0);
	obs_data_set_default_int(s, "crt_bloom_size", 4);
	obs_data_set_default_double(s, "crt_curve", 25.0);
	obs_data_set_default_double(s, "crt_corner", 20.0);
	obs_data_set_default_double(s, "crt_vig", 45.0);
	obs_data_set_default_double(s, "crt_black", 0.0);
	obs_data_set_default_double(s, "crt_white", 100.0);
	obs_data_set_default_bool(s, "crt_border", true);

	obs_data_set_default_double(s, "nt_res", 640.0);
	obs_data_set_default_double(s, "nt_tune", 0.0);
	obs_data_set_default_double(s, "nt_noise", 10.0);
	obs_data_set_default_double(s, "nt_bleed", 6.0);
	obs_data_set_default_double(s, "nt_cdelay", 1.5);
	obs_data_set_default_double(s, "nt_ring", 40.0);
	obs_data_set_default_double(s, "nt_ring_dist", 2.0);
	obs_data_set_default_double(s, "nt_ghost", 0.0);
	obs_data_set_default_double(s, "nt_ghost_dist", 12.0);
	obs_data_set_default_double(s, "nt_sat", 100.0);
	obs_data_set_default_double(s, "nt_bright", 100.0);
	obs_data_set_default_double(s, "nt_tint", 0.0);
	obs_data_set_default_bool(s, "nt_crawl", true);

	obs_data_set_default_int(s, "cb_mode", 0);
	obs_data_set_default_double(s, "cb_progress", 0.0);
	obs_data_set_default_double(s, "cb_duration", 0.8);
	obs_data_set_default_double(s, "cb_vend", 45.0);
	obs_data_set_default_double(s, "cb_hend", 80.0);
	obs_data_set_default_double(s, "cb_th", 3.0);
	obs_data_set_default_double(s, "cb_tv", 3.0);
	obs_data_set_default_double(s, "cb_glow", 12.0);
	obs_data_set_default_int(s, "cb_glow_col", 0xFFFFF4E8);
	obs_data_set_default_int(s, "cb_bg", 0xFF000000);

	obs_data_set_default_int(s, "mx_set", 0);
	obs_data_set_default_double(s, "mx_size", 18.0);
	obs_data_set_default_double(s, "mx_speed", 14.0);
	obs_data_set_default_double(s, "mx_trail", 18.0);
	obs_data_set_default_double(s, "mx_density", 85.0);
	obs_data_set_default_double(s, "mx_min", 12.0);
	obs_data_set_default_double(s, "mx_head", 160.0);
	obs_data_set_default_double(s, "mx_flicker", 4.0);
	obs_data_set_default_double(s, "mx_glow", 60.0);
	obs_data_set_default_double(s, "mx_black", 5.0);
	obs_data_set_default_double(s, "mx_white", 85.0);
	obs_data_set_default_bool(s, "mx_src", false);
	obs_data_set_default_int(s, "mx_color", 0xFF46FF5A);
	obs_data_set_default_int(s, "mx_bg", 0xFF000000);
	obs_data_set_default_bool(s, "mx_mirror", true);

	obs_data_set_default_double(s, "rc_scale", 3.0);
	obs_data_set_default_double(s, "rc_levels", 32.0);
	obs_data_set_default_double(s, "rc_quality", 40.0);
	obs_data_set_default_double(s, "rc_skip", 30.0);
	obs_data_set_default_int(s, "rc_key", 60);
	obs_data_set_default_double(s, "rc_dither", 30.0);

	obs_data_set_default_double(s, "vh_jmin", 1.0);
	obs_data_set_default_double(s, "vh_jmax", 4.0);
	obs_data_set_default_double(s, "vh_jdmin", 0.1);
	obs_data_set_default_double(s, "vh_jdmax", 0.4);
	obs_data_set_default_double(s, "vh_jimin", 2.0);
	obs_data_set_default_double(s, "vh_jimax", 8.0);
	obs_data_set_default_double(s, "vh_wprob", 10.0);
	obs_data_set_default_double(s, "vh_wsize", 12.0);
	obs_data_set_default_double(s, "vh_wdur", 0.5);
	obs_data_set_default_double(s, "vh_pop", 25.0);
	obs_data_set_default_double(s, "vh_hs1", 12.0);
	obs_data_set_default_double(s, "vh_hs1a", 70.0);
	obs_data_set_default_double(s, "vh_hs2", 4.0);
	obs_data_set_default_double(s, "vh_hs2off", 20.0);
	obs_data_set_default_double(s, "vh_hs2a", 40.0);
	obs_data_set_default_double(s, "vh_bleed", 6.0);
	obs_data_set_default_double(s, "vh_cshift", 2.0);
	obs_data_set_default_double(s, "vh_soft", 50.0);
	obs_data_set_default_double(s, "vh_noise", 30.0);
	obs_data_set_default_double(s, "vh_sat", 85.0);
	obs_data_set_default_double(s, "vh_track", 1.0);

	obs_data_set_default_double(s, "bl_intensity", 120.0);
	obs_data_set_default_double(s, "bl_thr", 60.0);
	obs_data_set_default_double(s, "bl_knee", 50.0);
	obs_data_set_default_int(s, "bl_size", 5);
	obs_data_set_default_int(s, "bl_mode", 0);
	obs_data_set_default_double(s, "bl_wr", 30.0);
	obs_data_set_default_double(s, "bl_wg", 59.0);
	obs_data_set_default_double(s, "bl_wb", 11.0);
	obs_data_set_default_int(s, "bl_tint", 0xFFFFFFFF);

	obs_data_set_default_int(s, "sc_profile", 0);
	obs_data_set_default_double(s, "sc_period", 4.0);
	obs_data_set_default_double(s, "sc_speed", 0.0);
	obs_data_set_default_double(s, "sc_int", 40.0);
	obs_data_set_default_double(s, "sc_angle", 0.0);
	obs_data_set_default_double(s, "sc_keep", 40.0);

	obs_data_set_default_double(s, "dg_amount", 35.0);
	obs_data_set_default_double(s, "dg_disp", 60.0);
	obs_data_set_default_double(s, "dg_bw_min", 40.0);
	obs_data_set_default_double(s, "dg_bw_max", 400.0);
	obs_data_set_default_double(s, "dg_bh_min", 8.0);
	obs_data_set_default_double(s, "dg_bh_max", 80.0);
	obs_data_set_default_double(s, "dg_int_min", 0.08);
	obs_data_set_default_double(s, "dg_int_max", 0.4);
	obs_data_set_default_double(s, "dg_drift", 10.0);
	obs_data_set_default_double(s, "dg_dh_min", 10.0);
	obs_data_set_default_double(s, "dg_dh_max", 120.0);
	obs_data_set_default_double(s, "dg_corrupt", 25.0);
	obs_data_set_default_bool(s, "dg_rgb", true);

	obs_data_set_default_double(s, "ag_disp", 40.0);
	obs_data_set_default_double(s, "ag_w1_speed", 1.2);
	obs_data_set_default_double(s, "ag_w1_scale", 6.0);
	obs_data_set_default_double(s, "ag_w1_thr", 65.0);
	obs_data_set_default_double(s, "ag_w2_speed", 3.0);
	obs_data_set_default_double(s, "ag_w2_scale", 20.0);
	obs_data_set_default_double(s, "ag_w2_thr", 70.0);
	obs_data_set_default_double(s, "ag_w2_inf", 50.0);
	obs_data_set_default_double(s, "ag_int", 40.0);
	obs_data_set_default_double(s, "ag_line", 40.0);
	obs_data_set_default_double(s, "ag_ialpha", 0.0);
	obs_data_set_default_double(s, "ag_drift", 8.0);
	obs_data_set_default_double(s, "ag_desat", 50.0);

	obs_data_set_default_double(s, "px_size", 16.0);
	obs_data_set_default_double(s, "px_gap", 0.0);
	obs_data_set_default_int(s, "px_shape", 0);
	obs_data_set_default_bool(s, "px_avg", true);

	obs_data_set_default_int(s, "dm_mode", 0);
	obs_data_set_default_double(s, "dm_key", 0.0);
	obs_data_set_default_double(s, "dm_burst", 2.0);
	obs_data_set_default_bool(s, "dm_beat", true);
	obs_data_set_default_int(s, "dm_block", 16);
	obs_data_set_default_double(s, "dm_range", 32.0);
	obs_data_set_default_double(s, "dm_amp", 100.0);
	obs_data_set_default_double(s, "dm_resid", 35.0);
	obs_data_set_default_double(s, "dm_intra", 0.0);
	obs_data_set_default_double(s, "dm_leak", 2.0);
	obs_data_set_default_bool(s, "dm_repeat", false);
	obs_data_set_default_bool(s, "dm_smooth", false);

	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_amount", 80.0);
}

struct obs_source_info myobs_retro_fx_filter = {
	.id = "myobs_retro_fx_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = rfx_name,
	.create = rfx_create,
	.destroy = rfx_destroy,
	.update = rfx_update,
	.video_tick = rfx_tick,
	.video_render = rfx_render,
	.get_properties = rfx_props,
	.get_defaults = rfx_defaults,
	.hide = rfx_hide,
};
