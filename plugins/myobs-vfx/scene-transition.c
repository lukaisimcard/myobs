/*
 * myobs Scene Transition: plays any scene (or source) on top of the transition, like a stinger
 * that is built from live OBS content (Animate/Move filters, media, text...).
 *
 * - Scene is activated for the length of the transition, so filters with "scene goes live"
 *   triggers start, and media sources inside it can be restarted.
 * - Under it a base transition switches A to B around a cut point: cut, fade, wipe, slide,
 *   push or zoom, over a configurable window, with easing.
 * - Overlay can fade in/out; its audio can be mixed in; A/B audio cross-fades at the cut.
 * - Duration: the frontend's transition duration, or a fixed custom one.
 */

#include "vfx-common.h"
#include <util/threading.h>

enum st_base {
	STB_CUT,
	STB_FADE,
	STB_WIPE,
	STB_SLIDE,
	STB_PUSH,
	STB_ZOOM,
};

enum st_audio {
	STA_CUT,     /* switch at the cut point (short cross-fade) */
	STA_FADE,    /* cross-fade over the whole transition */
	STA_DIP,     /* fade A out until the cut, then fade B in */
};

struct scene_trans {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_texrender_t *tr_ov;

	pthread_mutex_t mutex;
	obs_weak_source_t *overlay; /* resolved at transition start */
	char *overlay_name;
	obs_source_t *active;       /* strong ref while transitioning */

	bool custom_duration;
	uint32_t duration_ms;
	float cut;      /* 0..1 */
	int base;
	int dir;        /* 0 left, 1 right, 2 up, 3 down */
	float window;   /* 0..1 of duration */
	float softness;
	int easing;
	float fade_in, fade_out; /* 0..1 of duration */
	bool restart_media;
	bool overlay_audio;
	int audio_mode;
};

static void st_stop(void *data);

static const char *st_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("SceneTransition");
}

static void st_update(void *data, obs_data_t *s)
{
	struct scene_trans *st = data;
	const char *name = obs_data_get_string(s, "scene");

	pthread_mutex_lock(&st->mutex);
	if (!st->overlay_name || strcmp(st->overlay_name, name) != 0) {
		bfree(st->overlay_name);
		st->overlay_name = bstrdup(name);
		obs_weak_source_release(st->overlay);
		st->overlay = NULL;
	}
	pthread_mutex_unlock(&st->mutex);

	st->custom_duration = obs_data_get_bool(s, "custom_duration");
	st->duration_ms = (uint32_t)obs_data_get_int(s, "duration");
	st->cut = vfx_clamp01((float)obs_data_get_double(s, "cut_point") / 100.0f);
	st->base = (int)obs_data_get_int(s, "base");
	st->dir = (int)obs_data_get_int(s, "direction");
	st->window = vfx_clamp01((float)obs_data_get_double(s, "window") / 100.0f);
	st->softness = vfx_clamp01((float)obs_data_get_double(s, "softness") / 100.0f);
	st->easing = (int)obs_data_get_int(s, "easing");
	st->fade_in = vfx_clamp01((float)obs_data_get_double(s, "fade_in") / 100.0f);
	st->fade_out = vfx_clamp01((float)obs_data_get_double(s, "fade_out") / 100.0f);
	st->restart_media = obs_data_get_bool(s, "restart_media");
	st->overlay_audio = obs_data_get_bool(s, "overlay_audio");
	st->audio_mode = (int)obs_data_get_int(s, "audio_mode");

	if (st->custom_duration && st->duration_ms > 0)
		obs_transition_enable_fixed(st->source, true, st->duration_ms);
	else
		obs_transition_enable_fixed(st->source, false, 0);
}

/* strong ref to the overlay source, resolving it by name when needed */
static obs_source_t *get_overlay(struct scene_trans *st)
{
	obs_source_t *src = NULL;
	pthread_mutex_lock(&st->mutex);
	if (st->overlay)
		src = obs_weak_source_get_source(st->overlay);
	if (!src && st->overlay_name && *st->overlay_name) {
		src = obs_get_source_by_name(st->overlay_name);
		if (src == st->source) {
			obs_source_release(src);
			src = NULL;
		}
		if (src) {
			obs_weak_source_release(st->overlay);
			st->overlay = obs_source_get_weak_source(src);
		}
	}
	pthread_mutex_unlock(&st->mutex);
	return src;
}

static void st_destroy(void *data)
{
	struct scene_trans *st = data;
	st_stop(st);
	obs_weak_source_release(st->overlay);
	bfree(st->overlay_name);
	obs_enter_graphics();
	gs_effect_destroy(st->effect);
	gs_texrender_destroy(st->tr_ov);
	obs_leave_graphics();
	pthread_mutex_destroy(&st->mutex);
	bfree(st);
}

static void *st_create(obs_data_t *settings, obs_source_t *source)
{
	struct scene_trans *st = bzalloc(sizeof(*st));
	st->source = source;
	pthread_mutex_init_value(&st->mutex);
	if (pthread_mutex_init(&st->mutex, NULL) != 0) {
		bfree(st);
		return NULL;
	}
	obs_enter_graphics();
	st->effect = vfx_load_effect("scenetrans.effect");
	st->tr_ov = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	if (!st->effect) {
		st_destroy(st);
		return NULL;
	}
	st_update(st, settings);
	return st;
}

/* ------------------------------------------------------------------------- */
/* start / stop */

/* strong ref to the overlay while a transition runs, or NULL (any thread) */
static obs_source_t *get_active(struct scene_trans *st)
{
	pthread_mutex_lock(&st->mutex);
	obs_source_t *ov = st->active ? obs_source_get_ref(st->active) : NULL;
	pthread_mutex_unlock(&st->mutex);
	return ov;
}

static void st_stop(void *data)
{
	struct scene_trans *st = data;
	pthread_mutex_lock(&st->mutex);
	obs_source_t *ov = st->active;
	st->active = NULL;
	pthread_mutex_unlock(&st->mutex);
	if (ov) {
		obs_source_remove_active_child(st->source, ov);
		obs_source_release(ov);
	}
}

static void restart_media_cb_scene(obs_scene_t *scene);

static bool restart_item(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	UNUSED_PARAMETER(param);
	obs_source_t *src = obs_sceneitem_get_source(item);
	if (!src || !obs_sceneitem_visible(item))
		return true;
	if (obs_source_get_output_flags(src) & OBS_SOURCE_CONTROLLABLE_MEDIA)
		obs_source_media_restart(src);
	obs_scene_t *sub = obs_scene_from_source(src);
	if (!sub)
		sub = obs_group_from_source(src);
	if (sub)
		restart_media_cb_scene(sub);
	return true;
}

static void restart_media_cb_scene(obs_scene_t *scene)
{
	obs_scene_enum_items(scene, restart_item, NULL);
}

static void restart_media(obs_source_t *src)
{
	if (obs_source_get_output_flags(src) & OBS_SOURCE_CONTROLLABLE_MEDIA)
		obs_source_media_restart(src);
	obs_scene_t *scene = obs_scene_from_source(src);
	if (scene)
		restart_media_cb_scene(scene);
}

static void st_start(void *data)
{
	struct scene_trans *st = data;
	st_stop(st);
	obs_source_t *ov = get_overlay(st);
	if (!ov)
		return;
	if (!obs_source_add_active_child(st->source, ov)) {
		/* would be a loop (overlay contains this transition) */
		obs_source_release(ov);
		return;
	}
	if (st->restart_media)
		restart_media(ov);
	pthread_mutex_lock(&st->mutex);
	st->active = ov;
	pthread_mutex_unlock(&st->mutex);
}


static void st_enum_active(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct scene_trans *st = data;
	obs_source_t *ov = get_active(st);
	if (ov) {
		cb(st->source, ov, param);
		obs_source_release(ov);
	}
}

/* ------------------------------------------------------------------------- */
/* video */

/* base A->B progress at transition time t */
static float base_progress(const struct scene_trans *st, float t)
{
	float lo = st->cut - st->window * 0.5f;
	float hi = st->cut + st->window * 0.5f;
	if (lo < 0.0f) {
		hi -= lo;
		lo = 0.0f;
	}
	if (hi > 1.0f) {
		lo -= hi - 1.0f;
		hi = 1.0f;
	}
	if (lo < 0.0f)
		lo = 0.0f;
	if (hi - lo < 0.0001f)
		return t < st->cut ? 0.0f : 1.0f;
	return vfx_ease(st->easing, vfx_clamp01((t - lo) / (hi - lo)));
}

static void st_mix(void *data, gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx, uint32_t cy)
{
	struct scene_trans *st = data;
	gs_effect_t *e = st->effect;
	static const float dirs[4][2] = {{-1.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, -1.0f}, {0.0f, 1.0f}};
	const int di = st->dir < 0 || st->dir > 3 ? 0 : st->dir;
	struct vec2 d;
	/* the wipe edge / sliding content moves towards dir */
	vec2_set(&d, dirs[di][0], dirs[di][1]);

	int mode = 0;
	switch (st->base) {
	case STB_WIPE:
		mode = 1;
		break;
	case STB_SLIDE:
		mode = 2;
		break;
	case STB_PUSH:
		mode = 3;
		break;
	case STB_ZOOM:
		mode = 4;
		break;
	default:
		mode = 0;
	}

	gs_effect_set_texture(gs_effect_get_param_by_name(e, "tex_a"), a);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "tex_b"), b);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "progress"), base_progress(st, t));
	gs_effect_set_int(gs_effect_get_param_by_name(e, "mode"), mode);
	gs_effect_set_vec2(gs_effect_get_param_by_name(e, "dir"), &d);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "softness"), st->softness);
	while (gs_effect_loop(e, "Mix"))
		gs_draw_sprite(NULL, 0, cx, cy);
}

static float overlay_opacity(const struct scene_trans *st, float t)
{
	float o = 1.0f;
	if (st->fade_in > 0.0f)
		o *= vfx_clamp01(t / st->fade_in);
	if (st->fade_out > 0.0f)
		o *= vfx_clamp01((1.0f - t) / st->fade_out);
	return o;
}

static void draw_overlay(struct scene_trans *st, obs_source_t *ov, float t)
{
	const uint32_t cx = obs_source_get_width(st->source);
	const uint32_t cy = obs_source_get_height(st->source);
	const uint32_t ocx = obs_source_get_width(ov);
	const uint32_t ocy = obs_source_get_height(ov);
	const float op = overlay_opacity(st, t);
	if (!cx || !cy || !ocx || !ocy || op <= 0.0f)
		return;

	gs_texrender_reset(st->tr_ov);
	if (!gs_texrender_begin(st->tr_ov, cx, cy))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)ocx, 0.0f, (float)ocy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(ov);
	gs_blend_state_pop();
	gs_texrender_end(st->tr_ov);

	gs_texture_t *tex = gs_texrender_get_texture(st->tr_ov);
	if (!tex)
		return;
	gs_effect_t *e = st->effect;
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "image"), tex);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "opacity"), op);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(e, "Overlay"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
}

static void st_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct scene_trans *st = data;
	const float t = obs_transition_get_time(st->source);

	if (st->base == STB_CUT) {
		if (!obs_transition_video_render_direct(st->source,
							t < st->cut ? OBS_TRANSITION_SOURCE_A : OBS_TRANSITION_SOURCE_B))
			return;
	} else {
		obs_transition_video_render(st->source, st_mix);
	}

	obs_source_t *ov = get_active(st);
	if (ov) {
		if (t > 0.0f && t < 1.0f)
			draw_overlay(st, ov, t);
		obs_source_release(ov);
	}
}

static enum gs_color_space st_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);
	struct scene_trans *st = data;
	return obs_transition_video_get_color_space(st->source);
}

/* ------------------------------------------------------------------------- */
/* audio */

static float audio_a(void *data, float t)
{
	struct scene_trans *st = data;
	const float c = st->cut;
	switch (st->audio_mode) {
	case STA_FADE:
		return 1.0f - t;
	case STA_DIP:
		return c > 0.0f ? 1.0f - vfx_clamp01(t / c) : 0.0f;
	default: /* 5% cross-fade around the cut */
		return 1.0f - vfx_clamp01((t - c) / 0.05f + 0.5f);
	}
}

static float audio_b(void *data, float t)
{
	struct scene_trans *st = data;
	const float c = st->cut;
	switch (st->audio_mode) {
	case STA_FADE:
		return t;
	case STA_DIP:
		return c < 1.0f ? vfx_clamp01((t - c) / (1.0f - c)) : 1.0f;
	default:
		return vfx_clamp01((t - c) / 0.05f + 0.5f);
	}
}

static bool st_audio_render(void *data, uint64_t *ts_out, struct obs_source_audio_mix *audio, uint32_t mixers,
			    size_t channels, size_t sample_rate)
{
	struct scene_trans *st = data;
	obs_source_t *ov = st->overlay_audio ? get_active(st) : NULL;
	uint64_t ts = 0;
	if (ov && !obs_source_audio_pending(ov))
		ts = obs_source_get_audio_timestamp(ov);

	bool ok = obs_transition_audio_render(st->source, ts_out, audio, mixers, channels, sample_rate, audio_a,
					      audio_b);
	if (!ov || !ts) {
		obs_source_release(ov);
		return ok;
	}
	if (!*ts_out || ts < *ts_out)
		*ts_out = ts;

	struct obs_source_audio_mix child;
	obs_source_get_audio_mix(ov, &child);
	for (size_t mix = 0; mix < MAX_AUDIO_MIXES; mix++) {
		if ((mixers & (1 << mix)) == 0)
			continue;
		for (size_t ch = 0; ch < channels; ch++) {
			float *out = audio->output[mix].data[ch];
			const float *in = child.output[mix].data[ch];
			for (size_t i = 0; i < AUDIO_OUTPUT_FRAMES; i++)
				out[i] += in[i];
		}
	}
	obs_source_release(ov);
	return true;
}

/* ------------------------------------------------------------------------- */
/* properties */

static bool add_scene_name(void *param, obs_source_t *src)
{
	obs_property_t *p = param;
	const char *n = obs_source_get_name(src);
	if (n && *n)
		obs_property_list_add_string(p, n, n);
	return true;
}

static bool add_source_name(void *param, obs_source_t *src)
{
	if ((obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) == 0)
		return true;
	if (obs_source_get_type(src) != OBS_SOURCE_TYPE_INPUT)
		return true;
	return add_scene_name(param, src);
}

static bool base_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int base = (int)obs_data_get_int(s, "base");
	obs_property_set_visible(obs_properties_get(props, "window"), base != STB_CUT);
	obs_property_set_visible(obs_properties_get(props, "easing"), base != STB_CUT);
	obs_property_set_visible(obs_properties_get(props, "direction"),
				 base == STB_WIPE || base == STB_SLIDE || base == STB_PUSH);
	obs_property_set_visible(obs_properties_get(props, "softness"), base == STB_WIPE);
	return true;
}

static bool duration_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	obs_property_set_visible(obs_properties_get(props, "duration"), obs_data_get_bool(s, "custom_duration"));
	return true;
}

static obs_properties_t *st_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();

	obs_property_t *p = obs_properties_add_list(props, "scene", obs_module_text("SceneTrans.Scene"),
						    OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("SceneTrans.None"), "");
	obs_enum_scenes(add_scene_name, p);
	obs_enum_sources(add_source_name, p);
	obs_property_set_long_description(p, obs_module_text("SceneTrans.Scene.Tip"));

	obs_properties_add_bool(props, "restart_media", obs_module_text("SceneTrans.RestartMedia"));
	obs_properties_add_bool(props, "overlay_audio", obs_module_text("SceneTrans.OverlayAudio"));

	p = obs_properties_add_bool(props, "custom_duration", obs_module_text("SceneTrans.CustomDuration"));
	obs_property_set_modified_callback(p, duration_modified);
	p = obs_properties_add_int(props, "duration", obs_module_text("SceneTrans.Duration"), 50, 60000, 50);
	obs_property_int_set_suffix(p, " ms");

	p = obs_properties_add_float_slider(props, "cut_point", obs_module_text("SceneTrans.CutPoint"), 0.0, 100.0,
					    0.5);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_list(props, "base", obs_module_text("SceneTrans.Base"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Base.Cut"), STB_CUT);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Base.Fade"), STB_FADE);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Base.Wipe"), STB_WIPE);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Base.Slide"), STB_SLIDE);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Base.Push"), STB_PUSH);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Base.Zoom"), STB_ZOOM);
	obs_property_set_modified_callback(p, base_modified);

	p = obs_properties_add_list(props, "direction", obs_module_text("SceneTrans.Direction"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Direction.Left"), 0);
	obs_property_list_add_int(p, obs_module_text("Direction.Right"), 1);
	obs_property_list_add_int(p, obs_module_text("Direction.Up"), 2);
	obs_property_list_add_int(p, obs_module_text("Direction.Down"), 3);

	p = obs_properties_add_float_slider(props, "window", obs_module_text("SceneTrans.Window"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, obs_module_text("SceneTrans.Window.Tip"));
	vfx_add_easing_list(props, "easing");
	p = obs_properties_add_float_slider(props, "softness", obs_module_text("SceneTrans.Softness"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_float_slider(props, "fade_in", obs_module_text("SceneTrans.FadeIn"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "fade_out", obs_module_text("SceneTrans.FadeOut"), 0.0, 100.0,
					    1.0);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_list(props, "audio_mode", obs_module_text("SceneTrans.Audio"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Audio.Cut"), STA_CUT);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Audio.Fade"), STA_FADE);
	obs_property_list_add_int(p, obs_module_text("SceneTrans.Audio.Dip"), STA_DIP);
	return props;
}

static void st_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "scene", "");
	obs_data_set_default_bool(s, "restart_media", true);
	obs_data_set_default_bool(s, "overlay_audio", true);
	obs_data_set_default_bool(s, "custom_duration", false);
	obs_data_set_default_int(s, "duration", 1500);
	obs_data_set_default_double(s, "cut_point", 50.0);
	obs_data_set_default_int(s, "base", STB_FADE);
	obs_data_set_default_int(s, "direction", 0);
	obs_data_set_default_double(s, "window", 20.0);
	obs_data_set_default_double(s, "softness", 10.0);
	obs_data_set_default_int(s, "easing", VFX_EASE_IN_OUT_SINE);
	obs_data_set_default_double(s, "fade_in", 0.0);
	obs_data_set_default_double(s, "fade_out", 0.0);
	obs_data_set_default_int(s, "audio_mode", STA_CUT);
}

struct obs_source_info myobs_scene_transition = {
	.id = "myobs_scene_transition",
	.type = OBS_SOURCE_TYPE_TRANSITION,
	.get_name = st_name,
	.create = st_create,
	.destroy = st_destroy,
	.update = st_update,
	.video_render = st_video_render,
	.audio_render = st_audio_render,
	.get_properties = st_properties,
	.get_defaults = st_defaults,
	.enum_active_sources = st_enum_active,
	.transition_start = st_start,
	.transition_stop = st_stop,
	.video_get_color_space = st_color_space,
};
