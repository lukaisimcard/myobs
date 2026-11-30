/*
 * myobs Auto Level DSP (no libobs dependency, unit tested in test/autolevel_test.c)
 *
 * Automatic gain control towards a target loudness in LUFS:
 *   1. K-weighting (ITU-R BS.1770 pre-filter + RLB high pass) per channel.
 *   2. Mean square energy in 100 ms blocks. Blocks quieter than the gate are
 *      ignored, so silence / room noise never pulls the gain up.
 *   3. Loudness of the last 3 s of *voiced* blocks (short-term, gated). The
 *      wanted gain is target - loudness, clamped to [-max_cut, +max_gain].
 *   4. The applied gain follows the wanted gain in dB with separate attack
 *      (turning down) and release (turning up) time constants.
 *   5. Zero-latency brickwall limiter: instant attack, smooth release, the
 *      output never exceeds the ceiling.
 * All channels share one gain (linked), so the stereo image is kept.
 */
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define AUTOLEVEL_MAX_CH 8
#define AUTOLEVEL_WINDOW_BLOCKS 30 /* 30 x 100 ms = 3 s short-term window */

struct autolevel_biquad {
	double b0, b1, b2, a1, a2;
};

struct autolevel_params {
	float target_lufs;  /* e.g. -16 */
	float max_gain_db;  /* max boost, e.g. 20 */
	float max_cut_db;   /* max reduction, e.g. 20 */
	float gate_lufs;    /* blocks below this (input loudness) are ignored */
	float attack_ms;    /* gain going down */
	float release_ms;   /* gain going up */
	bool limiter;
	float ceiling_db;   /* limiter ceiling in dBFS */
};

struct autolevel_state {
	struct autolevel_params p;
	unsigned rate;
	size_t channels;

	struct autolevel_biquad shelf, hp;
	double z[AUTOLEVEL_MAX_CH][4]; /* shelf z1 z2, hp z1 z2 (direct form II transposed) */
	float weight[AUTOLEVEL_MAX_CH];

	size_t block_len, block_pos;
	double block_sum;

	double window[AUTOLEVEL_WINDOW_BLOCKS];
	size_t win_count, win_pos;

	float wanted_db, gain_db;
	float attack_coef, release_coef;
	float lim_gain, lim_release_coef, ceiling;

	/* read-only meters for the UI / tests */
	float last_block_lufs, shortterm_lufs;
	bool gated;
};

static inline double autolevel_energy_to_lufs(double e)
{
	return e > 1e-12 ? -0.691 + 10.0 * log10(e) : -120.0;
}

static inline float autolevel_coef(float ms, unsigned rate)
{
	if (ms < 0.1f)
		ms = 0.1f;
	return (float)exp(-1.0 / (ms * 0.001 * (double)rate));
}

/* Recomputes coefficients; keeps the running gain and history. */
static inline void autolevel_set_params(struct autolevel_state *s, const struct autolevel_params *p)
{
	s->p = *p;
	s->attack_coef = autolevel_coef(p->attack_ms, s->rate);
	s->release_coef = autolevel_coef(p->release_ms, s->rate);
	s->lim_release_coef = autolevel_coef(80.0f, s->rate);
	s->ceiling = powf(10.0f, p->ceiling_db / 20.0f);
}

static inline void autolevel_init(struct autolevel_state *s, unsigned rate, size_t channels,
				  const struct autolevel_params *p)
{
	memset(s, 0, sizeof(*s));
	if (!rate)
		rate = 48000;
	if (channels > AUTOLEVEL_MAX_CH)
		channels = AUTOLEVEL_MAX_CH;
	s->rate = rate;
	s->channels = channels;

	/* BS.1770 K-weighting, coefficients derived for any sample rate
	 * (same formulas as libebur128). */
	const double pi = 3.14159265358979323846;
	double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
	double K = tan(pi * f0 / rate);
	double Vh = pow(10.0, G / 20.0);
	double Vb = pow(Vh, 0.4996667741545416);
	double a0 = 1.0 + K / Q + K * K;
	s->shelf.b0 = (Vh + Vb * K / Q + K * K) / a0;
	s->shelf.b1 = 2.0 * (K * K - Vh) / a0;
	s->shelf.b2 = (Vh - Vb * K / Q + K * K) / a0;
	s->shelf.a1 = 2.0 * (K * K - 1.0) / a0;
	s->shelf.a2 = (1.0 - K / Q + K * K) / a0;

	f0 = 38.13547087602444;
	Q = 0.5003270373238773;
	K = tan(pi * f0 / rate);
	a0 = 1.0 + K / Q + K * K;
	s->hp.b0 = 1.0;
	s->hp.b1 = -2.0;
	s->hp.b2 = 1.0;
	s->hp.a1 = 2.0 * (K * K - 1.0) / a0;
	s->hp.a2 = (1.0 - K / Q + K * K) / a0;

	/* Channel weights: L R C = 1, surrounds 1.41, LFE ignored (5.1 / 7.1 layouts). */
	for (size_t c = 0; c < AUTOLEVEL_MAX_CH; c++)
		s->weight[c] = 1.0f;
	if (channels >= 6) {
		s->weight[3] = 0.0f;
		for (size_t c = 4; c < channels; c++)
			s->weight[c] = 1.41f;
	}

	s->block_len = rate / 10;
	s->lim_gain = 1.0f;
	s->last_block_lufs = s->shortterm_lufs = -120.0f;
	s->gated = true;
	autolevel_set_params(s, p);
}

static inline double autolevel_biquad_run(const struct autolevel_biquad *b, double *z, double x)
{
	double y = b->b0 * x + z[0];
	z[0] = b->b1 * x - b->a1 * y + z[1];
	z[1] = b->b2 * x - b->a2 * y;
	return y;
}

static inline void autolevel_end_block(struct autolevel_state *s)
{
	double e = s->block_sum / (double)s->block_len;
	s->block_sum = 0.0;
	s->block_pos = 0;
	s->last_block_lufs = (float)autolevel_energy_to_lufs(e);

	s->gated = s->last_block_lufs < s->p.gate_lufs;
	if (s->gated)
		return; /* hold the gain during silence */

	s->window[s->win_pos] = e;
	s->win_pos = (s->win_pos + 1) % AUTOLEVEL_WINDOW_BLOCKS;
	if (s->win_count < AUTOLEVEL_WINDOW_BLOCKS)
		s->win_count++;

	double sum = 0.0;
	for (size_t i = 0; i < s->win_count; i++)
		sum += s->window[i];
	s->shortterm_lufs = (float)autolevel_energy_to_lufs(sum / (double)s->win_count);

	float want = s->p.target_lufs - s->shortterm_lufs;
	if (want > s->p.max_gain_db)
		want = s->p.max_gain_db;
	if (want < -s->p.max_cut_db)
		want = -s->p.max_cut_db;
	s->wanted_db = want;
}

/* In-place processing of planar float audio. data[c] may be NULL (skipped). */
static inline void autolevel_process(struct autolevel_state *s, float **data, size_t frames)
{
	const size_t ch = s->channels;

	for (size_t i = 0; i < frames; i++) {
		/* measure the input (pre-gain) loudness */
		double sq = 0.0;
		for (size_t c = 0; c < ch; c++) {
			if (!data[c])
				continue;
			double y = autolevel_biquad_run(&s->shelf, &s->z[c][0], data[c][i]);
			y = autolevel_biquad_run(&s->hp, &s->z[c][2], y);
			sq += s->weight[c] * y * y;
		}
		s->block_sum += sq;
		if (++s->block_pos >= s->block_len)
			autolevel_end_block(s);

		/* follow the wanted gain */
		const float coef = s->wanted_db < s->gain_db ? s->attack_coef : s->release_coef;
		s->gain_db = s->wanted_db + (s->gain_db - s->wanted_db) * coef;
		float g = powf(10.0f, s->gain_db / 20.0f);

		if (s->p.limiter) {
			float peak = 0.0f;
			for (size_t c = 0; c < ch; c++) {
				if (data[c]) {
					float a = fabsf(data[c][i] * g);
					if (a > peak)
						peak = a;
				}
			}
			s->lim_gain = 1.0f + (s->lim_gain - 1.0f) * s->lim_release_coef;
			if (peak * s->lim_gain > s->ceiling)
				s->lim_gain = s->ceiling / peak;
			g *= s->lim_gain;
		}

		for (size_t c = 0; c < ch; c++) {
			if (data[c])
				data[c][i] *= g;
		}
	}
}
