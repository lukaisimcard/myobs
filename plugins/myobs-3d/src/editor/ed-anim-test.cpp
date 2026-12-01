/* MYOBS_3D_ANIM_TEST=<dir>: keyframe animation test. Opens the Studio, builds a small scene (ground, a cube, a
 * light, an active camera) and checks the animation system end to end:
 *   - interpolation modes: curve values half way between two keys, smooth (bezier) curves never overshoot
 *   - m3d_anim_set_time poses the nodes, values hold before the first / after the last key
 *   - rotation curves past 360 degrees, keying the current rotation unwraps next to the curve
 *   - playback: repeat, ping-pong, play once, speed
 *   - save / load round trip through scene-io (fresh scene) and through the Studio document
 *   - undo / redo change the keys but keep the playhead
 *   - auto key: Editor::commit records transform edits as keys
 * Writes dir/anim-results.txt (PASS / FAIL per check, summary on the last line), dir/anim.png (3D output half
 * way through the animation) and dir/anim-studio.png (the Studio window with the timeline). */
#include "ed-editor.hpp"

#include <QApplication>
#include <QImage>
#include <QPixmap>
#include <QPointer>
#include <QTimer>
#include <obs-module.h>
#include <util/platform.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

struct AnimResults {
	std::vector<std::string> lines;
	int pass = 0, fail = 0;
	void check(bool ok, const char *name, const char *fmt = "", ...)
	{
		char detail[512];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(detail, sizeof(detail), fmt, ap);
		va_end(ap);
		std::string l = std::string(ok ? "PASS " : "FAIL ") + name + (detail[0] ? std::string(": ") + detail : "");
		lines.push_back(l);
		(ok ? pass : fail)++;
		blog(ok ? LOG_INFO : LOG_WARNING, "[myobs-3d] anim test: %s", l.c_str());
	}
	bool approx(float a, float b, float eps = 0.02f) const { return std::fabs(a - b) <= eps; }
};

static void animSaveImage(obs_source_t *src, const std::string &path)
{
	uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	if (!w || !h)
		return;
	QImage img((int)w, (int)h, QImage::Format_ARGB32);
	bool ok = false;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	gs_stagesurf_t *st = gs_stagesurface_create(w, h, GS_BGRA);
	if (gs_texrender_begin(tr, w, h)) {
		struct vec4 bg;
		vec4_zero(&bg);
		gs_clear(GS_CLEAR_COLOR, &bg, 1.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		obs_source_video_render(src);
		gs_texrender_end(tr);
		gs_stage_texture(st, gs_texrender_get_texture(tr));
		uint8_t *data;
		uint32_t ls;
		if (gs_stagesurface_map(st, &data, &ls)) {
			for (uint32_t y = 0; y < h; y++)
				memcpy(img.scanLine((int)y), data + (size_t)y * ls, (size_t)w * 4);
			gs_stagesurface_unmap(st);
			ok = true;
		}
	}
	gs_stagesurface_destroy(st);
	gs_texrender_destroy(tr);
	obs_leave_graphics();
	if (ok) {
		img.convertToFormat(QImage::Format_RGB32).save(QString::fromStdString(path));
		blog(LOG_INFO, "[myobs-3d] anim test: saved %s (%ux%u)", path.c_str(), w, h);
	}
}

static int keyCount(m3d_scene *s, m3d_id node, const char *path)
{
	Lock l(s);
	struct m3d_track *t = m3d_anim_find_track(s, node, path);
	return t ? (int)t->keys.num : 0;
}

static float evalAt(m3d_scene *s, m3d_id node, const char *path, float t)
{
	Lock l(s);
	struct m3d_track *tr = m3d_anim_find_track(s, node, path);
	return tr ? m3d_track_eval(tr, t) : NAN;
}

static int trackCount(m3d_scene *s, m3d_id node)
{
	Lock l(s);
	int n = 0;
	for (size_t i = 0; i < s->anim.tracks.num; i++)
		n += s->anim.tracks.array[i].node == node;
	return n;
}

/* stopped clock, 30 fps, 0..2 s, no tracks on the node */
static void resetAnim(m3d_scene *s, m3d_id node)
{
	Lock l(s);
	struct m3d_anim *a = &s->anim;
	m3d_anim_drop_node(s, node);
	if (struct m3d_node *n = m3d_scene_get_node(s, node)) { /* earlier checks leave it posed */
		quat_identity(&n->local.rot);
		m3d_scene_changed(s, M3D_CHANGE_NODE, node);
	}
	a->playing = false;
	a->autoplay = false;
	a->fps = 30;
	a->start = 0;
	a->end = 2;
	a->speed = 1;
	a->loop = M3D_LOOP_REPEAT;
	a->dir = 1;
	m3d_anim_set_time(s, 0);
}

static void checkInterp(AnimResults &R, m3d_scene *s, m3d_id cube)
{
	struct Exp {
		int interp;
		float mid; /* value at u = 0.5 between 0 and 10 */
	};
	static const Exp exp[] = {
		{M3D_INTERP_CONSTANT, 0.0f},  {M3D_INTERP_LINEAR, 5.0f},    {M3D_INTERP_BEZIER, 5.0f},
		{M3D_INTERP_EASE_IN, 1.25f},  {M3D_INTERP_EASE_OUT, 8.75f}, {M3D_INTERP_EASE_IN_OUT, 5.0f},
		{M3D_INTERP_BACK, 10.877f},   {M3D_INTERP_BOUNCE, 7.656f},  {M3D_INTERP_ELASTIC, 10.156f},
	};
	for (const Exp &e : exp) {
		resetAnim(s, cube);
		float mid, q1, endv;
		bool keyed;
		{
			Lock l(s);
			keyed = m3d_anim_set_key(s, cube, "pos.x", 0.0f, 0.0f, e.interp) &&
				m3d_anim_set_key(s, cube, "pos.x", 1.0f, 10.0f, e.interp);
			struct m3d_track *t = m3d_anim_find_track(s, cube, "pos.x");
			mid = t ? m3d_track_eval(t, 0.5f) : NAN;
			q1 = t ? m3d_track_eval(t, 0.25f) : NAN;
			endv = t ? m3d_track_eval(t, 1.0f) : NAN;
		}
		char name[64];
		snprintf(name, sizeof(name), "interp %s midpoint", m3d_interp_name(e.interp));
		R.check(keyed && R.approx(mid, e.mid) && R.approx(endv, 10.0f), name,
			"f15=%.3f (expect %.3f) f7.5=%.3f f30=%.3f", mid, e.mid, q1, endv);
	}

	/* name round trip */
	bool names = true;
	for (int i = 0; i < M3D_INTERP_COUNT; i++)
		names &= m3d_interp_from_name(m3d_interp_name(i)) == i;
	R.check(names && m3d_interp_from_name("nope") == -1, "interp names round trip");

	/* bezier with 3 keys: no overshoot */
	resetAnim(s, cube);
	float mn = 1e9f, mx = -1e9f;
	{
		Lock l(s);
		m3d_anim_set_key(s, cube, "pos.x", 0.0f, 0.0f, M3D_INTERP_BEZIER);
		m3d_anim_set_key(s, cube, "pos.x", 1.0f, 10.0f, M3D_INTERP_BEZIER);
		m3d_anim_set_key(s, cube, "pos.x", 2.0f, 5.0f, M3D_INTERP_BEZIER);
		struct m3d_track *t = m3d_anim_find_track(s, cube, "pos.x");
		for (int i = 0; t && i <= 200; i++) {
			float v = m3d_track_eval(t, i * 0.01f);
			mn = std::min(mn, v);
			mx = std::max(mx, v);
		}
	}
	R.check(mn >= -1e-3f && mx <= 10.0f + 1e-3f, "bezier no overshoot", "range %.4f..%.4f (keys 0, 10, 5)", mn, mx);

	/* replacing a key on the same frame (and a time a hair off the frame) keeps one key */
	{
		Lock l(s);
		m3d_anim_set_key(s, cube, "pos.x", 1.0f + 0.2f / 30.0f, 7.0f, -1);
	}
	R.check(keyCount(s, cube, "pos.x") == 3 && R.approx(evalAt(s, cube, "pos.x", 1.0f), 7.0f), "same frame replaces key",
		"keys %d value %.3f", keyCount(s, cube, "pos.x"), evalAt(s, cube, "pos.x", 1.0f));

	/* set_time poses the node; hold outside the key range */
	resetAnim(s, cube);
	float px, py, pxEnd, pxStart;
	{
		Lock l(s);
		m3d_anim_set_key(s, cube, "pos.x", 0.0f, 0.0f, M3D_INTERP_LINEAR);
		m3d_anim_set_key(s, cube, "pos.x", 1.0f, 10.0f, M3D_INTERP_LINEAR);
		m3d_anim_set_key(s, cube, "pos.y", 0.0f, 1.0f, M3D_INTERP_LINEAR);
		m3d_anim_set_key(s, cube, "pos.y", 1.0f, 3.0f, M3D_INTERP_LINEAR);
		m3d_anim_set_time(s, 0.5f);
		struct m3d_node *n = m3d_scene_get_node(s, cube);
		px = n ? n->local.pos.x : NAN;
		py = n ? n->local.pos.y : NAN;
		m3d_anim_set_time(s, 1.8f);
		pxEnd = n ? n->local.pos.x : NAN;
		m3d_anim_set_key(s, cube, "pos.x", 0.5f, 2.0f, M3D_INTERP_LINEAR);
		m3d_anim_remove_key(s, cube, "pos.x", 0.0f);
		m3d_anim_set_time(s, 0.0f);
		pxStart = n ? n->local.pos.x : NAN;
	}
	/* visible keys step by default, unknown properties are refused */
	bool visConst, refused;
	{
		Lock l(s);
		m3d_anim_set_key(s, cube, "visible", 0.0f, 1.0f, -1);
		struct m3d_track *t = m3d_anim_find_track(s, cube, "visible");
		visConst = t && t->keys.num == 1 && t->keys.array[0].interp == M3D_INTERP_CONSTANT;
		m3d_anim_remove_track(s, cube, "visible");
		refused = !m3d_anim_set_key(s, cube, "fov", 0.0f, 1.0f, -1) && !m3d_anim_find_track(s, cube, "fov");
	}
	R.check(visConst, "visible keys default to constant");
	R.check(refused, "unknown property refused", "fov on a mesh");
	R.check(R.approx(px, 5.0f) && R.approx(py, 2.0f), "set_time poses node", "frame 15 pos %.3f %.3f (expect 5 2)", px, py);
	R.check(R.approx(pxEnd, 10.0f) && R.approx(pxStart, 2.0f), "hold outside keys",
		"after last %.3f (10) before first %.3f (2)", pxEnd, pxStart);
}

static void checkRotation(AnimResults &R, m3d_scene *s, m3d_id cube)
{
	resetAnim(s, cube);
	float mid, keyed576, keyed586, after;
	double dot576;
	{
		Lock l(s);
		m3d_anim_set_key(s, cube, "rot.y", 0.0f, 0.0f, M3D_INTERP_LINEAR);
		m3d_anim_set_key(s, cube, "rot.y", 1.0f, 720.0f, M3D_INTERP_LINEAR);
		struct m3d_track *t = m3d_anim_find_track(s, cube, "rot.y");
		mid = t ? m3d_track_eval(t, 0.5f) : NAN;
		m3d_anim_set_time(s, 0.8f);
		struct m3d_node *n = m3d_scene_get_node(s, cube);
		struct vec3 e;
		vec3_set(&e, 0, 576, 0);
		struct quat q;
		m3d_quat_from_euler(&q, &e);
		dot576 = n ? std::fabs(quat_dot(&q, &n->local.rot)) : 0;
		/* key the unchanged rotation: the curve's own value (576), not the decoded -144 */
		m3d_anim_key_current(s, cube, "rot.y", 0.8f);
		t = m3d_anim_find_track(s, cube, "rot.y");
		keyed576 = t ? m3d_track_eval(t, 0.8f) : NAN;
		/* rotate the node 10 degrees further (decodes as -134): the key unwraps to 586 */
		vec3_set(&e, 0, 586, 0);
		m3d_quat_from_euler(&q, &e);
		if (n)
			n->local.rot = q;
		m3d_anim_key_transform(s, cube, 0.8f, M3D_KEY_ROT);
		t = m3d_anim_find_track(s, cube, "rot.y");
		keyed586 = t ? m3d_track_eval(t, 0.8f) : NAN;
		after = t ? m3d_track_eval(t, 1.0f) : NAN;
	}
	R.check(R.approx(mid, 360.0f), "rot curve past 360", "frame 15 rot.y %.2f (expect 360)", mid);
	R.check(dot576 > 0.9999, "rot apply 576", "|dot| %.6f", dot576);
	R.check(R.approx(keyed576, 576.0f) && R.approx(keyed586, 586.0f) && R.approx(after, 720.0f), "rot key unwrap",
		"unchanged %.2f (576) rotated %.2f (586) end %.2f (720)", keyed576, keyed586, after);
	R.check(keyCount(s, cube, "rot.x") == 1 && keyCount(s, cube, "rot.z") == 1 && keyCount(s, cube, "rot.y") == 3,
		"rot key all axes", "rot.x %d rot.y %d rot.z %d keys", keyCount(s, cube, "rot.x"), keyCount(s, cube, "rot.y"),
		keyCount(s, cube, "rot.z"));
}

static void checkPlayback(AnimResults &R, m3d_scene *s, m3d_id cube)
{
	resetAnim(s, cube);
	struct Out {
		float t, v;
		int dir;
		bool playing;
	};
	auto run = [&](int loop, float speed, float from, int dir, float dt) {
		Lock l(s);
		struct m3d_anim *a = &s->anim;
		a->end = 1;
		a->loop = loop;
		a->speed = speed;
		a->dir = dir;
		a->time = from;
		a->playing = true;
		m3d_anim_tick(s, dt);
		struct m3d_node *n = m3d_scene_get_node(s, cube);
		Out o = {a->time, n ? n->local.pos.x : NAN, a->dir, a->playing};
		a->playing = false; /* the source must not move the clock between the checks */
		return o;
	};
	{
		Lock l(s);
		m3d_anim_set_key(s, cube, "pos.x", 0.0f, 0.0f, M3D_INTERP_LINEAR);
		m3d_anim_set_key(s, cube, "pos.x", 1.0f, 10.0f, M3D_INTERP_LINEAR);
	}
	Out o = run(M3D_LOOP_REPEAT, 1, 0.8f, 1, 0.3f);
	R.check(R.approx(o.t, 0.1f, 1e-3f) && R.approx(o.v, 1.0f) && o.playing, "tick repeat wraps",
		"t %.3f pos.x %.3f playing %d (expect 0.1 1 1)", o.t, o.v, o.playing);
	o = run(M3D_LOOP_PINGPONG, 1, 0.8f, 1, 0.3f);
	R.check(R.approx(o.t, 0.9f, 1e-3f) && R.approx(o.v, 9.0f) && o.dir == -1, "tick pingpong bounces at end",
		"t %.3f pos.x %.3f dir %d (expect 0.9 9 -1)", o.t, o.v, o.dir);
	o = run(M3D_LOOP_PINGPONG, 1, 0.9f, -1, 1.0f);
	R.check(R.approx(o.t, 0.1f, 1e-3f) && o.dir == 1, "tick pingpong bounces at start", "t %.3f dir %d (expect 0.1 1)",
		o.t, o.dir);
	o = run(M3D_LOOP_ONCE, 1, 0.8f, 1, 0.3f);
	R.check(R.approx(o.t, 1.0f, 1e-3f) && R.approx(o.v, 10.0f) && !o.playing, "tick once stops at end",
		"t %.3f pos.x %.3f playing %d (expect 1 10 0)", o.t, o.v, o.playing);
	o = run(M3D_LOOP_REPEAT, 2, 0.0f, 1, 0.25f);
	R.check(R.approx(o.t, 0.5f, 1e-3f) && R.approx(o.v, 5.0f), "tick speed 2x", "t %.3f pos.x %.3f (expect 0.5 5)", o.t,
		o.v);
	{
		Lock l(s);
		s->anim.end = 2;
		s->anim.loop = M3D_LOOP_REPEAT;
		s->anim.speed = 1;
		bool moved = m3d_anim_tick(s, 0.1f);
		R.check(!moved, "tick paused does nothing");
	}
}

static void checkSaveLoad(AnimResults &R, Editor *ed, m3d_id cube)
{
	m3d_scene *s = ed->doc.scene();
	resetAnim(s, cube);
	char *json = nullptr;
	{
		Lock l(s);
		struct m3d_anim *a = &s->anim;
		a->fps = 24;
		a->start = 0.5f;
		a->end = 3.25f;
		a->speed = 1.5f;
		a->loop = M3D_LOOP_PINGPONG;
		a->autoplay = false;
		m3d_anim_set_key(s, cube, "pos.x", 0.5f, 1.0f, M3D_INTERP_BACK);
		m3d_anim_set_key(s, cube, "pos.x", 2.0f, 4.0f, M3D_INTERP_CONSTANT);
		m3d_anim_set_key(s, cube, "rot.y", 1.0f, 765.0f, M3D_INTERP_ELASTIC);
		m3d_anim_set_key(s, cube, "material.metallic", 1.5f, 0.75f, M3D_INTERP_EASE_OUT);
		m3d_anim_set_key(s, 0, "ambient_intensity", 1.0f, 0.3f, M3D_INTERP_LINEAR);
		m3d_anim_set_time(s, 1.25f);
		json = m3d_scene_to_json(s);
	}
	auto same = [&](m3d_scene *a, m3d_scene *b, std::string &why) {
		Lock la(a), lb(b);
		const struct m3d_anim &x = a->anim, &y = b->anim;
		char buf[256];
		if (x.fps != y.fps || x.start != y.start || x.end != y.end || x.speed != y.speed || x.loop != y.loop ||
		    x.autoplay != y.autoplay) {
			snprintf(buf, sizeof(buf), "settings fps %g/%g range %g..%g/%g..%g speed %g/%g loop %d/%d autoplay %d/%d",
				 x.fps, y.fps, x.start, x.end, y.start, y.end, x.speed, y.speed, x.loop, y.loop, x.autoplay,
				 y.autoplay);
			why = buf;
			return false;
		}
		if (x.tracks.num != y.tracks.num) {
			snprintf(buf, sizeof(buf), "tracks %zu/%zu", x.tracks.num, y.tracks.num);
			why = buf;
			return false;
		}
		for (size_t i = 0; i < x.tracks.num; i++) {
			const struct m3d_track &t = x.tracks.array[i];
			struct m3d_track *u = m3d_anim_find_track(b, t.node, t.path);
			if (!u || u->keys.num != t.keys.num) {
				why = std::string("track ") + t.path;
				return false;
			}
			for (size_t k = 0; k < t.keys.num; k++) {
				const struct m3d_key &p = t.keys.array[k], &q = u->keys.array[k];
				if (std::fabs(p.t - q.t) > 1e-5f || std::fabs(p.v - q.v) > 1e-4f || p.interp != q.interp) {
					snprintf(buf, sizeof(buf), "%s key %zu: %g=%g/%g=%g interp %d/%d", t.path, k, p.t, p.v, q.t,
						 q.v, p.interp, q.interp);
					why = buf;
					return false;
				}
			}
		}
		snprintf(buf, sizeof(buf), "%zu tracks, fps %g, range %g..%g, loop %d, time %g/%g", x.tracks.num, y.fps,
			 y.start, y.end, y.loop, x.time, y.time);
		why = buf;
		return true;
	};
	m3d_scene *fresh = m3d_scene_create();
	bool loaded = fresh && json && m3d_scene_from_json(fresh, json);
	std::string why;
	bool ok = loaded && same(s, fresh, why);
	float timeFresh = 0;
	if (fresh) {
		Lock l(fresh);
		timeFresh = fresh->anim.time;
	}
	R.check(ok && R.approx(timeFresh, 1.25f, 1e-3f), "scene-io round trip", "%s", loaded ? why.c_str() : "load failed");
	if (fresh)
		m3d_scene_release(fresh);
	bfree(json);

	/* the Studio document: serialize, wipe, load */
	std::string doc = ed->doc.serialize();
	{
		Lock l(s);
		m3d_anim_clear_tracks(&s->anim);
	}
	ed->doc.load(doc);
	ed->refreshCache(true);
	int n = trackCount(s, cube);
	float v = evalAt(s, cube, "pos.x", 0.5f);
	R.check(n == 3 && R.approx(v, 1.0f), "doc serialize/load keeps tracks", "cube tracks %d (expect 3) pos.x@0.5 %.3f", n,
		v);
	{
		Lock l(s);
		s->anim.fps = 30;
		s->anim.start = 0;
		s->anim.end = 2;
		s->anim.loop = M3D_LOOP_REPEAT;
		s->anim.speed = 1;
		m3d_anim_remove_track(s, 0, "ambient_intensity");
		m3d_anim_remove_track(s, cube, "material.metallic");
	}
}

static void checkUndo(AnimResults &R, Editor *ed, m3d_id cube)
{
	m3d_scene *s = ed->doc.scene();
	resetAnim(s, cube);
	{
		Lock l(s);
		m3d_anim_set_key(s, cube, "pos.x", 0.0f, 0.0f, M3D_INTERP_LINEAR);
		m3d_anim_set_key(s, cube, "pos.x", 1.0f, 10.0f, M3D_INTERP_LINEAR);
	}
	ed->commitAnim("anim test keys");
	ed->setSelection({cube}, cube);
	ed->setAnimTime(0.5f);
	ed->insertKeys(M3D_KEY_LOC);
	int afterInsert = keyCount(s, cube, "pos.x");
	ed->setAnimTime(1.5f);
	ed->doUndo();
	int afterUndo = keyCount(s, cube, "pos.x");
	float tUndo = ed->animTime();
	ed->setAnimTime(0.25f);
	ed->doRedo();
	int afterRedo = keyCount(s, cube, "pos.x");
	float tRedo = ed->animTime();
	float px = NAN;
	{
		Lock l(s);
		struct m3d_node *n = m3d_scene_get_node(s, cube);
		px = n ? n->local.pos.x : NAN;
	}
	R.check(afterInsert == 3, "insertKeys at playhead", "pos.x keys %d (expect 3)", afterInsert);
	R.check(afterUndo == 2 && R.approx(tUndo, 1.5f, 1e-3f), "undo keeps playhead",
		"keys %d (expect 2) time %.3f (expect 1.5)", afterUndo, tUndo);
	R.check(afterRedo == 3 && R.approx(tRedo, 0.25f, 1e-3f) && R.approx(px, 2.5f), "redo keeps playhead",
		"keys %d (expect 3) time %.3f (expect 0.25) pos.x %.3f (expect 2.5)", afterRedo, tRedo, px);

	ed->setAnimTime(0.5f);
	ed->deleteKeysAtCurrent();
	R.check(keyCount(s, cube, "pos.x") == 2 && keyCount(s, cube, "pos.y") == 0, "deleteKeysAtCurrent",
		"pos.x %d pos.y %d keys (expect 2 0: pos.y only had the frame 15 key)", keyCount(s, cube, "pos.x"),
		keyCount(s, cube, "pos.y"));
	ed->setAnimTime(1.0f);
	ed->jumpToKey(-1);
	float prev = ed->animTime();
	ed->jumpToKey(1);
	float next = ed->animTime();
	ed->stepFrames(3);
	float stepped = ed->animTime();
	R.check(R.approx(prev, 0.0f, 1e-3f) && R.approx(next, 1.0f, 1e-3f) && R.approx(stepped, 1.1f, 1e-3f),
		"jump to key / step frames", "prev %.3f (0) next %.3f (1) +3 frames %.3f (1.1)", prev, next, stepped);
}

static void checkAutoKey(AnimResults &R, Editor *ed, m3d_id cube)
{
	m3d_scene *s = ed->doc.scene();
	resetAnim(s, cube);
	/* earlier checks leave the cube rotated (the save / load pose is 765 = 45 deg): start from identity */
	ed->autoKey = false;
	{
		Xf r;
		ed->doc.local(cube, r);
		r.rot = Quat();
		ed->doc.setLocal(cube, r);
	}
	ed->commitAnim("anim test reset");
	ed->setSelection({cube}, cube);
	ed->autoKey = true;
	ed->setAnimTime(0.0f);
	Xf x;
	ed->doc.local(cube, x);
	float y0 = x.pos.y;
	x.pos.x = 3;
	ed->doc.setLocal(cube, x);
	ed->commit("anim test move 1");
	int locKeys = keyCount(s, cube, "pos.x"), rotTracks = keyCount(s, cube, "rot.y"),
	    sclTracks = keyCount(s, cube, "scale.x");
	R.check(locKeys == 1 && R.approx(evalAt(s, cube, "pos.x", 0), 3.0f) && rotTracks == 0 && sclTracks == 0,
		"auto key first move", "pos.x keys %d value %.3f, rot.y keys %d, scale.x keys %d", locKeys,
		evalAt(s, cube, "pos.x", 0), rotTracks, sclTracks);

	ed->setAnimTime(1.0f);
	ed->doc.local(cube, x);
	x.pos.x = 6;
	ed->doc.setLocal(cube, x);
	ed->commit("anim test move 2");
	R.check(keyCount(s, cube, "pos.x") == 2 && R.approx(evalAt(s, cube, "pos.x", 1.0f), 6.0f), "auto key second move",
		"pos.x keys %d value@1 %.3f", keyCount(s, cube, "pos.x"), evalAt(s, cube, "pos.x", 1.0f));

	/* a commit without a transform change records nothing */
	int before = trackCount(s, cube);
	ed->commit("anim test noop");
	R.check(trackCount(s, cube) == before && keyCount(s, cube, "pos.x") == 2, "auto key ignores unchanged",
		"tracks %d -> %d", before, trackCount(s, cube));

	/* rotate at frame 30: rotation keys appear */
	ed->doc.local(cube, x);
	{
		struct vec3 e;
		vec3_set(&e, 0, 45, 0);
		struct quat q;
		m3d_quat_from_euler(&q, &e);
		x.rot = toQ(q);
	}
	ed->doc.setLocal(cube, x);
	ed->commit("anim test rotate");
	R.check(keyCount(s, cube, "rot.y") == 1 && R.approx(evalAt(s, cube, "rot.y", 1.0f), 45.0f, 0.05f), "auto key rotate",
		"rot.y keys %d value %.3f", keyCount(s, cube, "rot.y"), evalAt(s, cube, "rot.y", 1.0f));

	/* scrub back to the middle: the curve poses the cube (bezier two keys: half way) */
	ed->setAnimTime(0.5f);
	ed->doc.local(cube, x);
	R.check(R.approx(x.pos.x, 4.5f) && R.approx(x.pos.y, y0), "auto key curve plays back", "frame 15 pos %.3f %.3f (4.5 %.3f)",
		x.pos.x, x.pos.y, y0);

	/* auto key off: an edit does not key */
	ed->autoKey = false;
	ed->doc.local(cube, x);
	x.pos.z = 2;
	ed->doc.setLocal(cube, x);
	ed->commit("anim test no autokey");
	R.check(keyCount(s, cube, "pos.z") == 2, "auto key off records nothing", "pos.z keys %d (expect 2 from the moves)",
		keyCount(s, cube, "pos.z"));
}

static void runAnimTest(const std::string &dir)
{
	os_mkdirs(dir.c_str());
	StudioWindow *w = OpenStudio(nullptr);
	if (!w) {
		blog(LOG_WARNING, "[myobs-3d] anim test: could not open the Studio");
		return;
	}
	w->resize(1500, 900);
	QPointer<StudioWindow> pw(w);
	Editor *ed = w->editor();
	Viewport *vp = w->viewport();

	ed->cursor = V3(0, 0, 0);
	m3d_id ground = ed->addPrimitive(M3D_PRIM_PLANE);
	Xf x;
	ed->doc.local(ground, x);
	x.scl = V3(14, 1, 14);
	ed->doc.setLocal(ground, x);
	ed->cursor = V3(0, 0.5f, 0);
	m3d_id cube = ed->addPrimitive(M3D_PRIM_CUBE);
	ed->cursor = V3();
	ed->addLight(M3D_LIGHT_DIRECTIONAL);
	vec3_set(&vp->nav.target, 2.5f, 1.0f, 0);
	vp->nav.distance = 13;
	vp->nav.yaw = 20;
	vp->nav.pitch = 22;
	m3d_id cam = ed->addCamera();
	ed->setActiveCamera(cam);
	ed->commit("anim test scene");

	auto R = std::make_shared<AnimResults>();
	auto steps = std::make_shared<std::vector<std::function<void()>>>();
	m3d_scene *s = ed->doc.scene();
	steps->push_back([=]() {
		checkInterp(*R, s, cube);
		checkRotation(*R, s, cube);
		checkPlayback(*R, s, cube);
	});
	steps->push_back([=]() { checkSaveLoad(*R, ed, cube); });
	steps->push_back([=]() { checkUndo(*R, ed, cube); });
	steps->push_back([=]() { checkAutoKey(*R, ed, cube); });
	/* the screenshot pose: spin + travel, scrubbed half way */
	steps->push_back([=]() {
		{
			Lock l(s);
			m3d_anim_set_key(s, cube, "rot.y", 0.0f, 0.0f, M3D_INTERP_LINEAR);
			m3d_anim_set_key(s, cube, "rot.y", 1.0f, 405.0f, M3D_INTERP_LINEAR);
			m3d_anim_set_key(s, cube, "pos.y", 0.0f, 0.5f, M3D_INTERP_BEZIER);
			m3d_anim_set_key(s, cube, "pos.y", 0.5f, 2.0f, M3D_INTERP_BOUNCE);
			m3d_anim_set_key(s, cube, "pos.y", 1.0f, 0.5f, M3D_INTERP_BEZIER);
		}
		ed->commitAnim("anim test pose");
		ed->setSelection({cube}, cube);
		ed->setAnimTime(0.5f);
	});
	steps->push_back([=]() {
		animSaveImage(ed->doc.source(), dir + "/anim.png");
		w->grab().save(QString::fromStdString(dir + "/anim-studio.png"));
		R->check(QImage(QString::fromStdString(dir + "/anim.png")).width() > 0, "screenshot saved", "%s/anim.png",
			 dir.c_str());
		/* playback through the 3D Scene source clock */
		ed->setAnimTime(0.0f);
		ed->setPlaying(true);
	});
	steps->push_back([=]() {
		float t = ed->animTime();
		bool playing = ed->animPlaying();
		animSaveImage(ed->doc.source(), dir + "/anim-playing.png");
		ed->setPlaying(false);
		float stopped = ed->animTime();
		R->check(playing && t > 0.05f, "source clock plays", "time %.3f after ~0.8 s, playing %d", t, playing);
		R->check(!ed->animPlaying(), "pause stops the clock", "paused at %.3f", stopped);
	});
	steps->push_back([=]() {
		float t = ed->animTime();
		R->check(!ed->animPlaying() && t >= 0 && t <= 2.0f, "clock stays paused", "time %.3f", t);
	});
	auto idx = std::make_shared<size_t>(0);
	auto *timer = new QTimer(qApp);
	QObject::connect(timer, &QTimer::timeout, timer, [=]() {
		if (!pw) {
			blog(LOG_WARNING, "[myobs-3d] anim test: Studio closed early");
			timer->stop();
			timer->deleteLater();
			return;
		}
		if (*idx < steps->size()) {
			(*steps)[(*idx)++]();
			return;
		}
		std::string path = dir + "/anim-results.txt";
		if (FILE *f = os_fopen(path.c_str(), "wb")) {
			for (auto &l : R->lines)
				fprintf(f, "%s\n", l.c_str());
			fprintf(f, "SUMMARY %d passed, %d failed\n", R->pass, R->fail);
			fclose(f);
		}
		blog(LOG_INFO, "[myobs-3d] anim test: done, %d passed, %d failed (%s)", R->pass, R->fail, path.c_str());
		timer->stop();
		timer->deleteLater();
	});
	timer->start(800);
}

void AnimTestHook()
{
	const char *dir = getenv("MYOBS_3D_ANIM_TEST");
	if (dir && *dir) {
		std::string d = dir;
		QTimer::singleShot(2500, [d]() { runAnimTest(d); });
	}
}

} // namespace ed
