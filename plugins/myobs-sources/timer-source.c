/*
 * Timer (myobs) source: countdown, countdown to a time of day, stopwatch
 * and clock, drawn by a private text source (GDI+ on Windows, FreeType
 * elsewhere) so every font works. Hotkeys start/pause and reset. A
 * countdown can show an end text and switch to a scene when it is done.
 *
 * Format tokens: {hh} {h} hours, {mm} {m} minutes, {ss} {s} seconds,
 * {t} tenths, {cs} hundredths, {H} {M} {S} totals (hours, minutes, seconds).
 * Empty format = automatic (hours only when needed). The clock uses
 * strftime (%H:%M:%S, %I:%M %p, %A ...).
 */

#include "sources-common.h"
#include <util/dstr.h>
#include <util/platform.h>
#include <time.h>

#define S_MODE "mode"
#define S_HOURS "hours"
#define S_MINUTES "minutes"
#define S_SECONDS "seconds"
#define S_TARGET_H "target_hour"
#define S_TARGET_M "target_minute"
#define S_FORMAT "format"
#define S_CLOCK_FORMAT "clock_format"
#define S_END_TEXT "end_text"
#define S_END_SCENE "end_scene"
#define S_START_ON_ACTIVATE "start_on_activate"
#define S_RESET_ON_ACTIVATE "reset_on_activate"
#define S_FONT "font"
#define S_COLOR "color"
#define S_OUTLINE "outline"
#define S_OUTLINE_SIZE "outline_size"
#define S_OUTLINE_COLOR "outline_color"
#define S_PREFIX "prefix"
#define S_SUFFIX "suffix"

enum { MODE_COUNTDOWN = 0, MODE_COUNTDOWN_TO = 1, MODE_STOPWATCH = 2, MODE_CLOCK = 3 };

#ifdef _WIN32
#define TEXT_ID "text_gdiplus_v3"
#else
#define TEXT_ID "text_ft2_source_v2"
#endif

struct timer_source {
	obs_source_t *self;
	obs_source_t *text;

	int mode;
	int64_t duration_ns;
	int target_h, target_m;
	char *format;
	char *clock_format;
	char *end_text;
	char *end_scene;
	char *prefix, *suffix;
	bool start_on_activate, reset_on_activate;

	/* state */
	volatile bool req_toggle, req_reset;
	bool running;
	bool finished;
	bool end_fired;
	uint64_t start_ts;   /* os time when last started */
	int64_t accumulated; /* ns elapsed before the last start */
	struct dstr shown;

	obs_hotkey_id hk_toggle, hk_reset;
};

static const char *timer_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Timer");
}

static int64_t elapsed_ns(struct timer_source *t)
{
	int64_t e = t->accumulated;
	if (t->running)
		e += (int64_t)(os_gettime_ns() - t->start_ts);
	return e;
}

static void timer_start(struct timer_source *t)
{
	if (t->running)
		return;
	t->running = true;
	t->start_ts = os_gettime_ns();
}

static void timer_pause(struct timer_source *t)
{
	if (!t->running)
		return;
	t->accumulated = elapsed_ns(t);
	t->running = false;
}

static void timer_reset(struct timer_source *t)
{
	t->accumulated = 0;
	t->start_ts = os_gettime_ns();
	t->finished = false;
	t->end_fired = false;
}

static void format_duration(struct dstr *out, const char *fmt, int64_t ns)
{
	if (ns < 0)
		ns = 0;
	const int64_t total_cs = ns / 10000000;
	const int64_t total_s = total_cs / 100;
	const int64_t h = total_s / 3600, m = (total_s / 60) % 60, s = total_s % 60;
	const int cs = (int)(total_cs % 100);

	if (!fmt || !*fmt)
		fmt = h > 0 ? "{h}:{mm}:{ss}" : "{mm}:{ss}";

	dstr_free(out);
	for (const char *p = fmt; *p;) {
		char buf[32];
		const char *tok_end = *p == '{' ? strchr(p, '}') : NULL;
		if (tok_end) {
			const size_t len = (size_t)(tok_end - p - 1);
			const char *k = p + 1;
			buf[0] = 0;
#define TOK(name) (len == strlen(name) && strncmp(k, name, len) == 0)
			if (TOK("hh"))
				snprintf(buf, sizeof(buf), "%02lld", (long long)h);
			else if (TOK("h"))
				snprintf(buf, sizeof(buf), "%lld", (long long)h);
			else if (TOK("mm"))
				snprintf(buf, sizeof(buf), "%02lld", (long long)m);
			else if (TOK("m"))
				snprintf(buf, sizeof(buf), "%lld", (long long)m);
			else if (TOK("ss"))
				snprintf(buf, sizeof(buf), "%02lld", (long long)s);
			else if (TOK("s"))
				snprintf(buf, sizeof(buf), "%lld", (long long)s);
			else if (TOK("t"))
				snprintf(buf, sizeof(buf), "%d", cs / 10);
			else if (TOK("cs"))
				snprintf(buf, sizeof(buf), "%02d", cs);
			else if (TOK("H"))
				snprintf(buf, sizeof(buf), "%lld", (long long)h);
			else if (TOK("M"))
				snprintf(buf, sizeof(buf), "%lld", (long long)(total_s / 60));
			else if (TOK("S"))
				snprintf(buf, sizeof(buf), "%lld", (long long)total_s);
			else {
				dstr_ncat(out, p, len + 2);
				p = tok_end + 1;
				continue;
			}
#undef TOK
			dstr_cat(out, buf);
			p = tok_end + 1;
		} else {
			dstr_ncat(out, p, 1);
			p++;
		}
	}
	if (!out->array)
		dstr_copy(out, "");
}

static int64_t until_time_of_day(int hour, int minute)
{
	time_t now = time(NULL);
	struct tm lt;
#ifdef _WIN32
	localtime_s(&lt, &now);
#else
	localtime_r(&now, &lt);
#endif
	struct tm target = lt;
	target.tm_hour = hour;
	target.tm_min = minute;
	target.tm_sec = 0;
	time_t tt = mktime(&target);
	if (tt <= now && difftime(now, tt) > 12 * 3600)
		tt += 24 * 3600; /* tomorrow */
	const double diff = difftime(tt, now);
	/* subsecond: count from the wall clock second boundary */
	return diff > 0 ? (int64_t)(diff * 1e9) : 0;
}

static void switch_scene_task(void *param)
{
	char *name = param;
	obs_source_t *scene = obs_get_source_by_name(name);
	if (scene && obs_source_is_scene(scene)) {
		/* the frontend listens to the main output channel */
		obs_source_t *transition = obs_get_output_source(0);
		if (transition && obs_source_get_type(transition) == OBS_SOURCE_TYPE_TRANSITION)
			obs_transition_start(transition, OBS_TRANSITION_MODE_AUTO, 300, scene);
		else
			obs_set_output_source(0, scene);
		obs_source_release(transition);
	}
	obs_source_release(scene);
	bfree(name);
}

static void build_text(struct timer_source *t, struct dstr *out)
{
	struct dstr body = {0};
	switch (t->mode) {
	case MODE_CLOCK: {
		time_t now = time(NULL);
		struct tm lt;
#ifdef _WIN32
		localtime_s(&lt, &now);
#else
		localtime_r(&now, &lt);
#endif
		char buf[256];
		const char *fmt = t->clock_format && *t->clock_format ? t->clock_format : "%H:%M:%S";
		if (!strftime(buf, sizeof(buf), fmt, &lt))
			buf[0] = 0;
		dstr_copy(&body, buf);
		break;
	}
	case MODE_STOPWATCH:
		format_duration(&body, t->format, elapsed_ns(t));
		break;
	case MODE_COUNTDOWN:
	case MODE_COUNTDOWN_TO: {
		int64_t left = t->mode == MODE_COUNTDOWN ? t->duration_ns - elapsed_ns(t)
							  : until_time_of_day(t->target_h, t->target_m);
		if (left <= 0 && (t->mode == MODE_COUNTDOWN_TO || t->running || t->accumulated > 0)) {
			left = 0;
			t->finished = true;
		}
		if (t->finished && t->end_text && *t->end_text)
			dstr_copy(&body, t->end_text);
		else
			/* round up so 00:00 shows exactly at the end */
			format_duration(&body, t->format,
					left > 0 ? (left + 999999999LL) / 1000000000LL * 1000000000LL : 0);
		break;
	}
	}
	dstr_copy(out, t->prefix ? t->prefix : "");
	dstr_cat_dstr(out, &body);
	dstr_cat(out, t->suffix ? t->suffix : "");
	dstr_free(&body);
}

static void push_text(struct timer_source *t, bool force)
{
	struct dstr text = {0};
	build_text(t, &text);
	if (force || dstr_cmp(&t->shown, text.array ? text.array : "") != 0) {
		dstr_copy(&t->shown, text.array ? text.array : "");
		if (t->text) {
			obs_data_t *s = obs_data_create();
			obs_data_set_string(s, "text", t->shown.array);
			obs_source_update(t->text, s);
			obs_data_release(s);
		}
	}
	dstr_free(&text);
}

static void timer_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(seconds);
	struct timer_source *t = data;
	if (t->req_reset) {
		t->req_reset = false;
		timer_reset(t);
	}
	if (t->req_toggle) {
		t->req_toggle = false;
		if (t->running) {
			timer_pause(t);
		} else {
			if (t->finished)
				timer_reset(t);
			timer_start(t);
		}
	}
	push_text(t, false);

	if (t->finished && t->running && t->mode == MODE_COUNTDOWN)
		timer_pause(t);
	if (t->finished && !t->end_fired) {
		t->end_fired = true;
		blog(LOG_INFO, "[myobs-sources] timer '%s' finished", obs_source_get_name(t->self));
		if (t->end_scene && *t->end_scene && obs_source_active(t->self))
			obs_queue_task(OBS_TASK_UI, switch_scene_task, bstrdup(t->end_scene), false);
	}
}

static void forward_text_settings(struct timer_source *t, obs_data_t *settings)
{
	if (!t->text)
		return;
	obs_data_t *s = obs_data_create();
	obs_data_t *font = obs_data_get_obj(settings, S_FONT);
	if (font) {
		obs_data_set_obj(s, "font", font);
		obs_data_release(font);
	}
	const uint32_t color = (uint32_t)obs_data_get_int(settings, S_COLOR);
	const bool outline = obs_data_get_bool(settings, S_OUTLINE);
#ifdef _WIN32
	obs_data_set_int(s, "color", color & 0xFFFFFF);
	obs_data_set_int(s, "opacity", (int)(((color >> 24) & 0xFF) * 100 / 255));
	obs_data_set_bool(s, "outline", outline);
	obs_data_set_int(s, "outline_size", obs_data_get_int(settings, S_OUTLINE_SIZE));
	const uint32_t oc = (uint32_t)obs_data_get_int(settings, S_OUTLINE_COLOR);
	obs_data_set_int(s, "outline_color", oc & 0xFFFFFF);
	obs_data_set_int(s, "outline_opacity", (int)(((oc >> 24) & 0xFF) * 100 / 255));
	obs_data_set_bool(s, "antialiasing", true);
	obs_data_set_string(s, "align", "center");
#else
	obs_data_set_int(s, "color1", color);
	obs_data_set_int(s, "color2", color);
	obs_data_set_bool(s, "outline", outline);
#endif
	obs_data_set_string(s, "text", t->shown.array ? t->shown.array : "");
	obs_source_update(t->text, s);
	obs_data_release(s);
}

static void timer_update(void *data, obs_data_t *settings)
{
	struct timer_source *t = data;
	const int old_mode = t->mode;
	const int64_t old_duration = t->duration_ns;

	t->mode = (int)obs_data_get_int(settings, S_MODE);
	t->duration_ns = ((int64_t)obs_data_get_int(settings, S_HOURS) * 3600 +
			  (int64_t)obs_data_get_int(settings, S_MINUTES) * 60 + obs_data_get_int(settings, S_SECONDS)) *
			 1000000000LL;
	t->target_h = (int)obs_data_get_int(settings, S_TARGET_H);
	t->target_m = (int)obs_data_get_int(settings, S_TARGET_M);
	bfree(t->format);
	t->format = bstrdup(obs_data_get_string(settings, S_FORMAT));
	bfree(t->clock_format);
	t->clock_format = bstrdup(obs_data_get_string(settings, S_CLOCK_FORMAT));
	bfree(t->end_text);
	t->end_text = bstrdup(obs_data_get_string(settings, S_END_TEXT));
	bfree(t->end_scene);
	t->end_scene = bstrdup(obs_data_get_string(settings, S_END_SCENE));
	bfree(t->prefix);
	t->prefix = bstrdup(obs_data_get_string(settings, S_PREFIX));
	bfree(t->suffix);
	t->suffix = bstrdup(obs_data_get_string(settings, S_SUFFIX));
	t->start_on_activate = obs_data_get_bool(settings, S_START_ON_ACTIVATE);
	t->reset_on_activate = obs_data_get_bool(settings, S_RESET_ON_ACTIVATE);

	if (old_mode != t->mode || old_duration != t->duration_ns) {
		timer_pause(t);
		timer_reset(t);
	}
	forward_text_settings(t, settings);
	push_text(t, true);
}

static void hk_toggle(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		((struct timer_source *)data)->req_toggle = true;
}

static void hk_reset(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		((struct timer_source *)data)->req_reset = true;
}

static void *timer_source_create(obs_data_t *settings, obs_source_t *source)
{
	struct timer_source *t = bzalloc(sizeof(*t));
	t->self = source;
	t->mode = -1;
	obs_data_t *ts = obs_data_create();
	t->text = obs_source_create_private(TEXT_ID, "myobs timer text", ts);
	obs_data_release(ts);
	if (!t->text)
		blog(LOG_WARNING, "[myobs-sources] timer: text source '%s' is not available", TEXT_ID);
	t->hk_toggle = obs_hotkey_register_source(source, "myobs_timer.toggle", obs_module_text("Timer.StartPause"),
						  hk_toggle, t);
	t->hk_reset =
		obs_hotkey_register_source(source, "myobs_timer.reset", obs_module_text("Timer.Reset"), hk_reset, t);
	timer_update(t, settings);
	return t;
}

static void timer_destroy(void *data)
{
	struct timer_source *t = data;
	obs_hotkey_unregister(t->hk_toggle);
	obs_hotkey_unregister(t->hk_reset);
	obs_source_release(t->text);
	bfree(t->format);
	bfree(t->clock_format);
	bfree(t->end_text);
	bfree(t->end_scene);
	bfree(t->prefix);
	bfree(t->suffix);
	dstr_free(&t->shown);
	bfree(t);
}

static void timer_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct timer_source *t = data;
	if (t->text)
		obs_source_video_render(t->text);
}

static uint32_t timer_width(void *data)
{
	struct timer_source *t = data;
	return t->text ? obs_source_get_width(t->text) : 0;
}

static uint32_t timer_height(void *data)
{
	struct timer_source *t = data;
	return t->text ? obs_source_get_height(t->text) : 0;
}

static void timer_activate(void *data)
{
	struct timer_source *t = data;
	if (t->reset_on_activate) {
		timer_pause(t);
		timer_reset(t);
	}
	if (t->start_on_activate && t->mode != MODE_CLOCK && t->mode != MODE_COUNTDOWN_TO)
		timer_start(t);
}

static void timer_enum_sources(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct timer_source *t = data;
	if (t->text)
		cb(t->self, t->text, param);
}

static bool toggle_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	((struct timer_source *)data)->req_toggle = true;
	return false;
}

static bool reset_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	((struct timer_source *)data)->req_reset = true;
	return false;
}

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const int mode = (int)obs_data_get_int(settings, S_MODE);
	const bool cd = mode == MODE_COUNTDOWN, to = mode == MODE_COUNTDOWN_TO, clock = mode == MODE_CLOCK;
	obs_property_set_visible(obs_properties_get(props, S_HOURS), cd);
	obs_property_set_visible(obs_properties_get(props, S_MINUTES), cd);
	obs_property_set_visible(obs_properties_get(props, S_SECONDS), cd);
	obs_property_set_visible(obs_properties_get(props, S_TARGET_H), to);
	obs_property_set_visible(obs_properties_get(props, S_TARGET_M), to);
	obs_property_set_visible(obs_properties_get(props, S_FORMAT), !clock);
	obs_property_set_visible(obs_properties_get(props, S_CLOCK_FORMAT), clock);
	obs_property_set_visible(obs_properties_get(props, S_END_TEXT), cd || to);
	obs_property_set_visible(obs_properties_get(props, S_END_SCENE), cd || to);
	obs_property_set_visible(obs_properties_get(props, S_START_ON_ACTIVATE), cd || mode == MODE_STOPWATCH);
	obs_property_set_visible(obs_properties_get(props, S_RESET_ON_ACTIVATE), cd || mode == MODE_STOPWATCH);
	obs_property_set_visible(obs_properties_get(props, "toggle"), cd || mode == MODE_STOPWATCH);
	obs_property_set_visible(obs_properties_get(props, "reset"), cd || mode == MODE_STOPWATCH);
	return true;
}

static bool add_scene_name(void *param, obs_source_t *scene)
{
	obs_property_list_add_string(param, obs_source_get_name(scene), obs_source_get_name(scene));
	return true;
}

static obs_properties_t *timer_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_MODE, obs_module_text("Timer.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Timer.Mode.Countdown"), MODE_COUNTDOWN);
	obs_property_list_add_int(p, obs_module_text("Timer.Mode.CountdownTo"), MODE_COUNTDOWN_TO);
	obs_property_list_add_int(p, obs_module_text("Timer.Mode.Stopwatch"), MODE_STOPWATCH);
	obs_property_list_add_int(p, obs_module_text("Timer.Mode.Clock"), MODE_CLOCK);
	obs_property_set_modified_callback(p, mode_modified);

	obs_properties_add_int(props, S_HOURS, obs_module_text("Timer.Hours"), 0, 999, 1);
	obs_properties_add_int(props, S_MINUTES, obs_module_text("Timer.Minutes"), 0, 59, 1);
	obs_properties_add_int(props, S_SECONDS, obs_module_text("Timer.Seconds"), 0, 59, 1);
	obs_properties_add_int(props, S_TARGET_H, obs_module_text("Timer.TargetHour"), 0, 23, 1);
	obs_properties_add_int(props, S_TARGET_M, obs_module_text("Timer.TargetMinute"), 0, 59, 1);

	p = obs_properties_add_text(props, S_FORMAT, obs_module_text("Timer.Format"), OBS_TEXT_DEFAULT);
	obs_property_set_long_description(p, obs_module_text("Timer.Format.Tip"));
	p = obs_properties_add_text(props, S_CLOCK_FORMAT, obs_module_text("Timer.ClockFormat"), OBS_TEXT_DEFAULT);
	obs_property_set_long_description(p, obs_module_text("Timer.ClockFormat.Tip"));
	obs_properties_add_text(props, S_PREFIX, obs_module_text("Timer.Prefix"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, S_SUFFIX, obs_module_text("Timer.Suffix"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, S_END_TEXT, obs_module_text("Timer.EndText"), OBS_TEXT_DEFAULT);
	p = obs_properties_add_list(props, S_END_SCENE, obs_module_text("Timer.EndScene"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Timer.EndScene.None"), "");
	obs_enum_scenes(add_scene_name, p);

	obs_properties_add_bool(props, S_START_ON_ACTIVATE, obs_module_text("Timer.StartOnActivate"));
	obs_properties_add_bool(props, S_RESET_ON_ACTIVATE, obs_module_text("Timer.ResetOnActivate"));
	obs_properties_add_button2(props, "toggle", obs_module_text("Timer.StartPause"), toggle_clicked, data);
	obs_properties_add_button2(props, "reset", obs_module_text("Timer.Reset"), reset_clicked, data);

	obs_properties_add_font(props, S_FONT, obs_module_text("Timer.Font"));
	obs_properties_add_color_alpha(props, S_COLOR, obs_module_text("Timer.Color"));
	obs_properties_add_bool(props, S_OUTLINE, obs_module_text("Timer.Outline"));
	obs_properties_add_int(props, S_OUTLINE_SIZE, obs_module_text("Timer.OutlineSize"), 1, 20, 1);
	obs_properties_add_color_alpha(props, S_OUTLINE_COLOR, obs_module_text("Timer.OutlineColor"));
	return props;
}

static void timer_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, S_MODE, MODE_COUNTDOWN);
	obs_data_set_default_int(s, S_HOURS, 0);
	obs_data_set_default_int(s, S_MINUTES, 5);
	obs_data_set_default_int(s, S_SECONDS, 0);
	obs_data_set_default_int(s, S_TARGET_H, 20);
	obs_data_set_default_int(s, S_TARGET_M, 0);
	obs_data_set_default_string(s, S_FORMAT, "");
	obs_data_set_default_string(s, S_CLOCK_FORMAT, "%H:%M:%S");
	obs_data_set_default_string(s, S_END_TEXT, "");
	obs_data_set_default_bool(s, S_START_ON_ACTIVATE, true);
	obs_data_set_default_bool(s, S_RESET_ON_ACTIVATE, false);
	obs_data_set_default_int(s, S_COLOR, 0xFFFFFFFF);
	obs_data_set_default_bool(s, S_OUTLINE, false);
	obs_data_set_default_int(s, S_OUTLINE_SIZE, 4);
	obs_data_set_default_int(s, S_OUTLINE_COLOR, 0xFF000000);

	obs_data_t *font = obs_data_create();
#ifdef _WIN32
	obs_data_set_string(font, "face", "Segoe UI");
#else
	obs_data_set_string(font, "face", "Sans Serif");
#endif
	obs_data_set_string(font, "style", "Bold");
	obs_data_set_int(font, "size", 128);
	obs_data_set_int(font, "flags", 1); /* bold */
	obs_data_set_default_obj(s, S_FONT, font);
	obs_data_release(font);
}

struct obs_source_info myobs_timer_source = {
	.id = "myobs_timer_source",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB,
	.icon_type = OBS_ICON_TYPE_TEXT,
	.get_name = timer_get_name,
	.create = timer_source_create,
	.destroy = timer_destroy,
	.update = timer_update,
	.get_defaults = timer_defaults,
	.get_properties = timer_properties,
	.video_tick = timer_tick,
	.video_render = timer_render,
	.get_width = timer_width,
	.get_height = timer_height,
	.activate = timer_activate,
	.enum_active_sources = timer_enum_sources,
};
