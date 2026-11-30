/* Helpers shared by the myobs sources: effect loading, capturing a source
 * into a texture (with its color space) and drawing captured frames. */
#pragma once

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <graphics/math-defs.h>
#include <util/platform.h>
#include <stdlib.h>

/* Loads data/<name> as an effect. Call inside obs_enter_graphics(). */
static inline gs_effect_t *myobs_src_load_effect(const char *name)
{
	char *path = obs_module_file(name);
	gs_effect_t *effect = NULL;

	if (path) {
		char *errors = NULL;
		effect = gs_effect_create_from_file(path, &errors);
		if (!effect)
			blog(LOG_ERROR, "[myobs-sources] could not load %s: %s", name, errors ? errors : "(no file)");
		bfree(errors);
		bfree(path);
	} else {
		blog(LOG_ERROR, "[myobs-sources] missing data file %s", name);
	}
	return effect;
}

/* Test hook: MYOBS_SOURCES_TEST=1 makes Freeze filters freeze after 3 s and Replays play after 4 s. */
static inline bool myobs_src_test_mode(void)
{
	static int mode = -1;
	if (mode < 0) {
		const char *v = getenv("MYOBS_SOURCES_TEST");
		mode = v && *v == '1';
	}
	return mode == 1;
}

/* Shared effect (data/sources.effect), created by the module on load. */
extern gs_effect_t *myobs_sources_effect;

/* Preview / program scene tracking (set from frontend events, read anywhere). */
obs_source_t *myobs_sources_get_preview_scene(void);  /* returns a new reference or NULL */
obs_source_t *myobs_sources_get_program_scene(void);  /* returns a new reference or NULL */

static inline enum gs_color_space myobs_src_space(obs_source_t *target)
{
	const enum gs_color_space preferred[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(target, OBS_COUNTOF(preferred), preferred);
}

/* Picks the default.effect technique for drawing a texture in `source_space`
 * into the current render target (same logic as the GPU delay filter). */
static inline const char *myobs_src_draw_tech(enum gs_color_space source_space, float *multiplier)
{
	const enum gs_color_space current_space = gs_get_color_space();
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
			break;
		default:
			break;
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
			break;
		default:
			break;
		}
	}
	return tech_name;
}

/* Draws region (x, y, cx, cy) of `tex` at size (out_cx, out_cy). */
static inline void myobs_src_draw(gs_texture_t *tex, enum gs_color_space space, uint32_t x, uint32_t y, uint32_t cx,
				  uint32_t cy, uint32_t out_cx, uint32_t out_cy)
{
	if (!tex || !cx || !cy)
		return;
	float multiplier;
	const char *tech = myobs_src_draw_tech(space, &multiplier);
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), tex);
	gs_effect_set_float(gs_effect_get_param_by_name(effect, "multiplier"), multiplier);

	const bool scaled = out_cx != cx || out_cy != cy;
	if (scaled) {
		gs_matrix_push();
		gs_matrix_scale3f((float)out_cx / (float)cx, (float)out_cy / (float)cy, 1.0f);
	}
	while (gs_effect_loop(effect, tech))
		gs_draw_sprite_subregion(tex, 0, x, y, cx, cy);
	if (scaled)
		gs_matrix_pop();
	gs_enable_framebuffer_srgb(previous);
}

/* Renders `target` (its full output, filters included) into `tr` at size
 * (out_cx, out_cy), scaling from the source size (cx, cy). */
static inline bool myobs_src_capture(gs_texrender_t **tr, obs_source_t *target, uint32_t cx, uint32_t cy,
				     uint32_t out_cx, uint32_t out_cy, enum gs_color_space *out_space)
{
	const enum gs_color_space space = myobs_src_space(target);
	const enum gs_color_format format = gs_get_format_from_space(space);
	if (!*tr || gs_texrender_get_format(*tr) != format) {
		gs_texrender_destroy(*tr);
		*tr = gs_texrender_create(format, GS_ZS_NONE);
	}
	gs_texrender_reset(*tr);

	bool ok = false;
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	if (gs_texrender_begin_with_color_space(*tr, out_cx, out_cy, space)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(target);
		gs_texrender_end(*tr);
		ok = true;
	}
	gs_blend_state_pop();
	if (out_space)
		*out_space = space;
	return ok;
}

/* Copies (and scales) a plain texture, e.g. the main program texture. */
static inline bool myobs_src_capture_texture(gs_texrender_t **tr, gs_texture_t *src, enum gs_color_space space,
					     uint32_t out_cx, uint32_t out_cy)
{
	const enum gs_color_format format = gs_get_format_from_space(space);
	if (!*tr || gs_texrender_get_format(*tr) != format) {
		gs_texrender_destroy(*tr);
		*tr = gs_texrender_create(format, GS_ZS_NONE);
	}
	gs_texrender_reset(*tr);
	const uint32_t cx = gs_texture_get_width(src), cy = gs_texture_get_height(src);
	bool ok = false;
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	if (gs_texrender_begin_with_color_space(*tr, out_cx, out_cy, space)) {
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), src);
		while (gs_effect_loop(effect, "Draw"))
			gs_draw_sprite(src, 0, cx, cy);
		gs_enable_framebuffer_srgb(previous);
		gs_texrender_end(*tr);
		ok = true;
	}
	gs_blend_state_pop();
	return ok;
}

static inline enum gs_color_space myobs_src_pick_space(enum gs_color_space have, size_t count,
						       const enum gs_color_space *preferred)
{
	enum gs_color_space space = have;
	for (size_t i = 0; i < count; ++i) {
		space = preferred[i];
		if (space == have)
			break;
	}
	return space;
}

/* Crossfade of two SDR textures with sources.effect ("Mix"): t = 0 shows a, 1 shows b. */
static inline void myobs_src_draw_mix(gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = myobs_sources_effect;
	if (!e)
		return;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(e, "image"), a);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(e, "image2"), b);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "mix_t"), t);
	while (gs_effect_loop(e, "Mix"))
		gs_draw_sprite(a, 0, cx, cy);
	gs_enable_framebuffer_srgb(previous);
}

/* Fills a source list property with every source and scene except `self`. */
struct myobs_src_list_ctx {
	obs_property_t *list;
	obs_source_t *self;
};

static inline bool myobs_src_list_add(void *data, obs_source_t *source)
{
	struct myobs_src_list_ctx *ctx = data;
	if (source == ctx->self)
		return true;
	const uint32_t flags = obs_source_get_output_flags(source);
	if (!(flags & OBS_SOURCE_VIDEO))
		return true;
	const char *name = obs_source_get_name(source);
	if (name && *name)
		obs_property_list_add_string(ctx->list, name, name);
	return true;
}

static inline void myobs_src_fill_list(obs_property_t *list, obs_source_t *self)
{
	struct myobs_src_list_ctx ctx = {list, self};
	obs_enum_scenes(myobs_src_list_add, &ctx);
	obs_enum_sources(myobs_src_list_add, &ctx);
}
