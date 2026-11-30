/* myobs-3d import: node TRS animation sampling and the async load job */
#include "import-internal.h"

#include <util/threading.h>
#include <util/platform.h>
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* animation                                                           */

static size_t find_key(const float *times, size_t n, float t)
{
	/* last key with time <= t (binary search) */
	size_t lo = 0, hi = n;
	while (hi - lo > 1) {
		size_t mid = (lo + hi) / 2;
		if (times[mid] <= t)
			lo = mid;
		else
			hi = mid;
	}
	return lo;
}

static void sample_channel(const struct imp_anim_channel *c, float t, float *out)
{
	int nc = c->components;
	size_t n = c->num_keys;
	bool cubic = c->interp == IMP_INTERP_CUBIC;
	size_t stride = cubic ? 3 * nc : nc;
	size_t voff = cubic ? nc : 0; /* value inside (in, value, out) */

	if (n == 1 || t <= c->times[0]) {
		memcpy(out, c->values + voff, sizeof(float) * nc);
		return;
	}
	if (t >= c->times[n - 1]) {
		memcpy(out, c->values + (n - 1) * stride + voff, sizeof(float) * nc);
		return;
	}
	size_t k = find_key(c->times, n, t);
	float t0 = c->times[k], t1 = c->times[k + 1];
	float dt = t1 - t0;
	float u = dt > 0 ? (t - t0) / dt : 0;
	const float *a = c->values + k * stride, *b = c->values + (k + 1) * stride;

	if (c->interp == IMP_INTERP_STEP) {
		memcpy(out, a, sizeof(float) * nc);
		return;
	}
	if (cubic) {
		/* glTF cubic spline: p(u) = h00 v0 + h10 dt out0 + h01 v1 + h11 dt in1 */
		float u2 = u * u, u3 = u2 * u;
		float h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
		for (int i = 0; i < nc; i++) {
			float v0 = a[nc + i], out0 = a[2 * nc + i], v1 = b[nc + i], in1 = b[i];
			out[i] = h00 * v0 + h10 * dt * out0 + h01 * v1 + h11 * dt * in1;
		}
		if (c->path == IMP_ANIM_R)
			imp_quat_normalize(out);
		return;
	}
	if (c->path == IMP_ANIM_R) {
		imp_quat_slerp(out, a, b, u);
		return;
	}
	for (int i = 0; i < nc; i++)
		out[i] = a[i] + (b[i] - a[i]) * u;
}

void imp_anim_sample(const struct imp_animation *anim, float t, bool loop, struct imp_node *nodes, size_t num_nodes)
{
	if (!anim || !anim->num_channels)
		return;
	if (loop && anim->duration > 0) {
		t = fmodf(t, anim->duration);
		if (t < 0)
			t += anim->duration;
	}
	for (size_t i = 0; i < anim->num_channels; i++) {
		const struct imp_anim_channel *c = &anim->channels[i];
		if (c->node < 0 || (size_t)c->node >= num_nodes || !c->num_keys)
			continue;
		struct imp_node *n = &nodes[c->node];
		float v[4];
		sample_channel(c, t, v);
		switch (c->path) {
		case IMP_ANIM_T:
			memcpy(n->t, v, sizeof(float) * 3);
			break;
		case IMP_ANIM_R:
			memcpy(n->r, v, sizeof(float) * 4);
			break;
		case IMP_ANIM_S:
			memcpy(n->s, v, sizeof(float) * 3);
			break;
		default:
			break;
		}
	}
}

/* ------------------------------------------------------------------ */
/* async job                                                           */

struct imp_job {
	pthread_t thread;
	bool thread_ok;
	char *path;
	struct imp_options opt;
	volatile long cancel;
	volatile long state;
	volatile float progress;
	const char *volatile stage;
	struct imp_scene *scene;
	char *error;
};

static void *job_thread(void *param)
{
	struct imp_job *job = param;
	os_set_thread_name("myobs-3d: model import");
	struct imp_progress prog = {&job->cancel, &job->progress, &job->stage};
	char *err = NULL;
	struct imp_scene *s = imp_load_file_ex(job->path, &job->opt, &err, &prog);
	job->scene = s;
	job->error = err;
	long st = s ? IMP_JOB_DONE : (job->cancel ? IMP_JOB_CANCELLED : IMP_JOB_FAILED);
	os_atomic_set_long(&job->state, st);
	return NULL;
}

imp_job_t *imp_job_start(const char *path, const struct imp_options *opt)
{
	struct imp_job *job = bzalloc(sizeof(*job));
	job->path = bstrdup(path ? path : "");
	if (opt)
		job->opt = *opt;
	else
		imp_options_default(&job->opt);
	job->stage = "queued";
	job->state = IMP_JOB_RUNNING;
	if (pthread_create(&job->thread, NULL, job_thread, job) == 0) {
		job->thread_ok = true;
	} else {
		job->error = bstrdup("could not start the import thread");
		job->state = IMP_JOB_FAILED;
	}
	return job;
}

enum imp_job_state imp_job_state(imp_job_t *job)
{
	return job ? (enum imp_job_state)os_atomic_load_long(&job->state) : IMP_JOB_FAILED;
}

float imp_job_progress(imp_job_t *job, const char **stage)
{
	if (!job)
		return 0;
	if (stage)
		*stage = job->stage;
	return job->progress;
}

struct imp_scene *imp_job_take_scene(imp_job_t *job)
{
	if (!job || imp_job_state(job) == IMP_JOB_RUNNING)
		return NULL;
	struct imp_scene *s = job->scene;
	job->scene = NULL;
	return s;
}

const char *imp_job_error(imp_job_t *job)
{
	if (!job || imp_job_state(job) == IMP_JOB_RUNNING)
		return NULL;
	return job->error;
}

void imp_job_destroy(imp_job_t *job)
{
	if (!job)
		return;
	os_atomic_set_long(&job->cancel, 1);
	if (job->thread_ok)
		pthread_join(job->thread, NULL);
	imp_scene_free(job->scene);
	bfree(job->error);
	bfree(job->path);
	bfree(job);
}
