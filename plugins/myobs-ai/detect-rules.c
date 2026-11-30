/* AI Detect (myobs): zones, trigger rules and outputs (JSON file, proc handler "get_detections", signals). */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <math.h>
#include <string.h>
#include <time.h>

#include "detect-filter.h"

/* ------------------------------------------------------------------------- */
/* zones and rules */

const char *dt_rule_event_name(enum dt_event e)
{
	switch (e) {
	case DT_EV_ENTER:
		return "enter";
	case DT_EV_LEAVE:
		return "leave";
	case DT_EV_COUNT_GE:
		return "count_at_least";
	case DT_EV_COUNT_LT:
	default:
		return "count_below";
	}
}

static void track_center(const struct sort_track *t, float *x, float *y)
{
	*x = t->kf[0].x;
	*y = t->kf[1].x;
}

static bool in_area(const struct detect_filter *f, int area, const struct sort_track *t)
{
	if (area == 0)
		return true;
	const struct dt_zone *z = &f->zones[area - 1];
	if (!z->enabled)
		return false;
	float x, y;
	track_center(t, &x, &y);
	return x >= z->x && x <= z->x + z->w && y >= z->y && y <= z->y + z->h;
}

struct action_task {
	enum dt_action action;
	char *target;
};

struct vis_ctx {
	const char *name;
	int mode; /* 0 show, 1 hide, 2 toggle */
	int done;
};

static bool set_vis_in_scene(void *param, obs_source_t *scene_src)
{
	struct vis_ctx *c = param;
	obs_scene_t *scene = obs_scene_from_source(scene_src);
	obs_sceneitem_t *it = scene ? obs_scene_find_source_recursive(scene, c->name) : NULL;
	if (it) {
		bool v = c->mode == 0 ? true : (c->mode == 1 ? false : !obs_sceneitem_visible(it));
		obs_sceneitem_set_visible(it, v);
		c->done++;
	}
	return true;
}

static void run_action(void *param)
{
	struct action_task *t = param;
	switch (t->action) {
	case DT_ACT_SCENE: {
		obs_source_t *s = t->target ? obs_get_source_by_name(t->target) : NULL;
		if (s && obs_source_is_scene(s))
			obs_frontend_set_current_scene(s);
		else
			blog(LOG_WARNING, "[myobs-ai] detect trigger: scene '%s' not found", t->target ? t->target : "");
		obs_source_release(s);
		break;
	}
	case DT_ACT_SHOW:
	case DT_ACT_HIDE:
	case DT_ACT_TOGGLE: {
		struct vis_ctx c = {t->target ? t->target : "", t->action == DT_ACT_SHOW ? 0 : (t->action == DT_ACT_HIDE ? 1 : 2),
				    0};
		obs_enum_scenes(set_vis_in_scene, &c);
		if (!c.done)
			blog(LOG_WARNING, "[myobs-ai] detect trigger: source '%s' is in no scene", c.name);
		break;
	}
	case DT_ACT_REC_START:
		if (!obs_frontend_recording_active())
			obs_frontend_recording_start();
		break;
	case DT_ACT_REC_STOP:
		if (obs_frontend_recording_active())
			obs_frontend_recording_stop();
		break;
	case DT_ACT_REPLAY_SAVE:
		if (obs_frontend_replay_buffer_active())
			obs_frontend_replay_buffer_save();
		else
			blog(LOG_WARNING, "[myobs-ai] detect trigger: replay buffer is not running, no clip saved");
		break;
	case DT_ACT_SIGNAL:
	default:
		break;
	}
	bfree(t->target);
	bfree(t);
}

static void fire(struct detect_filter *f, int ri, struct dt_rule *r, int cls, int count, uint64_t now)
{
	r->last_fire_ns = now;
	r->fired++;
	f->triggers_fired++;
	const char *cname = cls >= 0 ? dt_class_name(f, cls) : "any";
	const char *ev = dt_rule_event_name(r->event);
	pthread_mutex_lock(&f->mutex);
	snprintf(f->last_trigger, sizeof(f->last_trigger), "rule %d: %s %s %s (%d)", ri + 1, cname, ev,
		 r->zone ? f->zones[r->zone - 1].name : "frame", count);
	pthread_mutex_unlock(&f->mutex);
	blog(LOG_INFO, "[myobs-ai] '%s': trigger %s", obs_source_get_name(f->context), f->last_trigger);

	calldata_t cd;
	calldata_init(&cd);
	calldata_set_ptr(&cd, "source", f->context);
	calldata_set_int(&cd, "rule", ri + 1);
	calldata_set_int(&cd, "zone", r->zone);
	calldata_set_string(&cd, "zone_name", r->zone ? f->zones[r->zone - 1].name : "frame");
	calldata_set_string(&cd, "class", cname);
	calldata_set_string(&cd, "event", ev);
	calldata_set_int(&cd, "count", count);
	signal_handler_signal(obs_source_get_signal_handler(f->context), "detect_trigger", &cd);
	calldata_free(&cd);

	if (r->action != DT_ACT_SIGNAL) {
		struct action_task *t = bzalloc(sizeof(*t));
		t->action = r->action;
		t->target = r->target[0] ? bstrdup(r->target) : NULL;
		obs_queue_task(OBS_TASK_UI, run_action, t, false);
	}
}

void dt_rules_tick(struct detect_filter *f, bool fresh)
{
	UNUSED_PARAMETER(fresh);
	/* who is inside each area now */
	int now_id[DT_NUM_ZONES + 1][SORT_MAX_TRACKS], now_cls[DT_NUM_ZONES + 1][SORT_MAX_TRACKS];
	int now_n[DT_NUM_ZONES + 1] = {0};
	for (int i = 0; i < f->tracker.n; i++) {
		const struct sort_track *t = &f->tracker.tracks[i];
		if (!dt_track_visible(f, t))
			continue;
		for (int a = 0; a <= DT_NUM_ZONES; a++) {
			if (in_area(f, a, t)) {
				now_id[a][now_n[a]] = t->id;
				now_cls[a][now_n[a]] = t->cls;
				now_n[a]++;
			}
		}
	}
	for (int z = 0; z < DT_NUM_ZONES; z++)
		f->zones[z].count = now_n[z + 1];

	const uint64_t now = os_gettime_ns();
	for (int ri = 0; ri < DT_NUM_RULES; ri++) {
		struct dt_rule *r = &f->rules[ri];
		if (!r->enabled)
			continue;
		const int a = r->zone < 0 || r->zone > DT_NUM_ZONES ? 0 : r->zone;
		if (a > 0 && !f->zones[a - 1].enabled)
			continue;
		const bool cool = r->last_fire_ns && (double)(now - r->last_fire_ns) / 1e9 < (double)r->cooldown;
		int count = 0;
		for (int k = 0; k < now_n[a]; k++)
			if (r->cls < 0 || now_cls[a][k] == r->cls)
				count++;
		switch (r->event) {
		case DT_EV_ENTER:
		case DT_EV_LEAVE: {
			const bool enter = r->event == DT_EV_ENTER;
			const int *cur = enter ? now_id[a] : f->zin_id[a], *cur_cls = enter ? now_cls[a] : f->zin_cls[a];
			const int cur_n = enter ? now_n[a] : f->zin_n[a];
			const int *ref = enter ? f->zin_id[a] : now_id[a];
			const int ref_n = enter ? f->zin_n[a] : now_n[a];
			for (int k = 0; k < cur_n; k++) {
				if (r->cls >= 0 && cur_cls[k] != r->cls)
					continue;
				bool found = false;
				for (int j = 0; j < ref_n && !found; j++)
					found = ref[j] == cur[k];
				if (!found) {
					if (!cool)
						fire(f, ri, r, cur_cls[k], count, now);
					break;
				}
			}
			break;
		}
		case DT_EV_COUNT_GE:
		case DT_EV_COUNT_LT: {
			bool cond = r->event == DT_EV_COUNT_GE ? count >= r->n : count < r->n;
			if (cond && !r->prev_cond && !cool)
				fire(f, ri, r, r->cls, count, now);
			/* while cooling down the edge is not consumed, so it fires when the cooldown ends */
			if (!cool || !cond)
				r->prev_cond = cond;
			break;
		}
		}
	}

	memcpy(f->zin_id, now_id, sizeof(now_id));
	memcpy(f->zin_cls, now_cls, sizeof(now_cls));
	memcpy(f->zin_n, now_n, sizeof(now_n));
}

/* ------------------------------------------------------------------------- */
/* JSON output */

static void json_str(struct dstr *d, const char *s)
{
	dstr_cat_ch(d, '"');
	for (; s && *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') {
			dstr_cat_ch(d, '\\');
			dstr_cat_ch(d, (char)c);
		} else if (c < 0x20) {
			dstr_catf(d, "\\u%04x", c);
		} else {
			dstr_cat_ch(d, (char)c);
		}
	}
	dstr_cat_ch(d, '"');
}

static void build_json(struct detect_filter *f, struct dstr *d)
{
	obs_source_t *parent = obs_filter_get_parent(f->context);
	const float W = (float)f->src_w, H = (float)f->src_h;
	dstr_copy(d, "{\"source\":");
	json_str(d, parent ? obs_source_get_name(parent) : "");
	dstr_cat(d, ",\"filter\":");
	json_str(d, obs_source_get_name(f->context));
	struct timespec ts;
	timespec_get(&ts, TIME_UTC);
	dstr_catf(d, ",\"timestamp_ms\":%lld,\"frame\":{\"width\":%u,\"height\":%u}",
		  (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000, f->src_w, f->src_h);

	int total = 0;
	int counts[DT_MAX_CLASSES / 4] = {0}, order[64], no = 0;
	for (int i = 0; i < f->tracker.n; i++) {
		const struct sort_track *t = &f->tracker.tracks[i];
		if (!dt_track_visible(f, t))
			continue;
		total++;
		if (t->cls >= 0 && t->cls < DT_MAX_CLASSES / 4) {
			if (!counts[t->cls] && no < 64)
				order[no++] = t->cls;
			counts[t->cls]++;
		}
	}
	dstr_catf(d, ",\"count\":%d,\"counts\":{", total);
	for (int i = 0; i < no; i++) {
		if (i)
			dstr_cat_ch(d, ',');
		json_str(d, dt_class_name(f, order[i]));
		dstr_catf(d, ":%d", counts[order[i]]);
	}
	dstr_cat(d, "},\"zones\":[");
	bool first = true;
	for (int z = 0; z < DT_NUM_ZONES; z++) {
		const struct dt_zone *zn = &f->zones[z];
		if (!zn->enabled)
			continue;
		if (!first)
			dstr_cat_ch(d, ',');
		first = false;
		dstr_catf(d, "{\"index\":%d,\"name\":", z + 1);
		json_str(d, zn->name);
		dstr_catf(d, ",\"count\":%d,\"x\":%.4f,\"y\":%.4f,\"width\":%.4f,\"height\":%.4f}", zn->count, zn->x, zn->y,
			  zn->w, zn->h);
	}
	dstr_cat(d, "],\"objects\":[");
	first = true;
	for (int i = 0; i < f->tracker.n; i++) {
		const struct sort_track *t = &f->tracker.tracks[i];
		if (!dt_track_visible(f, t))
			continue;
		float x0, y0, x1, y1;
		sort_track_box(t, &x0, &y0, &x1, &y1);
		x0 = fmaxf(0.0f, x0);
		y0 = fmaxf(0.0f, y0);
		x1 = fminf(1.0f, x1);
		y1 = fminf(1.0f, y1);
		if (!first)
			dstr_cat_ch(d, ',');
		first = false;
		dstr_catf(d, "{\"id\":%d,\"class\":", t->id);
		json_str(d, dt_class_name(f, t->cls));
		dstr_catf(d,
			  ",\"class_id\":%d,\"confidence\":%.3f,\"x\":%.4f,\"y\":%.4f,\"width\":%.4f,\"height\":%.4f,"
			  "\"cx\":%.4f,\"cy\":%.4f,\"px\":{\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d},\"age_s\":%.2f,"
			  "\"lost_s\":%.2f,\"zones\":[",
			  t->cls, t->score, x0, y0, x1 - x0, y1 - y0, (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, (int)lroundf(x0 * W),
			  (int)lroundf(y0 * H), (int)lroundf((x1 - x0) * W), (int)lroundf((y1 - y0) * H), t->age, t->lost);
		bool zf = true;
		for (int z = 0; z < DT_NUM_ZONES; z++)
			if (in_area(f, z + 1, t)) {
				dstr_catf(d, zf ? "%d" : ",%d", z + 1);
				zf = false;
			}
		dstr_cat_ch(d, ']');
		if (t->has_kps) {
			dstr_cat(d, ",\"landmarks\":[");
			for (int k = 0; k < 10; k++)
				dstr_catf(d, k ? ",%.4f" : "%.4f", t->kps[k]);
			dstr_cat_ch(d, ']');
		}
		dstr_cat_ch(d, '}');
	}
	dstr_cat(d, "]}");
}

void dt_output_tick(struct detect_filter *f, bool fresh)
{
	if (!fresh)
		return;
	struct dstr d = {0};
	build_json(f, &d);

	pthread_mutex_lock(&f->json_mutex);
	dstr_copy_dstr(&f->json, &d);
	pthread_mutex_unlock(&f->json_mutex);

	int count = 0;
	for (int i = 0; i < f->tracker.n; i++)
		count += dt_track_visible(f, &f->tracker.tracks[i]) ? 1 : 0;
	if (f->emit_signal) {
		calldata_t cd;
		calldata_init(&cd);
		calldata_set_ptr(&cd, "source", f->context);
		calldata_set_string(&cd, "json", d.array);
		calldata_set_int(&cd, "count", count);
		signal_handler_signal(obs_source_get_signal_handler(f->context), "detections", &cd);
		calldata_free(&cd);
	}

	const uint64_t now = os_gettime_ns();
	if (f->json_on && f->json_path && *f->json_path &&
	    (double)(now - f->json_last_ns) / 1e9 >= (double)f->json_interval) {
		f->json_last_ns = now;
		if (!os_quick_write_utf8_file_safe(f->json_path, d.array, d.len, false, "tmp", NULL)) {
			static uint64_t last_warn;
			if (now - last_warn > 10000000000ULL) {
				blog(LOG_WARNING, "[myobs-ai] '%s': could not write %s", obs_source_get_name(f->context),
				     f->json_path);
				last_warn = now;
			}
		}
	}
	dstr_free(&d);
}

static void proc_get_detections(void *data, calldata_t *cd)
{
	struct detect_filter *f = data;
	pthread_mutex_lock(&f->json_mutex);
	calldata_set_string(cd, "json", f->json.array ? f->json.array : "{}");
	pthread_mutex_unlock(&f->json_mutex);
}

void dt_output_register(struct detect_filter *f)
{
	signal_handler_t *sh = obs_source_get_signal_handler(f->context);
	signal_handler_add(sh, "void detections(ptr source, string json, int count)");
	signal_handler_add(sh, "void detect_trigger(ptr source, int rule, int zone, string zone_name, string class, "
			       "string event, int count)");
	proc_handler_t *ph = obs_source_get_proc_handler(f->context);
	proc_handler_add(ph, "void get_detections(out string json)", proc_get_detections, f);
}
