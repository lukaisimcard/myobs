#include "ed-doc.hpp"
#include <functional>

namespace ed {

Doc::Doc(obs_source_t *src)
{
	src_ = obs_source_get_ref(src);
	s_ = src_ ? myobs3d_scene_from_source(src_) : nullptr;
}

Doc::~Doc()
{
	if (s_)
		m3d_scene_release(s_);
	obs_source_release(src_);
}

uint64_t Doc::revision() const
{
	if (!s_)
		return 0;
	Lock l(s_);
	return s_->revision;
}

static void fill(NodeInfo &ni, const m3d_node *n, int depth)
{
	ni.id = n->id;
	ni.parent = n->parent;
	ni.depth = depth;
	ni.name = n->name ? n->name : "";
	ni.kind = n->kind;
	ni.sub = n->kind == M3D_NODE_MESH ? n->mesh.primitive : (n->kind == M3D_NODE_LIGHT ? n->light.type : 0);
	ni.fx = n->kind == M3D_NODE_MESH ? n->mesh.fx.type : 0;
	ni.visible = n->visible;
	ni.locked = n->locked;
	ni.local.pos = toV3(n->local.pos);
	ni.local.rot = toQ(n->local.rot);
	ni.local.scl = toV3(n->local.scale);
}

std::vector<NodeInfo> Doc::nodes() const
{
	std::vector<NodeInfo> out;
	if (!s_)
		return out;
	Lock l(s_);
	std::function<void(m3d_id, int)> walk = [&](m3d_id parent, int depth) {
		size_t count = 0;
		const m3d_id *ids = m3d_scene_children(s_, parent, &count);
		for (size_t i = 0; i < count; i++) {
			m3d_node *n = m3d_scene_get_node(s_, ids[i]);
			if (!n)
				continue;
			NodeInfo ni;
			fill(ni, n, depth);
			out.push_back(ni);
			walk(n->id, depth + 1);
		}
	};
	walk(0, 0);
	return out;
}

m3d_id Doc::addPrimitive(int prim, m3d_id parent)
{
	Lock l(s_);
	return s_ ? m3d_scene_add_primitive(s_, (enum m3d_primitive)prim, nullptr, parent) : 0;
}
m3d_id Doc::addLight(int type, m3d_id parent)
{
	Lock l(s_);
	return s_ ? m3d_scene_add_light(s_, (enum m3d_light_type)type, nullptr, parent) : 0;
}
m3d_id Doc::addCamera(m3d_id parent)
{
	Lock l(s_);
	return s_ ? m3d_scene_add_camera(s_, nullptr, parent) : 0;
}
m3d_id Doc::addEmpty(m3d_id parent, const char *name)
{
	Lock l(s_);
	return s_ ? m3d_scene_add_node(s_, M3D_NODE_EMPTY, name, parent) : 0;
}
m3d_id Doc::addLayer(const char *source, m3d_id parent)
{
	Lock l(s_);
	return s_ ? m3d_scene_add_layer(s_, source, source, parent) : 0;
}
m3d_id Doc::addModel(const char *path, m3d_id parent)
{
	Lock l(s_);
	return s_ ? m3d_scene_add_model(s_, path, nullptr, parent) : 0;
}
void Doc::remove(m3d_id id)
{
	Lock l(s_);
	if (s_)
		m3d_scene_remove_node(s_, id);
}
m3d_id Doc::duplicate(m3d_id id)
{
	Lock l(s_);
	return s_ ? m3d_scene_duplicate(s_, id) : 0;
}
bool Doc::reparent(m3d_id id, m3d_id parent, int index, bool keepWorld)
{
	Lock l(s_);
	return s_ ? m3d_scene_reparent(s_, id, parent, index, keepWorld) : false;
}
void Doc::setName(m3d_id id, const char *name)
{
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	if (!n)
		return;
	m3d_node_set_name(n, name);
	m3d_scene_changed(s_, M3D_CHANGE_NODE, id);
}
void Doc::setVisible(m3d_id id, bool v)
{
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	if (!n || n->visible == v)
		return;
	n->visible = v;
	m3d_scene_changed(s_, M3D_CHANGE_NODE, id);
}
void Doc::setLocked(m3d_id id, bool v)
{
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	if (!n || n->locked == v)
		return;
	n->locked = v;
	m3d_scene_changed(s_, M3D_CHANGE_NODE, id);
}
bool Doc::local(m3d_id id, Xf &out) const
{
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	if (!n)
		return false;
	out.pos = toV3(n->local.pos);
	out.rot = toQ(n->local.rot);
	out.scl = toV3(n->local.scale);
	return true;
}
void Doc::setLocal(m3d_id id, const Xf &x)
{
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	if (!n)
		return;
	n->local.pos = fromV3(x.pos);
	n->local.rot = fromQ(x.rot.normalized());
	n->local.scale = fromV3(x.scl);
	m3d_scene_changed(s_, M3D_CHANGE_NODE, id);
}
M4 Doc::world(m3d_id id) const
{
	Lock l(s_);
	if (!s_ || !id)
		return M4();
	struct matrix4 m;
	m3d_scene_world_matrix(s_, id, &m);
	return toM4(m);
}
M4 Doc::parentWorld(m3d_id id) const
{
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	if (!n || !n->parent)
		return M4();
	return world(n->parent);
}
bool Doc::bounds(m3d_id id, V3 &mn, V3 &mx, bool recursive) const
{
	if (!s_)
		return false;
	struct vec3 a, b;
	if (!m3d_scene_node_bounds(s_, id, recursive, &a, &b))
		return false;
	mn = toV3(a);
	mx = toV3(b);
	return true;
}
bool Doc::isAncestor(m3d_id anc, m3d_id id) const
{
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	while (n && n->parent) {
		if (n->parent == anc)
			return true;
		n = m3d_scene_get_node(s_, n->parent);
	}
	return false;
}
obs_data_t *Doc::settings(m3d_id id) const
{
	return s_ ? m3d_node_get_settings(s_, id) : obs_data_create();
}
void Doc::update(m3d_id id, obs_data_t *d)
{
	if (s_)
		m3d_node_update(s_, id, d);
}
obs_data_t *Doc::env() const
{
	return s_ ? m3d_env_get_settings(s_) : obs_data_create();
}
void Doc::updateEnv(obs_data_t *d)
{
	if (s_)
		m3d_env_update(s_, d);
}
m3d_id Doc::activeCamera() const
{
	Lock l(s_);
	return s_ ? s_->active_camera : 0;
}
void Doc::setActiveCamera(m3d_id id)
{
	Lock l(s_);
	if (!s_ || s_->active_camera == id)
		return;
	s_->active_camera = id;
	m3d_scene_changed(s_, M3D_CHANGE_ENV, 0);
}
m3d_camera_data Doc::cameraData(m3d_id id) const
{
	m3d_camera_data c = {};
	c.fov = 50;
	c.ortho_size = 5;
	c.znear = 0.05f;
	c.zfar = 500;
	Lock l(s_);
	m3d_node *n = s_ ? m3d_scene_get_node(s_, id) : nullptr;
	if (n && n->kind == M3D_NODE_CAMERA)
		c = n->camera;
	return c;
}
std::string Doc::serialize() const
{
	if (!s_)
		return {};
	char *j = m3d_scene_to_json(s_);
	std::string r = j ? j : "";
	bfree(j);
	return r;
}
void Doc::load(const std::string &json)
{
	if (s_)
		m3d_scene_from_json(s_, json.c_str());
}

const char *KindLabel(int kind, int sub)
{
	switch (kind) {
	case M3D_NODE_EMPTY:
		return "Empty";
	case M3D_NODE_MESH:
		switch (sub) {
		case M3D_PRIM_ASSET: return "Model";
		case M3D_PRIM_CUBE: return "Cube";
		case M3D_PRIM_SPHERE: return "Sphere";
		case M3D_PRIM_PLANE: return "Plane";
		case M3D_PRIM_CYLINDER: return "Cylinder";
		case M3D_PRIM_CONE: return "Cone";
		case M3D_PRIM_TORUS: return "Torus";
		}
		return "Mesh";
	case M3D_NODE_LAYER:
		return "Source Layer";
	case M3D_NODE_LIGHT:
		return sub == M3D_LIGHT_DIRECTIONAL ? "Sun Light" : (sub == M3D_LIGHT_POINT ? "Point Light" : "Spot Light");
	case M3D_NODE_CAMERA:
		return "Camera";
	}
	return "Node";
}

} // namespace ed
