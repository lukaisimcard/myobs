/* myobs 3D Studio: undo stack, editor state and commands. */
#include "ed-editor.hpp"
#include "ed-materials.hpp"
#include "scene/modifiers.h"

#include <QMenu>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QSettings>
#include <QTimer>
#include "import/m3d-import.h"
#include <atomic>
#include <map>
#include <memory>
#include <thread>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <algorithm>
#include <cmath>

namespace ed {

/* ------------------------------------------------------------------ undo */

static QByteArray pack(const std::string &s)
{
	return qCompress(reinterpret_cast<const uchar *>(s.data()), (qsizetype)s.size(), 1);
}

void Undo::reset(const std::string &state)
{
	states_.assign(1, pack(state));
	bytes_ = (size_t)states_[0].size();
	cur_ = state;
	labels_.assign(1, "Initial");
	pos_ = 0;
	lastKey_.clear();
}

void Undo::push(const std::string &state, const std::string &label, const std::string &key)
{
	if (pos_ >= 0 && state == cur_)
		return; /* nothing changed */
	bool coalesce = !key.empty() && key == lastKey_ && lastTime_.isValid() && lastTime_.elapsed() < 800 &&
			pos_ > 0 && pos_ + 1 == (int)states_.size();
	QByteArray z = pack(state);
	if (coalesce) {
		bytes_ -= (size_t)states_[pos_].size();
		bytes_ += (size_t)z.size();
		states_[pos_] = std::move(z);
	} else {
		for (size_t i = pos_ + 1; i < states_.size(); i++)
			bytes_ -= (size_t)states_[i].size();
		states_.resize(pos_ + 1);
		labels_.resize(pos_ + 1);
		bytes_ += (size_t)z.size();
		states_.push_back(std::move(z));
		labels_.push_back(label);
		pos_++;
		/* bound memory: at most kMaxSteps steps and kMaxBytes, always keeping one undo step */
		size_t drop = 0;
		size_t total = bytes_;
		while (states_.size() - drop > 2 && (int)drop < pos_ &&
		       (states_.size() - drop > kMaxSteps || total > kMaxBytes))
			total -= (size_t)states_[drop++].size();
		if (drop) {
			states_.erase(states_.begin(), states_.begin() + drop);
			labels_.erase(labels_.begin(), labels_.begin() + drop);
			pos_ -= (int)drop;
			bytes_ = total;
		}
	}
	cur_ = state;
	lastKey_ = key;
	lastTime_.restart();
}

const std::string *Undo::load(int i)
{
	QByteArray raw = qUncompress(states_[i]);
	cur_.assign(raw.constData(), (size_t)raw.size());
	return &cur_;
}

const std::string *Undo::undo()
{
	if (!canUndo())
		return nullptr;
	lastKey_.clear();
	return load(--pos_);
}

const std::string *Undo::redo()
{
	if (!canRedo())
		return nullptr;
	lastKey_.clear();
	return load(++pos_);
}

/* ------------------------------------------------------------------ editor */

Editor::Editor(obs_source_t *src) : doc(src)
{
	refreshCache(true);
	undo.reset(doc.serialize());
	snapshotPose();
	poll_.setInterval(33); /* cheap when nothing changed; follows the playing animation smoothly */
	connect(&poll_, &QTimer::timeout, this, [this]() { refreshCache(false); });
}

Editor::~Editor() {}

void Editor::startPolling(bool on)
{
	if (on)
		poll_.start();
	else
		poll_.stop();
}

const NodeInfo *Editor::find(m3d_id id) const
{
	if (!id)
		return nullptr;
	for (auto &n : cache)
		if (n.id == id)
			return &n;
	return nullptr;
}

bool Editor::isLocked(m3d_id id) const
{
	const NodeInfo *n = find(id);
	return n && n->locked;
}

void Editor::refreshCache(bool force)
{
	uint64_t rev = doc.revision();
	if (!force && rev == cacheRev)
		return;
	cacheRev = rev;
	cache = doc.nodes();
	bool live = false;
	for (auto &n : cache)
		if (n.kind == M3D_NODE_LAYER && n.visible)
			live = true;
	if (m3d_scene *s = doc.scene()) {
		Lock l(s);
		if (s->env.bg_mode == M3D_BG_SOURCE)
			live = true;
		for (size_t i = 0; i < s->nodes.num && !live; i++) { /* animated modifiers (Wave) */
			struct m3d_node *mn = s->nodes.array[i];
			if (mn->kind == M3D_NODE_MESH && mn->visible && m3d_modifiers_dynamic(&mn->mesh, true))
				live = true;
		}
	}
	live_ = live;
	/* drop vanished ids from the selection */
	std::set<m3d_id> sel;
	for (m3d_id id : selection)
		if (find(id))
			sel.insert(id);
	bool selChanged = sel != selection || (active && !find(active));
	selection = sel;
	if (active && !find(active))
		active = selection.empty() ? 0 : *selection.begin();
	emit sceneChanged();
	if (selChanged)
		emit selectionChanged();
}

void Editor::setSelection(const std::set<m3d_id> &ids, m3d_id act)
{
	if (ids == selection && act == active)
		return;
	selection = ids;
	active = act && ids.count(act) ? act : (ids.empty() ? 0 : *ids.begin());
	emit selectionChanged();
}

void Editor::select(m3d_id id, bool extend)
{
	std::set<m3d_id> s = extend ? selection : std::set<m3d_id>();
	if (id)
		s.insert(id);
	setSelection(s, id);
}

void Editor::clearSelection()
{
	setSelection({}, 0);
}

std::vector<m3d_id> Editor::topSelection() const
{
	std::vector<m3d_id> out;
	for (m3d_id id : selection) {
		bool under = false;
		for (m3d_id other : selection)
			if (other != id && doc.isAncestor(other, id))
				under = true;
		if (!under)
			out.push_back(id);
	}
	return out;
}

void Editor::commit(const std::string &label, const std::string &key)
{
	if (autoKey && !keying_)
		autoKeyChanges(); /* records the edit as keyframes before the undo step is taken */
	undo.push(doc.serialize(), label, key);
	doc.store(); /* write the scene into the source settings, so saving the collection keeps it */
	refreshCache(true);
	snapshotPose();
	emit undoChanged();
}

void Editor::doUndo()
{
	if (viewport && viewport->inOp())
		return;
	const std::string *s = undo.undo();
	if (!s)
		return;
	float t = animTime();
	bool playing = animPlaying();
	doc.load(*s);
	restoreClock(t, playing); /* undo changes keys, not where the playhead is */
	doc.store();
	refreshCache(true);
	snapshotPose();
	emit undoChanged();
}

void Editor::doRedo()
{
	if (viewport && viewport->inOp())
		return;
	const std::string *s = undo.redo();
	if (!s)
		return;
	float t = animTime();
	bool playing = animPlaying();
	doc.load(*s);
	restoreClock(t, playing);
	doc.store();
	refreshCache(true);
	snapshotPose();
	emit undoChanged();
}

/* ------------------------------------------------------------------ commands */

m3d_id Editor::placeNew(m3d_id id, const char *label)
{
	if (!id)
		return 0;
	Xf x;
	if (doc.local(id, x)) {
		x.pos = cursor;
		doc.setLocal(id, x);
	}
	commit(label);
	setSelection({id}, id);
	return id;
}

m3d_id Editor::addPrimitive(int prim)
{
	return placeNew(doc.addPrimitive(prim, 0), "Add Mesh");
}
static void setFxPreset(Doc &doc, m3d_id id, const char *preset)
{
	obs_data_t *d = obs_data_create(), *fx = obs_data_create();
	obs_data_set_string(fx, "preset", preset);
	obs_data_set_obj(d, "fx", fx);
	doc.update(id, d);
	obs_data_release(fx);
	obs_data_release(d);
}
/* effects live in a cube whose (gizmo scaled) box is the fog / fire / emitter volume */
m3d_id Editor::addEffect(const char *preset)
{
	m3d_id id = doc.addPrimitive(M3D_PRIM_CUBE, 0);
	if (!id)
		return 0;
	setFxPreset(doc, id, preset);
	for (auto &o : FxPresetOptions())
		if (!strcmp(o.first, preset))
			doc.setName(id, T(o.second));
	Xf x;
	if (doc.local(id, x)) {
		bool ground = strcmp(preset, "fog") && strcmp(preset, "mist") && strcmp(preset, "snow") &&
			      strcmp(preset, "rain") && strcmp(preset, "dust") && strcmp(preset, "fireflies") &&
			      strcmp(preset, "confetti");
		/* weather / fog fill a wide area, fires and emitters a small column */
		x.scl = ground ? V3(1.0f, 2.0f, 1.0f) : V3(6.0f, 3.0f, 6.0f);
		x.pos = cursor + V3(0, x.scl.y * 0.5f, 0); /* sit on the cursor instead of sinking into the floor */
		doc.setLocal(id, x);
	}
	commit("Add Effect");
	setSelection({id}, id);
	return id;
}
void Editor::setEffectSelected(const char *preset)
{
	bool any = false;
	for (m3d_id id : selection) {
		const NodeInfo *n = find(id);
		if (!n || n->kind != M3D_NODE_MESH)
			continue;
		setFxPreset(doc, id, preset);
		any = true;
	}
	if (any)
		commit(strcmp(preset, "none") ? "Convert to Effect" : "Convert to Solid");
}
m3d_id Editor::addLight(int type)
{
	m3d_id id = doc.addLight(type, 0);
	if (!id)
		return 0;
	/* lights default to a useful spot above the cursor, pointing down-forward */
	Xf x;
	doc.local(id, x);
	x.pos = cursor + V3(2.0f, 4.0f, 3.0f);
	if (type != M3D_LIGHT_POINT)
		x.rot = (Quat::axisAngle({0, 1, 0}, rad(35)) * Quat::axisAngle({1, 0, 0}, rad(-50))).normalized();
	doc.setLocal(id, x);
	commit("Add Light");
	setSelection({id}, id);
	return id;
}
m3d_id Editor::addCamera()
{
	m3d_id id = doc.addCamera(0);
	if (!id)
		return 0;
	/* place it where the editor view is */
	if (viewport) {
		struct m3d_transform t;
		m3d_nav_to_transform(&viewport->nav, &t);
		Xf x;
		doc.local(id, x);
		x.pos = toV3(t.pos);
		x.rot = toQ(t.rot);
		doc.setLocal(id, x);
	}
	if (!doc.activeCamera())
		doc.setActiveCamera(id);
	commit("Add Camera");
	setSelection({id}, id);
	return id;
}
m3d_id Editor::addEmpty()
{
	return placeNew(doc.addEmpty(0), "Add Empty");
}
m3d_id Editor::addLayer(const char *sourceName)
{
	m3d_id id = doc.addLayer(sourceName, 0);
	if (!id)
		return 0;
	Xf x;
	doc.local(id, x);
	x.pos = cursor + V3(0, 1.0f, 0);
	doc.setLocal(id, x);
	commit("Add Source Layer");
	setSelection({id}, id);
	return id;
}

void CollectVideoSources(std::vector<std::string> &out, obs_source_t *self)
{
	struct Ctx {
		std::vector<std::string> *out;
		obs_source_t *self;
	} ctx{&out, self};
	auto cb = [](void *p, obs_source_t *s) {
		auto *c = static_cast<Ctx *>(p);
		if (s == c->self)
			return true;
		uint32_t flags = obs_source_get_output_flags(s);
		if (!(flags & OBS_SOURCE_VIDEO))
			return true;
		const char *n = obs_source_get_name(s);
		if (n && *n)
			c->out->push_back(n);
		return true;
	};
	obs_enum_sources(cb, &ctx);
	obs_enum_scenes(cb, &ctx);
	std::sort(out.begin(), out.end());
}

void Editor::addLayerDialog(QWidget *parent)
{
	std::vector<std::string> names;
	CollectVideoSources(names, doc.source());
	QStringList items;
	for (auto &n : names)
		items << QString::fromStdString(n);
	if (items.isEmpty()) {
		emit statusMessage(T("Studio.NoSources"));
		return;
	}
	bool ok = false;
	QString pick = QInputDialog::getItem(parent, T("Studio.AddLayer"),
					     T("Studio.PickSource"), items, 0, false, &ok);
	if (ok && !pick.isEmpty())
		addLayer(pick.toUtf8().constData());
}

void Editor::addSourceMenu(QMenu *m)
{
	std::vector<std::string> names;
	CollectVideoSources(names, doc.source());
	for (auto &n : names) {
		std::string name = n;
		m->addAction(QString::fromStdString(n), this, [this, name]() { addLayer(name.c_str()); });
	}
	if (names.empty())
		m->addAction(T("Studio.NoSources"))->setEnabled(false);
}

/* ---- glTF cameras / lights of an imported model (parsed on a worker thread, added after the model
 * is centered so the cameras ride along with the re-centering offset as children of the model) */
struct ImportExtrasJob {
	std::atomic<bool> done{false};
	m3d_import_extras *x = nullptr;
	~ImportExtrasJob() { m3d_import_extras_free(x); }
};
static std::map<m3d_id, std::shared_ptr<ImportExtrasJob>> g_extrasJobs;

static const char *kImportCameras = "importCameras", *kImportCamActive = "importCameraActive";

static QString ImportSettingsPath()
{
	char *p = obs_module_config_path("studio.ini");
	QString s = QString::fromUtf8(p ? p : "studio.ini");
	bfree(p);
	return s;
}

static void ImportOptionsFromSettings(struct imp_options *o)
{
	m3d_import_get_default_options(o);
	QSettings s(ImportSettingsPath(), QSettings::IniFormat);
	o->import_cameras = s.value(kImportCameras, true).toBool();
	o->set_camera_active = s.value(kImportCamActive, true).toBool();
}

/* "Import cameras" / "Set imported camera active" toggles (File menu, Add menu) */
void AddImportOptionsMenu(QMenu *m)
{
	struct imp_options o;
	ImportOptionsFromSettings(&o);
	QMenu *sub = m->addMenu("Import Options");
	QAction *cams = sub->addAction("Import Cameras");
	cams->setCheckable(true);
	cams->setChecked(o.import_cameras);
	QAction *act = sub->addAction("Set Imported Camera Active");
	act->setCheckable(true);
	act->setChecked(o.set_camera_active);
	QObject::connect(cams, &QAction::toggled, [](bool on) {
		QSettings(ImportSettingsPath(), QSettings::IniFormat).setValue(kImportCameras, on);
	});
	QObject::connect(act, &QAction::toggled, [](bool on) {
		QSettings(ImportSettingsPath(), QSettings::IniFormat).setValue(kImportCamActive, on);
	});
}

static void StartImportExtras(m3d_id id, const char *path)
{
	auto job = std::make_shared<ImportExtrasJob>();
	struct imp_options o;
	ImportOptionsFromSettings(&o);
	std::string p = path;
	std::thread([job, p, o]() {
		job->x = m3d_import_extras_load(p.c_str(), &o);
		job->done = true;
	}).detach();
	g_extrasJobs[id] = job;
}

/* after centering: add the extras once parsed */
static void ApplyImportExtras(Editor *ed, m3d_id id)
{
	auto it = g_extrasJobs.find(id);
	if (it == g_extrasJobs.end())
		return;
	std::shared_ptr<ImportExtrasJob> job = it->second;
	if (!job->done) {
		QTimer::singleShot(50, ed, [ed, id]() { ApplyImportExtras(ed, id); });
		return;
	}
	g_extrasJobs.erase(it);
	Xf x;
	if (!job->x || !ed->doc.local(id, x))
		return; /* nothing to add, or the model was deleted meanwhile */
	m3d_id cam = 0;
	size_t n = m3d_import_extras_apply(job->x, ed->doc.scene(), id, &cam);
	if (n) {
		blog(LOG_INFO, "[myobs-3d studio] import: %zu camera/light node(s) added under the model", n);
		ed->commit("Import Model", "import-center");
	}
}

m3d_id Editor::importModel(const char *path)
{
	/* imports always land at the world origin: 3D cursor back to the center, model placed there and,
	 * once its geometry has loaded, offset so it stands centered on the grid (many files carry
	 * far-away vertex coordinates) */
	cursor = V3();
	m3d_id id = placeNew(doc.addModel(path, 0), "Import Model");
	if (id) {
		StartImportExtras(id, path);
		centerWhenLoaded(id, 0);
	}
	return id;
}

void Editor::centerWhenLoaded(m3d_id id, int tries)
{
	Xf x;
	if (!doc.local(id, x))
		return; /* deleted meanwhile */
	V3 mn, mx;
	if (!doc.bounds(id, mn, mx, true)) {
		if (tries < 300) /* async load: retry for up to ~15 s, cheap check */
			QTimer::singleShot(50, this, [this, id, tries]() { centerWhenLoaded(id, tries + 1); });
		else
			ApplyImportExtras(this, id);
		return;
	}
	ImportModelMaterials(this, id); /* the model's materials join the shared library */
	V3 off((mn.x + mx.x) * 0.5f, mn.y, (mn.z + mx.z) * 0.5f);
	if (std::fabs(off.x) > 1e-4f || std::fabs(off.y) > 1e-4f || std::fabs(off.z) > 1e-4f) {
		x.pos = V3(x.pos.x - off.x, x.pos.y - off.y, x.pos.z - off.z);
		doc.setLocal(id, x);
		commit("Import Model", "import-center");
	}
	if (viewport && selection.count(id))
		viewport->frameSelected();
	ApplyImportExtras(this, id); /* cameras are children: added after centering, they keep the framing */
}

void Editor::importModelDialog(QWidget *parent)
{
	QString exts = QString::fromUtf8(m3d_asset_supported_exts());
	QStringList pats;
	for (const QString &e : exts.split(';', Qt::SkipEmptyParts))
		pats << ("*." + e);
	if (pats.isEmpty())
		pats << "*.glb" << "*.gltf" << "*.obj";
	QString filter = QString("%1 (%2);;All files (*.*)").arg(T("Studio.Models"), pats.join(' '));
	QString file = QFileDialog::getOpenFileName(parent, T("Studio.ImportModel"), lastDir_, filter);
	if (file.isEmpty())
		return;
	lastDir_ = QFileInfo(file).absolutePath();
	importModel(file.toUtf8().constData());
}

void Editor::duplicateSelected()
{
	std::vector<m3d_id> top = topSelection();
	if (top.empty())
		return;
	std::set<m3d_id> news;
	m3d_id act = 0;
	for (m3d_id id : top) {
		m3d_id n = doc.duplicate(id);
		if (n) {
			news.insert(n);
			if (id == active || !act)
				act = n;
		}
	}
	commit("Duplicate");
	setSelection(news, act);
}

void Editor::deleteSelected()
{
	std::vector<m3d_id> top = topSelection();
	if (top.empty())
		return;
	for (m3d_id id : top)
		doc.remove(id);
	selection.clear();
	active = 0;
	commit("Delete");
	emit selectionChanged();
}

void Editor::hideSelected(bool unselected)
{
	bool any = false;
	for (auto &n : cache) {
		bool sel = selection.count(n.id) != 0;
		if (sel != unselected && n.visible) {
			if (unselected && n.parent)
				continue; /* hide whole top-level trees only */
			if (unselected) {
				bool holdsSel = false;
				for (m3d_id s : selection)
					if (doc.isAncestor(n.id, s))
						holdsSel = true;
				if (holdsSel)
					continue;
			}
			doc.setVisible(n.id, false);
			any = true;
		}
	}
	if (!any)
		return;
	if (!unselected)
		selection.clear(), active = 0;
	commit(unselected ? "Hide Unselected" : "Hide");
	emit selectionChanged();
}

void Editor::unhideAll()
{
	std::set<m3d_id> shown;
	for (auto &n : cache)
		if (!n.visible) {
			doc.setVisible(n.id, true);
			shown.insert(n.id);
		}
	if (shown.empty())
		return;
	commit("Unhide");
	setSelection(shown, *shown.begin()); /* Blender selects what Alt+H revealed */
}

void Editor::groupSelected()
{
	std::vector<m3d_id> top = topSelection();
	if (top.empty())
		return;
	/* empty at the median of the selection, under the active node's parent */
	V3 c;
	for (m3d_id id : top)
		c += doc.world(id).col(3);
	c = c / (float)top.size();
	const NodeInfo *an = find(active ? active : top[0]);
	m3d_id parent = an ? an->parent : 0;
	for (m3d_id id : top)
		if (parent && (parent == id || doc.isAncestor(id, parent)))
			parent = 0;
	m3d_id g = doc.addEmpty(parent, "Group");
	if (!g)
		return;
	Xf x;
	doc.local(g, x);
	x.pos = inverse(doc.parentWorld(g)).point(c);
	doc.setLocal(g, x);
	for (m3d_id id : top)
		doc.reparent(id, g, -1, true);
	commit("Group");
	setSelection({g}, g);
}

void Editor::setActiveCamera(m3d_id id)
{
	if (doc.activeCamera() == id)
		return;
	doc.setActiveCamera(id);
	commit("Set Active Camera");
}

void Editor::populateAddMenu(QMenu *m, QWidget *parent)
{
	QMenu *mesh = m->addMenu(T("Studio.Mesh"));
	struct {
		const char *key;
		int prim;
	} prims[] = {{"Studio.Cube", M3D_PRIM_CUBE},         {"Studio.Sphere", M3D_PRIM_SPHERE},
		     {"Studio.Plane", M3D_PRIM_PLANE},       {"Studio.Cylinder", M3D_PRIM_CYLINDER},
		     {"Studio.Cone", M3D_PRIM_CONE},         {"Studio.Torus", M3D_PRIM_TORUS}};
	for (auto &p : prims) {
		int prim = p.prim;
		mesh->addAction(T(p.key), this, [this, prim]() { addPrimitive(prim); });
	}
	QMenu *src = m->addMenu(T("Studio.AddLayer"));
	addSourceMenu(src);
	QMenu *fx = m->addMenu(T("Studio.Effects"));
	for (auto &o : FxPresetOptions()) {
		if (!strcmp(o.first, "none"))
			continue;
		const char *key = o.first;
		fx->addAction(T(o.second), this, [this, key]() { addEffect(key); });
		if (!strcmp(key, "steam") || !strcmp(key, "torch"))
			fx->addSeparator();
	}
	m->addAction(T("Studio.ImportModel"), this, [this, parent]() { importModelDialog(parent); });
	AddImportOptionsMenu(m);
	m->addSeparator();
	QMenu *light = m->addMenu(T("Studio.Light"));
	light->addAction(T("Studio.LightDir"), this, [this]() { addLight(M3D_LIGHT_DIRECTIONAL); });
	light->addAction(T("Studio.LightPoint"), this, [this]() { addLight(M3D_LIGHT_POINT); });
	light->addAction(T("Studio.LightSpot"), this, [this]() { addLight(M3D_LIGHT_SPOT); });
	m->addAction(T("Studio.Camera"), this, [this]() { addCamera(); });
	m->addAction(T("Studio.Empty"), this, [this]() { addEmpty(); });
}

void Editor::populateObjectMenu(QMenu *m, QWidget *parent)
{
	bool sel = !selection.empty();
	QMenu *add = m->addMenu(T("Studio.Add"));
	populateAddMenu(add, parent);
	m->addSeparator();
	m->addAction(T("Studio.Duplicate"), this, [this]() {
		duplicateSelected();
		if (viewport)
			viewport->startOp(Op::Grab);
	})->setEnabled(sel);
	m->addAction(T("Studio.Delete"), this, &Editor::deleteSelected)->setEnabled(sel);
	m->addAction(T("Studio.Group"), this, &Editor::groupSelected)->setEnabled(sel);
	m->addSeparator();
	m->addAction(T("Studio.Hide"), this, [this]() { hideSelected(false); })->setEnabled(sel);
	m->addAction(T("Studio.Unhide"), this, &Editor::unhideAll);
	const NodeInfo *a = find(active);
	if (a && a->kind == M3D_NODE_CAMERA) {
		m3d_id id = a->id;
		m->addSeparator();
		m->addAction(T("Studio.SetActiveCamera"), this, [this, id]() { setActiveCamera(id); });
	}
	if (a && a->kind == M3D_NODE_MESH) {
		m->addSeparator();
		QMenu *conv = m->addMenu(T("Studio.ConvertToEffect"));
		for (auto &o : FxPresetOptions()) {
			const char *key = o.first;
			conv->addAction(T(!strcmp(key, "none") ? "Studio.FxSolid" : o.second), this,
					[this, key]() { setEffectSelected(key); });
		}
	}
	if (a && a->parent) {
		m3d_id id = a->id;
		m->addAction(T("Studio.ClearParent"), this, [this, id]() {
			doc.reparent(id, 0, -1, true);
			commit("Clear Parent");
		});
	}
	if (viewport) {
		m->addSeparator();
		m->addAction(T("Studio.FrameSelected"), viewport, &Viewport::frameSelected)->setEnabled(sel);
		m->addAction(T("Studio.FrameAll"), viewport, &Viewport::frameAll);
	}
}

} // namespace ed
