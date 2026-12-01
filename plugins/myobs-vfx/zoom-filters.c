/*
 * myobs Scale to Sound and Mouse Zoom filters.
 *
 *  - Scale to Sound: the source grows and shrinks with the loudness (or the beat) of an
 *    audio source, around a chosen pivot. In "Kick drum hits" mode it punches in instantly on
 *    the frame of each kick, by the kick's strength, and eases back out over the decay time.
 *  - Mouse Zoom: for display / window / game captures. Zooms in on a hotkey or while a mouse
 *    button is held and smoothly follows the mouse, with a dead zone so small movements do
 *    not pan the view.
 */

#include "vfx-common.h"
#include "vfx-audio.h"
#include <util/dstr.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

enum stp_pivot { PV_CENTER, PV_BOTTOM, PV_TOP, PV_LEFT, PV_RIGHT };

static void pivot_point(int pivot, float cx, float cy, float *px, float *py)
{
	*px = cx * 0.5f;
	*py = cy * 0.5f;
	switch (pivot) {
	case PV_BOTTOM:
		*py = cy;
		break;
	case PV_TOP:
		*py = 0.0f;
		break;
	case PV_LEFT:
		*px = 0.0f;
		break;
	case PV_RIGHT:
		*px = cx;
		break;
	default:
		break;
	}
}

static void add_pivot_list(obs_properties_t *props)
{
	obs_property_t *p = obs_properties_add_list(props, "pivot", obs_module_text("Animate.Pivot"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Animate.Pivot.Center"), PV_CENTER);
	obs_property_list_add_int(p, obs_module_text("Animate.Pivot.Bottom"), PV_BOTTOM);
	obs_property_list_add_int(p, obs_module_text("Animate.Pivot.Top"), PV_TOP);
	obs_property_list_add_int(p, obs_module_text("ScaleSound.Pivot.Left"), PV_LEFT);
	obs_property_list_add_int(p, obs_module_text("ScaleSound.Pivot.Right"), PV_RIGHT);
}

/* ========================================================================= */
/* Scale to Sound                                                            */

struct scale_sound {
	obs_source_t *context;
	gs_texrender_t *tr_in, *tr_out;
	struct vfx_audio audio;

	float min_scale, max_scale;
	bool scale_x, scale_y, clip;
	int pivot;

	float value, scale, log_t;
};

static const char *ss_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("ScaleSound");
}

static void ss_update(void *data, obs_data_t *s)
{
	struct scale_sound *f = data;
	f->min_scale = (float)obs_data_get_double(s, "min_scale") / 100.0f;
	f->max_scale = (float)obs_data_get_double(s, "max_scale") / 100.0f;
	f->scale_x = obs_data_get_bool(s, "scale_x");
	f->scale_y = obs_data_get_bool(s, "scale_y");
	f->clip = obs_data_get_bool(s, "clip");
	f->pivot = (int)obs_data_get_int(s, "pivot");
	vfx_audio_update(&f->audio, s);
}

static void *ss_create(obs_data_t *settings, obs_source_t *context)
{
	struct scale_sound *f = bzalloc(sizeof(*f));
	f->context = context;
	f->scale = 1.0f;
	vfx_audio_init(&f->audio);
	vfx_audio_set_owner(&f->audio, context);
	obs_enter_graphics();
	f->tr_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	ss_update(f, settings);
	return f;
}

static void ss_destroy(void *data)
{
	struct scale_sound *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_texrender_destroy(f->tr_in);
	gs_texrender_destroy(f->tr_out);
	obs_leave_graphics();
	bfree(f);
}

static void ss_tick(void *data, float seconds)
{
	struct scale_sound *f = data;
	const bool hit = vfx_audio_tick(&f->audio, seconds, &f->value);
	f->scale = f->min_scale + (f->max_scale - f->min_scale) * vfx_clamp01(f->value);

	static int log_on = -1;
	if (log_on < 0)
		log_on = getenv("MYOBS_VFX_ZOOM_LOG") ? 1 : 0;
	if (log_on && hit)
		blog(LOG_INFO, "[myobs-vfx] scale to sound '%s': kick %.3f scale %.3f", obs_source_get_name(f->context),
		     f->audio.hit_strength, f->scale);
	if (log_on) {
		f->log_t += seconds;
		if (f->log_t >= 0.25f) {
			f->log_t = 0.0f;
			blog(LOG_INFO, "[myobs-vfx] scale to sound '%s': value %.2f scale %.3f",
			     obs_source_get_name(f->context), f->value, f->scale);
		}
	}
}

static void ss_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct scale_sound *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	const float sx = f->scale_x ? f->scale : 1.0f;
	const float sy = f->scale_y ? f->scale : 1.0f;
	if (!cx || !cy || (fabsf(sx - 1.0f) < 1e-4f && fabsf(sy - 1.0f) < 1e-4f)) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	gs_texture_t *tex = vfx_render_input(f->context, f->tr_in, cx, cy);
	if (!tex)
		return;

	float px, py;
	pivot_point(f->pivot, (float)cx, (float)cy, &px, &py);

	if (f->clip) {
		gs_texrender_reset(f->tr_out);
		if (!gs_texrender_begin(f->tr_out, cx, cy))
			return;
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	}
	gs_matrix_push();
	gs_matrix_translate3f(px, py, 0.0f);
	gs_matrix_scale3f(sx, sy, 1.0f);
	gs_matrix_translate3f(-px, -py, 0.0f);
	vfx_draw_texture(tex, cx, cy);
	gs_matrix_pop();
	if (f->clip) {
		gs_texrender_end(f->tr_out);
		vfx_draw_texture(gs_texrender_get_texture(f->tr_out), cx, cy);
	}
}

static obs_properties_t *ss_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	p = obs_properties_add_float_slider(props, "min_scale", obs_module_text("ScaleSound.Min"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "max_scale", obs_module_text("ScaleSound.Max"), 0.0, 300.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_bool(props, "scale_x", obs_module_text("ScaleSound.ScaleX"));
	obs_properties_add_bool(props, "scale_y", obs_module_text("ScaleSound.ScaleY"));
	add_pivot_list(props);
	obs_properties_add_bool(props, "clip", obs_module_text("ScaleSound.Clip"));
	vfx_audio_add_properties(props, NULL);
	return props;
}

static void ss_defaults(obs_data_t *s)
{
	vfx_audio_defaults(s);
	obs_data_set_default_bool(s, "ar_enabled", true);
	obs_data_set_default_int(s, "ar_react", VFX_REACT_FULL);
	obs_data_set_default_int(s, "ar_response", VFX_AUDIO_LEVEL);
	obs_data_set_default_int(s, "ar_band", VFX_AUDIO_FULL);
	obs_data_set_default_double(s, "ar_smooth", 120.0);
	obs_data_set_default_double(s, "min_scale", 100.0);
	obs_data_set_default_double(s, "max_scale", 130.0);
	obs_data_set_default_bool(s, "scale_x", true);
	obs_data_set_default_bool(s, "scale_y", true);
	obs_data_set_default_int(s, "pivot", PV_CENTER);
	obs_data_set_default_bool(s, "clip", false);
}

struct obs_source_info myobs_scale_sound_filter = {
	.id = "myobs_scale_sound_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = ss_name,
	.create = ss_create,
	.destroy = ss_destroy,
	.update = ss_update,
	.video_tick = ss_tick,
	.video_render = ss_render,
	.get_properties = ss_properties,
	.get_defaults = ss_defaults,
};

/* ========================================================================= */
/* Mouse Zoom                                                                */

enum mz_trigger { MZ_HOTKEY, MZ_HOLD_LEFT, MZ_HOLD_RIGHT, MZ_HOLD_MIDDLE, MZ_ALWAYS };
enum mz_area { MZA_AUTO, MZA_MONITOR, MZA_CUSTOM };

struct mouse_zoom {
	obs_source_t *context;
	gs_texrender_t *tr_in, *tr_out;
	obs_hotkey_id hk_toggle, hk_hold;

	/* settings */
	float zoom, zoom_time, release_delay, smooth, deadzone;
	int easing, trigger, area, monitor;
	bool follow, only_inside;
	int ax, ay, aw, ah;

	/* hotkey state */
	volatile bool toggle_req;
	volatile bool hk_held;

	/* video thread state */
	bool toggled, want_zoom;
	float release_t;
	float zt;    /* 0..1 zoom transition */
	float z;     /* current zoom factor */
	float cxp, cyp; /* view center in source pixels */
	float mx, my;   /* mouse in source pixels */
	bool mouse_in;
	float area_t; /* area refresh timer */
	long rl, rt, rw, rh; /* captured desktop area */
	bool have_area;
	float log_t;
};

static const char *mz_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("MouseZoom");
}

static void mz_update(void *data, obs_data_t *s)
{
	struct mouse_zoom *f = data;
	f->zoom = fmaxf((float)obs_data_get_double(s, "zoom"), 1.0f);
	f->zoom_time = fmaxf((float)obs_data_get_double(s, "zoom_time"), 0.01f);
	f->release_delay = fmaxf((float)obs_data_get_double(s, "release_delay"), 0.0f);
	f->smooth = (float)obs_data_get_double(s, "smooth") / 100.0f;
	f->deadzone = (float)obs_data_get_double(s, "deadzone") / 100.0f;
	f->easing = (int)obs_data_get_int(s, "easing");
	f->trigger = (int)obs_data_get_int(s, "trigger");
	f->area = (int)obs_data_get_int(s, "area");
	f->monitor = (int)obs_data_get_int(s, "monitor");
	f->follow = obs_data_get_bool(s, "follow");
	f->only_inside = obs_data_get_bool(s, "only_inside");
	f->ax = (int)obs_data_get_int(s, "area_x");
	f->ay = (int)obs_data_get_int(s, "area_y");
	f->aw = (int)obs_data_get_int(s, "area_w");
	f->ah = (int)obs_data_get_int(s, "area_h");
	f->area_t = 0.0f; /* refresh now */
}

static void hk_toggle(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct mouse_zoom *f = data;
	if (pressed)
		f->toggle_req = true;
}

static void hk_hold(void *data, obs_hotkey_id id, obs_hotkey_t *hk, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hk);
	struct mouse_zoom *f = data;
	f->hk_held = pressed;
}

static void *mz_create(obs_data_t *settings, obs_source_t *context)
{
	struct mouse_zoom *f = bzalloc(sizeof(*f));
	f->context = context;
	f->z = 1.0f;
	obs_enter_graphics();
	f->tr_in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->tr_out = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	f->hk_toggle = obs_hotkey_register_source(context, "myobs_vfx.mouse_zoom_toggle",
						  obs_module_text("MouseZoom.HotkeyToggle"), hk_toggle, f);
	f->hk_hold = obs_hotkey_register_source(context, "myobs_vfx.mouse_zoom_hold",
						obs_module_text("MouseZoom.HotkeyHold"), hk_hold, f);
	mz_update(f, settings);
	return f;
}

static void mz_destroy(void *data)
{
	struct mouse_zoom *f = data;
	obs_hotkey_unregister(f->hk_toggle);
	obs_hotkey_unregister(f->hk_hold);
	obs_enter_graphics();
	gs_texrender_destroy(f->tr_in);
	gs_texrender_destroy(f->tr_out);
	obs_leave_graphics();
	bfree(f);
}

#ifdef _WIN32
struct monitor_find {
	const char *id; /* display capture monitor_id, or NULL */
	int index, want;
	RECT rect;
	bool found;
};

static BOOL CALLBACK enum_mon(HMONITOR h, HDC hdc, LPRECT rect, LPARAM param)
{
	UNUSED_PARAMETER(hdc);
	struct monitor_find *m = (struct monitor_find *)param;
	bool match = false;
	if (m->id) {
		MONITORINFOEXA mi;
		mi.cbSize = sizeof(mi);
		if (GetMonitorInfoA(h, (LPMONITORINFO)&mi)) {
			DISPLAY_DEVICEA dev;
			dev.cb = sizeof(dev);
			if (EnumDisplayDevicesA(mi.szDevice, 0, &dev, EDD_GET_DEVICE_INTERFACE_NAME))
				match = strcmp(m->id, dev.DeviceID) == 0;
			if (!match)
				match = strcmp(m->id, mi.szDevice) == 0;
		}
	} else {
		match = m->index == m->want;
	}
	m->index++;
	if (match) {
		m->rect = *rect;
		m->found = true;
	}
	return !match;
}

static bool monitor_rect(const char *id, int index, RECT *r)
{
	struct monitor_find m = {id, 0, index, {0}, false};
	EnumDisplayMonitors(NULL, NULL, enum_mon, (LPARAM)&m);
	if (m.found)
		*r = m.rect;
	return m.found;
}

/* "title:class:exe" with ':' and '#' escaped as #3A and #22 (libobs window helpers) */
static void decode_part(struct dstr *out, const char *s, size_t len)
{
	dstr_ncopy(out, s, len);
	dstr_replace(out, "#3A", ":");
	dstr_replace(out, "#22", "#");
}

static HWND find_capture_window(const char *str)
{
	if (!str || !*str)
		return NULL;
	const char *c1 = strchr(str, ':');
	if (!c1)
		return NULL;
	const char *c2 = strchr(c1 + 1, ':');
	if (!c2)
		return NULL;
	struct dstr title = {0}, cls = {0};
	decode_part(&title, str, (size_t)(c1 - str));
	decode_part(&cls, c1 + 1, (size_t)(c2 - c1 - 1));
	wchar_t *wt = NULL, *wc = NULL;
	os_utf8_to_wcs_ptr(title.array ? title.array : "", 0, &wt);
	os_utf8_to_wcs_ptr(cls.array ? cls.array : "", 0, &wc);
	HWND h = FindWindowW(wc, wt);
	if (!h && wc && *wc)
		h = FindWindowW(wc, NULL);
	bfree(wt);
	bfree(wc);
	dstr_free(&title);
	dstr_free(&cls);
	return h;
}
#endif

/* Finds the desktop rectangle the captured image corresponds to */
static void mz_refresh_area(struct mouse_zoom *f)
{
	f->have_area = false;
	if (f->area == MZA_CUSTOM) {
		if (f->aw > 0 && f->ah > 0) {
			f->rl = f->ax;
			f->rt = f->ay;
			f->rw = f->aw;
			f->rh = f->ah;
			f->have_area = true;
		}
		return;
	}
#ifdef _WIN32
	RECT r;
	bool ok = false;
	obs_source_t *parent = obs_filter_get_parent(f->context);
	const char *id = parent ? obs_source_get_unversioned_id(parent) : NULL;
	if (f->area == MZA_MONITOR) {
		ok = monitor_rect(NULL, f->monitor, &r);
	} else if (id) {
		obs_data_t *s = obs_source_get_settings(parent);
		if (strcmp(id, "monitor_capture") == 0) {
			ok = monitor_rect(obs_data_get_string(s, "monitor_id"), 0, &r);
		} else if (strcmp(id, "window_capture") == 0 || strcmp(id, "game_capture") == 0) {
			HWND h = find_capture_window(obs_data_get_string(s, "window"));
			if (h && !IsIconic(h)) {
				const bool client = strcmp(id, "game_capture") == 0 || obs_data_get_bool(s, "client_area");
				if (client) {
					RECT cr;
					POINT tl = {0, 0};
					if (GetClientRect(h, &cr) && ClientToScreen(h, &tl)) {
						r.left = tl.x;
						r.top = tl.y;
						r.right = tl.x + cr.right;
						r.bottom = tl.y + cr.bottom;
						ok = true;
					}
				} else {
					ok = GetWindowRect(h, &r) != 0;
				}
			}
		}
		obs_data_release(s);
	}
	if (!ok && f->area == MZA_AUTO) { /* anything else: the primary monitor */
		MONITORINFO mi;
		mi.cbSize = sizeof(mi);
		const POINT origin = {0, 0};
		if (GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi)) {
			r = mi.rcMonitor;
			ok = true;
		}
	}
	if (!ok)
		return;
	f->rl = r.left;
	f->rt = r.top;
	f->rw = r.right - r.left;
	f->rh = r.bottom - r.top;
	f->have_area = f->rw > 0 && f->rh > 0;
#endif
}

static bool mouse_button_down(int trigger)
{
#ifdef _WIN32
	const bool swap = GetSystemMetrics(SM_SWAPBUTTON) != 0;
	int vk;
	switch (trigger) {
	case MZ_HOLD_LEFT:
		vk = swap ? VK_RBUTTON : VK_LBUTTON;
		break;
	case MZ_HOLD_RIGHT:
		vk = swap ? VK_LBUTTON : VK_RBUTTON;
		break;
	case MZ_HOLD_MIDDLE:
		vk = VK_MBUTTON;
		break;
	default:
		return false;
	}
	return (GetAsyncKeyState(vk) & 0x8000) != 0;
#else
	UNUSED_PARAMETER(trigger);
	return false;
#endif
}

static void mz_tick(void *data, float seconds)
{
	struct mouse_zoom *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const float cx = target ? (float)obs_source_get_base_width(target) : 0.0f;
	const float cy = target ? (float)obs_source_get_base_height(target) : 0.0f;
	if (cx <= 0.0f || cy <= 0.0f)
		return;

	f->area_t -= seconds;
	if (f->area_t <= 0.0f) {
		mz_refresh_area(f);
		f->area_t = 1.0f;
	}

	/* mouse position in source pixels */
	f->mouse_in = false;
#ifdef _WIN32
	POINT pt;
	if (f->have_area && GetCursorPos(&pt)) {
		const float u = (float)(pt.x - f->rl) / (float)f->rw;
		const float v = (float)(pt.y - f->rt) / (float)f->rh;
		f->mouse_in = u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f;
		f->mx = vfx_clamp01(u) * cx;
		f->my = vfx_clamp01(v) * cy;
	}
#endif
	if (!f->have_area) {
		f->mx = cx * 0.5f;
		f->my = cy * 0.5f;
	}

	/* zoom wanted? */
	if (f->toggle_req) {
		f->toggle_req = false;
		f->toggled = !f->toggled;
	}
	bool want = f->toggled || f->hk_held || f->trigger == MZ_ALWAYS;
	if (mouse_button_down(f->trigger) && (f->mouse_in || !f->only_inside))
		want = true;
	if (want) {
		f->release_t = f->release_delay;
	} else if (f->want_zoom && f->release_t > 0.0f && f->trigger >= MZ_HOLD_LEFT && f->trigger <= MZ_HOLD_MIDDLE) {
		f->release_t -= seconds; /* stay zoomed a moment after letting go */
		want = f->release_t > 0.0f;
	}
	if (want && f->zt <= 0.0f) { /* zooming in from 1x: start centered on the mouse */
		f->cxp = f->mx;
		f->cyp = f->my;
	}
	f->want_zoom = want;

	const float step = seconds / f->zoom_time;
	f->zt = vfx_clamp01(f->zt + (want ? step : -step));
	f->z = 1.0f + (f->zoom - 1.0f) * vfx_ease(f->easing, f->zt);

	/* follow: keep the mouse inside the central (dead zone) part of the view */
	const float vw = cx / f->z, vh = cy / f->z;
	if (f->follow && f->zt > 0.0f) {
		float dx = f->cxp, dy = f->cyp;
		const float hx = vw * 0.5f * f->deadzone, hy = vh * 0.5f * f->deadzone;
		if (f->mx > f->cxp + hx)
			dx = f->mx - hx;
		else if (f->mx < f->cxp - hx)
			dx = f->mx + hx;
		if (f->my > f->cyp + hy)
			dy = f->my - hy;
		else if (f->my < f->cyp - hy)
			dy = f->my + hy;
		const float speed = 1.0f + 24.0f * powf(1.0f - vfx_clamp01(f->smooth), 1.5f);
		const float k = 1.0f - expf(-speed * seconds);
		f->cxp += (dx - f->cxp) * k;
		f->cyp += (dy - f->cyp) * k;
	}
	/* keep the view inside the image */
	f->cxp = fminf(fmaxf(f->cxp, vw * 0.5f), cx - vw * 0.5f);
	f->cyp = fminf(fmaxf(f->cyp, vh * 0.5f), cy - vh * 0.5f);

	static int log_on = -1;
	if (log_on < 0)
		log_on = getenv("MYOBS_VFX_ZOOM_LOG") ? 1 : 0;
	if (log_on) {
		f->log_t += seconds;
		if (f->log_t >= 0.5f) {
			f->log_t = 0.0f;
			blog(LOG_INFO,
			     "[myobs-vfx] mouse zoom '%s': area %s %ld,%ld %ldx%ld mouse %.0f,%.0f (%s) zoom %.2f center %.0f,%.0f",
			     obs_source_get_name(f->context), f->have_area ? "ok" : "none", f->rl, f->rt, f->rw, f->rh,
			     f->mx, f->my, f->mouse_in ? "in" : "out", f->z, f->cxp, f->cyp);
		}
	}
}

static void mz_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct mouse_zoom *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy || f->z <= 1.0001f) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	gs_texture_t *tex = vfx_render_input(f->context, f->tr_in, cx, cy);
	if (!tex)
		return;

	gs_texrender_reset(f->tr_out);
	if (!gs_texrender_begin(f->tr_out, cx, cy))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	const float vw = (float)cx / f->z, vh = (float)cy / f->z;
	gs_matrix_push();
	gs_matrix_scale3f(f->z, f->z, 1.0f);
	gs_matrix_translate3f(-(f->cxp - vw * 0.5f), -(f->cyp - vh * 0.5f), 0.0f);
	vfx_draw_texture(tex, cx, cy);
	gs_matrix_pop();
	gs_texrender_end(f->tr_out);

	vfx_draw_texture(gs_texrender_get_texture(f->tr_out), cx, cy);
}

static bool mz_btn_toggle(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct mouse_zoom *f = data;
	if (f)
		f->toggle_req = true;
	return false;
}

static bool mz_area_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int area = (int)obs_data_get_int(s, "area");
	obs_property_set_visible(obs_properties_get(props, "monitor"), area == MZA_MONITOR);
	obs_property_set_visible(obs_properties_get(props, "area_x"), area == MZA_CUSTOM);
	obs_property_set_visible(obs_properties_get(props, "area_y"), area == MZA_CUSTOM);
	obs_property_set_visible(obs_properties_get(props, "area_w"), area == MZA_CUSTOM);
	obs_property_set_visible(obs_properties_get(props, "area_h"), area == MZA_CUSTOM);
	return true;
}

#ifdef _WIN32
static BOOL CALLBACK list_mon(HMONITOR h, HDC hdc, LPRECT rect, LPARAM param)
{
	UNUSED_PARAMETER(h);
	UNUSED_PARAMETER(hdc);
	obs_property_t *list = (obs_property_t *)param;
	const size_t n = obs_property_list_item_count(list);
	struct dstr s = {0};
	dstr_printf(&s, "%s %d: %ldx%ld @ %ld,%ld", obs_module_text("MouseZoom.Monitor"), (int)n + 1,
		    rect->right - rect->left, rect->bottom - rect->top, rect->left, rect->top);
	obs_property_list_add_int(list, s.array, (long long)n);
	dstr_free(&s);
	return TRUE;
}
#endif

static obs_properties_t *mz_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_float_slider(props, "zoom", obs_module_text("MouseZoom.Zoom"), 1.1, 8.0, 0.05);
	obs_property_float_set_suffix(p, "x");
	p = obs_properties_add_list(props, "trigger", obs_module_text("MouseZoom.Trigger"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Trigger.Hotkey"), MZ_HOTKEY);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Trigger.Left"), MZ_HOLD_LEFT);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Trigger.Right"), MZ_HOLD_RIGHT);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Trigger.Middle"), MZ_HOLD_MIDDLE);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Trigger.Always"), MZ_ALWAYS);
	p = obs_properties_add_float_slider(props, "release_delay", obs_module_text("MouseZoom.ReleaseDelay"), 0.0,
					    10.0, 0.1);
	obs_property_float_set_suffix(p, " s");
	obs_properties_add_bool(props, "only_inside", obs_module_text("MouseZoom.OnlyInside"));
	p = obs_properties_add_float_slider(props, "zoom_time", obs_module_text("MouseZoom.ZoomTime"), 0.05, 3.0,
					    0.05);
	obs_property_float_set_suffix(p, " s");
	vfx_add_easing_list(props, "easing");

	obs_properties_t *g = obs_properties_create();
	p = obs_properties_add_float_slider(g, "smooth", obs_module_text("MouseZoom.Smooth"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "deadzone", obs_module_text("MouseZoom.Deadzone"), 0.0, 90.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_properties_add_group(props, "follow", obs_module_text("MouseZoom.Follow"), OBS_GROUP_CHECKABLE, g);

	p = obs_properties_add_list(props, "area", obs_module_text("MouseZoom.Area"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Area.Auto"), MZA_AUTO);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Area.Monitor"), MZA_MONITOR);
	obs_property_list_add_int(p, obs_module_text("MouseZoom.Area.Custom"), MZA_CUSTOM);
	obs_property_set_modified_callback(p, mz_area_modified);
	p = obs_properties_add_list(props, "monitor", obs_module_text("MouseZoom.Monitor"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
#ifdef _WIN32
	EnumDisplayMonitors(NULL, NULL, list_mon, (LPARAM)p);
#endif
	obs_properties_add_int(props, "area_x", obs_module_text("MouseZoom.AreaX"), -100000, 100000, 1);
	obs_properties_add_int(props, "area_y", obs_module_text("MouseZoom.AreaY"), -100000, 100000, 1);
	obs_properties_add_int(props, "area_w", obs_module_text("MouseZoom.AreaW"), 0, 100000, 1);
	obs_properties_add_int(props, "area_h", obs_module_text("MouseZoom.AreaH"), 0, 100000, 1);

	obs_properties_add_button2(props, "test", obs_module_text("MouseZoom.Test"), mz_btn_toggle, data);
	obs_properties_add_text(props, "hk_info", obs_module_text("MouseZoom.HotkeyInfo"), OBS_TEXT_INFO);
	return props;
}

static void mz_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "zoom", 2.0);
	obs_data_set_default_int(s, "trigger", MZ_HOTKEY);
	obs_data_set_default_double(s, "release_delay", 0.6);
	obs_data_set_default_bool(s, "only_inside", true);
	obs_data_set_default_double(s, "zoom_time", 0.35);
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_CUBIC);
	obs_data_set_default_bool(s, "follow", true);
	obs_data_set_default_double(s, "smooth", 60.0);
	obs_data_set_default_double(s, "deadzone", 30.0);
	obs_data_set_default_int(s, "area", MZA_AUTO);
	obs_data_set_default_int(s, "monitor", 0);
}

struct obs_source_info myobs_mouse_zoom_filter = {
	.id = "myobs_mouse_zoom_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = mz_name,
	.create = mz_create,
	.destroy = mz_destroy,
	.update = mz_update,
	.video_tick = mz_tick,
	.video_render = mz_render,
	.get_properties = mz_properties,
	.get_defaults = mz_defaults,
};
