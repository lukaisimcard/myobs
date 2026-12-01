/* myobs 3D Studio: C++ wrapper over the engine scene API (include/myobs3d.h).
 * Every editor read/write goes through here (each call takes the scene lock). */
#pragma once

#include <obs.h>
#include <string>
#include <vector>
#include <cstdint>
#include "ed-math.hpp"

#include "myobs3d.h"

namespace ed {

inline V3 toV3(const struct vec3 &v) { return {v.x, v.y, v.z}; }
inline struct vec3 fromV3(const V3 &v)
{
	struct vec3 r;
	vec3_set(&r, v.x, v.y, v.z);
	return r;
}
inline Quat toQ(const struct quat &q) { return {q.x, q.y, q.z, q.w}; }
inline struct quat fromQ(const Quat &q)
{
	struct quat r;
	r.x = q.x;
	r.y = q.y;
	r.z = q.z;
	r.w = q.w;
	return r;
}
/* libobs row-vector matrix4 and ed::M4 (column vectors, m[col]) share the memory layout */
inline M4 toM4(const struct matrix4 &m)
{
	M4 r;
	r.m[0][0] = m.x.x; r.m[0][1] = m.x.y; r.m[0][2] = m.x.z; r.m[0][3] = m.x.w;
	r.m[1][0] = m.y.x; r.m[1][1] = m.y.y; r.m[1][2] = m.y.z; r.m[1][3] = m.y.w;
	r.m[2][0] = m.z.x; r.m[2][1] = m.z.y; r.m[2][2] = m.z.z; r.m[2][3] = m.z.w;
	r.m[3][0] = m.t.x; r.m[3][1] = m.t.y; r.m[3][2] = m.t.z; r.m[3][3] = m.t.w;
	return r;
}

struct Xf {
	V3 pos;
	Quat rot;
	V3 scl{1, 1, 1};
};

struct NodeInfo {
	m3d_id id = 0;
	m3d_id parent = 0;
	int depth = 0;
	std::string name;
	int kind = M3D_NODE_EMPTY;
	int sub = 0; /* primitive or light type */
	int fx = 0;  /* mesh effect type (m3d_fx_type), 0 = solid */
	bool visible = true;
	bool locked = false;
	Xf local;
};

class Doc {
public:
	explicit Doc(obs_source_t *src);
	~Doc();
	Doc(const Doc &) = delete;
	Doc &operator=(const Doc &) = delete;
	obs_source_t *source() const { return src_; }
	m3d_scene *scene() const { return s_; }
	bool valid() const { return s_ != nullptr; }

	std::vector<NodeInfo> nodes() const; /* depth first in outliner order */
	uint64_t revision() const;

	m3d_id addPrimitive(int prim, m3d_id parent);
	m3d_id addLight(int type, m3d_id parent);
	m3d_id addCamera(m3d_id parent);
	m3d_id addEmpty(m3d_id parent, const char *name = nullptr);
	m3d_id addLayer(const char *source, m3d_id parent);
	m3d_id addModel(const char *path, m3d_id parent);
	void remove(m3d_id id);
	m3d_id duplicate(m3d_id id);
	bool reparent(m3d_id id, m3d_id parent, int index, bool keepWorld = true);
	void setName(m3d_id id, const char *name);
	void setVisible(m3d_id id, bool v);
	void setLocked(m3d_id id, bool v);
	bool local(m3d_id id, Xf &out) const;
	void setLocal(m3d_id id, const Xf &x);
	M4 world(m3d_id id) const;
	M4 parentWorld(m3d_id id) const;
	bool bounds(m3d_id id, V3 &mn, V3 &mx, bool recursive = true) const;
	bool isAncestor(m3d_id anc, m3d_id id) const;

	obs_data_t *settings(m3d_id id) const; /* caller releases */
	void update(m3d_id id, obs_data_t *d);
	obs_data_t *env() const;
	void updateEnv(obs_data_t *d);

	m3d_id activeCamera() const;
	void setActiveCamera(m3d_id id);
	m3d_camera_data cameraData(m3d_id id) const;

	std::string serialize() const;
	void load(const std::string &json);
	void store() const { myobs3d_source_store(src_); }

private:
	obs_source_t *src_ = nullptr;
	m3d_scene *s_ = nullptr;
};

/* scoped scene lock */
struct Lock {
	m3d_scene *s;
	explicit Lock(m3d_scene *sc) : s(sc)
	{
		if (s)
			m3d_scene_lock(s);
	}
	~Lock()
	{
		if (s)
			m3d_scene_unlock(s);
	}
};

const char *KindLabel(int kind, int sub);

} // namespace ed
