/*
 * Gradient (myobs) source
 *
 * Linear, radial, conic or diamond gradient with 2 to 4 colors (with alpha)
 * and stop positions. Smooth Oklab interpolation by default. Can rotate and
 * scroll on its own for animated backgrounds.
 */

#include "sources-common.h"
#include <math.h>

#define S_WIDTH "width"
#define S_HEIGHT "height"
#define S_TYPE "gradient_type"
#define S_COUNT "color_count"
#define S_ANGLE "angle"
#define S_CX "center_x"
#define S_CY "center_y"
#define S_RADIUS "radius"
#define S_REPEAT "repeat"
#define S_OKLAB "oklab"
#define S_ROTATE "rotate_speed"
#define S_SCROLL "scroll_speed"

struct gradient_source {
	obs_source_t *self;
	uint32_t cx, cy;
	int type, count, repeat;
	bool oklab;
	uint32_t colors[4];
	float stops[4];
	float angle, center_x, center_y, radius;
	float rotate_speed, scroll_speed;
	float anim_angle, anim_offset;
};

static const char *gradient_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Gradient");
}

static void gradient_update(void *data, obs_data_t *s)
{
	struct gradient_source *g = data;
	g->cx = (uint32_t)obs_data_get_int(s, S_WIDTH);
	g->cy = (uint32_t)obs_data_get_int(s, S_HEIGHT);
	g->type = (int)obs_data_get_int(s, S_TYPE);
	g->count = (int)obs_data_get_int(s, S_COUNT);
	if (g->count < 2)
		g->count = 2;
	if (g->count > 4)
		g->count = 4;
	for (int i = 0; i < 4; i++) {
		char key[16];
		snprintf(key, sizeof(key), "color%d", i + 1);
		g->colors[i] = (uint32_t)obs_data_get_int(s, key);
		snprintf(key, sizeof(key), "pos%d", i + 1);
		g->stops[i] = (float)obs_data_get_double(s, key) / 100.0f;
	}
	/* keep stops ordered */
	for (int i = 1; i < 4; i++)
		if (g->stops[i] < g->stops[i - 1])
			g->stops[i] = g->stops[i - 1];
	g->angle = (float)obs_data_get_double(s, S_ANGLE);
	g->center_x = (float)obs_data_get_double(s, S_CX) / 100.0f;
	g->center_y = (float)obs_data_get_double(s, S_CY) / 100.0f;
	g->radius = (float)obs_data_get_double(s, S_RADIUS) / 100.0f;
	g->repeat = (int)obs_data_get_int(s, S_REPEAT);
	g->oklab = obs_data_get_bool(s, S_OKLAB);
	g->rotate_speed = (float)obs_data_get_double(s, S_ROTATE);
	g->scroll_speed = (float)obs_data_get_double(s, S_SCROLL);
	if (g->rotate_speed == 0.0f)
		g->anim_angle = 0.0f;
	if (g->scroll_speed == 0.0f)
		g->anim_offset = 0.0f;
}

static void *gradient_create(obs_data_t *settings, obs_source_t *source)
{
	struct gradient_source *g = bzalloc(sizeof(*g));
	g->self = source;
	gradient_update(g, settings);
	return g;
}

static void gradient_destroy(void *data)
{
	bfree(data);
}

static void gradient_tick(void *data, float seconds)
{
	struct gradient_source *g = data;
	g->anim_angle = fmodf(g->anim_angle + g->rotate_speed * seconds, 360.0f);
	g->anim_offset = fmodf(g->anim_offset + g->scroll_speed * seconds, 2.0f);
}

/* uniforms of the shared sources effect, looked up once instead of by name every frame */
static struct {
	gs_effect_t *effect;
	gs_eparam_t *type, *repeat, *count, *col[4], *stops, *dir, *center, *aspect, *radius, *offset, *oklab;
} gp;

static void cache_params(gs_effect_t *e)
{
	if (gp.effect == e)
		return;
	gp.effect = e;
	gp.type = gs_effect_get_param_by_name(e, "grad_type");
	gp.repeat = gs_effect_get_param_by_name(e, "repeat_mode");
	gp.count = gs_effect_get_param_by_name(e, "color_count");
	gp.col[0] = gs_effect_get_param_by_name(e, "col0");
	gp.col[1] = gs_effect_get_param_by_name(e, "col1");
	gp.col[2] = gs_effect_get_param_by_name(e, "col2");
	gp.col[3] = gs_effect_get_param_by_name(e, "col3");
	gp.stops = gs_effect_get_param_by_name(e, "stops");
	gp.dir = gs_effect_get_param_by_name(e, "dir");
	gp.center = gs_effect_get_param_by_name(e, "center");
	gp.aspect = gs_effect_get_param_by_name(e, "aspect");
	gp.radius = gs_effect_get_param_by_name(e, "radius");
	gp.offset = gs_effect_get_param_by_name(e, "offset");
	gp.oklab = gs_effect_get_param_by_name(e, "oklab");
}

static void set_color(gs_eparam_t *p, uint32_t abgr)
{
	struct vec4 c;
	vec4_from_rgba(&c, abgr);
	gs_effect_set_vec4(p, &c);
}

static void gradient_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct gradient_source *g = data;
	gs_effect_t *e = myobs_sources_effect;
	if (!e || !g->cx || !g->cy)
		return;

	const float a = (g->angle + g->anim_angle) * (float)M_PI / 180.0f;
	struct vec2 dir, center, aspect;
	vec2_set(&dir, cosf(a), sinf(a));
	vec2_set(&center, g->center_x, g->center_y);
	vec2_set(&aspect, (float)g->cx / (float)g->cy, 1.0f);
	struct vec4 stops;
	vec4_set(&stops, g->stops[0], g->stops[1], g->stops[2], g->stops[3]);
	/* scrolling a clamped gradient shows nothing moving: mirror it instead */
	const int repeat = (g->repeat == 0 && g->scroll_speed != 0.0f) ? 2 : g->repeat;

	cache_params(e);
	gs_effect_set_int(gp.type, g->type);
	gs_effect_set_int(gp.repeat, repeat);
	gs_effect_set_int(gp.count, g->count);
	for (int i = 0; i < 4; i++)
		set_color(gp.col[i], g->colors[i]);
	gs_effect_set_vec4(gp.stops, &stops);
	gs_effect_set_vec2(gp.dir, &dir);
	gs_effect_set_vec2(gp.center, &center);
	gs_effect_set_vec2(gp.aspect, &aspect);
	gs_effect_set_float(gp.radius, g->radius);
	gs_effect_set_float(gp.offset, g->anim_offset);
	gs_effect_set_int(gp.oklab, g->oklab ? 1 : 0);

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	while (gs_effect_loop(e, "Gradient"))
		gs_draw_sprite(NULL, 0, g->cx, g->cy);
	gs_enable_framebuffer_srgb(previous);
}

static uint32_t gradient_width(void *data)
{
	return ((struct gradient_source *)data)->cx;
}

static uint32_t gradient_height(void *data)
{
	return ((struct gradient_source *)data)->cy;
}

static bool count_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const int count = (int)obs_data_get_int(settings, S_COUNT);
	for (int i = 3; i <= 4; i++) {
		char key[16];
		snprintf(key, sizeof(key), "color%d", i);
		obs_property_set_visible(obs_properties_get(props, key), i <= count);
		snprintf(key, sizeof(key), "pos%d", i);
		obs_property_set_visible(obs_properties_get(props, key), i <= count);
	}
	return true;
}

static bool type_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const int type = (int)obs_data_get_int(settings, S_TYPE);
	obs_property_set_visible(obs_properties_get(props, S_RADIUS), type == 1 || type == 3);
	obs_property_set_visible(obs_properties_get(props, S_CX), type != 0);
	obs_property_set_visible(obs_properties_get(props, S_CY), type != 0);
	return true;
}

static obs_properties_t *gradient_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_add_int(props, S_WIDTH, obs_module_text("Gradient.Width"), 1, 16384, 1);
	obs_properties_add_int(props, S_HEIGHT, obs_module_text("Gradient.Height"), 1, 16384, 1);

	p = obs_properties_add_list(props, S_TYPE, obs_module_text("Gradient.Type"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Gradient.Type.Linear"), 0);
	obs_property_list_add_int(p, obs_module_text("Gradient.Type.Radial"), 1);
	obs_property_list_add_int(p, obs_module_text("Gradient.Type.Conic"), 2);
	obs_property_list_add_int(p, obs_module_text("Gradient.Type.Diamond"), 3);
	obs_property_set_modified_callback(p, type_modified);

	p = obs_properties_add_int_slider(props, S_COUNT, obs_module_text("Gradient.Count"), 2, 4, 1);
	obs_property_set_modified_callback(p, count_modified);
	for (int i = 1; i <= 4; i++) {
		char key[16], label[64];
		snprintf(key, sizeof(key), "color%d", i);
		snprintf(label, sizeof(label), "%s %d", obs_module_text("Gradient.Color"), i);
		obs_properties_add_color_alpha(props, key, label);
		snprintf(key, sizeof(key), "pos%d", i);
		snprintf(label, sizeof(label), "%s %d", obs_module_text("Gradient.Position"), i);
		p = obs_properties_add_float_slider(props, key, label, 0.0, 100.0, 0.5);
		obs_property_float_set_suffix(p, "%");
	}

	p = obs_properties_add_float_slider(props, S_ANGLE, obs_module_text("Gradient.Angle"), -360.0, 360.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0");
	p = obs_properties_add_float_slider(props, S_CX, obs_module_text("Gradient.CenterX"), -50.0, 150.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_CY, obs_module_text("Gradient.CenterY"), -50.0, 150.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_RADIUS, obs_module_text("Gradient.Radius"), 1.0, 300.0, 0.5);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_list(props, S_REPEAT, obs_module_text("Gradient.Repeat"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Gradient.Repeat.Clamp"), 0);
	obs_property_list_add_int(p, obs_module_text("Gradient.Repeat.Repeat"), 1);
	obs_property_list_add_int(p, obs_module_text("Gradient.Repeat.Mirror"), 2);
	obs_properties_add_bool(props, S_OKLAB, obs_module_text("Gradient.Oklab"));

	p = obs_properties_add_float_slider(props, S_ROTATE, obs_module_text("Gradient.Rotate"), -360.0, 360.0, 1.0);
	obs_property_float_set_suffix(p, "\xC2\xB0/s");
	p = obs_properties_add_float_slider(props, S_SCROLL, obs_module_text("Gradient.Scroll"), -2.0, 2.0, 0.01);
	obs_property_set_long_description(p, obs_module_text("Gradient.Scroll.Tip"));
	return props;
}

static void gradient_defaults(obs_data_t *s)
{
	struct obs_video_info ovi;
	uint32_t w = 1920, h = 1080;
	if (obs_get_video_info(&ovi)) {
		w = ovi.base_width;
		h = ovi.base_height;
	}
	obs_data_set_default_int(s, S_WIDTH, w);
	obs_data_set_default_int(s, S_HEIGHT, h);
	obs_data_set_default_int(s, S_TYPE, 0);
	obs_data_set_default_int(s, S_COUNT, 2);
	/* ABGR: teal, purple, orange, pink */
	obs_data_set_default_int(s, "color1", 0xFFB3A000);
	obs_data_set_default_int(s, "color2", 0xFF9C2A6A);
	obs_data_set_default_int(s, "color3", 0xFF2E8CFF);
	obs_data_set_default_int(s, "color4", 0xFF9E5CF0);
	obs_data_set_default_double(s, "pos1", 0.0);
	obs_data_set_default_double(s, "pos2", 100.0);
	obs_data_set_default_double(s, "pos3", 100.0);
	obs_data_set_default_double(s, "pos4", 100.0);
	obs_data_set_default_double(s, S_ANGLE, 0.0);
	obs_data_set_default_double(s, S_CX, 50.0);
	obs_data_set_default_double(s, S_CY, 50.0);
	obs_data_set_default_double(s, S_RADIUS, 70.0);
	obs_data_set_default_int(s, S_REPEAT, 0);
	obs_data_set_default_bool(s, S_OKLAB, true);
	obs_data_set_default_double(s, S_ROTATE, 0.0);
	obs_data_set_default_double(s, S_SCROLL, 0.0);
}

struct obs_source_info myobs_gradient_source = {
	.id = "myobs_gradient_source",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB,
	.icon_type = OBS_ICON_TYPE_COLOR,
	.get_name = gradient_get_name,
	.create = gradient_create,
	.destroy = gradient_destroy,
	.update = gradient_update,
	.get_defaults = gradient_defaults,
	.get_properties = gradient_properties,
	.video_tick = gradient_tick,
	.video_render = gradient_render,
	.get_width = gradient_width,
	.get_height = gradient_height,
};
