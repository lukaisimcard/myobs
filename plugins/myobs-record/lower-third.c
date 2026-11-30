/* myobs: Lower Third source ("myobs_lower_third").
 * Draws a name + title graphic with its own rendering: colored bars drawn with the solid
 * effect and two private text sources, composed into a texture that wipes and slides in and
 * out. Show/Hide via hotkeys (per source), the Lower Thirds dock (proc handler "show",
 * "hide", "toggle", "get_state") or "Show on activate". Optional auto hide after N seconds. */
#include <obs-module.h>
#include <graphics/vec4.h>
#include <util/dstr.h>

#include <math.h>
#include <util/threading.h>

#ifdef _WIN32
#define TEXT_ID "text_gdiplus"
#else
#define TEXT_ID "text_ft2_source"
#endif

enum lt_style { STYLE_BAR, STYLE_LINE, STYLE_BOXES };

struct lower_third {
	obs_source_t *self;
	obs_source_t *name_src, *title_src;
	gs_texrender_t *tr;

	volatile bool shown;
	volatile bool restart; /* reset the auto hide timer */
	float p;             /* 0 hidden, 1 fully shown */
	float anim;          /* seconds for in/out */
	float shown_for, auto_hide;
	bool show_on_activate;

	int style;
	uint32_t bar_color, accent_color;
	int min_width, pad;

	obs_hotkey_pair_id hotkeys;
};

static const char *lt_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("LowerThird");
}

static void set_text(obs_source_t *text, const char *str, const char *face, int size, bool bold, uint32_t color)
{
	obs_data_t *s = obs_data_create();
	obs_data_t *font = obs_data_create();
	obs_data_set_string(font, "face", face);
	obs_data_set_int(font, "size", size);
	obs_data_set_int(font, "flags", bold ? OBS_FONT_BOLD : 0);
	obs_data_set_obj(s, "font", font);
	obs_data_set_string(s, "text", str && *str ? str : " ");
	obs_data_set_int(s, "color", color & 0xFFFFFF);
	obs_data_set_int(s, "opacity", 100);
	obs_data_set_int(s, "color1", color | 0xFF000000);
	obs_data_set_int(s, "color2", color | 0xFF000000);
	obs_data_set_bool(s, "antialiasing", true);
	obs_source_update(text, s);
	obs_data_release(font);
	obs_data_release(s);
}

static void lt_update(void *data, obs_data_t *settings)
{
	struct lower_third *lt = data;
	const char *face = obs_data_get_string(settings, "font_face");
	int size = (int)obs_data_get_int(settings, "font_size");
	uint32_t text_color = (uint32_t)obs_data_get_int(settings, "text_color");
	uint32_t title_color = (uint32_t)obs_data_get_int(settings, "title_color");
	set_text(lt->name_src, obs_data_get_string(settings, "name"), face, size, true, text_color);
	set_text(lt->title_src, obs_data_get_string(settings, "title"), face, size * 6 / 10, false, title_color);
	lt->style = (int)obs_data_get_int(settings, "style");
	lt->bar_color = (uint32_t)obs_data_get_int(settings, "bar_color");
	lt->accent_color = (uint32_t)obs_data_get_int(settings, "accent_color");
	lt->min_width = (int)obs_data_get_int(settings, "width");
	lt->anim = (float)obs_data_get_double(settings, "anim_ms") / 1000.0f;
	lt->auto_hide = (float)obs_data_get_double(settings, "auto_hide");
	lt->show_on_activate = obs_data_get_bool(settings, "show_on_activate");
	lt->pad = size / 3 + 6;
}

static void lt_set_shown(struct lower_third *lt, bool on)
{
	os_atomic_set_bool(&lt->shown, on);
	if (on)
		os_atomic_set_bool(&lt->restart, true);
}

static bool hk_show(void *data, obs_hotkey_pair_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct lower_third *lt = data;
	if (!pressed || os_atomic_load_bool(&lt->shown))
		return false;
	lt_set_shown(lt, true);
	return true;
}

static bool hk_hide(void *data, obs_hotkey_pair_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct lower_third *lt = data;
	if (!pressed || !os_atomic_load_bool(&lt->shown))
		return false;
	lt_set_shown(lt, false);
	return true;
}

static void proc_show(void *data, calldata_t *cd)
{
	UNUSED_PARAMETER(cd);
	lt_set_shown(data, true);
}
static void proc_hide(void *data, calldata_t *cd)
{
	UNUSED_PARAMETER(cd);
	lt_set_shown(data, false);
}
static void proc_toggle(void *data, calldata_t *cd)
{
	UNUSED_PARAMETER(cd);
	struct lower_third *lt = data;
	lt_set_shown(lt, !os_atomic_load_bool(&lt->shown));
}
static void proc_state(void *data, calldata_t *cd)
{
	struct lower_third *lt = data;
	calldata_set_bool(cd, "shown", os_atomic_load_bool(&lt->shown));
	calldata_set_float(cd, "progress", lt->p);
}

static void *lt_create(obs_data_t *settings, obs_source_t *source)
{
	struct lower_third *lt = bzalloc(sizeof(*lt));
	lt->self = source;
	lt->name_src = obs_source_create_private(TEXT_ID, "myobs lower third name", NULL);
	lt->title_src = obs_source_create_private(TEXT_ID, "myobs lower third title", NULL);
	lt_update(lt, settings);

	lt->hotkeys = obs_hotkey_pair_register_source(source, "myobs_lower_third.show", obs_module_text("Hotkey.Show"),
						      "myobs_lower_third.hide", obs_module_text("Hotkey.Hide"),
						      hk_show, hk_hide, lt, lt);

	proc_handler_t *ph = obs_source_get_proc_handler(source);
	proc_handler_add(ph, "void show()", proc_show, lt);
	proc_handler_add(ph, "void hide()", proc_hide, lt);
	proc_handler_add(ph, "void toggle()", proc_toggle, lt);
	proc_handler_add(ph, "void get_state(out bool shown, out float progress)", proc_state, lt);
	return lt;
}

static void lt_destroy(void *data)
{
	struct lower_third *lt = data;
	obs_hotkey_pair_unregister(lt->hotkeys);
	obs_source_release(lt->name_src);
	obs_source_release(lt->title_src);
	obs_enter_graphics();
	gs_texrender_destroy(lt->tr);
	obs_leave_graphics();
	bfree(lt);
}

static void text_size(struct lower_third *lt, uint32_t *nw, uint32_t *nh, uint32_t *tw, uint32_t *th)
{
	*nw = obs_source_get_width(lt->name_src);
	*nh = obs_source_get_height(lt->name_src);
	*tw = obs_source_get_width(lt->title_src);
	*th = obs_source_get_height(lt->title_src);
}

static uint32_t lt_width(void *data)
{
	struct lower_third *lt = data;
	uint32_t nw, nh, tw, th;
	text_size(lt, &nw, &nh, &tw, &th);
	uint32_t content = (nw > tw ? nw : tw) + (uint32_t)lt->pad * 3 + 12;
	return content > (uint32_t)lt->min_width ? content : (uint32_t)lt->min_width;
}

static uint32_t lt_height(void *data)
{
	struct lower_third *lt = data;
	uint32_t nw, nh, tw, th;
	text_size(lt, &nw, &nh, &tw, &th);
	return nh + th + (uint32_t)lt->pad * 3;
}

static void lt_tick(void *data, float seconds)
{
	struct lower_third *lt = data;
	bool shown = os_atomic_load_bool(&lt->shown);
	if (os_atomic_exchange_bool(&lt->restart, false))
		lt->shown_for = 0.0f;
	if (shown && lt->auto_hide > 0.0f && lt->p >= 1.0f) {
		lt->shown_for += seconds;
		if (lt->shown_for >= lt->auto_hide)
			os_atomic_set_bool(&lt->shown, shown = false);
	}
	float step = lt->anim > 0.01f ? seconds / lt->anim : 1.0f;
	lt->p = shown ? fminf(1.0f, lt->p + step) : fmaxf(0.0f, lt->p - step);
}

static void draw_rect(gs_effect_t *solid, uint32_t color, float x, float y, float w, float h)
{
	if (w <= 0 || h <= 0)
		return;
	struct vec4 c;
	vec4_from_rgba(&c, color);
	/* premultiply, the texture is drawn premultiplied */
	c.x *= c.w;
	c.y *= c.w;
	c.z *= c.w;
	gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &c);
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(NULL, 0, (uint32_t)w, (uint32_t)h);
	gs_matrix_pop();
}

static void draw_source(obs_source_t *s, float x, float y)
{
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	obs_source_video_render(s);
	gs_matrix_pop();
}

static float ease_out(float t)
{
	float u = 1.0f - t;
	return 1.0f - u * u * u;
}

static void lt_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct lower_third *lt = data;
	if (lt->p <= 0.0f)
		return;
	uint32_t cx = lt_width(lt), cy = lt_height(lt);
	uint32_t nw, nh, tw, th;
	text_size(lt, &nw, &nh, &tw, &th);
	if (!cx || !cy)
		return;

	if (!lt->tr)
		lt->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(lt->tr);
	if (!gs_texrender_begin(lt->tr, cx, cy))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);

	float pad = (float)lt->pad, accent = 12.0f;
	float w = (float)cx, h = (float)cy;
	float name_y = pad, title_y = pad * 2.0f + nh;
	float text_x = pad + accent;
	/* the title follows the name a little later */
	float tp = ease_out(fminf(1.0f, fmaxf(0.0f, lt->p * 1.6f - 0.6f)));

	switch (lt->style) {
	case STYLE_LINE:
		draw_rect(solid, lt->accent_color, 0, 0, accent / 2, h);
		draw_rect(solid, lt->accent_color, text_x, pad * 1.5f + nh, (float)(nw > tw ? nw : tw) * tp, 4.0f);
		text_x = accent / 2 + pad;
		break;
	case STYLE_BOXES:
		draw_rect(solid, lt->bar_color, 0, 0, nw + pad * 2 + accent, pad * 1.5f + nh);
		draw_rect(solid, lt->accent_color, 0, pad * 1.5f + nh, (tw + pad * 2 + accent) * tp, h - pad * 1.5f - nh);
		draw_rect(solid, lt->accent_color, 0, 0, accent / 2, pad * 1.5f + nh);
		break;
	default:
		draw_rect(solid, lt->bar_color, 0, 0, w, h);
		draw_rect(solid, lt->accent_color, 0, 0, accent, h);
		break;
	}
	draw_source(lt->name_src, text_x, name_y);
	if (tp > 0.0f) {
		/* slide the title up into place */
		draw_source(lt->title_src, text_x, title_y + (1.0f - tp) * th * 0.5f);
	}
	gs_blend_state_pop();
	gs_texrender_end(lt->tr);

	/* wipe in from the left with a small slide */
	float e = ease_out(lt->p);
	gs_texture_t *tex = gs_texrender_get_texture(lt->tr);
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_PREMULTIPLIED_ALPHA);
	gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f(-(1.0f - e) * 40.0f, 0.0f, 0.0f);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite_subregion(tex, 0, 0, 0, (uint32_t)(cx * e), cy);
	gs_matrix_pop();
	gs_blend_state_pop();
}

static void lt_enum(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct lower_third *lt = data;
	cb(lt->self, lt->name_src, param);
	cb(lt->self, lt->title_src, param);
}

static void lt_activate(void *data)
{
	struct lower_third *lt = data;
	if (lt->show_on_activate)
		lt_set_shown(lt, true);
}

static void lt_deactivate(void *data)
{
	struct lower_third *lt = data;
	if (lt->show_on_activate) {
		os_atomic_set_bool(&lt->shown, false);
		lt->p = 0.0f;
	}
}

static bool show_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct lower_third *lt = data;
	lt_set_shown(lt, !os_atomic_load_bool(&lt->shown));
	return false;
}

static obs_properties_t *lt_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_text(props, "name", obs_module_text("LT.Name"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "title", obs_module_text("LT.Title"), OBS_TEXT_DEFAULT);
	obs_property_t *st =
		obs_properties_add_list(props, "style", obs_module_text("LT.Style"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(st, obs_module_text("LT.Style.Bar"), STYLE_BAR);
	obs_property_list_add_int(st, obs_module_text("LT.Style.Line"), STYLE_LINE);
	obs_property_list_add_int(st, obs_module_text("LT.Style.Boxes"), STYLE_BOXES);
	obs_properties_add_text(props, "font_face", obs_module_text("LT.Font"), OBS_TEXT_DEFAULT);
	obs_properties_add_int_slider(props, "font_size", obs_module_text("LT.FontSize"), 16, 160, 1);
	obs_properties_add_color(props, "text_color", obs_module_text("LT.TextColor"));
	obs_properties_add_color(props, "title_color", obs_module_text("LT.TitleColor"));
	obs_properties_add_color_alpha(props, "bar_color", obs_module_text("LT.BarColor"));
	obs_properties_add_color_alpha(props, "accent_color", obs_module_text("LT.AccentColor"));
	obs_property_t *w = obs_properties_add_int(props, "width", obs_module_text("LT.Width"), 0, 3840, 10);
	obs_property_int_set_suffix(w, " px");
	obs_property_t *a = obs_properties_add_int_slider(props, "anim_ms", obs_module_text("LT.Anim"), 0, 3000, 50);
	obs_property_int_set_suffix(a, " ms");
	obs_property_t *ah =
		obs_properties_add_float(props, "auto_hide", obs_module_text("LT.AutoHide"), 0.0, 3600.0, 0.5);
	obs_property_float_set_suffix(ah, " s");
	obs_property_set_long_description(ah, obs_module_text("LT.AutoHide.Tip"));
	obs_properties_add_bool(props, "show_on_activate", obs_module_text("LT.ShowOnActivate"));
	obs_properties_add_button2(props, "toggle", obs_module_text("LT.Toggle"), show_clicked, data);
	return props;
}

static void lt_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "name", "Your Name");
	obs_data_set_default_string(s, "title", "What you do");
	obs_data_set_default_int(s, "style", STYLE_BAR);
#ifdef _WIN32
	obs_data_set_default_string(s, "font_face", "Segoe UI");
#else
	obs_data_set_default_string(s, "font_face", "Sans Serif");
#endif
	obs_data_set_default_int(s, "font_size", 56);
	obs_data_set_default_int(s, "text_color", 0xFFFFFFFF);
	obs_data_set_default_int(s, "title_color", 0xFFE0E0E0);
	obs_data_set_default_int(s, "bar_color", 0xE0201A16);   /* dark, slightly see-through */
	obs_data_set_default_int(s, "accent_color", 0xFFD9904A); /* blue (ABGR) */
	obs_data_set_default_int(s, "width", 700);
	obs_data_set_default_int(s, "anim_ms", 500);
	obs_data_set_default_double(s, "auto_hide", 0.0);
	obs_data_set_default_bool(s, "show_on_activate", false);
}

struct obs_source_info myobs_lower_third = {
	.id = "myobs_lower_third",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.icon_type = OBS_ICON_TYPE_TEXT,
	.get_name = lt_name,
	.create = lt_create,
	.destroy = lt_destroy,
	.update = lt_update,
	.get_defaults = lt_defaults,
	.get_properties = lt_properties,
	.get_width = lt_width,
	.get_height = lt_height,
	.video_tick = lt_tick,
	.video_render = lt_render,
	.enum_active_sources = lt_enum,
	.activate = lt_activate,
	.deactivate = lt_deactivate,
};
