/* Small CPU image helpers for the AI filters (all run on the worker threads at inference resolution). */

#include <math.h>
#include <string.h>
#include "ai-imgproc.h"

void ai_rgba_to_tensor(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, float *dst, uint32_t dw,
		       uint32_t dh, bool chw, float scale, float bias)
{
	const float fx = (float)w / (float)dw, fy = (float)h / (float)dh;
	int nx = (int)ceilf(fx), ny = (int)ceilf(fy);
	if (nx < 1)
		nx = 1;
	if (ny < 1)
		ny = 1;
	if (nx > 4)
		nx = 4;
	if (ny > 4)
		ny = 4;
	const float inv = scale / (float)(nx * ny);
	const size_t plane = (size_t)dw * dh;

	for (uint32_t y = 0; y < dh; y++) {
		for (uint32_t x = 0; x < dw; x++) {
			uint32_t sr = 0, sg = 0, sb = 0;
			for (int j = 0; j < ny; j++) {
				uint32_t sy = (uint32_t)(((float)y + ((float)j + 0.5f) / (float)ny) * fy);
				if (sy >= h)
					sy = h - 1;
				const uint8_t *row = rgba + (size_t)sy * stride;
				for (int i = 0; i < nx; i++) {
					uint32_t sx = (uint32_t)(((float)x + ((float)i + 0.5f) / (float)nx) * fx);
					if (sx >= w)
						sx = w - 1;
					const uint8_t *p = row + (size_t)sx * 4;
					sr += p[0];
					sg += p[1];
					sb += p[2];
				}
			}
			const float r = (float)sr * inv + bias, g = (float)sg * inv + bias, b = (float)sb * inv + bias;
			const size_t idx = (size_t)y * dw + x;
			if (chw) {
				dst[idx] = r;
				dst[plane + idx] = g;
				dst[2 * plane + idx] = b;
			} else {
				dst[idx * 3] = r;
				dst[idx * 3 + 1] = g;
				dst[idx * 3 + 2] = b;
			}
		}
	}
}

void ai_resize_f32(const float *src, uint32_t sw, uint32_t sh, float *dst, uint32_t dw, uint32_t dh)
{
	const float fx = (float)sw / (float)dw, fy = (float)sh / (float)dh;
	for (uint32_t y = 0; y < dh; y++) {
		float sy = ((float)y + 0.5f) * fy - 0.5f;
		if (sy < 0.0f)
			sy = 0.0f;
		uint32_t y0 = (uint32_t)sy;
		if (y0 >= sh - 1)
			y0 = sh > 1 ? sh - 2 : 0;
		const float ty = sh > 1 ? fminf(sy - (float)y0, 1.0f) : 0.0f;
		const float *r0 = src + (size_t)y0 * sw;
		const float *r1 = sh > 1 ? r0 + sw : r0;
		for (uint32_t x = 0; x < dw; x++) {
			float sx = ((float)x + 0.5f) * fx - 0.5f;
			if (sx < 0.0f)
				sx = 0.0f;
			uint32_t x0 = (uint32_t)sx;
			if (x0 >= sw - 1)
				x0 = sw > 1 ? sw - 2 : 0;
			const float tx = sw > 1 ? fminf(sx - (float)x0, 1.0f) : 0.0f;
			const uint32_t x1 = sw > 1 ? x0 + 1 : x0;
			const float a = r0[x0] + (r0[x1] - r0[x0]) * tx;
			const float b = r1[x0] + (r1[x1] - r1[x0]) * tx;
			dst[(size_t)y * dw + x] = a + (b - a) * ty;
		}
	}
}

void ai_rgba_to_gray(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, float *dst)
{
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *p = rgba + (size_t)y * stride;
		float *d = dst + (size_t)y * w;
		for (uint32_t x = 0; x < w; x++, p += 4)
			d[x] = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) * (1.0f / 255.0f);
	}
}

void ai_box_filter(const float *src, float *dst, uint32_t w, uint32_t h, int r, float *tmp)
{
	/* vertical running sums per column into dst, then horizontal per row via tmp */
	const int W = (int)w, H = (int)h;
	float *col = tmp; /* w floats: running column sums */
	memset(col, 0, sizeof(float) * w);
	for (int y = 0; y <= r && y < H; y++)
		for (int x = 0; x < W; x++)
			col[x] += src[(size_t)y * w + x];
	for (int y = 0; y < H; y++) {
		const int y0 = y - r, y1 = y + r;
		const float cnt_y = (float)((y1 < H ? y1 : H - 1) - (y0 > 0 ? y0 : 0) + 1);
		float *drow = dst + (size_t)y * w;
		/* horizontal pass on the column sums */
		float acc = 0.0f;
		for (int x = 0; x <= r && x < W; x++)
			acc += col[x];
		for (int x = 0; x < W; x++) {
			const int x0 = x - r, x1 = x + r;
			const float cnt_x = (float)((x1 < W ? x1 : W - 1) - (x0 > 0 ? x0 : 0) + 1);
			drow[x] = acc / (cnt_x * cnt_y);
			if (x1 + 1 < W)
				acc += col[x1 + 1];
			if (x0 >= 0)
				acc -= col[x0];
		}
		/* slide the column window */
		if (y1 + 1 < H) {
			const float *add = src + (size_t)(y1 + 1) * w;
			for (int x = 0; x < W; x++)
				col[x] += add[x];
		}
		if (y0 >= 0) {
			const float *sub = src + (size_t)y0 * w;
			for (int x = 0; x < W; x++)
				col[x] -= sub[x];
		}
	}
}

/* mean_a, mean_b of the guided filter. work: 6*w*h + w floats */
static void ai_guided_coeffs(const float *I, const float *p, float *A, float *B, uint32_t w, uint32_t h, int r,
			     float eps, float *work)
{
	const size_t n = (size_t)w * h;
	float *mI = work, *mp = work + n, *mIp = work + 2 * n, *mII = work + 3 * n, *a = work + 4 * n,
	      *b = work + 5 * n, *tmp = work + 6 * n;
	for (size_t i = 0; i < n; i++) {
		a[i] = I[i] * p[i];
		b[i] = I[i] * I[i];
	}
	ai_box_filter(I, mI, w, h, r, tmp);
	ai_box_filter(p, mp, w, h, r, tmp);
	ai_box_filter(a, mIp, w, h, r, tmp);
	ai_box_filter(b, mII, w, h, r, tmp);
	for (size_t i = 0; i < n; i++) {
		const float var = mII[i] - mI[i] * mI[i];
		const float cov = mIp[i] - mI[i] * mp[i];
		const float ai = cov / (var + eps);
		a[i] = ai;
		b[i] = mp[i] - ai * mI[i];
	}
	ai_box_filter(a, A, w, h, r, tmp);
	ai_box_filter(b, B, w, h, r, tmp);
}

void ai_guided_filter(const float *I, const float *p, float *q, uint32_t w, uint32_t h, int r, float eps,
		      float *work)
{
	const size_t n = (size_t)w * h;
	float *A = work + 6 * n + w, *B = A + n;
	ai_guided_coeffs(I, p, A, B, w, h, r, eps, work);
	for (size_t i = 0; i < n; i++) {
		float v = A[i] * I[i] + B[i];
		q[i] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
	}
}

static void downsample(const float *src, uint32_t w, uint32_t h, float *dst, uint32_t s, uint32_t ws, uint32_t hs)
{
	const float inv = 1.0f / (float)(s * s);
	for (uint32_t y = 0; y < hs; y++) {
		for (uint32_t x = 0; x < ws; x++) {
			float acc = 0.0f;
			for (uint32_t j = 0; j < s; j++) {
				uint32_t sy = y * s + j;
				if (sy >= h)
					sy = h - 1;
				const float *row = src + (size_t)sy * w;
				for (uint32_t i = 0; i < s; i++) {
					uint32_t sx = x * s + i;
					acc += row[sx < w ? sx : w - 1];
				}
			}
			dst[(size_t)y * ws + x] = acc * inv;
		}
	}
}

size_t ai_fast_guided_work(uint32_t w, uint32_t h, uint32_t s)
{
	if (s <= 1)
		return (size_t)w * h * 8 + w + 16;
	const uint32_t ws = (w + s - 1) / s, hs = (h + s - 1) / s;
	const size_t ns = (size_t)ws * hs;
	return ns * 10 + ws + (size_t)w * h * 2 + 16;
}

void ai_fast_guided_filter(const float *I, const float *p, float *q, uint32_t w, uint32_t h, int r, float eps,
			   uint32_t s, float *work)
{
	if (s <= 1) {
		ai_guided_filter(I, p, q, w, h, r, eps, work);
		return;
	}
	const uint32_t ws = (w + s - 1) / s, hs = (h + s - 1) / s;
	const size_t ns = (size_t)ws * hs, n = (size_t)w * h;
	float *Is = work, *ps = Is + ns, *As = ps + ns, *Bs = As + ns, *gw = Bs + ns; /* gw: 6*ns + ws */
	float *A = gw + 6 * ns + ws, *B = A + n;
	downsample(I, w, h, Is, s, ws, hs);
	downsample(p, w, h, ps, s, ws, hs);
	int rs = r / (int)s;
	ai_guided_coeffs(Is, ps, As, Bs, ws, hs, rs < 1 ? 1 : rs, eps, gw);
	ai_resize_f32(As, ws, hs, A, w, h);
	ai_resize_f32(Bs, ws, hs, B, w, h);
	for (size_t i = 0; i < n; i++) {
		float v = A[i] * I[i] + B[i];
		q[i] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
	}
}
