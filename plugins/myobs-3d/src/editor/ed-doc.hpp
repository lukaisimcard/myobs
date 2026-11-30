/* myobs 3D Studio: thin C++ wrapper over the engine API (include/myobs3d.h) used by all editor widgets.
 * Every editor edit goes through here so undo snapshots and refreshes have one place. */
#pragma once

#include <obs.h>
#include <string>
#include <vector>
#include <cstdint>
#include "ed-math.hpp"

namespace ed {

enum class Kind { Empty, Mesh, SourceLayer, Model, Light, Camera, Unknown };

struct NodeInfo {
	uint32_t id = 0;
	uint32_t parent = 0;
	std::string name;
	Kind kind = Kind::Unknown;
	std::string subtype; /* primitive shape / light type */
	bool visible = true;
	bool locked = false;
	V3 pos, rot, scl{1, 1, 1};
};

/* Wraps one "3D Scene (myobs)" source. All calls are cheap enough to make from the Qt thread. */
class Doc {
public:
	explicit Doc(obs_source_t *src);
	~Doc();
	obs_source_t *source() const { return src_; }
	bool valid() const;

	std::vector<NodeInfo> nodes() const; /* depth first, parents before children */
	bool node(uint32_t id, NodeInfo &out) const;
	uint64_t revision() const; /* changes whenever the engine scene changes */

	uint32_t add(Kind k, const char *subtype, uint32_t parent, const char *name = nullptr,
		     const char *path = nullptr);
	void remove(uint32_t id);
	uint32_t duplicate(uint32_t id);
	bool reparent(uint32_t id, uint32_t parent, int index);
	void setName(uint32_t id, const char *name);
	void setVisible(uint32_t id, bool v);
	void setLocked(uint32_t id, bool v);
	void setTransform(uint32_t id, const V3 &pos, const V3 &rotDeg, const V3 &scl);
	M4 world(uint32_t id) const;
	M4 parentWorld(uint32_t id) const;

	obs_data_t *settings(uint32_t id) const; /* caller releases */
	void updateSettings(uint32_t id, obs_data_t *d);
	obs_data_t *world() const;
	void updateWorld(obs_data_t *d);

	uint32_t activeCamera() const;
	void setActiveCamera(uint32_t id);

	std::string serialize() const;
	void load(const std::string &json);

	/* render all nodes with the given matrices into the current render target */
	void render(const M4 &view, const M4 &proj, uint32_t w, uint32_t h, bool editorMode);
	uint32_t pick(const M4 &view, const M4 &proj, float x, float y, uint32_t w, uint32_t h);
	bool bounds(uint32_t id, V3 &mn, V3 &mx) const; /* world space AABB */

private:
	obs_source_t *src_ = nullptr;
	void *scene_ = nullptr;
};

} // namespace ed
