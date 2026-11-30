/* myobs 3D Studio viewport: obs_display with the engine renderer, Blender navigation, gizmos and
 * modal G/R/S transforms. Overlays are built in logical pixels on the Qt thread and drawn on the
 * graphics thread from a snapshot. The scene image is cached and only re-rendered on changes
 * (or every frame while live OBS sources are shown in the scene). */
#include "ed-editor.hpp"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QMenu>
#include <QWindow>
#include <QImage>
#include <QScreen>
#include <cmath>
#include <cstring>
#include <obs-module.h>

namespace ed {

static inline uint32_t rgba(float r, float g, float b, float a = 1.0f)
{
	auto c = [](float v) { return (uint32_t)std::clamp((int)(v * 255.0f + 0.5f), 0, 255); };
	return (c(a) << 24) | (c(b) << 16) | (c(g) << 8) | c(r);
}
static const uint32_t kAxisCol[3] = {rgba(0.93f, 0.22f, 0.29f), rgba(0.53f, 0.84f, 0.10f), rgba(0.18f, 0.52f, 0.96f)};
static const uint32_t kHot = rgba(1.0f, 0.85f, 0.25f);
static const uint32_t kWhite = rgba(1, 1, 1, 0.85f);
static const float kGizmoPx = 90.0f;

/* ------------------------------------------------------------------ setup */

Viewport::Viewport(Editor *ed, QWidget *parent) : QWidget(parent), ed_(ed)
{
	setAttribute(Qt::WA_PaintOnScreen);
	setAttribute(Qt::WA_StaticContents);
	setAttribute(Qt::WA_NoSystemBackground);
	setAttribute(Qt::WA_OpaquePaintEvent);
	setAttribute(Qt::WA_DontCreateNativeAncestors);
	setAttribute(Qt::WA_NativeWindow);
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	setMinimumSize(320, 200);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	m3d_nav_default(&nav);
	flyTimer_.setInterval(16);
	connect(&flyTimer_, &QTimer::timeout, this, &Viewport::flyTick);
}

Viewport::~Viewport()
{
	destroyDisplay();
}

void Viewport::destroyDisplay()
{
	if (display_) {
		obs_display_remove_draw_callback(display_, drawCb, this);
		obs_display_destroy(display_);
		display_ = nullptr;
	}
	if (renderer_ || vb_) {
		obs_enter_graphics();
		if (renderer_)
			m3d_renderer_destroy(renderer_);
		if (vb_)
			gs_vertexbuffer_destroy(vb_);
		obs_leave_graphics();
		renderer_ = nullptr;
		vb_ = nullptr;
		vbCap_ = 0;
	}
}

void Viewport::createDisplay()
{
	if (display_ || !windowHandle() || !isVisible())
		return;
	const qreal r = devicePixelRatioF();
	gs_init_data info = {};
	info.cx = (uint32_t)(width() * r);
	info.cy = (uint32_t)(height() * r);
	info.format = GS_BGRA;
	info.zsformat = GS_ZS_NONE;
#ifdef _WIN32
	info.window.hwnd = (void *)winId();
#else
	return;
#endif
	display_ = obs_display_create(&info, 0xFF1D1D1D);
	if (display_)
		obs_display_add_draw_callback(display_, drawCb, this);
}

void Viewport::showEvent(QShowEvent *e)
{
	QWidget::showEvent(e);
	createDisplay();
	if (display_)
		obs_display_set_enabled(display_, true);
	changed();
}

void Viewport::hideEvent(QHideEvent *e)
{
	QWidget::hideEvent(e);
	if (display_)
		obs_display_set_enabled(display_, false); /* hidden: zero render cost */
}

void Viewport::resizeEvent(QResizeEvent *e)
{
	QWidget::resizeEvent(e);
	if (display_) {
		const qreal r = devicePixelRatioF();
		obs_display_resize(display_, (uint32_t)(width() * r), (uint32_t)(height() * r));
	}
	changed();
}

bool Viewport::event(QEvent *e)
{
	if (e->type() == QEvent::Enter && !hasFocus() && isActiveWindow())
		setFocus(Qt::MouseFocusReason); /* Blender: keys go to the view under the mouse */
	/* Tab would move the focus away */
	if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Tab) {
		keyPressEvent(static_cast<QKeyEvent *>(e));
		return true;
	}
	return QWidget::event(e);
}

/* ------------------------------------------------------------------ views */

QRectF Viewport::sceneRect() const
{
	QRectF full(0, 0, std::max(width(), 1), std::max(height(), 1));
	if (!cameraView)
		return full;
	uint32_t cx = 1920, cy = 1080;
	myobs3d_source_size(ed_->doc.source(), &cx, &cy);
	if (!cx || !cy)
		return full;
	const double m = 24.0;
	double aw = full.width() - 2 * m, ah = full.height() - 2 * m;
	if (aw < 16 || ah < 16)
		return full;
	double s = std::min(aw / cx, ah / cy);
	double w = cx * s, h = cy * s;
	return QRectF((full.width() - w) / 2, (full.height() - h) / 2, w, h);
}

struct m3d_view Viewport::currentView() const
{
	struct m3d_view v;
	memset(&v, 0, sizeof(v));
	QRectF r = sceneRect();
	float aspect = (float)(r.width() / std::max(r.height(), 1.0));
	bool used = false;
	if (cameraView && ed_->doc.scene()) {
		m3d_scene *s = ed_->doc.scene();
		Lock l(s);
		if (s->active_camera && m3d_scene_get_node(s, s->active_camera))
			used = m3d_scene_camera_view(s, 0, aspect, &v);
	}
	if (!used)
		m3d_nav_get_view(&nav, aspect, &v);
	return v;
}

bool Viewport::project(const V3 &p, float &x, float &y) const
{
	struct m3d_view v = currentView();
	QRectF r = sceneRect();
	struct vec3 pp = fromV3(p);
	bool ok = m3d_view_project(&v, (uint32_t)r.width(), (uint32_t)r.height(), &pp, &x, &y);
	x += (float)r.x();
	y += (float)r.y();
	return ok;
}

Ray Viewport::ray(float x, float y) const
{
	struct m3d_view v = currentView();
	QRectF r = sceneRect();
	struct vec3 o, d;
	m3d_view_ray(&v, (uint32_t)r.width(), (uint32_t)r.height(), x - (float)r.x(), y - (float)r.y(), &o, &d);
	return {toV3(o), toV3(d)};
}

float Viewport::worldPerPixel(const V3 &p) const
{
	struct m3d_view v = currentView();
	float h = (float)std::max(sceneRect().height(), 1.0);
	if (v.ortho)
		return 2.0f * v.ortho_size / h;
	V3 fwd = -V3(v.inv_view.z.x, v.inv_view.z.y, v.inv_view.z.z);
	float d = std::max(dot(p - toV3(v.eye), fwd), 0.01f);
	return 2.0f * d * std::tan(rad(v.fov) * 0.5f) / h;
}

void Viewport::changed()
{
	rebuild();
	emit viewChanged();
}

void Viewport::leaveCameraView()
{
	if (!cameraView)
		return;
	struct m3d_view v = currentView();
	cameraView = false;
	/* continue from where the camera was, like Blender */
	struct m3d_transform t;
	m3d_transform_from_matrix(&t, &v.inv_view);
	m3d_nav_from_transform(&nav, &t, std::max(nav.distance, 1.0f));
}

void Viewport::axisView(int preset)
{
	leaveCameraView();
	bool wasAxis = axisOrtho_;
	m3d_nav_preset(&nav, (enum m3d_nav_preset)preset);
	if (autoPersp) {
		if (!wasAxis)
			wasOrthoBeforeAxis = nav.ortho;
		nav.ortho = true;
		axisOrtho_ = true;
	}
	changed();
}

void Viewport::afterOrbit()
{
	if (axisOrtho_ && autoPersp) {
		nav.ortho = wasOrthoBeforeAxis;
		axisOrtho_ = false;
	}
}

void Viewport::orbitStep(float yawDeg, float pitchDeg)
{
	leaveCameraView();
	nav.yaw += yawDeg;
	nav.pitch = std::clamp(nav.pitch + pitchDeg, -90.0f, 90.0f);
	afterOrbit();
	changed();
}

void Viewport::toggleOrtho()
{
	leaveCameraView();
	nav.ortho = !nav.ortho;
	axisOrtho_ = false;
	changed();
}

void Viewport::toggleCameraView()
{
	if (cameraView) {
		leaveCameraView();
		changed();
		return;
	}
	if (!ed_->doc.activeCamera()) {
		for (auto &n : ed_->cache)
			if (n.kind == M3D_NODE_CAMERA) {
				ed_->setActiveCamera(n.id);
				break;
			}
	}
	if (!ed_->doc.activeCamera()) {
		emit statusText(T("Studio.NoCamera"));
		return;
	}
	cameraView = true;
	changed();
}

void Viewport::alignCameraToView()
{
	m3d_id cam = ed_->doc.activeCamera();
	if (!cam) {
		cam = ed_->doc.addCamera(0);
		ed_->setActiveCamera(cam);
	}
	if (!cam)
		return;
	leaveCameraView();
	struct m3d_transform t;
	m3d_nav_to_transform(&nav, &t);
	/* world -> local under the camera's parent */
	M4 w = trs(toV3(t.pos), toQ(t.rot), V3(1, 1, 1));
	M4 pw = ed_->doc.parentWorld(cam);
	M4 loc = inverse(pw) * w;
	Xf x;
	ed_->doc.local(cam, x);
	x.pos = loc.col(3);
	x.rot = quatFromMatrix(loc);
	ed_->doc.setLocal(cam, x);
	cameraView = true;
	ed_->commit("Align Camera to View");
	changed();
}

static bool unionBounds(Editor *ed, const std::vector<m3d_id> &ids, V3 &mn, V3 &mx)
{
	bool any = false;
	for (m3d_id id : ids) {
		V3 a, b;
		if (!ed->doc.bounds(id, a, b)) {
			V3 p = ed->doc.world(id).col(3);
			a = p - V3(0.5f, 0.5f, 0.5f);
			b = p + V3(0.5f, 0.5f, 0.5f);
		}
		if (!any) {
			mn = a;
			mx = b;
			any = true;
		} else {
			mn = {std::min(mn.x, a.x), std::min(mn.y, a.y), std::min(mn.z, a.z)};
			mx = {std::max(mx.x, b.x), std::max(mx.y, b.y), std::max(mx.z, b.z)};
		}
	}
	return any;
}

void Viewport::frameSelected()
{
	std::vector<m3d_id> ids(ed_->selection.begin(), ed_->selection.end());
	V3 mn, mx;
	if (!unionBounds(ed_, ids, mn, mx))
		return frameAll();
	leaveCameraView();
	struct vec3 a = fromV3(mn), b = fromV3(mx);
	m3d_nav_frame(&nav, &a, &b);
	changed();
}

void Viewport::frameAll()
{
	std::vector<m3d_id> ids;
	for (auto &n : ed_->cache)
		if (!n.parent && n.visible)
			ids.push_back(n.id);
	V3 mn(-2, -2, -2), mx(2, 2, 2);
	if (!ids.empty())
		unionBounds(ed_, ids, mn, mx);
	leaveCameraView();
	struct vec3 a = fromV3(mn), b = fromV3(mx);
	m3d_nav_frame(&nav, &a, &b);
	changed();
}

/* ------------------------------------------------------------------ overlay building */

static void addLine(DrawSnapshot &s, float ax, float ay, float bx, float by, uint32_t c, float w)
{
	s.lines.push_back({ax, ay, bx, by, c, w});
}
static void addTri(DrawSnapshot &s, float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c)
{
	OTri t;
	t.x[0] = x0; t.y[0] = y0;
	t.x[1] = x1; t.y[1] = y1;
	t.x[2] = x2; t.y[2] = y2;
	t.color = c;
	s.tris.push_back(t);
}
static void addRect(DrawSnapshot &s, float x, float y, float w, float h, uint32_t c)
{
	addTri(s, x, y, x + w, y, x + w, y + h, c);
	addTri(s, x, y, x + w, y + h, x, y + h, c);
}
static void addCircle2D(DrawSnapshot &s, float cx, float cy, float r, uint32_t c, float w, int seg = 48)
{
	for (int i = 0; i < seg; i++) {
		float a0 = 2 * kPi * i / seg, a1 = 2 * kPi * (i + 1) / seg;
		addLine(s, cx + r * std::cos(a0), cy + r * std::sin(a0), cx + r * std::cos(a1), cy + r * std::sin(a1), c, w);
	}
}

bool Viewport::orientation(Quat &q) const
{
	q = Quat();
	bool local = ed_->localOrientation;
	if (op_ != Op::None && axisPresses_ == 2)
		local = !local;
	if (!local || !ed_->active)
		return false;
	q = quatFromMatrix(ed_->doc.world(ed_->active));
	return true;
}

V3 Viewport::constraintAxis(int a) const
{
	Quat q;
	orientation(q);
	return q.rotate(axisv(a));
}

/* handle ids: 0..2 axes, 3 = free / view (center or outer ring) */
struct GizmoGeom {
	float px, py;
	bool ok;
	float ex[3], ey[3]; /* axis end points */
	bool axisOk[3];
};

static GizmoGeom gizmoGeom(const Viewport *vp, const V3 &pivot, const V3 axes[3], float L)
{
	GizmoGeom g = {};
	g.ok = vp->project(pivot, g.px, g.py);
	for (int i = 0; i < 3; i++) {
		g.axisOk[i] = vp->project(pivot + axes[i] * L, g.ex[i], g.ey[i]);
		/* nearly pointing at the viewer: hide */
		float dx = g.ex[i] - g.px, dy = g.ey[i] - g.py;
		if (dx * dx + dy * dy < 100)
			g.axisOk[i] = false;
	}
	return g;
}

void Viewport::buildGizmo(DrawSnapshot &s)
{
	if (renderPreview || ed_->gizmo == GizmoMode::None || ed_->selection.empty())
		return;
	if (op_ != Op::None && !opGizmo_)
		return;
	std::vector<m3d_id> top = ed_->topSelection();
	if (top.empty())
		return;
	V3 pivot;
	for (m3d_id id : top)
		pivot += ed_->doc.world(id).col(3);
	pivot = pivot / (float)top.size();
	gizmoPivot_ = pivot;
	V3 axes[3] = {constraintAxis(0), constraintAxis(1), constraintAxis(2)};
	float L = worldPerPixel(pivot) * kGizmoPx;
	GizmoGeom g = gizmoGeom(this, pivot, axes, L);
	if (!g.ok)
		return;
	int hot = op_ != Op::None ? (axis_ >= 0 ? axis_ : 3) : hover_;
	if (ed_->gizmo == GizmoMode::Move || ed_->gizmo == GizmoMode::Scale) {
		for (int i = 0; i < 3; i++) {
			if (!g.axisOk[i])
				continue;
			uint32_t c = hot == i ? kHot : kAxisCol[i];
			float dx = g.ex[i] - g.px, dy = g.ey[i] - g.py;
			float l = std::sqrt(dx * dx + dy * dy);
			float ux = dx / l, uy = dy / l;
			float sx = g.px + ux * 14, sy = g.py + uy * 14;
			addLine(s, sx, sy, g.ex[i], g.ey[i], c, 2.5f);
			if (ed_->gizmo == GizmoMode::Move) {
				float bx = g.ex[i], by = g.ey[i];
				float tx = bx + ux * 16, ty = by + uy * 16;
				addTri(s, tx, ty, bx - uy * 6, by + ux * 6, bx + uy * 6, by - ux * 6, c);
			} else {
				addRect(s, g.ex[i] - 5, g.ey[i] - 5, 10, 10, c);
			}
		}
		addCircle2D(s, g.px, g.py, 9, hot == 3 ? kHot : kWhite, 1.5f, 24);
	} else if (ed_->gizmo == GizmoMode::Rotate) {
		for (int i = 0; i < 3; i++) {
			uint32_t c = hot == i ? kHot : kAxisCol[i];
			V3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
			const int seg = 64;
			float lx = 0, ly = 0;
			bool lok = false;
			for (int k = 0; k <= seg; k++) {
				float a = 2 * kPi * k / seg;
				V3 p = pivot + (u * std::cos(a) + v * std::sin(a)) * L;
				float x, y;
				bool ok = project(p, x, y);
				if (ok && lok)
					addLine(s, lx, ly, x, y, c, 2.0f);
				lx = x;
				ly = y;
				lok = ok;
			}
		}
		addCircle2D(s, g.px, g.py, kGizmoPx * 1.25f, hot == 3 ? kHot : kWhite, 1.5f, 64);
	}
}

int Viewport::gizmoHit(float mx, float my)
{
	if (renderPreview || ed_->gizmo == GizmoMode::None || ed_->selection.empty() || ed_->topSelection().empty())
		return -1;
	V3 pivot = gizmoPivot_;
	V3 axes[3] = {constraintAxis(0), constraintAxis(1), constraintAxis(2)};
	float L = worldPerPixel(pivot) * kGizmoPx;
	GizmoGeom g = gizmoGeom(this, pivot, axes, L);
	if (!g.ok)
		return -1;
	auto segDist = [](float px, float py, float ax, float ay, float bx, float by) {
		float dx = bx - ax, dy = by - ay;
		float l2 = dx * dx + dy * dy;
		float t = l2 > 0 ? std::clamp(((px - ax) * dx + (py - ay) * dy) / l2, 0.0f, 1.0f) : 0;
		float qx = ax + dx * t - px, qy = ay + dy * t - py;
		return std::sqrt(qx * qx + qy * qy);
	};
	int best = -1;
	float bestD = 8.0f;
	if (ed_->gizmo == GizmoMode::Move || ed_->gizmo == GizmoMode::Scale) {
		float cd = std::hypot(mx - g.px, my - g.py);
		if (cd < 12)
			return 3;
		for (int i = 0; i < 3; i++) {
			if (!g.axisOk[i])
				continue;
			float dx = g.ex[i] - g.px, dy = g.ey[i] - g.py;
			float l = std::sqrt(dx * dx + dy * dy);
			float tx = g.ex[i] + dx / l * 16, ty = g.ey[i] + dy / l * 16;
			float d = segDist(mx, my, g.px, g.py, tx, ty);
			if (d < bestD) {
				bestD = d;
				best = i;
			}
		}
	} else if (ed_->gizmo == GizmoMode::Rotate) {
		for (int i = 0; i < 3; i++) {
			V3 u = axes[(i + 1) % 3], v = axes[(i + 2) % 3];
			const int seg = 48;
			float lx = 0, ly = 0;
			bool lok = false;
			for (int k = 0; k <= seg; k++) {
				float a = 2 * kPi * k / seg;
				float x, y;
				bool ok = project(pivot + (u * std::cos(a) + v * std::sin(a)) * L, x, y);
				if (ok && lok) {
					float d = segDist(mx, my, lx, ly, x, y);
					if (d < bestD) {
						bestD = d;
						best = i;
					}
				}
				lx = x;
				ly = y;
				lok = ok;
			}
		}
		if (best < 0 && std::fabs(std::hypot(mx - g.px, my - g.py) - kGizmoPx * 1.25f) < 7)
			best = 3;
	}
	return best;
}

void Viewport::buildOpHelpers(DrawSnapshot &s)
{
	if (op_ == Op::None)
		return;
	float px, py;
	if (!project(pivot_, px, py))
		return;
	/* constraint lines through the pivot */
	auto axisLine = [&](int a) {
		V3 d = constraintAxis(a);
		float L = worldPerPixel(pivot_) * 4000.0f;
		float x0, y0, x1, y1;
		bool o0 = project(pivot_ - d * L, x0, y0), o1 = project(pivot_ + d * L, x1, y1);
		if (!o0 || !o1) {
			/* one end behind the camera: use a shorter segment */
			L = worldPerPixel(pivot_) * 400.0f;
			o0 = project(pivot_ - d * L, x0, y0);
			o1 = project(pivot_ + d * L, x1, y1);
		}
		if (o0 && o1)
			addLine(s, x0, y0, x1, y1, kAxisCol[a], 1.5f);
	};
	if (axis_ >= 0) {
		if (plane_) {
			axisLine((axis_ + 1) % 3);
			axisLine((axis_ + 2) % 3);
		} else {
			axisLine(axis_);
		}
	}
	if (op_ == Op::Rotate || op_ == Op::Scale) {
		/* dashed line pivot -> mouse */
		float dx = (float)mouse_.x() - px, dy = (float)mouse_.y() - py;
		float l = std::sqrt(dx * dx + dy * dy);
		for (float t = 0; t < l; t += 12) {
			float t1 = std::min(t + 6, l);
			addLine(s, px + dx * t / l, py + dy * t / l, px + dx * t1 / l, py + dy * t1 / l, kWhite, 1.0f);
		}
	}
	addRect(s, px - 2, py - 2, 4, 4, kWhite);
}

void Viewport::rebuild()
{
	DrawSnapshot s;
	s.view = currentView();
	s.valid = true;
	s.flags = renderPreview ? 0 : (uint32_t)M3D_RENDER_EDITOR;
	if (cameraView && !renderPreview)
		s.flags &= ~(uint32_t)M3D_RENDER_GRID;
	s.selected.assign(ed_->selection.begin(), ed_->selection.end());
	QRectF r = sceneRect();
	s.frameX = (float)r.x();
	s.frameY = (float)r.y();
	s.frameW = (float)r.width();
	s.frameH = (float)r.height();
	s.camFrame = cameraView;
	s.logicalW = (float)std::max(width(), 1);
	s.live = ed_->hasLiveContent();
	s.revision = ed_->doc.revision();
	if (!renderPreview) {
		buildGizmo(s);
		buildOpHelpers(s);
		if (navMode_ == Nav::Box) {
			float x0 = (float)press_.x(), y0 = (float)press_.y(), x1 = (float)mouse_.x(), y1 = (float)mouse_.y();
			uint32_t c = rgba(1, 1, 1, 0.9f);
			addLine(s, x0, y0, x1, y0, c, 1);
			addLine(s, x1, y0, x1, y1, c, 1);
			addLine(s, x1, y1, x0, y1, c, 1);
			addLine(s, x0, y1, x0, y0, c, 1);
			addRect(s, std::min(x0, x1), std::min(y0, y1), std::fabs(x1 - x0), std::fabs(y1 - y0),
				rgba(1, 1, 1, 0.08f));
		}
		if (cameraView) {
			/* camera frame outline */
			uint32_t c = rgba(0.9f, 0.9f, 0.9f, 0.8f);
			float x0 = s.frameX, y0 = s.frameY, x1 = s.frameX + s.frameW, y1 = s.frameY + s.frameH;
			addLine(s, x0, y0, x1, y0, c, 1);
			addLine(s, x1, y0, x1, y1, c, 1);
			addLine(s, x1, y1, x0, y1, c, 1);
			addLine(s, x0, y1, x0, y0, c, 1);
		}
	}
	{
		std::lock_guard<std::mutex> g(mtx_);
		s.serial = ++serial_;
		snap_ = std::move(s);
	}
}

/* ------------------------------------------------------------------ drawing (graphics thread) */

void Viewport::drawCb(void *p, uint32_t cx, uint32_t cy)
{
	static_cast<Viewport *>(p)->draw(cx, cy, false);
}

void Viewport::draw(uint32_t cx, uint32_t cy, bool forceRender)
{
	{
		std::lock_guard<std::mutex> g(mtx_);
		if (!snap_.valid)
			return;
		/* copy reusing capacity: no per-frame allocation once warmed up */
		frame_.view = snap_.view;
		frame_.valid = snap_.valid;
		frame_.flags = snap_.flags;
		frame_.selected.assign(snap_.selected.begin(), snap_.selected.end());
		frame_.lines.assign(snap_.lines.begin(), snap_.lines.end());
		frame_.tris.assign(snap_.tris.begin(), snap_.tris.end());
		frame_.camFrame = snap_.camFrame;
		frame_.frameX = snap_.frameX;
		frame_.frameY = snap_.frameY;
		frame_.frameW = snap_.frameW;
		frame_.frameH = snap_.frameH;
		frame_.logicalW = snap_.logicalW;
		frame_.live = snap_.live;
		frame_.revision = snap_.revision;
		frame_.serial = snap_.serial;
	}
	const DrawSnapshot &s = frame_;
	m3d_scene *scene = ed_->doc.scene();
	if (!scene)
		return;
	float sx = (float)cx / s.logicalW;
	uint32_t rx = (uint32_t)(s.frameX * sx), ry = (uint32_t)(s.frameY * sx);
	uint32_t rw = std::max<uint32_t>((uint32_t)(s.frameW * sx), 1), rh = std::max<uint32_t>((uint32_t)(s.frameH * sx), 1);

	if (!renderer_)
		renderer_ = m3d_renderer_create();
	if (!renderer_)
		return;

	/* re-render the scene only when something changed (gaming rule) */
	uint64_t rev = s.revision;
	{
		Lock l(scene);
		rev = scene->revision;
	}
	bool need = forceRender || !lastTex_ || s.live || rev != lastRev_ || s.serial != lastSerial_ || rw != lastW_ ||
		    rh != lastH_;
	if (need) {
		struct m3d_render_opts o = {};
		o.flags = s.flags;
		o.selected = s.selected.empty() ? nullptr : s.selected.data();
		o.num_selected = s.selected.size();
		lastTex_ = m3d_renderer_render(renderer_, scene, &s.view, rw, rh, &o);
		lastRev_ = rev;
		lastSerial_ = s.serial;
		lastW_ = rw;
		lastH_ = rh;
	}

	gs_viewport_push();
	gs_projection_push();
	if (lastTex_) {
		gs_set_viewport((int)rx, (int)ry, (int)rw, (int)rh);
		gs_ortho(0.0f, (float)rw, 0.0f, (float)rh, -100.0f, 100.0f);
		gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_blend_state_push();
		gs_reset_blend_state();
		gs_enable_blending(false);
		gs_effect_set_texture(gs_effect_get_param_by_name(def, "image"), lastTex_);
		while (gs_effect_loop(def, "Draw"))
			gs_draw_sprite(lastTex_, 0, rw, rh);
		gs_blend_state_pop();
	}
	gs_set_viewport(0, 0, (int)cx, (int)cy);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	drawOverlay(s, sx, sx);
	gs_projection_pop();
	gs_viewport_pop();
}

void Viewport::drawOverlay(const DrawSnapshot &s, float sx, float sy)
{
	size_t need = s.lines.size() * 6 + s.tris.size() * 3;
	if (!need)
		return;
	if (need > vbCap_) {
		if (vb_)
			gs_vertexbuffer_destroy(vb_);
		size_t cap = std::max<size_t>(4096, need * 2);
		struct gs_vb_data *vbd = gs_vbdata_create();
		vbd->num = cap;
		vbd->points = (struct vec3 *)bzalloc(sizeof(struct vec3) * cap);
		vbd->colors = (uint32_t *)bzalloc(sizeof(uint32_t) * cap);
		vb_ = gs_vertexbuffer_create(vbd, GS_DYNAMIC);
		vbCap_ = vb_ ? cap : 0;
		if (!vb_)
			return;
	}
	struct gs_vb_data *d = gs_vertexbuffer_get_data(vb_);
	size_t n = 0;
	auto put = [&](float x, float y, uint32_t c) {
		vec3_set(&d->points[n], x * sx, y * sy, 0.0f);
		d->colors[n] = c;
		n++;
	};
	for (const OLine &l : s.lines) {
		float dx = (l.bx - l.ax) * sx, dy = (l.by - l.ay) * sy;
		float len = std::sqrt(dx * dx + dy * dy);
		if (len < 1e-4f)
			continue;
		float hw = std::max(l.width * sx, 1.0f) * 0.5f;
		float nx = -dy / len * hw / sx, ny = dx / len * hw / sy;
		put(l.ax + nx, l.ay + ny, l.color);
		put(l.bx + nx, l.by + ny, l.color);
		put(l.bx - nx, l.by - ny, l.color);
		put(l.ax + nx, l.ay + ny, l.color);
		put(l.bx - nx, l.by - ny, l.color);
		put(l.ax - nx, l.ay - ny, l.color);
	}
	for (const OTri &t : s.tris)
		for (int k = 0; k < 3; k++)
			put(t.x[k], t.y[k], t.color);
	/* unused tail: degenerate */
	for (size_t i = n; i < vbCap_ && i < lastN_; i++) {
		vec3_zero(&d->points[i]);
		d->colors[i] = 0;
	}
	lastN_ = n;
	gs_vertexbuffer_flush(vb_);

	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	struct vec4 white;
	vec4_set(&white, 1, 1, 1, 1);
	gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &white);
	gs_blend_state_push();
	gs_reset_blend_state();
	gs_enable_blending(true);
	gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
	gs_enable_depth_test(false);
	gs_load_vertexbuffer(vb_);
	gs_load_indexbuffer(nullptr);
	while (gs_effect_loop(solid, "SolidColored"))
		gs_draw(GS_TRIS, 0, (uint32_t)n);
	gs_load_vertexbuffer(nullptr);
	gs_blend_state_pop();
}

bool Viewport::saveImage(const char *path, uint32_t w, uint32_t h)
{
	if (!w || !h) {
		const qreal r = devicePixelRatioF();
		w = (uint32_t)(width() * r);
		h = (uint32_t)(height() * r);
	}
	rebuild();
	QImage img((int)w, (int)h, QImage::Format_ARGB32);
	bool ok = false;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	gs_stagesurf_t *st = gs_stagesurface_create(w, h, GS_BGRA);
	if (tr && st && gs_texrender_begin(tr, w, h)) {
		struct vec4 bg;
		vec4_set(&bg, 0.114f, 0.114f, 0.114f, 1.0f);
		gs_clear(GS_CLEAR_COLOR, &bg, 1.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		gs_set_viewport(0, 0, (int)w, (int)h);
		draw(w, h, true);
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
	if (!ok)
		return false;
	/* alpha from the texture is not meaningful for a screenshot */
	return img.convertToFormat(QImage::Format_RGB32).save(QString::fromUtf8(path));
}

/* ------------------------------------------------------------------ selection */

void Viewport::selectAt(float x, float y, bool extend)
{
	m3d_scene *s = ed_->doc.scene();
	if (!s)
		return;
	struct m3d_view v = currentView();
	QRectF r = sceneRect();
	struct m3d_pick_result res = {};
	bool hit = m3d_scene_pick(s, &v, (uint32_t)r.width(), (uint32_t)r.height(), x - (float)r.x(),
				  y - (float)r.y(), M3D_PICK_ICONS, &res);
	m3d_id id = hit ? res.id : 0;
	if (id && ed_->isLocked(id))
		id = 0;
	if (!id) {
		if (!extend)
			ed_->clearSelection();
		return;
	}
	if (extend) {
		/* Blender: shift-click selects, makes active; on the active one deselects */
		std::set<m3d_id> sel = ed_->selection;
		m3d_id act = id;
		if (sel.count(id) && ed_->active == id) {
			sel.erase(id);
			act = sel.empty() ? 0 : *sel.begin();
		} else {
			sel.insert(id);
		}
		ed_->setSelection(sel, act);
	} else {
		ed_->setSelection({id}, id);
	}
}

void Viewport::boxSelect(const QRectF &r0, bool extend)
{
	QRectF r = r0.normalized();
	std::set<m3d_id> sel = extend ? ed_->selection : std::set<m3d_id>();
	m3d_id act = extend ? ed_->active : 0;
	for (auto &n : ed_->cache) {
		if (!n.visible || n.locked)
			continue;
		V3 mn, mx, c;
		if (ed_->doc.bounds(n.id, mn, mx, false))
			c = (mn + mx) * 0.5f;
		else
			c = ed_->doc.world(n.id).col(3);
		float x, y;
		if (project(c, x, y) && r.contains(x, y)) {
			sel.insert(n.id);
			if (!act)
				act = n.id;
		}
	}
	ed_->setSelection(sel, act);
}

/* ------------------------------------------------------------------ modal transforms */

void Viewport::startOp(Op op)
{
	if (op_ != Op::None)
		cancelOp();
	std::vector<m3d_id> top = ed_->topSelection();
	orig_.clear();
	for (m3d_id id : top) {
		if (ed_->isLocked(id))
			continue;
		Orig o;
		o.id = id;
		ed_->doc.local(id, o.local);
		M4 w = ed_->doc.world(id);
		o.wpos = w.col(3);
		o.wrot = quatFromMatrix(w);
		o.parentW = ed_->doc.parentWorld(id);
		o.parentInv = inverse(o.parentW);
		o.parentRot = quatFromMatrix(o.parentW);
		orig_.push_back(o);
	}
	if (orig_.empty()) {
		emit statusText(T("Studio.NothingSelected"));
		return;
	}
	pivot_ = V3();
	for (auto &o : orig_)
		pivot_ += o.wpos;
	pivot_ = pivot_ / (float)orig_.size();
	op_ = op;
	axis_ = -1;
	plane_ = false;
	axisPresses_ = 0;
	typed_.clear();
	opAngleAcc_ = 0;
	QRectF r = rect();
	if (!r.contains(mouse_))
		mouse_ = r.center();
	opStart_ = mouse_;
	float px, py;
	project(pivot_, px, py);
	float dx = (float)mouse_.x() - px, dy = (float)mouse_.y() - py;
	opStartDist_ = std::max(std::sqrt(dx * dx + dy * dy), 4.0f);
	opPrevAngle_ = opStartAngle_ = std::atan2(dy, dx);
	changed();
	emit statusText(QString::fromStdString(opStatus()));
}

static float parseTyped(const std::string &t, bool &has)
{
	has = false;
	if (t.empty() || t == "-" || t == "." || t == "-.")
		return 0;
	has = true;
	return (float)atof(t.c_str());
}

void Viewport::applyOp()
{
	if (op_ == Op::None)
		return;
	bool snap = ed_->snapping != ((QGuiApplication::keyboardModifiers() & Qt::ControlModifier) != 0);
	bool fine = (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0;
	bool hasTyped;
	float typed = parseTyped(typed_, hasTyped);
	struct m3d_view v = currentView();
	V3 toViewer = V3(v.inv_view.z.x, v.inv_view.z.y, v.inv_view.z.z);
	opInfo_.clear();
	char buf[160];

	if (op_ == Op::Grab) {
		V3 delta;
		if (hasTyped) {
			delta = constraintAxis(axis_ >= 0 ? axis_ : 0) * typed;
			if (plane_)
				delta = V3();
		} else {
			Ray r0 = ray((float)opStart_.x(), (float)opStart_.y());
			Ray r1 = ray((float)mouse_.x(), (float)mouse_.y());
			if (axis_ >= 0 && !plane_) {
				Ray line{pivot_, constraintAxis(axis_)};
				float t0 = rayLineParam(line, r0), t1 = rayLineParam(line, r1);
				float t = t1 - t0;
				if (snap)
					t = std::round(t / (fine ? 0.1f : 1.0f)) * (fine ? 0.1f : 1.0f);
				delta = line.d * t;
			} else {
				V3 n = axis_ >= 0 ? constraintAxis(axis_) : toViewer;
				V3 h0, h1;
				if (rayPlane(r0, pivot_, n, h0) && rayPlane(r1, pivot_, n, h1))
					delta = h1 - h0;
				/* very grazing plane: fall back to screen-space motion */
				if (len(delta) > worldPerPixel(pivot_) * 20000.0f)
					delta = V3();
				if (snap) {
					float inc = fine ? 0.1f : 1.0f;
					Quat q;
					orientation(q);
					V3 ld = q.conj().rotate(delta);
					for (int i = 0; i < 3; i++)
						ld[i] = std::round(ld[i] / inc) * inc;
					delta = q.rotate(ld);
				}
			}
		}
		for (auto &o : orig_) {
			Xf x = o.local;
			x.pos = o.parentInv.point(o.wpos + delta);
			ed_->doc.setLocal(o.id, x);
		}
		snprintf(buf, sizeof(buf), "D: %.3f  %.3f  %.3f  (%.3f m)", delta.x, delta.y, delta.z, len(delta));
		opInfo_ = buf;
	} else if (op_ == Op::Rotate) {
		float px, py;
		project(pivot_, px, py);
		float a = std::atan2((float)mouse_.y() - py, (float)mouse_.x() - px);
		float da = a - opPrevAngle_;
		while (da > kPi)
			da -= 2 * kPi;
		while (da < -kPi)
			da += 2 * kPi;
		opAngleAcc_ += da;
		opPrevAngle_ = a;
		V3 ax = axis_ >= 0 && !plane_ ? constraintAxis(axis_) : toViewer;
		float sign = dot(ax, toViewer) >= 0 ? -1.0f : 1.0f; /* screen y is down */
		float angDeg = deg(opAngleAcc_) * sign;
		if (hasTyped)
			angDeg = typed;
		else if (snap) {
			float inc = fine ? 1.0f : 5.0f;
			angDeg = std::round(angDeg / inc) * inc;
		}
		Quat q = Quat::axisAngle(ax, rad(angDeg));
		for (auto &o : orig_) {
			Xf x = o.local;
			Quat wr = q * o.wrot;
			x.rot = (o.parentRot.conj() * wr).normalized();
			x.pos = o.parentInv.point(pivot_ + q.rotate(o.wpos - pivot_));
			ed_->doc.setLocal(o.id, x);
		}
		snprintf(buf, sizeof(buf), "Rot: %.2f deg", angDeg);
		opInfo_ = buf;
	} else if (op_ == Op::Scale) {
		float px, py;
		project(pivot_, px, py);
		float d = std::hypot((float)mouse_.x() - px, (float)mouse_.y() - py);
		float f = d / opStartDist_;
		if (hasTyped)
			f = typed;
		else if (snap) {
			float inc = fine ? 0.01f : 0.1f;
			f = std::round(f / inc) * inc;
		}
		bool sc[3] = {true, true, true};
		if (axis_ >= 0) {
			for (int i = 0; i < 3; i++)
				sc[i] = plane_ ? (i != axis_) : (i == axis_);
		}
		V3 axes[3] = {constraintAxis(0), constraintAxis(1), constraintAxis(2)};
		for (auto &o : orig_) {
			Xf x = o.local;
			V3 off = o.wpos - pivot_;
			V3 noff = off;
			for (int i = 0; i < 3; i++)
				if (sc[i])
					noff += axes[i] * (dot(off, axes[i]) * (f - 1.0f));
			x.pos = o.parentInv.point(pivot_ + noff);
			if (axis_ < 0) {
				x.scl = o.local.scl * f;
			} else {
				/* map each scaled constraint axis onto the closest local object axis */
				for (int i = 0; i < 3; i++) {
					if (!sc[i])
						continue;
					int best = 0;
					float bd = -1;
					for (int j = 0; j < 3; j++) {
						float dd = std::fabs(dot(o.wrot.rotate(axisv(j)), axes[i]));
						if (dd > bd) {
							bd = dd;
							best = j;
						}
					}
					x.scl[best] = o.local.scl[best] * f;
				}
			}
			ed_->doc.setLocal(o.id, x);
		}
		snprintf(buf, sizeof(buf), "Scale: %.3f", f);
		opInfo_ = buf;
	}
	rebuild();
	emit statusText(QString::fromStdString(opStatus()));
}

std::string Viewport::opStatus() const
{
	if (op_ == Op::None)
		return {};
	std::string s = op_ == Op::Grab ? "Move" : (op_ == Op::Rotate ? "Rotate" : "Scale");
	if (axis_ >= 0) {
		const char *n = "XYZ";
		s += plane_ ? " (plane, locks " : " along ";
		s += n[axis_];
		s += axisPresses_ == 2 ? (ed_->localOrientation ? " global" : " local")
				       : (ed_->localOrientation ? " local" : " global");
		if (plane_)
			s += ")";
	}
	s += "   " + opInfo_;
	if (!typed_.empty())
		s += "   [" + typed_ + "]";
	s += "   |  X/Y/Z axis, Shift+X/Y/Z plane, type a value, Ctrl snap, Enter/LMB confirm, Esc/RMB cancel";
	return s;
}

void Viewport::confirmOp()
{
	if (op_ == Op::None)
		return;
	Op op = op_;
	op_ = Op::None;
	opGizmo_ = false;
	ed_->commit(op == Op::Grab ? "Move" : (op == Op::Rotate ? "Rotate" : "Scale"));
	emit statusText(QString());
	changed();
}

void Viewport::cancelOp()
{
	if (op_ == Op::None)
		return;
	for (auto &o : orig_)
		ed_->doc.setLocal(o.id, o.local);
	op_ = Op::None;
	opGizmo_ = false;
	emit statusText(T("Studio.Cancelled"));
	changed();
}

/* ------------------------------------------------------------------ input */

void Viewport::pressAt(Qt::MouseButton b, QPointF pos, Qt::KeyboardModifiers mods)
{
	mouse_ = last_ = pos;
	if (op_ != Op::None) {
		if (b == Qt::LeftButton)
			confirmOp();
		else if (b == Qt::RightButton)
			cancelOp();
		return;
	}
	if (navMode_ == Nav::Fly || navMode_ == Nav::RmbPending) {
		if (b == Qt::LeftButton) {
			/* LMB while flying: stop flying (keep the view) */
			navMode_ = Nav::None;
			flyTimer_.stop();
		}
		return;
	}
	press_ = pos;
	pressMods_ = mods;
	bool mmb = b == Qt::MiddleButton || (b == Qt::LeftButton && emulateMMB && (mods & Qt::AltModifier));
	if (mmb) {
		if (mods & Qt::ShiftModifier)
			navMode_ = Nav::Pan;
		else if (mods & Qt::ControlModifier)
			navMode_ = Nav::Zoom;
		else
			navMode_ = Nav::Orbit;
		return;
	}
	if (b == Qt::RightButton) {
		navMode_ = Nav::RmbPending;
		for (bool &k : fly_)
			k = false;
		return;
	}
	if (b == Qt::LeftButton) {
		int h = gizmoHit((float)pos.x(), (float)pos.y());
		if (h >= 0) {
			Op op = ed_->gizmo == GizmoMode::Rotate ? Op::Rotate
							     : (ed_->gizmo == GizmoMode::Scale ? Op::Scale : Op::Grab);
			startOp(op);
			if (op_ != Op::None) {
				opGizmo_ = true;
				axis_ = h < 3 ? h : -1;
				navMode_ = Nav::Gizmo;
				changed();
			}
			return;
		}
		navMode_ = Nav::LmbPending;
	}
}

void Viewport::releaseAt(Qt::MouseButton b, QPointF pos, Qt::KeyboardModifiers mods)
{
	mouse_ = pos;
	switch (navMode_) {
	case Nav::Gizmo:
		if (b == Qt::LeftButton) {
			navMode_ = Nav::None;
			confirmOp();
		}
		return;
	case Nav::LmbPending:
		if (b == Qt::LeftButton) {
			navMode_ = Nav::None;
			selectAt((float)pos.x(), (float)pos.y(), (mods & Qt::ShiftModifier) != 0);
		}
		return;
	case Nav::Box:
		if (b == Qt::LeftButton) {
			navMode_ = Nav::None;
			boxSelect(QRectF(press_, pos), (mods & Qt::ShiftModifier) != 0);
			changed();
		}
		return;
	case Nav::RmbPending:
		if (b == Qt::RightButton) {
			navMode_ = Nav::None;
			QMenu menu(this);
			ed_->populateObjectMenu(&menu, this);
			menu.exec(mapToGlobal(pos.toPoint()));
		}
		return;
	case Nav::Fly:
		if (b == Qt::RightButton) {
			navMode_ = Nav::None;
			flyTimer_.stop();
			unsetCursor();
		}
		return;
	case Nav::Orbit:
	case Nav::Pan:
	case Nav::Zoom:
		if (b == Qt::MiddleButton || b == Qt::LeftButton)
			navMode_ = Nav::None;
		return;
	default:
		return;
	}
}

void Viewport::moveTo(QPointF pos, Qt::KeyboardModifiers mods)
{
	(void)mods;
	float dx = (float)(pos.x() - last_.x()), dy = (float)(pos.y() - last_.y());
	last_ = mouse_ = pos;
	if (op_ != Op::None) {
		applyOp();
		return;
	}
	switch (navMode_) {
	case Nav::Orbit:
		leaveCameraView();
		m3d_nav_orbit(&nav, dx, dy);
		afterOrbit();
		changed();
		return;
	case Nav::Pan:
		leaveCameraView();
		m3d_nav_pan(&nav, dx, dy, (uint32_t)std::max(height(), 1));
		changed();
		return;
	case Nav::Zoom:
		leaveCameraView();
		m3d_nav_zoom(&nav, -dy / 25.0f);
		changed();
		return;
	case Nav::RmbPending:
		if (std::hypot(pos.x() - press_.x(), pos.y() - press_.y()) > 4) {
			leaveCameraView();
			navMode_ = Nav::Fly;
			flyClock_.restart();
			flyTimer_.start();
			setCursor(Qt::CrossCursor);
		}
		return;
	case Nav::Fly:
		m3d_nav_fly_look(&nav, dx, dy);
		changed();
		return;
	case Nav::LmbPending:
		if (std::hypot(pos.x() - press_.x(), pos.y() - press_.y()) > 5)
			navMode_ = Nav::Box;
		return;
	case Nav::Box:
		rebuild();
		return;
	case Nav::None: {
		int h = gizmoHit((float)pos.x(), (float)pos.y());
		if (h != hover_) {
			hover_ = h;
			rebuild();
		}
		return;
	}
	default:
		return;
	}
}

void Viewport::wheelAt(int delta, Qt::KeyboardModifiers mods)
{
	(void)mods;
	if (op_ != Op::None)
		return;
	float steps = (float)delta / 120.0f;
	if (navMode_ == Nav::Fly || navMode_ == Nav::RmbPending) {
		flySpeed = std::clamp(flySpeed * std::pow(1.25f, steps), 0.05f, 500.0f);
		char buf[64];
		snprintf(buf, sizeof(buf), "Fly speed %.2f m/s", flySpeed);
		emit statusText(buf);
		return;
	}
	leaveCameraView();
	m3d_nav_zoom(&nav, steps);
	changed();
}

void Viewport::flyTick()
{
	if (navMode_ != Nav::Fly) {
		flyTimer_.stop();
		return;
	}
	float dt = std::min((float)flyClock_.restart() / 1000.0f, 0.1f);
	float r = (fly_[3] ? 1.0f : 0.0f) - (fly_[1] ? 1.0f : 0.0f);
	float u = (fly_[5] ? 1.0f : 0.0f) - (fly_[4] ? 1.0f : 0.0f);
	float f = (fly_[0] ? 1.0f : 0.0f) - (fly_[2] ? 1.0f : 0.0f);
	if (r == 0 && u == 0 && f == 0)
		return;
	float sp = flySpeed * dt * (flyFast_ ? 4.0f : 1.0f);
	m3d_nav_fly_move(&nav, r * sp, u * sp, f * sp);
	changed();
}

static int keypadDigit(int key)
{
	switch (key) {
	case Qt::Key_0: case Qt::Key_Insert: return 0;
	case Qt::Key_1: case Qt::Key_End: return 1;
	case Qt::Key_2: case Qt::Key_Down: return 2;
	case Qt::Key_3: case Qt::Key_PageDown: return 3;
	case Qt::Key_4: case Qt::Key_Left: return 4;
	case Qt::Key_5: case Qt::Key_Clear: return 5;
	case Qt::Key_6: case Qt::Key_Right: return 6;
	case Qt::Key_7: case Qt::Key_Home: return 7;
	case Qt::Key_8: case Qt::Key_Up: return 8;
	case Qt::Key_9: case Qt::Key_PageUp: return 9;
	case Qt::Key_Period: case Qt::Key_Delete: case Qt::Key_Comma: return 10;
	}
	return -1;
}

static int flyIndex(int key)
{
	switch (key) {
	case Qt::Key_W: return 0;
	case Qt::Key_A: return 1;
	case Qt::Key_S: return 2;
	case Qt::Key_D: return 3;
	case Qt::Key_Q: return 4;
	case Qt::Key_E: return 5;
	}
	return -1;
}

bool Viewport::handleKey(int key, Qt::KeyboardModifiers mods, bool keypad, bool autoRepeat)
{
	const bool ctrl = mods & Qt::ControlModifier, shift = mods & Qt::ShiftModifier, alt = mods & Qt::AltModifier;

	/* fly mode keys */
	if (navMode_ == Nav::Fly || navMode_ == Nav::RmbPending) {
		int fi = flyIndex(key);
		if (fi >= 0) {
			if (navMode_ == Nav::RmbPending) {
				leaveCameraView();
				navMode_ = Nav::Fly;
				flyClock_.restart();
				flyTimer_.start();
			}
			fly_[fi] = true;
			flyFast_ = shift;
			return true;
		}
		if (key == Qt::Key_Shift) {
			flyFast_ = true;
			return true;
		}
		if (key == Qt::Key_Escape) {
			navMode_ = Nav::None;
			flyTimer_.stop();
			unsetCursor();
			return true;
		}
	}

	/* modal transform keys */
	if (op_ != Op::None) {
		if (autoRepeat)
			return true;
		switch (key) {
		case Qt::Key_Escape:
			cancelOp();
			return true;
		case Qt::Key_Return:
		case Qt::Key_Enter:
			if (!(keypad && key == Qt::Key_Enter && false)) {
				confirmOp();
				return true;
			}
			break;
		case Qt::Key_X:
		case Qt::Key_Y:
		case Qt::Key_Z: {
			int a = key - Qt::Key_X;
			if (axis_ == a && plane_ == shift) {
				axisPresses_++;
				if (axisPresses_ > 2) {
					axis_ = -1;
					axisPresses_ = 0;
				}
			} else {
				axis_ = a;
				plane_ = shift;
				axisPresses_ = 1;
			}
			applyOp();
			changed();
			return true;
		}
		case Qt::Key_G:
		case Qt::Key_R:
		case Qt::Key_S: {
			Op nop = key == Qt::Key_G ? Op::Grab : (key == Qt::Key_R ? Op::Rotate : Op::Scale);
			if (nop != op_) {
				QPointF m = mouse_;
				cancelOp();
				mouse_ = m;
				startOp(nop);
			}
			return true;
		}
		case Qt::Key_Backspace:
			if (!typed_.empty())
				typed_.pop_back();
			applyOp();
			return true;
		case Qt::Key_Minus:
			if (!typed_.empty() && typed_[0] == '-')
				typed_.erase(0, 1);
			else
				typed_.insert(0, "-");
			applyOp();
			return true;
		case Qt::Key_Period:
		case Qt::Key_Comma:
			if (typed_.find('.') == std::string::npos)
				typed_ += '.';
			applyOp();
			return true;
		case Qt::Key_Control:
		case Qt::Key_Shift:
			applyOp();
			return true;
		default:
			if (key >= Qt::Key_0 && key <= Qt::Key_9) {
				typed_ += (char)('0' + (key - Qt::Key_0));
				applyOp();
				return true;
			}
			break;
		}
		return true; /* swallow everything else while modal */
	}

	/* numpad views */
	if (keypad) {
		int d = keypadDigit(key);
		switch (d) {
		case 0:
			if (ctrl && alt)
				alignCameraToView();
			else if (ctrl) {
				/* Ctrl+Numpad0: make the selected camera active */
				const NodeInfo *n = ed_->find(ed_->active);
				if (n && n->kind == M3D_NODE_CAMERA) {
					ed_->setActiveCamera(n->id);
					cameraView = true;
					changed();
				}
			} else
				toggleCameraView();
			return true;
		case 1:
			axisView(ctrl ? M3D_NAV_BACK : M3D_NAV_FRONT);
			return true;
		case 3:
			axisView(ctrl ? M3D_NAV_LEFT : M3D_NAV_RIGHT);
			return true;
		case 7:
			axisView(ctrl ? M3D_NAV_BOTTOM : M3D_NAV_TOP);
			return true;
		case 5:
			toggleOrtho();
			return true;
		case 2:
			orbitStep(0, -15);
			return true;
		case 8:
			orbitStep(0, 15);
			return true;
		case 4:
			orbitStep(-15, 0);
			return true;
		case 6:
			orbitStep(15, 0);
			return true;
		case 9:
			orbitStep(180, 0);
			return true;
		case 10:
			frameSelected();
			return true;
		default:
			break;
		}
		if (key == Qt::Key_Plus) {
			leaveCameraView();
			m3d_nav_zoom(&nav, 1);
			changed();
			return true;
		}
		if (key == Qt::Key_Minus) {
			leaveCameraView();
			m3d_nav_zoom(&nav, -1);
			changed();
			return true;
		}
	}

	switch (key) {
	case Qt::Key_G:
		if (!ctrl && !alt) {
			startOp(Op::Grab);
			return true;
		}
		if (ctrl) {
			ed_->groupSelected();
			return true;
		}
		break;
	case Qt::Key_R:
		if (!ctrl && !alt) {
			startOp(Op::Rotate);
			return true;
		}
		break;
	case Qt::Key_S:
		if (!ctrl && !alt) {
			startOp(Op::Scale);
			return true;
		}
		break;
	case Qt::Key_A:
		if (shift) {
			QMenu menu(this);
			ed_->populateAddMenu(&menu, this);
			menu.exec(QCursor::pos());
			return true;
		}
		if (alt) {
			ed_->clearSelection();
			return true;
		}
		if (!ctrl) {
			std::set<m3d_id> all;
			for (auto &n : ed_->cache)
				if (n.visible && !n.locked)
					all.insert(n.id);
			ed_->setSelection(all, ed_->active && all.count(ed_->active) ? ed_->active
										 : (all.empty() ? 0 : *all.begin()));
			return true;
		}
		break;
	case Qt::Key_D:
		if (shift) {
			ed_->duplicateSelected();
			startOp(Op::Grab);
			return true;
		}
		break;
	case Qt::Key_X:
	case Qt::Key_Delete:
		if (!ctrl) {
			ed_->deleteSelected();
			return true;
		}
		break;
	case Qt::Key_H:
		if (alt)
			ed_->unhideAll();
		else
			ed_->hideSelected(shift);
		return true;
	case Qt::Key_Z:
		if (ctrl && shift) {
			ed_->doRedo();
			return true;
		}
		if (ctrl) {
			ed_->doUndo();
			return true;
		}
		break;
	case Qt::Key_Y:
		if (ctrl) {
			ed_->doRedo();
			return true;
		}
		break;
	case Qt::Key_Home:
		frameAll();
		return true;
	case Qt::Key_F:
		if (!ctrl) {
			frameSelected();
			return true;
		}
		break;
	case Qt::Key_Escape:
		return true;
	default:
		break;
	}
	return false;
}

void Viewport::keyPressEvent(QKeyEvent *e)
{
	if (!handleKey(e->key(), e->modifiers(), (e->modifiers() & Qt::KeypadModifier) != 0, e->isAutoRepeat()))
		QWidget::keyPressEvent(e);
}

void Viewport::keyReleaseEvent(QKeyEvent *e)
{
	if (e->isAutoRepeat())
		return;
	int fi = flyIndex(e->key());
	if (fi >= 0)
		fly_[fi] = false;
	if (e->key() == Qt::Key_Shift)
		flyFast_ = false;
	if (op_ != Op::None && (e->key() == Qt::Key_Control || e->key() == Qt::Key_Shift))
		applyOp();
	QWidget::keyReleaseEvent(e);
}

void Viewport::focusOutEvent(QFocusEvent *e)
{
	for (bool &k : fly_)
		k = false;
	QWidget::focusOutEvent(e);
}

void Viewport::mousePressEvent(QMouseEvent *e)
{
	setFocus(Qt::MouseFocusReason);
	pressAt(e->button(), e->position(), e->modifiers());
}
void Viewport::mouseReleaseEvent(QMouseEvent *e)
{
	releaseAt(e->button(), e->position(), e->modifiers());
}
void Viewport::mouseMoveEvent(QMouseEvent *e)
{
	moveTo(e->position(), e->modifiers());
}
void Viewport::wheelEvent(QWheelEvent *e)
{
	wheelAt(e->angleDelta().y(), e->modifiers());
	e->accept();
}

void Viewport::simKey(int key, Qt::KeyboardModifiers mods)
{
	handleKey(key, mods, (mods & Qt::KeypadModifier) != 0, false);
}
void Viewport::simMove(float x, float y)
{
	moveTo(QPointF(x, y), Qt::NoModifier);
}
void Viewport::simButton(Qt::MouseButton b, bool down, float x, float y, Qt::KeyboardModifiers mods)
{
	if (down)
		pressAt(b, QPointF(x, y), mods);
	else
		releaseAt(b, QPointF(x, y), mods);
}
void Viewport::simWheel(float x, float y, int delta, Qt::KeyboardModifiers mods)
{
	mouse_ = QPointF(x, y);
	wheelAt(delta, mods);
}

} // namespace ed
