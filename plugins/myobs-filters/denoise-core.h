/* myobs Webcam Denoise engine, shared by the Webcam Denoise and Webcam Enhance filters. */
#pragma once

#include <obs-module.h>

struct myobs_denoise_params {
	float temporal;    /* 0..100 */
	float spatial;     /* 0..100 */
	float chroma;      /* 0..100 */
	float detail;      /* 0..100 */
	float motion;      /* 0..100, higher = less ghosting */
	bool auto_noise;   /* estimate the noise level from the picture */
	float noise_level; /* manual luma sigma in 8 bit steps */
};

struct myobs_denoise;

/* create and destroy inside obs_enter_graphics() */
struct myobs_denoise *myobs_denoise_create(const char *log_name);
void myobs_denoise_destroy(struct myobs_denoise *d);
void myobs_denoise_set(struct myobs_denoise *d, const struct myobs_denoise_params *p);
bool myobs_denoise_active(const struct myobs_denoise *d);
/* forget the history (next frame starts fresh) */
void myobs_denoise_reset(struct myobs_denoise *d);
/* reset and free the render targets (graphics thread), they are made again on the next frame */
void myobs_denoise_release(struct myobs_denoise *d);

/* Renders the filter's target through the denoiser once per new source frame. Later calls in the same
 * video frame, and calls while an async source (webcam, media) repeats its last frame, reuse the result.
 * Returns false when nothing could be rendered. */
bool myobs_denoise_process(struct myobs_denoise *d, obs_source_t *filter, uint32_t cx, uint32_t cy);
/* Call from the filter's filter_video callback: an async source delivered a new frame. Once called, the
 * history only advances on new frames (a 30 fps webcam on a 60 fps canvas is denoised once per frame). */
void myobs_denoise_new_frame(struct myobs_denoise *d);
/* Denoised frame in YCoCg (x = luma, yz = chroma), premultiplied alpha in a. */
gs_texture_t *myobs_denoise_texture(struct myobs_denoise *d);
/* Draws the denoised frame (detail restore, YCoCg -> RGB) to the current target. */
void myobs_denoise_draw(struct myobs_denoise *d, uint32_t cx, uint32_t cy);
