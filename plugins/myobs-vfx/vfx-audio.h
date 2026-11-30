/*
 * myobs VFX audio react: lets any effect follow the loudness or the beat of an audio
 * source (mic, Desktop Audio, Application Audio Capture, a media source...).
 *
 * The audio thread measures block RMS of the full signal and of the bass band (kick drum)
 * and detects beats (energy jumps above its recent average). video_tick reads the result
 * as a smoothed 0..1 value plus "a beat happened since the last tick".
 */
#pragma once

#include "vfx-common.h"
#include <util/threading.h>

enum vfx_audio_band { VFX_AUDIO_FULL, VFX_AUDIO_BASS, VFX_AUDIO_TREBLE };
enum vfx_audio_response { VFX_AUDIO_LEVEL, VFX_AUDIO_BEAT };

struct vfx_audio {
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

void vfx_audio_init(struct vfx_audio *a);
void vfx_audio_free(struct vfx_audio *a);
void vfx_audio_update(struct vfx_audio *a, obs_data_t *s);
void vfx_audio_defaults(obs_data_t *s);

/* Advances the follower. *value gets 0..1 (level, or a decaying kick on each beat in beat
 * mode); returns true if a beat happened since the last call. Safe when disabled (0, false). */
bool vfx_audio_tick(struct vfx_audio *a, float seconds, float *value);

/* Adds a checkable "React to audio" group (setting ar_enabled). extra may add effect-specific
 * options into the same group (NULL for none). */
void vfx_audio_add_properties(obs_properties_t *props, void (*extra)(obs_properties_t *group));
