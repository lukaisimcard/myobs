#pragma once

/* SORT-style multi-object tracker written for myobs: constant-velocity Kalman filter per box coordinate
 * (center x/y, width, height, each with its own velocity), Hungarian assignment on 1 - IoU with class gating,
 * track confirmation after N hits and deletion after a lost time. Coordinates are normalized (0..1). */

#include <stdbool.h>
#include <stdint.h>

#define SORT_MAX_TRACKS 64
#define SORT_TRAIL 64

struct sort_kf {
	float x, v;          /* state */
	float p00, p01, p11; /* covariance */
};

struct sort_track {
	int id;
	int cls;
	float score;
	struct sort_kf kf[4]; /* cx, cy, w, h */
	int hits;
	float age;  /* seconds since creation */
	float lost; /* seconds since the last matched detection */
	bool confirmed;
	bool matched; /* matched in the latest update */
	int det;      /* index of the matched detection in the latest update, -1 if none */
	/* user data kept by the filter */
	int seg;
	float crop[4];
	float kps[10];
	bool has_kps;
	uint32_t zones_in; /* bit per zone */
	uint32_t zones_seen;
	float trail_x[SORT_TRAIL], trail_y[SORT_TRAIL];
	int trail_n, trail_head;
	float trail_t;
};

struct sort_box {
	float x0, y0, x1, y1, score;
	int cls;
};

struct sort_tracker {
	struct sort_track tracks[SORT_MAX_TRACKS];
	int n;
	int next_id;
	float iou_min;
	int min_hits;
	float max_lost;
	bool class_gate;
};

void sort_init(struct sort_tracker *t);
void sort_reset(struct sort_tracker *t);
/* advance all tracks by dt seconds (prediction only) */
void sort_predict(struct sort_tracker *t, float dt);
/* associate detections with the (already predicted) tracks and update them; creates and deletes tracks */
void sort_update(struct sort_tracker *t, const struct sort_box *dets, int n);
void sort_track_box(const struct sort_track *tr, float *x0, float *y0, float *x1, float *y1);

/* Hungarian (Kuhn-Munkres with potentials), rows x cols cost matrix (row major), rows <= cols not required.
 * assign[r] = column or -1. O(n^3). */
void sort_hungarian(const double *cost, int rows, int cols, int *assign);
