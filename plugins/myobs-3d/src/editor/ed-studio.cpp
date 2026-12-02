/* myobs 3D Studio window (standalone top-level app window), module hooks, the main-preview
 * camera navigation proc and the MYOBS_3D_STUDIO_TEST hook. */
#include "ed-editor.hpp"
#include "ed-materials.hpp"
#include "editor.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDockWidget>
#include <QFileDialog>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QScreen>
#include <QSettings>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>
#include <QTimer>
#include <QDir>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <map>

namespace ed {

static std::vector<QPointer<StudioWindow>> g_windows;

/* ------------------------------------------------------------------ window */

void AddImportOptionsMenu(QMenu *m); /* ed-editor.cpp: Import Cameras / Set Imported Camera Active */

static QString settingsPath()
{
	char *p = obs_module_config_path("studio.ini");
	QString s = QString::fromUtf8(p ? p : "studio.ini");
	bfree(p);
	return s;
}

StudioWindow::StudioWindow(obs_source_t *src) : QMainWindow(nullptr)
{
	/* standalone app window: no parent, own taskbar entry, independent of the OBS main window */
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowFlag(Qt::Window, true);
	setObjectName("myobs3DStudio");
	ed_ = std::make_unique<Editor>(src);
	setWindowTitle(QString("%1 - %2").arg(QString::fromUtf8(T("Studio.Title")), QString::fromUtf8(obs_source_get_name(src))));
	resize(1500, 900);
	setDockNestingEnabled(true);

	vp_ = new Viewport(ed_.get(), this);
	ed_->viewport = vp_;
	setCentralWidget(vp_);

	auto *outDock = new QDockWidget(T("Studio.Outliner"), this);
	outDock->setObjectName("studioOutliner");
	outDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
			     QDockWidget::DockWidgetClosable); /* View > Windows reopens it */
	outliner_ = new Outliner(ed_.get(), outDock);
	outDock->setWidget(outliner_);
	addDockWidget(Qt::RightDockWidgetArea, outDock);

	auto *propDock = new QDockWidget(T("Studio.TabObject"), this);
	propDock->setWindowTitle(QString::fromUtf8("Properties"));
	propDock->setObjectName("studioProperties");
	propDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
			      QDockWidget::DockWidgetClosable);
	props_ = new PropertiesPanel(ed_.get(), propDock);
	props_->setMinimumWidth(330);
	propDock->setWidget(props_);
	addDockWidget(Qt::RightDockWidgetArea, propDock);
	splitDockWidget(outDock, propDock, Qt::Vertical);
	resizeDocks({outDock, propDock}, {260, 600}, Qt::Vertical);
	resizeDocks({outDock}, {380}, Qt::Horizontal);
	CreateMaterialsDock(this, ed_.get(), outDock, vp_, outliner_); /* shared materials, Ctrl+L, drops */
	timelineDock_ = CreateTimelineDock(this, ed_.get()); /* keyframes, playback */
	resizeDocks({timelineDock_}, {170}, Qt::Vertical);

	status_ = new QLabel(this);
	status_->setTextInteractionFlags(Qt::NoTextInteraction);
	statusBar()->addWidget(status_, 1);
	viewLabel_ = new QLabel(this);
	statusBar()->addPermanentWidget(viewLabel_);

	buildMenus();
	buildHeader();

	connect(vp_, &Viewport::statusText, this, [this](const QString &s) { status_->setText(s); });
	connect(ed_.get(), &Editor::statusMessage, this, [this](const QString &s) { status_->setText(s); });
	connect(vp_, &Viewport::viewChanged, this, &StudioWindow::syncHeader);
	connect(ed_.get(), &Editor::undoChanged, this, &StudioWindow::syncHeader);
	connect(ed_.get(), &Editor::selectionChanged, this, [this]() {
		vp_->rebuild();
		syncHeader();
	});
	connect(ed_.get(), &Editor::sceneChanged, this, [this]() {
		if (!vp_->inOp())
			vp_->rebuild();
		/* the source was deleted in OBS: close */
		if (obs_source_removed(source()))
			QTimer::singleShot(0, this, &QWidget::close);
	});
	restoreState_();
	vp_->frameAll();
	syncHeader();
	blog(LOG_INFO, "[myobs-3d] 3D Studio opened for '%s'", obs_source_get_name(src));
}

StudioWindow::~StudioWindow()
{
	if (vp_)
		vp_->destroyDisplay();
}

void StudioWindow::closeEvent(QCloseEvent *e)
{
	saveState_();
	if (vp_)
		vp_->destroyDisplay();
	ed_->doc.store();
	QMainWindow::closeEvent(e);
}

void StudioWindow::showEvent(QShowEvent *e)
{
	QMainWindow::showEvent(e);
	ed_->startPolling(true);
}

void StudioWindow::hideEvent(QHideEvent *e)
{
	QMainWindow::hideEvent(e);
	ed_->startPolling(false); /* gaming rule: nothing runs while hidden */
}

void StudioWindow::changeEvent(QEvent *e)
{
	QMainWindow::changeEvent(e);
	if (e->type() == QEvent::WindowStateChange)
		ed_->startPolling(!isMinimized());
}

void StudioWindow::saveState_()
{
	QSettings s(settingsPath(), QSettings::IniFormat);
	s.setValue("geometry", saveGeometry());
	s.setValue("state", saveState());
	s.setValue("emulateMMB", vp_->emulateMMB);
	s.setValue("autoPersp", vp_->autoPersp);
	s.setValue("lockCameraToView", vp_->lockCameraToView);
	s.setValue("lastFile", filePath_);
}

void StudioWindow::restoreState_()
{
	QSettings s(settingsPath(), QSettings::IniFormat);
	QByteArray g = s.value("geometry").toByteArray();
	if (!g.isEmpty())
		restoreGeometry(g);
	QByteArray st = s.value("state").toByteArray();
	if (!st.isEmpty())
		restoreState(st);
	vp_->emulateMMB = s.value("emulateMMB", false).toBool();
	vp_->autoPersp = s.value("autoPersp", true).toBool();
	vp_->lockCameraToView = s.value("lockCameraToView", true).toBool();
	if (lockAct_)
		lockAct_->setChecked(vp_->lockCameraToView);
	filePath_ = s.value("lastFile").toString();
	if (mmbAct_)
		mmbAct_->setChecked(vp_->emulateMMB);
	if (autoPerspAct_)
		autoPerspAct_->setChecked(vp_->autoPersp);
}

void StudioWindow::fileNew()
{
	if (QMessageBox::question(this, T("Studio.Title"), "Clear the whole 3D scene? (Ctrl+Z undoes it)") !=
	    QMessageBox::Yes)
		return;
	{
		Lock l(ed_->doc.scene());
		m3d_scene_clear(ed_->doc.scene());
	}
	ed_->clearSelection();
	ed_->commit("New Scene");
	vp_->frameAll();
}

void StudioWindow::fileOpen()
{
	QString f = QFileDialog::getOpenFileName(this, "Open 3D scene", filePath_, "myobs 3D scene (*.m3d *.json);;All files (*.*)");
	if (f.isEmpty())
		return;
	QFile file(f);
	if (!file.open(QIODevice::ReadOnly)) {
		status_->setText("Could not open " + f);
		return;
	}
	QByteArray data = file.readAll();
	if (!m3d_scene_from_json(ed_->doc.scene(), data.constData())) {
		status_->setText("Not a 3D scene file: " + f);
		return;
	}
	filePath_ = f;
	ed_->clearSelection();
	ed_->commit("Open Scene");
	vp_->frameAll();
	status_->setText("Opened " + f);
}

void StudioWindow::fileSave(bool as)
{
	QString f = filePath_;
	if (as || f.isEmpty())
		f = QFileDialog::getSaveFileName(this, "Save 3D scene", filePath_, "myobs 3D scene (*.m3d)");
	if (f.isEmpty())
		return;
	std::string json = ed_->doc.serialize();
	QFile file(f);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
	    file.write(json.data(), (qint64)json.size()) != (qint64)json.size()) {
		status_->setText("Could not write " + f);
		return;
	}
	filePath_ = f;
	ed_->doc.store();
	status_->setText("Saved " + f);
}

void StudioWindow::buildMenus()
{
	Editor *ed = ed_.get();
	Viewport *vp = vp_;
	QMenuBar *mb = menuBar();

	QMenu *file = mb->addMenu("&File");
	file->addAction("New Scene", this, &StudioWindow::fileNew);
	file->addAction("Open...", QKeySequence::Open, this, &StudioWindow::fileOpen);
	file->addAction("Save", QKeySequence::Save, this, [this]() { fileSave(false); });
	file->addAction("Save As...", QKeySequence("Ctrl+Shift+S"), this, [this]() { fileSave(true); });
	file->addSeparator();
	file->addAction(T("Studio.ImportModel"), this, [this]() { ed_->importModelDialog(this); });
	AddImportOptionsMenu(file);
	file->addSeparator();
	file->addAction("Close", QKeySequence("Ctrl+W"), this, &QWidget::close);

	QMenu *edit = mb->addMenu("&Edit");
	undoAct_ = edit->addAction(T("Studio.Undo"), QKeySequence("Ctrl+Z"), ed, &Editor::doUndo);
	redoAct_ = edit->addAction(T("Studio.Redo"), QKeySequence("Ctrl+Shift+Z"), ed, &Editor::doRedo);
	edit->addSeparator();
	edit->addAction(T("Studio.Duplicate"), ed, [ed, vp]() {
		ed->duplicateSelected();
		vp->startOp(Op::Grab);
	});
	edit->addAction(T("Studio.Delete"), ed, &Editor::deleteSelected);
	edit->addSeparator();
	edit->addAction("Select All\tA", ed, [ed]() {
		std::set<m3d_id> all;
		for (auto &n : ed->cache)
			if (n.visible && !n.locked)
				all.insert(n.id);
		ed->setSelection(all, all.empty() ? 0 : *all.begin());
	});
	edit->addAction("Deselect All\tAlt+A", ed, &Editor::clearSelection);

	QMenu *add = mb->addMenu("&Add");
	connect(add, &QMenu::aboutToShow, this, [this, add]() {
		add->clear();
		ed_->populateAddMenu(add, this);
	});

	QMenu *obj = mb->addMenu("&Object");
	connect(obj, &QMenu::aboutToShow, this, [this, obj, vp]() {
		obj->clear();
		obj->addAction("Move\tG", vp, [vp]() { vp->startOp(Op::Grab); });
		obj->addAction("Rotate\tR", vp, [vp]() { vp->startOp(Op::Rotate); });
		obj->addAction("Scale\tS", vp, [vp]() { vp->startOp(Op::Scale); });
		obj->addSeparator();
		ed_->populateObjectMenu(obj, this);
	});

	QMenu *view = mb->addMenu("&View");
	view->addAction(T("Studio.ViewFront"), vp, [vp]() { vp->axisView(M3D_NAV_FRONT); });
	view->addAction(T("Studio.ViewBack"), vp, [vp]() { vp->axisView(M3D_NAV_BACK); });
	view->addAction(T("Studio.ViewRight"), vp, [vp]() { vp->axisView(M3D_NAV_RIGHT); });
	view->addAction(T("Studio.ViewLeft"), vp, [vp]() { vp->axisView(M3D_NAV_LEFT); });
	view->addAction(T("Studio.ViewTop"), vp, [vp]() { vp->axisView(M3D_NAV_TOP); });
	view->addAction(T("Studio.ViewBottom"), vp, [vp]() { vp->axisView(M3D_NAV_BOTTOM); });
	view->addSeparator();
	view->addAction(T("Studio.ViewCamera"), vp, &Viewport::toggleCameraView);
	view->addAction(T("Studio.AlignCamera"), vp, &Viewport::alignCameraToView);
	lockAct_ = view->addAction(T("Studio.LockCamera"));
	lockAct_->setCheckable(true);
	lockAct_->setChecked(vp->lockCameraToView);
	lockAct_->setShortcut(QKeySequence("Ctrl+Alt+L"));
	connect(lockAct_, &QAction::toggled, this, [vp](bool on) { vp->setLockCameraToView(on); });
	view->addAction(T("Studio.FlyMode"), vp, &Viewport::startFlyMode);
	view->addAction(T("Studio.ToggleOrtho"), vp, &Viewport::toggleOrtho);
	view->addSeparator();
	view->addAction(T("Studio.FrameSelected"), vp, &Viewport::frameSelected);
	view->addAction(T("Studio.FrameAll"), vp, &Viewport::frameAll);
	view->addSeparator();
	mmbAct_ = view->addAction(T("Studio.EmulateMMB"));
	mmbAct_->setCheckable(true);
	connect(mmbAct_, &QAction::toggled, this, [vp](bool on) { vp->emulateMMB = on; });
	autoPerspAct_ = view->addAction(T("Studio.AutoPersp"));
	autoPerspAct_->setCheckable(true);
	autoPerspAct_->setChecked(true);
	connect(autoPerspAct_, &QAction::toggled, this, [vp](bool on) { vp->autoPersp = on; });

	/* View > Windows: every panel (and the header bar) can be closed and reopened here. Built on open so docks
	 * added later show up too, and a window hidden through the dock title / right-click menu is never lost. */
	view->addSeparator();
	QMenu *wins = view->addMenu("&Windows");
	connect(wins, &QMenu::aboutToShow, this, [this, wins]() {
		wins->clear();
		QList<QDockWidget *> docks = findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
		for (QDockWidget *d : docks)
			wins->addAction(d->toggleViewAction());
		for (QToolBar *tb : findChildren<QToolBar *>(QString(), Qt::FindDirectChildrenOnly))
			wins->addAction(tb->toggleViewAction());
		wins->addSeparator();
		wins->addAction("Show All Windows", this, [this, docks]() {
			for (QDockWidget *d : docks) {
				d->show();
				d->raise();
			}
			for (QToolBar *tb : findChildren<QToolBar *>(QString(), Qt::FindDirectChildrenOnly))
				tb->show();
		});
		wins->addAction("Close All Windows", this, [docks]() {
			for (QDockWidget *d : docks)
				d->hide();
		});
	});

	QMenu *anim = mb->addMenu(T("Studio.AnimMenu"));
	anim->addAction(QString(T("Studio.AnimPlay")) + "\tSpace", this, [ed]() { ed->togglePlay(); });
	anim->addAction(QString(T("Studio.AnimToStart")) + "\tShift+Left", this, [ed]() { ed->jumpToEdge(false); });
	anim->addAction(QString(T("Studio.AnimToEnd")) + "\tShift+Right", this, [ed]() { ed->jumpToEdge(true); });
	anim->addAction(QString(T("Studio.AnimPrevFrame")) + "\tLeft", this, [ed]() { ed->stepFrames(-1); });
	anim->addAction(QString(T("Studio.AnimNextFrame")) + "\tRight", this, [ed]() { ed->stepFrames(1); });
	anim->addAction(QString(T("Studio.AnimPrevKey")) + "\tDown", this, [ed]() { ed->jumpToKey(-1); });
	anim->addAction(QString(T("Studio.AnimNextKey")) + "\tUp", this, [ed]() { ed->jumpToKey(1); });
	anim->addSeparator();
	anim->addAction(QString(T("Studio.AnimKeyLocRotScale")) + "\tI", this, [ed]() { ed->insertKeys(M3D_KEY_TRANSFORM); });
	anim->addAction(T("Studio.AnimKeyLoc"), this, [ed]() { ed->insertKeys(M3D_KEY_LOC); });
	anim->addAction(T("Studio.AnimKeyRot"), this, [ed]() { ed->insertKeys(M3D_KEY_ROT); });
	anim->addAction(T("Studio.AnimKeyScale"), this, [ed]() { ed->insertKeys(M3D_KEY_SCALE); });
	anim->addAction(QString(T("Studio.AnimDeleteAtPlayhead")) + "\tAlt+I", this, [ed]() { ed->deleteKeysAtCurrent(); });
	anim->addAction(T("Studio.AnimClear"), this, [ed]() { ed->clearKeys(); });
	anim->addSeparator();
	QAction *autoKeyAct = anim->addAction(T("Studio.AnimAutoKey"));
	autoKeyAct->setCheckable(true);
	connect(anim, &QMenu::aboutToShow, this, [ed, autoKeyAct]() { autoKeyAct->setChecked(ed->autoKey); });
	connect(autoKeyAct, &QAction::toggled, this, [ed](bool on) { ed->autoKey = on; });
	anim->addAction(timelineDock_->toggleViewAction());

	QMenu *help = mb->addMenu("&Help");
	help->addAction(T("Studio.Help"), this,
			[this]() { QMessageBox::information(this, T("Studio.Help"), T("Studio.HelpText")); });
}

static QToolButton *toolBtn(QToolBar *tb, const QString &text, const QString &tip, bool checkable)
{
	auto *b = new QToolButton(tb);
	b->setText(text);
	b->setToolTip(tip);
	b->setCheckable(checkable);
	b->setToolButtonStyle(Qt::ToolButtonTextOnly);
	tb->addWidget(b);
	return b;
}

void StudioWindow::buildHeader()
{
	auto *tb = addToolBar("Header");
	tb->setObjectName("studioHeader");
	tb->setMovable(false);
	Editor *ed = ed_.get();
	Viewport *vp = vp_;

	auto *addBtn = toolBtn(tb, T("Studio.Add"), "Add object (Shift+A)", false);
	addBtn->setPopupMode(QToolButton::InstantPopup);
	auto *addMenu = new QMenu(addBtn);
	connect(addMenu, &QMenu::aboutToShow, this, [this, addMenu]() {
		addMenu->clear();
		ed_->populateAddMenu(addMenu, this);
	});
	addBtn->setMenu(addMenu);
	tb->addSeparator();

	const char *modes[4] = {"Studio.Move", "Studio.RotateTool", "Studio.ScaleTool", "Studio.Select"};
	const char *tips[4] = {"Move gizmo (G)", "Rotate gizmo (R)", "Scale gizmo (S)", "No gizmo"};
	auto *grp = new QActionGroup(this);
	(void)grp;
	for (int i = 0; i < 4; i++) {
		modeBtns_[i] = toolBtn(tb, T(modes[i]), tips[i], true);
		connect(modeBtns_[i], &QToolButton::clicked, this, [this, i]() {
			ed_->gizmo = (GizmoMode)i;
			vp_->rebuild();
			syncHeader();
		});
	}
	tb->addSeparator();
	localBtn_ = toolBtn(tb, T("Studio.Global"), "Transform orientation: global / local", true);
	connect(localBtn_, &QToolButton::toggled, this, [this, ed](bool on) {
		ed->localOrientation = on;
		vp_->rebuild();
		syncHeader();
	});
	snapBtn_ = toolBtn(tb, T("Studio.Snap"), "Snap while transforming (hold Ctrl to invert)", true);
	connect(snapBtn_, &QToolButton::toggled, this, [ed](bool on) { ed->snapping = on; });
	tb->addSeparator();

	auto *viewBtn = toolBtn(tb, T("Studio.View"), "View", false);
	viewBtn->setPopupMode(QToolButton::InstantPopup);
	auto *vm = new QMenu(viewBtn);
	vm->addAction(T("Studio.ViewFront"), vp, [vp]() { vp->axisView(M3D_NAV_FRONT); });
	vm->addAction(T("Studio.ViewRight"), vp, [vp]() { vp->axisView(M3D_NAV_RIGHT); });
	vm->addAction(T("Studio.ViewTop"), vp, [vp]() { vp->axisView(M3D_NAV_TOP); });
	vm->addAction(T("Studio.ViewBack"), vp, [vp]() { vp->axisView(M3D_NAV_BACK); });
	vm->addAction(T("Studio.ViewLeft"), vp, [vp]() { vp->axisView(M3D_NAV_LEFT); });
	vm->addAction(T("Studio.ViewBottom"), vp, [vp]() { vp->axisView(M3D_NAV_BOTTOM); });
	vm->addSeparator();
	vm->addAction(T("Studio.FrameSelected"), vp, &Viewport::frameSelected);
	vm->addAction(T("Studio.FrameAll"), vp, &Viewport::frameAll);
	vm->addAction(T("Studio.AlignCamera"), vp, &Viewport::alignCameraToView);
	viewBtn->setMenu(vm);
	orthoBtn_ = toolBtn(tb, T("Studio.Perspective"), "Perspective / orthographic (Numpad 5)", false);
	connect(orthoBtn_, &QToolButton::clicked, vp, &Viewport::toggleOrtho);
	camBtn_ = toolBtn(tb, T("Studio.CameraView"), "Look through the active camera (Numpad 0)", true);
	connect(camBtn_, &QToolButton::clicked, vp, [vp]() { vp->toggleCameraView(); });
	lockBtn_ = toolBtn(tb, T("Studio.LockCameraShort"),
			   "Lock camera to view: in camera view, orbit / pan / dolly / fly move the active camera (Ctrl+Alt+L)",
			   true);
	connect(lockBtn_, &QToolButton::toggled, this, [this](bool on) {
		if (lockAct_ && lockAct_->isChecked() != on)
			lockAct_->setChecked(on);
		else
			vp_->setLockCameraToView(on);
	});
	renderBtn_ = toolBtn(tb, T("Studio.RenderPreview"), "Render preview: final image, no overlays", true);
	connect(renderBtn_, &QToolButton::toggled, this, [this](bool on) {
		vp_->renderPreview = on;
		vp_->rebuild();
	});
	tb->addSeparator();
	auto *u = toolBtn(tb, QString::fromUtf8("\u21B6"), "Undo (Ctrl+Z)", false);
	connect(u, &QToolButton::clicked, ed, &Editor::doUndo);
	auto *r = toolBtn(tb, QString::fromUtf8("\u21B7"), "Redo (Ctrl+Shift+Z)", false);
	connect(r, &QToolButton::clicked, ed, &Editor::doRedo);
	auto *spacer = new QWidget(tb);
	spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	tb->addWidget(spacer);
	auto *helpBtn = toolBtn(tb, "?", T("Studio.HelpText"), false);
	connect(helpBtn, &QToolButton::clicked, this,
		[this]() { QMessageBox::information(this, T("Studio.Help"), T("Studio.HelpText")); });
}

void StudioWindow::syncHeader()
{
	for (int i = 0; i < 4; i++)
		if (modeBtns_[i])
			modeBtns_[i]->setChecked((int)ed_->gizmo == i);
	if (localBtn_) {
		QSignalBlocker b(localBtn_);
		localBtn_->setChecked(ed_->localOrientation);
		localBtn_->setText(T(ed_->localOrientation ? "Studio.Local" : "Studio.Global"));
	}
	if (camBtn_)
		camBtn_->setChecked(vp_->cameraView);
	if (lockBtn_) {
		QSignalBlocker b(lockBtn_);
		lockBtn_->setChecked(vp_->lockCameraToView);
	}
	if (lockAct_ && lockAct_->isChecked() != vp_->lockCameraToView) {
		QSignalBlocker b(lockAct_);
		lockAct_->setChecked(vp_->lockCameraToView);
	}
	if (orthoBtn_)
		orthoBtn_->setText(T(vp_->nav.ortho ? "Studio.Ortho" : "Studio.Perspective"));
	if (undoAct_) {
		undoAct_->setEnabled(ed_->undo.canUndo());
		undoAct_->setText(QString("%1 %2").arg(QString::fromUtf8(T("Studio.Undo")), QString::fromStdString(ed_->undo.undoLabel())));
	}
	if (redoAct_) {
		redoAct_->setEnabled(ed_->undo.canRedo());
		redoAct_->setText(QString("%1 %2").arg(QString::fromUtf8(T("Studio.Redo")), QString::fromStdString(ed_->undo.redoLabel())));
	}
	if (viewLabel_) {
		QString v;
		if (vp_->cameraView)
			v = vp_->cameraLocked() ? "Camera Perspective  [Camera locked to view]" : "Camera Perspective";
		else if (vp_->isOrthoAxisView())
			v = "Axis Orthographic";
		else
			v = vp_->nav.ortho ? "User Orthographic" : "User Perspective";
		const NodeInfo *a = ed_->find(ed_->active);
		if (a)
			v += QString("   |   %1 (%2)").arg(QString::fromStdString(a->name), QString::fromUtf8(KindLabel(a->kind, a->sub)));
		v += QString("   |   %1 objects").arg((qulonglong)ed_->cache.size());
		viewLabel_->setText(v);
	}
}

/* ------------------------------------------------------------------ open / find */

StudioWindow *FindStudio(obs_source_t *src)
{
	for (auto &w : g_windows)
		if (w && w->source() == src)
			return w;
	return nullptr;
}

static obs_source_t *findSceneSource()
{
	/* the selected 3D scene item in the current scene, else any 3D scene source (new ref) */
	obs_source_t *found = nullptr;
	obs_source_t *cur = obs_frontend_get_current_scene();
	if (cur) {
		obs_scene_t *sc = obs_scene_from_source(cur);
		struct Ctx {
			obs_source_t *sel = nullptr, *any = nullptr;
		} ctx;
		obs_scene_enum_items(
			sc,
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				auto *c = static_cast<Ctx *>(p);
				obs_source_t *s = obs_sceneitem_get_source(it);
				if (!myobs3d_is_scene_source(s))
					return true;
				if (!c->any)
					c->any = s;
				if (obs_sceneitem_selected(it) && !c->sel)
					c->sel = s;
				return true;
			},
			&ctx);
		obs_source_t *pick = ctx.sel ? ctx.sel : ctx.any;
		if (pick)
			found = obs_source_get_ref(pick);
		obs_source_release(cur);
	}
	if (!found) {
		obs_enum_sources(
			[](void *p, obs_source_t *s) {
				if (myobs3d_is_scene_source(s)) {
					*static_cast<obs_source_t **>(p) = obs_source_get_ref(s);
					return false;
				}
				return true;
			},
			&found);
	}
	return found;
}

StudioWindow *OpenStudio(obs_source_t *src)
{
	obs_source_t *ref = src ? obs_source_get_ref(src) : findSceneSource();
	if (!ref) {
		/* no 3D scene yet: create one in the current scene */
		ref = obs_source_create(MYOBS3D_SOURCE_ID, "3D Scene", nullptr, nullptr);
		obs_source_t *cur = obs_frontend_get_current_scene();
		if (ref && cur)
			obs_scene_add(obs_scene_from_source(cur), ref);
		obs_source_release(cur);
		if (!ref)
			return nullptr;
	}
	if (!myobs3d_is_scene_source(ref)) {
		obs_source_release(ref);
		return nullptr;
	}
	StudioWindow *w = FindStudio(ref);
	if (!w) {
		w = new StudioWindow(ref);
		g_windows.push_back(w);
	}
	obs_source_release(ref);
	w->show();
	if (w->isMinimized())
		w->showNormal();
	w->raise();
	w->activateWindow();
	return w;
}

void CloseAllStudios()
{
	for (auto &w : g_windows)
		if (w) {
			w->viewport()->destroyDisplay();
			delete w.data();
		}
	g_windows.clear();
}

/* ------------------------------------------------------------------ main preview navigation proc */

/* Per-source orbit state for the main preview (Alt + drag over a selected 3D Scene item). */
struct PreviewNav {
	struct m3d_nav nav;
	bool active = false;
};
static std::map<obs_source_t *, PreviewNav> g_pnav;

static m3d_id ensureCamera(m3d_scene *s, float aspect)
{
	Lock l(s);
	if (s->active_camera && m3d_scene_get_node(s, s->active_camera))
		return s->active_camera;
	/* first navigation of a scene without camera: create one at the default view */
	struct m3d_view v;
	m3d_scene_camera_view(s, 0, aspect, &v);
	m3d_id id = m3d_scene_add_camera(s, "Camera", 0);
	m3d_node *n = m3d_scene_get_node(s, id);
	if (n) {
		m3d_transform_from_matrix(&n->local, &v.inv_view);
		vec3_set(&n->local.scale, 1, 1, 1);
		s->active_camera = id;
		m3d_scene_changed(s, M3D_CHANGE_ALL, id);
	}
	return id;
}

static void writeCamera(m3d_scene *s, m3d_id cam, const struct m3d_nav &nav)
{
	struct m3d_transform t;
	m3d_nav_to_transform(&nav, &t);
	Lock l(s);
	m3d_node *n = m3d_scene_get_node(s, cam);
	if (!n)
		return;
	M4 w = trs(toV3(t.pos), toQ(t.rot), toV3(n->local.scale));
	M4 pw;
	if (n->parent) {
		struct matrix4 m;
		m3d_scene_world_matrix(s, n->parent, &m);
		pw = toM4(m);
	}
	M4 loc = inverse(pw) * w;
	V3 p = loc.col(3);
	Quat q = quatFromMatrix(loc);
	n->local.pos = fromV3(p);
	n->local.rot = fromQ(q);
	m3d_scene_changed(s, M3D_CHANGE_NODE, cam);
}

/* bool myobs3d_preview_nav(in ptr source, in string op, in float dx, in float dy, in float dz, in int w, in int h)
 * ops: begin, orbit, pan, zoom (dx = wheel steps), fly_look, fly_move (dx right, dy up, dz forward meters), end */
static void previewNavProc(void *, calldata_t *cd)
{
	obs_source_t *src = (obs_source_t *)calldata_ptr(cd, "source");
	const char *op = calldata_string(cd, "op");
	double dx = 0, dy = 0, dz = 0;
	calldata_get_float(cd, "dx", &dx);
	calldata_get_float(cd, "dy", &dy);
	calldata_get_float(cd, "dz", &dz);
	long long w = 0, h = 0;
	calldata_get_int(cd, "w", &w);
	calldata_get_int(cd, "h", &h);
	calldata_set_bool(cd, "handled", false);
	if (!src || !op || !myobs3d_is_scene_source(src))
		return;
	m3d_scene *s = myobs3d_scene_from_source(src);
	if (!s)
		return;
	uint32_t cx = 0, cy = 0;
	myobs3d_source_size(src, &cx, &cy);
	float aspect = cx && cy ? (float)cx / cy : 16.0f / 9.0f;
	m3d_id cam = ensureCamera(s, aspect);
	PreviewNav &pn = g_pnav[src];
	if (!strcmp(op, "begin") || !pn.active) {
		/* start from the camera, orbit around the point the camera looks at on the ground (or 5 m) */
		Lock l(s);
		struct matrix4 m;
		m3d_scene_world_matrix(s, cam, &m);
		struct m3d_transform t;
		m3d_transform_from_matrix(&t, &m);
		V3 eye = toV3(t.pos);
		V3 fwd = -V3(m.z.x, m.z.y, m.z.z);
		fwd = norm(fwd);
		float focus = 5.0f;
		if (fwd.y < -0.05f && eye.y > 0) {
			float d = -eye.y / fwd.y;
			if (d > 0.3f && d < 200)
				focus = d;
		}
		m3d_nav_from_transform(&pn.nav, &t, focus);
		m3d_node *n = m3d_scene_get_node(s, cam);
		if (n && n->kind == M3D_NODE_CAMERA) {
			pn.nav.fov = n->camera.fov;
			pn.nav.ortho = n->camera.projection == M3D_PROJ_ORTHO;
		}
		pn.active = true;
	}
	bool changed = true;
	if (!strcmp(op, "orbit"))
		m3d_nav_orbit(&pn.nav, (float)dx, (float)dy);
	else if (!strcmp(op, "pan"))
		m3d_nav_pan(&pn.nav, (float)dx, (float)dy, (uint32_t)(h > 0 ? h : (cy ? cy : 1080)));
	else if (!strcmp(op, "zoom"))
		m3d_nav_zoom(&pn.nav, (float)dx);
	else if (!strcmp(op, "fly_look"))
		m3d_nav_fly_look(&pn.nav, (float)dx, (float)dy);
	else if (!strcmp(op, "fly_move"))
		m3d_nav_fly_move(&pn.nav, (float)dx, (float)dy, (float)dz);
	else
		changed = false;
	if (changed)
		writeCamera(s, cam, pn.nav);
	if (!strcmp(op, "end")) {
		pn.active = false;
		myobs3d_source_store(src);
		if (StudioWindow *sw = FindStudio(src))
			QMetaObject::invokeMethod(sw, [sw]() { sw->editor()->commit("Navigate Camera"); }, Qt::QueuedConnection);
	}
	m3d_scene_release(s);
	calldata_set_bool(cd, "handled", true);
}

static void openStudioProc(void *, calldata_t *cd)
{
	obs_source_t *src = (obs_source_t *)calldata_ptr(cd, "source");
	OBSSourceAutoRelease ref = src ? obs_source_get_ref(src) : nullptr;
	OBSSource keep = ref.Get();
	QMetaObject::invokeMethod(qApp, [keep]() { OpenStudio(keep); }, Qt::QueuedConnection);
	calldata_set_bool(cd, "handled", true);
}

static void openStudioCb(obs_source_t *src, void *)
{
	OpenStudio(src);
}

/* ------------------------------------------------------------------ test hook */

static void grabWindow(StudioWindow *w, const std::string &path)
{
	/* Qt widgets via grab(), then the D3D viewport rendered offscreen into its rect */
	QPixmap pm = w->grab();
	QImage img = pm.toImage().convertToFormat(QImage::Format_RGB32);
	Viewport *vp = w->viewport();
	const qreal dpr = pm.devicePixelRatio();
	std::string tmp = path + ".vp.png";
	uint32_t vw = (uint32_t)(vp->width() * dpr), vh = (uint32_t)(vp->height() * dpr);
	if (vp->saveImage(tmp.c_str(), vw, vh)) {
		QImage v(QString::fromStdString(tmp));
		QPainter p(&img);
		QPoint o = vp->mapTo(w, QPoint(0, 0));
		p.drawImage(QPoint((int)(o.x() * dpr), (int)(o.y() * dpr)), v);
		p.end();
		QFile::remove(QString::fromStdString(tmp));
	}
	img.save(QString::fromStdString(path));
	blog(LOG_INFO, "[myobs-3d] test: saved %s", path.c_str());
}

static void saveSourceImage(obs_source_t *src, const std::string &path)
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
		if (src)
			obs_source_video_render(src);
		else
			obs_render_main_texture();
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
		blog(LOG_INFO, "[myobs-3d] test: saved %s (%ux%u)", path.c_str(), w, h);
	}
}

static void logNode(Editor *ed, m3d_id id, const char *what)
{
	Xf x;
	ed->doc.local(id, x);
	struct vec3 e;
	struct quat q = fromQ(x.rot);
	m3d_quat_to_euler(&e, &q);
	blog(LOG_INFO, "[myobs-3d] test: %s: pos %.3f %.3f %.3f rot %.2f %.2f %.2f scale %.3f %.3f %.3f (undo %d/%d)",
	     what, x.pos.x, x.pos.y, x.pos.z, e.x, e.y, e.z, x.scl.x, x.scl.y, x.scl.z, ed->undo.pos(), ed->undo.size());
}

static void runTest(const std::string &dir)
{
	os_mkdirs(dir.c_str());
	StudioWindow *w = OpenStudio(nullptr);
	if (!w) {
		blog(LOG_WARNING, "[myobs-3d] test: could not open the Studio");
		return;
	}
	w->resize(1600, 950);
	w->move(40, 40);
	QPointer<StudioWindow> pw(w);
	auto *steps = new std::vector<std::function<void()>>();
	Editor *ed = w->editor();
	Viewport *vp = w->viewport();
	auto cube = std::make_shared<m3d_id>(0);

	steps->push_back([=]() {
		/* build a scene */
		ed->cursor = V3(0, 0, 0);
		m3d_id ground = ed->addPrimitive(M3D_PRIM_PLANE);
		Xf x;
		ed->doc.local(ground, x);
		x.scl = V3(12, 1, 12);
		ed->doc.setLocal(ground, x);
		ed->cursor = V3(0, 0.5f, 0);
		*cube = ed->addPrimitive(M3D_PRIM_CUBE);
		ed->cursor = V3(-2.2f, 0.5f, 0.3f);
		ed->addPrimitive(M3D_PRIM_SPHERE);
		ed->cursor = V3(2.2f, 0.5f, -0.5f);
		ed->addPrimitive(M3D_PRIM_CYLINDER);
		ed->cursor = V3(-1.2f, 0.5f, -2.2f);
		ed->addPrimitive(M3D_PRIM_CONE);
		ed->cursor = V3(1.5f, 0.25f, 1.8f);
		ed->addPrimitive(M3D_PRIM_TORUS);
		ed->cursor = V3();
		ed->addLight(M3D_LIGHT_DIRECTIONAL);
		ed->addLight(M3D_LIGHT_POINT);
		ed->addLight(M3D_LIGHT_SPOT);
		/* source layer from the first video source */
		std::vector<std::string> names;
		CollectVideoSources(names, ed->doc.source());
		for (auto &n : names) {
			OBSSourceAutoRelease s = obs_get_source_by_name(n.c_str());
			if (s && !obs_scene_from_source(s) && !myobs3d_is_scene_source(s)) {
				ed->cursor = V3(0, 1.6f, -3.5f);
				m3d_id l = ed->addLayer(n.c_str());
				blog(LOG_INFO, "[myobs-3d] test: layer %u from '%s'", l, n.c_str());
				break;
			}
		}
		ed->cursor = V3();
		vp->nav.yaw = 30;
		vp->nav.pitch = 25;
		vp->frameAll();
		/* camera at the editor view, active */
		m3d_id cam = ed->addCamera();
		ed->setActiveCamera(cam);
		ed->commit("Test scene");
		ed->setSelection({*cube}, *cube);
		blog(LOG_INFO, "[myobs-3d] test: scene has %zu nodes", ed->cache.size());
		{
			struct m3d_view v = vp->currentView();
			const struct matrix4 &m = v.view, &p = v.proj;
			blog(LOG_INFO,
			     "[myobs-3d] test: nav target %.2f %.2f %.2f dist %.2f yaw %.1f pitch %.1f fov %.1f eye %.2f %.2f %.2f",
			     vp->nav.target.x, vp->nav.target.y, vp->nav.target.z, vp->nav.distance, vp->nav.yaw,
			     vp->nav.pitch, vp->nav.fov, v.eye.x, v.eye.y, v.eye.z);
			blog(LOG_INFO, "[myobs-3d] test: view x %.3f %.3f %.3f %.3f y %.3f %.3f %.3f %.3f z %.3f %.3f %.3f %.3f t %.3f %.3f %.3f %.3f",
			     m.x.x, m.x.y, m.x.z, m.x.w, m.y.x, m.y.y, m.y.z, m.y.w, m.z.x, m.z.y, m.z.z, m.z.w, m.t.x, m.t.y,
			     m.t.z, m.t.w);
			blog(LOG_INFO, "[myobs-3d] test: proj x %.3f %.3f %.3f %.3f y %.3f %.3f %.3f %.3f z %.3f %.3f %.3f %.3f t %.3f %.3f %.3f %.3f",
			     p.x.x, p.x.y, p.x.z, p.x.w, p.y.x, p.y.y, p.y.z, p.y.w, p.z.x, p.z.y, p.z.z, p.z.w, p.t.x, p.t.y,
			     p.t.z, p.t.w);
			float px, py;
			{
				struct vec3 e;
				m3d_nav_eye(&vp->nav, &e);
				struct m3d_transform t;
				m3d_nav_to_transform(&vp->nav, &t);
				struct matrix4 w;
				m3d_transform_to_matrix(&w, &t);
				blog(LOG_INFO,
				     "[myobs-3d] test: nav_eye %.2f %.2f %.2f rot %.3f %.3f %.3f %.3f world x %.3f %.3f %.3f y %.3f %.3f %.3f z %.3f %.3f %.3f t %.2f %.2f %.2f",
				     e.x, e.y, e.z, t.rot.x, t.rot.y, t.rot.z, t.rot.w, w.x.x, w.x.y, w.x.z, w.y.x, w.y.y, w.y.z,
				     w.z.x, w.z.y, w.z.z, w.t.x, w.t.y, w.t.z);
			}
			bool ok = vp->project(V3(0, 0, 0), px, py);
			bool ok2 = false;
			float qx = 0, qy = 0;
			ok2 = vp->project(V3(0, 1, 0), qx, qy);
			blog(LOG_INFO, "[myobs-3d] test: origin -> %d %.1f %.1f, +Y1 -> %d %.1f %.1f (vp %dx%d)", ok, px, py, ok2, qx,
			     qy, vp->width(), vp->height());
		}
	});
	steps->push_back([=]() { grabWindow(pw, dir + "/studio-1-scene.png"); });
	steps->push_back([=]() {
		/* G X 2 Enter, R Z 45 Enter, S 1.5 Enter with the mouse in the viewport */
		vp->simMove(vp->width() * 0.6f, vp->height() * 0.4f);
		logNode(ed, *cube, "before");
		vp->simKey(Qt::Key_G);
		vp->simKey(Qt::Key_X);
		vp->simKey(Qt::Key_2);
		vp->simKey(Qt::Key_Return);
		logNode(ed, *cube, "after G X 2");
		vp->simKey(Qt::Key_R);
		vp->simKey(Qt::Key_Y);
		vp->simKey(Qt::Key_4);
		vp->simKey(Qt::Key_5);
		vp->simKey(Qt::Key_Return);
		logNode(ed, *cube, "after R Y 45");
		vp->simKey(Qt::Key_S);
		vp->simKey(Qt::Key_1);
		vp->simKey(Qt::Key_Period);
		vp->simKey(Qt::Key_5);
		vp->simKey(Qt::Key_Return);
		logNode(ed, *cube, "after S 1.5");
		/* mouse-driven grab along Z, confirmed with LMB */
		vp->simKey(Qt::Key_G);
		vp->simKey(Qt::Key_Z);
		vp->simMove(vp->width() * 0.6f, vp->height() * 0.55f);
		vp->simButton(Qt::LeftButton, true, vp->width() * 0.6f, vp->height() * 0.55f);
		logNode(ed, *cube, "after mouse G Z");
		/* cancel test: Esc restores */
		vp->simKey(Qt::Key_G);
		vp->simMove(vp->width() * 0.2f, vp->height() * 0.2f);
		vp->simKey(Qt::Key_Escape);
		logNode(ed, *cube, "after G Esc (unchanged)");
		/* gizmo shown in move mode */
		ed->gizmo = GizmoMode::Move;
		vp->rebuild();
	});
	steps->push_back([=]() { grabWindow(pw, dir + "/studio-2-transformed.png"); });
	steps->push_back([=]() {
		ed->doUndo();
		logNode(ed, *cube, "after undo 1 (mouse G undone)");
		ed->doUndo();
		logNode(ed, *cube, "after undo 2 (scale undone)");
		ed->doRedo();
		logNode(ed, *cube, "after redo");
		/* orbit with MMB drag */
		float cx = vp->width() * 0.5f, cy = vp->height() * 0.5f;
		vp->simButton(Qt::MiddleButton, true, cx, cy);
		vp->simMove(cx + 120, cy + 30);
		vp->simButton(Qt::MiddleButton, false, cx + 120, cy + 30);
		blog(LOG_INFO, "[myobs-3d] test: after orbit yaw %.1f pitch %.1f dist %.2f", vp->nav.yaw, vp->nav.pitch,
		     vp->nav.distance);
		ed->gizmo = GizmoMode::Rotate;
		vp->rebuild();
	});
	steps->push_back([=]() { grabWindow(pw, dir + "/studio-3-orbit-rotate-gizmo.png"); });
	steps->push_back([=]() {
		vp->simKey(Qt::Key_7, Qt::KeypadModifier);
		blog(LOG_INFO, "[myobs-3d] test: numpad 7 yaw %.1f pitch %.1f ortho %d", vp->nav.yaw, vp->nav.pitch,
		     (int)vp->nav.ortho);
		ed->gizmo = GizmoMode::Scale;
		vp->rebuild();
	});
	steps->push_back([=]() { grabWindow(pw, dir + "/studio-4-top.png"); });
	steps->push_back([=]() {
		vp->simKey(Qt::Key_1, Qt::KeypadModifier);
		blog(LOG_INFO, "[myobs-3d] test: numpad 1 yaw %.1f pitch %.1f ortho %d", vp->nav.yaw, vp->nav.pitch,
		     (int)vp->nav.ortho);
	});
	steps->push_back([=]() { grabWindow(pw, dir + "/studio-5-front.png"); });
	steps->push_back([=]() {
		vp->simKey(Qt::Key_0, Qt::KeypadModifier);
		blog(LOG_INFO, "[myobs-3d] test: numpad 0 camera view %d", (int)vp->cameraView);
		ed->gizmo = GizmoMode::Move;
		vp->rebuild();
	});
	steps->push_back([=]() { grabWindow(pw, dir + "/studio-6-camera.png"); });
	steps->push_back([=]() {
		saveSourceImage(ed->doc.source(), dir + "/output-3d-source.png");
		/* main preview Alt-navigation path: orbit the active camera through the proc */
		proc_handler_t *ph = obs_get_proc_handler();
		calldata_t cd = {};
		calldata_set_ptr(&cd, "source", ed->doc.source());
		calldata_set_int(&cd, "w", 1280);
		calldata_set_int(&cd, "h", 720);
		auto call = [&](const char *op, double dx, double dy) {
			calldata_set_string(&cd, "op", op);
			calldata_set_float(&cd, "dx", dx);
			calldata_set_float(&cd, "dy", dy);
			calldata_set_float(&cd, "dz", 0);
			proc_handler_call(ph, "myobs3d_preview_nav", &cd);
		};
		call("begin", 0, 0);
		call("orbit", -150, 20);
		call("zoom", 2, 0);
		call("end", 0, 0);
		calldata_free(&cd);
		blog(LOG_INFO, "[myobs-3d] test: preview nav done");
	});
	steps->push_back([=]() {
		saveSourceImage(ed->doc.source(), dir + "/output-3d-source-after-nav.png");
		saveSourceImage(nullptr, dir + "/output-program.png");
		blog(LOG_INFO, "[myobs-3d] test: done");
	});

	/* run one step every 700 ms so the window paints between steps */
	auto idx = std::make_shared<size_t>(0);
	auto *timer = new QTimer(qApp);
	QObject::connect(timer, &QTimer::timeout, timer, [timer, steps, idx, pw]() {
		if (!pw || *idx >= steps->size()) {
			timer->stop();
			timer->deleteLater();
			delete steps;
			return;
		}
		(*steps)[(*idx)++]();
	});
	timer->start(700);
}

/* ------------------------------------------------------------------ module hooks */

static QAction *g_toolsAction = nullptr;
void CamNavTestHook(); /* ed-camnav-test.cpp */
void GlbCamTestHook(); /* ed-glbcam-test.cpp */
void FxTestHook();     /* ed-fx-test.cpp */
void AnimTestHook();   /* ed-anim-test.cpp */
void RamTestHook();    /* ed-ram-test.cpp */

static void frontendEvent(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING: {
		if (!g_toolsAction) {
			g_toolsAction = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(
				(std::string(T("Studio.Menu")) + "...").c_str()));
			if (g_toolsAction) {
				/* Ctrl+K is the myobs command palette */
				g_toolsAction->setShortcut(QKeySequence("Ctrl+Shift+K"));
				g_toolsAction->setShortcutContext(Qt::ApplicationShortcut);
				QObject::connect(g_toolsAction, &QAction::triggered, []() { OpenStudio(nullptr); });
			}
		}
		MaterialsTestHook();
		CamNavTestHook();
		GlbCamTestHook();
		FxTestHook();
		AnimTestHook();
		RamTestHook();
		const char *test = getenv("MYOBS_3D_STUDIO_TEST");
		if (test && *test) {
			std::string dir = test;
			QTimer::singleShot(2500, [dir]() { runTest(dir); });
		}
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_EXIT:
		CloseAllStudios();
		g_pnav.clear();
		break;
	default:
		break;
	}
}

} // namespace ed

extern "C" void m3d_editor_load(void)
{
	myobs3d_set_open_studio_cb(ed::openStudioCb, nullptr);
	proc_handler_t *ph = obs_get_proc_handler();
	proc_handler_add(ph,
			 "void myobs3d_preview_nav(in ptr source, in string op, in float dx, in float dy, in float dz, "
			 "in int w, in int h, out bool handled)",
			 ed::previewNavProc, nullptr);
	proc_handler_add(ph, "void myobs3d_open_studio(in ptr source, out bool handled)", ed::openStudioProc, nullptr);
	obs_frontend_add_event_callback(ed::frontendEvent, nullptr);
}

extern "C" void m3d_editor_unload(void)
{
	obs_frontend_remove_event_callback(ed::frontendEvent, nullptr);
	myobs3d_set_open_studio_cb(nullptr, nullptr);
	ed::CloseAllStudios();
}

