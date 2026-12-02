#include "vfx-common.h"

static gs_texture_t *vfx_render_input_begun(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy,
					    uint32_t pad);

gs_effect_t *vfx_load_effect(const char *file)
{
	char *path = obs_module_file(file);
	char *errors = NULL;
	gs_effect_t *effect = path ? gs_effect_create_from_file(path, &errors) : NULL;

	if (!effect)
		blog(LOG_ERROR, "[myobs-vfx] could not load %s: %s", file, errors ? errors : "(file missing)");
	bfree(errors);
	bfree(path);
	return effect;
}

gs_texture_t *vfx_render_input(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy)
{
	return vfx_render_input_padded(filter, tr, cx, cy, 0);
}

/* ---- scratch render targets --------------------------------------------------------- */

struct scratch_entry {
	gs_texrender_t *tr;
	enum gs_color_format format;
	enum gs_zstencil_format zs;
	uint32_t cx, cy;
	bool in_use;
	uint64_t frame;   /* video frame time it was taken in */
	uint64_t used_ns; /* last time it was given back */
};

#define SCRATCH_MAX 64
#define SCRATCH_IDLE_NS 3000000000ULL

/* graphics thread only (render + the tick callback below) */
static struct scratch_entry scratch[SCRATCH_MAX];
static size_t scratch_num;
static bool scratch_tick_added;

static void scratch_trim(void *param, float seconds)
{
	UNUSED_PARAMETER(param);
	UNUSED_PARAMETER(seconds);
	if (!scratch_num)
		return;
	const uint64_t now = os_gettime_ns();
	bool any = false;
	for (size_t i = 0; i < scratch_num; i++)
		if (!scratch[i].in_use && now - scratch[i].used_ns > SCRATCH_IDLE_NS)
			any = true;
	if (!any)
		return;
	obs_enter_graphics();
	for (size_t i = scratch_num; i > 0; i--) {
		struct scratch_entry *e = &scratch[i - 1];
		if (!e->in_use && now - e->used_ns > SCRATCH_IDLE_NS) {
			gs_texrender_destroy(e->tr);
			*e = scratch[--scratch_num];
		}
	}
	obs_leave_graphics();
}

gs_texrender_t *vfx_scratch_get(enum gs_color_format format, enum gs_zstencil_format zs, uint32_t cx, uint32_t cy)
{
	const uint64_t frame = obs_get_video_frame_time();
	if (!scratch_tick_added) {
		obs_add_tick_callback(scratch_trim, NULL);
		scratch_tick_added = true;
	}
	struct scratch_entry *found = NULL;
	for (size_t i = 0; i < scratch_num; i++) {
		struct scratch_entry *e = &scratch[i];
		/* taken in an earlier frame and never given back: a missed vfx_scratch_put, reclaim it */
		if (e->in_use && e->frame != frame)
			e->in_use = false;
		if (!e->in_use && e->format == format && e->zs == zs && e->cx == cx && e->cy == cy) {
			found = e;
			break;
		}
	}
	if (!found) {
		if (scratch_num == SCRATCH_MAX)
			return NULL;
		found = &scratch[scratch_num++];
		found->tr = gs_texrender_create(format, zs);
		found->format = format;
		found->zs = zs;
		found->cx = cx;
		found->cy = cy;
	}
	found->in_use = true;
	found->frame = frame;
	gs_texrender_reset(found->tr);
	return found->tr;
}

void vfx_scratch_put(gs_texrender_t *tr)
{
	if (!tr)
		return;
	for (size_t i = 0; i < scratch_num; i++) {
		if (scratch[i].tr == tr) {
			scratch[i].in_use = false;
			scratch[i].used_ns = os_gettime_ns();
			return;
		}
	}
}

void vfx_scratch_free_all(void)
{
	if (scratch_tick_added) {
		obs_remove_tick_callback(scratch_trim, NULL);
		scratch_tick_added = false;
	}
	obs_enter_graphics();
	for (size_t i = 0; i < scratch_num; i++)
		gs_texrender_destroy(scratch[i].tr);
	obs_leave_graphics();
	scratch_num = 0;
}

gs_texture_t *vfx_render_input_scratch(obs_source_t *filter, gs_texrender_t **tr, uint32_t cx, uint32_t cy,
				       uint32_t pad)
{
	*tr = NULL;
	if (!cx || !cy)
		return NULL;
	/* the earlier filters render inside process_filter_begin, before the target is taken */
	if (!obs_source_process_filter_begin(filter, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return NULL;
	*tr = vfx_scratch_get(GS_RGBA, GS_ZS_NONE, cx + 2 * pad, cy + 2 * pad);
	if (!*tr) {
		obs_source_process_filter_end(filter, obs_get_base_effect(OBS_EFFECT_DEFAULT), 0, 0);
		return NULL;
	}
	gs_texture_t *tex = vfx_render_input_begun(filter, *tr, cx, cy, pad);
	if (!tex) {
		vfx_scratch_put(*tr);
		*tr = NULL;
	}
	return tex;
}

void vfx_texrender_release(gs_texrender_t **tr, enum gs_zstencil_format zs)
{
	if (!*tr)
		return;
	enum gs_color_format format = gs_texrender_get_format(*tr);
	gs_texrender_destroy(*tr);
	*tr = gs_texrender_create(format, zs);
}

gs_texture_t *vfx_render_input_padded(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy, uint32_t pad)
{
	if (!cx || !cy)
		return NULL;
	if (!obs_source_process_filter_begin(filter, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return NULL;
	return vfx_render_input_begun(filter, tr, cx, cy, pad);
}

static gs_texture_t *vfx_render_input_begun(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy,
					    uint32_t pad)
{
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);

	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, cx + 2 * pad, cy + 2 * pad)) {
		/* the frame begun above still has to be ended */
		obs_source_process_filter_end(filter, def, cx, cy);
		return NULL;
	}

	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(-(float)pad, (float)(cx + pad), -(float)pad, (float)(cy + pad), -100.0f, 100.0f);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	obs_source_process_filter_end(filter, def, cx, cy);
	gs_blend_state_pop();

	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

void vfx_draw_texture(gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), tex);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
}

float vfx_perspective_begin(uint32_t cx, uint32_t cy, float fov_deg)
{
	if (fov_deg < 1.0f)
		fov_deg = 1.0f;
	const float d = ((float)cy * 0.5f) / tanf(VFX_RAD(fov_deg) * 0.5f);
	gs_projection_push();
	gs_perspective(fov_deg, (float)cx / (float)cy, 1.0f, d * 50.0f + 10000.0f);
	gs_matrix_push();
	gs_matrix_identity();
	return d;
}

void vfx_perspective_end(void)
{
	gs_matrix_pop();
	gs_projection_pop();
}

static void rot_x(struct vec3 *v, float a)
{
	float c = cosf(a), s = sinf(a), y = v->y, z = v->z;
	v->y = y * c - z * s;
	v->z = y * s + z * c;
}

static void rot_y(struct vec3 *v, float a)
{
	float c = cosf(a), s = sinf(a), x = v->x, z = v->z;
	v->x = x * c + z * s;
	v->z = -x * s + z * c;
}

static void rot_z(struct vec3 *v, float a)
{
	float c = cosf(a), s = sinf(a), x = v->x, y = v->y;
	v->x = x * c - y * s;
	v->y = x * s + y * c;
}

static void apply_rot(const struct vfx_xform *xf, struct vec3 *v)
{
	rot_z(v, VFX_RAD(xf->roll));
	rot_x(v, VFX_RAD(xf->pitch));
	rot_y(v, VFX_RAD(xf->yaw));
}

bool vfx_xform_facing(const struct vfx_xform *xf, float d)
{
	/* quad normal pointing to the camera, and the quad center in camera space */
	struct vec3 n, c;
	vec3_set(&n, 0.0f, 0.0f, -1.0f);
	vec3_set(&c, 0.0f, 0.0f, xf->pivot_z);
	apply_rot(xf, &n);
	apply_rot(xf, &c);
	c.x += xf->x;
	c.y += xf->y;
	c.z += d + xf->z;
	return vec3_dot(&n, &c) < 0.0f;
}

void vfx_draw_sprite_3d(gs_texture_t *tex, uint32_t cx, uint32_t cy, uint32_t pad, float d,
			const struct vfx_xform *xf)
{
	/* gs_matrix_* calls apply to the vertex in reverse order (last call first) */
	gs_matrix_push();
	gs_matrix_identity();
	/* the D3D11 device negates view Z (right-handed); flip it back so +Z points away from
	 * the camera, which is what the perspective math here assumes */
	gs_matrix_scale3f(1.0f, 1.0f, -1.0f);
	gs_matrix_translate3f(xf->x, xf->y, d + xf->z);
	gs_matrix_rotaa4f(0.0f, 1.0f, 0.0f, VFX_RAD(xf->yaw));
	gs_matrix_rotaa4f(1.0f, 0.0f, 0.0f, VFX_RAD(xf->pitch));
	gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, VFX_RAD(xf->roll));
	gs_matrix_translate3f(0.0f, 0.0f, xf->pivot_z);
	gs_matrix_scale3f(xf->scale, xf->scale, 1.0f);
	gs_matrix_translate3f(-(float)cx * 0.5f - (float)pad, -(float)cy * 0.5f - (float)pad, 0.0f);
	gs_draw_sprite(tex, 0, cx + 2 * pad, cy + 2 * pad);
	gs_matrix_pop();
}

static float ease_out_bounce(float t)
{
	const float n1 = 7.5625f, d1 = 2.75f;
	if (t < 1.0f / d1)
		return n1 * t * t;
	if (t < 2.0f / d1) {
		t -= 1.5f / d1;
		return n1 * t * t + 0.75f;
	}
	if (t < 2.5f / d1) {
		t -= 2.25f / d1;
		return n1 * t * t + 0.9375f;
	}
	t -= 2.625f / d1;
	return n1 * t * t + 0.984375f;
}

float vfx_ease(int type, float t)
{
	t = vfx_clamp01(t);
	switch (type) {
	case VFX_EASE_IN_OUT_CUBIC:
		return t < 0.5f ? 4.0f * t * t * t : 1.0f - powf(-2.0f * t + 2.0f, 3.0f) * 0.5f;
	case VFX_EASE_OUT_CUBIC:
		return 1.0f - powf(1.0f - t, 3.0f);
	case VFX_EASE_IN_OUT_SINE:
		return -(cosf((float)M_PI * t) - 1.0f) * 0.5f;
	case VFX_EASE_OUT_BACK: {
		const float c1 = 1.70158f, c3 = c1 + 1.0f;
		return 1.0f + c3 * powf(t - 1.0f, 3.0f) + c1 * powf(t - 1.0f, 2.0f);
	}
	case VFX_EASE_IN_OUT_EXPO:
		if (t <= 0.0f || t >= 1.0f)
			return t;
		return t < 0.5f ? powf(2.0f, 20.0f * t - 10.0f) * 0.5f : (2.0f - powf(2.0f, -20.0f * t + 10.0f)) * 0.5f;
	case VFX_EASE_OUT_BOUNCE:
		return ease_out_bounce(t);
	default:
		return t;
	}
}

obs_property_t *vfx_add_easing_list(obs_properties_t *props, const char *key)
{
	obs_property_t *p = obs_properties_add_list(props, key, obs_module_text("Easing"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Easing.Linear"), VFX_EASE_LINEAR);
	obs_property_list_add_int(p, obs_module_text("Easing.InOutCubic"), VFX_EASE_IN_OUT_CUBIC);
	obs_property_list_add_int(p, obs_module_text("Easing.OutCubic"), VFX_EASE_OUT_CUBIC);
	obs_property_list_add_int(p, obs_module_text("Easing.InOutSine"), VFX_EASE_IN_OUT_SINE);
	obs_property_list_add_int(p, obs_module_text("Easing.OutBack"), VFX_EASE_OUT_BACK);
	obs_property_list_add_int(p, obs_module_text("Easing.InOutExpo"), VFX_EASE_IN_OUT_EXPO);
	obs_property_list_add_int(p, obs_module_text("Easing.OutBounce"), VFX_EASE_OUT_BOUNCE);
	return p;
}
