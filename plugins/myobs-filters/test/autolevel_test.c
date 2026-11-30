/* Unit test for autolevel-dsp.h. Build + run with test\autolevel_test.bat */
#include <stdio.h>
#include <stdlib.h>
#include "../autolevel-dsp.h"

#define RATE 48000
#define CHUNK 480 /* OBS-like 10 ms chunks */

static int failures;

static void check(bool ok, const char *what, double got, double want)
{
	printf("%s %-58s got %8.2f want %8.2f\n", ok ? "PASS" : "FAIL", what, got, want);
	if (!ok)
		failures++;
}

static struct autolevel_params defaults(void)
{
	struct autolevel_params p = {-16.0f, 20.0f, 20.0f, -50.0f, 300.0f, 1500.0f, true, -1.0f};
	return p;
}

/* Pseudo speech: 1 kHz + 300 Hz tones gated by a 3 Hz syllable envelope. */
static float speech(size_t n, float amp)
{
	double t = (double)n / RATE;
	double env = 0.6 + 0.4 * sin(2.0 * 3.14159265 * 3.0 * t);
	return (float)(amp * env * (0.7 * sin(2.0 * 3.14159265 * 1000.0 * t) + 0.3 * sin(2.0 * 3.14159265 * 300.0 * t)));
}

/* Measures K-weighted loudness of a buffer with a fresh state (gate off, no gain). */
static double measure_lufs(float *const *ch, size_t channels, size_t frames)
{
	struct autolevel_params p = defaults();
	p.gate_lufs = -200.0f;
	p.max_gain_db = 0.0f;
	p.max_cut_db = 0.0f;
	p.limiter = false;
	struct autolevel_state s;
	autolevel_init(&s, RATE, channels, &p);
	double sum = 0.0;
	size_t blocks = 0;
	float *tmp[AUTOLEVEL_MAX_CH] = {0};
	for (size_t c = 0; c < channels; c++) {
		tmp[c] = malloc(frames * sizeof(float));
		memcpy(tmp[c], ch[c], frames * sizeof(float));
	}
	for (size_t i = 0; i + CHUNK <= frames; i += CHUNK) {
		float *d[AUTOLEVEL_MAX_CH] = {0};
		for (size_t c = 0; c < channels; c++)
			d[c] = tmp[c] + i;
		size_t before = s.win_count + s.win_pos;
		autolevel_process(&s, d, CHUNK);
		if (s.win_count + s.win_pos != before && i > RATE) { /* skip 1 s settle */
			sum += pow(10.0, (s.last_block_lufs + 0.691) / 10.0);
			blocks++;
		}
	}
	for (size_t c = 0; c < channels; c++)
		free(tmp[c]);
	return autolevel_energy_to_lufs(sum / (double)blocks);
}

int main(void)
{
	/* 1. K-weighting reference: 997 Hz sine, 0 dBFS peak, one channel = -3.01 LUFS (BS.1770). */
	{
		size_t n = RATE * 3;
		float *x = malloc(n * sizeof(float));
		for (size_t i = 0; i < n; i++)
			x[i] = (float)sin(2.0 * 3.14159265358979 * 997.0 * i / RATE);
		float *ch[1] = {x};
		double l = measure_lufs(ch, 1, n);
		check(fabs(l - -3.01) < 0.1, "997 Hz 0 dBFS mono sine loudness", l, -3.01);
		free(x);
	}

	/* 2. Quiet mic (~ -34 LUFS) is brought up to the target. */
	struct autolevel_params p = defaults();
	{
		struct autolevel_state s;
		autolevel_init(&s, RATE, 2, &p);
		size_t n = RATE * 12;
		float *l = malloc(n * sizeof(float)), *r = malloc(n * sizeof(float));
		for (size_t i = 0; i < n; i++)
			l[i] = r[i] = speech(i, 0.04f);
		float *in[2] = {l, r};
		double in_lufs = measure_lufs(in, 2, n);
		for (size_t i = 0; i < n; i += CHUNK) {
			float *d[2] = {l + i, r + i};
			autolevel_process(&s, d, CHUNK);
		}
		/* loudness of the last 4 s of output */
		size_t off = n - RATE * 4;
		float *out[2] = {l + off, r + off};
		double out_lufs = measure_lufs(out, 2, RATE * 4);
		printf("     input %.2f LUFS, applied gain %.2f dB\n", in_lufs, s.gain_db);
		check(fabs(out_lufs - p.target_lufs) < 1.0, "quiet input reaches target", out_lufs, p.target_lufs);

		/* 3. silence afterwards: gain is held, not pushed to max */
		float held = s.gain_db;
		memset(l, 0, n * sizeof(float));
		memset(r, 0, n * sizeof(float));
		for (size_t i = 0; i < n; i += CHUNK) {
			float *d[2] = {l + i, r + i};
			autolevel_process(&s, d, CHUNK);
		}
		check(fabs(s.gain_db - held) < 0.1, "gain held during 12 s of silence", s.gain_db, held);

		/* 4. room noise below the gate (-60 LUFS) is not boosted either */
		srand(1);
		for (size_t i = 0; i < n; i++)
			l[i] = r[i] = ((float)rand() / RAND_MAX - 0.5f) * 0.0015f;
		for (size_t i = 0; i < n; i += CHUNK) {
			float *d[2] = {l + i, r + i};
			autolevel_process(&s, d, CHUNK);
		}
		check(fabs(s.gain_db - held) < 0.1 && s.gated, "gain held with noise under the gate", s.gain_db, held);
		free(l);
		free(r);
	}

	/* 5. Loud input (~ -6 LUFS) is turned down; limiter keeps peaks under the ceiling. */
	{
		struct autolevel_state s;
		autolevel_init(&s, RATE, 2, &p);
		size_t n = RATE * 12;
		float *l = malloc(n * sizeof(float)), *r = malloc(n * sizeof(float));
		for (size_t i = 0; i < n; i++)
			l[i] = r[i] = speech(i, 0.9f);
		for (size_t i = 0; i < n; i += CHUNK) {
			float *d[2] = {l + i, r + i};
			autolevel_process(&s, d, CHUNK);
		}
		size_t off = n - RATE * 4;
		float *out[2] = {l + off, r + off};
		double out_lufs = measure_lufs(out, 2, RATE * 4);
		check(fabs(out_lufs - p.target_lufs) < 1.0, "loud input turned down to target", out_lufs, p.target_lufs);
		free(l);
		free(r);
	}

	/* 6. Sudden shout after quiet speech: the limiter catches it instantly. */
	{
		struct autolevel_state s;
		autolevel_init(&s, RATE, 2, &p);
		size_t n = RATE * 10;
		float *l = malloc(n * sizeof(float)), *r = malloc(n * sizeof(float));
		for (size_t i = 0; i < n; i++)
			l[i] = r[i] = speech(i, i < RATE * 8 ? 0.02f : 1.0f);
		for (size_t i = 0; i < n; i += CHUNK) {
			float *d[2] = {l + i, r + i};
			autolevel_process(&s, d, CHUNK);
		}
		float peak = 0.0f;
		for (size_t i = 0; i < n; i++)
			peak = fmaxf(peak, fabsf(l[i]));
		double peak_db = 20.0 * log10(peak);
		check(peak_db <= p.ceiling_db + 0.01, "shout with +20 dB gain stays under ceiling (dBFS)", peak_db,
		      p.ceiling_db);
		free(l);
		free(r);
	}

	/* 7. Max gain clamp: very quiet input (-60 LUFS but above a -70 gate) gets at most +20 dB. */
	{
		struct autolevel_params q = defaults();
		q.gate_lufs = -70.0f;
		struct autolevel_state s;
		autolevel_init(&s, RATE, 2, &q);
		size_t n = RATE * 10;
		float *l = malloc(n * sizeof(float)), *r = malloc(n * sizeof(float));
		for (size_t i = 0; i < n; i++)
			l[i] = r[i] = speech(i, 0.001f);
		for (size_t i = 0; i < n; i += CHUNK) {
			float *d[2] = {l + i, r + i};
			autolevel_process(&s, d, CHUNK);
		}
		check(fabs(s.gain_db - q.max_gain_db) < 0.2, "very quiet input clamped to max gain", s.gain_db,
		      q.max_gain_db);
		free(l);
		free(r);
	}

	printf(failures ? "\n%d FAILED\n" : "\nALL PASSED\n", failures);
	return failures ? 1 : 0;
}
