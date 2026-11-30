/* myobs: Downstream Keyer dock (Docks > Downstream Keyer).
 * Each keyer overlays a scene on top of every scene (logos, lower thirds, "starting soon"
 * banners) by putting a private transition on its own output channel. Show / Hide use the picked
 * transition and duration, every keyer has Show / Hide hotkeys, and everything is saved in the
 * scene collection (key "myobs_dsk"). */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <memory>
#include <vector>

using namespace std;

namespace myobs {

namespace {

constexpr int FirstChannel = 50; /* OBS uses 0 (program) and 1-6 (global audio) */
constexpr int MaxKeyers = 8;

struct Keyer {
	int id = 0;
	int channel = 0;
	string scene;
	string transition = "Fade";
	int duration = 300;
	bool visible = false;

	OBSSource tr;
	string trName; /* frontend transition tr was made from */
	obs_hotkey_pair_id hotkeys = OBS_INVALID_HOTKEY_PAIR_ID;

	QGroupBox *box = nullptr;
	QComboBox *sceneCombo = nullptr;
	QComboBox *trCombo = nullptr;
	QSpinBox *durSpin = nullptr;
	QPushButton *showBtn = nullptr;
};

class DskWidget;
QPointer<DskWidget> instance;

QStringList SceneNames()
{
	QStringList list;
	char **names = obs_frontend_get_scene_names();
	for (char **n = names; n && *n; n++)
		list << QString::fromUtf8(*n);
	bfree(names);
	return list;
}

OBSSource FindTransition(const string &name)
{
	OBSSource found;
	obs_frontend_source_list list = {};
	obs_frontend_get_transitions(&list);
	for (size_t i = 0; i < list.sources.num; i++)
		if (name == obs_source_get_name(list.sources.array[i]))
			found = list.sources.array[i];
	if (!found && list.sources.num) {
		for (size_t i = 0; i < list.sources.num; i++)
			if (strcmp(obs_source_get_id(list.sources.array[i]), "fade_transition") == 0)
				found = list.sources.array[i];
	}
	obs_frontend_source_list_free(&list);
	return found;
}

class DskWidget : public QWidget {
	OBSBasic *main;
	vector<unique_ptr<Keyer>> keyers;
	QVBoxLayout *list;
	QPushButton *addBtn;
	int nextId = 1;
	bool loading = false;

public:
	DskWidget(OBSBasic *main_, QWidget *parent) : QWidget(parent), main(main_)
	{
		instance = this;
		auto *outer = new QVBoxLayout(this);
		outer->setContentsMargins(4, 4, 4, 4);

		auto *hint = new QLabel(T("Myobs.Dsk.Hint"));
		hint->setWordWrap(true);
		outer->addWidget(hint);

		auto *scroll = new QScrollArea;
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		auto *inner = new QWidget;
		list = new QVBoxLayout(inner);
		list->setContentsMargins(0, 0, 0, 0);
		list->addStretch();
		scroll->setWidget(inner);
		outer->addWidget(scroll, 1);

		addBtn = new QPushButton(T("Myobs.Dsk.Add"));
		addBtn->setObjectName("myobsDskAdd");
		outer->addWidget(addBtn);
		connect(addBtn, &QPushButton::clicked, this, [this]() {
			Keyer *k = AddKeyer();
			if (k) {
				QStringList scenes = SceneNames();
				OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
				/* prefer a scene that is not on air, it is likely the overlay */
				for (const QString &s : scenes)
					if (!cur || s != obs_source_get_name(cur)) {
						k->scene = s.toStdString();
						break;
					}
				RefreshCombos();
				Changed();
			}
		});

		obs_frontend_add_event_callback(OnEvent, this);
		AddCollectionData(
			main, "myobs_dsk", [this](obs_data_t *d) { Load(d); }, [this](obs_data_t *d) { Save(d); });
	}

	~DskWidget() override { obs_frontend_remove_event_callback(OnEvent, this); }

	static void OnEvent(enum obs_frontend_event event, void *data)
	{
		auto *w = static_cast<DskWidget *>(data);
		if (event == OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED || event == OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED ||
		    event == OBS_FRONTEND_EVENT_FINISHED_LOADING || event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED)
			w->RefreshCombos();
	}

	void Changed()
	{
		if (!loading)
			obs_frontend_save();
	}

	Keyer *Find(int id)
	{
		for (auto &k : keyers)
			if (k->id == id)
				return k.get();
		return nullptr;
	}

	static bool HotkeyShow(void *data, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed)
	{
		return Hotkey((int)(intptr_t)data, true, pressed);
	}
	static bool HotkeyHide(void *data, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed)
	{
		return Hotkey((int)(intptr_t)data, false, pressed);
	}
	static bool Hotkey(int id, bool show, bool pressed)
	{
		if (!pressed || !instance)
			return false;
		/* may run on the hotkey thread: keyers are only touched on the UI thread */
		QMetaObject::invokeMethod(instance, [id, show]() {
			if (!instance)
				return;
			if (Keyer *k = instance->Find(id))
				instance->SetVisible(k, show);
		});
		return true;
	}

	Keyer *AddKeyer(int id = 0)
	{
		if ((int)keyers.size() >= MaxKeyers)
			return nullptr;
		auto k = make_unique<Keyer>();
		k->id = id ? id : nextId;
		nextId = max(nextId, k->id + 1);
		for (int ch = FirstChannel; ch < FirstChannel + MaxKeyers; ch++) {
			bool used = false;
			for (auto &o : keyers)
				used |= o->channel == ch;
			if (!used) {
				k->channel = ch;
				break;
			}
		}

		QString title = QString(T("Myobs.Dsk.Keyer")).arg(k->id);
		string n0 = "myobs.dsk." + to_string(k->id) + ".show", n1 = "myobs.dsk." + to_string(k->id) + ".hide";
		string d0 = QString(T("Myobs.Dsk.HotkeyShow")).arg(title).toStdString();
		string d1 = QString(T("Myobs.Dsk.HotkeyHide")).arg(title).toStdString();
		k->hotkeys = obs_hotkey_pair_register_frontend(n0.c_str(), d0.c_str(), n1.c_str(), d1.c_str(), HotkeyShow,
								HotkeyHide, (void *)(intptr_t)k->id,
								(void *)(intptr_t)k->id);

		Keyer *kp = k.get();
		k->box = new QGroupBox(title);
		k->box->setObjectName(QString("myobsDskKeyer%1").arg(k->id));
		auto *form = new QFormLayout(k->box);
		form->setContentsMargins(6, 6, 6, 6);
		k->sceneCombo = new QComboBox;
		form->addRow(T("Myobs.Dsk.Scene"), k->sceneCombo);
		auto *trRow = new QHBoxLayout;
		k->trCombo = new QComboBox;
		k->durSpin = new QSpinBox;
		k->durSpin->setRange(0, 20000);
		k->durSpin->setSingleStep(50);
		k->durSpin->setSuffix(" ms");
		k->durSpin->setValue(k->duration);
		trRow->addWidget(k->trCombo, 1);
		trRow->addWidget(k->durSpin);
		form->addRow(T("Myobs.Dsk.Transition"), trRow);

		auto *btnRow = new QHBoxLayout;
		k->showBtn = new QPushButton(T("Myobs.Dsk.Show"));
		k->showBtn->setCheckable(true);
		k->showBtn->setStyleSheet("QPushButton:checked { background: rgb(176, 48, 48); color: white; }");
		auto *remove = new QToolButton;
		remove->setText(QString::fromUtf8("\u2715"));
		remove->setToolTip(T("Myobs.Dsk.Remove"));
		btnRow->addWidget(k->showBtn, 1);
		btnRow->addWidget(remove);
		form->addRow(btnRow);

		list->insertWidget(list->count() - 1, k->box);
		keyers.push_back(std::move(k));

		connect(kp->sceneCombo, &QComboBox::activated, this, [this, kp]() {
			kp->scene = kp->sceneCombo->currentData().toString().toStdString();
			if (kp->visible)
				SetVisible(kp, true);
			Changed();
		});
		connect(kp->trCombo, &QComboBox::activated, this, [this, kp]() {
			kp->transition = kp->trCombo->currentText().toStdString();
			Changed();
		});
		connect(kp->durSpin, &QSpinBox::valueChanged, this, [this, kp](int v) {
			kp->duration = v;
			Changed();
		});
		connect(kp->showBtn, &QPushButton::clicked, this, [this, kp](bool on) { SetVisible(kp, on); });
		connect(remove, &QToolButton::clicked, this, [this, kp]() {
			RemoveKeyer(kp);
			Changed();
		});
		addBtn->setEnabled((int)keyers.size() < MaxKeyers);
		return kp;
	}

	void RemoveKeyer(Keyer *k)
	{
		obs_set_output_source(k->channel, nullptr);
		k->tr = nullptr;
		if (k->hotkeys != OBS_INVALID_HOTKEY_PAIR_ID)
			obs_hotkey_pair_unregister(k->hotkeys);
		delete k->box;
		for (auto it = keyers.begin(); it != keyers.end(); ++it)
			if (it->get() == k) {
				keyers.erase(it);
				break;
			}
		addBtn->setEnabled(true);
	}

	void RefreshCombos()
	{
		QStringList scenes = SceneNames();
		QStringList trs;
		obs_frontend_source_list tl = {};
		obs_frontend_get_transitions(&tl);
		for (size_t i = 0; i < tl.sources.num; i++)
			trs << QString::fromUtf8(obs_source_get_name(tl.sources.array[i]));
		obs_frontend_source_list_free(&tl);

		for (auto &k : keyers) {
			QSignalBlocker b1(k->sceneCombo), b2(k->trCombo);
			k->sceneCombo->clear();
			k->sceneCombo->addItem(T("Myobs.Dsk.NoScene"), QString());
			for (const QString &s : scenes)
				k->sceneCombo->addItem(s, s);
			int idx = k->sceneCombo->findData(QString::fromStdString(k->scene));
			if (idx < 0 && !k->scene.empty()) {
				/* scene was renamed or deleted: keep the name so the keyer shows what it wants */
				k->sceneCombo->addItem(QString::fromStdString(k->scene) + " (?)",
						       QString::fromStdString(k->scene));
				idx = k->sceneCombo->count() - 1;
			}
			k->sceneCombo->setCurrentIndex(max(idx, 0));

			k->trCombo->clear();
			k->trCombo->addItems(trs);
			int ti = k->trCombo->findText(QString::fromStdString(k->transition));
			k->trCombo->setCurrentIndex(max(ti, 0));
		}
	}

	bool EnsureTransition(Keyer *k)
	{
		if (k->tr && k->trName == k->transition)
			return true;
		OBSSource ft = FindTransition(k->transition);
		if (!ft)
			return false;
		OBSDataAutoRelease settings = obs_source_get_settings(ft);
		string name = "myobs DSK " + to_string(k->id);
		OBSSourceAutoRelease tr = obs_source_create_private(obs_source_get_id(ft), name.c_str(), settings);
		if (!tr)
			return false;
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		obs_transition_set_size(tr, ovi.base_width, ovi.base_height);
		obs_transition_set_alignment(tr, OBS_ALIGN_CENTER);
		obs_transition_set_scale_type(tr, OBS_TRANSITION_SCALE_ASPECT);
		if (k->tr) {
			/* keep what is on air while swapping the transition */
			OBSSourceAutoRelease cur = obs_transition_get_active_source(k->tr);
			obs_transition_set(tr, cur);
		}
		k->tr = tr.Get();
		k->trName = k->transition;
		obs_set_output_source(k->channel, k->tr);
		return true;
	}

	void SetVisible(Keyer *k, bool on)
	{
		OBSSourceAutoRelease scene = on && !k->scene.empty() ? obs_get_source_by_name(k->scene.c_str()) : nullptr;
		if (on && !scene) {
			Notify(main, T("Myobs.Dsk.PickScene"), true);
			on = false;
		}
		if (EnsureTransition(k)) {
			bool cut = strcmp(obs_source_get_id(k->tr), "cut_transition") == 0 || k->duration == 0;
			if (loading || cut)
				obs_transition_set(k->tr, scene);
			else
				obs_transition_start(k->tr, OBS_TRANSITION_MODE_AUTO, k->duration, scene);
		}
		bool changed = k->visible != on;
		k->visible = on;
		QSignalBlocker b(k->showBtn);
		k->showBtn->setChecked(on);
		k->showBtn->setText(on ? T("Myobs.Dsk.Hide") : T("Myobs.Dsk.Show"));
		if (changed) {
			blog(LOG_INFO, "[myobs] dsk: keyer %d %s '%s' (%s %d ms)", k->id, on ? "shows" : "hides",
			     k->scene.c_str(), k->transition.c_str(), k->duration);
			Changed();
		}
	}

	void Load(obs_data_t *data)
	{
		loading = true;
		while (!keyers.empty())
			RemoveKeyer(keyers.back().get());
		nextId = 1;
		if (data) {
			OBSDataArrayAutoRelease arr = obs_data_get_array(data, "keyers");
			for (size_t i = 0; i < obs_data_array_count(arr); i++) {
				OBSDataAutoRelease o = obs_data_array_item(arr, i);
				Keyer *k = AddKeyer((int)obs_data_get_int(o, "id"));
				if (!k)
					break;
				k->scene = obs_data_get_string(o, "scene");
				if (*obs_data_get_string(o, "transition"))
					k->transition = obs_data_get_string(o, "transition");
				k->duration = (int)obs_data_get_int(o, "duration");
				k->durSpin->setValue(k->duration);
				OBSDataArrayAutoRelease h0 = obs_data_get_array(o, "hotkey_show");
				OBSDataArrayAutoRelease h1 = obs_data_get_array(o, "hotkey_hide");
				obs_hotkey_pair_load(k->hotkeys, h0, h1);
				if (obs_data_get_bool(o, "visible"))
					SetVisible(k, true);
			}
			RefreshCombos();
			if (!keyers.empty())
				blog(LOG_INFO, "[myobs] dsk: loaded %d keyer(s)", (int)keyers.size());
		}
		loading = false;
	}

	void Save(obs_data_t *data)
	{
		OBSDataArrayAutoRelease arr = obs_data_array_create();
		for (auto &k : keyers) {
			OBSDataAutoRelease o = obs_data_create();
			obs_data_set_int(o, "id", k->id);
			obs_data_set_string(o, "scene", k->scene.c_str());
			obs_data_set_string(o, "transition", k->transition.c_str());
			obs_data_set_int(o, "duration", k->duration);
			obs_data_set_bool(o, "visible", k->visible);
			obs_data_array_t *h0 = nullptr, *h1 = nullptr;
			obs_hotkey_pair_save(k->hotkeys, &h0, &h1);
			obs_data_set_array(o, "hotkey_show", h0);
			obs_data_set_array(o, "hotkey_hide", h1);
			obs_data_array_release(h0);
			obs_data_array_release(h1);
			obs_data_array_push_back(arr, o);
		}
		obs_data_set_array(data, "keyers", arr);
	}

public:
	/* test hook: show/hide keyer by index */
	void TestToggle(int idx, bool on)
	{
		if (idx < (int)keyers.size())
			SetVisible(keyers[idx].get(), on);
	}
	void TestAdd(const char *scene)
	{
		if (Keyer *k = AddKeyer()) {
			k->scene = scene;
			RefreshCombos();
		}
	}
};

} // namespace

QDockWidget *CreateDownstreamKeyerDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsDskDock");
	dock->setWindowTitle(T("Myobs.Dsk"));
	dock->setWidget(new DskWidget(main, dock));
	dock->setMinimumWidth(220);
	dock->setVisible(false);
	return dock;
}

/* uitest: dsk:add:<scene>, dsk:show:<index>, dsk:hide:<index> */
void DskTest(const QString &arg)
{
	if (!instance)
		return;
	QString cmd = arg.section(':', 0, 0), v = arg.section(':', 1);
	if (cmd == "add")
		instance->TestAdd(v.toUtf8().constData());
	else if (cmd == "show" || cmd == "hide")
		instance->TestToggle(v.toInt(), cmd == "show");
}

} // namespace myobs
