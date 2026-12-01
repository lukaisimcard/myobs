/* myobs 3D Studio: Modifiers section (see ed-modifiers.hpp). */
#include "ed-modifiers.hpp"
#include "ed-editor.hpp"
#include "scene/modifiers.h"
#include "render/renderer.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <functional>
#include <string>
#include <vector>

namespace ed {

namespace {

/* plain copy of one modifier for the UI (no pointers) */
struct ModInfo {
	struct m3d_modifier m;
	std::string texture;
	uint32_t bakeVerts = 0, bakeTris = 0;
};

class ModifiersSection : public QGroupBox {
public:
	ModifiersSection(Editor *ed, m3d_id id) : QGroupBox(QString::fromUtf8("Modifiers")), ed_(ed), id_(id)
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 6, 4, 4);
		v->setSpacing(4);
		auto *add = new QToolButton();
		add->setText(QString::fromUtf8("Add Modifier"));
		add->setPopupMode(QToolButton::InstantPopup);
		add->setToolButtonStyle(Qt::ToolButtonTextOnly);
		add->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		auto *menu = new QMenu(add);
		const int order[] = {M3D_MOD_ARRAY,    M3D_MOD_BEVEL,         M3D_MOD_DECIMATE, M3D_MOD_MIRROR,
				     M3D_MOD_SOLIDIFY, M3D_MOD_SUBSURF,       M3D_MOD_DISPLACE, M3D_MOD_SIMPLE_DEFORM,
				     M3D_MOD_SMOOTH,   M3D_MOD_WAVE};
		for (int t : order)
			menu->addAction(QString::fromUtf8(m3d_modifier_type_label(t)), this, [this, t]() { addModifier(t); });
		add->setMenu(menu);
		v->addWidget(add);
		list_ = new QVBoxLayout();
		list_->setSpacing(4);
		v->addLayout(list_);
		rebuild();
		connect(ed_, &Editor::sceneChanged, this, [this]() {
			if (signature() != sig_)
				rebuild();
		});
	}

private:
	Editor *ed_;
	m3d_id id_;
	QVBoxLayout *list_ = nullptr;
	std::string sig_;

	struct m3d_node *node(m3d_scene *s) const
	{
		struct m3d_node *n = s ? m3d_scene_get_node(s, id_) : nullptr;
		return n && n->kind == M3D_NODE_MESH ? n : nullptr;
	}

	std::vector<ModInfo> snapshot() const
	{
		std::vector<ModInfo> out;
		m3d_scene *s = ed_->doc.scene();
		Lock l(s);
		struct m3d_node *n = node(s);
		if (!n)
			return out;
		for (size_t i = 0; i < n->mesh.modifiers.num; i++) {
			ModInfo mi;
			mi.m = n->mesh.modifiers.array[i];
			mi.texture = mi.m.texture ? mi.m.texture : "";
			if (mi.m.bake) {
				mi.bakeVerts = mi.m.bake->num_verts;
				mi.bakeTris = mi.m.bake->num_indices / 3;
			}
			mi.m.texture = nullptr;
			mi.m.bake = nullptr;
			out.push_back(mi);
		}
		return out;
	}

	std::string signature() const
	{
		std::string sig;
		for (const ModInfo &mi : snapshot()) {
			const struct m3d_modifier &m = mi.m;
			char buf[512];
			snprintf(buf, sizeof(buf), "%d%d%d%d|%d %g %d %g %g %g %u %d %d %g %g %g %d %g %d %d %d %g %g %g %g %g %g %u|",
				 m.type, m.enabled, m.show_viewport, m.expanded, m.axes, m.merge, m.count, m.offset[0],
				 m.offset[1], m.offset[2], m.object, m.levels, m.render_levels, m.thickness, m.shell_offset,
				 m.width, m.segments, m.angle, m.mode, m.axis, m.direction, m.strength, m.scale, m.midlevel,
				 m.factor, m.ratio, m.speed, mi.bakeVerts);
			sig += buf;
			sig += mi.texture + ";";
		}
		return sig;
	}

	/* edit one modifier inside the lock, then record an undo step */
	void modify(int idx, const std::string &label, const std::string &field,
		    const std::function<void(struct m3d_modifier *)> &fn, bool rebuildAfter = false)
	{
		m3d_scene *s = ed_->doc.scene();
		{
			Lock l(s);
			struct m3d_node *n = node(s);
			if (!n || idx < 0 || (size_t)idx >= n->mesh.modifiers.num)
				return;
			fn(&n->mesh.modifiers.array[idx]);
			m3d_scene_changed(s, M3D_CHANGE_NODE, id_);
		}
		sig_ = signature();
		ed_->commit(label, field.empty() ? std::string() : "mod:" + std::to_string(id_) + ":" + std::to_string(idx) + ":" + field);
		if (rebuildAfter)
			rebuild();
	}

	/* structural edit of the whole stack */
	void restack(const std::string &label, const std::function<bool(struct m3d_node *, m3d_scene *)> &fn)
	{
		m3d_scene *s = ed_->doc.scene();
		bool ok = false;
		{
			Lock l(s);
			struct m3d_node *n = node(s);
			if (n)
				ok = fn(n, s);
			if (ok)
				m3d_scene_changed(s, M3D_CHANGE_NODE, id_);
		}
		if (!ok)
			return;
		sig_ = signature();
		ed_->commit(label);
		rebuild();
	}

	void addModifier(int type)
	{
		restack("Add Modifier", [type](struct m3d_node *n, m3d_scene *) {
			struct m3d_modifier m;
			m3d_modifier_default(&m, type);
			da_push_back(n->mesh.modifiers, &m);
			return true;
		});
	}

	void move(int idx, int dir)
	{
		restack("Move Modifier", [idx, dir](struct m3d_node *n, m3d_scene *) {
			int to = idx + dir;
			auto &a = n->mesh.modifiers;
			if (idx < 0 || to < 0 || (size_t)idx >= a.num || (size_t)to >= a.num)
				return false;
			if (a.array[idx].type == M3D_MOD_BAKED || a.array[to].type == M3D_MOD_BAKED)
				return false; /* the applied mesh stays first */
			std::swap(a.array[idx], a.array[to]);
			return true;
		});
	}

	void duplicate(int idx)
	{
		restack("Duplicate Modifier", [idx](struct m3d_node *n, m3d_scene *) {
			auto &a = n->mesh.modifiers;
			if (idx < 0 || (size_t)idx >= a.num || a.array[idx].type == M3D_MOD_BAKED)
				return false;
			struct m3d_modifier c;
			m3d_modifier_copy(&c, &a.array[idx]);
			da_insert(a, (size_t)idx + 1, &c);
			return true;
		});
	}

	void remove(int idx)
	{
		restack("Delete Modifier", [idx](struct m3d_node *n, m3d_scene *) {
			auto &a = n->mesh.modifiers;
			if (idx < 0 || (size_t)idx >= a.num)
				return false;
			m3d_modifier_free(&a.array[idx]);
			da_erase(a, (size_t)idx);
			return true;
		});
	}

	void apply(int idx)
	{
		bool first = true;
		restack("Apply Modifier", [idx, &first](struct m3d_node *n, m3d_scene *s) {
			for (int i = 0; i < idx; i++)
				if (n->mesh.modifiers.array[i].type != M3D_MOD_BAKED)
					first = false;
			m3d_asset *base = m3d_node_asset(n, false);
			return m3d_modifiers_apply(s, n, base, idx);
		});
		if (!first)
			emit ed_->statusMessage(
				QString::fromUtf8("Applied modifier was not first: the result may differ from the stack"));
	}

	void clearList()
	{
		while (QLayoutItem *it = list_->takeAt(0)) {
			if (it->widget())
				it->widget()->deleteLater();
			delete it;
		}
	}

	QToolButton *tool(QHBoxLayout *h, const char *glyph, const char *tip, std::function<void()> fn)
	{
		auto *b = new QToolButton();
		b->setText(QString::fromUtf8(glyph));
		b->setToolTip(QString::fromUtf8(tip));
		b->setAutoRaise(true);
		connect(b, &QToolButton::clicked, this, [fn]() { fn(); });
		h->addWidget(b);
		return b;
	}

	void rebuild()
	{
		sig_ = signature();
		clearList();
		std::vector<ModInfo> mods = snapshot();
		if (mods.empty()) {
			auto *hint = new QLabel(QString::fromUtf8("No modifiers. Static stacks are computed once and cost nothing per frame."));
			hint->setWordWrap(true);
			hint->setStyleSheet("color: #999;");
			list_->addWidget(hint);
			return;
		}
		for (int i = 0; i < (int)mods.size(); i++)
			list_->addWidget(buildItem(i, mods[i], (int)mods.size()));
	}

	QWidget *buildItem(int idx, const ModInfo &mi, int total)
	{
		const struct m3d_modifier &m = mi.m;
		auto *fr = new QFrame();
		fr->setFrameShape(QFrame::StyledPanel);
		auto *v = new QVBoxLayout(fr);
		v->setContentsMargins(4, 2, 4, 4);
		v->setSpacing(2);
		auto *head = new QHBoxLayout();
		head->setSpacing(1);
		v->addLayout(head);

		if (m.type == M3D_MOD_BAKED) {
			auto *lab = new QLabel(QString::fromUtf8("Applied mesh: %1 vertices, %2 triangles").arg(mi.bakeVerts).arg(mi.bakeTris));
			lab->setToolTip(QString::fromUtf8("Geometry baked by Apply. Delete it to go back to the original shape."));
			head->addWidget(lab, 1);
			tool(head, "\u2715", "Delete (restore the original mesh)", [this, idx]() { remove(idx); });
			return fr;
		}

		tool(head, m.expanded ? "\u25BE" : "\u25B8", "Show / hide settings", [this, idx]() {
			/* UI state only: no undo step */
			m3d_scene *s = ed_->doc.scene();
			{
				Lock l(s);
				struct m3d_node *n = node(s);
				if (!n || (size_t)idx >= n->mesh.modifiers.num)
					return;
				n->mesh.modifiers.array[idx].expanded = !n->mesh.modifiers.array[idx].expanded;
			}
			rebuild();
		});
		auto *title = new QLabel(QString::fromUtf8(m3d_modifier_type_label(m.type)));
		QFont f = title->font();
		f.setBold(true);
		title->setFont(f);
		head->addWidget(title, 1);
		auto *eye = tool(head, "\U0001F441", "Show in viewport", [this, idx]() {
			modify(idx, "Toggle Modifier Viewport", "", [](struct m3d_modifier *x) { x->show_viewport = !x->show_viewport; }, true);
		});
		eye->setCheckable(true);
		eye->setChecked(m.show_viewport);
		auto *cam = tool(head, "\U0001F4F7", "Show in render (OBS output)", [this, idx]() {
			modify(idx, "Toggle Modifier Render", "", [](struct m3d_modifier *x) { x->enabled = !x->enabled; }, true);
		});
		cam->setCheckable(true);
		cam->setChecked(m.enabled);
		auto *up = tool(head, "\u25B2", "Move up", [this, idx]() { move(idx, -1); });
		auto *dn = tool(head, "\u25BC", "Move down", [this, idx]() { move(idx, 1); });
		up->setEnabled(idx > 0);
		dn->setEnabled(idx + 1 < total);
		tool(head, "\u29C9", "Duplicate", [this, idx]() { duplicate(idx); });
		tool(head, "\u2713", "Apply (bake into the mesh)", [this, idx]() { apply(idx); });
		tool(head, "\u2715", "Delete", [this, idx]() { remove(idx); });

		if (!m.expanded)
			return fr;
		auto *form = new QFormLayout();
		form->setLabelAlignment(Qt::AlignRight);
		form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		v->addLayout(form);
		buildParams(form, idx, mi);
		return fr;
	}

	/* ---- param widgets bound to struct fields ---- */

	void num(QFormLayout *form, int idx, const char *label, float m3d_modifier::*fld, float val, double mn, double mx,
		 double step, int dec, const char *suffix = nullptr)
	{
		auto *sb = new QDoubleSpinBox();
		sb->setRange(mn, mx);
		sb->setSingleStep(step);
		sb->setDecimals(dec);
		sb->setKeyboardTracking(false);
		if (suffix)
			sb->setSuffix(QString::fromUtf8(suffix));
		sb->setValue(val);
		std::string key = label;
		connect(sb, &QDoubleSpinBox::valueChanged, this, [this, idx, fld, key](double v) {
			modify(idx, "Edit Modifier " + key, key, [fld, v](struct m3d_modifier *x) { x->*fld = (float)v; });
		});
		form->addRow(QString::fromUtf8(label), sb);
	}

	void integer(QFormLayout *form, int idx, const char *label, int m3d_modifier::*fld, int val, int mn, int mx)
	{
		auto *sb = new QSpinBox();
		sb->setRange(mn, mx);
		sb->setKeyboardTracking(false);
		sb->setValue(val);
		std::string key = label;
		connect(sb, &QSpinBox::valueChanged, this, [this, idx, fld, key](int v) {
			modify(idx, "Edit Modifier " + key, key, [fld, v](struct m3d_modifier *x) { x->*fld = v; });
		});
		form->addRow(QString::fromUtf8(label), sb);
	}

	void choice(QFormLayout *form, int idx, const char *label, int m3d_modifier::*fld, int val,
		    const std::vector<std::pair<int, const char *>> &opts, bool rebuildAfter = false)
	{
		auto *c = new QComboBox();
		for (auto &o : opts)
			c->addItem(QString::fromUtf8(o.second), o.first);
		int i = c->findData(val);
		c->setCurrentIndex(i < 0 ? 0 : i);
		std::string key = label;
		connect(c, &QComboBox::currentIndexChanged, this, [this, idx, fld, key, c, rebuildAfter](int) {
			int v = c->currentData().toInt();
			modify(idx, "Edit Modifier " + key, key, [fld, v](struct m3d_modifier *x) { x->*fld = v; }, rebuildAfter);
		});
		form->addRow(QString::fromUtf8(label), c);
	}

	void axesRow(QFormLayout *form, int idx, int axes)
	{
		auto *row = new QWidget();
		auto *h = new QHBoxLayout(row);
		h->setContentsMargins(0, 0, 0, 0);
		const char *names[3] = {"X", "Y", "Z"};
		for (int a = 0; a < 3; a++) {
			auto *cb = new QCheckBox(QString::fromUtf8(names[a]));
			cb->setChecked(axes & (1 << a));
			connect(cb, &QCheckBox::toggled, this, [this, idx, a](bool on) {
				modify(idx, "Edit Modifier Axis", "axes", [a, on](struct m3d_modifier *x) {
					x->axes = on ? (x->axes | (1 << a)) : (x->axes & ~(1 << a));
				});
			});
			h->addWidget(cb);
		}
		h->addStretch(1);
		form->addRow(QString::fromUtf8("Axis"), row);
	}

	void offsetRow(QFormLayout *form, int idx, const float *off)
	{
		auto *row = new QWidget();
		auto *h = new QHBoxLayout(row);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(3);
		const char *ax[3] = {"X ", "Y ", "Z "};
		for (int a = 0; a < 3; a++) {
			auto *sb = new QDoubleSpinBox();
			sb->setRange(-100, 100);
			sb->setDecimals(3);
			sb->setSingleStep(0.1);
			sb->setPrefix(QString::fromUtf8(ax[a]));
			sb->setKeyboardTracking(false);
			sb->setValue(off[a]);
			connect(sb, &QDoubleSpinBox::valueChanged, this, [this, idx, a](double v) {
				modify(idx, "Edit Modifier Offset", "offset" + std::to_string(a),
				       [a, v](struct m3d_modifier *x) { x->offset[a] = (float)v; });
			});
			h->addWidget(sb, 1);
		}
		form->addRow(QString::fromUtf8("Relative offset"), row);
	}

	void objectRow(QFormLayout *form, int idx, m3d_id cur)
	{
		auto *c = new QComboBox();
		c->addItem(QString::fromUtf8("None"), 0u);
		for (const NodeInfo &n : ed_->cache)
			if (n.id != id_)
				c->addItem(QString::fromStdString(n.name), (uint)n.id);
		int i = c->findData((uint)cur);
		c->setCurrentIndex(i < 0 ? 0 : i);
		c->setToolTip(QString::fromUtf8("Each copy is also transformed by this object's transform relative to the mesh"));
		connect(c, &QComboBox::currentIndexChanged, this, [this, idx, c](int) {
			m3d_id v = (m3d_id)c->currentData().toUInt();
			modify(idx, "Edit Modifier Offset Object", "object", [v](struct m3d_modifier *x) { x->object = v; });
		});
		form->addRow(QString::fromUtf8("Object offset"), c);
	}

	void textureRow(QFormLayout *form, int idx, const std::string &path)
	{
		auto *row = new QWidget();
		auto *h = new QHBoxLayout(row);
		h->setContentsMargins(0, 0, 0, 0);
		auto *le = new QLineEdit(QString::fromStdString(path));
		auto *br = new QPushButton("...");
		br->setMaximumWidth(32);
		h->addWidget(le, 1);
		h->addWidget(br);
		auto set = [this, idx](const QString &p) {
			std::string s = p.toStdString();
			modify(idx, "Edit Modifier Texture", "texture", [s](struct m3d_modifier *x) {
				m3d_set_str(&x->texture, s.empty() ? nullptr : s.c_str());
			});
		};
		connect(le, &QLineEdit::editingFinished, this, [le, set]() { set(le->text()); });
		connect(br, &QPushButton::clicked, this, [le, set]() {
			QString f = QFileDialog::getOpenFileName(le, QString::fromUtf8("Displacement texture"), le->text(),
								 "Images (*.png *.jpg *.jpeg *.bmp *.tga *.webp);;All files (*.*)");
			if (!f.isEmpty()) {
				le->setText(f);
				set(f);
			}
		});
		form->addRow(QString::fromUtf8("Texture"), row);
	}

	void buildParams(QFormLayout *form, int idx, const ModInfo &mi)
	{
		const struct m3d_modifier &m = mi.m;
		using M = struct m3d_modifier;
		const std::vector<std::pair<int, const char *>> axis3 = {{0, "X"}, {1, "Y"}, {2, "Z"}};
		const std::vector<std::pair<int, const char *>> dir4 = {{0, "X"}, {1, "Y"}, {2, "Z"}, {3, "Normal"}};
		switch (m.type) {
		case M3D_MOD_MIRROR:
			axesRow(form, idx, m.axes);
			num(form, idx, "Merge distance", &M::merge, m.merge, 0, 10, 0.001, 4, " m");
			break;
		case M3D_MOD_ARRAY:
			integer(form, idx, "Count", &M::count, m.count, 1, 1000);
			offsetRow(form, idx, m.offset);
			objectRow(form, idx, m.object);
			num(form, idx, "Merge distance", &M::merge, m.merge, 0, 10, 0.001, 4, " m");
			break;
		case M3D_MOD_SUBSURF:
			integer(form, idx, "Levels viewport", &M::levels, m.levels, 0, 3);
			integer(form, idx, "Levels render", &M::render_levels, m.render_levels, 0, 3);
			break;
		case M3D_MOD_SOLIDIFY:
			num(form, idx, "Thickness", &M::thickness, m.thickness, -10, 10, 0.01, 3, " m");
			num(form, idx, "Offset", &M::shell_offset, m.shell_offset, -1, 1, 0.1, 2);
			break;
		case M3D_MOD_BEVEL:
			num(form, idx, "Width", &M::width, m.width, 0, 10, 0.01, 3, " m");
			integer(form, idx, "Segments", &M::segments, m.segments, 1, 8);
			num(form, idx, "Limit angle", &M::angle, m.angle, 0, 180, 5, 1, "\u00B0");
			break;
		case M3D_MOD_DISPLACE:
			choice(form, idx, "Source", &M::mode, m.mode, {{0, "Noise"}, {1, "Texture (UV)"}}, true);
			if (m.mode == 1)
				textureRow(form, idx, mi.texture);
			else
				num(form, idx, "Noise size", &M::scale, m.scale, 0.001, 1000, 0.1, 3, " m");
			num(form, idx, "Strength", &M::strength, m.strength, -100, 100, 0.05, 3);
			num(form, idx, "Midlevel", &M::midlevel, m.midlevel, 0, 1, 0.05, 2);
			choice(form, idx, "Direction", &M::direction, m.direction, dir4);
			break;
		case M3D_MOD_SMOOTH:
			choice(form, idx, "Mode", &M::mode, m.mode, {{0, "Smooth by angle"}, {1, "Weighted (face area)"}});
			num(form, idx, "Angle", &M::angle, m.angle, 0, 180, 5, 1, "\u00B0");
			break;
		case M3D_MOD_DECIMATE:
			num(form, idx, "Ratio", &M::ratio, m.ratio, 0, 1, 0.05, 3);
			break;
		case M3D_MOD_SIMPLE_DEFORM:
			choice(form, idx, "Mode", &M::mode, m.mode, {{0, "Twist"}, {1, "Bend"}, {2, "Taper"}, {3, "Stretch"}}, true);
			if (m.mode <= 1)
				num(form, idx, "Angle", &M::angle, m.angle, -3600, 3600, 5, 1, "\u00B0");
			else
				num(form, idx, "Factor", &M::factor, m.factor, -10, 10, 0.05, 3);
			choice(form, idx, "Axis", &M::axis, m.axis, axis3);
			break;
		case M3D_MOD_WAVE:
			choice(form, idx, "Motion", &M::mode, m.mode, {{0, "Radial"}, {1, "Along X"}, {2, "Along Z"}});
			choice(form, idx, "Direction", &M::direction, m.direction, dir4);
			num(form, idx, "Height", &M::strength, m.strength, -100, 100, 0.05, 3, " m");
			num(form, idx, "Wavelength", &M::width, m.width, 0.01, 1000, 0.1, 3, " m");
			num(form, idx, "Speed", &M::speed, m.speed, -100, 100, 0.1, 2, " /s");
			{
				auto *note = new QLabel(QString::fromUtf8("Animated: this object re-renders every frame."));
				note->setStyleSheet("color: #999;");
				form->addRow("", note);
			}
			break;
		default:
			break;
		}
	}
};

} // namespace

QWidget *CreateModifiersSection(Editor *ed, m3d_id id)
{
	return new ModifiersSection(ed, id);
}

} // namespace ed
