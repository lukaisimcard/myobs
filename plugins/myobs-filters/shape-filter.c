/*
 * myobs Shape mask + border filter
 *
 * Masks a source (typically a webcam) to a circle, rounded rectangle,
 * hexagon or squircle with anti-aliased edges, adds a border (solid,
 * gradient, spinning gradient or rainbow) and an outer glow. The border and
 * glow can pulse with the volume of an audio source (e.g. your mic).
 */

#include "myobs-common.h"
#include <util/threading.h>

#define S_SHAPE "shape"
#define S_CORNER "corner"
#define S_ZOOM "zoom"
#define S_OFFSET_X "offset_x"
#define S_OFFSET_Y "offset_y"
#define S_BORDER "border_width"
#define S_GRADIENT "gradient"
#define S_COLOR1 "color1"
#define S_COLOR2 "color2"
#define S_ANGLE "angle"
#define S_SPIN "spin_speed"
#define S_GLOW_SIZE "glow_size"
#define S_GLOW_STRENGTH "glow_strength"
#define S_AUDIO_SOURCE "audio_source"
#define S_PULSE "pulse_amount"

#define DEG_TO_RAD(x) ((x) * 0.01745329252f)

struct shape_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_size, *p_shape, *p_corner, *p_inset, *p_border, *p_color1, *p_color2, *p_gradient, *p_angle,
		*p_glow_size, *p_glow_strength, *p_zoom, *p_offset;

	int shape, gradient;
	float corner, zoom, border, angle, spin, glow_size, glow_strength, pulse_amount;
	struct vec2 offset;
	uint32_t color1, color2;

	float spin_angle;

	/* audio reactivity */
	pthread_mutex_t audio_mutex;
	char *audio_name;
	obs_volmeter_t *volmeter;
	obs_weak_source_t *audio_weak;
	float retry_timer;
	volatile long level_milli; /* written from the audio thread */
	float level;               /* smoothed, 0..1 */
};

static const char *shape_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Shape");
}

static void volmeter_cb(void *param, const float magnitude[MAX_AUDIO_CHANNELS], const float peak[MAX_AUDIO_CHANNELS],
			const float input_peak[MAX_AUDIO_CHANNELS])
{
	UNUSED_PARAMETER(magnitude);
	UNUSED_PARAMETER(input_peak);
	struct shape_filter *f = param;

	float db = peak[0];
	for (int i = 1; i < MAX_AUDIO_CHANNELS; i++)
		if (peak[i] > db)
			db = peak[i];

	/* -50 dB .. -5 dB maps to 0..1 */
	float v = (db + 50.0f) / 45.0f;
	if (!(v > 0.0f))
		v = 0.0f;
	if (v > 1.0f)
		v = 1.0f;
	os_atomic_set_long(&f->level_milli, (long)(v * 1000.0f));
}

static void detach_audio(struct shape_filter *f)
{
	if (f->volmeter) {
		obs_volmeter_remove_callback(f->volmeter, volmeter_cb, f);
		obs_volmeter_detach_source(f->volmeter);
	}
	obs_weak_source_release(f->audio_weak);
	f->audio_weak = NULL;
	os_atomic_set_long(&f->level_milli, 0);
}

static void try_attach_audio(struct shape_filter *f)
{
	if (!f->audio_name || !*f->audio_name)
		return;

	obs_source_t *src = obs_get_source_by_name(f->audio_name);
	if (!src)
		return;

	if (!f->volmeter)
		f->volmeter = obs_volmeter_create(OBS_FADER_LOG);
	if (obs_volmeter_attach_source(f->volmeter, src)) {
		obs_volmeter_add_callback(f->volmeter, volmeter_cb, f);
		f->audio_weak = obs_source_get_weak_source(src);
	}
	obs_source_release(src);
}

static void shape_update(void *data, obs_data_t *settings)
{
	struct shape_filter *f = data;

	f->shape = (int)obs_data_get_int(settings, S_SHAPE);
	f->corner = (float)obs_data_get_double(settings, S_CORNER);
	f->zoom = (float)obs_data_get_double(settings, S_ZOOM) / 100.0f;
	if (f->zoom < 0.1f)
		f->zoom = 0.1f;
	vec2_set(&f->offset, (float)obs_data_get_double(settings, S_OFFSET_X) / 100.0f,
		 (float)obs_data_get_double(settings, S_OFFSET_Y) / 100.0f);
	f->border = (float)obs_data_get_double(settings, S_BORDER);
	f->gradient = (int)obs_data_get_int(settings, S_GRADIENT);
	f->color1 = (uint32_t)obs_data_get_int(settings, S_COLOR1);
	f->color2 = (uint32_t)obs_data_get_int(settings, S_COLOR2);
	f->angle = DEG_TO_RAD((float)obs_data_get_double(settings, S_ANGLE));
	f->spin = DEG_TO_RAD((float)obs_data_get_double(settings, S_SPIN));
	f->glow_size = (float)obs_data_get_double(settings, S_GLOW_SIZE);
	f->glow_strength = (float)obs_data_get_double(settings, S_GLOW_STRENGTH) / 100.0f;
	f->pulse_amount = (float)obs_data_get_double(settings, S_PULSE) / 100.0f;

	const char *name = obs_data_get_string(settings, S_AUDIO_SOURCE);
	pthread_mutex_lock(&f->audio_mutex);
	if (!f->audio_name || strcmp(f->audio_name, name) != 0) {
		detach_audio(f);
		bfree(f->audio_name);
		f->audio_name = bstrdup(name);
		f->retry_timer = 0.0f;
		try_attach_audio(f);
	}
	pthread_mutex_unlock(&f->audio_mutex);
}

static void shape_destroy(void *data)
{
	struct shape_filter *f = data;

	pthread_mutex_lock(&f->audio_mutex);
	detach_audio(f);
	obs_volmeter_destroy(f->volmeter);
	f->volmeter = NULL;
	pthread_mutex_unlock(&f->audio_mutex);
	pthread_mutex_destroy(&f->audio_mutex);
	bfree(f->audio_name);

	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void *shape_create(obs_data_t *settings, obs_source_t *context)
{
	struct shape_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	pthread_mutex_init(&f->audio_mutex, NULL);

	obs_enter_graphics();
	f->effect = myobs_load_effect("shape.effect");
	if (f->effect) {
		f->p_size = gs_effect_get_param_by_name(f->effect, "size");
		f->p_shape = gs_effect_get_param_by_name(f->effect, "shape");
		f->p_corner = gs_effect_get_param_by_name(f->effect, "corner");
		f->p_inset = gs_effect_get_param_by_name(f->effect, "inset");
		f->p_border = gs_effect_get_param_by_name(f->effect, "border_width");
		f->p_color1 = gs_effect_get_param_by_name(f->effect, "color1");
		f->p_color2 = gs_effect_get_param_by_name(f->effect, "color2");
		f->p_gradient = gs_effect_get_param_by_name(f->effect, "gradient");
		f->p_angle = gs_effect_get_param_by_name(f->effect, "angle");
		f->p_glow_size = gs_effect_get_param_by_name(f->effect, "glow_size");
		f->p_glow_strength = gs_effect_get_param_by_name(f->effect, "glow_strength");
		f->p_zoom = gs_effect_get_param_by_name(f->effect, "zoom");
		f->p_offset = gs_effect_get_param_by_name(f->effect, "offset");
	}
	obs_leave_graphics();

	if (!f->effect) {
		shape_destroy(f);
		return NULL;
	}

	shape_update(f, settings);
	return f;
}

static void shape_tick(void *data, float seconds)
{
	struct shape_filter *f = data;

	f->spin_angle = fmodf(f->spin_angle + f->spin * seconds, 6.283185307f * 64.0f);

	pthread_mutex_lock(&f->audio_mutex);
	if (f->audio_weak) {
		/* the audio source may have been removed */
		obs_source_t *src = obs_weak_source_get_source(f->audio_weak);
		if (src)
			obs_source_release(src);
		else
			detach_audio(f);
	} else if (f->audio_name && *f->audio_name) {
		/* the source may not exist yet when the scene collection loads */
		f->retry_timer -= seconds;
		if (f->retry_timer <= 0.0f) {
			f->retry_timer = 1.0f;
			try_attach_audio(f);
		}
	}
	pthread_mutex_unlock(&f->audio_mutex);

	/* fast attack, slow release */
	float target = (float)os_atomic_load_long(&f->level_milli) / 1000.0f;
	float k = target > f->level ? 0.6f : 0.12f;
	k = 1.0f - powf(1.0f - k, seconds * 60.0f);
	f->level += (target - f->level) * k;
}

static void shape_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct shape_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy || myobs_source_is_hdr(f->context)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	const float pulse = f->pulse_amount * f->level;
	const float border = f->border * (1.0f + pulse);
	const float glow_size = f->glow_size * (1.0f + pulse);
	/* keep room for the largest pulse so the shape itself does not wobble */
	const float inset = f->border * (1.0f + f->pulse_amount) + f->glow_size * (1.0f + f->pulse_amount);

	struct vec2 size;
	vec2_set(&size, (float)cx, (float)cy);
	gs_effect_set_vec2(f->p_size, &size);
	gs_effect_set_int(f->p_shape, f->shape);
	gs_effect_set_float(f->p_corner, f->corner);
	gs_effect_set_float(f->p_inset, inset);
	gs_effect_set_float(f->p_border, border);
	myobs_set_color(f->p_color1, f->color1);
	myobs_set_color(f->p_color2, f->color2);
	gs_effect_set_int(f->p_gradient, f->gradient);
	gs_effect_set_float(f->p_angle, f->angle + f->spin_angle);
	gs_effect_set_float(f->p_glow_size, glow_size);
	gs_effect_set_float(f->p_glow_strength, f->glow_strength * (1.0f + pulse));
	gs_effect_set_float(f->p_zoom, f->zoom);
	gs_effect_set_vec2(f->p_offset, &f->offset);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, f->effect, 0, 0);
	gs_blend_state_pop();
}

static bool add_audio_source(void *param, obs_source_t *source)
{
	obs_property_t *list = param;
	if ((obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) == 0)
		return true;
	const char *name = obs_source_get_name(source);
	if (name && *name)
		obs_property_list_add_string(list, name, name);
	return true;
}

static bool shape_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const int shape = (int)obs_data_get_int(settings, S_SHAPE);
	const int gradient = (int)obs_data_get_int(settings, S_GRADIENT);
	const bool has_audio = *obs_data_get_string(settings, S_AUDIO_SOURCE) != 0;

	obs_property_set_visible(obs_properties_get(props, S_CORNER), shape == 1);
	obs_property_set_visible(obs_properties_get(props, S_COLOR2), gradient == 1 || gradient == 2);
	obs_property_set_visible(obs_properties_get(props, S_COLOR1), gradient != 3);
	obs_property_set_visible(obs_properties_get(props, S_ANGLE), gradient != 0);
	obs_property_set_visible(obs_properties_get(props, S_SPIN), gradient != 0);
	obs_property_set_visible(obs_properties_get(props, S_PULSE), has_audio);
	return true;
}

static obs_properties_t *shape_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_SHAPE, obs_module_text("Shape.Shape"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Shape.Circle"), 0);
	obs_property_list_add_int(p, obs_module_text("Shape.RoundedRect"), 1);
	obs_property_list_add_int(p, obs_module_text("Shape.Hexagon"), 2);
	obs_property_list_add_int(p, obs_module_text("Shape.Squircle"), 3);
	obs_property_set_modified_callback(p, shape_modified);

	obs_properties_add_float_slider(props, S_CORNER, obs_module_text("Shape.Corner"), 0.0, 1000.0, 1.0);

	p = obs_properties_add_float_slider(props, S_ZOOM, obs_module_text("Shape.Zoom"), 100.0, 400.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_OFFSET_X, obs_module_text("Shape.OffsetX"), -50.0, 50.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_OFFSET_Y, obs_module_text("Shape.OffsetY"), -50.0, 50.0, 0.5);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_float_slider(props, S_BORDER, obs_module_text("Shape.Border"), 0.0, 100.0, 0.5);
	obs_property_float_set_suffix(p, " px");

	p = obs_properties_add_list(props, S_GRADIENT, obs_module_text("Shape.Gradient"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Shape.Gradient.Solid"), 0);
	obs_property_list_add_int(p, obs_module_text("Shape.Gradient.Linear"), 1);
	obs_property_list_add_int(p, obs_module_text("Shape.Gradient.Conic"), 2);
	obs_property_list_add_int(p, obs_module_text("Shape.Gradient.Rainbow"), 3);
	obs_property_set_modified_callback(p, shape_modified);

	obs_properties_add_color_alpha(props, S_COLOR1, obs_module_text("Shape.Color1"));
	obs_properties_add_color_alpha(props, S_COLOR2, obs_module_text("Shape.Color2"));
	p = obs_properties_add_float_slider(props, S_ANGLE, obs_module_text("Shape.Angle"), 0.0, 360.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(props, S_SPIN, obs_module_text("Shape.Spin"), -720.0, 720.0, 5.0);
	obs_property_float_set_suffix(p, "\xC2\xB0/s");

	p = obs_properties_add_float_slider(props, S_GLOW_SIZE, obs_module_text("Shape.GlowSize"), 0.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(props, S_GLOW_STRENGTH, obs_module_text("Shape.GlowStrength"), 0.0, 200.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_list(props, S_AUDIO_SOURCE, obs_module_text("Shape.AudioSource"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Shape.AudioSource.None"), "");
	obs_enum_sources(add_audio_source, p);
	obs_property_set_modified_callback(p, shape_modified);

	p = obs_properties_add_float_slider(props, S_PULSE, obs_module_text("Shape.Pulse"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	return props;
}

static void shape_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_SHAPE, 0);
	obs_data_set_default_double(settings, S_CORNER, 48.0);
	obs_data_set_default_double(settings, S_ZOOM, 100.0);
	obs_data_set_default_double(settings, S_OFFSET_X, 0.0);
	obs_data_set_default_double(settings, S_OFFSET_Y, 0.0);
	obs_data_set_default_double(settings, S_BORDER, 8.0);
	obs_data_set_default_int(settings, S_GRADIENT, 2);
	obs_data_set_default_int(settings, S_COLOR1, 0xFFC8B400); /* teal, ABGR */
	obs_data_set_default_int(settings, S_COLOR2, 0xFFE040A0); /* purple */
	obs_data_set_default_double(settings, S_ANGLE, 0.0);
	obs_data_set_default_double(settings, S_SPIN, 90.0);
	obs_data_set_default_double(settings, S_GLOW_SIZE, 16.0);
	obs_data_set_default_double(settings, S_GLOW_STRENGTH, 60.0);
	obs_data_set_default_string(settings, S_AUDIO_SOURCE, "");
	obs_data_set_default_double(settings, S_PULSE, 100.0);
}

struct obs_source_info myobs_shape_filter = {
	.id = "myobs_shape_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = shape_get_name,
	.create = shape_create,
	.destroy = shape_destroy,
	.update = shape_update,
	.video_tick = shape_tick,
	.video_render = shape_render,
	.get_properties = shape_properties,
	.get_defaults = shape_defaults,
};
