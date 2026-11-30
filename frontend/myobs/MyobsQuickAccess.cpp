/* myobs: Quick Access dock (Docks > Quick Access), in the spirit of Quick Access Utility.
 * One searchable list of every source in the collection (with the scenes it is used in), and
 * buttons to open its properties, filters or interaction window. Star sources to keep them at
 * the top as favourites (saved in the scene collection, key "myobs_quickaccess"). */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QTimer>
#include <QVBoxLayout>

#include <map>
#include <vector>

using namespace std;

namespace myobs {

namespace {

class QuickWidget;
QPointer<QuickWidget> quickInstance;

const char *Star = "\u2605";

class QuickWidget : public QWidget {
	OBSBasic *main;
	QLineEdit *search;
	QListWidget *list;
	QPushButton *props, *filters, *interact, *fav;
	QSet<QString> favourites; /* source uuids */
	QTimer refreshTimer;
	vector<OBSSignal> signals_;

public:
	QuickWidget(OBSBasic *main_, QWidget *parent) : QWidget(parent), main(main_)
	{
		quickInstance = this;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		search = new QLineEdit;
		search->setObjectName("myobsQuickSearch");
		search->setPlaceholderText(T("Myobs.Quick.Search"));
		search->setClearButtonEnabled(true);
		v->addWidget(search);
		list = new QListWidget;
		list->setObjectName("myobsQuickList");
		list->setContextMenuPolicy(Qt::CustomContextMenu);
		v->addWidget(list, 1);
		auto *row = new QHBoxLayout;
		props = new QPushButton(T("Myobs.Quick.Properties"));
		filters = new QPushButton(T("Myobs.Quick.Filters"));
		interact = new QPushButton(T("Myobs.Quick.Interact"));
		fav = new QPushButton(T("Myobs.Quick.Star"));
		fav->setToolTip(T("Myobs.Quick.Favourite"));
		fav->setCheckable(true);
		row->addWidget(props);
		row->addWidget(filters);
		row->addWidget(interact);
		row->addWidget(fav);
		v->addLayout(row);

		connect(search, &QLineEdit::textChanged, this, [this]() { Filter(); });
		connect(list, &QListWidget::currentRowChanged, this, [this]() { UpdateButtons(); });
		connect(list, &QListWidget::itemDoubleClicked, this, [this]() { Open(0); });
		connect(props, &QPushButton::clicked, this, [this]() { Open(0); });
		connect(filters, &QPushButton::clicked, this, [this]() { Open(1); });
		connect(interact, &QPushButton::clicked, this, [this]() { Open(2); });
		connect(fav, &QPushButton::clicked, this, [this]() { ToggleFavourite(); });
		connect(list, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
			if (!list->itemAt(pos))
				return;
			QMenu menu(this);
			menu.addAction(T("Myobs.Quick.Properties"), this, [this]() { Open(0); });
			menu.addAction(T("Myobs.Quick.Filters"), this, [this]() { Open(1); });
			QAction *ia = menu.addAction(T("Myobs.Quick.Interact"), this, [this]() { Open(2); });
			ia->setEnabled(interact->isEnabled());
			menu.addSeparator();
			menu.addAction(fav->isChecked() ? T("Myobs.Quick.Unfavourite") : T("Myobs.Quick.Favourite"), this,
				       [this]() { ToggleFavourite(); });
			menu.exec(list->mapToGlobal(pos));
		});

		refreshTimer.setSingleShot(true);
		refreshTimer.setInterval(150);
		connect(&refreshTimer, &QTimer::timeout, this, [this]() { Refresh(); });
		signal_handler_t *sh = obs_get_signal_handler();
		for (const char *sig : {"source_create", "source_destroy", "source_rename"})
			signals_.emplace_back(sh, sig, SourceSignal, this);
		obs_frontend_add_event_callback(OnEvent, this);

		AddCollectionData(
			main, "myobs_quickaccess",
			[this](obs_data_t *d) {
				favourites.clear();
				OBSDataArrayAutoRelease arr = d ? obs_data_get_array(d, "favourites") : nullptr;
				for (size_t i = 0; i < obs_data_array_count(arr); i++) {
					OBSDataAutoRelease o = obs_data_array_item(arr, i);
					favourites.insert(QString::fromUtf8(obs_data_get_string(o, "uuid")));
				}
				refreshTimer.start();
			},
			[this](obs_data_t *d) {
				OBSDataArrayAutoRelease arr = obs_data_array_create();
				for (const QString &u : favourites) {
					OBSDataAutoRelease o = obs_data_create();
					obs_data_set_string(o, "uuid", u.toUtf8().constData());
					obs_data_array_push_back(arr, o);
				}
				obs_data_set_array(d, "favourites", arr);
			});
	}

	~QuickWidget() override { obs_frontend_remove_event_callback(OnEvent, this); }

	static void SourceSignal(void *data, calldata_t *)
	{
		auto *w = static_cast<QuickWidget *>(data);
		QMetaObject::invokeMethod(w, [w]() { w->refreshTimer.start(); });
	}

	static void OnEvent(enum obs_frontend_event event, void *data)
	{
		auto *w = static_cast<QuickWidget *>(data);
		if (event == OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED || event == OBS_FRONTEND_EVENT_FINISHED_LOADING ||
		    event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED)
			w->refreshTimer.start();
	}

	OBSSource Current()
	{
		QListWidgetItem *item = list->currentItem();
		if (!item)
			return nullptr;
		OBSSourceAutoRelease s =
			obs_get_source_by_uuid(item->data(Qt::UserRole).toString().toUtf8().constData());
		return s.Get();
	}

	void Open(int what)
	{
		OBSSource s = Current();
		if (!s)
			return;
		if (what == 0)
			obs_frontend_open_source_properties(s);
		else if (what == 1)
			obs_frontend_open_source_filters(s);
		else if (obs_source_get_output_flags(s) & OBS_SOURCE_INTERACTION)
			obs_frontend_open_source_interaction(s);
	}

	void ToggleFavourite()
	{
		QListWidgetItem *item = list->currentItem();
		if (!item)
			return;
		QString uuid = item->data(Qt::UserRole).toString();
		if (favourites.contains(uuid))
			favourites.remove(uuid);
		else
			favourites.insert(uuid);
		Refresh();
		for (int i = 0; i < list->count(); i++)
			if (list->item(i)->data(Qt::UserRole).toString() == uuid)
				list->setCurrentRow(i);
		obs_frontend_save();
	}

	void UpdateButtons()
	{
		OBSSource s = Current();
		props->setEnabled(s != nullptr);
		filters->setEnabled(s != nullptr);
		interact->setEnabled(s && (obs_source_get_output_flags(s) & OBS_SOURCE_INTERACTION));
		fav->setEnabled(s != nullptr);
		QSignalBlocker b(fav);
		fav->setChecked(s && favourites.contains(QString::fromUtf8(obs_source_get_uuid(s))));
	}

	void Refresh()
	{
		QString cur = list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : QString();

		/* which scenes use each source (one level deep, groups included) */
		map<string, QStringList> usedIn;
		obs_frontend_source_list scenes = {};
		obs_frontend_get_scenes(&scenes);
		for (size_t i = 0; i < scenes.sources.num; i++) {
			obs_source_t *sc = scenes.sources.array[i];
			auto data = make_pair(&usedIn, QString::fromUtf8(obs_source_get_name(sc)));
			obs_scene_enum_items(
				obs_scene_from_source(sc),
				[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
					auto *d = static_cast<pair<map<string, QStringList> *, QString> *>(p);
					obs_source_t *src = obs_sceneitem_get_source(item);
					QStringList &l = (*d->first)[obs_source_get_uuid(src)];
					if (!l.contains(d->second))
						l << d->second;
					if (obs_sceneitem_is_group(item))
						obs_sceneitem_group_enum_items(
							item,
							[](obs_scene_t *, obs_sceneitem_t *it, void *p2) {
								auto *d2 = static_cast<pair<map<string, QStringList> *, QString> *>(p2);
								QStringList &l2 =
									(*d2->first)[obs_source_get_uuid(obs_sceneitem_get_source(it))];
								if (!l2.contains(d2->second))
									l2 << d2->second;
								return true;
							},
							p);
					return true;
				},
				&data);
		}
		obs_frontend_source_list_free(&scenes);

		struct Entry {
			QString name, uuid, type, scenes;
			bool fav;
		};
		vector<Entry> entries;
		auto cb = [](void *p, obs_source_t *s) {
			auto *e = static_cast<pair<vector<Entry> *, pair<map<string, QStringList> *, QSet<QString> *>> *>(p);
			QString uuid = QString::fromUtf8(obs_source_get_uuid(s));
			auto it = e->second.first->find(obs_source_get_uuid(s));
			QString used = it != e->second.first->end() ? it->second.join(", ") : T("Myobs.Quick.Unused");
			e->first->push_back({QString::fromUtf8(obs_source_get_name(s)), uuid,
					     QString::fromUtf8(obs_source_get_display_name(obs_source_get_id(s))), used,
					     e->second.second->contains(uuid)});
			return true;
		};
		auto data = make_pair(&entries, make_pair(&usedIn, &favourites));
		obs_enum_sources(cb, &data);
		sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
			if (a.fav != b.fav)
				return a.fav;
			return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
		});

		QSignalBlocker b(list);
		list->clear();
		for (const Entry &e : entries) {
			QString text = (e.fav ? QString::fromUtf8(Star) + " " : QString()) + e.name + "\n    " + e.type +
				       "  \u00b7  " + e.scenes;
			auto *item = new QListWidgetItem(text);
			item->setData(Qt::UserRole, e.uuid);
			item->setData(Qt::UserRole + 1, (e.name + " " + e.type + " " + e.scenes).toLower());
			item->setToolTip(e.name);
			list->addItem(item);
			if (e.uuid == cur)
				list->setCurrentItem(item);
		}
		Filter();
		UpdateButtons();
	}

	void Filter()
	{
		QStringList words = search->text().toLower().split(' ', Qt::SkipEmptyParts);
		for (int i = 0; i < list->count(); i++) {
			QString hay = list->item(i)->data(Qt::UserRole + 1).toString();
			bool show = true;
			for (const QString &w : words)
				show &= hay.contains(w);
			list->item(i)->setHidden(!show);
		}
	}

	/* test hook */
	void Test(const QString &arg)
	{
		QString cmd = arg.section(':', 0, 0), v = arg.section(':', 1);
		Refresh();
		if (cmd == "search")
			search->setText(v);
		else if (cmd == "fav") {
			for (int i = 0; i < list->count(); i++)
				if (list->item(i)->toolTip() == v) {
					list->setCurrentRow(i);
					ToggleFavourite();
					break;
				}
		}
		QStringList shown;
		for (int i = 0; i < list->count(); i++)
			if (!list->item(i)->isHidden())
				shown << list->item(i)->text().section('\n', 0, 0);
		blog(LOG_INFO, "[myobs] uitest quick: %s", shown.join(" | ").toUtf8().constData());
	}
};

} // namespace

QDockWidget *CreateQuickAccessDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsQuickAccessDock");
	dock->setWindowTitle(T("Myobs.Quick"));
	dock->setWidget(new QuickWidget(main, dock));
	dock->setMinimumWidth(220);
	dock->setVisible(false);
	return dock;
}

void QuickTest(const QString &arg)
{
	if (quickInstance)
		quickInstance->Test(arg);
}

} // namespace myobs
