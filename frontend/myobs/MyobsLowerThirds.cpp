/* myobs: Lower Thirds dock (Docks > Lower Thirds). Drives the "Lower Third (myobs)" sources
 * from plugins/myobs-record: pick one, type a name and title, Show / Hide (it animates in and
 * out by itself). Keep a list of people you show often and show one with a double click.
 * Each lower third also has Show/Hide hotkeys in Settings > Hotkeys. The list is saved in the
 * scene collection (key "myobs_lowerthirds"). */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

using namespace std;

namespace myobs {

namespace {

const char *LtId = "myobs_lower_third";

class LowerThirdsWidget;
QPointer<LowerThirdsWidget> ltInstance;

class LowerThirdsWidget : public QWidget {
	OBSBasic *main;
	QComboBox *pick;
	QLineEdit *name, *title;
	QPushButton *show, *hide, *add, *savePreset, *removePreset;
	QLabel *state;
	QListWidget *presets;
	QTimer poll, refreshTimer;
	vector<OBSSignal> signals_;

public:
	LowerThirdsWidget(OBSBasic *main_, QWidget *parent) : QWidget(parent), main(main_)
	{
		ltInstance = this;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		auto *top = new QHBoxLayout;
		pick = new QComboBox;
		pick->setObjectName("myobsLtPick");
		top->addWidget(pick, 1);
		add = new QPushButton(T("Myobs.Lt.New"));
		add->setToolTip(T("Myobs.Lt.NewTip"));
		top->addWidget(add);
		v->addLayout(top);

		auto *form = new QFormLayout;
		name = new QLineEdit;
		title = new QLineEdit;
		form->addRow(T("Myobs.Lt.Name"), name);
		form->addRow(T("Myobs.Lt.Title"), title);
		v->addLayout(form);

		auto *row = new QHBoxLayout;
		show = new QPushButton(T("Myobs.Lt.Show"));
		hide = new QPushButton(T("Myobs.Lt.Hide"));
		show->setObjectName("myobsLtShow");
		row->addWidget(show);
		row->addWidget(hide);
		state = new QLabel;
		row->addWidget(state);
		v->addLayout(row);

		auto *pl = new QLabel(T("Myobs.Lt.People"));
		pl->setWordWrap(true);
		v->addWidget(pl);
		presets = new QListWidget;
		presets->setObjectName("myobsLtPresets");
		presets->setToolTip(T("Myobs.Lt.PeopleTip"));
		v->addWidget(presets, 1);
		auto *prow = new QHBoxLayout;
		savePreset = new QPushButton(T("Myobs.Lt.SavePerson"));
		removePreset = new QPushButton(T("Myobs.Lt.RemovePerson"));
		prow->addWidget(savePreset);
		prow->addWidget(removePreset);
		v->addLayout(prow);
		auto *hint = new QLabel(T("Myobs.Lt.Hint"));
		hint->setWordWrap(true);
		hint->setStyleSheet("color: gray;");
		v->addWidget(hint);

		connect(pick, &QComboBox::currentIndexChanged, this, [this]() { LoadFields(); });
		connect(name, &QLineEdit::editingFinished, this, [this]() { Apply(); });
		connect(title, &QLineEdit::editingFinished, this, [this]() { Apply(); });
		connect(show, &QPushButton::clicked, this, [this]() {
			Apply();
			Call("show");
		});
		connect(hide, &QPushButton::clicked, this, [this]() { Call("hide"); });
		connect(add, &QPushButton::clicked, this, [this]() { NewLowerThird(); });
		connect(savePreset, &QPushButton::clicked, this, [this]() {
			if (name->text().trimmed().isEmpty())
				return;
			AddPreset(name->text().trimmed(), title->text().trimmed());
			obs_frontend_save();
		});
		connect(removePreset, &QPushButton::clicked, this, [this]() {
			delete presets->currentItem();
			obs_frontend_save();
		});
		connect(presets, &QListWidget::itemClicked, this, [this](QListWidgetItem *it) {
			name->setText(it->data(Qt::UserRole).toString());
			title->setText(it->data(Qt::UserRole + 1).toString());
		});
		connect(presets, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *it) {
			name->setText(it->data(Qt::UserRole).toString());
			title->setText(it->data(Qt::UserRole + 1).toString());
			ShowNow();
		});

		poll.setInterval(250);
		connect(&poll, &QTimer::timeout, this, [this]() { UpdateState(); });
		poll.start();
		refreshTimer.setSingleShot(true);
		refreshTimer.setInterval(150);
		connect(&refreshTimer, &QTimer::timeout, this, [this]() { Refresh(); });
		signal_handler_t *sh = obs_get_signal_handler();
		for (const char *sig : {"source_create", "source_destroy", "source_rename"})
			signals_.emplace_back(sh, sig, SourceSignal, this);

		AddCollectionData(
			main, "myobs_lowerthirds",
			[this](obs_data_t *d) {
				presets->clear();
				OBSDataArrayAutoRelease arr = d ? obs_data_get_array(d, "people") : nullptr;
				for (size_t i = 0; i < obs_data_array_count(arr); i++) {
					OBSDataAutoRelease o = obs_data_array_item(arr, i);
					AddPreset(QString::fromUtf8(obs_data_get_string(o, "name")),
						  QString::fromUtf8(obs_data_get_string(o, "title")));
				}
				refreshTimer.start();
			},
			[this](obs_data_t *d) {
				OBSDataArrayAutoRelease arr = obs_data_array_create();
				for (int i = 0; i < presets->count(); i++) {
					OBSDataAutoRelease o = obs_data_create();
					obs_data_set_string(o, "name",
							    presets->item(i)->data(Qt::UserRole).toString().toUtf8().constData());
					obs_data_set_string(o, "title",
							    presets->item(i)->data(Qt::UserRole + 1).toString().toUtf8().constData());
					obs_data_array_push_back(arr, o);
				}
				obs_data_set_array(d, "people", arr);
			});
		refreshTimer.start();
	}

	static void SourceSignal(void *data, calldata_t *cd)
	{
		auto *src = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
		if (!src || strcmp(obs_source_get_unversioned_id(src), LtId) != 0)
			return;
		auto *w = static_cast<LowerThirdsWidget *>(data);
		QMetaObject::invokeMethod(w, [w]() { w->refreshTimer.start(); });
	}

	void AddPreset(const QString &n, const QString &t)
	{
		auto *it = new QListWidgetItem(t.isEmpty() ? n : n + "  \u00b7  " + t);
		it->setData(Qt::UserRole, n);
		it->setData(Qt::UserRole + 1, t);
		presets->addItem(it);
	}

	OBSSource Current()
	{
		OBSSourceAutoRelease s = obs_get_source_by_uuid(pick->currentData().toString().toUtf8().constData());
		return s.Get();
	}

	void Refresh()
	{
		QString cur = pick->currentData().toString();
		QSignalBlocker b(pick);
		pick->clear();
		obs_enum_sources(
			[](void *p, obs_source_t *s) {
				if (strcmp(obs_source_get_unversioned_id(s), LtId) == 0)
					static_cast<QComboBox *>(p)->addItem(QString::fromUtf8(obs_source_get_name(s)),
									     QString::fromUtf8(obs_source_get_uuid(s)));
				return true;
			},
			pick);
		int idx = pick->findData(cur);
		pick->setCurrentIndex(idx >= 0 ? idx : 0);
		bool any = pick->count() > 0;
		if (!any)
			pick->addItem(T("Myobs.Lt.None"));
		pick->setEnabled(any);
		for (QWidget *w : {(QWidget *)name, (QWidget *)title, (QWidget *)show, (QWidget *)hide})
			w->setEnabled(any);
		LoadFields();
	}

	void LoadFields()
	{
		OBSSource s = Current();
		if (!s)
			return;
		OBSDataAutoRelease d = obs_source_get_settings(s);
		name->setText(QString::fromUtf8(obs_data_get_string(d, "name")));
		title->setText(QString::fromUtf8(obs_data_get_string(d, "title")));
		UpdateState();
	}

	void Apply()
	{
		OBSSource s = Current();
		if (!s)
			return;
		OBSDataAutoRelease d = obs_source_get_settings(s);
		if (name->text() == obs_data_get_string(d, "name") && title->text() == obs_data_get_string(d, "title"))
			return;
		OBSDataAutoRelease u = obs_data_create();
		obs_data_set_string(u, "name", name->text().toUtf8().constData());
		obs_data_set_string(u, "title", title->text().toUtf8().constData());
		obs_source_update(s, u);
	}

	bool Call(const char *fn, bool *shown = nullptr)
	{
		OBSSource s = Current();
		if (!s)
			return false;
		calldata_t cd = {};
		bool ok = proc_handler_call(obs_source_get_proc_handler(s), fn, &cd);
		if (shown)
			*shown = calldata_bool(&cd, "shown");
		calldata_free(&cd);
		return ok;
	}

	/* hides first if it is on screen, so the new name animates in fresh */
	void ShowNow()
	{
		bool shown = false;
		Call("get_state", &shown);
		if (shown) {
			Call("hide");
			OBSSource s = Current();
			OBSDataAutoRelease d = obs_source_get_settings(s);
			int ms = (int)obs_data_get_int(d, "anim_ms");
			QTimer::singleShot(ms + 100, this, [this]() {
				Apply();
				Call("show");
			});
			return;
		}
		Apply();
		Call("show");
	}

	void UpdateState()
	{
		/* polled every 250 ms: nothing to do while the dock is hidden, and setStyleSheet
		 * re-polishes the label, so only touch it when the state changes */
		if (!isVisible())
			return;
		bool shown = false;
		const int st = Call("get_state", &shown) ? (shown ? 1 : 0) : -1;
		if (st == lastState)
			return;
		lastState = st;
		if (st < 0) {
			state->clear();
			return;
		}
		state->setText(shown ? T("Myobs.Lt.OnScreen") : T("Myobs.Lt.Hidden"));
		state->setStyleSheet(shown ? "color: #e05050; font-weight: bold;" : "color: gray;");
	}
	int lastState = -2;

	void NewLowerThird()
	{
		OBSSourceAutoRelease sc = obs_frontend_preview_program_mode_active()
						  ? obs_frontend_get_current_preview_scene()
						  : obs_frontend_get_current_scene();
		obs_scene_t *scene = obs_scene_from_source(sc);
		if (!scene)
			return;
		QString base = T("Myobs.Lt.SourceName"), n = base;
		for (int i = 2;; i++) {
			OBSSourceAutoRelease e = obs_get_source_by_name(n.toUtf8().constData());
			if (!e)
				break;
			n = QString("%1 %2").arg(base).arg(i);
		}
		OBSDataAutoRelease s = obs_data_create();
		if (!name->text().isEmpty()) {
			obs_data_set_string(s, "name", name->text().toUtf8().constData());
			obs_data_set_string(s, "title", title->text().toUtf8().constData());
		}
		OBSSourceAutoRelease src = obs_source_create(LtId, n.toUtf8().constData(), s, nullptr);
		if (!src)
			return;
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		obs_video_info ovi;
		if (item && obs_get_video_info(&ovi)) {
			vec2 pos;
			vec2_set(&pos, ovi.base_width * 0.05f, ovi.base_height * 0.72f);
			obs_sceneitem_set_pos(item, &pos);
		}
		Refresh();
		pick->setCurrentIndex(pick->findData(QString::fromUtf8(obs_source_get_uuid(src))));
	}

	/* test hook: new | set:<name>|<title> | show | hide | person:<name>|<title> | showperson:<i> */
	void Test(const QString &arg)
	{
		QString cmd = arg.section(':', 0, 0), v = arg.section(':', 1);
		if (cmd == "new") {
			NewLowerThird();
		} else if (cmd == "set") {
			name->setText(v.section('|', 0, 0));
			title->setText(v.section('|', 1));
			Apply();
		} else if (cmd == "show") {
			Apply();
			Call("show");
		} else if (cmd == "hide") {
			Call("hide");
		} else if (cmd == "person") {
			AddPreset(v.section('|', 0, 0), v.section('|', 1));
			obs_frontend_save();
		} else if (cmd == "showperson") {
			if (QListWidgetItem *it = presets->item(v.toInt())) {
				presets->setCurrentItem(it);
				emit presets->itemDoubleClicked(it);
			}
		}
		bool shown = false;
		Call("get_state", &shown);
		blog(LOG_INFO, "[myobs] uitest lt %s: sources %d, current '%s', shown %d, people %d",
		     cmd.toUtf8().constData(), pick->isEnabled() ? pick->count() : 0,
		     pick->currentText().toUtf8().constData(), shown, presets->count());
	}
};

} // namespace

QDockWidget *CreateLowerThirdsDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsLowerThirdsDock");
	dock->setWindowTitle(T("Myobs.Lt"));
	dock->setWidget(new LowerThirdsWidget(main, dock));
	dock->setMinimumWidth(220);
	dock->setVisible(false);
	return dock;
}

void LowerThirdsTest(const QString &arg)
{
	if (ltInstance)
		ltInstance->Test(arg);
}

} // namespace myobs
