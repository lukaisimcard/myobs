/* "Captions (myobs)" source: shows the latest caption from the bus in a styled box, word wrapped to N lines,
 * fades in on new text and out after a hold time */

#include "captions.h"

#include <graphics/vec4.h>
#include <util/platform.h>

#include <string.h>

#define TEXT_ID "text_gdiplus_v3"

#define S_CHANNEL "channel"
#define S_FONT "font"
#define S_COLOR "color"
#define S_OUTLINE "outline"
#define S_BG_COLOR "bg_color"
#define S_BG_OPACITY "bg_opacity"
#define S_WIDTH "width"
#define S_LINES "lines"
#define S_PADDING "padding"
#define S_HOLD "hold_s"
#define S_FADE "fade_ms"
#define S_PARTIAL "show_partial"

static gs_effect_t *fade_effect;

struct cap_source {
	obs_source_t *self;
	obs_source_t *text;
	gs_texrender_t *tr;

	char *channel;
	uint32_t width, height;
	int lines, padding, font_size;
	uint32_t bg_color;
	float bg_opacity;
	float hold_s, fade_s;
	bool show_partial;

	uint64_t serial;
	struct dstr raw, shown;
	bool has_text;
	float since_new; /* seconds since the last new text */
	float opacity;
};

static const char *cap_source_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Captions.Source");
}

static void set_child_text(struct cap_source *c, const char *text)
{
	if (!c->text)
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "text", text ? text : "");
	obs_source_update(c->text, d);
	obs_data_release(d);
}

static void rewrap(struct cap_source *c)
{
	const int inner = (int)c->width - 2 * c->padding;
	const int cpl = (int)((float)inner / ((float)c->font_size * 0.5f));
	struct dstr wrapped = {0};
	cap_wrap_tail(c->raw.array, cpl, c->lines, &wrapped);
	const char *now = wrapped.array ? wrapped.array : "";
	if (!c->shown.array || strcmp(c->shown.array, now) != 0) {
		dstr_copy(&c->shown, now);
		set_child_text(c, now);
	}
	dstr_free(&wrapped);
}

static void cap_source_update(void *data, obs_data_t *s)
{
	struct cap_source *c = data;
	bfree(c->channel);
	c->channel = bstrdup(obs_data_get_string(s, S_CHANNEL));
	c->width = (uint32_t)obs_data_get_int(s, S_WIDTH);
	c->lines = (int)obs_data_get_int(s, S_LINES);
	c->padding = (int)obs_data_get_int(s, S_PADDING);
	c->bg_color = (uint32_t)obs_data_get_int(s, S_BG_COLOR);
	c->bg_opacity = (float)obs_data_get_int(s, S_BG_OPACITY) / 100.0f;
	c->hold_s = (float)obs_data_get_double(s, S_HOLD);
	c->fade_s = (float)obs_data_get_int(s, S_FADE) / 1000.0f;
	c->show_partial = obs_data_get_bool(s, S_PARTIAL);

	obs_data_t *font = obs_data_get_obj(s, S_FONT);
	c->font_size = font ? (int)obs_data_get_int(font, "size") : 0;
	if (c->font_size < 8)
		c->font_size = 48;
	const int line_h = (int)((float)c->font_size * 1.3f);
	c->height = (uint32_t)(line_h * c->lines + 2 * c->padding);

	if (c->text) {
		obs_data_t *ts = obs_data_create();
		if (font)
			obs_data_set_obj(ts, "font", font);
		obs_data_set_int(ts, "color", obs_data_get_int(s, S_COLOR));
		obs_data_set_bool(ts, "outline", obs_data_get_bool(s, S_OUTLINE));
		obs_data_set_int(ts, "outline_size", 2);
		obs_data_set_int(ts, "outline_color", 0x000000);
		obs_data_set_bool(ts, "extents", true);
		obs_data_set_int(ts, "extents_cx", (int)c->width - 2 * c->padding);
		obs_data_set_int(ts, "extents_cy", line_h * c->lines);
		obs_data_set_bool(ts, "extents_wrap", false);
		obs_data_set_string(ts, "align", "center");
		obs_data_set_string(ts, "valign", "center");
		obs_data_set_string(ts, "text", c->shown.array ? c->shown.array : "");
		obs_source_update(c->text, ts);
		obs_data_release(ts);
	}
	obs_data_release(font);
	dstr_free(&c->shown);
	rewrap(c);
}

static void *cap_source_create(obs_data_t *settings, obs_source_t *source)
{
	struct cap_source *c = bzalloc(sizeof(*c));
	c->self = source;
	obs_data_t *ts = obs_data_create();
	c->text = obs_source_create_private(TEXT_ID, "myobs captions text", ts);
	obs_data_release(ts);
	if (!c->text)
		blog(LOG_WARNING, "[myobs-captions] text source '%s' is not available", TEXT_ID);
	obs_enter_graphics();
	c->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!fade_effect) {
		char *path = obs_module_file("captions.effect");
		fade_effect = gs_effect_create_from_file(path, NULL);
		bfree(path);
	}
	obs_leave_graphics();
	cap_source_update(c, settings);
	return c;
}

static void cap_source_destroy(void *data)
{
	struct cap_source *c = data;
	obs_source_release(c->text);
	obs_enter_graphics();
	gs_texrender_destroy(c->tr);
	obs_leave_graphics();
	bfree(c->channel);
	dstr_free(&c->raw);
	dstr_free(&c->shown);
	bfree(c);
}

static void cap_source_tick(void *data, float seconds)
{
	struct cap_source *c = data;
	struct dstr t = {0};
	bool final = true;
	const uint64_t serial = cap_bus_get(c->channel, &t, &final, NULL);
	if (serial && serial != c->serial) {
		c->serial = serial;
		if (final || c->show_partial) {
			dstr_copy(&c->raw, t.array ? t.array : "");
			c->has_text = c->raw.len > 0;
			c->since_new = 0.0f;
			rewrap(c);
		}
	} else {
		c->since_new += seconds;
	}
	dstr_free(&t);

	const bool visible = c->has_text && (c->hold_s <= 0.0f || c->since_new < c->hold_s);
	const float target = visible ? 1.0f : 0.0f;
	const float step = c->fade_s > 0.0f ? seconds / c->fade_s : 1.0f;
	if (c->opacity < target)
		c->opacity = c->opacity + step > target ? target : c->opacity + step;
	else if (c->opacity > target)
		c->opacity = c->opacity - step < target ? target : c->opacity - step;
	if (c->opacity <= 0.0f && !visible && c->has_text && c->hold_s > 0.0f) {
		/* fully faded out: start the next caption from an empty box */
		dstr_free(&c->raw);
		c->has_text = false;
		rewrap(c);
	}
}

static void cap_source_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct cap_source *c = data;
	if (c->opacity <= 0.0f || !c->width || !c->height || !fade_effect)
		return;

	gs_texrender_reset(c->tr);
	if (gs_texrender_begin(c->tr, c->width, c->height)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)c->width, 0.0f, (float)c->height, -100.0f, 100.0f);
		gs_blend_state_push();
		/* premultiplied result */
		gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

		if (c->bg_opacity > 0.0f) {
			gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
			struct vec4 col;
			vec4_from_rgba(&col, c->bg_color);
			col.w = c->bg_opacity;
			gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &col);
			while (gs_effect_loop(solid, "Solid"))
				gs_draw_sprite(NULL, 0, c->width, c->height);
		}
		if (c->text && c->shown.len) {
			gs_matrix_push();
			gs_matrix_translate3f((float)c->padding, (float)c->padding, 0.0f);
			obs_source_video_render(c->text);
			gs_matrix_pop();
		}
		gs_blend_state_pop();
		gs_texrender_end(c->tr);
	}

	gs_texture_t *tex = gs_texrender_get_texture(c->tr);
	if (!tex)
		return;
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture(gs_effect_get_param_by_name(fade_effect, "image"), tex);
	gs_effect_set_float(gs_effect_get_param_by_name(fade_effect, "opacity"), c->opacity);
	while (gs_effect_loop(fade_effect, "Draw"))
		gs_draw_sprite(tex, 0, c->width, c->height);
	gs_blend_state_pop();
}

static uint32_t cap_source_width(void *data)
{
	return ((struct cap_source *)data)->width;
}

static uint32_t cap_source_height(void *data)
{
	return ((struct cap_source *)data)->height;
}

static void cap_source_enum_sources(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct cap_source *c = data;
	if (c->text)
		cb(c->self, c->text, param);
}

struct channel_enum {
	obs_property_t *list;
	bool found;
};

static void find_caption_filter(obs_source_t *parent, obs_source_t *child, void *param)
{
	UNUSED_PARAMETER(parent);
	struct channel_enum *ce = param;
	if (strcmp(obs_source_get_unversioned_id(child), "myobs_captions_filter") == 0)
		ce->found = true;
}

static bool add_channel(void *param, obs_source_t *src)
{
	obs_property_t *list = param;
	struct channel_enum ce = {list, false};
	obs_source_enum_filters(src, find_caption_filter, &ce);
	if (ce.found) {
		const char *name = obs_source_get_name(src);
		obs_property_list_add_string(list, name, name);
	}
	return true;
}

static obs_properties_t *cap_source_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *ch = obs_properties_add_list(props, S_CHANNEL, obs_module_text("Captions.Channel"),
						     OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(ch, obs_module_text("Captions.AnySource"), "");
	obs_enum_sources(add_channel, ch);

	obs_properties_add_font(props, S_FONT, obs_module_text("Captions.Font"));
	obs_properties_add_color(props, S_COLOR, obs_module_text("Captions.Color"));
	obs_properties_add_bool(props, S_OUTLINE, obs_module_text("Captions.Outline"));
	obs_properties_add_color(props, S_BG_COLOR, obs_module_text("Captions.BgColor"));
	obs_property_t *p =
		obs_properties_add_int_slider(props, S_BG_OPACITY, obs_module_text("Captions.BgOpacity"), 0, 100, 1);
	obs_property_int_set_suffix(p, "%");
	p = obs_properties_add_int(props, S_WIDTH, obs_module_text("Captions.Width"), 200, 7680, 10);
	obs_property_int_set_suffix(p, " px");
	obs_properties_add_int_slider(props, S_LINES, obs_module_text("Captions.Lines"), 1, 4, 1);
	p = obs_properties_add_int(props, S_PADDING, obs_module_text("Captions.Padding"), 0, 200, 2);
	obs_property_int_set_suffix(p, " px");
	p = obs_properties_add_float_slider(props, S_HOLD, obs_module_text("Captions.Hold"), 0.0, 30.0, 0.5);
	obs_property_float_set_suffix(p, " s");
	obs_property_set_long_description(p, obs_module_text("Captions.Hold.Help"));
	p = obs_properties_add_int_slider(props, S_FADE, obs_module_text("Captions.Fade"), 0, 2000, 50);
	obs_property_int_set_suffix(p, " ms");
	obs_properties_add_bool(props, S_PARTIAL, obs_module_text("Captions.ShowPartial"));
	return props;
}

static void cap_source_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, S_CHANNEL, "");
	obs_data_t *font = obs_data_create();
	obs_data_set_string(font, "face", "Arial");
	obs_data_set_string(font, "style", "Bold");
	obs_data_set_int(font, "size", 56);
	obs_data_set_int(font, "flags", 1);
	obs_data_set_default_obj(s, S_FONT, font);
	obs_data_release(font);
	obs_data_set_default_int(s, S_COLOR, 0xFFFFFFFF);
	obs_data_set_default_bool(s, S_OUTLINE, false);
	obs_data_set_default_int(s, S_BG_COLOR, 0xFF000000);
	obs_data_set_default_int(s, S_BG_OPACITY, 65);
	obs_data_set_default_int(s, S_WIDTH, 1600);
	obs_data_set_default_int(s, S_LINES, 2);
	obs_data_set_default_int(s, S_PADDING, 18);
	obs_data_set_default_double(s, S_HOLD, 5.0);
	obs_data_set_default_int(s, S_FADE, 300);
	obs_data_set_default_bool(s, S_PARTIAL, true);
}

struct obs_source_info cap_source_info = {
	.id = "myobs_captions_source",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.get_name = cap_source_name,
	.create = cap_source_create,
	.destroy = cap_source_destroy,
	.update = cap_source_update,
	.get_properties = cap_source_properties,
	.get_defaults = cap_source_defaults,
	.video_tick = cap_source_tick,
	.video_render = cap_source_render,
	.get_width = cap_source_width,
	.get_height = cap_source_height,
	.enum_active_sources = cap_source_enum_sources,
	.icon_type = OBS_ICON_TYPE_TEXT,
};

void cap_source_free_graphics(void)
{
	if (fade_effect) {
		obs_enter_graphics();
		gs_effect_destroy(fade_effect);
		obs_leave_graphics();
		fade_effect = NULL;
	}
}
