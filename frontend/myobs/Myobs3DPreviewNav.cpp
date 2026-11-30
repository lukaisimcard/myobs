/* myobs: 3D camera navigation in the main preview. With a "3D Scene (myobs)" item selected and the
 * mouse over it, holding Alt navigates that scene's active camera with the same mapping as the 3D
 * Studio and the source's Interact window:
 *   Alt+LMB drag orbit, Alt+Shift+LMB or Alt+MMB drag pan, Alt+wheel zoom,
 *   Alt+RMB hold = fly look, with W A S D (Q E down/up, Shift faster) while held.
 * Edge handles keep Alt+drag cropping. Double-clicking a 3D Scene item opens the 3D Studio.
 * The plugin (myobs-3d) does the camera math through the "myobs3d_preview_nav" proc; this file
 * only routes Qt events, nothing runs unless a drag is in progress. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>
#include <callback/proc.h>
#include <graphics/matrix4.h>

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace myobs {

namespace {

bool Is3DScene(obs_source_t *src)
{
	const char *id = src ? obs_source_get_id(src) : nullptr;
	return id && strcmp(id, "myobs_3d_scene") == 0;
}

class PreviewNav : public QObject {
public:
	PreviewNav(OBSBasic *main, QWidget *preview) : QObject(preview), main_(main), preview_(preview)
	{
		preview->installEventFilter(this);
		timer_.setInterval(16);
		connect(&timer_, &QTimer::timeout, this, &PreviewNav::tick);
	}

private:
	OBSBasic *main_;
	QPointer<QWidget> preview_;
	OBSWeakSource target_;
	int drag_ = 0; /* 0 none, 1 orbit, 2 pan, 4 fly */
	QPoint last_;
	int itemH_ = 720;
	bool keys_[7] = {}; /* w a s d q e shift */
	QTimer timer_;
	QElapsedTimer clock_;

	/* canvas position under a widget point (same as OBSBasicPreview::GetMouseEventPos) */
	bool canvasPos(const QPointF &p, vec2 &out, float &scale) const
	{
		obs_video_info ovi;
		if (!obs_get_video_info(&ovi))
			return false;
		auto *pv = static_cast<OBSBasicPreview *>(preview_.data());
		float dpr = (float)preview_->devicePixelRatioF();
		scale = pv->GetScalingAmount();
		if (scale <= 0)
			return false;
		float W = preview_->width() * dpr, H = preview_->height() * dpr;
		float px = (W - ovi.base_width * scale) * 0.5f, py = (H - ovi.base_height * scale) * 0.5f;
		if (pv->IsFixedScaling()) {
			px += pv->GetScrollX();
			py += pv->GetScrollY();
		}
		out.x = ((float)p.x() * dpr - px) / scale;
		out.y = ((float)p.y() * dpr - py) / scale;
		return true;
	}

	/* the selected 3D scene item under p (not on its edge handles); returns a new source ref */
	obs_source_t *hit(const QPointF &p, bool requireSelected)
	{
		vec2 pos;
		float scale;
		if (!canvasPos(p, pos, scale))
			return nullptr;
		OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
		obs_scene_t *sc = obs_scene_from_source(cur);
		if (!sc)
			return nullptr;
		struct Ctx {
			vec2 pos;
			float margin;
			bool reqSel;
			obs_sceneitem_t *found = nullptr;
			float h = 0;
		} ctx;
		ctx.pos = pos;
		ctx.margin = 10.0f / scale;
		ctx.reqSel = requireSelected;
		obs_scene_enum_items(
			sc,
			[](obs_scene_t *, obs_sceneitem_t *it, void *param) {
				auto *c = static_cast<Ctx *>(param);
				if (!obs_sceneitem_visible(it) || (c->reqSel && !obs_sceneitem_selected(it)))
					return true;
				if (!Is3DScene(obs_sceneitem_get_source(it)))
					return true;
				matrix4 box, inv;
				obs_sceneitem_get_box_transform(it, &box);
				matrix4_inv(&inv, &box);
				vec3 v, l;
				vec3_set(&v, c->pos.x, c->pos.y, 0);
				vec3_transform(&l, &v, &inv);
				/* box is the unit square; reject the outer margin (crop/resize handles) */
				float sx = vec3_len((vec3 *)&box.x), sy = vec3_len((vec3 *)&box.y);
				float mx = sx > 0 ? c->margin / sx : 0, my = sy > 0 ? c->margin / sy : 0;
				if (l.x > mx && l.x < 1 - mx && l.y > my && l.y < 1 - my) {
					c->found = it; /* topmost wins: enum goes bottom to top */
					c->h = sy;
				}
				return true;
			},
			&ctx);
		if (!ctx.found)
			return nullptr;
		itemH_ = std::max(1, (int)std::lround(ctx.h * scale));
		return obs_source_get_ref(obs_sceneitem_get_source(ctx.found));
	}

	void call(const char *op, double dx = 0, double dy = 0, double dz = 0)
	{
		OBSSourceAutoRelease src = obs_weak_source_get_source(target_);
		if (!src)
			return;
		calldata_t cd = {};
		calldata_set_ptr(&cd, "source", src.Get());
		calldata_set_string(&cd, "op", op);
		calldata_set_float(&cd, "dx", dx);
		calldata_set_float(&cd, "dy", dy);
		calldata_set_float(&cd, "dz", dz);
		calldata_set_int(&cd, "w", (long long)(itemH_ * 16 / 9));
		calldata_set_int(&cd, "h", itemH_);
		proc_handler_call(obs_get_proc_handler(), "myobs3d_preview_nav", &cd);
		calldata_free(&cd);
	}

	void begin(obs_source_t *src, int mode, const QPoint &p)
	{
		target_ = OBSGetWeakRef(src);
		drag_ = mode;
		last_ = p;
		call("begin");
		if (mode == 4) {
			memset(keys_, 0, sizeof(keys_));
			preview_->grabKeyboard();
			clock_.start();
			timer_.start();
		}
		preview_->setCursor(mode == 4 ? Qt::BlankCursor : Qt::SizeAllCursor);
	}

	void end()
	{
		if (!drag_)
			return;
		if (drag_ == 4) {
			timer_.stop();
			preview_->releaseKeyboard();
		}
		drag_ = 0;
		call("end");
		preview_->unsetCursor();
		target_ = nullptr;
	}

	void tick()
	{
		if (drag_ != 4)
			return;
		float dt = std::min(0.1f, clock_.restart() / 1000.0f);
		float speed = (keys_[6] ? 9.0f : 3.0f) * dt;
		float r = (keys_[3] ? 1.f : 0.f) - (keys_[1] ? 1.f : 0.f);
		float u = (keys_[5] ? 1.f : 0.f) - (keys_[4] ? 1.f : 0.f);
		float f = (keys_[0] ? 1.f : 0.f) - (keys_[2] ? 1.f : 0.f);
		if (r != 0 || u != 0 || f != 0)
			call("fly_move", r * speed, u * speed, f * speed);
	}

	bool key(QKeyEvent *e, bool down)
	{
		int idx = -1;
		switch (e->key()) {
		case Qt::Key_W: idx = 0; break;
		case Qt::Key_A: idx = 1; break;
		case Qt::Key_S: idx = 2; break;
		case Qt::Key_D: idx = 3; break;
		case Qt::Key_Q: idx = 4; break;
		case Qt::Key_E: idx = 5; break;
		case Qt::Key_Shift: idx = 6; break;
		case Qt::Key_Escape:
			if (down)
				end();
			return true;
		default: break;
		}
		if (idx >= 0 && !e->isAutoRepeat())
			keys_[idx] = down;
		return true; /* swallow keys while flying */
	}

protected:
	bool eventFilter(QObject *, QEvent *ev) override
	{
		switch (ev->type()) {
		case QEvent::MouseButtonDblClick: {
			auto *e = static_cast<QMouseEvent *>(ev);
			if (e->button() != Qt::LeftButton || (e->modifiers() & Qt::AltModifier))
				return false;
			OBSSourceAutoRelease src = hit(e->position(), false);
			if (!src)
				return false;
			calldata_t cd = {};
			calldata_set_ptr(&cd, "source", src.Get());
			proc_handler_call(obs_get_proc_handler(), "myobs3d_open_studio", &cd);
			calldata_free(&cd);
			return true;
		}
		case QEvent::MouseButtonPress: {
			auto *e = static_cast<QMouseEvent *>(ev);
			if (drag_)
				return true;
			if (!(e->modifiers() & Qt::AltModifier))
				return false;
			int mode = 0;
			if (e->button() == Qt::LeftButton)
				mode = (e->modifiers() & Qt::ShiftModifier) ? 2 : 1;
			else if (e->button() == Qt::MiddleButton)
				mode = 2;
			else if (e->button() == Qt::RightButton)
				mode = 4;
			if (!mode)
				return false;
			OBSSourceAutoRelease src = hit(e->position(), true);
			if (!src)
				return false;
			begin(src, mode, e->position().toPoint());
			return true;
		}
		case QEvent::MouseMove: {
			if (!drag_)
				return false;
			auto *e = static_cast<QMouseEvent *>(ev);
			QPoint p = e->position().toPoint();
			QPoint d = p - last_;
			last_ = p;
			if (drag_ == 1)
				call("orbit", d.x(), d.y());
			else if (drag_ == 2)
				call("pan", d.x(), d.y());
			else if (drag_ == 4)
				call("fly_look", d.x(), d.y());
			return true;
		}
		case QEvent::MouseButtonRelease:
			if (!drag_)
				return false;
			end();
			return true;
		case QEvent::ContextMenu:
			/* Alt+RMB is fly, not the preview menu */
			return drag_ != 0 || (QGuiApplication::keyboardModifiers() & Qt::AltModifier);
		case QEvent::Wheel: {
			auto *e = static_cast<QWheelEvent *>(ev);
			if (drag_ || !(e->modifiers() & Qt::AltModifier))
				return drag_ != 0;
			OBSSourceAutoRelease src = hit(e->position(), true);
			if (!src)
				return false;
			/* Alt turns the vertical wheel into a horizontal one on some systems */
			int steps = e->angleDelta().y() ? e->angleDelta().y() : e->angleDelta().x();
			target_ = OBSGetWeakRef(src);
			call("begin");
			call("zoom", steps / 120.0);
			call("end");
			target_ = nullptr;
			return true;
		}
		case QEvent::KeyPress:
		case QEvent::KeyRelease:
			if (drag_ != 4)
				return false;
			return key(static_cast<QKeyEvent *>(ev), ev->type() == QEvent::KeyPress);
		case QEvent::FocusOut:
		case QEvent::Hide:
			end();
			return false;
		default:
			return false;
		}
	}
};

} // namespace

/* "Open 3D Studio..." at the top of the source context menu (sources list and preview) when the
 * selected item is a 3D Scene. OBS builds the menu itself, so the menu that pops up right after a
 * context-menu event on those widgets gets the action added on show. */
class StudioMenuHook : public QObject {
public:
	explicit StudioMenuHook(QObject *parent) : QObject(parent) {}
	void watch(QWidget *w)
	{
		if (w)
			w->installEventFilter(this);
	}

protected:
	bool eventFilter(QObject *obj, QEvent *ev) override
	{
		if (ev->type() == QEvent::ContextMenu && !qobject_cast<QMenu *>(obj)) {
			if (!pending_) {
				pending_ = true;
				qApp->installEventFilter(this);
				QTimer::singleShot(0, this, [this]() { stop(); });
			}
			return false;
		}
		if (pending_ && ev->type() == QEvent::Show) {
			if (auto *menu = qobject_cast<QMenu *>(obj)) {
				stop();
				addEntry(menu);
			}
		}
		return false;
	}

private:
	bool pending_ = false;
	void stop()
	{
		if (pending_)
			qApp->removeEventFilter(this);
		pending_ = false;
	}
	static void addEntry(QMenu *menu)
	{
		OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
		obs_scene_t *sc = obs_scene_from_source(cur);
		if (!sc)
			return;
		obs_source_t *found = nullptr;
		obs_scene_enum_items(
			sc,
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				if (obs_sceneitem_selected(it) && Is3DScene(obs_sceneitem_get_source(it)))
					*static_cast<obs_source_t **>(p) = obs_sceneitem_get_source(it);
				return true;
			},
			&found);
		if (!found)
			return;
		OBSWeakSource weak = OBSGetWeakRef(found);
		auto *act = new QAction(QString::fromUtf8("Open 3D Studio..."), menu);
		QObject::connect(act, &QAction::triggered, act, [weak]() {
			OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
			if (!s)
				return;
			calldata_t cd = {};
			calldata_set_ptr(&cd, "source", s.Get());
			proc_handler_call(obs_get_proc_handler(), "myobs3d_open_studio", &cd);
			calldata_free(&cd);
		});
		QList<QAction *> acts = menu->actions();
		QAction *first = acts.isEmpty() ? nullptr : acts.first();
		menu->insertAction(first, act);
		if (first)
			menu->insertSeparator(first);
	}
};

void Init3DPreviewNav(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	if (!ui)
		return;
	if (ui->preview)
		new PreviewNav(main, ui->preview);
	auto *hook = new StudioMenuHook(main);
	hook->watch(ui->preview);
	if (ui->sources) {
		hook->watch(ui->sources);
		hook->watch(ui->sources->viewport());
	}
}

} // namespace myobs
