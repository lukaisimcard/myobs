/*
 * myobs 3D transitions: Cube, Card flip and Zoom through.
 *
 * Both scenes are drawn as 3D quads with a perspective projection into a
 * texture of the transition size, which is then drawn normally (so the
 * transition works in previews, projectors and nested scenes).
 */

#include "vfx-common.h"

enum t3_kind { T3_CUBE, T3_FLIP, T3_ZOOM };

#define PAD 2

struct t3_transition {
	obs_source_t *source;
	enum t3_kind kind;
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_opacity, *p_shade;
	gs_texrender_t *tr;

	int direction; /* 0 left, 1 right, 2 up, 3 down */
	int easing;
	float fov;
	float depth;  /* how far the camera pulls back mid transition, 0..1 */
	float shading;
	struct vec4 bg;
};

static const char *cube_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("CubeTransition");
}

static const char *flip_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("FlipTransition");
}

static const char *zoom_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("ZoomThroughTransition");
}

static void t3_update(void *data, obs_data_t *s)
{
	struct t3_transition *t = data;
	t->direction = (int)obs_data_get_int(s, "direction");
	t->easing = (int)obs_data_get_int(s, "easing");
	t->fov = (float)obs_data_get_double(s, "fov");
	t->depth = (float)obs_data_get_double(s, "depth") / 100.0f;
	t->shading = (float)obs_data_get_double(s, "shading") / 100.0f;
	vfx_color_from_int(&t->bg, obs_data_get_int(s, "background"));
	/* the background is drawn premultiplied */
	t->bg.x *= t->bg.w;
	t->bg.y *= t->bg.w;
	t->bg.z *= t->bg.w;
}

static void t3_destroy(void *data)
{
	struct t3_transition *t = data;
	obs_enter_graphics();
	gs_effect_destroy(t->effect);
	gs_texrender_destroy(t->tr);
	obs_leave_graphics();
	bfree(t);
}

static void *t3_create(enum t3_kind kind, obs_data_t *settings, obs_source_t *source)
{
	struct t3_transition *t = bzalloc(sizeof(*t));
	t->source = source;
	t->kind = kind;

	obs_enter_graphics();
	t->effect = vfx_load_effect("quad3d.effect");
	t->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (t->effect) {
		t->p_image = gs_effect_get_param_by_name(t->effect, "image");
		t->p_opacity = gs_effect_get_param_by_name(t->effect, "opacity");
		t->p_shade = gs_effect_get_param_by_name(t->effect, "shade");
	}
	obs_leave_graphics();

	if (!t->effect) {
		t3_destroy(t);
		return NULL;
	}
	t3_update(t, settings);
	return t;
}

static void *cube_create(obs_data_t *s, obs_source_t *src)
{
	return t3_create(T3_CUBE, s, src);
}

static void *flip_create(obs_data_t *s, obs_source_t *src)
{
	return t3_create(T3_FLIP, s, src);
}

static void *zoom_create(obs_data_t *s, obs_source_t *src)
{
	return t3_create(T3_ZOOM, s, src);
}

/* Draws one quad if it faces the camera (or always, if force) */
static void quad(struct t3_transition *t, gs_texture_t *tex, uint32_t cx, uint32_t cy, float d,
		 const struct vfx_xform *xf, float opacity, float shade, bool force)
{
	if (!tex || opacity <= 0.001f)
		return;
	if (!force && !vfx_xform_facing(xf, d))
		return;

	gs_effect_set_texture(t->p_image, tex);
	gs_effect_set_float(t->p_opacity, opacity);
	gs_effect_set_float(t->p_shade, shade);
	while (gs_effect_loop(t->effect, "Draw"))
		vfx_draw_sprite_3d(tex, cx, cy, 0, d, xf);
}

/* Face shading: 1 when facing the camera, darker when turned away */
static float face_shade(struct t3_transition *t, float angle_deg)
{
	const float c = fabsf(cosf(VFX_RAD(angle_deg)));
	return 1.0f - t->shading * (1.0f - c);
}

static void render_cube(struct t3_transition *t, gs_texture_t *a, gs_texture_t *b, float e, uint32_t cx,
			uint32_t cy, float d)
{
	const bool vertical = t->direction >= 2;
	const float sign = (t->direction == 0 || t->direction == 3) ? 1.0f : -1.0f;
	const float half = (vertical ? (float)cy : (float)cx) * 0.5f;
	const float angle = e * 90.0f;
	const float pull = sinf(e * (float)M_PI) * t->depth * half * 2.0f;

	struct vfx_xform fa, fb;
	vfx_xform_reset(&fa);
	vfx_xform_reset(&fb);
	fa.pivot_z = fb.pivot_z = -half;
	fa.z = fb.z = half + pull;

	if (vertical) {
		fa.pitch = sign * angle;
		fb.pitch = sign * (angle - 90.0f);
	} else {
		fa.yaw = sign * angle;
		fb.yaw = sign * (angle - 90.0f);
	}

	quad(t, a, cx, cy, d, &fa, 1.0f, face_shade(t, angle), false);
	quad(t, b, cx, cy, d, &fb, 1.0f, face_shade(t, angle - 90.0f), false);
}

static void render_flip(struct t3_transition *t, gs_texture_t *a, gs_texture_t *b, float e, uint32_t cx,
			uint32_t cy, float d)
{
	const bool vertical = t->direction >= 2;
	const float sign = (t->direction == 0 || t->direction == 3) ? 1.0f : -1.0f;
	const float angle = e * 180.0f;
	const float size = vertical ? (float)cy : (float)cx;

	struct vfx_xform xf;
	vfx_xform_reset(&xf);
	xf.z = sinf(e * (float)M_PI) * t->depth * size;

	/* front side: A, back side: B (turned 180 so it is not mirrored) */
	struct vfx_xform back = xf;
	if (vertical) {
		xf.pitch = sign * angle;
		back.pitch = sign * (angle - 180.0f);
	} else {
		xf.yaw = sign * angle;
		back.yaw = sign * (angle - 180.0f);
	}

	if (angle < 90.0f)
		quad(t, a, cx, cy, d, &xf, 1.0f, face_shade(t, angle), true);
	else
		quad(t, b, cx, cy, d, &back, 1.0f, face_shade(t, angle), true);
}

static float smooth01(float a, float b, float x)
{
	float t = vfx_clamp01((x - a) / (b - a));
	return t * t * (3.0f - 2.0f * t);
}

static void render_zoom(struct t3_transition *t, gs_texture_t *a, gs_texture_t *b, float e, uint32_t cx,
			uint32_t cy, float d)
{
	UNUSED_PARAMETER(cy);
	struct vfx_xform fa, fb;
	vfx_xform_reset(&fa);
	vfx_xform_reset(&fb);

	/* A flies through the camera, B arrives from far away */
	fa.z = -e * d * 0.92f;
	fb.z = (1.0f - e) * d * (1.0f + t->depth * 6.0f);

	const float tilt = (t->direction == 1 || t->direction == 3) ? -1.0f : 1.0f;
	fa.roll = tilt * e * 25.0f * t->depth;
	fb.roll = -tilt * (1.0f - e) * 25.0f * t->depth;

	const float oa = 1.0f - smooth01(0.35f, 0.75f, e);
	const float ob = smooth01(0.15f, 0.6f, e);

	quad(t, b, cx, cy, d, &fb, ob, 1.0f, true);
	quad(t, a, cx, cy, d, &fa, oa, 1.0f, true);
}

static void t3_callback(void *data, gs_texture_t *a, gs_texture_t *b, float tt, uint32_t cx, uint32_t cy)
{
	struct t3_transition *t = data;
	if (!cx || !cy)
		return;

	const float e = vfx_ease(t->easing, tt);

	gs_texrender_reset(t->tr);
	if (!gs_texrender_begin(t->tr, cx, cy))
		return;

	gs_clear(GS_CLEAR_COLOR, &t->bg, 0.0f, 0);
	const float d = vfx_perspective_begin(cx, cy, t->fov);

	const enum gs_cull_mode cull = gs_get_cull_mode();
	gs_set_cull_mode(GS_NEITHER);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	switch (t->kind) {
	case T3_CUBE:
		render_cube(t, a, b, e, cx, cy, d);
		break;
	case T3_FLIP:
		render_flip(t, a, b, e, cx, cy, d);
		break;
	case T3_ZOOM:
		render_zoom(t, a, b, e, cx, cy, d);
		break;
	}

	gs_blend_state_pop();
	gs_set_cull_mode(cull);
	vfx_perspective_end();
	gs_texrender_end(t->tr);

	/* the transition draws with premultiplied blending already set by libobs */
	gs_texture_t *out = gs_texrender_get_texture(t->tr);
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), out);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(out, 0, cx, cy);
}

static void t3_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct t3_transition *t = data;
	obs_transition_video_render(t->source, t3_callback);
}

static float mix_a(void *data, float t)
{
	UNUSED_PARAMETER(data);
	return 1.0f - vfx_ease(VFX_EASE_IN_OUT_SINE, t);
}

static float mix_b(void *data, float t)
{
	UNUSED_PARAMETER(data);
	return vfx_ease(VFX_EASE_IN_OUT_SINE, t);
}

static bool t3_audio_render(void *data, uint64_t *ts_out, struct obs_source_audio_mix *audio, uint32_t mixers,
			    size_t channels, size_t sample_rate)
{
	struct t3_transition *t = data;
	return obs_transition_audio_render(t->source, ts_out, audio, mixers, channels, sample_rate, mix_a, mix_b);
}

static enum gs_color_space t3_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);
	struct t3_transition *t = data;
	return obs_transition_video_get_color_space(t->source);
}

static obs_properties_t *t3_properties_common(enum t3_kind kind)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, "direction", obs_module_text("Direction"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	if (kind == T3_ZOOM) {
		obs_property_list_add_int(p, obs_module_text("Zoom.TiltLeft"), 0);
		obs_property_list_add_int(p, obs_module_text("Zoom.TiltRight"), 1);
	} else {
		obs_property_list_add_int(p, obs_module_text("Direction.Left"), 0);
		obs_property_list_add_int(p, obs_module_text("Direction.Right"), 1);
		obs_property_list_add_int(p, obs_module_text("Direction.Up"), 2);
		obs_property_list_add_int(p, obs_module_text("Direction.Down"), 3);
	}

	vfx_add_easing_list(props, "easing");
	p = obs_properties_add_float_slider(props, "fov", obs_module_text("T3D.Fov"), 10.0, 120.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(props, "depth", obs_module_text(kind == T3_ZOOM ? "Zoom.Tilt" : "Depth"),
					    0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	if (kind != T3_ZOOM) {
		p = obs_properties_add_float_slider(props, "shading", obs_module_text("Shading"), 0.0, 100.0, 1.0);
		obs_property_float_set_suffix(p, "%");
	}
	obs_properties_add_color_alpha(props, "background", obs_module_text("Background"));
	return props;
}

static obs_properties_t *cube_props(void *d)
{
	UNUSED_PARAMETER(d);
	return t3_properties_common(T3_CUBE);
}

static obs_properties_t *flip_props(void *d)
{
	UNUSED_PARAMETER(d);
	return t3_properties_common(T3_FLIP);
}

static obs_properties_t *zoom_props(void *d)
{
	UNUSED_PARAMETER(d);
	return t3_properties_common(T3_ZOOM);
}

static void t3_defaults_common(obs_data_t *s)
{
	obs_data_set_default_int(s, "direction", 0);
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_CUBIC);
	obs_data_set_default_double(s, "fov", 45.0);
	obs_data_set_default_double(s, "shading", 50.0);
	obs_data_set_default_int(s, "background", 0xFF000000);
}

static void cube_defaults(obs_data_t *s)
{
	t3_defaults_common(s);
	obs_data_set_default_double(s, "depth", 40.0);
}

static void flip_defaults(obs_data_t *s)
{
	t3_defaults_common(s);
	obs_data_set_default_double(s, "depth", 30.0);
}

static void zoom_defaults(obs_data_t *s)
{
	t3_defaults_common(s);
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_EXPO);
	obs_data_set_default_double(s, "depth", 30.0);
}

#define T3_INFO(var, id_str, name_fn, create_fn, props_fn, defaults_fn) \
	struct obs_source_info var = {                                   \
		.id = id_str,                                            \
		.type = OBS_SOURCE_TYPE_TRANSITION,                      \
		.get_name = name_fn,                                     \
		.create = create_fn,                                     \
		.destroy = t3_destroy,                                   \
		.update = t3_update,                                     \
		.video_render = t3_video_render,                         \
		.audio_render = t3_audio_render,                         \
		.get_properties = props_fn,                              \
		.get_defaults = defaults_fn,                             \
		.video_get_color_space = t3_color_space,                 \
	}

T3_INFO(myobs_cube_transition, "myobs_cube_transition", cube_name, cube_create, cube_props, cube_defaults);
T3_INFO(myobs_flip_transition, "myobs_flip_transition", flip_name, flip_create, flip_props, flip_defaults);
T3_INFO(myobs_zoom_transition, "myobs_zoom_transition", zoom_name, zoom_create, zoom_props, zoom_defaults);
