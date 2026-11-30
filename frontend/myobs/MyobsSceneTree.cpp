/* myobs: Scene Tree dock (Docks > Scene Tree), like the Scene Tree View plugin.
 * Scenes in collapsible folders. Drag scenes into folders or reorder them, double click a folder
 * to rename it. Clicking a scene switches to it (to the preview in Studio Mode). Folders and
 * their order are saved in the scene collection (key "myobs_scenetree"). */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QDropEvent>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

using namespace std;

namespace myobs {

namespace {

enum { KindRole = Qt::UserRole, NameRole };
enum { KindScene = 1, KindFolder = 2 };

class Tree : public QTreeWidget {
public:
	function<void()> dropped;

protected:
	void dropEvent(QDropEvent *e) override
	{
		/* folders stay at the top level: no folders inside folders */
		QTreeWidgetItem *target = itemAt(e->position().toPoint());
		bool folderDragged = false;
		for (QTreeWidgetItem *i : selectedItems())
			folderDragged |= i->data(0, KindRole).toInt() == KindFolder;
		DropIndicatorPosition pos = dropIndicatorPosition();
		if (target && folderDragged &&
		    (target->parent() || (pos == OnItem && target->data(0, KindRole).toInt() == KindFolder))) {
			e->ignore();
			return;
		}
		if (target && pos == OnItem && target->data(0, KindRole).toInt() == KindScene) {
			e->ignore(); /* scenes can't hold scenes */
			return;
		}
		QTreeWidget::dropEvent(e);
		if (dropped)
			QTimer::singleShot(0, this, dropped);
	}
};

class SceneTreeWidget;
QPointer<SceneTreeWidget> treeInstance;

class SceneTreeWidget : public QWidget {
	OBSBasic *main;
	Tree *tree;
	OBSDataAutoRelease layout; /* saved structure, applied on refresh */
	bool refreshing = false;

public:
	SceneTreeWidget(OBSBasic *main_, QWidget *parent) : QWidget(parent), main(main_)
	{
		treeInstance = this;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		tree = new Tree;
		tree->setObjectName("myobsSceneTree");
		tree->setHeaderHidden(true);
		tree->setDragDropMode(QAbstractItemView::InternalMove);
		tree->setSelectionMode(QAbstractItemView::SingleSelection);
		tree->setContextMenuPolicy(Qt::CustomContextMenu);
		tree->setIndentation(14);
		tree->dropped = [this]() { Changed(); };
		v->addWidget(tree, 1);
		auto *row = new QHBoxLayout;
		auto *add = new QPushButton(T("Myobs.Tree.NewFolder"));
		add->setObjectName("myobsTreeNewFolder");
		row->addWidget(add);
		row->addStretch();
		v->addLayout(row);

		connect(add, &QPushButton::clicked, this, [this]() { NewFolder(); });
		connect(tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item) { Activate(item); });
		connect(tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item) {
			if (item->data(0, KindRole).toInt() == KindFolder)
				Rename(item);
		});
		connect(tree, &QTreeWidget::itemExpanded, this, [this]() { Changed(); });
		connect(tree, &QTreeWidget::itemCollapsed, this, [this]() { Changed(); });
		connect(tree, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
			QTreeWidgetItem *item = tree->itemAt(pos);
			QMenu menu(this);
			menu.addAction(T("Myobs.Tree.NewFolder"), this, [this]() { NewFolder(); });
			if (item && item->data(0, KindRole).toInt() == KindFolder) {
				menu.addAction(T("Myobs.Tree.Rename"), this, [this, item]() { Rename(item); });
				menu.addAction(T("Myobs.Tree.RemoveFolder"), this, [this, item]() { RemoveFolder(item); });
			}
			if (item && item->data(0, KindRole).toInt() == KindScene && item->parent()) {
				menu.addAction(T("Myobs.Tree.MoveOut"), this, [this, item]() {
					QTreeWidgetItem *p = item->parent();
					p->removeChild(item);
					tree->insertTopLevelItem(tree->indexOfTopLevelItem(p) + 1, item);
					Changed();
				});
			}
			menu.exec(tree->viewport()->mapToGlobal(pos));
		});

		obs_frontend_add_event_callback(OnEvent, this);
		AddCollectionData(
			main, "myobs_scenetree",
			[this](obs_data_t *d) {
				tree->clear(); /* other collection: start from its saved structure */
				layout = d ? obs_data_create() : nullptr;
				if (d)
					obs_data_apply(layout, d);
				QTimer::singleShot(0, this, [this]() { Refresh(); });
			},
			[this](obs_data_t *d) { SaveTo(d); });
	}

	~SceneTreeWidget() override { obs_frontend_remove_event_callback(OnEvent, this); }

	static void OnEvent(enum obs_frontend_event event, void *data)
	{
		auto *w = static_cast<SceneTreeWidget *>(data);
		switch (event) {
		case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
		case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
			w->Refresh();
			break;
		case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
		case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
		case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
			w->MarkCurrent();
			break;
		default:
			break;
		}
	}

	QTreeWidgetItem *MakeFolder(const QString &name, bool expanded)
	{
		auto *f = new QTreeWidgetItem(QStringList{name});
		f->setData(0, KindRole, KindFolder);
		f->setData(0, NameRole, name);
		f->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
		f->setIcon(0, style()->standardIcon(QStyle::SP_DirIcon));
		QFont font = f->font(0);
		font.setBold(true);
		f->setFont(0, font);
		f->setData(0, Qt::UserRole + 5, expanded);
		return f;
	}

	QTreeWidgetItem *MakeScene(const QString &name)
	{
		auto *s = new QTreeWidgetItem(QStringList{name});
		s->setData(0, KindRole, KindScene);
		s->setData(0, NameRole, name);
		s->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
		return s;
	}

	/* rebuilds the tree from the saved structure plus the scenes OBS has now */
	void Refresh()
	{
		if (refreshing)
			return;
		refreshing = true;
		OBSDataAutoRelease cur = obs_data_create();
		if (tree->topLevelItemCount())
			SaveTo(cur); /* keep what the user has (folders may be empty) */
		else if (layout)
			obs_data_apply(cur, layout);

		QStringList scenes;
		char **names = obs_frontend_get_scene_names();
		for (char **n = names; n && *n; n++)
			scenes << QString::fromUtf8(*n);
		bfree(names);
		QSet<QString> placed;

		QSignalBlocker b(tree);
		tree->clear();
		OBSDataArrayAutoRelease items = obs_data_get_array(cur, "items");
		vector<pair<QTreeWidgetItem *, bool>> folders;
		for (size_t i = 0; i < obs_data_array_count(items); i++) {
			OBSDataAutoRelease o = obs_data_array_item(items, i);
			if (obs_data_has_user_value(o, "folder")) {
				QTreeWidgetItem *f = MakeFolder(QString::fromUtf8(obs_data_get_string(o, "folder")),
								obs_data_get_bool(o, "expanded"));
				OBSDataArrayAutoRelease children = obs_data_get_array(o, "scenes");
				for (size_t j = 0; j < obs_data_array_count(children); j++) {
					OBSDataAutoRelease c = obs_data_array_item(children, j);
					QString n = QString::fromUtf8(obs_data_get_string(c, "name"));
					if (scenes.contains(n) && !placed.contains(n)) {
						f->addChild(MakeScene(n));
						placed.insert(n);
					}
				}
				tree->addTopLevelItem(f);
				folders.push_back({f, obs_data_get_bool(o, "expanded")});
			} else {
				QString n = QString::fromUtf8(obs_data_get_string(o, "scene"));
				if (scenes.contains(n) && !placed.contains(n)) {
					tree->addTopLevelItem(MakeScene(n));
					placed.insert(n);
				}
			}
		}
		for (const QString &n : scenes) /* new scenes go to the end */
			if (!placed.contains(n))
				tree->addTopLevelItem(MakeScene(n));
		for (auto &f : folders)
			f.first->setExpanded(f.second);
		refreshing = false;
		MarkCurrent();
	}

	void SaveTo(obs_data_t *d)
	{
		OBSDataArrayAutoRelease items = obs_data_array_create();
		for (int i = 0; i < tree->topLevelItemCount(); i++) {
			QTreeWidgetItem *it = tree->topLevelItem(i);
			OBSDataAutoRelease o = obs_data_create();
			if (it->data(0, KindRole).toInt() == KindFolder) {
				obs_data_set_string(o, "folder", it->text(0).toUtf8().constData());
				obs_data_set_bool(o, "expanded", it->isExpanded());
				OBSDataArrayAutoRelease children = obs_data_array_create();
				for (int j = 0; j < it->childCount(); j++) {
					OBSDataAutoRelease c = obs_data_create();
					obs_data_set_string(c, "name",
							    it->child(j)->data(0, NameRole).toString().toUtf8().constData());
					obs_data_array_push_back(children, c);
				}
				obs_data_set_array(o, "scenes", children);
			} else {
				obs_data_set_string(o, "scene", it->data(0, NameRole).toString().toUtf8().constData());
			}
			obs_data_array_push_back(items, o);
		}
		obs_data_set_array(d, "items", items);
	}

	void Changed()
	{
		if (refreshing)
			return;
		obs_frontend_save();
	}

	void MarkCurrent()
	{
		OBSSourceAutoRelease cur = obs_frontend_preview_program_mode_active()
						   ? obs_frontend_get_current_preview_scene()
						   : obs_frontend_get_current_scene();
		QString name = cur ? QString::fromUtf8(obs_source_get_name(cur)) : QString();
		QTreeWidgetItemIterator it(tree);
		for (; *it; ++it) {
			QTreeWidgetItem *item = *it;
			if (item->data(0, KindRole).toInt() != KindScene)
				continue;
			bool on = item->data(0, NameRole).toString() == name;
			QFont f = item->font(0);
			f.setBold(on);
			item->setFont(0, f);
			if (on) {
				QSignalBlocker b(tree);
				tree->setCurrentItem(item);
			}
		}
	}

	void Activate(QTreeWidgetItem *item)
	{
		if (item->data(0, KindRole).toInt() != KindScene)
			return;
		OBSSourceAutoRelease s = obs_get_source_by_name(item->data(0, NameRole).toString().toUtf8().constData());
		if (!s)
			return;
		if (obs_frontend_preview_program_mode_active())
			obs_frontend_set_current_preview_scene(s);
		else
			obs_frontend_set_current_scene(s);
	}

	void NewFolder(const QString &preset = QString())
	{
		QString name = preset;
		if (name.isEmpty()) {
			bool ok = false;
			name = QInputDialog::getText(this, T("Myobs.Tree.NewFolder"), T("Myobs.Tree.FolderName"),
						     QLineEdit::Normal, T("Myobs.Tree.DefaultFolder"), &ok)
				       .trimmed();
			if (!ok || name.isEmpty())
				return;
		}
		QTreeWidgetItem *f = MakeFolder(name, true);
		tree->insertTopLevelItem(0, f);
		f->setExpanded(true);
		/* a selected root scene goes straight into the new folder */
		QTreeWidgetItem *sel = tree->currentItem();
		if (sel && sel != f && !sel->parent() && sel->data(0, KindRole).toInt() == KindScene && preset.isEmpty()) {
			tree->takeTopLevelItem(tree->indexOfTopLevelItem(sel));
			f->addChild(sel);
		}
		Changed();
	}

	void Rename(QTreeWidgetItem *item)
	{
		bool ok = false;
		QString name = QInputDialog::getText(this, T("Myobs.Tree.Rename"), T("Myobs.Tree.FolderName"),
						     QLineEdit::Normal, item->text(0), &ok)
				       .trimmed();
		if (ok && !name.isEmpty()) {
			item->setText(0, name);
			Changed();
		}
	}

	void RemoveFolder(QTreeWidgetItem *f)
	{
		int at = tree->indexOfTopLevelItem(f);
		QList<QTreeWidgetItem *> kids = f->takeChildren();
		delete tree->takeTopLevelItem(at);
		for (int i = 0; i < kids.size(); i++)
			tree->insertTopLevelItem(at + i, kids[i]);
		Changed();
	}

	/* test hook: folder:<name>:<scene>[:<scene>...], collapse:<name>, log */
	void Test(const QString &arg)
	{
		QStringList parts = arg.split(':');
		if (parts.value(0) == "folder") {
			NewFolder(parts.value(1));
			QTreeWidgetItem *f = tree->topLevelItem(0);
			for (int i = 2; i < parts.size(); i++)
				for (int j = 0; j < tree->topLevelItemCount(); j++) {
					QTreeWidgetItem *s = tree->topLevelItem(j);
					if (s->data(0, KindRole).toInt() == KindScene && s->text(0) == parts[i]) {
						tree->takeTopLevelItem(j);
						f->addChild(s);
						break;
					}
				}
			f->setExpanded(true);
			Changed();
		} else if (parts.value(0) == "collapse") {
			for (int j = 0; j < tree->topLevelItemCount(); j++)
				if (tree->topLevelItem(j)->text(0) == parts.value(1))
					tree->topLevelItem(j)->setExpanded(false);
		} else if (parts.value(0) == "click") {
			QTreeWidgetItemIterator it(tree);
			for (; *it; ++it)
				if ((*it)->text(0) == parts.value(1))
					Activate(*it);
		}
		OBSDataAutoRelease d = obs_data_create();
		SaveTo(d);
		QString json = QString::fromUtf8(obs_data_get_json(d)).simplified();
		blog(LOG_INFO, "[myobs] uitest tree: %s", json.toUtf8().constData());
	}
};

} // namespace

QDockWidget *CreateSceneTreeDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsSceneTreeDock");
	dock->setWindowTitle(T("Myobs.Tree"));
	dock->setWidget(new SceneTreeWidget(main, dock));
	dock->setMinimumWidth(180);
	dock->setVisible(false);
	return dock;
}

void TreeTest(const QString &arg)
{
	if (treeInstance)
		treeInstance->Test(arg);
}

} // namespace myobs
