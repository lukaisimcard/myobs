#include <windows.h>
#include <util/bmem.h>
#include <string.h>
#include "ai-font.h"

bool ai_font_init(struct ai_font *f, const char *face, int px, bool bold)
{
	memset(f, 0, sizeof(*f));
	f->px = px;
	f->cols = 16;
	f->cell_h = px + px / 4;
	f->cell_w = px + px / 4;
	const int rows = (AI_FONT_COUNT + f->cols - 1) / f->cols;
	const int W = f->cell_w * f->cols, H = f->cell_h * rows;

	HDC dc = CreateCompatibleDC(NULL);
	if (!dc)
		return false;
	BITMAPINFO bi = {0};
	bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
	bi.bmiHeader.biWidth = W;
	bi.bmiHeader.biHeight = -H;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *bits = NULL;
	HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
	if (!bmp || !bits) {
		DeleteDC(dc);
		return false;
	}
	HGDIOBJ old_bmp = SelectObject(dc, bmp);
	wchar_t wface[64];
	MultiByteToWideChar(CP_UTF8, 0, face, -1, wface, 64);
	HFONT font = CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
				 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, wface);
	HGDIOBJ old_font = SelectObject(dc, font);
	memset(bits, 0, (size_t)W * H * 4);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, RGB(255, 255, 255));
	TEXTMETRICW tm;
	GetTextMetricsW(dc, &tm);
	f->ascent = tm.tmAscent;
	for (int i = 0; i < AI_FONT_COUNT; i++) {
		wchar_t ch = (wchar_t)(AI_FONT_FIRST + i);
		SIZE sz;
		GetTextExtentPoint32W(dc, &ch, 1, &sz);
		f->adv[i] = (float)sz.cx;
		int x = (i % f->cols) * f->cell_w + 2, y = (i / f->cols) * f->cell_h + (f->cell_h - tm.tmHeight) / 2;
		TextOutW(dc, x, y, &ch, 1);
	}
	GdiFlush();

	uint8_t *a = bmalloc((size_t)W * H);
	const uint8_t *src = bits;
	for (int i = 0; i < W * H; i++)
		a[i] = src[i * 4 + 1]; /* green channel = grayscale coverage */
	SelectObject(dc, old_font);
	SelectObject(dc, old_bmp);
	DeleteObject(font);
	DeleteObject(bmp);
	DeleteDC(dc);

	const uint8_t *data[1] = {a};
	f->tex = gs_texture_create((uint32_t)W, (uint32_t)H, GS_R8, 1, data, 0);
	bfree(a);
	f->tex_w = (uint32_t)W;
	f->tex_h = (uint32_t)H;
	return f->tex != NULL;
}

void ai_font_free(struct ai_font *f)
{
	gs_texture_destroy(f->tex);
	f->tex = NULL;
}

float ai_font_width(const struct ai_font *f, const char *s, float size)
{
	float w = 0.0f, k = size / (float)f->px;
	for (; s && *s; s++) {
		int i = (unsigned char)*s - AI_FONT_FIRST;
		if (i < 0 || i >= AI_FONT_COUNT)
			i = '?' - AI_FONT_FIRST;
		w += f->adv[i] * k;
	}
	return w;
}

bool ai_font_glyph(const struct ai_font *f, char c, float size, float *uv, float *w)
{
	int i = (unsigned char)c - AI_FONT_FIRST;
	if (i < 0 || i >= AI_FONT_COUNT)
		i = '?' - AI_FONT_FIRST;
	const float k = size / (float)f->px;
	const float gw = f->adv[i] + 2.0f; /* 1 px margin around the glyph advance */
	const float x0 = (float)((i % f->cols) * f->cell_w) + 1.0f, y0 = (float)((i / f->cols) * f->cell_h);
	uv[0] = x0 / (float)f->tex_w;
	uv[1] = y0 / (float)f->tex_h;
	uv[2] = (x0 + gw) / (float)f->tex_w;
	uv[3] = (y0 + (float)f->cell_h) / (float)f->tex_h;
	*w = gw * k;
	return c != ' ';
}
