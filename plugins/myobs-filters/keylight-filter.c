/*
 * myobs Virtual key light filter
 *
 * Up to 4 virtual lights relight the frame (portrait key/fill/rim, colored club lights,
 * police strobes, a searchlight...). Per light: shape, position, size, stretch, rotation,
 * softness, strength, falloff curve, blend mode, color (solid, 2-4 stop gradient, rainbow,
 * palette cycle, color temperature) with hue shift over time, a move path, an intensity
 * animation (pulse, breathe, candle, fluorescent, broken neon, strobe), speed and phase,
 * and audio react. Global shading: fake 3D from luminance normals, specular, darken the unlit
 * side, ambient tint, protect skin tones, haze and lens flare / light leaks.
 *
 * Compatibility: light 1 keeps the original setting names (pos_x, pos_y, size, softness,
 * strength, color, shadow, show_light) and its defaults (spot, smooth falloff, key light blend)
 * reproduce the original single light exactly, so old scene collections look the same.
 *
 * Test hooks: MYOBS_KEYLIGHT_TIME=<seconds> freezes the animation clock,
 * MYOBS_KEYLIGHT_PROF=1 logs the GPU time of the filter every ~2 s.
 */

#include "myobs-common.h"
#include "keylight-audio.h"
#include <graphics/math-defs.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LIGHTS 4
#define PROF_REPEAT 20 /* MYOBS_KEYLIGHT_PROF: shading passes timed per frame */

#ifndef _WIN32
#define strtok_s strtok_r
#endif

/* global settings (the first two are the original ones) */
#define S_SHADOW "shadow"
#define S_SHOW "show_light"
#define S_PRESET "preset"
#define S_APPLIED "applied_preset"
#define S_BUMP "bump"
#define S_BUMP_DETAIL "bump_detail"
#define S_SPEC "specular"
#define S_SHININESS "shininess"
#define S_AMBIENT_COLOR "ambient_color"
#define S_AMBIENT "ambient"
#define S_PROTECT_SKIN "protect_skin"
#define S_HAZE "haze"
#define S_FLARE "flare"
#define S_FLARE_AMOUNT "flare_amount"

enum light_type { LT_SPOT, LT_SOFTBOX, LT_POINT, LT_STRIP, LT_RING, LT_RIM, LT_BEAM, LT_COUNT };
enum blend_mode { BL_KEY, BL_ADD, BL_SCREEN, BL_SOFT, BL_OVERLAY, BL_MULTIPLY, BL_COUNT };
enum falloff_mode { FO_SMOOTH, FO_LINEAR, FO_INVSQ, FO_GAUSS, FO_HARD, FO_COUNT };
enum color_mode { CM_SOLID, CM_GRADIENT, CM_RAINBOW, CM_PALETTE, CM_KELVIN, CM_COUNT };
enum grad_type { GT_LINEAR, GT_RADIAL, GT_ANGULAR, GT_COUNT };
enum path_mode { PM_NONE, PM_ORBIT, PM_SWAY, PM_FIG8, PM_WANDER, PM_BOUNCE, PM_SWEEP, PM_COUNT };
enum anim_mode { AM_NONE, AM_PULSE, AM_BREATHE, AM_CANDLE, AM_FLUOR, AM_NEON, AM_STROBE, AM_COUNT };
enum audio_target { AT_NONE, AT_BRIGHT, AT_SIZE, AT_COLOR, AT_ALL, AT_COUNT };
enum flare_mode { FL_OFF, FL_LENS, FL_STREAK, FL_LEAK, FL_LENS_LEAK, FL_COUNT };

static const char *type_names[LT_COUNT] = {"Spot", "SoftBox", "Point", "Strip", "Ring", "Rim", "Beam"};
static const char *blend_names[BL_COUNT] = {"Key", "Add", "Screen", "SoftLight", "Overlay", "Multiply"};
static const char *falloff_names[FO_COUNT] = {"Smooth", "Linear", "InvSquare", "Gaussian", "Hard"};
static const char *cmode_names[CM_COUNT] = {"Solid", "Gradient", "Rainbow", "Palette", "Kelvin"};
static const char *gtype_names[GT_COUNT] = {"Linear", "Radial", "Angular"};
static const char *path_names[PM_COUNT] = {"None", "Orbit", "Sway", "Figure8", "Wander", "Bounce", "Sweep"};
static const char *anim_names[AM_COUNT] = {"None",        "Pulse", "Breathe", "Candle",
					   "Fluorescent", "Neon",  "Strobe"};
static const char *audio_names[AT_COUNT] = {"None", "Brightness", "Size", "Color", "All"};
static const char *flare_names[FL_COUNT] = {"Off", "Lens", "Streak", "Leak", "LensLeak"};

/* ------------------------------------------------------------------------------------ */
/* setting names                                                                         */

/* light 1 keeps the original names for these */
static const char *legacy_keys[] = {"pos_x", "pos_y", "size", "softness", "strength", "color"};

/* "l<n>_<name>", or the original name for light 1 */
static const char *lkey(char *buf, size_t size, int i, const char *name)
{
	if (i == 0) {
		for (size_t k = 0; k < OBS_COUNTOF(legacy_keys); k++) {
			if (strcmp(name, legacy_keys[k]) == 0) {
				snprintf(buf, size, "%s", name);
				return buf;
			}
		}
	}
	snprintf(buf, size, "l%d_%s", i + 1, name);
	return buf;
}

#define LK(i, name) lkey(kb, sizeof(kb), (i), (name))

/* ------------------------------------------------------------------------------------ */
/* palettes                                                                              */

struct palette {
	const char *id;
	int count;
	uint32_t rgb[4]; /* 0xRRGGBB */
};

static const struct palette palettes[] = {
	{"Neon", 4, {0xFF00D4, 0x00E5FF, 0x7CFF00, 0xFFE600}},
	{"Sunset", 4, {0xFF5E3A, 0xFF9F1C, 0xFFD166, 0xC4478C}},
	{"Cyberpunk", 3, {0xFF2EA6, 0x8A2BE2, 0x1E90FF, 0}},
	{"Police", 2, {0xFF1020, 0x1030FF, 0, 0}},
	{"Club", 4, {0xFF0080, 0x8000FF, 0x00C8FF, 0x00FF80}},
	{"WarmStudio", 2, {0xFFB46B, 0xFFE2C0, 0, 0}},
	{"Moonlight", 2, {0x7FA8FF, 0xD0E0FF, 0, 0}},
};

static uint32_t rgb_to_abgr(uint32_t rgb)
{
	return 0xFF000000u | ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF);
}

/* ------------------------------------------------------------------------------------ */
/* presets: space separated key=value lists over the defaults ("l1_" keys map to the     */
/* original names for light 1; #RRGGBB is a color)                                       */

struct preset {
	const char *id;
	const char *kv;
};

static const struct preset presets[] = {
	{"Classic", ""},
	{"Portrait",
	 "l1_type=1 pos_x=30 pos_y=30 size=45 l1_stretch=80 softness=80 strength=70 color=#FFE3C4 "
	 "l2_on=true l2_type=1 l2_pos_x=78 l2_pos_y=40 l2_size=55 l2_softness=90 l2_strength=25 l2_color=#C8DCFF "
	 "l3_on=true l3_type=5 l3_pos_x=85 l3_pos_y=5 l3_size=45 l3_strength=90 l3_blend=2 l3_color=#FFF2DD "
	 "shadow=30 bump=45 specular=25"},
	{"RingLight",
	 "l1_type=4 pos_x=50 pos_y=40 size=55 softness=60 strength=55 l1_color_mode=4 l1_kelvin=5600 "
	 "specular=30 bump=20 protect_skin=50"},
	{"NeonClub",
	 "l1_type=0 pos_x=30 pos_y=35 size=40 strength=110 l1_blend=2 color=#FF00C8 l1_path=1 l1_path_size=18 "
	 "l1_path_speed=0.3 l1_audio=1 l1_audio_amount=50 "
	 "l2_on=true l2_pos_x=70 l2_pos_y=35 l2_size=40 l2_strength=110 l2_blend=2 l2_color=#00C8FF l2_path=1 "
	 "l2_path_size=18 l2_path_speed=0.3 l2_phase=180 l2_audio=1 l2_audio_amount=50 "
	 "shadow=45 haze=35 ambient=40 ambient_color=#5030A0 ar_enabled=true"},
	{"Cyberpunk",
	 "l1_type=3 pos_x=8 pos_y=50 size=40 l1_stretch=150 softness=80 strength=120 l1_blend=3 color=#FF2EA6 "
	 "l2_on=true l2_type=3 l2_pos_x=92 l2_pos_y=50 l2_size=40 l2_stretch=150 l2_softness=80 l2_strength=120 "
	 "l2_blend=3 l2_color=#1E90FF "
	 "shadow=50 bump=35 ambient=50 ambient_color=#6020C0 haze=20"},
	{"Sunset",
	 "l1_type=1 pos_x=25 pos_y=25 size=80 l1_stretch=130 softness=90 strength=90 l1_blend=3 l1_color_mode=1 "
	 "l1_stops=3 color=#FF5E3A l1_color2=#FF9F1C l1_color3=#FFD166 l1_grad_angle=60 "
	 "shadow=20 flare=3 flare_amount=40"},
	{"Police",
	 "l1_type=0 pos_x=20 pos_y=30 size=55 strength=130 l1_blend=2 color=#FF1020 l1_anim=6 l1_anim_rate=2.5 "
	 "l1_anim_depth=100 "
	 "l2_on=true l2_pos_x=80 l2_pos_y=30 l2_size=55 l2_strength=130 l2_blend=2 l2_color=#1030FF l2_anim=6 "
	 "l2_anim_rate=2.5 l2_anim_depth=100 l2_phase=180 "
	 "shadow=40 haze=40"},
	{"Candle",
	 "l1_type=2 pos_x=30 pos_y=75 size=70 softness=90 strength=80 l1_color_mode=4 l1_kelvin=1900 l1_anim=3 "
	 "l1_anim_depth=50 l1_anim_rate=1 l1_path=4 l1_path_size=2 l1_path_speed=0.8 "
	 "shadow=55 bump=40 ambient=40 ambient_color=#FF8040 haze=15"},
	{"Rainbow",
	 "l1_type=0 pos_x=50 pos_y=35 size=55 strength=100 l1_blend=2 l1_color_mode=2 l1_color_speed=20 l1_path=3 "
	 "l1_path_size=20 l1_path_speed=0.15 shadow=25 haze=20"},
	{"Searchlight",
	 "l1_type=6 pos_x=50 pos_y=-5 size=45 l1_stretch=90 softness=50 strength=110 l1_blend=2 l1_color_mode=4 "
	 "l1_kelvin=6500 l1_path=6 l1_path_size=40 l1_path_speed=0.15 "
	 "shadow=60 haze=60"},
	{"BrokenNeon",
	 "l1_type=3 pos_x=15 pos_y=45 size=40 l1_stretch=120 softness=70 strength=120 l1_blend=2 color=#00E5FF "
	 "l1_anim=5 l1_anim_depth=90 l1_anim_rate=1 "
	 "l2_on=true l2_type=3 l2_pos_x=85 l2_pos_y=45 l2_size=40 l2_stretch=120 l2_softness=70 l2_strength=110 "
	 "l2_blend=2 l2_color=#FF00D4 l2_anim=4 l2_anim_depth=80 l2_anim_rate=0.7 "
	 "shadow=50 haze=30"},
	{"Moonlight",
	 "l1_type=1 pos_x=80 pos_y=15 size=70 l1_stretch=120 softness=90 strength=60 l1_color_mode=4 l1_kelvin=11000 "
	 "shadow=45 bump=35 ambient=60 ambient_color=#4060C0"},
	{"WarmStudio",
	 "l1_type=1 pos_x=28 pos_y=30 size=55 softness=85 strength=65 l1_color_mode=4 l1_kelvin=3200 "
	 "l2_on=true l2_type=1 l2_pos_x=80 l2_pos_y=45 l2_size=60 l2_softness=90 l2_strength=20 l2_color_mode=4 "
	 "l2_kelvin=4200 shadow=25 bump=30 specular=15 protect_skin=40"},
	{"Disco",
	 "l1_pos_x=25 pos_y=25 size=30 strength=120 l1_blend=2 color=#FF0080 l1_path=4 l1_path_size=30 "
	 "l1_path_speed=0.5 l1_audio=4 "
	 "l2_on=true l2_pos_x=75 l2_pos_y=25 l2_size=30 l2_strength=120 l2_blend=2 l2_color=#00C8FF l2_path=4 "
	 "l2_path_size=30 l2_path_speed=0.5 l2_phase=90 l2_audio=4 "
	 "l3_on=true l3_pos_x=25 l3_pos_y=75 l3_size=30 l3_strength=120 l3_blend=2 l3_color=#00FF80 l3_path=4 "
	 "l3_path_size=30 l3_path_speed=0.5 l3_phase=200 l3_audio=4 "
	 "l4_on=true l4_pos_x=75 l4_pos_y=75 l4_size=30 l4_strength=120 l4_blend=2 l4_color=#8000FF l4_path=4 "
	 "l4_path_size=30 l4_path_speed=0.5 l4_phase=300 l4_audio=4 "
	 "shadow=55 haze=40 flare=2 flare_amount=30 ar_enabled=true"},
};

/* ------------------------------------------------------------------------------------ */

struct light {
	bool on;
	int type, falloff, blend, cmode, stops, gtype, path, anim, audio;
	bool cycle_step;
	float x, y, size, stretch, rot, soft, strength;
	struct vec4 col[4];
	float kelvin, color_speed, hue_speed, gangle, gspin;
	float path_size, path_speed, anim_depth, anim_rate, speed, phase, audio_amt;
};

struct keylight_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_lowtex, *p_low_texel, *p_rim_texel, *p_aspect, *p_nlights;
	gs_eparam_t *p_lgeo, *p_lshp, *p_lmix, *p_lext, *p_lc[4];
	gs_eparam_t *p_shade, *p_ambient, *p_extra, *p_use_normals, *p_show, *p_time;
	gs_texrender_t *full, *low, *scratch;

	struct light lights[MAX_LIGHTS];
	float shadow, bump, bump_detail, spec, shininess, ambient_amt, protect_skin, haze, flare_amt;
	int flare;
	struct vec4 ambient;
	bool show;

	/* animation state */
	double t;
	float audio;
	struct kl_audio ar;
	bool frozen;
	double frozen_t;

	/* per frame uniforms (video thread) */
	struct vec4 u_geo[MAX_LIGHTS], u_shp[MAX_LIGHTS], u_mix[MAX_LIGHTS], u_ext[MAX_LIGHTS];
	struct vec4 u_c[4][MAX_LIGHTS];
	int u_n;
	bool u_normals;

	obs_hotkey_id hk_toggle[MAX_LIGHTS], hk_next;

	/* GPU timing (MYOBS_KEYLIGHT_PROF) */
	bool prof;
	gs_timer_t *timers[4];
	gs_timer_range_t *ranges[4];
	bool timer_used[4];
	int timer_idx;
	double prof_sum;
	int prof_n;
};

static const char *keylight_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("KeyLight");
}

/* ------------------------------------------------------------------------------------ */
/* small math helpers                                                                    */

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static float hash_u(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return (float)(x & 0xFFFFFF) / 16777216.0f;
}

/* smooth value noise in -1..1 */
static float vnoise(double x, uint32_t seed)
{
	const double fl = floor(x);
	const int64_t i = (int64_t)fl;
	const float f = (float)(x - fl);
	const float u = f * f * (3.0f - 2.0f * f);
	const float a = hash_u((uint32_t)i * 747796405u + seed * 2891336453u);
	const float b = hash_u((uint32_t)(i + 1) * 747796405u + seed * 2891336453u);
	return (a + (b - a) * u) * 2.0f - 1.0f;
}

static float tri_wave(double x)
{
	const double f = x - floor(x);
	return (float)(f < 0.5 ? f * 2.0 : 2.0 - f * 2.0);
}

static void rgb_to_hsv(const struct vec4 *c, float *h, float *s, float *v)
{
	const float mx = fmaxf(c->x, fmaxf(c->y, c->z));
	const float mn = fminf(c->x, fminf(c->y, c->z));
	const float d = mx - mn;
	*v = mx;
	*s = mx > 0.0f ? d / mx : 0.0f;
	if (d <= 0.0f) {
		*h = 0.0f;
		return;
	}
	float hh;
	if (mx == c->x)
		hh = (c->y - c->z) / d;
	else if (mx == c->y)
		hh = 2.0f + (c->z - c->x) / d;
	else
		hh = 4.0f + (c->x - c->y) / d;
	hh /= 6.0f;
	*h = hh - floorf(hh);
}

static void hsv_to_rgb(float h, float s, float v, struct vec4 *out)
{
	h = (h - floorf(h)) * 6.0f;
	const int i = (int)h % 6;
	const float f = h - floorf(h);
	const float p = v * (1.0f - s), q = v * (1.0f - s * f), t = v * (1.0f - s * (1.0f - f));
	float r, g, b;
	switch (i) {
	case 0:
		r = v, g = t, b = p;
		break;
	case 1:
		r = q, g = v, b = p;
		break;
	case 2:
		r = p, g = v, b = t;
		break;
	case 3:
		r = p, g = q, b = v;
		break;
	case 4:
		r = t, g = p, b = v;
		break;
	default:
		r = v, g = p, b = q;
		break;
	}
	vec4_set(out, r, g, b, 1.0f);
}

static void hue_shift(struct vec4 *c, float turns)
{
	if (fabsf(turns) < 1e-5f)
		return;
	float h, s, v;
	rgb_to_hsv(c, &h, &s, &v);
	hsv_to_rgb(h + turns, s, v, c);
}

/* black body color (Tanner Helland's fit), normalized so the brightest channel is 1 */
static void kelvin_to_rgb(float k, struct vec4 *out)
{
	const float t = clampf(k, 1000.0f, 40000.0f) / 100.0f;
	float r, g, b;
	if (t <= 66.0f) {
		r = 255.0f;
		g = 99.4708025861f * logf(t) - 161.1195681661f;
	} else {
		r = 329.698727446f * powf(t - 60.0f, -0.1332047592f);
		g = 288.1221695283f * powf(t - 60.0f, -0.0755148492f);
	}
	if (t >= 66.0f)
		b = 255.0f;
	else if (t <= 19.0f)
		b = 0.0f;
	else
		b = 138.5177312231f * logf(t - 10.0f) - 305.0447927307f;
	r = clampf(r, 0.0f, 255.0f) / 255.0f;
	g = clampf(g, 0.0f, 255.0f) / 255.0f;
	b = clampf(b, 0.0f, 255.0f) / 255.0f;
	const float m = fmaxf(r, fmaxf(g, b));
	vec4_set(out, r / m, g / m, b / m, 1.0f);
}

/* ------------------------------------------------------------------------------------ */
/* settings                                                                              */

static void read_light(struct light *L, obs_data_t *s, int i)
{
	char kb[64];
	L->on = obs_data_get_bool(s, LK(i, "on"));
	L->type = (int)obs_data_get_int(s, LK(i, "type"));
	L->x = (float)obs_data_get_double(s, LK(i, "pos_x")) / 100.0f;
	L->y = (float)obs_data_get_double(s, LK(i, "pos_y")) / 100.0f;
	L->size = (float)obs_data_get_double(s, LK(i, "size")) / 100.0f;
	L->stretch = (float)obs_data_get_double(s, LK(i, "stretch")) / 100.0f;
	L->rot = (float)obs_data_get_double(s, LK(i, "rotation")) * RAD(1.0f);
	L->soft = (float)obs_data_get_double(s, LK(i, "softness")) / 100.0f;
	L->strength = (float)obs_data_get_double(s, LK(i, "strength")) / 100.0f;
	L->falloff = (int)obs_data_get_int(s, LK(i, "falloff"));
	L->blend = (int)obs_data_get_int(s, LK(i, "blend"));
	L->cmode = (int)obs_data_get_int(s, LK(i, "color_mode"));
	vec4_from_rgba(&L->col[0], (uint32_t)obs_data_get_int(s, LK(i, "color")));
	vec4_from_rgba(&L->col[1], (uint32_t)obs_data_get_int(s, LK(i, "color2")));
	vec4_from_rgba(&L->col[2], (uint32_t)obs_data_get_int(s, LK(i, "color3")));
	vec4_from_rgba(&L->col[3], (uint32_t)obs_data_get_int(s, LK(i, "color4")));
	L->stops = (int)obs_data_get_int(s, LK(i, "stops"));
	if (L->stops < 2)
		L->stops = 2;
	if (L->stops > 4)
		L->stops = 4;
	L->gtype = (int)obs_data_get_int(s, LK(i, "grad_type"));
	L->gangle = (float)obs_data_get_double(s, LK(i, "grad_angle"));
	L->gspin = (float)obs_data_get_double(s, LK(i, "grad_spin"));
	L->kelvin = (float)obs_data_get_double(s, LK(i, "kelvin"));
	L->color_speed = (float)obs_data_get_double(s, LK(i, "color_speed"));
	L->cycle_step = obs_data_get_bool(s, LK(i, "cycle_step"));
	L->hue_speed = (float)obs_data_get_double(s, LK(i, "hue_speed"));
	L->path = (int)obs_data_get_int(s, LK(i, "path"));
	L->path_size = (float)obs_data_get_double(s, LK(i, "path_size")) / 100.0f;
	L->path_speed = (float)obs_data_get_double(s, LK(i, "path_speed"));
	L->anim = (int)obs_data_get_int(s, LK(i, "anim"));
	L->anim_depth = (float)obs_data_get_double(s, LK(i, "anim_depth")) / 100.0f;
	L->anim_rate = (float)obs_data_get_double(s, LK(i, "anim_rate"));
	L->speed = (float)obs_data_get_double(s, LK(i, "speed")) / 100.0f;
	L->phase = (float)obs_data_get_double(s, LK(i, "phase")) / 360.0f;
	L->audio = (int)obs_data_get_int(s, LK(i, "audio"));
	L->audio_amt = (float)obs_data_get_double(s, LK(i, "audio_amount")) / 100.0f;
}

static void apply_preset(obs_data_t *s, const char *id);

static void keylight_update(void *data, obs_data_t *settings)
{
	struct keylight_filter *f = data;

	/* a preset set from outside the properties (scene collection, websocket) */
	const char *preset = obs_data_get_string(settings, S_PRESET);
	if (*preset && strcmp(preset, obs_data_get_string(settings, S_APPLIED)) != 0) {
		char *id = bstrdup(preset);
		apply_preset(settings, id);
		bfree(id);
	}

	for (int i = 0; i < MAX_LIGHTS; i++)
		read_light(&f->lights[i], settings, i);
	f->shadow = (float)obs_data_get_double(settings, S_SHADOW) / 100.0f;
	f->show = obs_data_get_bool(settings, S_SHOW);
	f->bump = (float)obs_data_get_double(settings, S_BUMP) / 100.0f;
	f->bump_detail = (float)obs_data_get_double(settings, S_BUMP_DETAIL) / 100.0f;
	f->spec = (float)obs_data_get_double(settings, S_SPEC) / 100.0f;
	f->shininess = (float)obs_data_get_double(settings, S_SHININESS);
	vec4_from_rgba(&f->ambient, (uint32_t)obs_data_get_int(settings, S_AMBIENT_COLOR));
	f->ambient_amt = (float)obs_data_get_double(settings, S_AMBIENT) / 100.0f;
	f->protect_skin = (float)obs_data_get_double(settings, S_PROTECT_SKIN) / 100.0f;
	f->haze = (float)obs_data_get_double(settings, S_HAZE) / 100.0f;
	f->flare = (int)obs_data_get_int(settings, S_FLARE);
	f->flare_amt = (float)obs_data_get_double(settings, S_FLARE_AMOUNT) / 100.0f;
	kl_audio_update(&f->ar, settings);
}

static void light_defaults(obs_data_t *s, int i)
{
	char kb[64];
	static const float px[MAX_LIGHTS] = {35.0f, 72.0f, 80.0f, 50.0f};
	static const float py[MAX_LIGHTS] = {35.0f, 40.0f, 5.0f, 90.0f};
	static const uint32_t col[MAX_LIGHTS] = {0xFFD8ECFF, 0xFFFFE0C8, 0xFFFFFFFF, 0xFFFFFFFF};

	obs_data_set_default_bool(s, LK(i, "on"), i == 0);
	obs_data_set_default_int(s, LK(i, "type"), LT_SPOT);
	obs_data_set_default_double(s, LK(i, "pos_x"), px[i]);
	obs_data_set_default_double(s, LK(i, "pos_y"), py[i]);
	obs_data_set_default_double(s, LK(i, "size"), 50.0);
	obs_data_set_default_double(s, LK(i, "stretch"), 100.0);
	obs_data_set_default_double(s, LK(i, "rotation"), 0.0);
	obs_data_set_default_double(s, LK(i, "softness"), 70.0);
	obs_data_set_default_double(s, LK(i, "strength"), 45.0);
	obs_data_set_default_int(s, LK(i, "falloff"), FO_SMOOTH);
	obs_data_set_default_int(s, LK(i, "blend"), BL_KEY);
	obs_data_set_default_int(s, LK(i, "color_mode"), CM_SOLID);
	obs_data_set_default_int(s, LK(i, "color"), col[i]); /* light 1: warm white, ABGR */
	obs_data_set_default_int(s, LK(i, "color2"), rgb_to_abgr(0x006AFF));
	obs_data_set_default_int(s, LK(i, "color3"), rgb_to_abgr(0xFF00D4));
	obs_data_set_default_int(s, LK(i, "color4"), rgb_to_abgr(0xFFE600));
	obs_data_set_default_int(s, LK(i, "stops"), 2);
	obs_data_set_default_int(s, LK(i, "grad_type"), GT_LINEAR);
	obs_data_set_default_double(s, LK(i, "grad_angle"), 0.0);
	obs_data_set_default_double(s, LK(i, "grad_spin"), 0.0);
	obs_data_set_default_double(s, LK(i, "kelvin"), 5600.0);
	obs_data_set_default_double(s, LK(i, "color_speed"), 12.0);
	obs_data_set_default_bool(s, LK(i, "cycle_step"), false);
	obs_data_set_default_double(s, LK(i, "hue_speed"), 0.0);
	obs_data_set_default_string(s, LK(i, "palette"), "");
	obs_data_set_default_int(s, LK(i, "path"), PM_NONE);
	obs_data_set_default_double(s, LK(i, "path_size"), 15.0);
	obs_data_set_default_double(s, LK(i, "path_speed"), 0.25);
	obs_data_set_default_int(s, LK(i, "anim"), AM_NONE);
	obs_data_set_default_double(s, LK(i, "anim_depth"), 60.0);
	obs_data_set_default_double(s, LK(i, "anim_rate"), 1.0);
	obs_data_set_default_double(s, LK(i, "speed"), 100.0);
	obs_data_set_default_double(s, LK(i, "phase"), 0.0);
	obs_data_set_default_int(s, LK(i, "audio"), AT_NONE);
	obs_data_set_default_double(s, LK(i, "audio_amount"), 80.0);
}

static void keylight_defaults(obs_data_t *settings)
{
	for (int i = 0; i < MAX_LIGHTS; i++)
		light_defaults(settings, i);
	obs_data_set_default_double(settings, S_SHADOW, 15.0);
	obs_data_set_default_bool(settings, S_SHOW, false);
	obs_data_set_default_string(settings, S_PRESET, "");
	obs_data_set_default_double(settings, S_BUMP, 0.0);
	obs_data_set_default_double(settings, S_BUMP_DETAIL, 50.0);
	obs_data_set_default_double(settings, S_SPEC, 0.0);
	obs_data_set_default_double(settings, S_SHININESS, 24.0);
	obs_data_set_default_int(settings, S_AMBIENT_COLOR, rgb_to_abgr(0x5070C0));
	obs_data_set_default_double(settings, S_AMBIENT, 0.0);
	obs_data_set_default_double(settings, S_PROTECT_SKIN, 0.0);
	obs_data_set_default_double(settings, S_HAZE, 0.0);
	obs_data_set_default_int(settings, S_FLARE, FL_OFF);
	obs_data_set_default_double(settings, S_FLARE_AMOUNT, 50.0);
	kl_audio_defaults(settings);
}

/* ------------------------------------------------------------------------------------ */
/* presets                                                                               */

static bool keep_on_preset(const char *name)
{
	return strcmp(name, S_PRESET) == 0 || strcmp(name, S_APPLIED) == 0 || strcmp(name, S_SHOW) == 0 ||
	       strncmp(name, "ar_", 3) == 0;
}

static void set_kv(obs_data_t *s, const char *key, const char *val)
{
	char kb[64];
	/* "l1_pos_x" -> "pos_x" */
	if (strncmp(key, "l1_", 3) == 0)
		key = lkey(kb, sizeof(kb), 0, key + 3);

	if (val[0] == '#') {
		obs_data_set_int(s, key, rgb_to_abgr((uint32_t)strtoul(val + 1, NULL, 16)));
		return;
	}
	if (strcmp(val, "true") == 0 || strcmp(val, "false") == 0) {
		obs_data_set_bool(s, key, val[0] == 't');
		return;
	}
	obs_data_item_t *item = obs_data_item_byname(s, key);
	if (!item) {
		blog(LOG_WARNING, "[myobs keylight] preset sets unknown key %s", key);
		return;
	}
	const bool is_int = obs_data_item_gettype(item) == OBS_DATA_NUMBER &&
			    obs_data_item_numtype(item) == OBS_DATA_NUM_INT;
	obs_data_item_release(&item);
	if (is_int)
		obs_data_set_int(s, key, strtoll(val, NULL, 10));
	else
		obs_data_set_double(s, key, strtod(val, NULL));
}

static void apply_preset(obs_data_t *s, const char *id)
{
	const struct preset *p = NULL;
	for (size_t i = 0; i < OBS_COUNTOF(presets); i++)
		if (strcmp(presets[i].id, id) == 0)
			p = &presets[i];
	if (!p)
		return;

	/* back to the defaults, then the preset's values */
	for (obs_data_item_t *item = obs_data_first(s); item; obs_data_item_next(&item)) {
		if (!keep_on_preset(obs_data_item_get_name(item)))
			obs_data_item_unset_user_value(item);
	}

	char *kv = bstrdup(p->kv);
	char *save = NULL;
	for (char *tok = strtok_s(kv, " ", &save); tok; tok = strtok_s(NULL, " ", &save)) {
		char *eq = strchr(tok, '=');
		if (!eq)
			continue;
		*eq = 0;
		set_kv(s, tok, eq + 1);
	}
	bfree(kv);
	obs_data_set_string(s, S_PRESET, id);
	obs_data_set_string(s, S_APPLIED, id);
}

static bool preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	const char *preset = obs_data_get_string(settings, S_PRESET);
	const char *applied = obs_data_get_string(settings, S_APPLIED);
	if (!*preset || strcmp(preset, applied) == 0)
		return false;
	char *id = bstrdup(preset);
	apply_preset(settings, id);
	bfree(id);
	return true;
}

static int light_index_of(obs_property_t *p)
{
	const char *n = obs_property_name(p);
	if (n[0] == 'l' && n[1] >= '1' && n[1] <= '4' && n[2] == '_')
		return n[1] - '1';
	return 0;
}

static bool palette_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(props);
	char kb[64];
	const int i = light_index_of(p);
	const char *id = obs_data_get_string(settings, LK(i, "palette"));
	if (!*id)
		return false;
	for (size_t k = 0; k < OBS_COUNTOF(palettes); k++) {
		const struct palette *pl = &palettes[k];
		if (strcmp(pl->id, id) != 0)
			continue;
		static const char *ck[4] = {"color", "color2", "color3", "color4"};
		for (int c = 0; c < pl->count; c++)
			obs_data_set_int(settings, LK(i, ck[c]), rgb_to_abgr(pl->rgb[c]));
		obs_data_set_int(settings, LK(i, "stops"), pl->count);
		const int cm = (int)obs_data_get_int(settings, LK(i, "color_mode"));
		if (cm != CM_GRADIENT && cm != CM_PALETTE)
			obs_data_set_int(settings, LK(i, "color_mode"), CM_GRADIENT);
	}
	obs_data_set_string(settings, LK(i, "palette"), "");
	return true;
}

/* ------------------------------------------------------------------------------------ */
/* animation (video thread)                                                              */

static float intensity_anim(const struct light *L, double t, uint32_t seed)
{
	const float depth = clampf(L->anim_depth, 0.0f, 1.0f);
	const double rate = fmax(L->anim_rate, 0.01) * L->speed;
	const double u = t * rate + L->phase;
	switch (L->anim) {
	case AM_PULSE:
		return 1.0f - depth * (float)(0.5 + 0.5 * sin(u * 2.0 * M_PI));
	case AM_BREATHE: {
		float s = (float)(0.5 - 0.5 * cos(u * 2.0 * M_PI));
		s = s * s * (3.0f - 2.0f * s);
		return 1.0f - depth * (1.0f - s);
	}
	case AM_CANDLE: {
		const double x = t * L->speed * (4.0 + 6.0 * fmin(L->anim_rate, 3.0)) + L->phase * 10.0;
		float n = 0.55f * vnoise(x, seed) + 0.3f * vnoise(x * 2.3, seed + 7) + 0.15f * vnoise(x * 5.1, seed + 13);
		n = clampf(0.5f + 0.7f * n, 0.0f, 1.0f);
		return 1.0f - depth * 0.7f * n;
	}
	case AM_FLUOR: {
		/* steady with a faint mains shimmer; now and then a short burst of flicker */
		const double win = u * 0.8;
		const double slot = floor(win);
		const float burst = hash_u((uint32_t)(int64_t)slot * 2654435761u + seed);
		float k = 1.0f - 0.04f * depth * (float)(0.5 + 0.5 * sin(t * 2.0 * M_PI * 100.0));
		const double inwin = win - slot;
		if (burst < 0.35f && inwin < 0.3) {
			const double fast = floor(t * 22.0 * L->speed);
			if (hash_u((uint32_t)(int64_t)fast * 40503u + seed + 1) < 0.55f)
				k = 1.0f - depth * (0.5f + 0.5f * hash_u((uint32_t)(int64_t)fast + seed + 2));
		}
		return k;
	}
	case AM_NEON: {
		/* broken neon: buzzing with random drop outs that come in clusters */
		const double fast = floor(t * 14.0 * L->speed + L->phase * 14.0);
		const float cluster = 0.5f + 0.5f * vnoise(u * 0.7, seed + 3);
		const float r = hash_u((uint32_t)(int64_t)fast * 2246822519u + seed + 5);
		float k = 1.0f - 0.06f * depth * (float)(0.5 + 0.5 * sin(t * 2.0 * M_PI * 120.0));
		if (r < cluster * 0.6f)
			k = 1.0f - depth * (0.6f + 0.4f * hash_u((uint32_t)(int64_t)fast + seed + 9));
		return k;
	}
	case AM_STROBE: {
		const double f = u - floor(u);
		return f < 0.3 ? 1.0f : 1.0f - depth;
	}
	default:
		return 1.0f;
	}
}

static void path_offset(const struct light *L, double t, uint32_t seed, float *dx, float *dy, float *drot)
{
	const double sp = L->path_speed * L->speed;
	const double u = (t * sp + L->phase) * 2.0 * M_PI;
	const float a = L->path_size;
	*dx = *dy = *drot = 0.0f;
	switch (L->path) {
	case PM_ORBIT:
		*dx = a * (float)cos(u);
		*dy = a * (float)sin(u);
		break;
	case PM_SWAY:
		*dx = a * (float)sin(u);
		break;
	case PM_FIG8:
		*dx = a * (float)sin(u);
		*dy = a * 0.5f * (float)sin(2.0 * u);
		break;
	case PM_WANDER: {
		const double x = t * sp * 2.0 + L->phase * 5.0;
		*dx = a * (0.7f * vnoise(x, seed + 21) + 0.3f * vnoise(x * 2.1, seed + 22));
		*dy = a * (0.7f * vnoise(x, seed + 31) + 0.3f * vnoise(x * 2.1, seed + 32));
		break;
	}
	case PM_BOUNCE:
		/* DVD logo style: two triangle waves with different periods */
		*dx = a * (tri_wave(t * sp * 0.73 + L->phase) * 2.0f - 1.0f);
		*dy = a * (tri_wave(t * sp + L->phase * 0.5) * 2.0f - 1.0f);
		break;
	case PM_SWEEP:
		/* searchlight: swing the rotation, path size 100% = +-90 degrees */
		*drot = a * RAD(90.0f) * (float)sin(u);
		break;
	default:
		break;
	}
}

static void palette_at(const struct light *L, float pos, bool step, struct vec4 *out)
{
	const int n = L->stops;
	float x = (pos - floorf(pos)) * (float)n;
	int a = (int)x % n;
	if (step) {
		*out = L->col[a];
		return;
	}
	const int b = (a + 1) % n;
	const float f = x - floorf(x);
	vec4_set(out, L->col[a].x + (L->col[b].x - L->col[a].x) * f, L->col[a].y + (L->col[b].y - L->col[a].y) * f,
		 L->col[a].z + (L->col[b].z - L->col[a].z) * f, 1.0f);
}

static void keylight_tick(void *data, float seconds)
{
	struct keylight_filter *f = data;
	f->t += seconds;
	const double t = f->frozen ? f->frozen_t : f->t;

	float level = 0.0f;
	kl_audio_tick(&f->ar, seconds, &level);
	if (f->frozen && f->ar.enabled)
		level = 0.6f;
	f->audio = level;

	struct obs_video_info ovi;
	float aspect = 16.0f / 9.0f;
	obs_source_t *target = obs_filter_get_target(f->context);
	if (target && obs_source_get_base_height(target))
		aspect = (float)obs_source_get_base_width(target) / (float)obs_source_get_base_height(target);
	else if (obs_get_video_info(&ovi) && ovi.base_height)
		aspect = (float)ovi.base_width / (float)ovi.base_height;

	int n = 0;
	bool normals = f->bump > 0.0f || f->spec > 0.0f;
	for (int i = 0; i < MAX_LIGHTS; i++) {
		const struct light *L = &f->lights[i];
		if (!L->on)
			continue;
		const uint32_t seed = (uint32_t)i * 101u + 7u;

		float dx, dy, drot;
		path_offset(L, t, seed, &dx, &dy, &drot);
		float k = intensity_anim(L, t, seed);
		float size = L->size;
		float hue = 0.0f;

		const float au = f->audio * L->audio_amt;
		const int audio = f->ar.enabled ? L->audio : AT_NONE;
		if (audio == AT_BRIGHT || audio == AT_ALL)
			k *= (1.0f - L->audio_amt) + au * 1.6f;
		if (audio == AT_SIZE || audio == AT_ALL)
			size *= 1.0f + au * 0.8f;
		if (audio == AT_COLOR || audio == AT_ALL)
			hue += au * 0.5f;

		/* colors */
		struct vec4 c[4];
		for (int s = 0; s < 4; s++)
			c[s] = L->col[s];
		int kind = 0;
		float gangle = (L->gangle + L->gspin * (float)t) * RAD(1.0f);
		const double cyc = t * L->color_speed * L->speed / 60.0 + L->phase;
		switch (L->cmode) {
		case CM_GRADIENT:
			kind = 1 + L->gtype;
			for (int s = L->stops; s < 4; s++)
				c[s] = c[L->stops - 1];
			break;
		case CM_RAINBOW:
			hsv_to_rgb((float)(cyc - floor(cyc)), 1.0f, 1.0f, &c[0]);
			break;
		case CM_PALETTE:
			palette_at(L, (float)(cyc - floor(cyc)), L->cycle_step, &c[0]);
			break;
		case CM_KELVIN:
			kelvin_to_rgb(L->kelvin, &c[0]);
			break;
		default:
			break;
		}
		hue += (float)fmod(t * L->hue_speed * L->speed / 360.0, 1.0);
		for (int s = 0; s < 4; s++) {
			hue_shift(&c[s], hue);
			c[s].w = 1.0f;
			f->u_c[s][n] = c[s];
		}

		vec4_set(&f->u_geo[n], L->x + dx / aspect, L->y + dy, size, L->rot + drot);
		vec4_set(&f->u_shp[n], (float)L->type, L->stretch, clampf(L->soft, 0.0f, 1.0f), (float)L->falloff);
		vec4_set(&f->u_mix[n], L->strength * fmaxf(k, 0.0f), (float)L->blend, (float)kind, gangle);
		vec4_set(&f->u_ext[n], (float)L->stops, fmaxf(size * 0.7f, 0.12f), 0.0f, 0.0f);
		if (L->type == LT_RIM)
			normals = true;
		n++;
	}
	f->u_n = n;
	f->u_normals = normals && n > 0;
}

/* ------------------------------------------------------------------------------------ */
/* render                                                                                */

static void set_params(struct keylight_filter *f, uint32_t cx, uint32_t cy)
{
	struct vec2 aspect;
	vec2_set(&aspect, (float)cx / (float)cy, 1.0f);
	gs_effect_set_vec2(f->p_aspect, &aspect);
	gs_effect_set_float(f->p_nlights, (float)f->u_n);
	gs_effect_set_val(f->p_lgeo, f->u_geo, sizeof(f->u_geo));
	gs_effect_set_val(f->p_lshp, f->u_shp, sizeof(f->u_shp));
	gs_effect_set_val(f->p_lmix, f->u_mix, sizeof(f->u_mix));
	gs_effect_set_val(f->p_lext, f->u_ext, sizeof(f->u_ext));
	for (int s = 0; s < 4; s++)
		gs_effect_set_val(f->p_lc[s], f->u_c[s], sizeof(f->u_c[s]));

	struct vec4 v;
	vec4_set(&v, f->bump, f->spec, fmaxf(f->shininess, 1.0f), f->shadow);
	gs_effect_set_vec4(f->p_shade, &v);
	vec4_set(&v, f->ambient.x, f->ambient.y, f->ambient.z, f->ambient_amt);
	gs_effect_set_vec4(f->p_ambient, &v);
	vec4_set(&v, f->protect_skin, f->haze, (float)f->flare, f->flare_amt);
	gs_effect_set_vec4(f->p_extra, &v);
	gs_effect_set_float(f->p_use_normals, f->u_normals ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_show, f->show ? 1.0f : 0.0f);
	gs_effect_set_float(f->p_time, (float)fmod(f->frozen ? f->frozen_t : f->t, 10000.0));

	/* D3D11 refuses the whole draw (source goes invisible) if any non texture uniform was
	 * never set, so the lowtex texel sizes are set here too, even in the single pass path */
	const uint32_t lw = (cx + 7) / 8, lh = (cy + 7) / 8;
	const float detail = 0.6f + 2.4f * (1.0f - clampf(f->bump_detail, 0.0f, 1.0f));
	struct vec2 lt;
	vec2_set(&lt, detail / (float)lw, detail / (float)lh);
	gs_effect_set_vec2(f->p_low_texel, &lt);
	vec2_set(&lt, 3.0f / (float)lw, 3.0f / (float)lh);
	gs_effect_set_vec2(f->p_rim_texel, &lt);
}

static void prof_begin(struct keylight_filter *f)
{
	if (!f->prof)
		return;
	const int k = f->timer_idx;
	if (!f->timers[k]) {
		f->timers[k] = gs_timer_create();
		f->ranges[k] = gs_timer_range_create();
	}
	if (f->timer_used[k]) {
		bool disjoint = false;
		uint64_t freq = 0, ticks = 0;
		if (gs_timer_range_get_data(f->ranges[k], &disjoint, &freq) && !disjoint && freq &&
		    gs_timer_get_data(f->timers[k], &ticks)) {
			f->prof_sum += (double)ticks * 1000.0 / (double)freq;
			if (++f->prof_n >= 120) {
				obs_source_t *t = obs_filter_get_target(f->context);
				blog(LOG_INFO, "[myobs keylight] '%s' %ux%u lights %d normals %d: GPU %.3f ms/frame",
				     obs_source_get_name(t), t ? obs_source_get_base_width(t) : 0,
				     t ? obs_source_get_base_height(t) : 0, f->u_n, f->u_normals,
				     f->prof_sum / f->prof_n / PROF_REPEAT);
				f->prof_sum = 0.0;
				f->prof_n = 0;
			}
		}
	}
	gs_timer_range_begin(f->ranges[k]);
	gs_timer_begin(f->timers[k]);
}

static void prof_end(struct keylight_filter *f)
{
	if (!f->prof)
		return;
	const int k = f->timer_idx;
	gs_timer_end(f->timers[k]);
	gs_timer_range_end(f->ranges[k]);
	f->timer_used[k] = true;
	f->timer_idx = (k + 1) % 4;
}

static void shade_passes(struct keylight_filter *f, gs_texture_t *tex, uint32_t cx, uint32_t cy, bool final);

static void keylight_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct keylight_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || myobs_source_is_hdr(f->context)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	if (!f->u_normals && !f->prof) {
		/* single pass: shading needs no normals */
		set_params(f, cx, cy);
		gs_effect_set_texture(f->p_lowtex, NULL);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_process_filter_end(f->context, f->effect, 0, 0);
		gs_blend_state_pop();
		return;
	}

	/* pass 1: the source frame into our own texture */
	gs_texrender_reset(f->full);
	if (!gs_texrender_begin(f->full, cx, cy)) {
		/* pass through unchanged rather than drawing nothing */
		obs_source_process_filter_tech_end(f->context, obs_get_base_effect(OBS_EFFECT_DEFAULT), cx, cy, "Draw");
		return;
	}
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	obs_source_process_filter_tech_end(f->context, obs_get_base_effect(OBS_EFFECT_DEFAULT), cx, cy, "Draw");
	gs_blend_state_pop();
	gs_texrender_end(f->full);

	gs_texture_t *tex = gs_texrender_get_texture(f->full);
	if (!tex)
		return;

	if (f->prof) {
		/* time PROF_REPEAT runs of the shading passes into a scratch target */
		prof_begin(f);
		for (int r = 0; r < PROF_REPEAT; r++) {
			gs_texrender_reset(f->scratch);
			if (!gs_texrender_begin(f->scratch, cx, cy))
				break;
			gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
			shade_passes(f, tex, cx, cy, false);
			gs_texrender_end(f->scratch);
		}
		prof_end(f);
	}
	shade_passes(f, tex, cx, cy, true);
}

static void shade_passes(struct keylight_filter *f, gs_texture_t *tex, uint32_t cx, uint32_t cy, bool final)
{
	struct vec4 clear;
	vec4_zero(&clear);
	struct vec2 lt;
	const uint32_t lw = (cx + 7) / 8, lh = (cy + 7) / 8;

	/* pass 2: blurred luma/alpha at 1/8 size for normals and edges */
	gs_texrender_reset(f->low);
	if (f->u_normals && gs_texrender_begin(f->low, lw, lh)) {
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		vec2_set(&lt, 1.0f / (float)lw, 1.0f / (float)lh);
		gs_effect_set_vec2(f->p_low_texel, &lt);
		gs_effect_set_texture(f->p_image, tex);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		while (gs_effect_loop(f->effect, "Down"))
			gs_draw_sprite(tex, 0, cx, cy);
		gs_blend_state_pop();
		gs_texrender_end(f->low);
	}

	/* pass 3: shading */
	set_params(f, cx, cy);
	gs_effect_set_texture(f->p_image, tex);
	gs_effect_set_texture(f->p_lowtex, f->u_normals ? gs_texrender_get_texture(f->low) : NULL);
	gs_blend_state_push();
	if (final)
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	else
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	while (gs_effect_loop(f->effect, "Draw"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
}

/* ------------------------------------------------------------------------------------ */
/* hotkeys                                                                               */

static void toggle_light(struct keylight_filter *f, int i)
{
	char kb[64];
	obs_data_t *s = obs_source_get_settings(f->context);
	obs_data_set_bool(s, LK(i, "on"), !obs_data_get_bool(s, LK(i, "on")));
	obs_data_set_string(s, S_PRESET, "");
	obs_data_set_string(s, S_APPLIED, "");
	obs_source_update(f->context, NULL);
	obs_data_release(s);
}

static void hk_toggle_cb(void *data, obs_hotkey_id id, obs_hotkey_t *key, bool pressed)
{
	UNUSED_PARAMETER(key);
	struct keylight_filter *f = data;
	if (!pressed)
		return;
	for (int i = 0; i < MAX_LIGHTS; i++)
		if (f->hk_toggle[i] == id)
			toggle_light(f, i);
}

static void hk_next_cb(void *data, obs_hotkey_id id, obs_hotkey_t *key, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(key);
	struct keylight_filter *f = data;
	if (!pressed)
		return;
	obs_data_t *s = obs_source_get_settings(f->context);
	const char *cur = obs_data_get_string(s, S_APPLIED);
	size_t next = 0;
	for (size_t i = 0; i < OBS_COUNTOF(presets); i++)
		if (strcmp(presets[i].id, cur) == 0)
			next = (i + 1) % OBS_COUNTOF(presets);
	apply_preset(s, presets[next].id);
	obs_source_update(f->context, NULL);
	blog(LOG_INFO, "[myobs keylight] preset %s", presets[next].id);
	obs_data_release(s);
}

/* ------------------------------------------------------------------------------------ */
/* lifetime                                                                              */

static void keylight_destroy(void *data)
{
	struct keylight_filter *f = data;
	kl_audio_free(&f->ar);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->full);
	gs_texrender_destroy(f->low);
	gs_texrender_destroy(f->scratch);
	for (int k = 0; k < 4; k++) {
		if (f->timers[k])
			gs_timer_destroy(f->timers[k]);
		if (f->ranges[k])
			gs_timer_range_destroy(f->ranges[k]);
	}
	obs_leave_graphics();
	bfree(f);
}

static void *keylight_create(obs_data_t *settings, obs_source_t *context)
{
	struct keylight_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	kl_audio_init(&f->ar);

	const char *ft = getenv("MYOBS_KEYLIGHT_TIME");
	if (ft && *ft) {
		f->frozen = true;
		f->frozen_t = atof(ft);
	}
	f->prof = getenv("MYOBS_KEYLIGHT_PROF") != NULL;

	obs_enter_graphics();
	f->effect = myobs_load_effect("keylight.effect");
	if (f->effect) {
		gs_effect_t *e = f->effect;
		f->p_image = gs_effect_get_param_by_name(e, "image");
		f->p_lowtex = gs_effect_get_param_by_name(e, "lowtex");
		f->p_low_texel = gs_effect_get_param_by_name(e, "low_texel");
		f->p_rim_texel = gs_effect_get_param_by_name(e, "rim_texel");
		f->p_aspect = gs_effect_get_param_by_name(e, "aspect");
		f->p_nlights = gs_effect_get_param_by_name(e, "nlights");
		f->p_lgeo = gs_effect_get_param_by_name(e, "lgeo");
		f->p_lshp = gs_effect_get_param_by_name(e, "lshp");
		f->p_lmix = gs_effect_get_param_by_name(e, "lmix");
		f->p_lext = gs_effect_get_param_by_name(e, "lext");
		f->p_lc[0] = gs_effect_get_param_by_name(e, "lc0");
		f->p_lc[1] = gs_effect_get_param_by_name(e, "lc1");
		f->p_lc[2] = gs_effect_get_param_by_name(e, "lc2");
		f->p_lc[3] = gs_effect_get_param_by_name(e, "lc3");
		f->p_shade = gs_effect_get_param_by_name(e, "shade_p");
		f->p_ambient = gs_effect_get_param_by_name(e, "ambient");
		f->p_extra = gs_effect_get_param_by_name(e, "extra_p");
		f->p_use_normals = gs_effect_get_param_by_name(e, "use_normals");
		f->p_show = gs_effect_get_param_by_name(e, "show_light");
		f->p_time = gs_effect_get_param_by_name(e, "time");
	}
	f->full = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->low = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	if (f->prof)
		f->scratch = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	if (!f->effect) {
		keylight_destroy(f);
		return NULL;
	}

	for (int i = 0; i < MAX_LIGHTS; i++) {
		char name[64], key[64];
		snprintf(name, sizeof(name), "myobs_keylight.toggle%d", i + 1);
		snprintf(key, sizeof(key), "KeyLight.Hotkey.Toggle%d", i + 1);
		f->hk_toggle[i] = obs_hotkey_register_source(context, name, obs_module_text(key), hk_toggle_cb, f);
	}
	f->hk_next = obs_hotkey_register_source(context, "myobs_keylight.next_preset",
						obs_module_text("KeyLight.Hotkey.NextPreset"), hk_next_cb, f);

	keylight_update(f, settings);
	keylight_tick(f, 0.0f);
	return f;
}

/* ------------------------------------------------------------------------------------ */
/* properties                                                                            */

static void add_enum_list(obs_property_t *p, const char *prefix, const char **names, int count)
{
	char key[96];
	for (int i = 0; i < count; i++) {
		snprintf(key, sizeof(key), "KeyLight.%s.%s", prefix, names[i]);
		obs_property_list_add_int(p, obs_module_text(key), i);
	}
}

static bool light_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	char kb[64];
	const int i = light_index_of(p);
	const int type = (int)obs_data_get_int(s, LK(i, "type"));
	const int cm = (int)obs_data_get_int(s, LK(i, "color_mode"));
	const int path = (int)obs_data_get_int(s, LK(i, "path"));
	const int anim = (int)obs_data_get_int(s, LK(i, "anim"));
	const int audio = (int)obs_data_get_int(s, LK(i, "audio"));
	const int stops = (int)obs_data_get_int(s, LK(i, "stops"));
	const bool multi = cm == CM_GRADIENT || cm == CM_PALETTE;

#define VIS(name, cond) obs_property_set_visible(obs_properties_get(props, LK(i, name)), (cond))
	VIS("stretch", type != LT_POINT && type != LT_RIM);
	VIS("color", cm == CM_SOLID || multi);
	VIS("color2", multi);
	VIS("color3", multi && stops >= 3);
	VIS("color4", multi && stops >= 4);
	VIS("stops", multi);
	VIS("palette", cm != CM_RAINBOW && cm != CM_KELVIN);
	VIS("grad_type", cm == CM_GRADIENT);
	VIS("grad_angle", cm == CM_GRADIENT);
	VIS("grad_spin", cm == CM_GRADIENT);
	VIS("kelvin", cm == CM_KELVIN);
	VIS("color_speed", cm == CM_RAINBOW || cm == CM_PALETTE);
	VIS("cycle_step", cm == CM_PALETTE);
	VIS("path_size", path != PM_NONE);
	VIS("path_speed", path != PM_NONE);
	VIS("anim_depth", anim != AM_NONE);
	VIS("anim_rate", anim != AM_NONE);
	VIS("audio_amount", audio != AT_NONE);
#undef VIS
	return true;
}

static obs_property_t *slider(obs_properties_t *g, const char *key, const char *text, double mn, double mx,
			      double step, const char *suffix)
{
	obs_property_t *p = obs_properties_add_float_slider(g, key, obs_module_text(text), mn, mx, step);
	if (suffix)
		obs_property_float_set_suffix(p, suffix);
	return p;
}

static void add_light_group(obs_properties_t *props, int i)
{
	char kb[64], title[64];
	obs_properties_t *g = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(g, LK(i, "type"), obs_module_text("KeyLight.Type"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "Type", type_names, LT_COUNT);
	obs_property_set_long_description(p, obs_module_text("KeyLight.Type.Tip"));
	obs_property_set_modified_callback(p, light_modified);

	slider(g, LK(i, "pos_x"), "KeyLight.PosX", -50.0, 150.0, 1.0, "%");
	slider(g, LK(i, "pos_y"), "KeyLight.PosY", -50.0, 150.0, 1.0, "%");
	slider(g, LK(i, "size"), "KeyLight.Size", 5.0, 200.0, 1.0, "%");
	slider(g, LK(i, "stretch"), "KeyLight.Stretch", 20.0, 400.0, 1.0, "%");
	slider(g, LK(i, "rotation"), "KeyLight.Rotation", -180.0, 180.0, 1.0, "\xC2\xB0");
	slider(g, LK(i, "softness"), "KeyLight.Softness", 0.0, 100.0, 1.0, "%");
	slider(g, LK(i, "strength"), "KeyLight.Strength", 0.0, 200.0, 1.0, "%");

	p = obs_properties_add_list(g, LK(i, "falloff"), obs_module_text("KeyLight.Falloff"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "Falloff", falloff_names, FO_COUNT);
	p = obs_properties_add_list(g, LK(i, "blend"), obs_module_text("KeyLight.Blend"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "Blend", blend_names, BL_COUNT);
	obs_property_set_long_description(p, obs_module_text("KeyLight.Blend.Tip"));

	/* color */
	p = obs_properties_add_list(g, LK(i, "color_mode"), obs_module_text("KeyLight.ColorMode"),
				    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "ColorMode", cmode_names, CM_COUNT);
	obs_property_set_modified_callback(p, light_modified);

	p = obs_properties_add_list(g, LK(i, "palette"), obs_module_text("KeyLight.Palette"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("KeyLight.Palette.Choose"), "");
	for (size_t k = 0; k < OBS_COUNTOF(palettes); k++) {
		char key[64];
		snprintf(key, sizeof(key), "KeyLight.Palette.%s", palettes[k].id);
		obs_property_list_add_string(p, obs_module_text(key), palettes[k].id);
	}
	obs_property_set_modified_callback(p, palette_modified);

	p = obs_properties_add_int_slider(g, LK(i, "stops"), obs_module_text("KeyLight.Stops"), 2, 4, 1);
	obs_property_set_modified_callback(p, light_modified);
	obs_properties_add_color(g, LK(i, "color"), obs_module_text("KeyLight.Color"));
	obs_properties_add_color(g, LK(i, "color2"), obs_module_text("KeyLight.Color2"));
	obs_properties_add_color(g, LK(i, "color3"), obs_module_text("KeyLight.Color3"));
	obs_properties_add_color(g, LK(i, "color4"), obs_module_text("KeyLight.Color4"));
	p = obs_properties_add_list(g, LK(i, "grad_type"), obs_module_text("KeyLight.GradType"),
				    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "GradType", gtype_names, GT_COUNT);
	slider(g, LK(i, "grad_angle"), "KeyLight.GradAngle", -180.0, 180.0, 1.0, "\xC2\xB0");
	slider(g, LK(i, "grad_spin"), "KeyLight.GradSpin", -360.0, 360.0, 1.0, "\xC2\xB0/s");
	slider(g, LK(i, "kelvin"), "KeyLight.Kelvin", 1500.0, 12000.0, 50.0, " K");
	slider(g, LK(i, "color_speed"), "KeyLight.ColorSpeed", 0.0, 240.0, 0.5, "/min");
	obs_properties_add_bool(g, LK(i, "cycle_step"), obs_module_text("KeyLight.CycleStep"));
	slider(g, LK(i, "hue_speed"), "KeyLight.HueSpeed", -360.0, 360.0, 1.0, "\xC2\xB0/s");

	/* animation */
	p = obs_properties_add_list(g, LK(i, "path"), obs_module_text("KeyLight.Path"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "Path", path_names, PM_COUNT);
	obs_property_set_modified_callback(p, light_modified);
	slider(g, LK(i, "path_size"), "KeyLight.PathSize", 0.0, 100.0, 1.0, "%");
	slider(g, LK(i, "path_speed"), "KeyLight.PathSpeed", 0.01, 3.0, 0.01, " Hz");
	p = obs_properties_add_list(g, LK(i, "anim"), obs_module_text("KeyLight.Anim"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "Anim", anim_names, AM_COUNT);
	obs_property_set_modified_callback(p, light_modified);
	slider(g, LK(i, "anim_depth"), "KeyLight.AnimDepth", 0.0, 100.0, 1.0, "%");
	slider(g, LK(i, "anim_rate"), "KeyLight.AnimRate", 0.05, 30.0, 0.05, " Hz");
	slider(g, LK(i, "speed"), "KeyLight.Speed", 0.0, 400.0, 1.0, "%");
	slider(g, LK(i, "phase"), "KeyLight.Phase", 0.0, 360.0, 1.0, "\xC2\xB0");

	p = obs_properties_add_list(g, LK(i, "audio"), obs_module_text("KeyLight.Audio"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "Audio", audio_names, AT_COUNT);
	obs_property_set_long_description(p, obs_module_text("KeyLight.Audio.Tip"));
	obs_property_set_modified_callback(p, light_modified);
	slider(g, LK(i, "audio_amount"), "KeyLight.AudioAmount", 0.0, 100.0, 1.0, "%");

	snprintf(title, sizeof(title), "%s %d", obs_module_text("KeyLight.Light"), i + 1);
	obs_properties_add_group(props, LK(i, "on"), title, OBS_GROUP_CHECKABLE, g);
}

static obs_properties_t *keylight_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_PRESET, obs_module_text("KeyLight.Preset"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("KeyLight.Preset.Custom"), "");
	for (size_t i = 0; i < OBS_COUNTOF(presets); i++) {
		char key[64];
		snprintf(key, sizeof(key), "KeyLight.Preset.%s", presets[i].id);
		obs_property_list_add_string(p, obs_module_text(key), presets[i].id);
	}
	obs_property_set_long_description(p, obs_module_text("KeyLight.Preset.Tip"));
	obs_property_set_modified_callback(p, preset_modified);

	p = obs_properties_add_bool(props, S_SHOW, obs_module_text("KeyLight.Show"));
	obs_property_set_long_description(p, obs_module_text("KeyLight.Show.Tip"));

	for (int i = 0; i < MAX_LIGHTS; i++)
		add_light_group(props, i);

	obs_properties_t *g = obs_properties_create();
	slider(g, S_SHADOW, "KeyLight.Shadow", 0.0, 100.0, 1.0, "%");
	p = slider(g, S_BUMP, "KeyLight.Bump", 0.0, 100.0, 1.0, "%");
	obs_property_set_long_description(p, obs_module_text("KeyLight.Bump.Tip"));
	slider(g, S_BUMP_DETAIL, "KeyLight.BumpDetail", 0.0, 100.0, 1.0, "%");
	slider(g, S_SPEC, "KeyLight.Specular", 0.0, 100.0, 1.0, "%");
	slider(g, S_SHININESS, "KeyLight.Shininess", 2.0, 128.0, 1.0, NULL);
	obs_properties_add_color(g, S_AMBIENT_COLOR, obs_module_text("KeyLight.AmbientColor"));
	slider(g, S_AMBIENT, "KeyLight.Ambient", 0.0, 100.0, 1.0, "%");
	p = slider(g, S_PROTECT_SKIN, "KeyLight.ProtectSkin", 0.0, 100.0, 1.0, "%");
	obs_property_set_long_description(p, obs_module_text("KeyLight.ProtectSkin.Tip"));
	obs_properties_add_group(props, "shading_group", obs_module_text("KeyLight.Shading"), OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	slider(g, S_HAZE, "KeyLight.Haze", 0.0, 100.0, 1.0, "%");
	p = obs_properties_add_list(g, S_FLARE, obs_module_text("KeyLight.Flare"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	add_enum_list(p, "Flare", flare_names, FL_COUNT);
	slider(g, S_FLARE_AMOUNT, "KeyLight.FlareAmount", 0.0, 100.0, 1.0, "%");
	obs_properties_add_group(props, "atmo_group", obs_module_text("KeyLight.Atmosphere"), OBS_GROUP_NORMAL, g);

	kl_audio_add_properties(props, NULL);
	return props;
}

static void keylight_hide(void *data)
{
	struct keylight_filter *f = data;
	obs_enter_graphics();
	myobs_texrender_release(&f->full, GS_RGBA);
	myobs_texrender_release(&f->low, GS_RGBA16F);
	myobs_texrender_release(&f->scratch, GS_RGBA);
	obs_leave_graphics();
}

struct obs_source_info myobs_keylight_filter = {
	.id = "myobs_keylight_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = keylight_get_name,
	.create = keylight_create,
	.destroy = keylight_destroy,
	.update = keylight_update,
	.video_tick = keylight_tick,
	.video_render = keylight_render,
	.hide = keylight_hide,
	.get_properties = keylight_properties,
	.get_defaults = keylight_defaults,
};
