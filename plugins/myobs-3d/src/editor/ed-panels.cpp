/* myobs 3D Studio: Outliner (scene tree) and Properties panel. */
#include "ed-editor.hpp"
#include "ed-materials.hpp"
#include "ed-modifiers.hpp"

#include <QHeaderView>
#include <QDropEvent>
#include <QMenu>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QTabWidget>
#include <QScrollArea>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QPushButton>
#include <QToolButton>
#include <QTimer>
#include <QColorDialog>
#include <QFileDialog>
#include <obs-module.h>

namespace ed {

/* ================================================================== Outliner */

enum { ColName = 0, ColVis = 1, ColLock = 2 };
static const int RoleId = Qt::UserRole + 1;

static const char *kindGlyph(int kind)
{
	switch (kind) {
	case M3D_NODE_MESH: return "\u25A0";   /* square */
	case M3D_NODE_LAYER: return "\u25A3";  /* framed square */
	case M3D_NODE_LIGHT: return "\u2600";  /* sun */
	case M3D_NODE_CAMERA: return "\u25B6"; /* play triangle */
	default: return "\u2715";               /* cross: empty */
	}
}

Outliner::Outliner(Editor *ed, QWidget *parent) : QTreeWidget(parent), ed_(ed)
{
	setColumnCount(3);
	setHeaderLabels({T("Studio.Outliner"), QString::fromUtf8("\U0001F441"), QString::fromUtf8("\U0001F512")});
	header()->setStretchLastSection(false);
	header()->setSectionResizeMode(ColName, QHeaderView::Stretch);
	header()->setSectionResizeMode(ColVis, QHeaderView::Fixed);
	header()->setSectionResizeMode(ColLock, QHeaderView::Fixed);
	header()->resizeSection(ColVis, 28);
	header()->resizeSection(ColLock, 28);
	setSelectionMode(QAbstractItemView::ExtendedSelection);
	setDragDropMode(QAbstractItemView::InternalMove);
	setDragEnabled(true);
	setAcceptDrops(true);
	setDropIndicatorShown(true);
	setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
	setUniformRowHeights(true);
	setIndentation(14);

	connect(this, &QTreeWidget::itemSelectionChanged, this, [this]() {
		if (updating_)
			return;
		std::set<m3d_id> sel;
		for (QTreeWidgetItem *it : selectedItems())
			sel.insert((m3d_id)it->data(ColName, RoleId).toUInt());
		QTreeWidgetItem *cur = currentItem();
		m3d_id act = cur && cur->isSelected() ? (m3d_id)cur->data(ColName, RoleId).toUInt() : 0;
		updating_ = true;
		ed_->setSelection(sel, act);
		updating_ = false;
	});
	connect(this, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *it, int col) {
		if (updating_ || col != ColName)
			return;
		m3d_id id = (m3d_id)it->data(ColName, RoleId).toUInt();
		const NodeInfo *n = ed_->find(id);
		QString name = it->text(ColName).trimmed();
		if (n && !name.isEmpty() && name.toStdString() != n->name) {
			ed_->doc.setName(id, name.toUtf8().constData());
			ed_->commit("Rename");
		}
	});
	connect(ed_, &Editor::sceneChanged, this, &Outliner::refresh);
	connect(ed_, &Editor::selectionChanged, this, &Outliner::syncSelection);
	refresh();
}

void Outliner::refresh()
{
	/* rebuild only when the structure / names / flags changed */
	std::string sig;
	for (auto &n : ed_->cache) {
		sig += std::to_string(n.id) + ":" + std::to_string(n.parent) + ":" + n.name + (n.visible ? "v" : "h") +
		       (n.locked ? "l" : "u") + std::to_string(n.kind) + "|";
	}
	sig += std::to_string(ed_->doc.activeCamera());
	if (sig == sig_)
		return;
	sig_ = sig;
	updating_ = true;
	/* keep expansion state */
	std::set<m3d_id> collapsed;
	for (QTreeWidgetItemIterator it(this); *it; ++it)
		if ((*it)->childCount() && !(*it)->isExpanded())
			collapsed.insert((m3d_id)(*it)->data(ColName, RoleId).toUInt());
	clear();
	std::map<m3d_id, QTreeWidgetItem *> items;
	m3d_id activeCam = ed_->doc.activeCamera();
	for (auto &n : ed_->cache) {
		QTreeWidgetItem *parent = n.parent && items.count(n.parent) ? items[n.parent] : nullptr;
		auto *it = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(this);
		QString label = QString::fromUtf8(kindGlyph(n.kind)) + "  " + QString::fromStdString(n.name);
		it->setText(ColName, QString::fromStdString(n.name));
		it->setData(ColName, Qt::DisplayRole, QString::fromStdString(n.name));
		it->setData(ColName, RoleId, (uint)n.id);
		it->setToolTip(ColName, QString("%1 (%2)%3")
						.arg(QString::fromStdString(n.name), KindLabel(n.kind, n.sub),
						     n.id == activeCam ? T("Studio.ActiveCameraTag") : ""));
		it->setText(ColVis, n.visible ? QString::fromUtf8("\u25C9") : QString::fromUtf8("\u25CB"));
		it->setText(ColLock, n.locked ? QString::fromUtf8("\u25A0") : QString::fromUtf8("\u25A1"));
		it->setTextAlignment(ColVis, Qt::AlignCenter);
		it->setTextAlignment(ColLock, Qt::AlignCenter);
		it->setToolTip(ColVis, T("Studio.ToggleVisible"));
		it->setToolTip(ColLock, T("Studio.ToggleLocked"));
		if (!n.visible)
			it->setForeground(ColName, QColor(130, 130, 130));
		if (n.id == activeCam) {
			QFont f = it->font(ColName);
			f.setBold(true);
			it->setFont(ColName, f);
		}
		it->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsEditable | Qt::ItemIsDragEnabled |
			     Qt::ItemIsDropEnabled);
		(void)label;
		items[n.id] = it;
	}
	for (auto &kv : items)
		kv.second->setExpanded(!collapsed.count(kv.first));
	updating_ = false;
	syncSelection();
}

void Outliner::syncSelection()
{
	if (updating_)
		return;
	updating_ = true;
	QTreeWidgetItem *cur = nullptr;
	for (QTreeWidgetItemIterator it(this); *it; ++it) {
		m3d_id id = (m3d_id)(*it)->data(ColName, RoleId).toUInt();
		bool s = ed_->selection.count(id) != 0;
		if ((*it)->isSelected() != s)
			(*it)->setSelected(s);
		if (id == ed_->active)
			cur = *it;
	}
	if (cur) {
		setCurrentItem(cur, ColName, QItemSelectionModel::NoUpdate);
		scrollToItem(cur);
	}
	updating_ = false;
}

void Outliner::mousePressEvent(QMouseEvent *e)
{
	QTreeWidgetItem *it = itemAt(e->position().toPoint());
	int col = columnAt((int)e->position().x());
	if (it && e->button() == Qt::LeftButton && (col == ColVis || col == ColLock)) {
		m3d_id id = (m3d_id)it->data(ColName, RoleId).toUInt();
		const NodeInfo *n = ed_->find(id);
		if (n) {
			if (col == ColVis)
				ed_->doc.setVisible(id, !n->visible);
			else
				ed_->doc.setLocked(id, !n->locked);
			ed_->commit(col == ColVis ? "Toggle Visibility" : "Toggle Lock");
		}
		e->accept();
		return;
	}
	QTreeWidget::mousePressEvent(e);
}

void Outliner::dropEvent(QDropEvent *e)
{
	QTreeWidgetItem *target = itemAt(e->position().toPoint());
	DropIndicatorPosition pos = dropIndicatorPosition();
	std::vector<m3d_id> moving = ed_->topSelection();
	e->setDropAction(Qt::IgnoreAction);
	e->accept();
	if (moving.empty())
		return;
	m3d_id parent = 0;
	m3d_id before = 0; /* insert before this sibling, 0 = end */
	bool after = false;
	if (target) {
		m3d_id tid = (m3d_id)target->data(ColName, RoleId).toUInt();
		const NodeInfo *tn = ed_->find(tid);
		if (pos == QAbstractItemView::OnItem) {
			parent = tid;
		} else if (tn) {
			parent = tn->parent;
			before = tid;
			after = pos == QAbstractItemView::BelowItem;
		}
	}
	bool any = false;
	for (m3d_id id : moving) {
		if (id == parent || (parent && ed_->doc.isAncestor(id, parent)))
			continue;
		int index = -1;
		if (before && before != id) {
			/* index among the new parent's children without the moved node */
			size_t count = 0;
			std::vector<m3d_id> sib;
			{
				Lock l(ed_->doc.scene());
				const m3d_id *ids = m3d_scene_children(ed_->doc.scene(), parent, &count);
				for (size_t i = 0; i < count; i++)
					if (ids[i] != id)
						sib.push_back(ids[i]);
			}
			for (size_t i = 0; i < sib.size(); i++)
				if (sib[i] == before)
					index = (int)i + (after ? 1 : 0);
		}
		if (ed_->doc.reparent(id, parent, index, true))
			any = true;
		if (after && before) {
			before = id; /* keep multi-drops in order */
		}
	}
	if (any)
		ed_->commit("Reparent");
	sig_.clear();
	refresh();
}

void Outliner::contextMenuEvent(QContextMenuEvent *e)
{
	QTreeWidgetItem *it = itemAt(e->pos());
	if (it) {
		m3d_id id = (m3d_id)it->data(ColName, RoleId).toUInt();
		if (!ed_->selection.count(id))
			ed_->setSelection({id}, id);
	}
	QMenu menu(this);
	if (it) {
		menu.addAction(T("Studio.Rename"), this, [this, it]() { editItem(it, ColName); });
		menu.addSeparator();
	}
	ed_->populateObjectMenu(&menu, this);
	menu.exec(e->globalPos());
}

void Outliner::keyPressEvent(QKeyEvent *e)
{
	if (e->key() == Qt::Key_Delete || (e->key() == Qt::Key_X && state() != EditingState)) {
		ed_->deleteSelected();
		return;
	}
	if (e->key() == Qt::Key_F2 && currentItem()) {
		editItem(currentItem(), ColName);
		return;
	}
	if (e->key() == Qt::Key_H && state() != EditingState) {
		if (e->modifiers() & Qt::AltModifier)
			ed_->unhideAll();
		else
			ed_->hideSelected((e->modifiers() & Qt::ShiftModifier) != 0);
		return;
	}
	if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_Z) {
		if (e->modifiers() & Qt::ShiftModifier)
			ed_->doRedo();
		else
			ed_->doUndo();
		return;
	}
	if ((e->modifiers() & Qt::ShiftModifier) && e->key() == Qt::Key_D) {
		ed_->duplicateSelected();
		return;
	}
	if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_G) {
		ed_->groupSelected();
		return;
	}
	QTreeWidget::keyPressEvent(e);
}

/* ================================================================== Properties */

static obs_data_t *pathData(const std::string &path, std::function<void(obs_data_t *, const char *)> set)
{
	/* "material.roughness" -> { material: { roughness: v } } */
	obs_data_t *root = obs_data_create();
	size_t dot = path.find('.');
	if (dot == std::string::npos) {
		set(root, path.c_str());
	} else {
		obs_data_t *sub = obs_data_create();
		set(sub, path.substr(dot + 1).c_str());
		obs_data_set_obj(root, path.substr(0, dot).c_str(), sub);
		obs_data_release(sub);
	}
	return root;
}

/* reads from nested settings, returns a new ref to the object holding the leaf + leaf name */
static obs_data_t *leafObj(obs_data_t *d, const std::string &path, std::string &leaf)
{
	size_t dot = path.find('.');
	if (dot == std::string::npos) {
		leaf = path;
		obs_data_addref(d);
		return d;
	}
	leaf = path.substr(dot + 1);
	obs_data_t *sub = obs_data_get_obj(d, path.substr(0, dot).c_str());
	return sub ? sub : obs_data_create();
}

static QString colorStyle(const struct vec4 &c)
{
	auto b = [](float v) { return std::clamp((int)(v * 255.0f + 0.5f), 0, 255); };
	return QString("background-color: rgb(%1,%2,%3); border: 1px solid #555; min-height: 18px;")
		.arg(b(c.x))
		.arg(b(c.y))
		.arg(b(c.z));
}

/* fields with an animation track path in scene/anim.c (node_props / mat_props / env_props) */
static bool animatablePath(const std::string &key, bool env)
{
	static const std::set<std::string> node = {"visible", "color", "intensity", "range", "inner_cone", "outer_cone",
						   "fov", "ortho_size", "opacity", "width", "curve", "fx.density",
						   "fx.intensity", "fx.speed", "fx.noise_scale", "fx.size", "fx.gravity",
						   "fx.spread", "fx.color", "fx.color2", "material.base_color",
						   "material.metallic", "material.roughness", "material.emissive",
						   "material.emissive_strength"};
	static const std::set<std::string> world = {"ambient",   "ambient_intensity", "fog_color", "fog_start",
						    "fog_end",   "fog_density",       "bg_color",  "bg_color2"};
	return env ? world.count(key) != 0 : node.count(key) != 0;
}

struct FormBuilder {
	PropertiesPanel *p;
	Editor *ed;
	QFormLayout *form;
	bool env;
	m3d_id id;

	void apply(obs_data_t *d, const std::string &key) const
	{
		if (p->updating_)
			return;
		if (env)
			ed->doc.updateEnv(d);
		else
			ed->doc.update(id, d);
		ed->commit("Edit " + key, (env ? "env:" : "node:" + std::to_string(id) + ":") + key);
	}
	void addField(std::function<void(obs_data_t *)> load) { p->fields_.push_back({env, std::move(load)}); }
	/* wraps an animatable field with a keyframe diamond; comps: 0 scalar, 3 rgb, 4 rgba */
	QWidget *keyed(QWidget *w, const std::string &key, int comps = 0) const
	{
		if (!animatablePath(key, env))
			return w;
		std::vector<std::string> paths;
		if (comps)
			for (int i = 0; i < comps; i++)
				paths.push_back(key + "." + "rgba"[i]);
		else
			paths.push_back(key);
		return p->keyRow(w, id, paths, 0, env);
	}

	QDoubleSpinBox *num(const char *label, const std::string &key, double mn, double mx, double step, int dec,
			    const char *suffix = nullptr)
	{
		auto *sb = new QDoubleSpinBox();
		sb->setRange(mn, mx);
		sb->setSingleStep(step);
		sb->setDecimals(dec);
		sb->setKeyboardTracking(false);
		if (suffix)
			sb->setSuffix(suffix);
		form->addRow(label, keyed(sb, key));
		addField([sb, key](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			QSignalBlocker b(sb);
			sb->setValue(obs_data_get_double(o, leaf.c_str()));
			obs_data_release(o);
		});
		QObject::connect(sb, &QDoubleSpinBox::valueChanged, p, [fb = *this, key, sb](double v) {
			(void)sb;
			obs_data_t *d = pathData(key, [v](obs_data_t *o, const char *k) { obs_data_set_double(o, k, v); });
			fb.apply(d, key);
			obs_data_release(d);
		});
		return sb;
	}
	QSpinBox *integer(const char *label, const std::string &key, int mn, int mx)
	{
		auto *sb = new QSpinBox();
		sb->setRange(mn, mx);
		sb->setKeyboardTracking(false);
		form->addRow(label, sb);
		addField([sb, key](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			QSignalBlocker b(sb);
			sb->setValue((int)obs_data_get_int(o, leaf.c_str()));
			obs_data_release(o);
		});
		QObject::connect(sb, &QSpinBox::valueChanged, p, [fb = *this, key](int v) {
			obs_data_t *d = pathData(key, [v](obs_data_t *o, const char *k) { obs_data_set_int(o, k, v); });
			fb.apply(d, key);
			obs_data_release(d);
		});
		return sb;
	}
	QCheckBox *check(const char *label, const std::string &key)
	{
		auto *cb = new QCheckBox(label);
		form->addRow("", keyed(cb, key));
		addField([cb, key](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			QSignalBlocker b(cb);
			cb->setChecked(obs_data_get_bool(o, leaf.c_str()));
			obs_data_release(o);
		});
		QObject::connect(cb, &QCheckBox::toggled, p, [fb = *this, key](bool v) {
			obs_data_t *d = pathData(key, [v](obs_data_t *o, const char *k) { obs_data_set_bool(o, k, v); });
			fb.apply(d, key);
			obs_data_release(d);
		});
		return cb;
	}
	/* string enum: values are the stored strings, labels shown */
	QComboBox *choice(const char *label, const std::string &key, const std::vector<std::pair<const char *, const char *>> &opts)
	{
		auto *c = new QComboBox();
		for (auto &o : opts)
			c->addItem(T(o.second), QString::fromUtf8(o.first));
		form->addRow(label, c);
		addField([c, key](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			QSignalBlocker b(c);
			int i = c->findData(QString::fromUtf8(obs_data_get_string(o, leaf.c_str())));
			c->setCurrentIndex(i < 0 ? 0 : i);
			obs_data_release(o);
		});
		QObject::connect(c, &QComboBox::currentIndexChanged, p, [fb = *this, key, c](int) {
			std::string v = c->currentData().toString().toStdString();
			obs_data_t *d = pathData(key, [v](obs_data_t *o, const char *k) { obs_data_set_string(o, k, v.c_str()); });
			fb.apply(d, key);
			obs_data_release(d);
			fb.p->refresh(true); /* other fields may depend on it */
		});
		return c;
	}
	QComboBox *intChoice(const char *label, const std::string &key, const std::vector<std::pair<int, const char *>> &opts)
	{
		auto *c = new QComboBox();
		for (auto &o : opts)
			c->addItem(o.second, o.first);
		form->addRow(label, c);
		addField([c, key](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			QSignalBlocker b(c);
			int i = c->findData((int)obs_data_get_int(o, leaf.c_str()));
			c->setCurrentIndex(i < 0 ? 0 : i);
			obs_data_release(o);
		});
		QObject::connect(c, &QComboBox::currentIndexChanged, p, [fb = *this, key, c](int) {
			int v = c->currentData().toInt();
			obs_data_t *d = pathData(key, [v](obs_data_t *o, const char *k) { obs_data_set_int(o, k, v); });
			fb.apply(d, key);
			obs_data_release(d);
		});
		return c;
	}
	QPushButton *color(const char *label, const std::string &key, bool alpha)
	{
		auto *b = new QPushButton();
		b->setFlat(false);
		form->addRow(label, keyed(b, key, alpha ? 4 : 3));
		auto cur = std::make_shared<struct vec4>();
		addField([b, key, alpha, cur](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			struct vec4 c;
			vec4_set(&c, 0, 0, 0, 1);
			if (alpha) {
				obs_data_get_vec4(o, leaf.c_str(), &c);
			} else {
				struct vec3 v;
				obs_data_get_vec3(o, leaf.c_str(), &v);
				vec4_set(&c, v.x, v.y, v.z, 1);
			}
			*cur = c;
			b->setStyleSheet(colorStyle(c));
			b->setText(alpha && c.w < 0.999f ? QString("a %1").arg(c.w, 0, 'f', 2) : QString());
			obs_data_release(o);
		});
		QObject::connect(b, &QPushButton::clicked, p, [fb = *this, key, alpha, cur, b, label]() {
			QColor init = QColor::fromRgbF(std::clamp(cur->x, 0.f, 1.f), std::clamp(cur->y, 0.f, 1.f),
						       std::clamp(cur->z, 0.f, 1.f), std::clamp(cur->w, 0.f, 1.f));
			QColorDialog::ColorDialogOptions opt;
			if (alpha)
				opt |= QColorDialog::ShowAlphaChannel;
			QColor c = QColorDialog::getColor(init, b, label, opt);
			if (!c.isValid())
				return;
			float r = (float)c.redF(), g = (float)c.greenF(), bl = (float)c.blueF(), a = (float)c.alphaF();
			obs_data_t *d = pathData(key, [=](obs_data_t *o, const char *k) {
				if (alpha) {
					struct vec4 v;
					vec4_set(&v, r, g, bl, a);
					obs_data_set_vec4(o, k, &v);
				} else {
					struct vec3 v;
					vec3_set(&v, r, g, bl);
					obs_data_set_vec3(o, k, &v);
				}
			});
			fb.apply(d, key);
			obs_data_release(d);
		});
		return b;
	}
	void file(const char *label, const std::string &key, const char *filter)
	{
		auto *row = new QWidget();
		auto *h = new QHBoxLayout(row);
		h->setContentsMargins(0, 0, 0, 0);
		auto *le = new QLineEdit();
		auto *br = new QPushButton("...");
		br->setMaximumWidth(32);
		auto *clr = new QPushButton("x");
		clr->setMaximumWidth(24);
		h->addWidget(le, 1);
		h->addWidget(br);
		h->addWidget(clr);
		form->addRow(label, row);
		addField([le, key](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			QSignalBlocker b(le);
			le->setText(QString::fromUtf8(obs_data_get_string(o, leaf.c_str())));
			obs_data_release(o);
		});
		auto set = [fb = *this, key](const QString &v) {
			std::string s = v.toStdString();
			obs_data_t *d = pathData(key, [s](obs_data_t *o, const char *k) { obs_data_set_string(o, k, s.c_str()); });
			fb.apply(d, key);
			obs_data_release(d);
		};
		QObject::connect(le, &QLineEdit::editingFinished, p, [le, set]() { set(le->text()); });
		QObject::connect(br, &QPushButton::clicked, p, [le, set, filter, label]() {
			QString f = QFileDialog::getOpenFileName(le, label, le->text(), filter);
			if (!f.isEmpty()) {
				le->setText(f);
				set(f);
			}
		});
		QObject::connect(clr, &QPushButton::clicked, p, [le, set]() {
			le->clear();
			set(QString());
		});
	}
	void source(const char *label, const std::string &key)
	{
		auto *c = new QComboBox();
		c->setEditable(false);
		std::vector<std::string> names;
		CollectVideoSources(names, ed->doc.source());
		c->addItem(T("Studio.None"), QString());
		for (auto &n : names)
			c->addItem(QString::fromStdString(n), QString::fromStdString(n));
		form->addRow(label, c);
		addField([c, key](obs_data_t *d) {
			std::string leaf;
			obs_data_t *o = leafObj(d, key, leaf);
			QSignalBlocker b(c);
			QString v = QString::fromUtf8(obs_data_get_string(o, leaf.c_str()));
			int i = c->findData(v);
			if (i < 0 && !v.isEmpty()) {
				c->addItem(v + " (?)", v);
				i = c->count() - 1;
			}
			c->setCurrentIndex(i < 0 ? 0 : i);
			obs_data_release(o);
		});
		QObject::connect(c, &QComboBox::currentIndexChanged, p, [fb = *this, key, c](int) {
			std::string v = c->currentData().toString().toStdString();
			obs_data_t *d = pathData(key, [v](obs_data_t *o, const char *k) { obs_data_set_string(o, k, v.c_str()); });
			fb.apply(d, key);
			obs_data_release(d);
		});
	}
};

static QWidget *scrollPage(QTabWidget *tabs, const char *title, QVBoxLayout **outLay)
{
	auto *sa = new QScrollArea();
	sa->setWidgetResizable(true);
	sa->setFrameShape(QFrame::NoFrame);
	auto *w = new QWidget();
	auto *l = new QVBoxLayout(w);
	l->setContentsMargins(6, 6, 6, 6);
	l->setSpacing(6);
	sa->setWidget(w);
	tabs->addTab(sa, T(title));
	*outLay = l;
	return sa;
}

static QFormLayout *group(QVBoxLayout *l, const char *title)
{
	auto *g = new QGroupBox(T(title));
	auto *f = new QFormLayout(g);
	f->setLabelAlignment(Qt::AlignRight);
	f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	l->addWidget(g);
	return f;
}

PropertiesPanel::PropertiesPanel(Editor *ed, QWidget *parent) : QWidget(parent), ed_(ed)
{
	auto *l = new QVBoxLayout(this);
	l->setContentsMargins(0, 0, 0, 0);
	tabs_ = new QTabWidget(this);
	l->addWidget(tabs_);
	objPage_ = scrollPage(tabs_, "Studio.TabObject", &objLay_);
	dataPage_ = scrollPage(tabs_, "Studio.TabData", &dataLay_);
	matPage_ = scrollPage(tabs_, "Studio.TabMaterial", &matLay_);
	worldPage_ = scrollPage(tabs_, "Studio.TabWorld", &worldLay_);
	buildWorld();
	connect(ed_, &Editor::selectionChanged, this, [this]() { refresh(false); });
	connect(ed_, &Editor::sceneChanged, this, [this]() { refresh(false); });
	/* the playhead moves without a scene change while scrubbing / playing: poll the key diamonds */
	auto *keyTimer = new QTimer(this);
	connect(keyTimer, &QTimer::timeout, this, [this]() {
		if (isVisible())
			updateKeyButtons();
	});
	keyTimer->start(120);
	refresh(true);
}

void PropertiesPanel::clearLayout(QVBoxLayout *l)
{
	while (QLayoutItem *it = l->takeAt(0)) {
		if (it->widget())
			it->widget()->deleteLater();
		delete it;
	}
}

void PropertiesPanel::refresh(bool force)
{
	const NodeInfo *n = ed_->find(ed_->active);
	m3d_id id = n ? n->id : 0;
	int kind = n ? n->kind * 100 + n->sub + n->fx * 10000 : -1;
	if (force || id != shown_ || kind != shownKind_) {
		shown_ = id;
		shownKind_ = kind;
		/* drop node fields, keep world fields */
		std::vector<Field> keep;
		for (auto &f : fields_)
			if (f.env)
				keep.push_back(f);
		fields_ = keep;
		std::vector<KeyField> keepKeys;
		for (auto &k : keyFields_)
			if (k.env)
				keepKeys.push_back(k);
		keyFields_ = keepKeys;
		for (auto &t : tf_)
			t = nullptr;
		clearLayout(objLay_);
		clearLayout(dataLay_);
		clearLayout(matLay_);
		if (n) {
			NodeInfo copy = *n;
			buildObject(objLay_, copy);
			buildData(dataLay_, copy);
			buildMaterial(matLay_, copy);
		} else {
			auto *lab = new QLabel(T("Studio.NoSelection"));
			lab->setWordWrap(true);
			objLay_->addWidget(lab);
		}
		objLay_->addStretch(1);
		dataLay_->addStretch(1);
		matLay_->addStretch(1);
		tabs_->setTabEnabled(tabs_->indexOf(dataPage_), n && n->kind != M3D_NODE_EMPTY);
		tabs_->setTabEnabled(tabs_->indexOf(matPage_), n && n->kind == M3D_NODE_MESH && !n->fx);
	}
	loadValues();
	updateKeyButtons();
}

void PropertiesPanel::loadValues()
{
	updating_ = true;
	obs_data_t *nd = shown_ ? ed_->doc.settings(shown_) : nullptr;
	obs_data_t *ev = ed_->doc.env();
	for (auto &f : fields_) {
		if (f.env)
			f.load(ev);
		else if (nd)
			f.load(nd);
	}
	obs_data_release(nd);
	obs_data_release(ev);
	refreshTransform();
	updating_ = false;
}

void PropertiesPanel::refreshTransform()
{
	if (!tf_[0] || !shown_)
		return;
	Xf x;
	if (!ed_->doc.local(shown_, x))
		return;
	struct vec3 e;
	struct quat q = fromQ(x.rot);
	m3d_quat_to_euler(&e, &q);
	float v[9] = {x.pos.x, x.pos.y, x.pos.z, e.x, e.y, e.z, x.scl.x, x.scl.y, x.scl.z};
	bool was = updating_;
	updating_ = true;
	for (int i = 0; i < 9; i++) {
		if (tf_[i]->hasFocus() && !was)
			continue; /* don't fight the user typing */
		QSignalBlocker b(tf_[i]);
		tf_[i]->setValue(v[i]);
	}
	updating_ = was;
}

void PropertiesPanel::writeTransform()
{
	if (updating_ || !shown_ || !tf_[0])
		return;
	Xf x;
	if (!ed_->doc.local(shown_, x))
		return;
	x.pos = V3((float)tf_[0]->value(), (float)tf_[1]->value(), (float)tf_[2]->value());
	struct vec3 e;
	vec3_set(&e, (float)tf_[3]->value(), (float)tf_[4]->value(), (float)tf_[5]->value());
	struct quat q;
	m3d_quat_from_euler(&q, &e);
	x.rot = toQ(q);
	x.scl = V3((float)tf_[6]->value(), (float)tf_[7]->value(), (float)tf_[8]->value());
	ed_->doc.setLocal(shown_, x);
	ed_->commit("Transform", "xf:" + std::to_string(shown_));
}

QWidget *PropertiesPanel::keyRow(QWidget *field, m3d_id node, const std::vector<std::string> &paths, int xfGroup,
				  bool env)
{
	auto *row = new QWidget();
	auto *h = new QHBoxLayout(row);
	h->setContentsMargins(0, 0, 0, 0);
	h->setSpacing(2);
	h->addWidget(field, 1);
	auto *btn = new QToolButton();
	btn->setAutoRaise(true);
	btn->setFocusPolicy(Qt::NoFocus);
	btn->setFixedSize(18, 18);
	btn->setCursor(Qt::PointingHandCursor);
	btn->setToolTip(T("Studio.AnimKeyTip"));
	btn->setProperty("keyState", -1);
	h->addWidget(btn, 0, Qt::AlignVCenter);
	m3d_id target = env ? 0 : node;
	connect(btn, &QToolButton::clicked, this, [this, target, paths, xfGroup]() {
		ed_->toggleKey(target, paths, xfGroup);
		updateKeyButtons();
	});
	keyFields_.push_back({env, btn, target, paths});
	return row;
}

void PropertiesPanel::updateKeyButtons()
{
	for (auto &k : keyFields_) {
		if (!k.btn)
			continue;
		int st = ed_->keyState(k.node, k.paths);
		if (k.btn->property("keyState").toInt() == st)
			continue;
		k.btn->setProperty("keyState", st);
		/* 0: not animated (hollow grey), 1: animated, no key here (yellow outline), 2: key on this frame */
		static const char *colors[3] = {"#8a8a8a", "#d9b84a", "#ffc72c"};
		k.btn->setText(QString::fromUtf8(st == 2 ? "\u25C6" : "\u25C7"));
		k.btn->setStyleSheet(QString("QToolButton { color: %1; border: none; padding: 0px; font-size: 14px; }"
					     "QToolButton:hover { color: #ffe08a; }")
					     .arg(colors[st < 0 ? 0 : (st > 2 ? 2 : st)]));
	}
}

void PropertiesPanel::buildObject(QVBoxLayout *l, const NodeInfo &n)
{
	QFormLayout *f = group(l, "Studio.Object");
	auto *name = new QLineEdit(QString::fromStdString(n.name));
	f->addRow(T("Studio.Name"), name);
	m3d_id id = n.id;
	connect(name, &QLineEdit::editingFinished, this, [this, name, id]() {
		const NodeInfo *cur = ed_->find(id);
		QString t = name->text().trimmed();
		if (cur && !t.isEmpty() && t.toStdString() != cur->name) {
			ed_->doc.setName(id, t.toUtf8().constData());
			ed_->commit("Rename");
		}
	});
	fields_.push_back({false, [name](obs_data_t *d) {
				   if (!name->hasFocus()) {
					   QSignalBlocker b(name);
					   name->setText(QString::fromUtf8(obs_data_get_string(d, "name")));
				   }
			   }});
	f->addRow(T("Studio.Type"), new QLabel(KindLabel(n.kind, n.sub)));
	FormBuilder fb{this, ed_, f, false, n.id};
	fb.check(T("Studio.Visible"), "visible");
	fb.check(T("Studio.Locked"), "locked");

	QFormLayout *t = group(l, "Studio.Transform");
	const char *rows[3] = {"Studio.Location", "Studio.Rotation", "Studio.Scale"};
	const char *ax[3] = {"X", "Y", "Z"};
	for (int r = 0; r < 3; r++) {
		auto *row = new QWidget();
		auto *h = new QHBoxLayout(row);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(3);
		for (int c = 0; c < 3; c++) {
			auto *sb = new QDoubleSpinBox();
			sb->setRange(r == 2 ? -1000 : -100000, r == 2 ? 1000 : 100000);
			sb->setDecimals(r == 1 ? 2 : 3);
			sb->setSingleStep(r == 1 ? 5.0 : 0.1);
			sb->setPrefix(QString(ax[c]) + " ");
			sb->setSuffix(r == 1 ? QString::fromUtf8("\u00B0") : (r == 0 ? " m" : ""));
			sb->setKeyboardTracking(false);
			sb->setAccelerated(true);
			sb->setMinimumWidth(60);
			tf_[r * 3 + c] = sb;
			connect(sb, &QDoubleSpinBox::valueChanged, this, [this](double) { writeTransform(); });
			h->addWidget(sb, 1);
		}
		static const char *paths[3][3] = {
			{"pos.x", "pos.y", "pos.z"}, {"rot.x", "rot.y", "rot.z"}, {"scale.x", "scale.y", "scale.z"}};
		static const int groups[3] = {M3D_KEY_LOC, M3D_KEY_ROT, M3D_KEY_SCALE};
		t->addRow(T(rows[r]), keyRow(row, id, {paths[r][0], paths[r][1], paths[r][2]}, groups[r], false));
	}
	auto *reset = new QPushButton(T("Studio.ResetTransform"));
	connect(reset, &QPushButton::clicked, this, [this, id]() {
		Xf x;
		ed_->doc.setLocal(id, x);
		ed_->commit("Reset Transform");
	});
	t->addRow("", reset);
	if (n.kind == M3D_NODE_MESH)
		l->addWidget(CreateModifiersSection(ed_, id));
}

void PropertiesPanel::buildData(QVBoxLayout *l, const NodeInfo &n)
{
	if (n.kind == M3D_NODE_MESH) {
		QFormLayout *f = group(l, "Studio.Mesh");
		FormBuilder fb{this, ed_, f, false, n.id};
		fb.choice(T("Studio.Shape"), "primitive",
			  {{"cube", "Studio.Cube"},
			   {"sphere", "Studio.Sphere"},
			   {"plane", "Studio.Plane"},
			   {"cylinder", "Studio.Cylinder"},
			   {"cone", "Studio.Cone"},
			   {"torus", "Studio.Torus"},
			   {"asset", "Studio.Model"}});
		if (n.sub == M3D_PRIM_ASSET) {
			fb.file(T("Studio.ModelFile"), "asset_path",
				"3D models (*.glb *.gltf *.obj *.fbx *.stl *.ply);;All files (*.*)");
			fb.check(T("Studio.MaterialOverride"), "material_override");
		} else if (n.sub != M3D_PRIM_CUBE && n.sub != M3D_PRIM_PLANE) {
			fb.integer(T("Studio.Segments"), "segments", 3, 256);
		}
		if (!n.fx) {
			fb.check(T("Studio.CastShadows"), "cast_shadows");
			fb.check(T("Studio.ReceiveShadows"), "receive_shadows");
			fb.num(T("Studio.ShadowStrength"), "shadow_strength", 0, 1, 0.05, 2);
			fb.check(T("Studio.ShadowOnly"), "shadow_only");
		}
		buildEffect(l, n);
	} else if (n.kind == M3D_NODE_LAYER) {
		QFormLayout *f = group(l, "Studio.Layer");
		FormBuilder fb{this, ed_, f, false, n.id};
		fb.source(T("Studio.Source"), "source");
		fb.num(T("Studio.Width"), "width", 0.01, 1000, 0.1, 3, " m");
		fb.num(T("Studio.Opacity"), "opacity", 0, 1, 0.05, 2);
		fb.num(T("Studio.Curve"), "curve", 0, 360, 5, 1, "\u00B0");
		fb.check(T("Studio.UseAlpha"), "alpha");
		fb.check(T("Studio.TwoSided"), "two_sided");
		fb.check(T("Studio.Billboard"), "billboard");
		fb.check(T("Studio.Lit"), "lit");
		fb.check(T("Studio.CastShadows"), "cast_shadows");
		fb.num(T("Studio.ShadowAlphaCutoff"), "shadow_cutoff", 0.01, 1, 0.05, 2);
		fb.check(T("Studio.ReceiveShadows"), "receive_shadows");
		fb.num(T("Studio.ShadowStrength"), "shadow_strength", 0, 1, 0.05, 2);
		fb.check(T("Studio.ShadowOnly"), "shadow_only");
	} else if (n.kind == M3D_NODE_LIGHT) {
		QFormLayout *f = group(l, "Studio.Light");
		FormBuilder fb{this, ed_, f, false, n.id};
		fb.choice(T("Studio.LightType"), "light_type",
			  {{"directional", "Studio.LightDir"}, {"point", "Studio.LightPoint"}, {"spot", "Studio.LightSpot"}});
		fb.color(T("Studio.Color"), "color", false);
		fb.num(T("Studio.Intensity"), "intensity", 0, 10000, 0.1, 2);
		if (n.sub != M3D_LIGHT_DIRECTIONAL)
			fb.num(T("Studio.Range"), "range", 0.01, 10000, 0.5, 2, " m");
		if (n.sub == M3D_LIGHT_SPOT) {
			fb.num(T("Studio.InnerCone"), "inner_cone", 0, 89, 1, 1, "\u00B0");
			fb.num(T("Studio.OuterCone"), "outer_cone", 0, 89, 1, 1, "\u00B0");
		}
		if (n.sub != M3D_LIGHT_POINT) {
			fb.check(T("Studio.CastShadows"), "cast_shadows");
			fb.intChoice(T("Studio.ShadowSoft"), "shadow_softness",
				     {{-1, T("Studio.SceneDefault")}, {0, T("Studio.Hard")}, {1, "3x3"}, {2, "5x5"}});
			fb.intChoice(T("Studio.ShadowSize"), "shadow_resolution",
				     {{0, T("Studio.SceneDefault")}, {512, "512"}, {1024, "1024"}, {2048, "2048"}, {4096, "4096"}});
			fb.num(T("Studio.ShadowBiasScale"), "shadow_bias", 0, 20, 0.1, 2);
		}
	} else if (n.kind == M3D_NODE_CAMERA) {
		QFormLayout *f = group(l, "Studio.Camera");
		FormBuilder fb{this, ed_, f, false, n.id};
		fb.choice(T("Studio.Projection"), "projection",
			  {{"perspective", "Studio.Perspective"}, {"ortho", "Studio.Ortho"}});
		fb.num(T("Studio.Fov"), "fov", 1, 170, 1, 1, "\u00B0");
		fb.num(T("Studio.OrthoSize"), "ortho_size", 0.01, 10000, 0.5, 2, " m");
		fb.num(T("Studio.ClipStart"), "znear", 0.001, 100, 0.01, 3, " m");
		fb.num(T("Studio.ClipEnd"), "zfar", 1, 100000, 10, 1, " m");
		m3d_id id = n.id;
		auto *act = new QPushButton(T("Studio.SetActiveCamera"));
		act->setCheckable(true);
		f->addRow("", act);
		fields_.push_back({false, [act](obs_data_t *d) {
					   QSignalBlocker b(act);
					   act->setChecked(obs_data_get_bool(d, "active"));
					   act->setText(T(obs_data_get_bool(d, "active") ? "Studio.IsActiveCamera"
												   : "Studio.SetActiveCamera"));
				   }});
		connect(act, &QPushButton::clicked, this, [this, id]() { ed_->setActiveCamera(id); });
		auto *look = new QPushButton(T("Studio.LookThrough"));
		f->addRow("", look);
		connect(look, &QPushButton::clicked, this, [this, id]() {
			ed_->setActiveCamera(id);
			if (ed_->viewport && !ed_->viewport->cameraView)
				ed_->viewport->toggleCameraView();
		});
	} else {
		auto *lab = new QLabel(T("Studio.EmptyHint"));
		lab->setWordWrap(true);
		l->addWidget(lab);
	}
}

/* fog / smoke / fire volume or particle emitter on a mesh: its box (gizmo scale) is the effect's extent */
const std::vector<std::pair<const char *, const char *>> &FxPresetOptions()
{
	static const std::vector<std::pair<const char *, const char *>> o = {
		{"none", "Studio.FxNone"},       {"fog", "Studio.FxFog"},           {"mist", "Studio.FxMist"},
		{"smoke", "Studio.FxSmoke"},     {"steam", "Studio.FxSteam"},       {"fire", "Studio.FxFire"},
		{"torch", "Studio.FxTorch"},     {"sparks", "Studio.FxSparks"},     {"embers", "Studio.FxEmbers"},
		{"snow", "Studio.FxSnow"},       {"rain", "Studio.FxRain"},         {"dust", "Studio.FxDust"},
		{"fireflies", "Studio.FxFireflies"}, {"confetti", "Studio.FxConfetti"}, {"bubbles", "Studio.FxBubbles"}};
	return o;
}

void PropertiesPanel::buildEffect(QVBoxLayout *l, const NodeInfo &n)
{
	QFormLayout *f = group(l, "Studio.Effect");
	FormBuilder fb{this, ed_, f, false, n.id};
	fb.choice(T("Studio.FxPreset"), "fx.preset", FxPresetOptions());
	if (!n.fx) {
		auto *lab = new QLabel(T("Studio.FxHint"));
		lab->setWordWrap(true);
		f->addRow(lab);
		return;
	}
	bool parts = n.fx == M3D_FX_PARTICLES, fire = n.fx == M3D_FX_FIRE;
	fb.color(T(parts ? "Studio.FxColorStart" : (fire ? "Studio.FxFlame" : "Studio.Color")), "fx.color", false);
	if (parts || fire)
		fb.color(T(parts ? "Studio.FxColorEnd" : "Studio.FxCore"), "fx.color2", false);
	if (parts) {
		fb.num(T("Studio.Opacity"), "fx.density", 0, 1, 0.05, 2);
		fb.integer(T("Studio.FxCount"), "fx.count", 1, 20000);
		fb.num(T("Studio.FxLifetime"), "fx.lifetime", 0.05, 120, 0.1, 2, " s");
		fb.num(T("Studio.FxSize"), "fx.size", 0.001, 10, 0.005, 3, " m");
		fb.num(T("Studio.FxSizeEnd"), "fx.size_end", 0, 10, 0.1, 2);
		fb.num(T("Studio.FxSpeed"), "fx.speed", -100, 100, 0.1, 2, " m/s");
		fb.num(T("Studio.FxSpeedRandom"), "fx.detail", 0, 1, 0.05, 2);
		fb.num(T("Studio.FxSpread"), "fx.spread", 0, 180, 5, 1, "\u00B0");
		fb.num(T("Studio.FxGravity"), "fx.gravity", -100, 100, 0.5, 2, " m/s\u00B2");
		fb.num(T("Studio.FxTurbulence"), "fx.noise_scale", 0, 20, 0.05, 2);
		fb.num(T("Studio.FxStretch"), "fx.stretch", 0, 1, 0.01, 3);
		fb.choice(T("Studio.FxEmit"), "fx.emit",
			  {{"volume", "Studio.FxEmitVolume"},
			   {"bottom", "Studio.FxEmitBottom"},
			   {"top", "Studio.FxEmitTop"},
			   {"center", "Studio.FxEmitCenter"}});
		fb.choice(T("Studio.FxShape"), "fx.shape",
			  {{"soft", "Studio.FxShapeSoft"},
			   {"disc", "Studio.FxShapeDisc"},
			   {"ring", "Studio.FxShapeRing"},
			   {"square", "Studio.FxShapeSquare"},
			   {"star", "Studio.FxShapeStar"}});
		fb.num(T("Studio.FxColorRandom"), "fx.color_random", 0, 1, 0.05, 2);
		fb.check(T("Studio.FxAdditive"), "fx.additive");
		fb.num(T("Studio.FxGlow"), "fx.intensity", 0, 50, 0.1, 2);
		fb.check(T("Studio.FxContain"), "fx.contain");
	} else {
		fb.num(T("Studio.FxDensity"), "fx.density", 0, 100, 0.1, 2);
		fb.num(T(fire ? "Studio.FxBrightness" : "Studio.FxLightBoost"), "fx.intensity", 0, 50, 0.1, 2);
		fb.num(T("Studio.FxSpeed"), "fx.speed", 0, 20, 0.05, 2);
		fb.num(T("Studio.FxSwirlSize"), "fx.noise_scale", 0.01, 100, 0.05, 2, " m");
		fb.num(T("Studio.FxDetail"), "fx.detail", 0, 1, 0.05, 2);
		fb.num(T("Studio.FxSoftness"), "fx.softness", 0, 0.5, 0.02, 2);
		if (!fire)
			fb.check(T("Studio.FxLit"), "fx.lit");
	}
	fb.integer(T("Studio.FxSeed"), "fx.seed", 0, 99999);
	auto *lab = new QLabel(T("Studio.FxBoxHint"));
	lab->setWordWrap(true);
	f->addRow(lab);
}

void PropertiesPanel::buildMaterial(QVBoxLayout *l, const NodeInfo &n)
{
	if (n.kind != M3D_NODE_MESH)
		return;
	BuildMaterialPicker(this, ed_, l, n.id); /* shared library material (ed-materials.cpp) */
	QFormLayout *f = group(l, "Studio.Material");
	FormBuilder fb{this, ed_, f, false, n.id};
	const char *img = "Images (*.png *.jpg *.jpeg *.bmp *.tga *.webp);;All files (*.*)";
	fb.color(T("Studio.BaseColor"), "material.base_color", true);
	fb.file(T("Studio.BaseTexture"), "material.base_tex", img);
	fb.num(T("Studio.Metallic"), "material.metallic", 0, 1, 0.05, 2);
	fb.num(T("Studio.Roughness"), "material.roughness", 0, 1, 0.05, 2);
	fb.file(T("Studio.NormalMap"), "material.normal_tex", img);
	fb.num(T("Studio.NormalStrength"), "material.normal_scale", 0, 10, 0.1, 2);
	fb.color(T("Studio.Emission"), "material.emissive", false);
	fb.num(T("Studio.EmissionStrength"), "material.emissive_strength", 0, 1000, 0.5, 2);
	fb.choice(T("Studio.AlphaMode"), "material.alpha_mode",
		  {{"opaque", "Studio.Opaque"}, {"mask", "Studio.Mask"}, {"blend", "Studio.Blend"}});
	fb.num(T("Studio.AlphaCutoff"), "material.alpha_cutoff", 0, 1, 0.05, 2);
	fb.check(T("Studio.DoubleSided"), "material.double_sided");
	fb.check(T("Studio.Unlit"), "material.unlit");
	if (n.sub == M3D_PRIM_ASSET) {
		auto *lab = new QLabel(T("Studio.MaterialAssetHint"));
		lab->setWordWrap(true);
		l->addWidget(lab);
	}
}

void PropertiesPanel::buildWorld()
{
	QVBoxLayout *l = worldLay_;
	{
		QFormLayout *f = group(l, "Studio.Background");
		FormBuilder fb{this, ed_, f, true, 0};
		fb.choice(T("Studio.BgMode"), "bg_mode",
			  {{"color", "Studio.BgColor"},
			   {"gradient", "Studio.BgGradient"},
			   {"source", "Studio.BgSource"},
			   {"none", "Studio.BgNone"}});
		fb.color(T("Studio.Color"), "bg_color", true);
		fb.color(T("Studio.Color2"), "bg_color2", true);
		fb.source(T("Studio.Source"), "bg_source");
	}
	{
		QFormLayout *f = group(l, "Studio.Lighting");
		FormBuilder fb{this, ed_, f, true, 0};
		fb.color(T("Studio.Ambient"), "ambient", false);
		fb.num(T("Studio.AmbientStrength"), "ambient_intensity", 0, 100, 0.05, 2);
		fb.choice(T("Studio.SourcesLit"), "sources_lit",
			  {{"layer", "Studio.SourcesLitLayer"}, {"all", "Studio.SourcesLitAll"}, {"none", "Studio.SourcesLitNone"}});
		fb.integer(T("Studio.MaxLights"), "max_lights", 1, 8);
		fb.check(T("Studio.NormalMaps"), "normal_maps");
	}
	{
		QFormLayout *f = group(l, "Studio.Fog");
		FormBuilder fb{this, ed_, f, true, 0};
		fb.choice(T("Studio.FogMode"), "fog_mode",
			  {{"off", "Studio.Off"}, {"linear", "Studio.FogLinear"}, {"exp", "Studio.FogExp"}, {"exp2", "Studio.FogExp2"}});
		fb.color(T("Studio.Color"), "fog_color", false);
		fb.num(T("Studio.FogStart"), "fog_start", 0, 100000, 1, 2, " m");
		fb.num(T("Studio.FogEnd"), "fog_end", 0, 100000, 1, 2, " m");
		fb.num(T("Studio.FogDensity"), "fog_density", 0, 10, 0.01, 3);
	}
	{
		QFormLayout *f = group(l, "Studio.Shadows");
		FormBuilder fb{this, ed_, f, true, 0};
		fb.check(T("Studio.ShadowsOn"), "shadows");
		fb.intChoice(T("Studio.ShadowSize"), "shadow_size",
			     {{512, "512"}, {1024, "1024"}, {2048, "2048"}, {4096, "4096"}});
		fb.intChoice(T("Studio.ShadowSoft"), "shadow_pcf",
			     {{0, T("Studio.Hard")}, {1, "3x3"}, {2, "5x5"}});
		fb.num(T("Studio.ShadowBias"), "shadow_bias", 0, 20, 0.1, 2);
		fb.num(T("Studio.ShadowDistance"), "shadow_distance", 1, 10000, 1, 1, " m");
	}
	{
		QFormLayout *f = group(l, "Studio.Quality");
		FormBuilder fb{this, ed_, f, true, 0};
		fb.choice(T("Studio.AA"), "aa",
			  {{"none", "Studio.Off"}, {"fxaa", "Studio.FXAA"}, {"ssaa2", "Studio.SSAA"}});
	}
	l->addStretch(1);
	worldBuilt_ = true;
}

} // namespace ed
