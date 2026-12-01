/* 3D Studio timeline dock: transport (play / pause / step / jump), frame range, fps, loop mode, speed,
 * play-on-air, auto key, insert / delete keys, and a dope sheet (summary + one row per object) where
 * keyframes are scrubbed, dragged in time, retimed, given an interpolation or edited by value. */
#include "ed-editor.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <obs-module.h>
#include <algorithm>
#include <cmath>

namespace ed {

static const int kNameW = 150, kRulerH = 22, kRowH = 20;

static const char *kInterpKeys[M3D_INTERP_COUNT] = {"Studio.InterpConstant", "Studio.InterpLinear",
						    "Studio.InterpBezier",   "Studio.InterpEaseIn",
						    "Studio.InterpEaseOut",  "Studio.InterpEaseInOut",
						    "Studio.InterpBack",     "Studio.InterpBounce",
						    "Studio.InterpElastic"};

/* ------------------------------------------------------------------ dope sheet */

class TimelineView : public QWidget {
public:
	TimelineView(Editor *ed, QWidget *parent) : QWidget(parent), ed_(ed)
	{
		setMouseTracking(true);
		setMinimumHeight(kRulerH + kRowH * 2 + 4);
		setFocusPolicy(Qt::ClickFocus);
	}

	void fit()
	{
		autoFit_ = true;
		update();
	}

protected:
	struct Row {
		QString name;
		std::vector<m3d_id> nodes;
		bool all = false;
	};

	std::vector<Row> rows() const
	{
		std::vector<Row> out;
		Row sum;
		sum.name = T("Studio.AnimSummary");
		if (!ed_->selection.empty()) {
			for (auto &n : ed_->cache)
				if (ed_->selection.count(n.id))
					sum.nodes.push_back(n.id);
			out.push_back(sum);
			for (m3d_id id : sum.nodes) {
				const NodeInfo *n = ed_->find(id);
				out.push_back({QString::fromStdString(n ? n->name : "?"), {id}, false});
			}
			return out;
		}
		sum.all = true;
		out.push_back(sum);
		m3d_scene *s = ed_->doc.scene();
		if (!s)
			return out;
		Lock l(s);
		for (auto &n : ed_->cache)
			if (m3d_anim_node_has_keys(s, n.id))
				out.push_back({QString::fromStdString(n.name), {n.id}, false});
		if (m3d_anim_node_has_keys(s, 0))
			out.push_back({T("Studio.TabWorld"), {0}, false});
		return out;
	}

	void range(float &t0, float &t1) const
	{
		m3d_scene *s = ed_->doc.scene();
		float a = 0, b = 5;
		if (s) {
			Lock l(s);
			a = s->anim.start;
			b = s->anim.end;
		}
		if (autoFit_) {
			float pad = std::max((b - a) * 0.04f, 0.1f);
			t0 = a - pad;
			t1 = b + pad;
		} else {
			t0 = t0_;
			t1 = t1_;
		}
	}
	float tToX(float t) const
	{
		float t0, t1;
		range(t0, t1);
		return kNameW + (t - t0) / std::max(t1 - t0, 1e-4f) * (float)(width() - kNameW - 6);
	}
	float xToT(float x) const
	{
		float t0, t1;
		range(t0, t1);
		return t0 + (x - kNameW) / std::max((float)(width() - kNameW - 6), 1.0f) * (t1 - t0);
	}
	float snapT(float t) const
	{
		float fps = ed_->animFps();
		return std::max(std::round(t * fps) / fps, 0.0f);
	}
	int rowAt(int y) const { return y < kRulerH ? -1 : (y - kRulerH) / kRowH; }

	/* key under the cursor: row + time */
	bool keyAt(const QPoint &p, int &row, float &t) const
	{
		auto rs = rows();
		row = rowAt(p.y());
		if (row < 0 || row >= (int)rs.size() || p.x() < kNameW)
			return false;
		float best = 7.0f;
		bool found = false;
		for (float k : ed_->keyTimes(rs[row].nodes, rs[row].all)) {
			float d = std::fabs(tToX(k) - (float)p.x());
			if (d < best) {
				best = d;
				t = k;
				found = true;
			}
		}
		return found;
	}

	/* nodes a row edits (count 0 = every track) */
	std::vector<m3d_id> rowNodes(const Row &r) const { return r.all ? std::vector<m3d_id>() : r.nodes; }

	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		const QPalette &pal = palette();
		QColor bg = pal.color(QPalette::Base), alt = pal.color(QPalette::AlternateBase), txt = pal.color(QPalette::Text);
		p.fillRect(rect(), bg);
		m3d_scene *s = ed_->doc.scene();
		if (!s)
			return;
		float start, end, fps, now;
		{
			Lock l(s);
			start = s->anim.start;
			end = s->anim.end;
			fps = std::max(s->anim.fps, 1.0f);
			now = s->anim.time;
		}
		auto rs = rows();
		int W = width();
		/* rows */
		for (int r = 0; r < (int)rs.size(); r++) {
			int y = kRulerH + r * kRowH;
			p.fillRect(0, y, W, kRowH, r % 2 ? bg : alt);
			p.setPen(txt);
			QFont f = font();
			f.setBold(r == 0);
			p.setFont(f);
			p.drawText(QRect(6, y, kNameW - 10, kRowH), Qt::AlignVCenter | Qt::AlignLeft,
				   p.fontMetrics().elidedText(rs[r].name, Qt::ElideRight, kNameW - 10));
		}
		/* outside the playback range */
		QColor shade(0, 0, 0, 60);
		float xs = tToX(start), xe = tToX(end);
		if (xs > kNameW)
			p.fillRect(QRectF(kNameW, 0, xs - kNameW, height()), shade);
		if (xe < W)
			p.fillRect(QRectF(xe, 0, W - xe, height()), shade);
		/* ruler */
		p.fillRect(QRect(0, 0, W, kRulerH), pal.color(QPalette::Window));
		float pxPerFrame = (tToX(1.0f) - tToX(0.0f)) / fps;
		static const int steps[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1200, 3000, 6000};
		int step = steps[0];
		for (int st : steps) {
			step = st;
			if (st * pxPerFrame >= 48.0f)
				break;
		}
		int f0 = (int)std::floor(xToT(kNameW) * fps / step) * step, f1 = (int)std::ceil(xToT((float)W) * fps);
		QColor grid = txt;
		grid.setAlpha(40);
		for (int fr = std::max(f0, 0); fr <= f1; fr += step) {
			float x = tToX(fr / fps);
			if (x < kNameW)
				continue;
			p.setPen(grid);
			p.drawLine(QPointF(x, kRulerH), QPointF(x, height()));
			p.setPen(txt);
			p.drawLine(QPointF(x, kRulerH - 6), QPointF(x, kRulerH));
			p.drawText(QPointF(x + 3, kRulerH - 8), QString::number(fr));
		}
		/* keys */
		for (int r = 0; r < (int)rs.size(); r++) {
			float cy = kRulerH + r * kRowH + kRowH * 0.5f;
			for (float k : ed_->keyTimes(rs[r].nodes, rs[r].all)) {
				float x = tToX(k);
				if (x < kNameW - 6 || x > W + 6)
					continue;
				bool sel = selKey_ && selRow_ == r && std::fabs(selT_ - k) < 0.5f / fps;
				bool here = std::fabs(now - k) < 0.5f / fps;
				QColor c = sel ? QColor(255, 160, 40) : (here ? QColor(255, 220, 90) : QColor(210, 210, 210));
				QPainterPath d;
				float rr = r == 0 ? 5.5f : 4.5f;
				d.moveTo(x, cy - rr);
				d.lineTo(x + rr, cy);
				d.lineTo(x, cy + rr);
				d.lineTo(x - rr, cy);
				d.closeSubpath();
				p.setPen(QPen(QColor(20, 20, 20), 1));
				p.setBrush(c);
				p.drawPath(d);
			}
		}
		/* playhead */
		float x = tToX(now);
		if (x >= kNameW) {
			QColor ph(70, 140, 255);
			p.setPen(QPen(ph, 2));
			p.drawLine(QPointF(x, 0), QPointF(x, height()));
			QString lab = QString::number((int)std::lround(now * fps));
			QRectF box(x - 16, 2, 32, kRulerH - 6);
			p.setBrush(ph);
			p.setPen(Qt::NoPen);
			p.drawRoundedRect(box, 3, 3);
			p.setPen(Qt::white);
			p.drawText(box, Qt::AlignCenter, lab);
		}
		p.setPen(grid);
		p.drawLine(kNameW, 0, kNameW, height());
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		QPoint pos = e->position().toPoint();
		if (e->button() == Qt::MiddleButton) {
			float t0, t1;
			range(t0, t1);
			t0_ = t0;
			t1_ = t1;
			autoFit_ = false;
			panning_ = true;
			panX_ = pos.x();
			return;
		}
		if (e->button() != Qt::LeftButton)
			return;
		int row;
		float t;
		if (pos.y() >= kRulerH && keyAt(pos, row, t)) {
			selKey_ = true;
			selRow_ = row;
			selT_ = t;
			dragging_ = true;
			dragCur_ = t;
			moved_ = false;
			update();
			return;
		}
		selKey_ = false;
		if (pos.x() >= kNameW) {
			scrubbing_ = true;
			ed_->setAnimTime(snapT(xToT((float)pos.x())));
		}
		update();
	}

	void mouseMoveEvent(QMouseEvent *e) override
	{
		QPoint pos = e->position().toPoint();
		if (panning_) {
			float dt = (xToT((float)panX_) - xToT((float)pos.x()));
			t0_ += dt;
			t1_ += dt;
			panX_ = pos.x();
			update();
			return;
		}
		if (scrubbing_) {
			ed_->setAnimTime(snapT(xToT((float)pos.x())));
			update();
			return;
		}
		if (dragging_) {
			float nt = snapT(xToT((float)pos.x()));
			if (std::fabs(nt - dragCur_) > 0.25f / ed_->animFps()) {
				auto rs = rows();
				if (selRow_ < (int)rs.size()) {
					std::vector<m3d_id> nodes = rowNodes(rs[selRow_]);
					m3d_scene *s = ed_->doc.scene();
					Lock l(s);
					m3d_anim_move_keys(s, nodes.data(), nodes.size(), dragCur_, nt);
					m3d_anim_apply(s);
				}
				dragCur_ = nt;
				selT_ = nt;
				moved_ = true;
				ed_->refreshCache(false);
				update();
			}
		}
	}

	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (dragging_ && moved_)
			ed_->commitAnim("Move Keyframes");
		dragging_ = scrubbing_ = panning_ = false;
	}

	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		QPoint pos = e->position().toPoint();
		int row;
		float t;
		if (keyAt(pos, row, t)) {
			editValues(row, t);
			return;
		}
		if (pos.y() < kRulerH)
			fit();
	}

	void wheelEvent(QWheelEvent *e) override
	{
		float t0, t1;
		range(t0, t1);
		float at = xToT((float)e->position().x());
		float k = e->angleDelta().y() > 0 ? 0.8f : 1.25f;
		if (e->modifiers() & Qt::ShiftModifier) { /* pan */
			float d = (t1 - t0) * 0.1f * (e->angleDelta().y() > 0 ? -1.0f : 1.0f);
			t0_ = t0 + d;
			t1_ = t1 + d;
		} else {
			t0_ = at - (at - t0) * k;
			t1_ = at + (t1 - at) * k;
		}
		autoFit_ = false;
		update();
		e->accept();
	}

	void contextMenuEvent(QContextMenuEvent *e) override
	{
		QMenu m(this);
		int row;
		float t;
		auto rs = rows();
		if (keyAt(e->pos(), row, t)) {
			selKey_ = true;
			selRow_ = row;
			selT_ = t;
			update();
			std::vector<m3d_id> nodes = rowNodes(rs[row]);
			QMenu *im = m.addMenu(T("Studio.AnimInterpolation"));
			for (int i = 0; i < M3D_INTERP_COUNT; i++)
				im->addAction(T(kInterpKeys[i]), this, [this, nodes, t, i]() {
					m3d_scene *s = ed_->doc.scene();
					{
						Lock l(s);
						m3d_anim_set_interp(s, nodes.data(), nodes.size(), t, i);
						m3d_anim_apply(s);
					}
					ed_->commitAnim("Keyframe Interpolation");
				});
			m.addAction(T("Studio.AnimEditValues"), this, [this, row, t]() { editValues(row, t); });
			m.addAction(T("Studio.AnimJumpHere"), this, [this, t]() { ed_->setAnimTime(t); });
			m.addSeparator();
			m.addAction(T("Studio.AnimDeleteKeys"), this, [this, nodes, t]() {
				m3d_scene *s = ed_->doc.scene();
				int n = 0;
				{
					Lock l(s);
					std::vector<m3d_id> ids = nodes;
					if (ids.empty())
						for (size_t i = 0; i < s->anim.tracks.num; i++)
							if (std::find(ids.begin(), ids.end(), s->anim.tracks.array[i].node) == ids.end())
								ids.push_back(s->anim.tracks.array[i].node);
					for (m3d_id id : ids)
						n += m3d_anim_remove_keys_at(s, id, t);
					m3d_anim_apply(s);
				}
				selKey_ = false;
				if (n)
					ed_->commitAnim("Delete Keyframes");
			});
		} else {
			float at = snapT(xToT((float)e->pos().x()));
			if (e->pos().x() >= kNameW)
				m.addAction(T("Studio.AnimJumpHere"), this, [this, at]() { ed_->setAnimTime(at); });
			m.addAction(T("Studio.AnimKeyLocRotScale"), this, [this]() { ed_->insertKeys(M3D_KEY_TRANSFORM); });
			m.addAction(T("Studio.AnimKeyLoc"), this, [this]() { ed_->insertKeys(M3D_KEY_LOC); });
			m.addAction(T("Studio.AnimKeyRot"), this, [this]() { ed_->insertKeys(M3D_KEY_ROT); });
			m.addAction(T("Studio.AnimKeyScale"), this, [this]() { ed_->insertKeys(M3D_KEY_SCALE); });
			m.addSeparator();
			m.addAction(T("Studio.AnimDeleteAtPlayhead"), this, [this]() { ed_->deleteKeysAtCurrent(); });
			m.addAction(T("Studio.AnimClear"), this, [this]() { ed_->clearKeys(); });
			m.addSeparator();
			m.addAction(T("Studio.AnimFit"), this, [this]() { fit(); });
		}
		m.exec(e->globalPos());
	}

	/* every key of the row at time t: value + interpolation (type 720 for two full turns) */
	void editValues(int row, float t)
	{
		auto rs = rows();
		if (row < 0 || row >= (int)rs.size())
			return;
		std::vector<m3d_id> nodes = rowNodes(rs[row]);
		struct Item {
			m3d_id node;
			std::string path;
			float v;
			int interp;
		};
		std::vector<Item> items;
		m3d_scene *s = ed_->doc.scene();
		{
			Lock l(s);
			for (size_t i = 0; i < s->anim.tracks.num; i++) {
				const struct m3d_track *tr = &s->anim.tracks.array[i];
				if (!nodes.empty() && std::find(nodes.begin(), nodes.end(), tr->node) == nodes.end())
					continue;
				int k = m3d_anim_key_index(s, tr, t);
				if (k >= 0)
					items.push_back({tr->node, tr->path, tr->keys.array[k].v, tr->keys.array[k].interp});
			}
		}
		if (items.empty())
			return;
		QDialog dlg(this);
		dlg.setWindowTitle(QString(T("Studio.AnimEditTitle")).arg((int)std::lround(t * ed_->animFps())));
		auto *v = new QVBoxLayout(&dlg);
		auto *scroll = new QScrollArea(&dlg);
		scroll->setWidgetResizable(true);
		auto *inner = new QWidget();
		auto *form = new QFormLayout(inner);
		std::vector<QDoubleSpinBox *> spins;
		std::vector<QComboBox *> combos;
		for (auto &it : items) {
			const NodeInfo *n = ed_->find(it.node);
			QString name = it.node ? QString::fromStdString(n ? n->name : "?") : QString(T("Studio.TabWorld"));
			auto *roww = new QWidget();
			auto *h = new QHBoxLayout(roww);
			h->setContentsMargins(0, 0, 0, 0);
			auto *sb = new QDoubleSpinBox();
			sb->setRange(-1e6, 1e6);
			sb->setDecimals(4);
			sb->setValue(it.v);
			auto *cb = new QComboBox();
			for (int i = 0; i < M3D_INTERP_COUNT; i++)
				cb->addItem(T(kInterpKeys[i]), i);
			cb->setCurrentIndex(it.interp);
			h->addWidget(sb, 1);
			h->addWidget(cb);
			form->addRow(name + "  " + QString::fromStdString(it.path), roww);
			spins.push_back(sb);
			combos.push_back(cb);
		}
		scroll->setWidget(inner);
		v->addWidget(scroll);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
		connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
		v->addWidget(bb);
		dlg.resize(520, std::min(140 + (int)items.size() * 30, 640));
		if (dlg.exec() != QDialog::Accepted)
			return;
		{
			Lock l(s);
			for (size_t i = 0; i < items.size(); i++)
				m3d_anim_set_key(s, items[i].node, items[i].path.c_str(), t, (float)spins[i]->value(),
						 combos[i]->currentData().toInt());
			m3d_anim_apply(s);
		}
		ed_->commitAnim("Edit Keyframes");
	}

private:
	Editor *ed_;
	bool autoFit_ = true;
	float t0_ = 0, t1_ = 5;
	bool scrubbing_ = false, dragging_ = false, panning_ = false, moved_ = false;
	int panX_ = 0;
	float dragCur_ = 0;
	bool selKey_ = false;
	int selRow_ = 0;
	float selT_ = 0;
};

/* ------------------------------------------------------------------ dock */

class TimelinePanel : public QWidget {
public:
	TimelinePanel(Editor *ed, QWidget *parent) : QWidget(parent), ed_(ed)
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 2, 4, 4);
		v->setSpacing(3);
		auto *bar = new QHBoxLayout();
		bar->setSpacing(3);
		auto btn = [&](const QString &text, const char *tip, std::function<void()> fn) {
			auto *b = new QToolButton();
			b->setText(text);
			b->setToolTip(T(tip));
			b->setAutoRaise(true);
			connect(b, &QToolButton::clicked, this, fn);
			bar->addWidget(b);
			return b;
		};
		btn(QString::fromUtf8("\u23EE"), "Studio.AnimToStart", [this]() { ed_->jumpToEdge(false); });
		btn(QString::fromUtf8("\u25C6\u25C0"), "Studio.AnimPrevKey", [this]() { ed_->jumpToKey(-1); });
		btn(QString::fromUtf8("\u25C0|"), "Studio.AnimPrevFrame", [this]() { ed_->stepFrames(-1); });
		play_ = btn(QString::fromUtf8("\u25B6"), "Studio.AnimPlay", [this]() { ed_->togglePlay(); });
		QFont pf = play_->font();
		pf.setPointSizeF(pf.pointSizeF() * 1.3);
		play_->setFont(pf);
		btn(QString::fromUtf8("|\u25B6"), "Studio.AnimNextFrame", [this]() { ed_->stepFrames(1); });
		btn(QString::fromUtf8("\u25B6\u25C6"), "Studio.AnimNextKey", [this]() { ed_->jumpToKey(1); });
		btn(QString::fromUtf8("\u23ED"), "Studio.AnimToEnd", [this]() { ed_->jumpToEdge(true); });

		bar->addSpacing(8);
		frame_ = new QSpinBox();
		frame_->setRange(0, 1000000);
		frame_->setKeyboardTracking(false);
		frame_->setToolTip(T("Studio.AnimFrameTip"));
		connect(frame_, &QSpinBox::valueChanged, this, [this](int f) {
			if (!sync_)
				ed_->setAnimTime((float)f / ed_->animFps());
		});
		bar->addWidget(frame_);
		timeLab_ = new QLabel();
		timeLab_->setMinimumWidth(56);
		bar->addWidget(timeLab_);

		bar->addSpacing(8);
		auto *key = new QToolButton();
		key->setText(QString::fromUtf8("\u25C6 ") + T("Studio.AnimInsert"));
		key->setToolTip(T("Studio.AnimInsertTip"));
		key->setPopupMode(QToolButton::MenuButtonPopup);
		auto *km = new QMenu(key);
		km->addAction(T("Studio.AnimKeyLocRotScale"), this, [this]() { ed_->insertKeys(M3D_KEY_TRANSFORM); });
		km->addAction(T("Studio.AnimKeyLoc"), this, [this]() { ed_->insertKeys(M3D_KEY_LOC); });
		km->addAction(T("Studio.AnimKeyRot"), this, [this]() { ed_->insertKeys(M3D_KEY_ROT); });
		km->addAction(T("Studio.AnimKeyScale"), this, [this]() { ed_->insertKeys(M3D_KEY_SCALE); });
		key->setMenu(km);
		connect(key, &QToolButton::clicked, this, [this]() { ed_->insertKeys(M3D_KEY_TRANSFORM); });
		bar->addWidget(key);
		btn(QString::fromUtf8("\u25C7 ") + T("Studio.AnimDelete"), "Studio.AnimDeleteTip",
		    [this]() { ed_->deleteKeysAtCurrent(); });
		autoKey_ = new QToolButton();
		autoKey_->setText(QString::fromUtf8("\u25CF ") + T("Studio.AnimAutoKey"));
		autoKey_->setToolTip(T("Studio.AnimAutoKeyTip"));
		autoKey_->setCheckable(true);
		autoKey_->setAutoRaise(true);
		connect(autoKey_, &QToolButton::toggled, this, [this](bool on) {
			ed_->autoKey = on;
			autoKey_->setStyleSheet(on ? "QToolButton { color: #ff5050; font-weight: bold; }" : "");
		});
		bar->addWidget(autoKey_);

		bar->addStretch(1);
		auto lab = [&](const char *k) {
			auto *l = new QLabel(T(k));
			bar->addWidget(l);
		};
		lab("Studio.AnimStart");
		start_ = new QSpinBox();
		start_->setRange(0, 1000000);
		start_->setKeyboardTracking(false);
		bar->addWidget(start_);
		lab("Studio.AnimEnd");
		end_ = new QSpinBox();
		end_->setRange(1, 1000000);
		end_->setKeyboardTracking(false);
		bar->addWidget(end_);
		lab("Studio.AnimFps");
		fps_ = new QSpinBox();
		fps_->setRange(1, 240);
		fps_->setKeyboardTracking(false);
		bar->addWidget(fps_);
		loop_ = new QComboBox();
		loop_->addItem(T("Studio.AnimLoopOnce"), M3D_LOOP_ONCE);
		loop_->addItem(T("Studio.AnimLoopRepeat"), M3D_LOOP_REPEAT);
		loop_->addItem(T("Studio.AnimLoopPingPong"), M3D_LOOP_PINGPONG);
		bar->addWidget(loop_);
		speed_ = new QDoubleSpinBox();
		speed_->setRange(0.05, 20);
		speed_->setSingleStep(0.25);
		speed_->setDecimals(2);
		speed_->setSuffix("x");
		speed_->setKeyboardTracking(false);
		speed_->setToolTip(T("Studio.AnimSpeedTip"));
		bar->addWidget(speed_);
		autoplay_ = new QCheckBox(T("Studio.AnimAutoplay"));
		autoplay_->setToolTip(T("Studio.AnimAutoplayTip"));
		bar->addWidget(autoplay_);
		v->addLayout(bar);

		view_ = new TimelineView(ed_, this);
		v->addWidget(view_, 1);

		auto settings = [this]() {
			if (sync_)
				return;
			m3d_scene *s = ed_->doc.scene();
			{
				Lock l(s);
				struct m3d_anim *a = &s->anim;
				float fps = (float)fps_->value();
				a->fps = fps;
				a->start = (float)start_->value() / fps;
				a->end = std::max((float)end_->value() / fps, a->start + 1.0f / fps);
				a->loop = loop_->currentData().toInt();
				a->speed = (float)speed_->value();
				a->autoplay = autoplay_->isChecked();
			}
			ed_->commitAnim("Animation Settings", "anim-settings");
			view_->update();
		};
		connect(start_, &QSpinBox::valueChanged, this, settings);
		connect(end_, &QSpinBox::valueChanged, this, settings);
		connect(loop_, &QComboBox::currentIndexChanged, this, settings);
		connect(speed_, &QDoubleSpinBox::valueChanged, this, settings);
		connect(autoplay_, &QCheckBox::toggled, this, settings);
		/* fps: keep the range in seconds, frames follow */
		connect(fps_, &QSpinBox::valueChanged, this, [this](int f) {
			if (sync_)
				return;
			m3d_scene *s = ed_->doc.scene();
			{
				Lock l(s);
				s->anim.fps = (float)f;
			}
			ed_->commitAnim("Animation Settings", "anim-settings");
			pull(true);
		});

		connect(ed_, &Editor::sceneChanged, view_, [this]() { view_->update(); });
		connect(ed_, &Editor::selectionChanged, view_, [this]() { view_->update(); });
		timer_.setInterval(40);
		connect(&timer_, &QTimer::timeout, this, [this]() { pull(false); });
		timer_.start();
		pull(true);
	}

	/* scene -> widgets (the source's clock moves the playhead while playing) */
	void pull(bool force)
	{
		if (!isVisible() && !force)
			return;
		m3d_scene *s = ed_->doc.scene();
		if (!s)
			return;
		struct m3d_anim a;
		{
			Lock l(s);
			a = s->anim;
		}
		uint64_t rev = ed_->doc.revision();
		if (!force && a.time == lastTime_ && a.playing == lastPlaying_ && rev == lastRev_)
			return;
		lastTime_ = a.time;
		lastPlaying_ = a.playing;
		lastRev_ = rev;
		sync_ = true;
		float fps = std::max(a.fps, 1.0f);
		auto set = [](auto *w, auto v) {
			if (!w->hasFocus() && w->value() != v) {
				QSignalBlocker b(w);
				w->setValue(v);
			}
		};
		set(frame_, (int)std::lround(a.time * fps));
		set(start_, (int)std::lround(a.start * fps));
		set(end_, (int)std::lround(a.end * fps));
		set(fps_, (int)std::lround(fps));
		set(speed_, (double)a.speed);
		{
			QSignalBlocker b(loop_);
			loop_->setCurrentIndex(std::clamp(a.loop, 0, 2));
		}
		{
			QSignalBlocker b(autoplay_);
			autoplay_->setChecked(a.autoplay);
		}
		play_->setText(QString::fromUtf8(a.playing ? "\u23F8" : "\u25B6"));
		play_->setToolTip(T(a.playing ? "Studio.AnimPause" : "Studio.AnimPlay"));
		timeLab_->setText(QString::number(a.time, 'f', 2) + " s");
		if (autoKey_->isChecked() != ed_->autoKey) {
			QSignalBlocker b(autoKey_);
			autoKey_->setChecked(ed_->autoKey);
		}
		sync_ = false;
		view_->update();
	}

private:
	Editor *ed_;
	TimelineView *view_ = nullptr;
	QToolButton *play_ = nullptr, *autoKey_ = nullptr;
	QSpinBox *frame_ = nullptr, *start_ = nullptr, *end_ = nullptr, *fps_ = nullptr;
	QDoubleSpinBox *speed_ = nullptr;
	QComboBox *loop_ = nullptr;
	QCheckBox *autoplay_ = nullptr;
	QLabel *timeLab_ = nullptr;
	QTimer timer_;
	bool sync_ = false;
	float lastTime_ = -1;
	bool lastPlaying_ = false;
	uint64_t lastRev_ = 0;
};

QDockWidget *CreateTimelineDock(QMainWindow *w, Editor *ed)
{
	auto *dock = new QDockWidget(T("Studio.Timeline"), w);
	dock->setObjectName("studioTimeline");
	dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
			  QDockWidget::DockWidgetClosable);
	dock->setWidget(new TimelinePanel(ed, dock));
	w->addDockWidget(Qt::BottomDockWidgetArea, dock);
	return dock;
}

} // namespace ed
