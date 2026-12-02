/*
 * myobs Stroke / Glow / Shadow filter (improves on FiniteSingularity's Stroke Glow Shadow).
 *
 * One jump-flood distance field of the source's alpha (both sides as offsets in one RGBA16F texture,
 * log2(range) passes) drives everything: outer / inner / centered stroke up to 100 px with
 * solid, gradient or animated rainbow fill and an offset, outer and inner glow with pulse and
 * audio react, and a soft drop shadow of the shape plus its stroke. The canvas can grow so
 * nothing gets cut off at the source's edges.
 */

#include "vfx-common.h"
#include "vfx-audio.h"

enum sgs_pos { SP_OUTER, SP_INNER, SP_CENTER };
enum sgs_fill { SF_SOLID, SF_GRADIENT, SF_RAINBOW };

struct sgs_filter {
	obs_source_t *context;
	gs_effect_t *effect;
	struct vfx_audio audio;

	/* settings */
	bool stroke, glow, iglow, shadow, expand;
	int pos, fill;
	float width, offset, stroke_op;
	struct vec4 c1, c2;
	float fill_angle, rainbow_size, rainbow_speed;
	float glow_size, glow_int, glow_soft, glow_pulse, glow_pulse_hz;
	struct vec4 glow_color;
	float iglow_size, iglow_int;
	struct vec4 iglow_color;
	float sh_angle, sh_dist, sh_blur;
	struct vec4 sh_color;
	float src_op;
	float ar_glow, ar_stroke;

	uint32_t pad;
	float range_out, range_in;

	/* state */
	float time, ar_value;
};

static const char *sgs_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("SGS");
}

/* outer extent of the stroke (px beyond the shape edge) for a given width */
static float stroke_outer(const struct sgs_filter *f, float w)
{
	if (!f->stroke)
		return 0.0f;
	switch (f->pos) {
	case SP_OUTER:
		return f->offset + w;
	case SP_CENTER:
		return fmaxf(f->offset + w * 0.5f, 0.0f);
	default:
		return 0.0f;
	}
}

static float stroke_inner(const struct sgs_filter *f, float w)
{
	if (!f->stroke)
		return 0.0f;
	switch (f->pos) {
	case SP_INNER:
		return f->offset + w;
	case SP_CENTER:
		return fmaxf(w * 0.5f - f->offset, 0.0f);
	default:
		return 0.0f;
	}
}

static void sgs_update(void *data, obs_data_t *s)
{
	struct sgs_filter *f = data;
	f->stroke = obs_data_get_bool(s, "stroke");
	f->glow = obs_data_get_bool(s, "glow");
	f->iglow = obs_data_get_bool(s, "iglow");
	f->shadow = obs_data_get_bool(s, "shadow");
	f->expand = obs_data_get_bool(s, "expand");
	f->pos = (int)obs_data_get_int(s, "stroke_pos");
	f->fill = (int)obs_data_get_int(s, "fill_type");
	f->width = (float)obs_data_get_double(s, "stroke_width");
	f->offset = (float)obs_data_get_double(s, "stroke_offset");
	f->stroke_op = (float)obs_data_get_double(s, "stroke_opacity") / 100.0f;
	vfx_color_from_int(&f->c1, obs_data_get_int(s, "stroke_color"));
	vfx_color_from_int(&f->c2, obs_data_get_int(s, "stroke_color2"));
	f->fill_angle = (float)obs_data_get_double(s, "fill_angle");
	f->rainbow_size = fmaxf((float)obs_data_get_double(s, "rainbow_size"), 1.0f);
	f->rainbow_speed = (float)obs_data_get_double(s, "rainbow_speed");
	f->glow_size = (float)obs_data_get_double(s, "glow_size");
	f->glow_int = (float)obs_data_get_double(s, "glow_intensity") / 100.0f;
	f->glow_soft = (float)obs_data_get_double(s, "glow_softness") / 100.0f;
	f->glow_pulse = (float)obs_data_get_double(s, "glow_pulse") / 100.0f;
	f->glow_pulse_hz = (float)obs_data_get_double(s, "glow_pulse_speed");
	vfx_color_from_int(&f->glow_color, obs_data_get_int(s, "glow_color"));
	f->iglow_size = (float)obs_data_get_double(s, "iglow_size");
	f->iglow_int = (float)obs_data_get_double(s, "iglow_intensity") / 100.0f;
	vfx_color_from_int(&f->iglow_color, obs_data_get_int(s, "iglow_color"));
	f->sh_angle = (float)obs_data_get_double(s, "shadow_angle");
	f->sh_dist = (float)obs_data_get_double(s, "shadow_distance");
	f->sh_blur = (float)obs_data_get_double(s, "shadow_blur");
	vfx_color_from_int(&f->sh_color, obs_data_get_int(s, "shadow_color"));
	f->src_op = (float)obs_data_get_double(s, "source_opacity") / 100.0f;
	f->ar_glow = (float)obs_data_get_double(s, "ar_glow") / 100.0f;
	f->ar_stroke = (float)obs_data_get_double(s, "ar_stroke") / 100.0f;
	vfx_audio_update(&f->audio, s);

	/* worst case reach (audio boost included) so the canvas never changes size while playing */
	const bool ar = obs_data_get_bool(s, "ar_enabled");
	const float wmax = f->width * (1.0f + (ar ? f->ar_stroke : 0.0f));
	const float so = stroke_outer(f, wmax);
	float out = so;
	if (f->glow)
		out = fmaxf(out, so + f->glow_size * (1.0f + (ar ? 0.5f * f->ar_glow : 0.0f)));
	float reach = out;
	if (f->shadow) {
		out = fmaxf(out, so + f->sh_blur);
		reach = fmaxf(reach, so + f->sh_dist + f->sh_blur);
	}
	float in = stroke_inner(f, wmax);
	if (f->iglow)
		in += f->iglow_size;
	f->range_out = out;
	f->range_in = in;
	f->pad = f->expand ? (uint32_t)fminf(ceilf(reach + 2.0f), 600.0f) : 0;
}

static void sgs_destroy(void *data)
{
	struct sgs_filter *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void *sgs_create(obs_data_t *settings, obs_source_t *context)
{
	struct sgs_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	vfx_audio_init(&f->audio);
	obs_enter_graphics();
	f->effect = vfx_load_effect("sgs.effect");
	obs_leave_graphics();
	if (!f->effect) {
		sgs_destroy(f);
		return NULL;
	}
	sgs_update(f, settings);
	return f;
}

static void sgs_tick(void *data, float seconds)
{
	struct sgs_filter *f = data;
	f->time += seconds;
	if (f->time > 36000.0f)
		f->time -= 36000.0f;
	vfx_audio_tick(&f->audio, seconds, &f->ar_value);
}

static uint32_t sgs_width(void *data)
{
	struct sgs_filter *f = data;
	obs_source_t *t = obs_filter_get_target(f->context);
	const uint32_t w = t ? obs_source_get_base_width(t) : 0;
	return w ? w + 2 * f->pad : 0;
}

static uint32_t sgs_height(void *data)
{
	struct sgs_filter *f = data;
	obs_source_t *t = obs_filter_get_target(f->context);
	const uint32_t h = t ? obs_source_get_base_height(t) : 0;
	return h ? h + 2 * f->pad : 0;
}

static void set_f(gs_effect_t *e, const char *n, float v)
{
	gs_effect_set_float(gs_effect_get_param_by_name(e, n), v);
}

static void set_v2(gs_effect_t *e, const char *n, float x, float y)
{
	struct vec2 v;
	vec2_set(&v, x, y);
	gs_effect_set_vec2(gs_effect_get_param_by_name(e, n), &v);
}

static void set_v4(gs_effect_t *e, const char *n, const struct vec4 *v)
{
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, n), v);
}

static void set_tex(gs_effect_t *e, const char *n, gs_texture_t *t)
{
	gs_effect_set_texture(gs_effect_get_param_by_name(e, n), t);
}

static bool pass(gs_texrender_t *tr, gs_effect_t *e, const char *tech, uint32_t w, uint32_t h)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return false;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(false); /* float32 targets may not support blending at all */
	while (gs_effect_loop(e, tech))
		gs_draw_sprite(NULL, 0, w, h);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

static void sgs_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct sgs_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	const bool any = f->stroke || f->glow || f->iglow || f->shadow || f->src_op < 1.0f;
	if (!cx || !cy || (!any && !f->pad)) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	const uint32_t pad = f->pad;
	const uint32_t W = cx + 2 * pad, H = cy + 2 * pad;
	gs_texrender_t *tr_src;
	gs_texture_t *src = vfx_render_input_scratch(f->context, &tr_src, cx, cy, pad);
	if (!src)
		return;
	gs_effect_t *e = f->effect;

	/* live values */
	const float v = f->ar_value;
	const float width = f->width * (1.0f + f->ar_stroke * v);
	float lo = 0.0f, hi = 0.0f;
	if (f->stroke && width > 0.0f) {
		switch (f->pos) {
		case SP_OUTER:
			lo = f->offset;
			hi = f->offset + width;
			break;
		case SP_INNER:
			lo = -f->offset - width;
			hi = -f->offset;
			break;
		default:
			lo = f->offset - width * 0.5f;
			hi = f->offset + width * 0.5f;
			break;
		}
	}
	const float pulse = 1.0f - f->glow_pulse * (0.5f + 0.5f * cosf(f->time * f->glow_pulse_hz * 2.0f * (float)M_PI));
	const float glow_boost = 1.0f + 2.0f * f->ar_glow * v;
	const float glow_size = f->glow_size * (1.0f + 0.5f * f->ar_glow * v);

	/* distance field: init + jump flood down to 1 px (+1 extra pass for accuracy) */
	const float need = fmaxf(f->range_out, f->range_in) + 2.0f;
	set_v2(e, "size", (float)W, (float)H);
	gs_texrender_t *tr_a = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, W, H);
	gs_texrender_t *tr_b = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, W, H);
	gs_texrender_t *cur = tr_a, *nxt = tr_b;
	bool ok = tr_a && tr_b;
	set_tex(e, "image", src);
	ok = ok && pass(cur, e, "Init", W, H);
	if (f->stroke || f->glow || f->iglow || f->shadow) {
		uint32_t step = 1;
		const uint32_t maxd = W > H ? W : H;
		while ((float)step < need && step < maxd)
			step <<= 1;
		for (; ok; step >>= 1) {
			/* gs_technique_end clears every effect param, so set them all per pass */
			set_v2(e, "size", (float)W, (float)H);
			set_tex(e, "seeds", gs_texrender_get_texture(cur));
			set_f(e, "jump", (float)(step ? step : 1));
			ok = pass(nxt, e, "Jump", W, H);
			gs_texrender_t *t = cur;
			cur = nxt;
			nxt = t;
			if (step == 0)
				break; /* the extra 1 px pass is done */
		}
	}
	if (!ok) {
		vfx_draw_texture(src, W, H);
		vfx_scratch_put(tr_a);
		vfx_scratch_put(tr_b);
		vfx_scratch_put(tr_src);
		return;
	}

	set_tex(e, "image", src);
	set_tex(e, "seeds", gs_texrender_get_texture(cur));
	set_v2(e, "size", (float)W, (float)H);
	set_f(e, "stroke_lo", lo);
	set_f(e, "stroke_hi", hi);
	set_f(e, "stroke_alpha", f->stroke ? f->stroke_op : 0.0f);
	gs_effect_set_int(gs_effect_get_param_by_name(e, "fill_type"), f->fill);
	set_v4(e, "stroke_color", &f->c1);
	set_v4(e, "stroke_color2", &f->c2);
	const float a = VFX_RAD(f->fill_angle);
	set_v2(e, "fill_dir", cosf(a), sinf(a));
	set_f(e, "rainbow_scale", f->rainbow_size);
	set_f(e, "rainbow_phase", -f->time * f->rainbow_speed);
	set_f(e, "glow_size", f->glow ? glow_size : 0.0f);
	set_f(e, "glow_intensity", f->glow ? f->glow_int * pulse * glow_boost : 0.0f);
	set_f(e, "glow_falloff", 0.35f + 2.65f * (1.0f - vfx_clamp01(f->glow_soft)));
	set_v4(e, "glow_color", &f->glow_color);
	set_f(e, "iglow_size", f->iglow ? f->iglow_size : 0.0f);
	set_f(e, "iglow_intensity", f->iglow ? f->iglow_int * pulse * glow_boost : 0.0f);
	set_v4(e, "iglow_color", &f->iglow_color);
	const float sa = VFX_RAD(f->sh_angle);
	set_v2(e, "shadow_offset", cosf(sa) * f->sh_dist, sinf(sa) * f->sh_dist);
	set_f(e, "shadow_blur", f->sh_blur);
	struct vec4 shc = f->sh_color;
	if (!f->shadow)
		shc.w = 0.0f;
	set_v4(e, "shadow_color", &shc);
	set_f(e, "source_alpha", f->src_op);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(e, "Composite"))
		gs_draw_sprite(src, 0, W, H);
	gs_blend_state_pop();
	vfx_scratch_put(tr_a);
	vfx_scratch_put(tr_b);
	vfx_scratch_put(tr_src);
}

static bool fill_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int fill = (int)obs_data_get_int(s, "fill_type");
	obs_property_set_visible(obs_properties_get(props, "stroke_color2"), fill == SF_GRADIENT);
	obs_property_set_visible(obs_properties_get(props, "fill_angle"), fill != SF_SOLID);
	obs_property_set_visible(obs_properties_get(props, "rainbow_size"), fill == SF_RAINBOW);
	obs_property_set_visible(obs_properties_get(props, "rainbow_speed"), fill == SF_RAINBOW);
	obs_property_set_visible(obs_properties_get(props, "stroke_color"), fill != SF_RAINBOW);
	return true;
}

static void sgs_audio_props(obs_properties_t *g)
{
	obs_property_t *p;
	p = obs_properties_add_float_slider(g, "ar_glow", obs_module_text("SGS.AudioGlow"), 0.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(g, "ar_stroke", obs_module_text("SGS.AudioStroke"), 0.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, "%");
}

static obs_property_t *px_slider(obs_properties_t *g, const char *key, const char *text, double min, double max)
{
	obs_property_t *p = obs_properties_add_float_slider(g, key, obs_module_text(text), min, max, 0.5);
	obs_property_float_set_suffix(p, " px");
	return p;
}

static obs_property_t *pct_slider(obs_properties_t *g, const char *key, const char *text, double max)
{
	obs_property_t *p = obs_properties_add_float_slider(g, key, obs_module_text(text), 0.0, max, 1.0);
	obs_property_float_set_suffix(p, "%");
	return p;
}

static obs_properties_t *sgs_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_properties_t *g;
	obs_property_t *p;

	g = obs_properties_create();
	p = obs_properties_add_list(g, "stroke_pos", obs_module_text("SGS.Position"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("SGS.Outer"), SP_OUTER);
	obs_property_list_add_int(p, obs_module_text("SGS.Inner"), SP_INNER);
	obs_property_list_add_int(p, obs_module_text("SGS.Center"), SP_CENTER);
	px_slider(g, "stroke_width", "SGS.Width", 0.0, 100.0);
	px_slider(g, "stroke_offset", "SGS.Offset", 0.0, 100.0);
	pct_slider(g, "stroke_opacity", "SGS.Opacity", 100.0);
	p = obs_properties_add_list(g, "fill_type", obs_module_text("SGS.Fill"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("SGS.Fill.Solid"), SF_SOLID);
	obs_property_list_add_int(p, obs_module_text("SGS.Fill.Gradient"), SF_GRADIENT);
	obs_property_list_add_int(p, obs_module_text("SGS.Fill.Rainbow"), SF_RAINBOW);
	obs_property_set_modified_callback(p, fill_modified);
	obs_properties_add_color_alpha(g, "stroke_color", obs_module_text("SGS.Color"));
	obs_properties_add_color_alpha(g, "stroke_color2", obs_module_text("SGS.Color2"));
	p = obs_properties_add_float_slider(g, "fill_angle", obs_module_text("SGS.FillAngle"), -180.0, 180.0, 1.0);
	obs_property_float_set_suffix(p, " deg");
	px_slider(g, "rainbow_size", "SGS.RainbowSize", 10.0, 3000.0);
	p = obs_properties_add_float_slider(g, "rainbow_speed", obs_module_text("SGS.RainbowSpeed"), -5.0, 5.0, 0.05);
	obs_property_float_set_suffix(p, " /s");
	obs_properties_add_group(props, "stroke", obs_module_text("SGS.Stroke"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	px_slider(g, "glow_size", "SGS.GlowSize", 1.0, 200.0);
	pct_slider(g, "glow_intensity", "SGS.Intensity", 300.0);
	pct_slider(g, "glow_softness", "SGS.Softness", 100.0);
	obs_properties_add_color(g, "glow_color", obs_module_text("SGS.Color"));
	pct_slider(g, "glow_pulse", "SGS.Pulse", 100.0);
	p = obs_properties_add_float_slider(g, "glow_pulse_speed", obs_module_text("SGS.PulseSpeed"), 0.05, 10.0, 0.05);
	obs_property_float_set_suffix(p, " Hz");
	obs_properties_add_group(props, "glow", obs_module_text("SGS.Glow"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	px_slider(g, "iglow_size", "SGS.GlowSize", 1.0, 200.0);
	pct_slider(g, "iglow_intensity", "SGS.Intensity", 300.0);
	obs_properties_add_color(g, "iglow_color", obs_module_text("SGS.Color"));
	obs_properties_add_group(props, "iglow", obs_module_text("SGS.InnerGlow"), OBS_GROUP_CHECKABLE, g);

	g = obs_properties_create();
	p = obs_properties_add_float_slider(g, "shadow_angle", obs_module_text("SGS.Angle"), -180.0, 180.0, 1.0);
	obs_property_float_set_suffix(p, " deg");
	px_slider(g, "shadow_distance", "SGS.Distance", 0.0, 200.0);
	px_slider(g, "shadow_blur", "SGS.Blur", 0.0, 150.0);
	obs_properties_add_color_alpha(g, "shadow_color", obs_module_text("SGS.Color"));
	obs_properties_add_group(props, "shadow", obs_module_text("SGS.Shadow"), OBS_GROUP_CHECKABLE, g);

	pct_slider(props, "source_opacity", "SGS.SourceOpacity", 100.0);
	obs_properties_add_bool(props, "expand", obs_module_text("SGS.Expand"));
	vfx_audio_add_properties(props, sgs_audio_props);
	return props;
}

static void sgs_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "stroke", true);
	obs_data_set_default_int(s, "stroke_pos", SP_OUTER);
	obs_data_set_default_double(s, "stroke_width", 6.0);
	obs_data_set_default_double(s, "stroke_offset", 0.0);
	obs_data_set_default_double(s, "stroke_opacity", 100.0);
	obs_data_set_default_int(s, "fill_type", SF_SOLID);
	obs_data_set_default_int(s, "stroke_color", 0xFFFFFFFF);
	obs_data_set_default_int(s, "stroke_color2", 0xFF0088FF);
	obs_data_set_default_double(s, "fill_angle", 90.0);
	obs_data_set_default_double(s, "rainbow_size", 400.0);
	obs_data_set_default_double(s, "rainbow_speed", 0.3);
	obs_data_set_default_bool(s, "glow", false);
	obs_data_set_default_double(s, "glow_size", 24.0);
	obs_data_set_default_double(s, "glow_intensity", 100.0);
	obs_data_set_default_double(s, "glow_softness", 60.0);
	obs_data_set_default_int(s, "glow_color", 0xFF40C0FF);
	obs_data_set_default_double(s, "glow_pulse", 0.0);
	obs_data_set_default_double(s, "glow_pulse_speed", 1.0);
	obs_data_set_default_bool(s, "iglow", false);
	obs_data_set_default_double(s, "iglow_size", 16.0);
	obs_data_set_default_double(s, "iglow_intensity", 80.0);
	obs_data_set_default_int(s, "iglow_color", 0xFFFFFFFF);
	obs_data_set_default_bool(s, "shadow", false);
	obs_data_set_default_double(s, "shadow_angle", 45.0);
	obs_data_set_default_double(s, "shadow_distance", 12.0);
	obs_data_set_default_double(s, "shadow_blur", 10.0);
	obs_data_set_default_int(s, "shadow_color", 0xA0000000);
	obs_data_set_default_double(s, "source_opacity", 100.0);
	obs_data_set_default_bool(s, "expand", true);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_glow", 100.0);
	obs_data_set_default_double(s, "ar_stroke", 0.0);
}

struct obs_source_info myobs_sgs_filter = {
	.id = "myobs_sgs_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = sgs_name,
	.create = sgs_create,
	.destroy = sgs_destroy,
	.update = sgs_update,
	.video_tick = sgs_tick,
	.video_render = sgs_render,
	.get_width = sgs_width,
	.get_height = sgs_height,
	.get_properties = sgs_properties,
	.get_defaults = sgs_defaults,
};
