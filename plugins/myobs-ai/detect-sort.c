/* SORT-style tracker (own implementation for myobs, see detect-sort.h). */

#include <math.h>
#include <string.h>
#include <float.h>
#include "detect-sort.h"

void sort_init(struct sort_tracker *t)
{
	memset(t, 0, sizeof(*t));
	t->next_id = 1;
	t->iou_min = 0.1f;
	t->min_hits = 2;
	t->max_lost = 1.0f;
	t->class_gate = true;
}

void sort_reset(struct sort_tracker *t)
{
	t->n = 0;
}

/* ------------------------------------------------------------------------- */
/* Kalman filter, one coordinate with constant velocity: state (x, v), white-noise acceleration q */

static void kf_init(struct sort_kf *k, float z, float r, float vvar)
{
	k->x = z;
	k->v = 0.0f;
	k->p00 = r;
	k->p01 = 0.0f;
	k->p11 = vvar;
}

static void kf_predict(struct sort_kf *k, float dt, float q)
{
	k->x += k->v * dt;
	/* P = F P F' + Q, F = [1 dt; 0 1], Q = q [dt^3/3 dt^2/2; dt^2/2 dt] */
	const float dt2 = dt * dt;
	k->p00 += dt * (2.0f * k->p01 + dt * k->p11) + q * dt2 * dt / 3.0f;
	k->p01 += dt * k->p11 + q * dt2 * 0.5f;
	k->p11 += q * dt;
}

static void kf_update(struct sort_kf *k, float z, float r)
{
	const float s = k->p00 + r;
	if (s <= 0.0f)
		return;
	const float k0 = k->p00 / s, k1 = k->p01 / s;
	const float y = z - k->x;
	k->x += k0 * y;
	k->v += k1 * y;
	const float p00 = k->p00, p01 = k->p01;
	k->p00 = (1.0f - k0) * p00;
	k->p01 = (1.0f - k0) * p01;
	k->p11 -= k1 * p01;
	if (k->p11 < 1e-9f)
		k->p11 = 1e-9f;
}

void sort_track_box(const struct sort_track *tr, float *x0, float *y0, float *x1, float *y1)
{
	float w = fmaxf(tr->kf[2].x, 1e-4f), h = fmaxf(tr->kf[3].x, 1e-4f);
	*x0 = tr->kf[0].x - w * 0.5f;
	*x1 = tr->kf[0].x + w * 0.5f;
	*y0 = tr->kf[1].x - h * 0.5f;
	*y1 = tr->kf[1].x + h * 0.5f;
}

/* noise scaled with the object size (normalized units) */
static float meas_var(float h)
{
	float s = 0.03f * h + 0.002f;
	return s * s;
}

void sort_predict(struct sort_tracker *t, float dt)
{
	if (dt <= 0.0f)
		return;
	if (dt > 0.5f)
		dt = 0.5f;
	for (int i = 0; i < t->n; i++) {
		struct sort_track *tr = &t->tracks[i];
		const float h = fmaxf(tr->kf[3].x, 0.01f);
		const float qp = (2.0f * h) * (2.0f * h), qs = (0.6f * h) * (0.6f * h);
		for (int c = 0; c < 4; c++) {
			/* coast slower and slower when the object is not seen */
			if (tr->lost > 0.3f)
				tr->kf[c].v *= expf(-dt * 3.0f);
			kf_predict(&tr->kf[c], dt, c < 2 ? qp : qs);
		}
		if (tr->kf[2].x < 1e-3f)
			tr->kf[2].x = 1e-3f;
		if (tr->kf[3].x < 1e-3f)
			tr->kf[3].x = 1e-3f;
		tr->age += dt;
		tr->lost += dt;
	}
}

static float iou_box(float ax0, float ay0, float ax1, float ay1, const struct sort_box *b)
{
	float ix = fminf(ax1, b->x1) - fmaxf(ax0, b->x0);
	float iy = fminf(ay1, b->y1) - fmaxf(ay0, b->y0);
	if (ix <= 0.0f || iy <= 0.0f)
		return 0.0f;
	float in = ix * iy;
	float u = (ax1 - ax0) * (ay1 - ay0) + (b->x1 - b->x0) * (b->y1 - b->y0) - in;
	return u > 0.0f ? in / u : 0.0f;
}

static void track_measure(struct sort_track *tr, const struct sort_box *d, bool init)
{
	const float z[4] = {(d->x0 + d->x1) * 0.5f, (d->y0 + d->y1) * 0.5f, d->x1 - d->x0, d->y1 - d->y0};
	const float r = meas_var(z[3]);
	for (int c = 0; c < 4; c++) {
		if (init)
			kf_init(&tr->kf[c], z[c], r, (0.8f * z[3]) * (0.8f * z[3]));
		else
			kf_update(&tr->kf[c], z[c], r);
	}
	tr->score = d->score;
}

void sort_update(struct sort_tracker *t, const struct sort_box *dets, int n)
{
	const int nt = t->n;
	int assign[SORT_MAX_TRACKS + 128];
	bool det_used[256] = {0};
	if (n > 256)
		n = 256;

	for (int i = 0; i < nt; i++) {
		t->tracks[i].matched = false;
		t->tracks[i].det = -1;
	}

	if (nt > 0 && n > 0) {
		static double cost[SORT_MAX_TRACKS * 256];
		for (int i = 0; i < nt; i++) {
			float x0, y0, x1, y1;
			sort_track_box(&t->tracks[i], &x0, &y0, &x1, &y1);
			for (int j = 0; j < n; j++) {
				double c = 1.0 - (double)iou_box(x0, y0, x1, y1, &dets[j]);
				if (t->class_gate && t->tracks[i].cls != dets[j].cls)
					c = 1e6;
				cost[i * n + j] = c;
			}
		}
		sort_hungarian(cost, nt, n, assign);
		for (int i = 0; i < nt; i++) {
			int j = assign[i];
			if (j < 0 || cost[i * n + j] > 1.0 - (double)t->iou_min)
				continue;
			struct sort_track *tr = &t->tracks[i];
			track_measure(tr, &dets[j], false);
			tr->hits++;
			tr->lost = 0.0f;
			tr->matched = true;
			tr->det = j;
			if (tr->hits >= t->min_hits)
				tr->confirmed = true;
			det_used[j] = true;
		}
	}

	/* drop tracks lost for too long (unconfirmed ones at once) */
	int k = 0;
	for (int i = 0; i < t->n; i++) {
		struct sort_track *tr = &t->tracks[i];
		bool keep = tr->matched || (tr->confirmed && tr->lost <= t->max_lost);
		if (keep) {
			if (k != i)
				t->tracks[k] = *tr;
			k++;
		}
	}
	t->n = k;

	/* new tracks for the unmatched detections */
	for (int j = 0; j < n; j++) {
		if (det_used[j])
			continue;
		if (t->n >= SORT_MAX_TRACKS)
			break;
		struct sort_track *tr = &t->tracks[t->n++];
		memset(tr, 0, sizeof(*tr));
		tr->id = t->next_id++;
		tr->cls = dets[j].cls;
		tr->hits = 1;
		tr->matched = true;
		tr->det = j;
		tr->confirmed = t->min_hits <= 1;
		tr->seg = -1;
		track_measure(tr, &dets[j], true);
	}
}

/* ------------------------------------------------------------------------- */
/* Hungarian algorithm (shortest augmenting path with row/column potentials), square n x n padded with zeros */

void sort_hungarian(const double *cost, int rows, int cols, int *assign)
{
	const int n = rows > cols ? rows : cols;
	enum { MAXN = SORT_MAX_TRACKS + 256 + 1 };
	static double u[MAXN], v[MAXN], minv[MAXN];
	static int p[MAXN], way[MAXN];
	static bool used[MAXN];
	if (n <= 0 || n >= MAXN) {
		for (int i = 0; i < rows; i++)
			assign[i] = -1;
		return;
	}
	for (int i = 0; i <= n; i++) {
		u[i] = v[i] = 0.0;
		p[i] = way[i] = 0;
	}
	for (int i = 1; i <= n; i++) {
		p[0] = i;
		int j0 = 0;
		for (int j = 0; j <= n; j++) {
			minv[j] = DBL_MAX;
			used[j] = false;
		}
		do {
			used[j0] = true;
			const int i0 = p[j0];
			double delta = DBL_MAX;
			int j1 = 0;
			for (int j = 1; j <= n; j++) {
				if (used[j])
					continue;
				double c = (i0 <= rows && j <= cols) ? cost[(i0 - 1) * cols + (j - 1)] : 0.0;
				double cur = c - u[i0] - v[j];
				if (cur < minv[j]) {
					minv[j] = cur;
					way[j] = j0;
				}
				if (minv[j] < delta) {
					delta = minv[j];
					j1 = j;
				}
			}
			for (int j = 0; j <= n; j++) {
				if (used[j]) {
					u[p[j]] += delta;
					v[j] -= delta;
				} else {
					minv[j] -= delta;
				}
			}
			j0 = j1;
		} while (p[j0] != 0);
		do {
			const int j1 = way[j0];
			p[j0] = p[j1];
			j0 = j1;
		} while (j0);
	}
	for (int i = 0; i < rows; i++)
		assign[i] = -1;
	for (int j = 1; j <= n; j++)
		if (p[j] >= 1 && p[j] <= rows && j <= cols)
			assign[p[j] - 1] = j - 1;
}
