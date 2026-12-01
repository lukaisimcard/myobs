/* myobs 3D Studio: editor state, viewport, outliner, properties and the Studio window. */
#pragma once

#include <QMainWindow>
#include <QWidget>
#include <QTreeWidget>
#include <QTimer>
#include <QPointer>
#include <QElapsedTimer>
#include <obs.hpp>
#include <memory>
#include <mutex>
#include <map>
#include <set>
#include <vector>
#include <string>
#include <functional>

#include "ed-doc.hpp"

class QTabWidget;
class QLabel;
class QToolButton;
class QDoubleSpinBox;
class QCheckBox;
class QLineEdit;
class QVBoxLayout;
class QDockWidget;

namespace ed {

class Editor;

/* undo: JSON snapshots of the whole scene; edits with the same key within 800 ms coalesce.
 * Snapshots are kept zlib-compressed (only the current one is also kept as text) and the stack is
 * bounded by step count and by total compressed bytes (applied modifiers bake geometry into the JSON). */
class Undo {
public:
	static constexpr size_t kMaxSteps = 200;
	static constexpr size_t kMaxBytes = 64u << 20;

	void reset(const std::string &state);
	void push(const std::string &state, const std::string &label, const std::string &key = {});
	bool canUndo() const { return pos_ > 0; }
	bool canRedo() const { return pos_ + 1 < (int)states_.size(); }
	const std::string *undo();
	const std::string *redo();
	std::string undoLabel() const { return canUndo() ? labels_[pos_] : std::string(); }
	std::string redoLabel() const { return canRedo() ? labels_[pos_ + 1] : std::string(); }
	int size() const { return (int)states_.size(); }
	int pos() const { return pos_; }
	size_t bytes() const { return bytes_; } /* compressed bytes held by the stack */

private:
	const std::string *load(int i);
	std::vector<QByteArray> states_; /* compressed */
	std::vector<std::string> labels_;
	std::string cur_; /* text of states_[pos_] */
	size_t bytes_ = 0;
	int pos_ = -1;
	std::string lastKey_;
	QElapsedTimer lastTime_;
};

/* overlay primitive in pixel space (device pixels are computed at draw time) */
struct OLine {
	float ax, ay, bx, by;
	uint32_t color; /* 0xAABBGGRR (gs_color order) */
	float width;
};
struct OTri {
	float x[3], y[3];
	uint32_t color;
};

enum class Op { None, Grab, Rotate, Scale };
enum class GizmoMode { Move, Rotate, Scale, None };

/* everything the graphics thread needs for one frame */
struct DrawSnapshot {
	struct m3d_view view;
	bool valid = false;
	uint32_t flags = M3D_RENDER_EDITOR;
	std::vector<m3d_id> selected;
	std::vector<OLine> lines; /* logical pixels */
	std::vector<OTri> tris;
	bool camFrame = false; /* letterbox of the camera output */
	float frameX = 0, frameY = 0, frameW = 0, frameH = 0;
	float logicalW = 1;
	bool live = false; /* OBS sources in the scene: render every frame */
	uint64_t revision = 0;
	uint64_t serial = 0;
};

class Viewport : public QWidget {
	Q_OBJECT
public:
	explicit Viewport(Editor *ed, QWidget *parent);
	~Viewport() override;
	QPaintEngine *paintEngine() const override { return nullptr; }

	struct m3d_nav nav;
	bool cameraView = false;   /* look through the active camera */
	bool renderPreview = false; /* no overlays, final render */
	bool emulateMMB = false;   /* Alt+LMB acts as MMB */
	bool autoPersp = true;     /* axis views switch to ortho */
	bool wasOrthoBeforeAxis = false;
	float flySpeed = 3.0f;
	bool lockCameraToView = true; /* camera view: navigation moves the active camera itself */
	struct m3d_nav camNav;        /* orbit state of the active camera while it is driven from its view */

	void rebuild(); /* recompute the overlay snapshot (Qt thread) */
	void destroyDisplay();
	void frameSelected();
	void frameAll();
	void axisView(int preset);
	void orbitStep(float yawDeg, float pitchDeg);
	void toggleOrtho();
	void toggleCameraView();
	void alignCameraToView();
	void setLockCameraToView(bool on);
	bool cameraLocked() const; /* camera view + lock on + an active camera exists */
	void startFlyMode();       /* Shift+F: modal fly / walk */
	bool flying() const { return navMode_ == Nav::Fly; }
	void startOp(Op op);
	bool inOp() const { return op_ != Op::None; }
	struct m3d_view currentView() const; /* logical size aspect */
	bool project(const V3 &p, float &x, float &y) const;
	Ray ray(float x, float y) const;
	std::string opStatus() const;
	QRectF sceneRect() const;       /* where the scene image goes (whole widget) */
	QRectF cameraFrameRect() const; /* camera view: the letterboxed output frame inside sceneRect */
	bool isOrthoAxisView() const { return axisOrtho_; }
	/* render what the viewport shows into a PNG (graphics thread via obs_enter_graphics) */
	bool saveImage(const char *path, uint32_t w, uint32_t h);

	/* test hooks: synthetic input in logical pixels */
	void simKey(int key, Qt::KeyboardModifiers mods = Qt::NoModifier);
	void simMove(float x, float y);
	void simButton(Qt::MouseButton b, bool down, float x, float y, Qt::KeyboardModifiers mods = Qt::NoModifier);
	void simWheel(float x, float y, int delta, Qt::KeyboardModifiers mods = Qt::NoModifier);

signals:
	void statusText(const QString &s);
	void viewChanged();

protected:
	void showEvent(QShowEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void keyReleaseEvent(QKeyEvent *e) override;
	void focusOutEvent(QFocusEvent *e) override;
	bool event(QEvent *e) override;

private:
	Editor *ed_;
	obs_display_t *display_ = nullptr;
	std::mutex mtx_;
	DrawSnapshot snap_;
	/* graphics thread only */
	m3d_renderer *renderer_ = nullptr;
	gs_vertbuffer_t *vb_ = nullptr;
	size_t vbCap_ = 0, lastN_ = 0;
	DrawSnapshot frame_;
	gs_texture_t *lastTex_ = nullptr;
	uint64_t lastRev_ = ~0ull, lastSerial_ = 0, serial_ = 0;
	uint32_t lastW_ = 0, lastH_ = 0;
	bool axisOrtho_ = false;
	V3 gizmoPivot_;
	std::string opInfo_;

	enum class Nav { None, Orbit, Pan, Zoom, Fly, RmbPending, LmbPending, Box, Gizmo };
	Nav navMode_ = Nav::None;
	QPointF last_, press_, mouse_;
	Qt::KeyboardModifiers pressMods_;
	bool fly_[6] = {}; /* w a s d q e */
	bool flyFast_ = false;
	bool flySlow_ = false;
	bool flyModal_ = false; /* Shift+F fly: mouse looks without a button, LMB confirms, RMB/Esc cancels */
	bool flyGrab_ = false;
	V3 flyVel_;             /* damped velocity: right, up, forward (m/s) */
	struct m3d_nav flyNavStart_;
	/* camera navigation (lock camera to view): one undo step per gesture */
	bool camNav_ = false, camNavDirty_ = false;
	m3d_id camNavId_ = 0, camNavLastId_ = 0;
	uint64_t camNavRev_ = 0;
	Quat camRoll_;
	Xf camStart_;
	bool beginCamNav(bool level);
	void applyCamNav();
	void endCamNav(const char *label, const char *key = nullptr);
	void cancelCamNav();
	void endFly(bool cancel);
	void frameBox(const V3 &mn, const V3 &mx);
	QTimer flyTimer_;
	QElapsedTimer flyClock_;

	struct Orig {
		m3d_id id;
		Xf local;
		V3 wpos;
		Quat wrot;
		V3 wscl;
		M4 parentW, parentInv;
		Quat parentRot;
	};
	Op op_ = Op::None;
	int axis_ = -1;          /* -1 free, 0..2 */
	bool plane_ = false;     /* Shift+axis: the two other axes */
	int axisPresses_ = 0;    /* second press switches global/local */
	std::string typed_;
	std::vector<Orig> orig_;
	V3 pivot_;
	QPointF opStart_;
	float opStartAngle_ = 0, opStartDist_ = 1;
	float opAngleAcc_ = 0, opPrevAngle_ = 0;
	bool opGizmo_ = false; /* started by dragging a gizmo handle: release confirms */
	int hover_ = -1;

	void createDisplay();
	static void drawCb(void *p, uint32_t cx, uint32_t cy);
	void draw(uint32_t cx, uint32_t cy, bool forceRender);
	void afterOrbit();
	void drawOverlay(const DrawSnapshot &s, float sx, float sy);
	void buildGizmo(DrawSnapshot &s);
	void buildOpHelpers(DrawSnapshot &s);
	int gizmoHit(float x, float y);
	bool orientation(Quat &q) const; /* gizmo / constraint axes */
	V3 constraintAxis(int a) const;
	void applyOp();
	void confirmOp();
	void cancelOp();
	void flyTick();
	void selectAt(float x, float y, bool extend);
	void boxSelect(const QRectF &r, bool extend);
	float worldPerPixel(const V3 &p) const;
	bool handleKey(int key, Qt::KeyboardModifiers mods, bool keypad, bool autoRepeat);
	void pressAt(Qt::MouseButton b, QPointF pos, Qt::KeyboardModifiers mods);
	void releaseAt(Qt::MouseButton b, QPointF pos, Qt::KeyboardModifiers mods);
	void moveTo(QPointF pos, Qt::KeyboardModifiers mods);
	void wheelAt(int delta, Qt::KeyboardModifiers mods);
	void leaveCameraView();
	void changed();
	bool flyActive() const { return navMode_ == Nav::Fly; }
};

class Outliner : public QTreeWidget {
	Q_OBJECT
public:
	explicit Outliner(Editor *ed, QWidget *parent);
	void refresh();
	void syncSelection();

protected:
	void dropEvent(QDropEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;

private:
	Editor *ed_;
	bool updating_ = false;
	std::string sig_;
};

class PropertiesPanel : public QWidget {
	Q_OBJECT
public:
	explicit PropertiesPanel(Editor *ed, QWidget *parent);
	void refresh(bool force = false);
	void refreshTransform();

private:
	Editor *ed_;
	QTabWidget *tabs_;
	QWidget *objPage_ = nullptr, *dataPage_ = nullptr, *matPage_ = nullptr, *worldPage_ = nullptr;
	QDoubleSpinBox *tf_[9] = {};
	m3d_id shown_ = 0;
	int shownKind_ = -1;
	bool updating_ = false;
	bool worldBuilt_ = false;
	struct Field {
		bool env;
		std::function<void(obs_data_t *)> load;
	};
	std::vector<Field> fields_;
	QVBoxLayout *objLay_ = nullptr, *dataLay_ = nullptr, *matLay_ = nullptr, *worldLay_ = nullptr;
	void clearLayout(QVBoxLayout *l);
	void loadValues();
	friend struct FormBuilder;
	void buildObject(QVBoxLayout *l, const NodeInfo &n);
	void buildData(QVBoxLayout *l, const NodeInfo &n);
	void buildMaterial(QVBoxLayout *l, const NodeInfo &n);
	void buildEffect(QVBoxLayout *l, const NodeInfo &n);
	void buildWorld();
	void writeTransform();
	/* keyframe diamonds next to animatable fields */
	struct KeyField {
		bool env;
		QToolButton *btn;
		m3d_id node;
		std::vector<std::string> paths;
	};
	std::vector<KeyField> keyFields_;
	QWidget *keyRow(QWidget *field, m3d_id node, const std::vector<std::string> &paths, int xfGroup, bool env);
	void updateKeyButtons();
};

/* one editor per 3D scene source */
class Editor : public QObject {
	Q_OBJECT
public:
	explicit Editor(obs_source_t *src);
	~Editor() override;
	Doc doc;
	Undo undo;
	std::set<m3d_id> selection;
	m3d_id active = 0;
	std::vector<NodeInfo> cache;
	uint64_t cacheRev = ~0ull;
	bool snapping = false;
	bool localOrientation = false;
	GizmoMode gizmo = GizmoMode::Move;
	Viewport *viewport = nullptr;
	V3 cursor; /* 3D cursor: new objects go here */

	const NodeInfo *find(m3d_id id) const;
	void select(m3d_id id, bool extend = false);
	void setSelection(const std::set<m3d_id> &ids, m3d_id act);
	void clearSelection();
	bool isLocked(m3d_id id) const;
	/* record an undo step after an edit, notify widgets */
	void commit(const std::string &label, const std::string &key = {});
	void doUndo();
	void doRedo();
	void refreshCache(bool force = false);
	/* selection without nodes whose ancestor is also selected (for transforms) */
	std::vector<m3d_id> topSelection() const;

	m3d_id addPrimitive(int prim);
	m3d_id addEffect(const char *preset);
	void setEffectSelected(const char *preset); /* turn selected meshes into an effect ("none" = solid again) */
	m3d_id addLight(int type);
	m3d_id addCamera();
	m3d_id addEmpty();
	m3d_id addLayer(const char *sourceName);
	void addLayerDialog(QWidget *parent);
	void importModelDialog(QWidget *parent);
	m3d_id importModel(const char *path);
	void centerWhenLoaded(m3d_id id, int tries);
	void duplicateSelected();
	void deleteSelected();
	void hideSelected(bool unselected = false);
	void unhideAll();
	void groupSelected();
	void setActiveCamera(m3d_id id);
	void startPolling(bool on);
	void addSourceMenu(class QMenu *m);
	bool hasLiveContent() const { return live_; }
	void populateAddMenu(class QMenu *m, QWidget *parent);
	void populateObjectMenu(class QMenu *m, QWidget *parent);

	/* ---- keyframe animation (ed-anim.cpp). Time in seconds; keys land on whole frames. ---- */
	bool autoKey = false; /* transform edits record keys (and edits of already animated properties) */
	float animTime() const;
	float animFps() const;
	bool animPlaying() const;
	void setAnimTime(float t); /* scrub: poses the scene, no undo step */
	void setPlaying(bool on);
	void togglePlay();
	void stepFrames(int n);
	void jumpToKey(int dir);      /* next (+1) / previous (-1) key of the selection (everything when none) */
	void jumpToEdge(bool end);
	void insertKeys(int what);    /* M3D_KEY_* on the selected objects at the current frame */
	void deleteKeysAtCurrent();   /* selected objects, current frame */
	void clearKeys();             /* selected objects: every keyframe */
	/* properties panel diamonds: toggle the key of these paths at the current frame (xfGroup: M3D_KEY_* to key
	 * a whole transform group with rotation unwrapping) */
	void toggleKey(m3d_id node, const std::vector<std::string> &paths, int xfGroup);
	int keyState(m3d_id node, const std::vector<std::string> &paths) const; /* 0 none, 1 animated, 2 key here */
	std::vector<float> keyTimes(const std::vector<m3d_id> &nodes, bool all) const;
	void snapshotPose(); /* reference pose for auto key */
	void commitAnim(const std::string &label, const std::string &key = {}); /* undo step without auto key */

signals:
	void sceneChanged();
	void selectionChanged();
	void undoChanged();
	void statusMessage(const QString &s);

private:
	QTimer poll_;
	bool live_ = false;
	QString lastDir_;
	m3d_id placeNew(m3d_id id, const char *label);
	std::map<m3d_id, Xf> pose_;
	bool keying_ = false; /* inside an animation command: no auto key */
	void autoKeyChanges();
	void restoreClock(float t, bool playing);
};

class StudioWindow : public QMainWindow {
	Q_OBJECT
public:
	explicit StudioWindow(obs_source_t *src);
	~StudioWindow() override;
	Editor *editor() const { return ed_.get(); }
	obs_source_t *source() const { return ed_->doc.source(); }
	Viewport *viewport() const { return vp_; }
	Outliner *outliner() const { return outliner_; }

protected:
	void closeEvent(QCloseEvent *e) override;
	void showEvent(QShowEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	void changeEvent(QEvent *e) override;

private:
	std::unique_ptr<Editor> ed_;
	Viewport *vp_ = nullptr;
	Outliner *outliner_ = nullptr;
	PropertiesPanel *props_ = nullptr;
	QLabel *status_ = nullptr, *viewLabel_ = nullptr;
	QDockWidget *timelineDock_ = nullptr;
	QToolButton *modeBtns_[4] = {};
	QToolButton *camBtn_ = nullptr, *renderBtn_ = nullptr, *snapBtn_ = nullptr, *localBtn_ = nullptr,
		    *orthoBtn_ = nullptr, *lockBtn_ = nullptr;
	class QAction *undoAct_ = nullptr, *redoAct_ = nullptr, *mmbAct_ = nullptr, *autoPerspAct_ = nullptr,
		      *lockAct_ = nullptr;
	QString filePath_;
	void buildMenus();
	void buildHeader();
	void syncHeader();
	void saveState_();
	void restoreState_();
	void fileNew();
	void fileOpen();
	void fileSave(bool as);
};

const std::vector<std::pair<const char *, const char *>> &FxPresetOptions(); /* fx preset key, label key */
QDockWidget *CreateTimelineDock(QMainWindow *w, Editor *ed); /* ed-timeline.cpp */
const char *T(const char *key); /* UI string (locale or built-in English) */
StudioWindow *OpenStudio(obs_source_t *src); /* nullptr: selected or first 3D scene, creates one if none */
void CollectVideoSources(std::vector<std::string> &out, obs_source_t *self);
StudioWindow *FindStudio(obs_source_t *src);
void CloseAllStudios();

} // namespace ed
