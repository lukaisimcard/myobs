/*
 * myobs VFX shared helpers
 */
#pragma once

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <graphics/matrix4.h>
#include <util/platform.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define VFX_RAD(deg) ((float)(deg) * (float)M_PI / 180.0f)

/* Loads an effect from the module data folder (logs on failure). Call inside graphics. */
gs_effect_t *vfx_load_effect(const char *file);

/*
 * Renders the filter's input (the parent source with all earlier filters) into tr at cx x cy
 * and returns the texture, or NULL. Must be called from video_render of a filter. If this
 * returns NULL the caller should simply return (nothing is drawn this frame).
 */
gs_texture_t *vfx_render_input(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy);

/* Same, with a transparent border of pad pixels on each side (texture is cx+2pad x cy+2pad).
 * Used for 3D drawing so the quad edges get smoothed by bilinear filtering. */
gs_texture_t *vfx_render_input_padded(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy, uint32_t pad);

/* 3D placement of a cx x cy quad. Angles in degrees, offsets in pixels.
 * pivot_z moves the quad along its own normal before rotation (cube faces). */
struct vfx_xform {
	float pitch, yaw, roll;
	float x, y, z;
	float pivot_z;
	float scale;
};

static inline void vfx_xform_reset(struct vfx_xform *xf)
{
	memset(xf, 0, sizeof(*xf));
	xf->scale = 1.0f;
}

/* Sets a perspective projection for a cx x cy target. Returns the camera distance at which a
 * cx x cy quad exactly fills the view. Pair with vfx_perspective_end. */
float vfx_perspective_begin(uint32_t cx, uint32_t cy, float fov_deg);
void vfx_perspective_end(void);

/* Draws tex (cx+2pad x cy+2pad) as a 3D quad; call inside an effect loop. */
void vfx_draw_sprite_3d(gs_texture_t *tex, uint32_t cx, uint32_t cy, uint32_t pad, float d,
			const struct vfx_xform *xf);

/* True if the front side of the quad faces the camera */
bool vfx_xform_facing(const struct vfx_xform *xf, float d);

/* Draws tex at 0,0 with size cx x cy using the default effect and premultiplied blending. */
void vfx_draw_texture(gs_texture_t *tex, uint32_t cx, uint32_t cy);

/* Easing helpers, t in [0,1] */
static inline float vfx_clamp01(float t)
{
	return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
}

float vfx_ease(int type, float t);

/* Adds an easing combo box with the given key */
obs_property_t *vfx_add_easing_list(obs_properties_t *props, const char *key);

enum vfx_easing {
	VFX_EASE_LINEAR,
	VFX_EASE_IN_OUT_CUBIC,
	VFX_EASE_OUT_CUBIC,
	VFX_EASE_IN_OUT_SINE,
	VFX_EASE_OUT_BACK,
	VFX_EASE_IN_OUT_EXPO,
	VFX_EASE_OUT_BOUNCE,
};

/* Color from obs int property (ABGR as stored by OBS color picker) to vec4 0..1 */
static inline void vfx_color_from_int(struct vec4 *v, long long c)
{
	vec4_from_rgba(v, (uint32_t)c);
}
