/*
 * myobs Particles source
 *
 * Confetti, snow, sparks, hearts or bubbles, simulated on the CPU (cheap,
 * a few thousand particles) and drawn as one GPU vertex buffer with the
 * shapes computed in the pixel shader. Particles can stream continuously
 * and/or burst on a hotkey ("Particles: Burst") or the Burst button.
 */

#include "myobs-common.h"
#include <util/threading.h>
#include <util/platform.h>

#define S_WIDTH "width"
#define S_HEIGHT "height"
#define S_STYLE "style"
#define S_CONTINUOUS "continuous"
#define S_RATE "rate"
#define S_BURST_COUNT "burst_count"
#define S_BURST_X "burst_x"
#define S_BURST_Y "burst_y"
#define S_GRAVITY "gravity"
#define S_SPEED "speed"
#define S_WIND "wind"
#define S_SIZE "size"
#define S_SIZE_VAR "size_var"
#define S_LIFETIME "lifetime"
#define S_PALETTE "palette"
#define S_COLOR1 "color1"
#define S_COLOR2 "color2"
#define S_MAX "max_particles"

enum style { STYLE_CONFETTI, STYLE_SNOW, STYLE_SPARKS, STYLE_HEARTS, STYLE_BUBBLES };
enum palette { PALETTE_AUTO, PALETTE_RAINBOW, PALETTE_CUSTOM };

#define HARD_MAX 5000
#define VERTS_PER 6

struct particle {
	float x, y, vx, vy;
	float rot, vrot;
	float size;
	float life, max_life;
	float phase;
	uint32_t color; /* ABGR without alpha */
};

struct particles_source {
	obs_source_t *source;
	gs_effect_t *effect;
	gs_vertbuffer_t *vb;
	gs_texrender_t *render;
	obs_hotkey_id hotkey;

	struct particle *parts;
	size_t count;
	uint32_t rng;
	float spawn_acc;
	float time;
	uint64_t drawn_ts;
	bool drawn;
	volatile long pending_bursts;

	/* settings */
	uint32_t cx, cy;
	int style, palette;
	bool continuous;
	float rate, gravity, speed, wind, size, size_var, lifetime, burst_x, burst_y;
	int burst_count;
	size_t max_particles;
	uint32_t color1, color2;
};

static const char *particles_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("Particles");
}

static float frand(struct particles_source *s)
{
	/* xorshift32 */
	uint32_t x = s->rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	s->rng = x;
	return (float)(x >> 8) / 16777216.0f;
}

static float frange(struct particles_source *s, float lo, float hi)
{
	return lo + (hi - lo) * frand(s);
}

static uint32_t pack_rgb(float r, float g, float b)
{
	uint32_t ri = (uint32_t)(fminf(fmaxf(r, 0.0f), 1.0f) * 255.0f + 0.5f);
	uint32_t gi = (uint32_t)(fminf(fmaxf(g, 0.0f), 1.0f) * 255.0f + 0.5f);
	uint32_t bi = (uint32_t)(fminf(fmaxf(b, 0.0f), 1.0f) * 255.0f + 0.5f);
	return ri | (gi << 8) | (bi << 16);
}

static uint32_t hue_color(float h, float sat, float val)
{
	float r = fabsf(h * 6.0f - 3.0f) - 1.0f;
	float g = 2.0f - fabsf(h * 6.0f - 2.0f);
	float b = 2.0f - fabsf(h * 6.0f - 4.0f);
	r = fminf(fmaxf(r, 0.0f), 1.0f);
	g = fminf(fmaxf(g, 0.0f), 1.0f);
	b = fminf(fmaxf(b, 0.0f), 1.0f);
	return pack_rgb(val * (1.0f - sat + sat * r), val * (1.0f - sat + sat * g), val * (1.0f - sat + sat * b));
}

static uint32_t lerp_color(uint32_t a, uint32_t b, float t)
{
	uint32_t out = 0;
	for (int i = 0; i < 24; i += 8) {
		float ca = (float)((a >> i) & 0xFF);
		float cb = (float)((b >> i) & 0xFF);
		out |= ((uint32_t)(ca + (cb - ca) * t + 0.5f) & 0xFF) << i;
	}
	return out;
}

static uint32_t pick_color(struct particles_source *s)
{
	if (s->palette == PALETTE_RAINBOW)
		return hue_color(frand(s), 0.85f, 1.0f);
	if (s->palette == PALETTE_CUSTOM)
		return lerp_color(s->color1 & 0xFFFFFF, s->color2 & 0xFFFFFF, frand(s));

	switch (s->style) {
	case STYLE_SNOW:
		return hue_color(0.6f, frange(s, 0.0f, 0.12f), frange(s, 0.9f, 1.0f));
	case STYLE_SPARKS:
		return hue_color(frange(s, 0.03f, 0.13f), 0.9f, 1.0f);
	case STYLE_HEARTS:
		return hue_color(frange(s, 0.92f, 1.0f), frange(s, 0.55f, 0.9f), 1.0f);
	case STYLE_BUBBLES:
		return hue_color(frange(s, 0.5f, 0.62f), 0.35f, 1.0f);
	default:
		return hue_color(frand(s), 0.8f, 1.0f);
	}
}

static void spawn(struct particles_source *s, bool burst)
{
	if (s->count >= s->max_particles)
		return;

	struct particle *p = &s->parts[s->count++];
	const float w = (float)s->cx, h = (float)s->cy;
	const float sp = s->speed;

	p->size = s->size * frange(s, 1.0f - s->size_var, 1.0f + s->size_var);
	p->rot = frange(s, 0.0f, 6.2831853f);
	p->vrot = 0.0f;
	p->phase = frange(s, 0.0f, 6.2831853f);
	p->life = 0.0f;
	p->max_life = s->lifetime * frange(s, 0.7f, 1.3f);
	p->color = pick_color(s);

	if (burst) {
		p->x = s->burst_x * w;
		p->y = s->burst_y * h;
		float ang, v;
		if (s->style == STYLE_CONFETTI || s->style == STYLE_SPARKS) {
			/* cannon: upward cone */
			ang = -1.5707963f + frange(s, -0.9f, 0.9f);
			v = sp * frange(s, 0.8f, 2.2f);
		} else {
			ang = frange(s, 0.0f, 6.2831853f);
			v = sp * frange(s, 0.2f, 1.0f);
		}
		p->vx = cosf(ang) * v;
		p->vy = sinf(ang) * v;
	} else {
		switch (s->style) {
		case STYLE_SPARKS:
			p->x = w * 0.5f + frange(s, -0.02f, 0.02f) * w;
			p->y = h + 2.0f;
			{
				float ang = -1.5707963f + frange(s, -0.35f, 0.35f);
				float v = sp * frange(s, 1.2f, 2.2f);
				p->vx = cosf(ang) * v;
				p->vy = sinf(ang) * v;
			}
			break;
		case STYLE_HEARTS:
		case STYLE_BUBBLES:
			p->x = frange(s, 0.0f, w);
			p->y = h + p->size;
			p->vx = frange(s, -0.1f, 0.1f) * sp;
			p->vy = -sp * frange(s, 0.15f, 0.35f);
			break;
		default: /* confetti, snow: fall from the top */
			p->x = frange(s, -0.05f, 1.05f) * w;
			p->y = -p->size * 2.0f;
			p->vx = frange(s, -0.1f, 0.1f) * sp;
			p->vy = sp * frange(s, 0.1f, 0.3f);
			break;
		}
	}

	if (s->style == STYLE_CONFETTI)
		p->vrot = frange(s, -8.0f, 8.0f);
	else if (s->style == STYLE_HEARTS)
		p->rot = frange(s, -0.35f, 0.35f);
	else if (s->style != STYLE_SPARKS)
		p->vrot = frange(s, -1.0f, 1.0f);
}

static void particles_burst(struct particles_source *s)
{
	os_atomic_inc_long(&s->pending_bursts);
}

static void burst_hotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		particles_burst(data);
}

static bool burst_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	particles_burst(data);
	return false;
}

static void particles_update(void *data, obs_data_t *settings)
{
	struct particles_source *s = data;
	s->cx = (uint32_t)obs_data_get_int(settings, S_WIDTH);
	s->cy = (uint32_t)obs_data_get_int(settings, S_HEIGHT);
	s->style = (int)obs_data_get_int(settings, S_STYLE);
	s->continuous = obs_data_get_bool(settings, S_CONTINUOUS);
	s->rate = (float)obs_data_get_double(settings, S_RATE);
	s->burst_count = (int)obs_data_get_int(settings, S_BURST_COUNT);
	s->burst_x = (float)obs_data_get_double(settings, S_BURST_X) / 100.0f;
	s->burst_y = (float)obs_data_get_double(settings, S_BURST_Y) / 100.0f;
	s->gravity = (float)obs_data_get_double(settings, S_GRAVITY);
	s->speed = (float)obs_data_get_double(settings, S_SPEED);
	s->wind = (float)obs_data_get_double(settings, S_WIND);
	s->size = (float)obs_data_get_double(settings, S_SIZE);
	s->size_var = (float)obs_data_get_double(settings, S_SIZE_VAR) / 100.0f;
	s->lifetime = (float)obs_data_get_double(settings, S_LIFETIME);
	s->palette = (int)obs_data_get_int(settings, S_PALETTE);
	s->color1 = (uint32_t)obs_data_get_int(settings, S_COLOR1);
	s->color2 = (uint32_t)obs_data_get_int(settings, S_COLOR2);

	long long mx = obs_data_get_int(settings, S_MAX);
	s->max_particles = (size_t)(mx < 1 ? 1 : (mx > HARD_MAX ? HARD_MAX : mx));
	if (!s->cx)
		s->cx = 1;
	if (!s->cy)
		s->cy = 1;
}

static void particles_destroy(void *data)
{
	struct particles_source *s = data;
	if (s->hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(s->hotkey);
	obs_enter_graphics();
	gs_effect_destroy(s->effect);
	gs_vertexbuffer_destroy(s->vb);
	gs_texrender_destroy(s->render);
	obs_leave_graphics();
	bfree(s->parts);
	bfree(s);
}

static gs_vertbuffer_t *create_vb(void)
{
	struct gs_vb_data *vbd = gs_vbdata_create();
	vbd->num = HARD_MAX * VERTS_PER;
	vbd->points = bzalloc(sizeof(struct vec3) * vbd->num);
	vbd->colors = bzalloc(sizeof(uint32_t) * vbd->num);
	vbd->num_tex = 1;
	vbd->tvarray = bzalloc(sizeof(struct gs_tvertarray));
	vbd->tvarray[0].width = 4;
	vbd->tvarray[0].array = bzalloc(sizeof(float) * 4 * vbd->num);
	return gs_vertexbuffer_create(vbd, GS_DYNAMIC);
}

static void *particles_create(obs_data_t *settings, obs_source_t *source)
{
	struct particles_source *s = bzalloc(sizeof(*s));
	s->source = source;
	s->hotkey = OBS_INVALID_HOTKEY_ID;
	s->parts = bzalloc(sizeof(struct particle) * HARD_MAX);
	s->rng = (uint32_t)(os_gettime_ns() | 1);

	obs_enter_graphics();
	s->effect = myobs_load_effect("particles.effect");
	if (s->effect)
		s->vb = create_vb();
	s->render = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();

	if (!s->effect || !s->vb) {
		particles_destroy(s);
		return NULL;
	}

	s->hotkey = obs_hotkey_register_source(source, "myobs_particles.burst", obs_module_text("Particles.Burst"),
					       burst_hotkey, s);
	particles_update(s, settings);
	return s;
}

static void particles_tick(void *data, float seconds)
{
	struct particles_source *s = data;
	if (seconds > 0.1f)
		seconds = 0.1f;
	s->time += seconds;

	/* spawn */
	long bursts = os_atomic_exchange_long(&s->pending_bursts, 0);
	for (long b = 0; b < bursts; b++)
		for (int i = 0; i < s->burst_count; i++)
			spawn(s, true);

	if (s->continuous && obs_source_showing(s->source)) {
		s->spawn_acc += s->rate * seconds;
		while (s->spawn_acc >= 1.0f) {
			spawn(s, false);
			s->spawn_acc -= 1.0f;
		}
	} else {
		s->spawn_acc = 0.0f;
	}

	/* style physics */
	float g = s->gravity, drag = 0.3f, sway = 0.0f;
	switch (s->style) {
	case STYLE_CONFETTI:
		drag = 1.6f;
		sway = 40.0f;
		break;
	case STYLE_SNOW:
		g *= 0.12f;
		drag = 1.2f;
		sway = 25.0f;
		break;
	case STYLE_SPARKS:
		drag = 0.6f;
		break;
	case STYLE_HEARTS:
		g *= -0.25f;
		drag = 1.0f;
		sway = 30.0f;
		break;
	case STYLE_BUBBLES:
		g *= -0.2f;
		drag = 1.0f;
		sway = 35.0f;
		break;
	}

	const float damp = expf(-drag * seconds);
	const float w = (float)s->cx, h = (float)s->cy;
	size_t n = 0;
	if (s->count > s->max_particles)
		s->count = s->max_particles;
	for (size_t i = 0; i < s->count; i++) {
		struct particle p = s->parts[i];
		p.life += seconds;
		p.vy += g * seconds;
		p.vx += s->wind * seconds;
		p.vx *= damp;
		p.vy *= damp;
		p.x += (p.vx + sway * sinf(p.phase + s->time * 2.0f)) * seconds;
		p.y += p.vy * seconds;
		p.rot += p.vrot * seconds;

		const float m = p.size * 4.0f;
		bool dead = p.life >= p.max_life || p.x < -m || p.x > w + m || p.y > h + m * 2.0f ||
			    p.y < -h - m * 2.0f;
		/* rising styles never come back once they leave the top */
		if ((s->style == STYLE_HEARTS || s->style == STYLE_BUBBLES) && p.y < -m)
			dead = true;
		if (!dead)
			s->parts[n++] = p;
	}
	s->count = n;
}

static void set_vertex(struct gs_vb_data *vbd, size_t v, float x, float y, uint32_t color, float u, float uv_v,
		       float shape, float shade)
{
	vec3_set(&vbd->points[v], x, y, 0.0f);
	vbd->colors[v] = color;
	float *t = (float *)vbd->tvarray[0].array + v * 4;
	t[0] = u;
	t[1] = uv_v;
	t[2] = shape;
	t[3] = shade;
}

/* Builds the vertex buffer and draws the particles into s->render. */
static bool particles_draw(struct particles_source *s)
{
	struct gs_vb_data *vbd = gs_vertexbuffer_get_data(s->vb);
	const float shape = (float)s->style;
	size_t v = 0;

	for (size_t i = 0; i < s->count; i++) {
		const struct particle *p = &s->parts[i];

		/* fade in quickly, fade out over the last 30% of life */
		float t = p->life / p->max_life;
		float alpha = fminf(p->life * 8.0f, 1.0f) * fminf((1.0f - t) / 0.3f, 1.0f);
		if (alpha <= 0.0f)
			continue;
		uint32_t color = p->color | ((uint32_t)(alpha * 255.0f) << 24);

		float hw = p->size * 0.5f, hh = p->size * 0.5f, rot = p->rot, shade = 1.0f;
		if (s->style == STYLE_CONFETTI) {
			/* paper flipping in 3D: squash one axis */
			float flip = cosf(p->phase + s->time * (3.0f + fabsf(p->vrot)));
			hh = p->size * 0.3f * fmaxf(fabsf(flip), 0.08f);
			shade = fabsf(flip);
		} else if (s->style == STYLE_SPARKS) {
			float vlen = sqrtf(p->vx * p->vx + p->vy * p->vy);
			rot = atan2f(p->vy, p->vx);
			hw = p->size * 0.5f + vlen * 0.03f;
			hh = p->size * 0.3f;
		}

		const float c = cosf(rot), sn = sinf(rot);
		const float ux = c * hw, uy = sn * hw;  /* local x axis */
		const float vx = -sn * hh, vy = c * hh; /* local y axis */

		float x0 = p->x - ux - vx, y0 = p->y - uy - vy; /* (-1,-1) */
		float x1 = p->x + ux - vx, y1 = p->y + uy - vy; /* ( 1,-1) */
		float x2 = p->x - ux + vx, y2 = p->y - uy + vy; /* (-1, 1) */
		float x3 = p->x + ux + vx, y3 = p->y + uy + vy; /* ( 1, 1) */

		set_vertex(vbd, v++, x0, y0, color, -1.0f, -1.0f, shape, shade);
		set_vertex(vbd, v++, x1, y1, color, 1.0f, -1.0f, shape, shade);
		set_vertex(vbd, v++, x2, y2, color, -1.0f, 1.0f, shape, shade);
		set_vertex(vbd, v++, x2, y2, color, -1.0f, 1.0f, shape, shade);
		set_vertex(vbd, v++, x1, y1, color, 1.0f, -1.0f, shape, shade);
		set_vertex(vbd, v++, x3, y3, color, 1.0f, 1.0f, shape, shade);
	}
	if (!v)
		return false;

	/* upload only the vertices in use (the buffer holds HARD_MAX particles) */
	const size_t cap = vbd->num;
	vbd->num = v;
	gs_vertexbuffer_flush(s->vb);
	vbd->num = cap;

	/* draw into a texture of the source size so particles outside the
	 * source bounds are clipped like any other source */
	gs_texrender_reset(s->render);
	if (!gs_texrender_begin(s->render, s->cx, s->cy))
		return false;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)s->cx, 0.0f, (float)s->cy, -100.0f, 100.0f);

	gs_load_vertexbuffer(s->vb);
	gs_load_indexbuffer(NULL);

	gs_blend_state_push();
	if (s->style == STYLE_SPARKS)
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ONE);
	else
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	while (gs_effect_loop(s->effect, "Draw"))
		gs_draw(GS_TRIS, 0, (uint32_t)v);

	gs_blend_state_pop();
	gs_load_vertexbuffer(NULL);
	gs_texrender_end(s->render);
	return true;
}

static void particles_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct particles_source *s = data;
	if (!s->count)
		return;

	/* build and draw once per frame, also when the source is shown in several
	 * scenes or projectors */
	const uint64_t ts = obs_get_video_frame_time();
	if (ts != s->drawn_ts || !s->drawn) {
		s->drawn = particles_draw(s);
		s->drawn_ts = ts;
	}
	if (!s->drawn)
		return;

	gs_texture_t *tex = gs_texrender_get_texture(s->render);
	if (!tex)
		return;
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_PREMULTIPLIED_ALPHA);
	gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(def, "Draw"))
		gs_draw_sprite(tex, 0, s->cx, s->cy);
	gs_blend_state_pop();
}

static uint32_t particles_width(void *data)
{
	return ((struct particles_source *)data)->cx;
}

static uint32_t particles_height(void *data)
{
	return ((struct particles_source *)data)->cy;
}

static obs_properties_t *particles_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	p = obs_properties_add_list(props, S_STYLE, obs_module_text("Particles.Style"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Particles.Style.Confetti"), STYLE_CONFETTI);
	obs_property_list_add_int(p, obs_module_text("Particles.Style.Snow"), STYLE_SNOW);
	obs_property_list_add_int(p, obs_module_text("Particles.Style.Sparks"), STYLE_SPARKS);
	obs_property_list_add_int(p, obs_module_text("Particles.Style.Hearts"), STYLE_HEARTS);
	obs_property_list_add_int(p, obs_module_text("Particles.Style.Bubbles"), STYLE_BUBBLES);

	obs_properties_add_button2(props, "burst_now", obs_module_text("Particles.BurstNow"), burst_clicked, data);
	obs_properties_add_bool(props, S_CONTINUOUS, obs_module_text("Particles.Continuous"));
	obs_properties_add_float_slider(props, S_RATE, obs_module_text("Particles.Rate"), 1.0, 500.0, 1.0);
	obs_properties_add_int_slider(props, S_BURST_COUNT, obs_module_text("Particles.BurstCount"), 1, 2000, 1);
	p = obs_properties_add_float_slider(props, S_BURST_X, obs_module_text("Particles.BurstX"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_BURST_Y, obs_module_text("Particles.BurstY"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	obs_properties_add_float_slider(props, S_GRAVITY, obs_module_text("Particles.Gravity"), -1000.0, 2000.0,
					10.0);
	obs_properties_add_float_slider(props, S_SPEED, obs_module_text("Particles.Speed"), 10.0, 2000.0, 10.0);
	obs_properties_add_float_slider(props, S_WIND, obs_module_text("Particles.Wind"), -500.0, 500.0, 5.0);
	p = obs_properties_add_float_slider(props, S_SIZE, obs_module_text("Particles.Size"), 2.0, 200.0, 1.0);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(props, S_SIZE_VAR, obs_module_text("Particles.SizeVar"), 0.0, 90.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(props, S_LIFETIME, obs_module_text("Particles.Lifetime"), 0.5, 30.0, 0.5);
	obs_property_float_set_suffix(p, " s");
	obs_properties_add_int(props, S_MAX, obs_module_text("Particles.Max"), 10, HARD_MAX, 10);

	p = obs_properties_add_list(props, S_PALETTE, obs_module_text("Particles.Palette"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Particles.Palette.Auto"), PALETTE_AUTO);
	obs_property_list_add_int(p, obs_module_text("Particles.Palette.Rainbow"), PALETTE_RAINBOW);
	obs_property_list_add_int(p, obs_module_text("Particles.Palette.Custom"), PALETTE_CUSTOM);
	obs_properties_add_color(props, S_COLOR1, obs_module_text("Particles.Color1"));
	obs_properties_add_color(props, S_COLOR2, obs_module_text("Particles.Color2"));

	obs_properties_add_int(props, S_WIDTH, obs_module_text("Particles.Width"), 16, 8192, 1);
	obs_properties_add_int(props, S_HEIGHT, obs_module_text("Particles.Height"), 16, 8192, 1);
	return props;
}

static void particles_defaults(obs_data_t *settings)
{
	struct obs_video_info ovi;
	uint32_t w = 1920, h = 1080;
	if (obs_get_video_info(&ovi)) {
		w = ovi.base_width;
		h = ovi.base_height;
	}
	obs_data_set_default_int(settings, S_WIDTH, w);
	obs_data_set_default_int(settings, S_HEIGHT, h);
	obs_data_set_default_int(settings, S_STYLE, STYLE_CONFETTI);
	obs_data_set_default_bool(settings, S_CONTINUOUS, true);
	obs_data_set_default_double(settings, S_RATE, 60.0);
	obs_data_set_default_int(settings, S_BURST_COUNT, 300);
	obs_data_set_default_double(settings, S_BURST_X, 50.0);
	obs_data_set_default_double(settings, S_BURST_Y, 90.0);
	obs_data_set_default_double(settings, S_GRAVITY, 400.0);
	obs_data_set_default_double(settings, S_SPEED, 500.0);
	obs_data_set_default_double(settings, S_WIND, 0.0);
	obs_data_set_default_double(settings, S_SIZE, 16.0);
	obs_data_set_default_double(settings, S_SIZE_VAR, 40.0);
	obs_data_set_default_double(settings, S_LIFETIME, 8.0);
	obs_data_set_default_int(settings, S_MAX, 2000);
	obs_data_set_default_int(settings, S_PALETTE, PALETTE_AUTO);
	obs_data_set_default_int(settings, S_COLOR1, 0xFFC8B400);
	obs_data_set_default_int(settings, S_COLOR2, 0xFFE040A0);
}

static void particles_hide(void *data)
{
	struct particles_source *s = data;
	obs_enter_graphics();
	myobs_texrender_release(&s->render, GS_RGBA);
	obs_leave_graphics();
}

struct obs_source_info myobs_particles_source = {
	.id = "myobs_particles",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.icon_type = OBS_ICON_TYPE_CUSTOM,
	.get_name = particles_get_name,
	.create = particles_create,
	.destroy = particles_destroy,
	.update = particles_update,
	.video_tick = particles_tick,
	.video_render = particles_render,
	.hide = particles_hide,
	.get_width = particles_width,
	.get_height = particles_height,
	.get_properties = particles_properties,
	.get_defaults = particles_defaults,
};
