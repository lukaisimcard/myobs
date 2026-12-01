/*
 * myobs Audio Visualizer source
 *
 * Listens to any audio source (obs_source_add_audio_capture_callback), runs an
 * FFT every frame and draws bars, mirrored bars, a circular spectrum or a
 * waveform with a color gradient and smoothing.
 */

#include "vfx-common.h"
#include <util/threading.h>
#include <media-io/audio-io.h>

#define FFT_SIZE 2048
#define RING_SIZE 4096
#define MAX_BARS 256
#define WAVE_POINTS 512

enum viz_mode { VIZ_BARS, VIZ_MIRROR, VIZ_CIRCLE, VIZ_WAVE };

struct viz_source {
	obs_source_t *context;

	/* audio input */
	pthread_mutex_t mutex;
	float ring[RING_SIZE];
	size_t ring_pos;
	char *source_name;
	obs_weak_source_t *audio_src;
	float retry_timer;
	uint32_t sample_rate;

	/* settings */
	enum viz_mode mode;
	uint32_t cx, cy;
	int bars;
	float gap;
	float smoothing;
	float gain;
	float min_freq, max_freq;
	float radius;
	float thickness;
	bool level_gradient;
	struct vec4 color1, color2;

	/* analysis */
	float window[FFT_SIZE];
	float re[FFT_SIZE], im[FFT_SIZE];
	float values[MAX_BARS];
	float wave[WAVE_POINTS];
};

static const char *viz_get_name(void *u)
{
	UNUSED_PARAMETER(u);
	return obs_module_text("AudioVisualizer");
}

/* ---------------------------------------------------------------- */
/* audio capture                                                    */

static void viz_audio_cb(void *param, obs_source_t *source, const struct audio_data *audio, bool muted)
{
	struct viz_source *v = param;
	/* show what the mixer lets through: the fader scales the signal (mute is handled below) */
	const float fader = fmaxf(obs_source_get_volume(source), 0.0f);
	const struct audio_output_info *aoi = audio_output_get_info(obs_get_audio());
	const size_t channels = aoi ? get_audio_channels(aoi->speakers) : 2;

	pthread_mutex_lock(&v->mutex);
	for (uint32_t i = 0; i < audio->frames; i++) {
		float s = 0.0f;
		if (!muted) {
			size_t n = 0;
			for (size_t ch = 0; ch < channels && ch < MAX_AV_PLANES; ch++) {
				if (!audio->data[ch])
					continue;
				s += ((const float *)audio->data[ch])[i];
				n++;
			}
			if (n)
				s *= fader / (float)n;
		}
		v->ring[v->ring_pos] = s;
		v->ring_pos = (v->ring_pos + 1) % RING_SIZE;
	}
	pthread_mutex_unlock(&v->mutex);
}

static void detach_audio(struct viz_source *v)
{
	if (!v->audio_src)
		return;
	obs_source_t *src = obs_weak_source_get_source(v->audio_src);
	if (src) {
		obs_source_remove_audio_capture_callback(src, viz_audio_cb, v);
		obs_source_release(src);
	}
	obs_weak_source_release(v->audio_src);
	v->audio_src = NULL;

	pthread_mutex_lock(&v->mutex);
	memset(v->ring, 0, sizeof(v->ring));
	pthread_mutex_unlock(&v->mutex);
}

static void try_attach_audio(struct viz_source *v)
{
	if (v->audio_src || !v->source_name || !*v->source_name)
		return;
	obs_source_t *src = obs_get_source_by_name(v->source_name);
	if (!src)
		return;
	if (src != v->context && (obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO) != 0) {
		v->audio_src = obs_source_get_weak_source(src);
		obs_source_add_audio_capture_callback(src, viz_audio_cb, v);
	}
	obs_source_release(src);
}

/* ---------------------------------------------------------------- */

static void viz_update(void *data, obs_data_t *s)
{
	struct viz_source *v = data;

	const char *name = obs_data_get_string(s, "audio_source");
	if (!v->source_name || strcmp(name, v->source_name) != 0) {
		detach_audio(v);
		bfree(v->source_name);
		v->source_name = bstrdup(name);
		v->retry_timer = 0.0f;
		try_attach_audio(v);
	}

	v->mode = (enum viz_mode)obs_data_get_int(s, "mode");
	v->cx = (uint32_t)obs_data_get_int(s, "width");
	v->cy = (uint32_t)obs_data_get_int(s, "height");
	v->bars = (int)obs_data_get_int(s, "bars");
	if (v->bars < 4)
		v->bars = 4;
	if (v->bars > MAX_BARS)
		v->bars = MAX_BARS;
	v->gap = (float)obs_data_get_double(s, "gap") / 100.0f;
	v->smoothing = (float)obs_data_get_double(s, "smoothing") / 100.0f;
	v->gain = (float)obs_data_get_double(s, "gain");
	v->min_freq = (float)obs_data_get_double(s, "min_freq");
	v->max_freq = (float)obs_data_get_double(s, "max_freq");
	if (v->max_freq < v->min_freq + 10.0f)
		v->max_freq = v->min_freq + 10.0f;
	v->radius = (float)obs_data_get_double(s, "radius") / 100.0f;
	v->thickness = (float)obs_data_get_double(s, "thickness");
	v->level_gradient = obs_data_get_bool(s, "level_gradient");
	vfx_color_from_int(&v->color1, obs_data_get_int(s, "color1"));
	vfx_color_from_int(&v->color2, obs_data_get_int(s, "color2"));
}

static void *viz_create(obs_data_t *settings, obs_source_t *context)
{
	struct viz_source *v = bzalloc(sizeof(*v));
	v->context = context;
	pthread_mutex_init(&v->mutex, NULL);
	v->sample_rate = audio_output_get_sample_rate(obs_get_audio());
	if (!v->sample_rate)
		v->sample_rate = 48000;

	for (int i = 0; i < FFT_SIZE; i++)
		v->window[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * (float)i / (float)(FFT_SIZE - 1));

	viz_update(v, settings);
	return v;
}

static void viz_destroy(void *data)
{
	struct viz_source *v = data;
	detach_audio(v);
	bfree(v->source_name);
	pthread_mutex_destroy(&v->mutex);
	bfree(v);
}

/* in-place iterative radix-2 FFT */
static void fft(float *re, float *im, int n)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1)
			j ^= bit;
		j ^= bit;
		if (i < j) {
			float t = re[i];
			re[i] = re[j];
			re[j] = t;
			t = im[i];
			im[i] = im[j];
			im[j] = t;
		}
	}
	for (int len = 2; len <= n; len <<= 1) {
		const float ang = -2.0f * (float)M_PI / (float)len;
		const float wr = cosf(ang), wi = sinf(ang);
		for (int i = 0; i < n; i += len) {
			float cr = 1.0f, ci = 0.0f;
			for (int k = 0; k < len / 2; k++) {
				const int a = i + k, b = i + k + len / 2;
				const float tr = re[b] * cr - im[b] * ci;
				const float ti = re[b] * ci + im[b] * cr;
				re[b] = re[a] - tr;
				im[b] = im[a] - ti;
				re[a] += tr;
				im[a] += ti;
				const float ncr = cr * wr - ci * wi;
				ci = cr * wi + ci * wr;
				cr = ncr;
			}
		}
	}
}

static void viz_tick(void *data, float seconds)
{
	struct viz_source *v = data;

	if (v->audio_src) {
		obs_source_t *src = obs_weak_source_get_source(v->audio_src);
		if (src) {
			obs_source_release(src);
		} else {
			/* the audio source was removed */
			obs_weak_source_release(v->audio_src);
			v->audio_src = NULL;
		}
	}
	if (!v->audio_src) {
		v->retry_timer -= seconds;
		if (v->retry_timer <= 0.0f) {
			v->retry_timer = 1.0f;
			try_attach_audio(v);
		}
	}

	/* copy the latest samples */
	pthread_mutex_lock(&v->mutex);
	size_t start = (v->ring_pos + RING_SIZE - FFT_SIZE) % RING_SIZE;
	for (int i = 0; i < FFT_SIZE; i++)
		v->re[i] = v->ring[(start + i) % RING_SIZE];
	pthread_mutex_unlock(&v->mutex);

	/* waveform: last WAVE_POINTS samples, lightly smoothed over time */
	const float ws = v->smoothing * 0.6f;
	for (int i = 0; i < WAVE_POINTS; i++) {
		float s = v->re[FFT_SIZE - WAVE_POINTS + i] * v->gain;
		v->wave[i] = v->wave[i] * ws + s * (1.0f - ws);
	}

	for (int i = 0; i < FFT_SIZE; i++) {
		v->re[i] *= v->window[i];
		v->im[i] = 0.0f;
	}
	fft(v->re, v->im, FFT_SIZE);

	/* logarithmic bands */
	const float bin_hz = (float)v->sample_rate / (float)FFT_SIZE;
	const float lmin = logf(fmaxf(v->min_freq, 1.0f));
	const float lmax = logf(fminf(v->max_freq, (float)v->sample_rate * 0.5f));
	/* frame rate independent smoothing (smoothing value is per 1/60 s) */
	const float fall = powf(v->smoothing, seconds * 60.0f);

	for (int b = 0; b < v->bars; b++) {
		const float f0 = expf(lmin + (lmax - lmin) * (float)b / (float)v->bars);
		const float f1 = expf(lmin + (lmax - lmin) * (float)(b + 1) / (float)v->bars);
		int i0 = (int)(f0 / bin_hz);
		int i1 = (int)(f1 / bin_hz);
		if (i0 < 1)
			i0 = 1;
		if (i1 <= i0)
			i1 = i0 + 1;
		if (i1 > FFT_SIZE / 2)
			i1 = FFT_SIZE / 2;

		float peak = 0.0f;
		for (int i = i0; i < i1; i++) {
			const float m = sqrtf(v->re[i] * v->re[i] + v->im[i] * v->im[i]);
			if (m > peak)
				peak = m;
		}
		/* normalize: a full scale sine gives about FFT_SIZE/4 with a Hann window */
		const float db = 20.0f * log10f(peak / ((float)FFT_SIZE * 0.25f) * v->gain + 1e-9f);
		const float lvl = vfx_clamp01((db + 60.0f) / 60.0f);

		float *val = &v->values[b];
		if (lvl > *val)
			*val += (lvl - *val) * 0.7f;
		else
			*val = *val * fall + lvl * (1.0f - fall);
	}
}

/* ---------------------------------------------------------------- */
/* drawing                                                          */

static void bar_color(struct viz_source *v, int i, float level, struct vec4 *out)
{
	const float t = v->level_gradient ? level : (float)i / (float)(v->bars > 1 ? v->bars - 1 : 1);
	struct vec4 d;
	vec4_sub(&d, &v->color2, &v->color1);
	vec4_mulf(&d, &d, t);
	vec4_add(out, &v->color1, &d);
}

static void solid_rect(gs_eparam_t *p_color, const struct vec4 *color, float x, float y, float w, float h)
{
	if (w <= 0.0f || h <= 0.0f)
		return;
	/* premultiply for the ONE, INVSRCALPHA blend */
	struct vec4 c = *color;
	c.x *= c.w;
	c.y *= c.w;
	c.z *= c.w;
	gs_effect_set_vec4(p_color, &c);
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	gs_matrix_scale3f(w, h, 1.0f);
	gs_draw_sprite(NULL, 0, 1, 1);
	gs_matrix_pop();
}

static void viz_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct viz_source *v = data;
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_eparam_t *p_color = gs_effect_get_param_by_name(solid, "color");
	const float w = (float)v->cx, h = (float)v->cy;
	struct vec4 col;

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	while (gs_effect_loop(solid, "Solid")) {
		switch (v->mode) {
		case VIZ_BARS:
		case VIZ_MIRROR: {
			const float slot = w / (float)v->bars;
			const float bw = fmaxf(slot * (1.0f - v->gap), 1.0f);
			for (int i = 0; i < v->bars; i++) {
				const float lvl = v->values[i];
				const float x = slot * (float)i + (slot - bw) * 0.5f;
				bar_color(v, i, lvl, &col);
				if (v->mode == VIZ_BARS) {
					const float bh = fmaxf(lvl * h, 2.0f);
					solid_rect(p_color, &col, x, h - bh, bw, bh);
				} else {
					const float bh = fmaxf(lvl * h, 2.0f);
					solid_rect(p_color, &col, x, (h - bh) * 0.5f, bw, bh);
				}
			}
			break;
		}
		case VIZ_CIRCLE: {
			const float size = fminf(w, h);
			const float r = size * 0.5f * v->radius;
			const float max_len = fmaxf(size * 0.5f - r, 4.0f);
			const float circ = 2.0f * (float)M_PI * r;
			const float bw = fmaxf(circ / (float)v->bars * (1.0f - v->gap), 1.0f);
			for (int i = 0; i < v->bars; i++) {
				const float lvl = v->values[i];
				const float len = fmaxf(lvl * max_len, 2.0f);
				bar_color(v, i, lvl, &col);
				gs_matrix_push();
				gs_matrix_translate3f(w * 0.5f, h * 0.5f, 0.0f);
				gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, 2.0f * (float)M_PI * (float)i / (float)v->bars);
				solid_rect(p_color, &col, -bw * 0.5f, -r - len, bw, len);
				gs_matrix_pop();
			}
			break;
		}
		case VIZ_WAVE: {
			const int n = WAVE_POINTS;
			const float step = w / (float)(n - 1);
			const float mid = h * 0.5f;
			const float th = fmaxf(v->thickness, 1.0f);
			float prev = mid - vfx_clamp01(v->wave[0] * 0.5f + 0.5f) * h + mid;
			for (int i = 1; i < n; i++) {
				const float y = h - vfx_clamp01(v->wave[i] * 0.5f + 0.5f) * h;
				const float top = fminf(prev, y) - th * 0.5f;
				const float bottom = fmaxf(prev, y) + th * 0.5f;
				bar_color(v, (int)((float)i / (float)n * (float)v->bars), fabsf(v->wave[i]), &col);
				solid_rect(p_color, &col, step * (float)(i - 1), top, step + 0.5f, bottom - top);
				prev = y;
			}
			break;
		}
		}
	}

	gs_blend_state_pop();
}

static uint32_t viz_width(void *data)
{
	struct viz_source *v = data;
	return v->cx;
}

static uint32_t viz_height(void *data)
{
	struct viz_source *v = data;
	return v->cy;
}

/* ---------------------------------------------------------------- */
/* properties                                                       */

static bool add_audio_source(void *param, obs_source_t *src)
{
	obs_property_t *list = param;
	if ((obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO) == 0)
		return true;
	const char *name = obs_source_get_name(src);
	if (name && *name)
		obs_property_list_add_string(list, name, name);
	return true;
}

static bool mode_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const int mode = (int)obs_data_get_int(s, "mode");
	obs_property_set_visible(obs_properties_get(props, "radius"), mode == VIZ_CIRCLE);
	obs_property_set_visible(obs_properties_get(props, "thickness"), mode == VIZ_WAVE);
	obs_property_set_visible(obs_properties_get(props, "gap"), mode != VIZ_WAVE);
	obs_property_set_visible(obs_properties_get(props, "bars"), mode != VIZ_WAVE);
	obs_property_set_visible(obs_properties_get(props, "min_freq"), mode != VIZ_WAVE);
	obs_property_set_visible(obs_properties_get(props, "max_freq"), mode != VIZ_WAVE);
	return true;
}

static obs_properties_t *viz_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, "audio_source", obs_module_text("Viz.AudioSource"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("Viz.None"), "");
	obs_enum_sources(add_audio_source, p);

	p = obs_properties_add_list(props, "mode", obs_module_text("Viz.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Viz.Mode.Bars"), VIZ_BARS);
	obs_property_list_add_int(p, obs_module_text("Viz.Mode.Mirror"), VIZ_MIRROR);
	obs_property_list_add_int(p, obs_module_text("Viz.Mode.Circle"), VIZ_CIRCLE);
	obs_property_list_add_int(p, obs_module_text("Viz.Mode.Wave"), VIZ_WAVE);
	obs_property_set_modified_callback(p, mode_modified);

	obs_properties_add_int(props, "width", obs_module_text("Viz.Width"), 16, 8192, 1);
	obs_properties_add_int(props, "height", obs_module_text("Viz.Height"), 16, 8192, 1);
	obs_properties_add_int_slider(props, "bars", obs_module_text("Viz.Bars"), 4, MAX_BARS, 1);
	p = obs_properties_add_float_slider(props, "gap", obs_module_text("Viz.Gap"), 0.0, 90.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "radius", obs_module_text("Viz.Radius"), 5.0, 95.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "thickness", obs_module_text("Viz.Thickness"), 1.0, 20.0, 0.5);
	obs_property_float_set_suffix(p, " px");

	obs_properties_add_color_alpha(props, "color1", obs_module_text("Viz.Color1"));
	obs_properties_add_color_alpha(props, "color2", obs_module_text("Viz.Color2"));
	obs_properties_add_bool(props, "level_gradient", obs_module_text("Viz.LevelGradient"));

	p = obs_properties_add_float_slider(props, "smoothing", obs_module_text("Viz.Smoothing"), 0.0, 98.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, "gain", obs_module_text("Viz.Gain"), 0.1, 20.0, 0.1);
	obs_property_float_set_suffix(p, "x");
	p = obs_properties_add_float_slider(props, "min_freq", obs_module_text("Viz.MinFreq"), 20.0, 2000.0, 10.0);
	obs_property_float_set_suffix(p, " Hz");
	p = obs_properties_add_float_slider(props, "max_freq", obs_module_text("Viz.MaxFreq"), 1000.0, 22000.0, 100.0);
	obs_property_float_set_suffix(p, " Hz");
	return props;
}

static void viz_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "audio_source", "");
	obs_data_set_default_int(s, "mode", VIZ_BARS);
	obs_data_set_default_int(s, "width", 1280);
	obs_data_set_default_int(s, "height", 360);
	obs_data_set_default_int(s, "bars", 64);
	obs_data_set_default_double(s, "gap", 25.0);
	obs_data_set_default_double(s, "radius", 45.0);
	obs_data_set_default_double(s, "thickness", 3.0);
	obs_data_set_default_int(s, "color1", 0xFFD4B200); /* teal (ABGR) */
	obs_data_set_default_int(s, "color2", 0xFFE040FB); /* magenta */
	obs_data_set_default_bool(s, "level_gradient", false);
	obs_data_set_default_double(s, "smoothing", 80.0);
	obs_data_set_default_double(s, "gain", 1.5);
	obs_data_set_default_double(s, "min_freq", 40.0);
	obs_data_set_default_double(s, "max_freq", 16000.0);
}

struct obs_source_info myobs_audio_visualizer = {
	.id = "myobs_audio_visualizer",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.icon_type = OBS_ICON_TYPE_AUDIO_OUTPUT,
	.get_name = viz_get_name,
	.create = viz_create,
	.destroy = viz_destroy,
	.update = viz_update,
	.video_tick = viz_tick,
	.video_render = viz_render,
	.get_properties = viz_properties,
	.get_defaults = viz_defaults,
	.get_width = viz_width,
	.get_height = viz_height,
};
