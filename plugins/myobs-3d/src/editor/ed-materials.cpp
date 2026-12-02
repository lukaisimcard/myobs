/* myobs 3D Studio: shared material library UI. See ed-materials.hpp. */
#include "ed-materials.hpp"
#include "ed-editor.hpp"

#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QRadialGradient>
#include <QShortcut>
#include <QTimer>
#include <QTreeWidget>
#include <QPointer>
#include <QFile>
#include "render/renderer.h"
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <algorithm>
#include <functional>
#include <memory>

namespace ed {

const char *const kMaterialMime = "application/x-myobs3d-material";

/* ------------------------------------------------------------------ helpers */

struct MatInfo {
	m3d_id id = 0;
	std::string name;
	struct vec4 color;
	float metallic = 0, roughness = 0.5f;
	size_t users = 0;
};

static std::vector<MatInfo> listMaterials(Editor *ed)
{
	std::vector<MatInfo> out;
	m3d_scene *s = ed->doc.scene();
	if (!s)
		return out;
	Lock l(s);
	for (size_t i = 0; i < m3d_scene_material_count(s); i++) {
		const m3d_material_entry *e = m3d_scene_material_at(s, i);
		MatInfo m;
		m.id = e->id;
		m.name = e->name ? e->name : "";
		m.color = e->mat.base_color;
		m.metallic = e->mat.metallic;
		m.roughness = e->mat.roughness;
		m.users = m3d_scene_material_users(s, e->id);
		out.push_back(m);
	}
	return out;
}

static QIcon swatch(const struct vec4 &c, float metallic, float roughness, int size = 32)
{
	auto b = [](float v) { return std::clamp((int)(v * 255.0f + 0.5f), 0, 255); };
	QColor base(b(c.x), b(c.y), b(c.z));
	QPixmap pm(size, size);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	/* a tiny shaded ball: highlight sharper for smooth / metal materials */
	QRadialGradient g(size * 0.35, size * 0.32, size * 0.75);
	float spec = std::clamp(1.0f - roughness, 0.0f, 1.0f) * (0.4f + 0.6f * metallic);
	g.setColorAt(0.0, base.lighter(130 + (int)(spec * 90)));
	g.setColorAt(0.25f + roughness * 0.3f, base);
	g.setColorAt(1.0, base.darker(260));
	p.setBrush(g);
	p.setPen(QPen(QColor(20, 20, 20), 1));
	p.drawEllipse(QRectF(1.5, 1.5, size - 3, size - 3));
	return QIcon(pm);
}

static m3d_id nodeMaterial(Editor *ed, m3d_id node, bool *isMesh = nullptr)
{
	m3d_scene *s = ed->doc.scene();
	if (isMesh)
		*isMesh = false;
	if (!s)
		return 0;
	Lock l(s);
	m3d_node *n = m3d_scene_get_node(s, node);
	if (!n || n->kind != M3D_NODE_MESH)
		return 0;
	if (isMesh)
		*isMesh = true;
	return n->mesh.material_id;
}

bool AssignMaterial(Editor *ed, m3d_id node, m3d_id mat)
{
	m3d_scene *s = ed->doc.scene();
	bool mesh = false;
	m3d_id cur = nodeMaterial(ed, node, &mesh);
	if (!s || !mesh)
		return false;
	if (cur == mat)
		return true;
	if (!m3d_node_set_material(s, node, mat))
		return false;
	ed->commit("Assign Material");
	return true;
}

void LinkMaterialToSelected(Editor *ed)
{
	m3d_scene *s = ed->doc.scene();
	bool mesh = false;
	m3d_id mat = nodeMaterial(ed, ed->active, &mesh);
	if (!s || !mesh) {
		emit ed->statusMessage(T("Studio.MatLinkNoActive"));
		return;
	}
	if (!mat) /* own material: put it into the library first so it can be shared */
		mat = m3d_node_make_single_user(s, ed->active);
	int count = 0;
	for (m3d_id id : ed->selection) {
		bool m = false;
		m3d_id cur = nodeMaterial(ed, id, &m);
		if (id == ed->active || !m || cur == mat)
			continue;
		if (m3d_node_set_material(s, id, mat))
			count++;
	}
	ed->commit("Link Materials");
	emit ed->statusMessage(QString(T("Studio.MatLinked")).arg(count));
}

void ImportModelMaterials(Editor *ed, m3d_id node)
{
	m3d_scene *s = ed->doc.scene();
	if (!s)
		return;
	bool added = false;
	{
		Lock l(s);
		m3d_node *n = m3d_scene_get_node(s, node);
		if (n && n->kind == M3D_NODE_MESH && n->mesh.primitive == M3D_PRIM_ASSET && !n->mesh.mat_slots.num) {
			m3d_asset *a = m3d_node_asset(n, true);
			if (a) {
				m3d_scene_import_asset_materials(s, n, a);
				added = n->mesh.mat_slots.num > 0;
			}
		}
	}
	if (added)
		ed->commit("Import Model", "import-center");
}

/* drop target: id of the mesh under a viewport position (logical pixels) */
static m3d_id pickMesh(Editor *ed, Viewport *vp, QPointF pos)
{
	m3d_scene *s = ed->doc.scene();
	if (!s || !vp)
		return 0;
	struct m3d_view v = vp->currentView();
	QRectF r = vp->sceneRect();
	struct m3d_pick_result res = {};
	if (!m3d_scene_pick(s, &v, (uint32_t)r.width(), (uint32_t)r.height(), (float)(pos.x() - r.x()),
			    (float)(pos.y() - r.y()), 0, &res))
		return 0;
	bool mesh = false;
	nodeMaterial(ed, res.id, &mesh);
	return mesh ? res.id : 0;
}

/* material drops on the viewport and the outliner (event filter, no changes to those widgets) */
class DropFilter : public QObject {
public:
	DropFilter(Editor *ed, Viewport *vp, QTreeWidget *tree, QObject *parent)
		: QObject(parent), ed_(ed), vp_(vp), tree_(tree)
	{
	}

protected:
	bool eventFilter(QObject *o, QEvent *e) override
	{
		auto t = e->type();
		if (t != QEvent::DragEnter && t != QEvent::DragMove && t != QEvent::Drop)
			return false;
		auto *de = static_cast<QDropEvent *>(e);
		if (!de->mimeData() || !de->mimeData()->hasFormat(kMaterialMime))
			return false; /* outliner reordering etc. */
		m3d_id target = targetAt(o, de->position());
		if (t == QEvent::DragEnter) {
			de->acceptProposedAction(); /* enter must be accepted to get move events */
			return true;
		}
		if (t == QEvent::DragMove) {
			if (target)
				de->acceptProposedAction();
			else
				de->ignore();
			return true;
		}
		m3d_id mat = (m3d_id)QString::fromUtf8(de->mimeData()->data(kMaterialMime)).toUInt();
		if (target && mat) {
			de->acceptProposedAction();
			ed_->select(target);
			AssignMaterial(ed_, target, mat);
		} else {
			de->ignore();
		}
		return true;
	}

private:
	Editor *ed_;
	QPointer<Viewport> vp_;
	QPointer<QTreeWidget> tree_;

	m3d_id targetAt(QObject *o, QPointF pos)
	{
		if (vp_ && o == vp_)
			return pickMesh(ed_, vp_, pos);
		if (tree_ && o == tree_->viewport()) {
			QTreeWidgetItem *it = tree_->itemAt(pos.toPoint());
			if (!it)
				return 0;
			m3d_id id = (m3d_id)it->data(0, Qt::UserRole + 1).toUInt();
			bool mesh = false;
			nodeMaterial(ed_, id, &mesh);
			return mesh ? id : 0;
		}
		return 0;
	}
};

/* ------------------------------------------------------------------ Materials dock */

class MatList : public QListWidget {
public:
	using QListWidget::QListWidget;

protected:
	QMimeData *mimeData(const QList<QListWidgetItem *> &items) const override
	{
		if (items.isEmpty())
			return nullptr;
		auto *md = new QMimeData();
		md->setData(kMaterialMime, QByteArray::number(items.first()->data(Qt::UserRole).toUInt()));
		md->setText(items.first()->text());
		return md;
	}
	QStringList mimeTypes() const override { return {kMaterialMime}; }
};

class MaterialsPanel : public QWidget {
public:
	MaterialsPanel(Editor *ed, QWidget *parent) : QWidget(parent), ed_(ed)
	{
		auto *l = new QVBoxLayout(this);
		l->setContentsMargins(4, 4, 4, 4);
		l->setSpacing(4);
		list_ = new MatList(this);
		list_->setIconSize(QSize(24, 24));
		list_->setDragEnabled(true);
		list_->setDragDropMode(QAbstractItemView::DragOnly);
		list_->setDefaultDropAction(Qt::CopyAction);
		list_->setSelectionMode(QAbstractItemView::SingleSelection);
		list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
		list_->setToolTip(T("Studio.MatListTip"));
		l->addWidget(list_, 1);

		auto *row = new QHBoxLayout();
		row->setSpacing(3);
		auto btn = [&](const char *key, std::function<void()> fn) {
			auto *b = new QPushButton(T(key), this);
			b->setMinimumWidth(10);
			connect(b, &QPushButton::clicked, this, fn);
			row->addWidget(b);
			return b;
		};
		btn("Studio.MatNew", [this]() { newMaterial(); });
		dupBtn_ = btn("Studio.MatDuplicate", [this]() { duplicate(); });
		renBtn_ = btn("Studio.MatRename", [this]() { rename(); });
		delBtn_ = btn("Studio.MatDelete", [this]() { remove(); });
		l->addLayout(row);

		auto *form = new QFormLayout();
		form->setLabelAlignment(Qt::AlignRight);
		color_ = new QPushButton(this);
		connect(color_, &QPushButton::clicked, this, [this]() { pickColor(); });
		form->addRow(T("Studio.BaseColor"), color_);
		metal_ = spin(form, "Studio.Metallic", "metallic");
		rough_ = spin(form, "Studio.Roughness", "roughness");
		assignBtn_ = new QPushButton(T("Studio.MatAssign"), this);
		assignBtn_->setToolTip(T("Studio.MatAssignTip"));
		connect(assignBtn_, &QPushButton::clicked, this, [this]() { assignSelected(); });
		form->addRow("", assignBtn_);
		l->addLayout(form);

		connect(list_, &QListWidget::currentRowChanged, this, [this](int) { syncEditor(); });
		connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) { rename(); });
		connect(ed_, &Editor::sceneChanged, this, [this]() { refresh(); });
		connect(ed_, &Editor::selectionChanged, this, [this]() { followActive(); });
		refresh();
	}

	m3d_id current() const
	{
		QListWidgetItem *it = list_->currentItem();
		return it ? (m3d_id)it->data(Qt::UserRole).toUInt() : 0;
	}
	void setCurrent(m3d_id id)
	{
		for (int i = 0; i < list_->count(); i++)
			if ((m3d_id)list_->item(i)->data(Qt::UserRole).toUInt() == id) {
				list_->setCurrentRow(i);
				return;
			}
	}

	void refresh()
	{
		auto mats = listMaterials(ed_);
		std::string sig;
		for (auto &m : mats)
			sig += std::to_string(m.id) + ":" + m.name + ":" + std::to_string(m.users) + ":" +
			       std::to_string(m.color.x) + "," + std::to_string(m.color.y) + "," + std::to_string(m.color.z) +
			       "," + std::to_string(m.metallic) + "," + std::to_string(m.roughness) + ";";
		if (sig == sig_) {
			syncEditor();
			return;
		}
		sig_ = sig;
		m3d_id keep = current();
		QSignalBlocker b(list_);
		list_->clear();
		for (auto &m : mats) {
			auto *it = new QListWidgetItem(swatch(m.color, m.metallic, m.roughness),
						       QString("%1  (%2)").arg(QString::fromStdString(m.name)).arg(m.users));
			it->setData(Qt::UserRole, (uint)m.id);
			it->setToolTip(QString(T("Studio.MatUsers")).arg(m.users));
			list_->addItem(it);
		}
		if (keep)
			setCurrent(keep);
		if (!list_->currentItem() && list_->count())
			list_->setCurrentRow(0);
		syncEditor();
	}

private:
	Editor *ed_;
	MatList *list_;
	QPushButton *dupBtn_, *renBtn_, *delBtn_, *assignBtn_, *color_;
	QDoubleSpinBox *metal_, *rough_;
	std::string sig_;
	bool syncing_ = false;

	QDoubleSpinBox *spin(QFormLayout *f, const char *label, const char *key)
	{
		auto *sb = new QDoubleSpinBox(this);
		sb->setRange(0, 1);
		sb->setSingleStep(0.05);
		sb->setDecimals(2);
		sb->setKeyboardTracking(false);
		f->addRow(T(label), sb);
		std::string k = key;
		connect(sb, &QDoubleSpinBox::valueChanged, this, [this, k](double v) {
			if (syncing_ || !current())
				return;
			obs_data_t *d = obs_data_create();
			obs_data_set_double(d, k.c_str(), v);
			edit(d, "Edit Material " + k);
			obs_data_release(d);
		});
		return sb;
	}

	void edit(obs_data_t *d, const std::string &label)
	{
		m3d_id id = current();
		if (!id || !ed_->doc.scene())
			return;
		m3d_material_update(ed_->doc.scene(), id, d);
		ed_->commit(label, "mat:" + std::to_string(id) + ":" + label);
	}

	void syncEditor()
	{
		m3d_id id = current();
		bool has = id != 0;
		for (QWidget *w : std::initializer_list<QWidget *>{dupBtn_, renBtn_, delBtn_, assignBtn_, color_, metal_, rough_})
			w->setEnabled(has);
		if (!has)
			return;
		obs_data_t *d = m3d_material_get_settings(ed_->doc.scene(), id);
		if (!d)
			return;
		syncing_ = true;
		struct vec4 c;
		obs_data_get_vec4(d, "base_color", &c);
		auto b = [](float v) { return std::clamp((int)(v * 255.0f + 0.5f), 0, 255); };
		color_->setStyleSheet(QString("background-color: rgb(%1,%2,%3); border: 1px solid #555; min-height: 18px;")
					      .arg(b(c.x))
					      .arg(b(c.y))
					      .arg(b(c.z)));
		if (!metal_->hasFocus())
			metal_->setValue(obs_data_get_double(d, "metallic"));
		if (!rough_->hasFocus())
			rough_->setValue(obs_data_get_double(d, "roughness"));
		syncing_ = false;
		obs_data_release(d);
	}

	/* the list follows the active object's material */
	void followActive()
	{
		m3d_id m = nodeMaterial(ed_, ed_->active);
		if (m)
			setCurrent(m);
	}

	void newMaterial()
	{
		m3d_scene *s = ed_->doc.scene();
		if (!s)
			return;
		m3d_id id = m3d_scene_add_material(s, nullptr, nullptr);
		ed_->commit("New Material");
		setCurrent(id);
	}
	void duplicate()
	{
		m3d_id id = current();
		if (!id)
			return;
		m3d_id n = m3d_scene_duplicate_material(ed_->doc.scene(), id);
		ed_->commit("Duplicate Material");
		setCurrent(n);
	}
	void rename()
	{
		m3d_id id = current();
		if (!id)
			return;
		obs_data_t *d = m3d_material_get_settings(ed_->doc.scene(), id);
		QString old = QString::fromUtf8(d ? obs_data_get_string(d, "name") : "");
		obs_data_release(d);
		bool ok = false;
		QString nm = QInputDialog::getText(this, T("Studio.MatRename"), T("Studio.Name"), QLineEdit::Normal, old, &ok)
				     .trimmed();
		if (!ok || nm.isEmpty() || nm == old)
			return;
		m3d_scene_rename_material(ed_->doc.scene(), id, nm.toUtf8().constData());
		ed_->commit("Rename Material");
	}
	void remove()
	{
		m3d_id id = current();
		if (!id)
			return;
		size_t users = m3d_scene_material_users(ed_->doc.scene(), id);
		if (users && QMessageBox::question(this, T("Studio.MatDelete"), QString(T("Studio.MatDeleteAsk")).arg(users)) !=
				     QMessageBox::Yes)
			return;
		m3d_scene_remove_material(ed_->doc.scene(), id);
		ed_->commit("Delete Material");
	}
	void pickColor()
	{
		m3d_id id = current();
		if (!id)
			return;
		obs_data_t *d = m3d_material_get_settings(ed_->doc.scene(), id);
		struct vec4 c;
		obs_data_get_vec4(d, "base_color", &c);
		obs_data_release(d);
		QColor init = QColor::fromRgbF(std::clamp(c.x, 0.f, 1.f), std::clamp(c.y, 0.f, 1.f), std::clamp(c.z, 0.f, 1.f),
					       std::clamp(c.w, 0.f, 1.f));
		QColor q = QColorDialog::getColor(init, this, T("Studio.BaseColor"), QColorDialog::ShowAlphaChannel);
		if (!q.isValid())
			return;
		obs_data_t *u = obs_data_create();
		vec4_set(&c, (float)q.redF(), (float)q.greenF(), (float)q.blueF(), (float)q.alphaF());
		obs_data_set_vec4(u, "base_color", &c);
		edit(u, "Edit Material Color");
		obs_data_release(u);
	}
	void assignSelected()
	{
		m3d_id id = current();
		m3d_scene *s = ed_->doc.scene();
		if (!id || !s)
			return;
		int n = 0;
		for (m3d_id node : ed_->selection) {
			bool mesh = false;
			if (nodeMaterial(ed_, node, &mesh) != id && mesh && m3d_node_set_material(s, node, id))
				n++;
		}
		if (n)
			ed_->commit("Assign Material");
		emit ed_->statusMessage(QString(T("Studio.MatAssigned")).arg(n));
	}
};

QDockWidget *CreateMaterialsDock(QMainWindow *win, Editor *ed, QDockWidget *below, QWidget *viewport, QWidget *outliner)
{
	auto *dock = new QDockWidget(T("Studio.Materials"), win);
	dock->setObjectName("studioMaterials");
	dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
			  QDockWidget::DockWidgetClosable); /* View > Windows reopens it */
	dock->setWidget(new MaterialsPanel(ed, dock));
	win->addDockWidget(Qt::RightDockWidgetArea, dock);
	if (below)
		win->splitDockWidget(below, dock, Qt::Vertical);

	auto *filter = new DropFilter(ed, qobject_cast<Viewport *>(viewport), qobject_cast<QTreeWidget *>(outliner), dock);
	if (viewport) {
		viewport->setAcceptDrops(true);
		viewport->installEventFilter(filter);
	}
	if (auto *tree = qobject_cast<QTreeWidget *>(outliner)) {
		tree->viewport()->installEventFilter(filter);
		tree->setAcceptDrops(true);
	}
	/* Ctrl+L: link material from the active object to the selected ones (Blender) */
	auto *sc = new QShortcut(QKeySequence("Ctrl+L"), win);
	sc->setContext(Qt::WindowShortcut);
	QObject::connect(sc, &QShortcut::activated, win, [ed]() { LinkMaterialToSelected(ed); });
	return dock;
}

/* ------------------------------------------------------------------ properties picker */

void BuildMaterialPicker(QWidget *owner, Editor *ed, QVBoxLayout *l, m3d_id node)
{
	auto *box = new QWidget();
	auto *v = new QVBoxLayout(box);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(3);
	auto *row = new QHBoxLayout();
	row->setSpacing(3);
	auto *combo = new QComboBox();
	combo->setIconSize(QSize(16, 16));
	combo->setToolTip(T("Studio.MatPickerTip"));
	auto *single = new QPushButton(T("Studio.MatSingleUser"));
	single->setToolTip(T("Studio.MatSingleUserTip"));
	auto *add = new QPushButton("+");
	add->setMaximumWidth(28);
	add->setToolTip(T("Studio.MatNewTip"));
	row->addWidget(combo, 1);
	row->addWidget(single);
	row->addWidget(add);
	v->addLayout(row);
	auto *info = new QLabel();
	info->setStyleSheet("color: #999;");
	v->addWidget(info);
	l->addWidget(box);

	auto fill = std::make_shared<std::function<void()>>();
	*fill = [=]() {
		auto mats = listMaterials(ed);
		m3d_id cur = nodeMaterial(ed, node);
		QSignalBlocker b(combo);
		combo->clear();
		combo->addItem(T("Studio.MatOwn"), 0u);
		int sel = 0;
		size_t users = 0;
		for (auto &m : mats) {
			combo->addItem(swatch(m.color, m.metallic, m.roughness, 16),
				       QString("%1  (%2)").arg(QString::fromStdString(m.name)).arg(m.users), (uint)m.id);
			if (m.id == cur) {
				sel = combo->count() - 1;
				users = m.users;
			}
		}
		combo->setCurrentIndex(sel);
		single->setEnabled(!cur || users > 1);
		info->setText(cur ? QString(T("Studio.MatShared")).arg(users) : QString(T("Studio.MatOwnHint")));
	};
	(*fill)();
	QObject::connect(ed, &Editor::sceneChanged, combo, [fill]() { (*fill)(); });
	QObject::connect(combo, &QComboBox::currentIndexChanged, owner, [=](int) {
		AssignMaterial(ed, node, (m3d_id)combo->currentData().toUInt());
	});
	QObject::connect(single, &QPushButton::clicked, owner, [=]() {
		if (m3d_scene *s = ed->doc.scene()) {
			m3d_node_make_single_user(s, node);
			ed->commit("Make Single User");
		}
	});
	QObject::connect(add, &QPushButton::clicked, owner, [=]() {
		m3d_scene *s = ed->doc.scene();
		if (!s)
			return;
		/* new library material, starting from what the object looks like now */
		struct m3d_material m;
		{
			Lock lk(s);
			m3d_node *n = m3d_scene_get_node(s, node);
			if (!n || n->kind != M3D_NODE_MESH)
				return;
			m3d_material_copy(&m, m3d_node_material(s, n));
		}
		m3d_id id = m3d_scene_add_material(s, nullptr, &m);
		m3d_material_free(&m);
		m3d_node_set_material(s, node, id);
		ed->commit("New Material");
	});
}

/* ------------------------------------------------------------------ test hook */

static void logMaterials(Editor *ed, const char *what)
{
	for (auto &m : listMaterials(ed))
		blog(LOG_INFO, "[myobs-3d] mattest: %s: material %u '%s' users %zu color %.2f %.2f %.2f", what, m.id,
		     m.name.c_str(), m.users, m.color.x, m.color.y, m.color.z);
	m3d_scene *s = ed->doc.scene();
	Lock l(s);
	for (size_t i = 0; i < m3d_scene_node_count(s); i++) {
		m3d_node *n = m3d_scene_node_at(s, i);
		if (n->kind != M3D_NODE_MESH)
			continue;
		const m3d_material *m = m3d_node_material(s, n);
		blog(LOG_INFO, "[myobs-3d] mattest: %s: node '%s' material_id %u draws %.2f %.2f %.2f", what, n->name,
		     n->mesh.material_id, m->base_color.x, m->base_color.y, m->base_color.z);
	}
}

static void grab(StudioWindow *w, const std::string &path)
{
	QPixmap pm = w->grab();
	QImage img = pm.toImage().convertToFormat(QImage::Format_RGB32);
	Viewport *vp = w->viewport();
	const qreal dpr = pm.devicePixelRatio();
	std::string tmp = path + ".vp.png";
	if (vp->saveImage(tmp.c_str(), (uint32_t)(vp->width() * dpr), (uint32_t)(vp->height() * dpr))) {
		QImage vi(QString::fromStdString(tmp));
		QPainter p(&img);
		QPoint o = vp->mapTo(w, QPoint(0, 0));
		p.drawImage(QPoint((int)(o.x() * dpr), (int)(o.y() * dpr)), vi);
		p.end();
		QFile::remove(QString::fromStdString(tmp));
	}
	img.save(QString::fromStdString(path));
	blog(LOG_INFO, "[myobs-3d] mattest: saved %s", path.c_str());
}

static void runMaterialsTest(const std::string &dir)
{
	os_mkdirs(dir.c_str());
	StudioWindow *w = OpenStudio(nullptr);
	if (!w)
		return;
	w->resize(1500, 900);
	QPointer<StudioWindow> pw(w);
	Editor *ed = w->editor();
	auto steps = std::make_shared<std::vector<std::function<void()>>>();
	/* second run on the same collection: the saved scene must come back with the shared blue material */
	bool reload = false;
	for (auto &m : listMaterials(ed))
		if (m.name == "Shared")
			reload = true;
	if (reload) {
		steps->push_back([=]() {
			logMaterials(ed, "reloaded");
			ed->viewport->frameAll();
		});
		steps->push_back([=]() { grab(pw, dir + "/mat-3-reloaded.png"); });
	} else {
		auto cubes = std::make_shared<std::vector<m3d_id>>();
		steps->push_back([=]() {
			ed->cursor = V3(0, 0, 0);
			m3d_id ground = ed->addPrimitive(M3D_PRIM_PLANE);
			Xf x;
			ed->doc.local(ground, x);
			x.scl = V3(8, 1, 8);
			ed->doc.setLocal(ground, x);
			for (int i = 0; i < 3; i++) {
				ed->cursor = V3(-1.8f + 1.8f * i, 0.5f, 0);
				cubes->push_back(ed->addPrimitive(M3D_PRIM_CUBE));
			}
			ed->cursor = V3();
			ed->addLight(M3D_LIGHT_DIRECTIONAL);
			/* one red library material on the first cube, then Ctrl+L to the other two */
			m3d_scene *s = ed->doc.scene();
			struct m3d_material red;
			m3d_material_default(&red);
			vec4_set(&red.base_color, 0.9f, 0.1f, 0.1f, 1.0f);
			m3d_id mat = m3d_scene_add_material(s, "Shared", &red);
			AssignMaterial(ed, (*cubes)[0], mat);
			ed->setSelection({cubes->begin(), cubes->end()}, (*cubes)[0]);
			LinkMaterialToSelected(ed);
			ed->viewport->nav.yaw = 20;
			ed->viewport->nav.pitch = 25;
			ed->viewport->frameAll();
			logMaterials(ed, "red");
		});
		steps->push_back([=]() { grab(pw, dir + "/mat-1-red.png"); });
		steps->push_back([=]() {
			/* edit the shared material through the first cube's Material tab path (node update) */
			obs_data_t *d = obs_data_create();
			obs_data_t *md = obs_data_create();
			struct vec4 blue;
			vec4_set(&blue, 0.1f, 0.25f, 0.95f, 1.0f);
			obs_data_set_vec4(md, "base_color", &blue);
			obs_data_set_obj(d, "material", md);
			ed->doc.update((*cubes)[0], d);
			obs_data_release(md);
			obs_data_release(d);
			ed->commit("Edit material.base_color");
			logMaterials(ed, "blue");
			ed->doUndo();
			logMaterials(ed, "undo");
			ed->doRedo();
			logMaterials(ed, "redo");
		});
		steps->push_back([=]() {
			grab(pw, dir + "/mat-2-blue.png");
			ed->doc.store();
			obs_frontend_save();
			blog(LOG_INFO, "[myobs-3d] mattest: collection saved");
		});
	}
	auto idx = std::make_shared<size_t>(0);
	auto *timer = new QTimer(qApp);
	QObject::connect(timer, &QTimer::timeout, timer, [timer, steps, idx, pw]() {
		if (!pw || *idx >= steps->size()) {
			timer->stop();
			timer->deleteLater();
			blog(LOG_INFO, "[myobs-3d] mattest: done");
			return;
		}
		(*steps)[(*idx)++]();
	});
	timer->start(800);
}

void MaterialsTestHook()
{
	const char *dir = getenv("MYOBS_3D_MATERIALS_TEST");
	if (dir && *dir) {
		std::string d = dir;
		QTimer::singleShot(2500, [d]() { runMaterialsTest(d); });
	}
}

} // namespace ed
