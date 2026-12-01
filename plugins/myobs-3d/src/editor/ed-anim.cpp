/* 3D Studio keyframe animation: Editor commands (scrub, play, insert / delete keys, auto key). The data
 * and the curves live in the scene (scene/anim.c); the 3D Scene source runs the clock while playing. */
#include "ed-editor.hpp"

#include <obs-module.h>
#include <algorithm>
#include <cmath>

namespace ed {

static const char *kLoc[3] = {"pos.x", "pos.y", "pos.z"};
static const char *kRot[3] = {"rot.x", "rot.y", "rot.z"};
static const char *kScl[3] = {"scale.x", "scale.y", "scale.z"};

float Editor::animTime() const
{
	m3d_scene *s = doc.scene();
	if (!s)
		return 0;
	Lock l(s);
	return s->anim.time;
}

float Editor::animFps() const
{
	m3d_scene *s = doc.scene();
	if (!s)
		return 30;
	Lock l(s);
	return s->anim.fps;
}

bool Editor::animPlaying() const
{
	m3d_scene *s = doc.scene();
	if (!s)
		return false;
	Lock l(s);
	return s->anim.playing;
}

void Editor::restoreClock(float t, bool playing)
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	Lock l(s);
	s->anim.playing = playing;
	m3d_anim_set_time(s, t);
}

void Editor::setAnimTime(float t)
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	{
		Lock l(s);
		m3d_anim_set_time(s, std::max(t, 0.0f));
	}
	refreshCache(false);
	snapshotPose(); /* after the cache follows the new pose */
}

void Editor::setPlaying(bool on)
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	{
		Lock l(s);
		struct m3d_anim *a = &s->anim;
		if (on && !a->playing && (a->time >= a->end - 1e-4f || a->time < a->start)) {
			a->dir = 1;
			m3d_anim_set_time(s, a->start); /* at (or past) the end: play from the start */
		}
		a->playing = on;
	}
	if (!on) {
		refreshCache(false);
		snapshotPose();
	}
	doc.store(); /* the output keeps playing / stays paused after a restart */
}

void Editor::togglePlay()
{
	setPlaying(!animPlaying());
}

void Editor::stepFrames(int n)
{
	float fps = animFps();
	float t = animTime();
	float f = std::round(t * fps) + (float)n;
	setAnimTime(std::max(f, 0.0f) / fps);
}

void Editor::jumpToEdge(bool end)
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	float t;
	{
		Lock l(s);
		t = end ? s->anim.end : s->anim.start;
	}
	setAnimTime(t);
}

std::vector<float> Editor::keyTimes(const std::vector<m3d_id> &nodes, bool all) const
{
	std::vector<float> out;
	m3d_scene *s = doc.scene();
	if (!s)
		return out;
	Lock l(s);
	float eps = 0.25f / std::max(s->anim.fps, 1.0f);
	for (size_t i = 0; i < s->anim.tracks.num; i++) {
		const struct m3d_track *t = &s->anim.tracks.array[i];
		if (!all && std::find(nodes.begin(), nodes.end(), t->node) == nodes.end())
			continue;
		for (size_t k = 0; k < t->keys.num; k++)
			out.push_back(t->keys.array[k].t);
	}
	std::sort(out.begin(), out.end());
	std::vector<float> uniq;
	for (float v : out)
		if (uniq.empty() || v - uniq.back() > eps)
			uniq.push_back(v);
	return uniq;
}

void Editor::jumpToKey(int dir)
{
	std::vector<m3d_id> sel(selection.begin(), selection.end());
	std::vector<float> times = keyTimes(sel, sel.empty());
	float t = animTime(), eps = 0.25f / std::max(animFps(), 1.0f);
	if (dir > 0) {
		for (float k : times)
			if (k > t + eps) {
				setAnimTime(k);
				return;
			}
	} else {
		for (auto it = times.rbegin(); it != times.rend(); ++it)
			if (*it < t - eps) {
				setAnimTime(*it);
				return;
			}
	}
}

void Editor::insertKeys(int what)
{
	m3d_scene *s = doc.scene();
	if (!s || selection.empty()) {
		emit statusMessage(T("Studio.AnimSelectFirst"));
		return;
	}
	int n = 0;
	{
		Lock l(s);
		float t = m3d_anim_snap(&s->anim, s->anim.time);
		for (m3d_id id : selection)
			n += m3d_anim_key_transform(s, id, t, what);
	}
	commitAnim("Insert Keyframe");
	emit statusMessage(QString(T("Studio.AnimKeyed")).arg(n).arg(std::lround(animTime() * animFps())));
}

void Editor::deleteKeysAtCurrent()
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	int n = 0;
	{
		Lock l(s);
		for (m3d_id id : selection)
			n += m3d_anim_remove_keys_at(s, id, s->anim.time);
	}
	if (!n)
		return;
	commitAnim("Delete Keyframe");
	emit statusMessage(QString(T("Studio.AnimDeleted")).arg(n));
}

void Editor::clearKeys()
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	bool any = false;
	{
		Lock l(s);
		for (m3d_id id : selection)
			if (m3d_anim_node_has_keys(s, id)) {
				m3d_anim_drop_node(s, id);
				any = true;
			}
	}
	if (!any)
		return;
	commitAnim("Clear Keyframes");
}

int Editor::keyState(m3d_id node, const std::vector<std::string> &paths) const
{
	m3d_scene *s = doc.scene();
	if (!s)
		return 0;
	Lock l(s);
	int st = 0;
	for (auto &p : paths) {
		struct m3d_track *t = m3d_anim_find_track(s, node, p.c_str());
		if (!t)
			continue;
		st = std::max(st, 1);
		if (m3d_anim_key_index(s, t, s->anim.time) >= 0)
			return 2;
	}
	return st;
}

void Editor::toggleKey(m3d_id node, const std::vector<std::string> &paths, int xfGroup)
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	bool removed = false;
	{
		Lock l(s);
		float t = m3d_anim_snap(&s->anim, s->anim.time);
		for (auto &p : paths)
			removed |= m3d_anim_remove_key(s, node, p.c_str(), t);
		if (!removed) {
			if (xfGroup)
				m3d_anim_key_transform(s, node, t, xfGroup);
			else
				for (auto &p : paths)
					m3d_anim_key_current(s, node, p.c_str(), t);
		}
		m3d_anim_apply(s);
	}
	commitAnim(removed ? "Delete Keyframe" : "Insert Keyframe");
}

void Editor::snapshotPose()
{
	pose_.clear();
	for (auto &n : cache)
		pose_[n.id] = n.local;
}

void Editor::commitAnim(const std::string &label, const std::string &key)
{
	keying_ = true;
	commit(label, key);
	keying_ = false;
}

static bool differs(float a, float b)
{
	return std::fabs(a - b) > 1e-5f * std::max(1.0f, std::fabs(b));
}

/* auto key: every transform group that moved away from the curve (or from the pose before the edit when it
 * is not animated yet) gets a key, and so does every animated property whose value left its curve */
void Editor::autoKeyChanges()
{
	m3d_scene *s = doc.scene();
	if (!s)
		return;
	Lock l(s);
	if (s->anim.playing)
		return; /* the clock is moving everything: nothing to record */
	float t = m3d_anim_snap(&s->anim, s->anim.time);
	for (size_t i = 0; i < s->nodes.num; i++) {
		struct m3d_node *n = s->nodes.array[i];
		auto prev = pose_.find(n->id);
		const char **groups[3] = {kLoc, kRot, kScl};
		for (int g = 0; g < 3; g++) {
			bool animated = false;
			for (int a = 0; a < 3; a++)
				animated |= m3d_anim_find_track(s, n->id, groups[g][a]) != nullptr;
			bool changed = false;
			if (animated) {
				if (g == 1) {
					struct vec3 e;
					m3d_quat_to_euler(&e, &n->local.rot);
					for (int a = 0; a < 3; a++)
						if (struct m3d_track *tr = m3d_anim_find_track(s, n->id, kRot[a]))
							e.ptr[a] = m3d_track_eval(tr, t);
					struct quat q;
					m3d_quat_from_euler(&q, &e);
					changed = std::fabs(quat_dot(&q, &n->local.rot)) < 0.99999f;
				} else {
					const struct vec3 &cur = g == 0 ? n->local.pos : n->local.scale;
					for (int a = 0; a < 3; a++)
						if (struct m3d_track *tr = m3d_anim_find_track(s, n->id, groups[g][a]))
							changed |= differs(cur.ptr[a], m3d_track_eval(tr, t));
				}
			} else if (prev != pose_.end()) {
				const Xf &p = prev->second;
				if (g == 0)
					changed = differs(n->local.pos.x, p.pos.x) || differs(n->local.pos.y, p.pos.y) ||
						  differs(n->local.pos.z, p.pos.z);
				else if (g == 2)
					changed = differs(n->local.scale.x, p.scl.x) || differs(n->local.scale.y, p.scl.y) ||
						  differs(n->local.scale.z, p.scl.z);
				else {
					struct quat q = fromQ(p.rot);
					changed = std::fabs(quat_dot(&q, &n->local.rot)) < 0.99999f;
				}
			}
			if (changed)
				m3d_anim_key_transform(s, n->id, t, 1 << g);
		}
	}
	/* other animated properties (light intensity, colors, fov, env ...) */
	for (size_t i = 0; i < s->anim.tracks.num; i++) {
		struct m3d_track *tr = &s->anim.tracks.array[i];
		const char *p = tr->path;
		if (!strncmp(p, "pos.", 4) || !strncmp(p, "rot.", 4) || !strncmp(p, "scale.", 6))
			continue;
		float v;
		if (m3d_anim_prop_get(s, tr->node, p, &v) && differs(v, m3d_track_eval(tr, t)))
			m3d_anim_set_key(s, tr->node, p, t, v, -1); /* tr may move: no use after this */
	}
}

} // namespace ed
