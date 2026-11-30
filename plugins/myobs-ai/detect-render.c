/* AI Detect (myobs): rendering. Object mask (boxes / ellipses / segmentation) -> blur, pixelate, solid, transparent
 * or binary output, stickers, then the overlay (zones, boxes, trails, landmarks, labels, counts) into a composite
 * that is drawn (cropped for the follow cam) to the output. */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/bmem.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "detect-filter.h"

/* ------------------------------------------------------------------------- */
/* colors */

static uint32_t pack(float r, float g, float b, float a)
{
	uint32_t R = (uint32_t)(fminf(fmaxf(r, 0.0f), 1.0f) * 255.0f + 0.5f);
	uint32_t G = (uint32_t)(fminf(fmaxf(g, 0.0f), 1.0f) * 255.0f + 0.5f);
	uint32_t B = (uint32_t)(fminf(fmaxf(b, 0.0f), 1.0f) * 255.0f + 0.5f);
	uint32_t A = (uint32_t)(fminf(fmaxf(a, 0.0f), 1.0f) * 255.0f + 0.5f);
	return R | (G << 8) | (B << 16) | (A << 24);
}

uint32_t dt_palette(int i)
{
	/* golden-ratio hues, bright and saturated */
	float h = fmodf((float)i * 0.618034f + 0.08f, 1.0f) * 6.0f;
	float s = 0.78f, v = 1.0f;
	int k = (int)h;
	float fr = h - (float)k, p = v * (1.0f - s), q = v * (1.0f - s * fr), t = v * (1.0f - s * (1.0f - fr));
	float r, g, b;
	switch (k % 6) {
	case 0: r = v; g = t; b = p; break;
	case 1: r = q; g = v; b = p; break;
	case 2: r = p; g = v; b = t; break;
	case 3: r = p; g = q; b = v; break;
	case 4: r = t; g = p; b = v; break;
	default: r = v; g = p; b = q; break;
	}
	return pack(r, g, b, 1.0f);
}

uint32_t dt_class_color(const struct detect_filter *f, int cls)
{
	if (cls >= 0 && cls < DT_NUM_BUILTIN && f->params.model != DT_MODEL_CUSTOM)
		return f->class_color[cls] | 0xFF000000;
	return dt_palette(cls);
}

uint32_t dt_obj_color(const struct detect_filter *f, const struct sort_track *t)
{
	switch (f->color_by) {
	case DT_COLOR_TRACK:
		return dt_palette(t->id * 7 + 3);
	case DT_COLOR_SINGLE:
		return f->single_color | 0xFF000000;
	case DT_COLOR_CLASS:
	default:
		return dt_class_color(f, t->cls);
	}
}

bool dt_track_visible(const struct detect_filter *f, const struct sort_track *t)
{
	UNUSED_PARAMETER(f);
	return t->confirmed;
}

static void color_vec(struct vec4 *v, uint32_t c)
{
	vec4_set(v, (float)(c & 0xFF) / 255.0f, (float)((c >> 8) & 0xFF) / 255.0f, (float)((c >> 16) & 0xFF) / 255.0f,
		 (float)((c >> 24) & 0xFF) / 255.0f);
}

static uint32_t with_alpha(uint32_t c, float a)
{
	uint32_t A = (uint32_t)(fminf(fmaxf(a, 0.0f), 1.0f) * (float)((c >> 24) & 0xFF) + 0.5f);
	return (c & 0x00FFFFFF) | (A << 24);
}

static bool is_light(uint32_t c)
{
	float r = (float)(c & 0xFF), g = (float)((c >> 8) & 0xFF), b = (float)((c >> 16) & 0xFF);
	return 0.299f * r + 0.587f * g + 0.114f * b > 150.0f;
}

/* ------------------------------------------------------------------------- */
/* effect helpers */

static void set_f(gs_effect_t *e, const char *n, float v)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, n);
	if (p)
		gs_effect_set_float(p, v);
}

static void set_v2(gs_effect_t *e, const char *n, float x, float y)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, n);
	struct vec2 v;
	vec2_set(&v, x, y);
	if (p)
		gs_effect_set_vec2(p, &v);
}

static void set_v4(gs_effect_t *e, const char *n, float x, float y, float z, float w)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, n);
	struct vec4 v;
	vec4_set(&v, x, y, z, w);
	if (p)
		gs_effect_set_vec4(p, &v);
}

static void set_col(gs_effect_t *e, const char *n, uint32_t c)
{
	struct vec4 v;
	color_vec(&v, c);
	set_v4(e, n, v.x, v.y, v.z, v.w);
}

static void set_tex(gs_effect_t *e, const char *n, gs_texture_t *t)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, n);
	if (p)
		gs_effect_set_texture(p, t);
}

static void draw_tech(gs_effect_t *e, const char *tech, float x, float y, float w, float h)
{
	if (w < 1.0f || h < 1.0f)
		return;
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	gs_matrix_scale3f(w, h, 1.0f);
	gs_technique_t *t = gs_effect_get_technique(e, tech);
	size_t passes = gs_technique_begin(t);
	for (size_t i = 0; i < passes; i++) {
		if (gs_technique_begin_pass(t, i)) {
			gs_draw_sprite(NULL, 0, 1, 1);
			gs_technique_end_pass(t);
		}
	}
	gs_technique_end(t);
	gs_matrix_pop();
}

/* ------------------------------------------------------------------------- */
/* vertex batch (colored / textured quads) */

struct batch {
	struct vec3 *pos;
	struct vec2 *uv;
	uint32_t *col;
	size_t n, cap;
};

static void batch_reserve(struct batch *b, size_t add)
{
	if (b->n + add <= b->cap)
		return;
	size_t cap = b->cap ? b->cap * 2 : 1024;
	while (cap < b->n + add)
		cap *= 2;
	b->pos = brealloc(b->pos, sizeof(struct vec3) * cap);
	b->uv = brealloc(b->uv, sizeof(struct vec2) * cap);
	b->col = brealloc(b->col, sizeof(uint32_t) * cap);
	b->cap = cap;
}

static void batch_vert(struct batch *b, float x, float y, float u, float v, uint32_t c)
{
	vec3_set(&b->pos[b->n], x, y, 0.0f);
	vec2_set(&b->uv[b->n], u, v);
	b->col[b->n] = c;
	b->n++;
}

static void batch_quad(struct batch *b, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
		       float v1, uint32_t c)
{
	batch_reserve(b, 6);
	batch_vert(b, x0, y0, u0, v0, c);
	batch_vert(b, x1, y0, u1, v0, c);
	batch_vert(b, x0, y1, u0, v1, c);
	batch_vert(b, x1, y0, u1, v0, c);
	batch_vert(b, x1, y1, u1, v1, c);
	batch_vert(b, x0, y1, u0, v1, c);
}

static void batch_rect(struct batch *b, float x0, float y0, float x1, float y1, uint32_t c)
{
	batch_quad(b, x0, y0, x1, y1, 0.0f, 0.0f, 0.0f, 0.0f, c);
}

/* thick segment p0 -> p1 */
static void batch_line(struct batch *b, float x0, float y0, float x1, float y1, float th, uint32_t c0, uint32_t c1)
{
	float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
	if (l < 1e-3f)
		return;
	float nx = -dy / l * th * 0.5f, ny = dx / l * th * 0.5f;
	batch_reserve(b, 6);
	batch_vert(b, x0 + nx, y0 + ny, 0, 0, c0);
	batch_vert(b, x1 + nx, y1 + ny, 0, 0, c1);
	batch_vert(b, x0 - nx, y0 - ny, 0, 0, c0);
	batch_vert(b, x1 + nx, y1 + ny, 0, 0, c1);
	batch_vert(b, x1 - nx, y1 - ny, 0, 0, c1);
	batch_vert(b, x0 - nx, y0 - ny, 0, 0, c0);
}

static float batch_text(struct batch *b, const struct ai_font *font, float x, float y, float size, const char *s,
			uint32_t c)
{
	const float k = size / (float)font->px;
	float pen = x;
	for (; *s; s++) {
		float uv[4], gw;
		bool ink = ai_font_glyph(font, *s, size, uv, &gw);
		if (ink)
			batch_quad(b, pen - k, y, pen - k + gw, y + (float)font->cell_h * k, uv[0], uv[1], uv[2], uv[3], c);
		int i = (unsigned char)*s - AI_FONT_FIRST;
		if (i < 0 || i >= AI_FONT_COUNT)
			i = '?' - AI_FONT_FIRST;
		pen += font->adv[i] * k;
	}
	return pen - x;
}

static void batch_free(struct batch *b)
{
	bfree(b->pos);
	bfree(b->uv);
	bfree(b->col);
	memset(b, 0, sizeof(*b));
}

static void batch_draw(struct detect_filter *f, struct batch *b, const char *tech, gs_texture_t *tex)
{
	if (!b->n)
		return;
	if (!f->vb || f->vb_cap < b->n) {
		gs_vertexbuffer_destroy(f->vb);
		size_t cap = 4096;
		while (cap < b->n)
			cap *= 2;
		struct gs_vb_data *d = gs_vbdata_create();
		d->num = cap;
		d->points = bzalloc(sizeof(struct vec3) * cap);
		d->colors = bzalloc(sizeof(uint32_t) * cap);
		d->num_tex = 1;
		d->tvarray = bzalloc(sizeof(struct gs_tvertarray));
		d->tvarray[0].width = 2;
		d->tvarray[0].array = bzalloc(sizeof(struct vec2) * cap);
		f->vb = gs_vertexbuffer_create(d, GS_DYNAMIC);
		f->vb_cap = f->vb ? cap : 0;
		if (!f->vb)
			return;
	}
	struct gs_vb_data *d = gs_vertexbuffer_get_data(f->vb);
	memcpy(d->points, b->pos, sizeof(struct vec3) * b->n);
	memcpy(d->colors, b->col, sizeof(uint32_t) * b->n);
	memcpy(d->tvarray[0].array, b->uv, sizeof(struct vec2) * b->n);
	gs_vertexbuffer_flush(f->vb);
	gs_effect_t *e = f->effect;
	if (tex)
		set_tex(e, "image", tex);
	gs_set_cull_mode(GS_NEITHER);
	gs_technique_t *t = gs_effect_get_technique(e, tech);
	size_t passes = gs_technique_begin(t);
	for (size_t i = 0; i < passes; i++) {
		if (gs_technique_begin_pass(t, i)) {
			/* load after the pass so the input layout matches this vertex shader (color + uv) */
			gs_load_vertexbuffer(f->vb);
			gs_load_indexbuffer(NULL);
			gs_draw(GS_TRIS, 0, (uint32_t)b->n);
			gs_technique_end_pass(t);
		}
	}
	gs_technique_end(t);
	gs_load_vertexbuffer(NULL);
}

/* ------------------------------------------------------------------------- */

struct pxbox {
	float x0, y0, x1, y1;
};

static struct pxbox track_px(const struct sort_track *t, uint32_t cx, uint32_t cy, float expand)
{
	float x0, y0, x1, y1;
	sort_track_box(t, &x0, &y0, &x1, &y1);
	struct pxbox b = {x0 * (float)cx, y0 * (float)cy, x1 * (float)cx, y1 * (float)cy};
	float ex = (b.x1 - b.x0) * expand * 0.5f, ey = (b.y1 - b.y0) * expand * 0.5f;
	b.x0 -= ex;
	b.x1 += ex;
	b.y0 -= ey;
	b.y1 += ey;
	return b;
}

static void build_mask(struct detect_filter *f, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = f->effect;
	uint32_t mw = cx / 2 ? cx / 2 : 1, mh = cy / 2 ? cy / 2 : 1;
	gs_texrender_reset(f->mask_rt);
	if (!gs_texrender_begin(f->mask_rt, mw, mh))
		return;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(true);
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ONE);
	gs_blend_op(GS_BLEND_OP_MAX);
	for (int i = 0; i < f->tracker.n; i++) {
		const struct sort_track *t = &f->tracker.tracks[i];
		if (!dt_track_visible(f, t))
			continue;
		struct pxbox b = track_px(t, cx, cy, f->mask_expand);
		float w = b.x1 - b.x0, h = b.y1 - b.y0;
		float fe = f->mask_feather * fminf(w, h) * 0.5f + 1.0f;
		float m = fe + 2.0f;
		const bool seg = f->params.precise && t->seg >= 0 && f->seg_tex;
		set_v2(e, "size", w + 2.0f * m, h + 2.0f * m);
		set_v2(e, "half_size", w * 0.5f, h * 0.5f);
		set_f(e, "radius", fminf(w, h) * 0.5f * fmaxf(f->roundness, 0.35f));
		set_f(e, "feather", fe);
		set_f(e, "shape", seg ? 0.0f : (float)f->mask_shape);
		if (seg) {
			struct pxbox tb = track_px(t, cx, cy, 0.0f);
			float tw = tb.x1 - tb.x0, th = tb.y1 - tb.y0;
			float c0x = tb.x0 + t->crop[0] * tw, c0y = tb.y0 + t->crop[1] * th;
			float c1x = tb.x0 + t->crop[2] * tw, c1y = tb.y0 + t->crop[3] * th;
			float ccx = (b.x0 + b.x1) * 0.5f, ccy = (b.y0 + b.y1) * 0.5f;
			float cw = fmaxf(c1x - c0x, 1.0f), ch = fmaxf(c1y - c0y, 1.0f);
			set_v4(e, "segxf", 1.0f / cw, 1.0f / ch, (ccx - c0x) / cw, (ccy - c0y) / ch);
			set_f(e, "segtile", (float)t->seg);
			set_v2(e, "segu", 1.0f / (float)DT_SEG_TILES, (float)t->seg / (float)DT_SEG_TILES);
			/* gs_technique_end resets every param, so the texture is set per draw */
			set_tex(e, "segtex", f->seg_tex);
		} else {
			set_f(e, "segtile", -1.0f);
		}
		draw_tech(e, "MaskBox", b.x0 - m, b.y0 - m, w + 2.0f * m, h + 2.0f * m);
	}
	gs_blend_state_pop();
	gs_texrender_end(f->mask_rt);
}

static void plain_copy(gs_texture_t *tex, uint32_t w, uint32_t h)
{
	gs_effect_t *d = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(d, "image"), tex);
	while (gs_effect_loop(d, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
}

static gs_texture_t *blur_source(struct detect_filter *f, gs_texture_t *src, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = f->effect;
	float radius = (float)f->blur_strength / 100.0f * (float)cy * 0.05f;
	if (radius < 1.0f)
		radius = 1.0f;
	uint32_t d = 1;
	while (radius / (float)d > 8.0f && d < 32)
		d *= 2;
	uint32_t dw = (cx + d - 1) / d, dh = (cy + d - 1) / d;
	const float step = radius / (float)d / 12.0f;
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	gs_texrender_reset(f->blur_a);
	if (!gs_texrender_begin(f->blur_a, dw, dh)) {
		gs_blend_state_pop();
		return NULL;
	}
	gs_ortho(0.0f, (float)dw, 0.0f, (float)dh, -100.0f, 100.0f);
	plain_copy(src, dw, dh);
	gs_texrender_end(f->blur_a);
	for (int pass = 0; pass < 2; pass++) {
		gs_texrender_t *from = pass == 0 ? f->blur_a : f->blur_b, *to = pass == 0 ? f->blur_b : f->blur_a;
		gs_texrender_reset(to);
		if (!gs_texrender_begin(to, dw, dh))
			break;
		gs_ortho(0.0f, (float)dw, 0.0f, (float)dh, -100.0f, 100.0f);
		set_tex(e, "image", gs_texrender_get_texture(from));
		set_v2(e, "texel", pass == 0 ? step / (float)dw : 0.0f, pass == 0 ? 0.0f : step / (float)dh);
		draw_tech(e, "Blur", 0.0f, 0.0f, (float)dw, (float)dh);
		gs_texrender_end(to);
	}
	gs_blend_state_pop();
	return gs_texrender_get_texture(f->blur_a);
}

static void draw_composite(struct detect_filter *f, gs_texture_t *src, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = f->effect;
	const bool masking = f->mask_mode != DT_MASK_NONE && f->mask_mode != DT_MASK_STICKER;
	const char *tech = "Plain";
	gs_texture_t *blur = NULL;
	if (masking) {
		build_mask(f, cx, cy);
		switch (f->mask_mode) {
		case DT_MASK_BLUR:
			blur = blur_source(f, src, cx, cy);
			tech = blur ? "BlurMask" : "Plain";
			break;
		case DT_MASK_PIXELATE:
			tech = "Pixelate";
			break;
		case DT_MASK_SOLID:
			tech = "SolidMask";
			break;
		case DT_MASK_TRANSPARENT:
			tech = "Transparent";
			break;
		case DT_MASK_BINARY:
			tech = "Binary";
			break;
		default:
			break;
		}
	}
	set_tex(e, "image", src);
	set_tex(e, "mask", masking ? gs_texrender_get_texture(f->mask_rt) : NULL);
	set_tex(e, "bgtex", blur);
	set_col(e, "color", f->mask_color);
	float px = (float)(f->pixel_size < 2 ? 2 : f->pixel_size) * (float)cy / 1080.0f;
	set_v2(e, "pix", px / (float)cx, px / (float)cy);
	set_f(e, "invert", f->mask_invert ? 1.0f : 0.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	draw_tech(e, tech, 0.0f, 0.0f, (float)cx, (float)cy);
	gs_blend_state_pop();
}

static void draw_stickers(struct detect_filter *f, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = f->effect;
	const bool img = f->sticker_loaded && f->sticker.texture;
	for (int i = 0; i < f->tracker.n; i++) {
		const struct sort_track *t = &f->tracker.tracks[i];
		if (!dt_track_visible(f, t))
			continue;
		struct pxbox b = track_px(t, cx, cy, f->mask_expand);
		float w = b.x1 - b.x0, h = b.y1 - b.y0, mx = (b.x0 + b.x1) * 0.5f, my = (b.y0 + b.y1) * 0.5f;
		float sw, sh;
		if (img) {
			float iw = (float)f->sticker.cx, ih = (float)f->sticker.cy;
			float s = fmaxf(w / iw, h / ih) * f->sticker_scale; /* cover the object */
			sw = iw * s;
			sh = ih * s;
		} else {
			sw = sh = fmaxf(w, h) * f->sticker_scale;
		}
		set_v2(e, "size", sw, sh);
		if (img) /* params reset after every technique */
			set_tex(e, "bgtex", f->sticker.texture);
		draw_tech(e, img ? "Sticker" : "Smiley", mx - sw * 0.5f, my - sh * 0.5f, sw, sh);
	}
}

static void draw_box(gs_effect_t *e, float x0, float y0, float x1, float y1, float th, float radius, float corner,
		     float fill, uint32_t c)
{
	float w = x1 - x0, h = y1 - y0, m = th + 2.0f;
	set_v2(e, "size", w + 2.0f * m, h + 2.0f * m);
	set_v2(e, "half_size", w * 0.5f, h * 0.5f);
	set_f(e, "radius", fminf(radius, fminf(w, h) * 0.5f));
	set_f(e, "thick", th);
	set_f(e, "corner", corner);
	set_f(e, "fill", fill);
	set_col(e, "color", c);
	draw_tech(e, "Box", x0 - m, y0 - m, w + 2.0f * m, h + 2.0f * m);
}

static void draw_overlay(struct detect_filter *f, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = f->effect;
	const float k = (float)cy / 1080.0f;
	const float th = fmaxf(1.0f, (float)f->thickness * k);
	static struct batch solid, text;
	solid.n = text.n = 0;
	const float lsize = fmaxf(10.0f, f->label_size / 100.0f * (float)cy);

	/* zones */
	for (int z = 0; z < DT_NUM_ZONES; z++) {
		const struct dt_zone *zn = &f->zones[z];
		if (!zn->enabled || !zn->show)
			continue;
		float x0 = zn->x * (float)cx, y0 = zn->y * (float)cy, x1 = (zn->x + zn->w) * (float)cx,
		      y1 = (zn->y + zn->h) * (float)cy;
		draw_box(e, x0, y0, x1, y1, fmaxf(2.0f, 2.0f * k), 0.0f, 0.0f, 0.12f, zn->color | 0xFF000000);
		if (f->font_ok) {
			char s[96];
			snprintf(s, sizeof(s), "%s: %d", zn->name[0] ? zn->name : "zone", zn->count);
			float tw = ai_font_width(&f->font, s, lsize);
			batch_rect(&solid, x0, y0, x0 + tw + lsize * 0.6f, y0 + lsize * 1.35f,
				   with_alpha(zn->color | 0xFF000000, 0.8f));
			batch_text(&text, &f->font, x0 + lsize * 0.3f, y0 + lsize * 0.05f, lsize, s,
				   is_light(zn->color) ? 0xFF000000 : 0xFFFFFFFF);
		}
	}

	for (int i = 0; i < f->tracker.n; i++) {
		const struct sort_track *t = &f->tracker.tracks[i];
		if (!dt_track_visible(f, t))
			continue;
		const uint32_t c = dt_obj_color(f, t);
		struct pxbox b = track_px(t, cx, cy, 0.0f);
		float w = b.x1 - b.x0, h = b.y1 - b.y0;
		if (f->show_boxes) {
			float corner = f->corner_style == 1 ? fminf(w, h) * 0.25f : 0.0f;
			draw_box(e, b.x0, b.y0, b.x1, b.y1, th, f->roundness * fminf(w, h) * 0.5f, corner, f->fill_alpha, c);
		}
		if (f->show_trails && t->trail_n >= 2) {
			int want = (int)(f->trail_len * 30.0f);
			int n = t->trail_n < want ? t->trail_n : want;
			for (int j = 0; j + 1 < n; j++) {
				/* j = 0 newest */
				int a = (t->trail_head - j + SORT_TRAIL) % SORT_TRAIL, bb = (t->trail_head - j - 1 + SORT_TRAIL) % SORT_TRAIL;
				float al0 = 1.0f - (float)j / (float)n, al1 = 1.0f - (float)(j + 1) / (float)n;
				batch_line(&solid, t->trail_x[a] * (float)cx, t->trail_y[a] * (float)cy, t->trail_x[bb] * (float)cx,
					   t->trail_y[bb] * (float)cy, fmaxf(2.0f, th), with_alpha(c, al0), with_alpha(c, al1));
			}
		}
		if (f->show_kps && t->has_kps) {
			float r = fmaxf(2.0f, th);
			for (int p = 0; p < 5; p++) {
				float x = t->kps[p * 2] * (float)cx, y = t->kps[p * 2 + 1] * (float)cy;
				batch_rect(&solid, x - r, y - r, x + r, y + r, c);
			}
		}
		if (f->show_labels && f->font_ok && (f->label_class || f->label_conf || f->label_id)) {
			char s[160] = "";
			size_t len = 0;
			if (f->label_class)
				len += (size_t)snprintf(s + len, sizeof(s) - len, "%s", dt_class_name(f, t->cls));
			if (f->label_conf && len < sizeof(s))
				len += (size_t)snprintf(s + len, sizeof(s) - len, "%s%d%%", len ? " " : "",
							(int)lroundf(t->score * 100.0f));
			if (f->label_id && len < sizeof(s))
				len += (size_t)snprintf(s + len, sizeof(s) - len, "%s#%d", len ? " " : "", t->id);
			float tw = ai_font_width(&f->font, s, lsize), lh = lsize * 1.35f;
			float lx = b.x0 - (f->show_boxes ? th * 0.5f : 0.0f), ly = b.y0 - lh - (f->show_boxes ? th * 0.5f : 0.0f);
			if (ly < 0.0f)
				ly = b.y0 + (f->show_boxes ? th * 0.5f : 0.0f);
			if (lx + tw + lsize * 0.6f > (float)cx)
				lx = (float)cx - tw - lsize * 0.6f;
			if (lx < 0.0f)
				lx = 0.0f;
			batch_rect(&solid, lx, ly, lx + tw + lsize * 0.6f, ly + lh, with_alpha(c, 0.9f));
			batch_text(&text, &f->font, lx + lsize * 0.3f, ly + lsize * 0.05f, lsize, s,
				   is_light(c) ? 0xFF000000 : 0xFFFFFFFF);
		}
	}

	/* object count */
	if (f->show_count && f->font_ok) {
		int counts[DT_MAX_CLASSES / 4] = {0};
		int order[64], no = 0, total = 0;
		for (int i = 0; i < f->tracker.n; i++) {
			const struct sort_track *t = &f->tracker.tracks[i];
			if (!dt_track_visible(f, t) || t->cls < 0 || t->cls >= DT_MAX_CLASSES / 4)
				continue;
			if (!counts[t->cls] && no < 64)
				order[no++] = t->cls;
			counts[t->cls]++;
			total++;
		}
		char lines[66][96];
		int nl = 0;
		snprintf(lines[nl++], 96, "%s: %d", obs_module_text("AIDT.Count.Total"), total);
		for (int i = 0; i < no; i++)
			snprintf(lines[nl++], 96, "%s: %d", dt_class_name(f, order[i]), counts[order[i]]);
		float tw = 0.0f;
		for (int i = 0; i < nl; i++)
			tw = fmaxf(tw, ai_font_width(&f->font, lines[i], lsize));
		const float pad = lsize * 0.5f, lh = lsize * 1.3f;
		float bw = tw + 2.0f * pad, bh = lh * (float)nl + 2.0f * pad * 0.6f;
		float x = f->count_pos & 1 ? (float)cx - bw - 12.0f * k : 12.0f * k;
		float y = f->count_pos & 2 ? (float)cy - bh - 12.0f * k : 12.0f * k;
		batch_rect(&solid, x, y, x + bw, y + bh, 0xB0101010);
		for (int i = 0; i < nl; i++)
			batch_text(&text, &f->font, x + pad, y + pad * 0.6f + lh * (float)i, lsize, lines[i],
				   i == 0 ? 0xFFFFFFFF : dt_class_color(f, order[i - 1]));
	}

	batch_draw(f, &solid, "Colored", NULL);
	if (f->font_ok)
		batch_draw(f, &text, "Text", f->font.tex);
}

void dt_render(struct detect_filter *f, gs_texture_t *src, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = f->effect;
	const bool masking = f->mask_mode != DT_MASK_NONE;
	bool zones = false;
	for (int z = 0; z < DT_NUM_ZONES; z++)
		zones = zones || (f->zones[z].enabled && f->zones[z].show);
	const bool overlay = f->show_boxes || f->show_labels || f->show_trails || f->show_count || f->show_kps || zones;
	const bool crop = f->follow && f->cam_valid && f->src_w == cx && f->src_h == cy;
	struct vec4 xf;
	if (crop)
		vec4_set(&xf, f->cam_w / (float)cx, f->cam_h / (float)cy, f->cam_x / (float)cx, f->cam_y / (float)cy);
	else
		vec4_set(&xf, 1.0f, 1.0f, 0.0f, 0.0f);

	gs_blend_state_push();
	if (!masking && !overlay) {
		/* nothing composited: draw (or crop) the source directly */
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		set_tex(e, "image", src);
		gs_effect_set_vec4(gs_effect_get_param_by_name(e, "uvxf"), &xf);
		draw_tech(e, "Crop", 0.0f, 0.0f, (float)cx, (float)cy);
		gs_blend_state_pop();
		return;
	}

	gs_texrender_reset(f->comp_rt);
	if (gs_texrender_begin(f->comp_rt, cx, cy)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		draw_composite(f, src, cx, cy);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		if (f->mask_mode == DT_MASK_STICKER)
			draw_stickers(f, cx, cy);
		if (overlay)
			draw_overlay(f, cx, cy);
		gs_texrender_end(f->comp_rt);
	}
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	set_tex(e, "image", gs_texrender_get_texture(f->comp_rt));
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, "uvxf"), &xf);
	draw_tech(e, "CropPM", 0.0f, 0.0f, (float)cx, (float)cy);
	gs_blend_state_pop();
}

void dt_render_free(struct detect_filter *f)
{
	gs_texture_destroy(f->seg_tex);
	gs_texrender_destroy(f->mask_rt);
	gs_texrender_destroy(f->blur_a);
	gs_texrender_destroy(f->blur_b);
	gs_texrender_destroy(f->comp_rt);
	gs_vertexbuffer_destroy(f->vb);
	ai_font_free(&f->font);
	f->seg_tex = NULL;
	f->mask_rt = f->blur_a = f->blur_b = f->comp_rt = NULL;
	f->vb = NULL;
	(void)batch_free;
}
