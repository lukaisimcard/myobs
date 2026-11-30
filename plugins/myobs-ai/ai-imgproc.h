#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* RGBA8 (w x h, stride bytes) -> float tensor dw x dh, value = px * scale + bias.
 * chw: planar R,G,B (NCHW) else interleaved RGB (NHWC). Downscaling averages the footprint. */
void ai_rgba_to_tensor(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, float *dst, uint32_t dw,
		       uint32_t dh, bool chw, float scale, float bias);

/* bilinear resize of a single channel float image (pixel-center aligned) */
void ai_resize_f32(const float *src, uint32_t sw, uint32_t sh, float *dst, uint32_t dw, uint32_t dh);

/* luma 0..1 */
void ai_rgba_to_gray(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, float *dst);

/* mean over a (2r+1)^2 window clamped at the borders; tmp: w floats */
void ai_box_filter(const float *src, float *dst, uint32_t w, uint32_t h, int r, float *tmp);

/* He et al. guided filter, gray guide I, input p, output q (may alias p). work: 8*w*h + w floats */
void ai_guided_filter(const float *I, const float *p, float *q, uint32_t w, uint32_t h, int r, float eps,
		      float *work);

/* fast guided filter (coefficients at 1/s resolution). work: ai_fast_guided_work() floats */
void ai_fast_guided_filter(const float *I, const float *p, float *q, uint32_t w, uint32_t h, int r, float eps,
			   uint32_t s, float *work);
size_t ai_fast_guided_work(uint32_t w, uint32_t h, uint32_t s);
