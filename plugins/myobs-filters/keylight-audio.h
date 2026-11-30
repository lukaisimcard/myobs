/*
 * myobs Key Light audio react (copy of myobs-vfx vfx-audio): lets any effect follow the loudness or the beat of an audio
 * source (mic, Desktop Audio, Application Audio Capture, a media source...).
 *
 * The audio thread measures block RMS of the full signal and of the bass band (kick drum)
 * and detects beats (energy jumps above its recent average). video_tick reads the result
 * as a smoothed 0..1 value plus "a beat happened since the last tick".
 */
#pragma once

#include "myobs-common.h"
#include <math.h>
#include <graphics/math-defs.h>
#include <stdlib.h>
#include <string.h>
#include <util/threading.h>

static inline float kl_clamp01(float t)
{
	return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
}

enum kl_audio_band { KL_AUDIO_FULL, KL_AUDIO_BASS, KL_AUDIO_TREBLE };
enum kl_audio_response { KL_AUDIO_LEVEL, KL_AUDIO_BEAT };

struct kl_audio {
	pthread_mutex_t mutex;     /* audio thread state and settings */
	pthread_mutex_t src_mutex; /* src/name, touched by UI and video threads */
	obs_weak_source_t *src;
	char *name;
	float retry;

	/* settings */
	bool enabled;
	int band, response;
	float gain_db, floor_db, smooth, beat_sens;

	/* audio thread state (under mutex) */
	float lp1, lp2, hp_prev_in, hp_prev_out;
	float rms[3];
	float avg[3];
	float since_beat;
	uint32_t beats;

	/* video thread state */
	uint32_t seen_beats;
	float value, kick;
	float log_t;
};

void kl_audio_init(struct kl_audio *a);
void kl_audio_free(struct kl_audio *a);
void kl_audio_update(struct kl_audio *a, obs_data_t *s);
void kl_audio_defaults(obs_data_t *s);

/* Advances the follower. *value gets 0..1 (level, or a decaying kick on each beat in beat
 * mode); returns true if a beat happened since the last call. Safe when disabled (0, false). */
bool kl_audio_tick(struct kl_audio *a, float seconds, float *value);

/* Adds a checkable "React to audio" group (setting ar_enabled). extra may add effect-specific
 * options into the same group (NULL for none). */
void kl_audio_add_properties(obs_properties_t *props, void (*extra)(obs_properties_t *group));
