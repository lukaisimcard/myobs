/*
 * myobs Advanced Mask filter.
 *
 * Mask types:
 *   - Shape: rectangle, rounded rectangle, circle, ellipse, star, heart, polygon. Position, size,
 *     scale and rotation are plain numeric settings, so Move Value can animate them.
 *   - Gradient: linear (angle) or radial (around the shape position), with position and width.
 *   - Source: alpha / luma / one color channel of another source, with threshold and softness.
 *   - Image: the same from an image file.
 * All masks have feather (shapes), invert and an "outside opacity".
 * Modes: cut the source with the mask, or apply brightness / contrast / saturation / hue / blur
 * only inside the mask. "Show mask" displays the mask itself for setting it up.
 */

#include "vfx-common.h"
#include <graphics/image-file.h>
#include <util/threading.h>

enum am_type {
	AM_SHAPE,
	AM_GRADIENT,
	AM_SOURCE,
	AM_IMAGE,
};

enum am_shape {
	AMS_RECT,
	AMS_ROUNDED,
	AMS_CIRCLE,
	AMS_ELLIPSE,
	AMS_STAR,
	AMS_HEART,
	AMS_POLYGON,
};

struct advmask {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_texrender_t *tr_mask;

	int type, shape, mode;
	float x, y, w, h, scale, rot, corner, inner, feather;
	int points;
	int grad_type;
	float grad_angle, grad_pos, grad_width;
	int channel;
	float threshold, softness;
	bool invert, show_mask;
	float outside;
	float brightness, contrast, saturation, hue, blur;

	/* source mask */
	pthread_mutex_t mutex;
	char *src_name;
	obs_weak_source_t *src;
	obs_source_t *showing; /* the source we hold showing (inc_showing) */

	/* image mask */
	char *img_path;
	gs_image_file_ex_t img;
	bool img_loaded;
	bool img_dirty;
};

static const char *am_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("AdvancedMask");
}

static void release_showing(struct advmask *f)
{
	if (f->showing) {
		obs_source_dec_showing(f->showing);
		obs_source_release(f->showing);
		f->showing = NULL;
	}
}

static void am_update(void *data, obs_data_t *s)
{
	struct advmask *f = data;
	f->type = (int)obs_data_get_int(s, "mask_type");
	f->shape = (int)obs_data_get_int(s, "shape");
	f->mode = (int)obs_data_get_int(s, "mode");
	f->x = (float)obs_data_get_double(s, "shape_x") / 100.0f;
	f->y = (float)obs_data_get_double(s, "shape_y") / 100.0f;
	f->w = (float)obs_data_get_double(s, "shape_w") / 100.0f;
	f->h = (float)obs_data_get_double(s, "shape_h") / 100.0f;
	f->scale = (float)obs_data_get_double(s, "shape_scale") / 100.0f;
	f->rot = (float)obs_data_get_double(s, "shape_rot");
	f->corner = (float)obs_data_get_double(s, "corner");
	f->points = (int)obs_data_get_int(s, "points");
	f->inner = (float)obs_data_get_double(s, "star_inner") / 100.0f;
	f->feather = (float)obs_data_get_double(s, "feather");
	f->grad_type = (int)obs_data_get_int(s, "grad_type");
	f->grad_angle = (float)obs_data_get_double(s, "grad_angle");
	f->grad_pos = (float)obs_data_get_double(s, "grad_pos") / 100.0f;
	f->grad_width = (float)obs_data_get_double(s, "grad_width") / 100.0f;
	f->channel = (int)obs_data_get_int(s, "channel");
	f->threshold = (float)obs_data_get_double(s, "threshold") / 100.0f;
	f->softness = (float)obs_data_get_double(s, "softness") / 100.0f;
	f->invert = obs_data_get_bool(s, "invert");
	f->show_mask = obs_data_get_bool(s, "show_mask");
	f->outside = (float)obs_data_get_double(s, "outside") / 100.0f;
	f->brightness = (float)obs_data_get_double(s, "brightness") / 100.0f;
	f->contrast = (float)obs_data_get_double(s, "contrast") / 100.0f;
	f->saturation = (float)obs_data_get_double(s, "saturation") / 100.0f;
	f->hue = (float)obs_data_get_double(s, "hue");
	f->blur = (float)obs_data_get_double(s, "blur");

	const char *name = obs_data_get_string(s, "mask_source");
	pthread_mutex_lock(&f->mutex);
	if (!f->src_name || strcmp(f->src_name, name) != 0) {
		bfree(f->src_name);
		f->src_name = bstrdup(name);
		obs_weak_source_release(f->src);
		f->src = NULL;
	}
	pthread_mutex_unlock(&f->mutex);

	const char *path = obs_data_get_string(s, "mask_image");
	if (!f->img_path || strcmp(f->img_path, path) != 0) {
		bfree(f->img_path);
		f->img_path = bstrdup(path);
		f->img_dirty = true;
	}
}

static void free_image(struct advmask *f)
{
	if (f->img_loaded) {
		obs_enter_graphics();
		gs_image_file_ex_free(&f->img);
		obs_leave_graphics();
		f->img_loaded = false;
	}
}

static void am_destroy(void *data)
{
	struct advmask *f = data;
	release_showing(f);
	obs_weak_source_release(f->src);
	bfree(f->src_name);
	free_image(f);
	bfree(f->img_path);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->tr_mask);
	obs_leave_graphics();
	pthread_mutex_destroy(&f->mutex);
	bfree(f);
}

static void *am_create(obs_data_t *settings, obs_source_t *context)
{
	struct advmask *f = bzalloc(sizeof(*f));
	f->context = context;
	pthread_mutex_init_value(&f->mutex);
	pthread_mutex_init(&f->mutex, NULL);
	obs_enter_graphics();
	f->effect = vfx_load_effect("advmask.effect");
	f->tr_mask = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	if (!f->effect) {
		am_destroy(f);
		return NULL;
	}
	am_update(f, settings);
	return f;
}

/* strong ref to the mask source (resolved by name), or NULL */
static obs_source_t *get_mask_source(struct advmask *f)
{
	obs_source_t *src = NULL;
	pthread_mutex_lock(&f->mutex);
	if (f->src)
		src = obs_weak_source_get_source(f->src);
	if (!src && f->src_name && *f->src_name) {
		src = obs_get_source_by_name(f->src_name);
		obs_source_t *parent = obs_filter_get_parent(f->context);
		if (src && src == parent) {
			obs_source_release(src);
			src = NULL;
		}
		if (src) {
			obs_weak_source_release(f->src);
			f->src = obs_source_get_weak_source(src);
		}
	}
	pthread_mutex_unlock(&f->mutex);
	return src;
}

static void am_tick(void *data, float seconds)
{
	struct advmask *f = data;

	/* keep the mask source "showing" so it renders/updates even when not in a scene */
	obs_source_t *want = f->type == AM_SOURCE ? get_mask_source(f) : NULL;
	if (want != f->showing) {
		release_showing(f);
		if (want) {
			obs_source_inc_showing(want);
			f->showing = want;
			want = NULL;
		}
	}
	obs_source_release(want);

	if (f->img_dirty) {
		f->img_dirty = false;
		free_image(f);
		if (f->img_path && *f->img_path) {
			gs_image_file_ex_init(&f->img, f->img_path, GS_IMAGE_ALPHA_PREMULTIPLY);
			obs_enter_graphics();
			gs_image_file_ex_init_texture(&f->img);
			obs_leave_graphics();
			f->img_loaded = f->img.loaded;
			if (!f->img_loaded)
				gs_image_file_ex_free(&f->img);
		}
	}
	if (f->img_loaded && f->type == AM_IMAGE) {
		const uint64_t ns = (uint64_t)((double)seconds * 1e9);
		if (gs_image_file_ex_tick(&f->img, ns)) {
			obs_enter_graphics();
			gs_image_file_ex_update_texture(&f->img);
			obs_leave_graphics();
		}
	}
}

static gs_texture_t *render_mask_source(struct advmask *f)
{
	obs_source_t *src = f->showing ? obs_source_get_ref(f->showing) : NULL;
	if (!src)
		return NULL;
	const uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	gs_texture_t *tex = NULL;
	if (w && h) {
		gs_texrender_reset(f->tr_mask);
		if (gs_texrender_begin(f->tr_mask, w, h)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE,
						   GS_BLEND_INVSRCALPHA);
			obs_source_video_render(src);
			gs_blend_state_pop();
			gs_texrender_end(f->tr_mask);
			tex = gs_texrender_get_texture(f->tr_mask);
		}
	}
	obs_source_release(src);
	return tex;
}

static void am_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct advmask *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	/* render the mask texture before starting the filter frame */
	gs_texture_t *mask = NULL;
	int type = f->type;
	if (type == AM_SOURCE)
		mask = render_mask_source(f);
	else if (type == AM_IMAGE && f->img_loaded)
		mask = f->img.texture;
	if ((type == AM_SOURCE || type == AM_IMAGE) && !mask) {
		/* no mask yet: show the source unchanged */
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	gs_effect_t *e = f->effect;
	struct vec2 v;
#define SETF(n, val) gs_effect_set_float(gs_effect_get_param_by_name(e, n), (val))
#define SETI(n, val) gs_effect_set_int(gs_effect_get_param_by_name(e, n), (val))
#define SETB(n, val) gs_effect_set_bool(gs_effect_get_param_by_name(e, n), (val))
#define SETV2(n, a, b)                                                  \
	do {                                                            \
		vec2_set(&v, (a), (b));                                 \
		gs_effect_set_vec2(gs_effect_get_param_by_name(e, n), &v); \
	} while (0)

	SETV2("size", (float)cx, (float)cy);
	SETI("mask_type", type == AM_IMAGE ? 2 : type);
	SETI("shape", f->shape);
	SETV2("center", f->x * (float)cx, f->y * (float)cy);
	SETV2("half_size", f->w * (float)cx * 0.5f * f->scale, f->h * (float)cy * 0.5f * f->scale);
	SETF("rot", VFX_RAD(f->rot));
	SETF("corner", f->corner * f->scale);
	SETI("points", f->points);
	SETF("inner", f->inner);
	SETF("feather", f->feather);
	SETI("grad_type", f->grad_type);
	const float ga = VFX_RAD(f->grad_angle);
	SETV2("grad_dir", cosf(ga), sinf(ga));
	SETF("grad_pos", f->grad_pos);
	SETF("grad_width", f->grad_width);
	SETI("channel", f->channel);
	SETF("threshold", f->threshold);
	SETF("softness", f->softness);
	SETB("invert", f->invert);
	SETF("outside", f->outside);
	SETI("mode", f->mode);
	SETF("brightness", f->brightness);
	SETF("contrast", f->contrast);
	SETF("saturation", f->saturation);
	SETF("hue", VFX_RAD(f->hue));
	SETF("blur", f->blur);
	SETB("show_mask", f->show_mask);
	gs_eparam_t *pm = gs_effect_get_param_by_name(e, "mask_tex");
	gs_effect_set_texture(pm, mask);
#undef SETF
#undef SETI
#undef SETB
#undef SETV2

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, e, cx, cy);
	gs_blend_state_pop();
}

/* ------------------------------------------------------------------------- */
/* properties */

static bool add_source(void *param, obs_source_t *src)
{
	obs_property_t *p = param;
	if ((obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) == 0)
		return true;
	const char *n = obs_source_get_name(src);
	if (n && *n)
		obs_property_list_add_string(p, n, n);
	return true;
}

static void set_vis(obs_properties_t *props, const char *name, bool v)
{
	obs_property_t *p = obs_properties_get(props, name);
	if (p)
		obs_property_set_visible(p, v);
}

static bool layout_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int type = (int)obs_data_get_int(s, "mask_type");
	const int shape = (int)obs_data_get_int(s, "shape");
	const int mode = (int)obs_data_get_int(s, "mode");
	const int grad = (int)obs_data_get_int(s, "grad_type");
	const bool sh = type == AM_SHAPE, gr = type == AM_GRADIENT;
	const bool tex = type == AM_SOURCE || type == AM_IMAGE;

	set_vis(props, "shape", sh);
	set_vis(props, "shape_x", sh || (gr && grad == 1));
	set_vis(props, "shape_y", sh || (gr && grad == 1));
	set_vis(props, "shape_w", sh);
	set_vis(props, "shape_h", sh);
	set_vis(props, "shape_scale", sh);
	set_vis(props, "shape_rot", sh);
	set_vis(props, "corner", sh && shape == AMS_ROUNDED);
	set_vis(props, "points", sh && (shape == AMS_STAR || shape == AMS_POLYGON));
	set_vis(props, "star_inner", sh && shape == AMS_STAR);
	set_vis(props, "feather", sh);

	set_vis(props, "grad_type", gr);
	set_vis(props, "grad_angle", gr && grad == 0);
	set_vis(props, "grad_pos", gr);
	set_vis(props, "grad_width", gr);

	set_vis(props, "mask_source", type == AM_SOURCE);
	set_vis(props, "mask_image", type == AM_IMAGE);
	set_vis(props, "channel", tex);
	set_vis(props, "threshold", tex);
	set_vis(props, "softness", tex);

	set_vis(props, "outside", mode == 0);
	set_vis(props, "brightness", mode == 1);
	set_vis(props, "contrast", mode == 1);
	set_vis(props, "saturation", mode == 1);
	set_vis(props, "hue", mode == 1);
	set_vis(props, "blur", mode == 1);
	return true;
}

static obs_property_t *pct(obs_properties_t *props, const char *key, const char *label, double lo, double hi)
{
	obs_property_t *p = obs_properties_add_float_slider(props, key, obs_module_text(label), lo, hi, 0.1);
	obs_property_float_set_suffix(p, "%");
	return p;
}

static obs_properties_t *am_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, "mode", obs_module_text("AdvMask.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Mode.Mask"), 0);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Mode.Adjust"), 1);
	obs_property_set_modified_callback(p, layout_modified);

	p = obs_properties_add_list(props, "mask_type", obs_module_text("AdvMask.Type"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Type.Shape"), AM_SHAPE);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Type.Gradient"), AM_GRADIENT);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Type.Source"), AM_SOURCE);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Type.Image"), AM_IMAGE);
	obs_property_set_modified_callback(p, layout_modified);

	p = obs_properties_add_list(props, "shape", obs_module_text("AdvMask.Shape"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Shape.Rect"), AMS_RECT);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Shape.Rounded"), AMS_ROUNDED);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Shape.Circle"), AMS_CIRCLE);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Shape.Ellipse"), AMS_ELLIPSE);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Shape.Star"), AMS_STAR);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Shape.Heart"), AMS_HEART);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Shape.Polygon"), AMS_POLYGON);
	obs_property_set_modified_callback(p, layout_modified);

	pct(props, "shape_x", "AdvMask.X", -50.0, 150.0);
	pct(props, "shape_y", "AdvMask.Y", -50.0, 150.0);
	pct(props, "shape_w", "AdvMask.Width", 0.0, 200.0);
	pct(props, "shape_h", "AdvMask.Height", 0.0, 200.0);
	pct(props, "shape_scale", "AdvMask.Scale", 0.0, 400.0);
	p = obs_properties_add_float_slider(props, "shape_rot", obs_module_text("AdvMask.Rotation"), -360.0, 360.0,
					    0.5);
	obs_property_float_set_suffix(p, " deg");
	p = obs_properties_add_float_slider(props, "corner", obs_module_text("AdvMask.Corner"), 0.0, 500.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_int_slider(props, "points", obs_module_text("AdvMask.Points"), 3, 24, 1);
	pct(props, "star_inner", "AdvMask.StarInner", 5.0, 95.0);
	p = obs_properties_add_float_slider(props, "feather", obs_module_text("AdvMask.Feather"), 0.0, 300.0, 0.5);
	obs_property_float_set_suffix(p, " px");

	p = obs_properties_add_list(props, "grad_type", obs_module_text("AdvMask.GradType"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AdvMask.GradType.Linear"), 0);
	obs_property_list_add_int(p, obs_module_text("AdvMask.GradType.Radial"), 1);
	obs_property_set_modified_callback(p, layout_modified);
	p = obs_properties_add_float_slider(props, "grad_angle", obs_module_text("AdvMask.GradAngle"), -180.0, 180.0,
					    0.5);
	obs_property_float_set_suffix(p, " deg");
	pct(props, "grad_pos", "AdvMask.GradPos", -50.0, 150.0);
	pct(props, "grad_width", "AdvMask.GradWidth", 0.0, 100.0);

	p = obs_properties_add_list(props, "mask_source", obs_module_text("AdvMask.Source"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("AdvMask.None"), "");
	obs_enum_scenes(add_source, p);
	obs_enum_sources(add_source, p);
	obs_properties_add_path(props, "mask_image", obs_module_text("AdvMask.Image"), OBS_PATH_FILE,
				"Images (*.png *.jpg *.jpeg *.bmp *.tga *.gif *.webp);;All files (*.*)", NULL);
	p = obs_properties_add_list(props, "channel", obs_module_text("AdvMask.Channel"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Channel.Alpha"), 0);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Channel.Luma"), 1);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Channel.Red"), 2);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Channel.Green"), 3);
	obs_property_list_add_int(p, obs_module_text("AdvMask.Channel.Blue"), 4);
	pct(props, "threshold", "AdvMask.Threshold", 0.0, 100.0);
	pct(props, "softness", "AdvMask.Softness", 0.0, 100.0);

	obs_properties_add_bool(props, "invert", obs_module_text("AdvMask.Invert"));
	pct(props, "outside", "AdvMask.Outside", 0.0, 100.0);

	pct(props, "brightness", "AdvMask.Brightness", -100.0, 100.0);
	pct(props, "contrast", "AdvMask.Contrast", -100.0, 100.0);
	pct(props, "saturation", "AdvMask.Saturation", -100.0, 100.0);
	p = obs_properties_add_float_slider(props, "hue", obs_module_text("AdvMask.Hue"), -180.0, 180.0, 0.5);
	obs_property_float_set_suffix(p, " deg");
	p = obs_properties_add_float_slider(props, "blur", obs_module_text("AdvMask.Blur"), 0.0, 60.0, 0.5);
	obs_property_float_set_suffix(p, " px");

	obs_properties_add_bool(props, "show_mask", obs_module_text("AdvMask.ShowMask"));
	return props;
}

static void am_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "mode", 0);
	obs_data_set_default_int(s, "mask_type", AM_SHAPE);
	obs_data_set_default_int(s, "shape", AMS_ROUNDED);
	obs_data_set_default_double(s, "shape_x", 50.0);
	obs_data_set_default_double(s, "shape_y", 50.0);
	obs_data_set_default_double(s, "shape_w", 60.0);
	obs_data_set_default_double(s, "shape_h", 60.0);
	obs_data_set_default_double(s, "shape_scale", 100.0);
	obs_data_set_default_double(s, "shape_rot", 0.0);
	obs_data_set_default_double(s, "corner", 40.0);
	obs_data_set_default_int(s, "points", 5);
	obs_data_set_default_double(s, "star_inner", 45.0);
	obs_data_set_default_double(s, "feather", 2.0);
	obs_data_set_default_int(s, "grad_type", 0);
	obs_data_set_default_double(s, "grad_angle", 0.0);
	obs_data_set_default_double(s, "grad_pos", 50.0);
	obs_data_set_default_double(s, "grad_width", 30.0);
	obs_data_set_default_int(s, "channel", 0);
	obs_data_set_default_double(s, "threshold", 0.0);
	obs_data_set_default_double(s, "softness", 100.0);
	obs_data_set_default_bool(s, "invert", false);
	obs_data_set_default_double(s, "outside", 0.0);
	obs_data_set_default_double(s, "brightness", 0.0);
	obs_data_set_default_double(s, "contrast", 0.0);
	obs_data_set_default_double(s, "saturation", 0.0);
	obs_data_set_default_double(s, "hue", 0.0);
	obs_data_set_default_double(s, "blur", 0.0);
	obs_data_set_default_bool(s, "show_mask", false);
}

struct obs_source_info myobs_advmask_filter = {
	.id = "myobs_advmask_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = am_name,
	.create = am_create,
	.destroy = am_destroy,
	.update = am_update,
	.video_tick = am_tick,
	.video_render = am_render,
	.get_properties = am_properties,
	.get_defaults = am_defaults,
};
