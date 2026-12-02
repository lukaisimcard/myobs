/*
 * myobs Bloom / Glow filter
 *
 * bright pass (soft threshold, downsampled) -> separable gaussian blur
 * (several iterations, ping-pong) -> additive combine with tint.
 * React to audio: the glow flashes on the beat or breathes with the level.
 */

#include "vfx-common.h"
#include "vfx-audio.h"

struct bloom_filter {
	obs_source_t *context;
	gs_effect_t *effect;

	float intensity, threshold, knee, radius;
	struct vec4 tint;
	bool glow_alpha;
	int downsample;

	struct vfx_audio audio;
	float ar_amount, ar_value;
};

static const char *bloom_get_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("Bloom");
}

static void bloom_update(void *data, obs_data_t *s)
{
	struct bloom_filter *f = data;
	f->intensity = (float)obs_data_get_double(s, "intensity");
	f->threshold = (float)obs_data_get_double(s, "threshold") / 100.0f;
	f->knee = (float)obs_data_get_double(s, "softness") / 100.0f * 0.5f + 0.001f;
	f->radius = (float)obs_data_get_double(s, "radius");
	vfx_color_from_int(&f->tint, obs_data_get_int(s, "tint"));
	f->glow_alpha = obs_data_get_bool(s, "glow_alpha");
	f->downsample = (int)obs_data_get_int(s, "quality");
	if (f->downsample < 1)
		f->downsample = 4;
	f->ar_amount = (float)obs_data_get_double(s, "ar_amount") / 100.0f;
	vfx_audio_update(&f->audio, s);
}

static void bloom_tick(void *data, float seconds)
{
	struct bloom_filter *f = data;
	vfx_audio_tick(&f->audio, seconds, &f->ar_value);
}

static void bloom_destroy(void *data)
{
	struct bloom_filter *f = data;
	vfx_audio_free(&f->audio);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void *bloom_create(obs_data_t *settings, obs_source_t *context)
{
	struct bloom_filter *f = bzalloc(sizeof(*f));
	f->context = context;
	vfx_audio_init(&f->audio);

	obs_enter_graphics();
	f->effect = vfx_load_effect("bloom.effect");
	obs_leave_graphics();

	if (!f->effect) {
		bloom_destroy(f);
		return NULL;
	}
	bloom_update(f, settings);
	return f;
}

static void param_tex(gs_effect_t *e, const char *name, gs_texture_t *t)
{
	gs_effect_set_texture(gs_effect_get_param_by_name(e, name), t);
}

static void param_vec2(gs_effect_t *e, const char *name, float x, float y)
{
	struct vec2 v;
	vec2_set(&v, x, y);
	gs_effect_set_vec2(gs_effect_get_param_by_name(e, name), &v);
}

static bool run_pass(gs_texrender_t *tr, gs_effect_t *e, const char *tech, uint32_t w, uint32_t h)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return false;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	while (gs_effect_loop(e, tech))
		gs_draw_sprite(NULL, 0, w, h);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

static void bloom_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct bloom_filter *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;

	if (!cx || !cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	gs_texrender_t *tr_src;
	gs_texture_t *src = vfx_render_input_scratch(f->context, &tr_src, cx, cy, 0);
	if (!src)
		return;

	gs_effect_t *e = f->effect;
	const uint32_t ds = (uint32_t)f->downsample;
	const uint32_t bw = cx / ds > 0 ? cx / ds : 1;
	const uint32_t bh = cy / ds > 0 ? cy / ds : 1;
	gs_texrender_t *tr_a = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, bw, bh);
	gs_texrender_t *tr_b = vfx_scratch_get(GS_RGBA16F, GS_ZS_NONE, bw, bh);

	/* bright pass */
	param_tex(e, "image", src);
	param_vec2(e, "src_texel", (float)ds * 0.25f / (float)cx, (float)ds * 0.25f / (float)cy);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "threshold"), f->threshold);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "knee"), f->knee);
	bool ok = tr_a && tr_b && run_pass(tr_a, e, "Bright", bw, bh);

	/* blur: radius is in source pixels. Each iteration of the 9-tap kernel with spread s
	 * covers about 4*s blurred pixels, iterations add up as sqrt(n). */
	const float r_ds = f->radius / (float)ds;
	int iterations = 1 + (int)(r_ds / 6.0f);
	if (iterations > 6)
		iterations = 6;
	const float spread = fmaxf(r_ds / (3.0f * sqrtf((float)iterations)), 0.5f);

	for (int i = 0; ok && i < iterations; i++) {
		param_tex(e, "image", gs_texrender_get_texture(tr_a));
		param_vec2(e, "texel", spread / (float)bw, 0.0f);
		ok = run_pass(tr_b, e, "Blur", bw, bh);
		if (!ok)
			break;
		param_tex(e, "image", gs_texrender_get_texture(tr_b));
		param_vec2(e, "texel", 0.0f, spread / (float)bh);
		ok = run_pass(tr_a, e, "Blur", bw, bh);
	}

	if (!ok) {
		vfx_draw_texture(src, cx, cy);
		vfx_scratch_put(tr_a);
		vfx_scratch_put(tr_b);
		vfx_scratch_put(tr_src);
		return;
	}

	/* combine */
	param_tex(e, "image", src);
	param_tex(e, "bloom", gs_texrender_get_texture(tr_a));
	gs_effect_set_float(gs_effect_get_param_by_name(e, "intensity"),
			    f->intensity * (1.0f + 3.0f * f->ar_amount * f->ar_value));
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "tint"), &f->tint);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "glow_alpha"), f->glow_alpha ? 1.0f : 0.0f);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(e, "Combine"))
		gs_draw_sprite(src, 0, cx, cy);
	gs_blend_state_pop();
	vfx_scratch_put(tr_a);
	vfx_scratch_put(tr_b);
	vfx_scratch_put(tr_src);
}

static void bloom_audio_props(obs_properties_t *g)
{
	obs_property_t *p = obs_properties_add_float_slider(g, "ar_amount", obs_module_text("AudioReact.Amount"),
							    0.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, "%");
}

static obs_properties_t *bloom_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_float_slider(props, "intensity", obs_module_text("Bloom.Intensity"), 0.0, 5.0, 0.05);
	obs_property_float_set_suffix(p, "x");
	p = obs_properties_add_float_slider(props, "threshold", obs_module_text("Bloom.Threshold"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "softness", obs_module_text("Bloom.Softness"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "radius", obs_module_text("Bloom.Radius"), 1.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	obs_properties_add_color(props, "tint", obs_module_text("Bloom.Tint"));
	obs_properties_add_bool(props, "glow_alpha", obs_module_text("Bloom.GlowAlpha"));

	p = obs_properties_add_list(props, "quality", obs_module_text("Bloom.Quality"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Bloom.Quality.High"), 2);
	obs_property_list_add_int(p, obs_module_text("Bloom.Quality.Normal"), 4);
	obs_property_list_add_int(p, obs_module_text("Bloom.Quality.Fast"), 8);
	vfx_audio_add_properties(props, bloom_audio_props);
	return props;
}

static void bloom_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "intensity", 1.2);
	obs_data_set_default_double(s, "threshold", 60.0);
	obs_data_set_default_double(s, "softness", 50.0);
	obs_data_set_default_double(s, "radius", 40.0);
	obs_data_set_default_int(s, "tint", 0xFFFFFFFF);
	obs_data_set_default_bool(s, "glow_alpha", true);
	obs_data_set_default_int(s, "quality", 4);
	vfx_audio_defaults(s);
	obs_data_set_default_double(s, "ar_amount", 80.0);
}

struct obs_source_info myobs_bloom_filter = {
	.id = "myobs_bloom_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = bloom_get_name,
	.create = bloom_create,
	.destroy = bloom_destroy,
	.update = bloom_update,
	.video_tick = bloom_tick,
	.video_render = bloom_render,
	.get_properties = bloom_properties,
	.get_defaults = bloom_defaults,
};
