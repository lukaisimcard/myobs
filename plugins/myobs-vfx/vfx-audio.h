/*
 * myobs VFX audio react: lets any effect follow the loudness or the beat of an audio
 * source (mic, Desktop Audio, Application Audio Capture, a media source...).
 *
 * Audio thread (O(samples), no allocations): the signal is band limited to the kick band
 * (biquad high-pass + low-pass, ~40-150 Hz) and followed by a fast-attack envelope. Kicks are
 * onsets: the envelope rises sharply over ~10 ms by more than an adaptive threshold (running
 * mean + k * stddev of the rise, measured outside of hits) with a refractory period. Each kick
 * gets a strength 0..1 normalised by the recent loudest hit (AGC, so quiet and loud tracks both
 * work) and the audio timestamp of its onset.
 *
 * Video thread: kicks wait in a small queue until the frame whose time reaches their audio
 * timestamp (plus the user sync offset), so a hit lands on the frame of the kick, not when the
 * audio block happened to arrive. The decay is anchored to the onset time too.
 */
#pragma once

#include "vfx-common.h"
#include <util/threading.h>

/* legacy settings (ar_band / ar_response), still read from old saves */
enum vfx_audio_band { VFX_AUDIO_FULL, VFX_AUDIO_BASS, VFX_AUDIO_TREBLE };
enum vfx_audio_response { VFX_AUDIO_LEVEL, VFX_AUDIO_BEAT };

/* "React to" (ar_react) */
enum vfx_audio_react { VFX_REACT_KICK, VFX_REACT_BASS, VFX_REACT_FULL, VFX_REACT_TREBLE };

#define VFX_AUDIO_MAX_EVENTS 32
#define VFX_AUDIO_HIST 64

struct vfx_audio_event {
	uint64_t ts;      /* audio timestamp of the onset (ns, os_gettime_ns domain) */
	double stream_s;  /* seconds since the first analysed sample (test log) */
	float strength;   /* 0..1 */
	bool refine;      /* final strength of the previous (provisional) event */
};

struct vfx_audio_biquad {
	float b0, b1, b2, a1, a2, z1, z2;
};

struct vfx_audio {
	pthread_mutex_t mutex;     /* audio thread state and settings */
	pthread_mutex_t src_mutex; /* src/name, touched by UI and video threads */
	obs_weak_source_t *src;
	obs_source_t *owner; /* filter using this (optional): analysis pauses while it is not shown */
	char *name;
	float retry;

	/* settings */
	bool enabled;
	int react;
	float gain_db, floor_db, smooth, beat_sens, threshold, attack, low_hz, high_hz, sync_ms;

	/* audio thread state (under mutex) */
	volatile bool idle; /* set by the video thread: nothing shows the effect, skip analysis */
	uint32_t coef_sr;
	float coef_low, coef_high;
	struct vfx_audio_biquad hp, lp, chp, clp;
	float env, lvl, agc, lvl_agc, cenv, cagc, clk_val;
	float hist[VFX_AUDIO_HIST], chist[VFX_AUDIO_HIST];
	uint32_t hist_pos, hop_n;
	uint64_t hops, clk_hop;
	bool provisional;
	float o_mean, o_var;
	uint64_t samples;      /* analysed samples since attach */
	uint64_t refract_until; /* sample index */
	uint64_t agc_hold_until;
	int64_t ts_adjust; /* source clock -> os clock (sources with their own clock) */
	bool measuring, tentative, confirmed;
	uint64_t onset_sample, measure_until;
	float onset_pre, onset_peak;
	float hp_prev_in, hp_prev_out; /* treble */
	float rms[3];
	float fader; /* mixer volume of the source (0 when muted), linear: scales every reaction */
	struct vfx_audio_event events[VFX_AUDIO_MAX_EVENTS];
	uint32_t ev_write;
	uint64_t blk_sample;  /* first sample index of the current block */
	uint64_t blk_ts;      /* its timestamp */
	int64_t arrive_ns;    /* last block: arrival time - block timestamp (diagnostics) */
	bool logged_first, log_on;
	uint32_t blk_frames;

	/* video thread state */
	uint32_t ev_read;
	float value, peak, level;
	uint64_t hit_ts; /* timestamp (incl. sync offset) of the current hit */
	float log_t;

	/* per tick results */
	int hits;            /* kicks that landed this frame */
	bool refined;        /* the latest kick's strength was updated this frame */
	float hit_raw;       /* strength of the latest kick before the mixer volume */
	float hit_strength;  /* strength of the latest kick (0..1), scaled by the mixer volume */
	float hit_age;       /* seconds since it (on the audio clock, >= 0) */
};

void vfx_audio_init(struct vfx_audio *a);
void vfx_audio_free(struct vfx_audio *a);
void vfx_audio_update(struct vfx_audio *a, obs_data_t *s);
void vfx_audio_defaults(obs_data_t *s);

/* Optional: the filter that uses this. While it is disabled or its source is not shown the
 * audio callback does no work (gaming rule). */
static inline void vfx_audio_set_owner(struct vfx_audio *a, obs_source_t *owner)
{
	a->owner = owner;
}

/* Advances the follower. *value gets 0..1 (kick: strength with an ease-out decay from the onset;
 * levels: smoothed level); returns true if a kick landed on this frame. Safe when disabled. */
bool vfx_audio_tick(struct vfx_audio *a, float seconds, float *value);

/* Adds a checkable "React to audio" group (setting ar_enabled). extra may add effect-specific
 * options into the same group (NULL for none). */
void vfx_audio_add_properties(obs_properties_t *props, void (*extra)(obs_properties_t *group));
