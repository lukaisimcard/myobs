#pragma once

#include <graphics/graphics.h>
#include <stdbool.h>

/* Small ASCII bitmap font for overlays: glyphs 32..126 rasterized once with GDI (antialiased) into an R8 atlas. */

#define AI_FONT_FIRST 32
#define AI_FONT_COUNT 95

struct ai_font {
	gs_texture_t *tex;
	uint32_t tex_w, tex_h;
	int cell_w, cell_h, cols;
	int px;      /* rasterized height */
	int ascent;
	float adv[AI_FONT_COUNT]; /* advance in pixels at px */
};

/* graphics thread */
bool ai_font_init(struct ai_font *f, const char *face, int px, bool bold);
void ai_font_free(struct ai_font *f);
/* width of a string drawn with height `size` pixels */
float ai_font_width(const struct ai_font *f, const char *s, float size);
/* glyph uv rectangle (u0, v0, u1, v1) and drawn width at height `size` */
bool ai_font_glyph(const struct ai_font *f, char c, float size, float *uv, float *w);
