/* Small helpers shared by the myobs filters */
#pragma once

#include <stdio.h>
#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>

/* Loads data/<name> as an effect. Call inside obs_enter_graphics(). */
static inline gs_effect_t *myobs_load_effect(const char *name)
{
	char *path = obs_module_file(name);
	gs_effect_t *effect = NULL;

	if (path) {
		char *errors = NULL;
		effect = gs_effect_create_from_file(path, &errors);
		if (!effect)
			blog(LOG_ERROR, "[myobs-filters] could not load %s: %s", name, errors ? errors : "(no file)");
		bfree(errors);
		bfree(path);
	} else {
		blog(LOG_ERROR, "[myobs-filters] missing data file %s", name);
	}
	return effect;
}

/* The filters here work on SDR (8 bit sRGB) images; HDR sources pass through. */
static inline bool myobs_source_is_hdr(obs_source_t *filter)
{
	obs_source_t *target = obs_filter_get_target(filter);
	if (!target)
		return false;
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, OBS_COUNTOF(spaces), spaces);
	return space == GS_CS_709_EXTENDED;
}

/* Frees the texture of a texrender (graphics thread). gs_texrender_begin makes it again when needed, so
 * filters call this from .hide to not keep full size targets for sources that are not shown. */
static inline void myobs_texrender_release(gs_texrender_t **tr, enum gs_color_format format)
{
	if (!*tr)
		return;
	gs_texrender_destroy(*tr);
	*tr = gs_texrender_create(format, GS_ZS_NONE);
}

static inline void myobs_set_color(gs_eparam_t *param, uint32_t rgba_abgr)
{
	struct vec4 c;
	vec4_from_rgba(&c, rgba_abgr);
	gs_effect_set_vec4(param, &c);
}
