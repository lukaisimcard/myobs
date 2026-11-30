/* myobs: Auto Scene Switcher dock (Docks > Auto Scene Switcher).
 * A small, plain-words take on Advanced Scene Switcher: a list of rules "when <condition> (for at
 * least N s) then <action>". Conditions: focused window title, focused program, idle time, time of
 * day, audio louder / quieter than a level, media ended. Actions: switch scene, show / hide /
 * toggle a source, start / stop recording or streaming. A rule fires once each time its condition
 * becomes true. Rules are saved in the scene collection (key "myobs_autoswitch"). */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QTimeEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace std;

namespace myobs {

namespace {

enum Cond { CondTitle, CondProcess, CondIdle, CondTime, CondLouder, CondQuieter, CondMediaEnded, CondCount };
enum Act { ActScene, ActShow, ActHide, ActToggle, ActRecStart, ActRecStop, ActStreamStart, ActStreamStop, ActCount };

const char *CondKeys[] = {"title", "process", "idle", "time", "louder", "quieter", "media_ended"};
const char *ActKeys[] = {"scene", "show", "hide", "toggle", "rec_start", "rec_stop", "stream_start", "stream_stop"};

int KeyIndex(const char *const *keys, int n, const char *key)
{
	for (int i = 0; i < n; i++)
		if (strcmp(keys[i], key) == 0)
			return i;
	return 0;
}

struct Rule {
	bool enabled = true;
	int cond = CondTitle;
	string text;        /* title / process / time (HH:mm) / audio or media source */
	double value = 0;   /* idle seconds or dB */
	double hold = 0;    /* condition must stay true this long */
	int action = ActScene;
	string scene;       /* scene to switch to, or the scene holding the source ("" = current) */
	string source;      /* source to show / hide */

	/* runtime */
	bool wasTrue = false;
	bool fired = false;
	uint64_t trueSince = 0;
};

struct Meter {
	OBSWeakSource source;
	obs_volmeter_t *vm = nullptr;
	atomic<float> peak{-INFINITY}; /* max since last read */
	float level = -INFINITY;       /* smoothed, UI thread */

	static void Cb(void *data, const float[MAX_AUDIO_CHANNELS], const float peak[MAX_AUDIO_CHANNELS],
		       const float[MAX_AUDIO_CHANNELS])
	{
		auto *m = static_cast<Meter *>(data);
		float p = -INFINITY;
		for (int i = 0; i < MAX_AUDIO_CHANNELS; i++)
			if (!isnan(peak[i]))
				p = max(p, peak[i]);
		float cur = m->peak.load();
		while (p > cur && !m->peak.compare_exchange_weak(cur, p)) {
		}
	}
	~Meter()
	{
		if (vm) {
			obs_volmeter_remove_callback(vm, Cb, this);
			obs_volmeter_destroy(vm);
		}
	}
};

struct Focus {
	string title;
	string process;
	bool own = false;
};

Focus GetFocus()
{
	Focus f;
#ifdef _WIN32
	HWND h = GetForegroundWindow();
	if (!h)
		return f;
	wchar_t buf[512];
	int n = GetWindowTextW(h, buf, 512);
	f.title = QString::fromWCharArray(buf, n).toStdString();
	DWORD pid = 0;
	GetWindowThreadProcessId(h, &pid);
	f.own = pid == GetCurrentProcessId();
	if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
		DWORD len = 512;
		if (QueryFullProcessImageNameW(p, 0, buf, &len)) {
			QString path = QString::fromWCharArray(buf, len);
			f.process = path.section('\\', -1).toStdString();
		}
		CloseHandle(p);
	}
#endif
	return f;
}

double IdleSeconds()
{
#ifdef _WIN32
	LASTINPUTINFO li = {sizeof(li)};
	if (GetLastInputInfo(&li))
		return (GetTickCount() - li.dwTime) / 1000.0;
#endif
	return 0;
}

QStringList SceneList()
{
	QStringList list;
	char **names = obs_frontend_get_scene_names();
	for (char **n = names; n && *n; n++)
		list << QString::fromUtf8(*n);
	bfree(names);
	return list;
}

QStringList SourceList(uint32_t needFlags)
{
	QStringList list;
	auto cb = [](void *data, obs_source_t *s) {
		auto *p = static_cast<pair<QStringList *, uint32_t> *>(data);
		if (!p->second || (obs_source_get_output_flags(s) & p->second))
			p->first->append(QString::fromUtf8(obs_source_get_name(s)));
		return true;
	};
	pair<QStringList *, uint32_t> data(&list, needFlags);
	obs_enum_sources(cb, &data);
	list.sort(Qt::CaseInsensitive);
	return list;
}

QString CondLabel(int c)
{
	return T(QString("Myobs.Switch.Cond.%1").arg(CondKeys[c]).toUtf8().constData());
}
QString ActLabel(int a)
{
	return T(QString("Myobs.Switch.Act.%1").arg(ActKeys[a]).toUtf8().constData());
}

QString Summary(const Rule &r)
{
	QString what = QString::fromStdString(r.text);
	QString c;
	switch (r.cond) {
	case CondIdle:
		c = CondLabel(r.cond) + QString(" %1 s").arg(r.value);
		break;
	case CondLouder:
	case CondQuieter:
		c = CondLabel(r.cond) + QString(" %1 dB (%2)").arg(r.value).arg(what);
		break;
	default:
		c = CondLabel(r.cond) + " \"" + what + "\"";
	}
	if (r.hold > 0)
		c += QString(T("Myobs.Switch.ForAtLeast")).arg(r.hold);
	QString a = ActLabel(r.action);
	if (r.action == ActScene)
		a += " \"" + QString::fromStdString(r.scene) + "\"";
	else if (r.action <= ActToggle)
		a += " \"" + QString::fromStdString(r.source) + "\"";
	return c + "  \u2192  " + a;
}

void RuleToData(const Rule &r, obs_data_t *o)
{
	obs_data_set_bool(o, "enabled", r.enabled);
	obs_data_set_string(o, "cond", CondKeys[r.cond]);
	obs_data_set_string(o, "text", r.text.c_str());
	obs_data_set_double(o, "value", r.value);
	obs_data_set_double(o, "hold", r.hold);
	obs_data_set_string(o, "action", ActKeys[r.action]);
	obs_data_set_string(o, "scene", r.scene.c_str());
	obs_data_set_string(o, "source", r.source.c_str());
}

Rule RuleFromData(obs_data_t *o)
{
	Rule r;
	obs_data_set_default_bool(o, "enabled", true);
	r.enabled = obs_data_get_bool(o, "enabled");
	r.cond = KeyIndex(CondKeys, CondCount, obs_data_get_string(o, "cond"));
	r.text = obs_data_get_string(o, "text");
	r.value = obs_data_get_double(o, "value");
	r.hold = obs_data_get_double(o, "hold");
	r.action = KeyIndex(ActKeys, ActCount, obs_data_get_string(o, "action"));
	r.scene = obs_data_get_string(o, "scene");
	r.source = obs_data_get_string(o, "source");
	return r;
}

/* ---- rule editor ---- */

bool EditRule(QWidget *parent, Rule &r)
{
	QDialog d(parent);
	d.setObjectName("myobsSwitchRule");
	d.setWindowTitle(T("Myobs.Switch.EditRule"));
	auto *form = new QFormLayout(&d);

	auto *cond = new QComboBox;
	for (int i = 0; i < CondCount; i++)
		cond->addItem(CondLabel(i));
	cond->setCurrentIndex(r.cond);
	form->addRow(T("Myobs.Switch.When"), cond);

	auto *text = new QLineEdit(QString::fromStdString(r.text));
	auto *srcCombo = new QComboBox;
	srcCombo->setEditable(true);
	auto *time = new QTimeEdit;
	time->setDisplayFormat("HH:mm");
	auto *value = new QDoubleSpinBox;
	value->setDecimals(1);
	auto *textLabel = new QLabel, *valueLabel = new QLabel;
	form->addRow(textLabel, text);
	form->addRow(T("Myobs.Switch.Source"), srcCombo);
	form->addRow(T("Myobs.Switch.Time"), time);
	form->addRow(valueLabel, value);
	auto *hold = new QDoubleSpinBox;
	hold->setRange(0, 3600);
	hold->setDecimals(1);
	hold->setSuffix(" s");
	hold->setValue(r.hold);
	form->addRow(T("Myobs.Switch.Hold"), hold);

	auto *act = new QComboBox;
	for (int i = 0; i < ActCount; i++)
		act->addItem(ActLabel(i));
	act->setCurrentIndex(r.action);
	form->addRow(T("Myobs.Switch.Then"), act);
	auto *scene = new QComboBox;
	auto *source = new QComboBox;
	source->setEditable(true);
	auto *sceneLabel = new QLabel;
	form->addRow(sceneLabel, scene);
	form->addRow(T("Myobs.Switch.Source"), source);

	auto *hint = new QLabel;
	hint->setWordWrap(true);
	form->addRow(hint);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	form->addRow(buttons);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);

	auto fillScenes = [&]() {
		scene->clear();
		if (act->currentIndex() != ActScene)
			scene->addItem(T("Myobs.Switch.CurrentScene"), QString());
		for (const QString &s : SceneList())
			scene->addItem(s, s);
		int i = scene->findData(QString::fromStdString(r.scene));
		scene->setCurrentIndex(max(i, 0));
	};
	auto fillSources = [&]() {
		/* sources of the picked scene, or every source */
		source->clear();
		QString sc = scene->currentData().toString();
		OBSSourceAutoRelease ss = sc.isEmpty() ? obs_frontend_get_current_scene()
						       : obs_get_source_by_name(sc.toUtf8().constData());
		QStringList names;
		obs_scene_enum_items(
			obs_scene_from_source(ss),
			[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
				static_cast<QStringList *>(p)->append(
					QString::fromUtf8(obs_source_get_name(obs_sceneitem_get_source(item))));
				return true;
			},
			&names);
		source->addItems(names);
		source->setCurrentText(QString::fromStdString(r.source));
	};

	auto update = [&]() {
		int c = cond->currentIndex(), a = act->currentIndex();
		bool isText = c == CondTitle || c == CondProcess;
		bool isSrc = c == CondLouder || c == CondQuieter || c == CondMediaEnded;
		bool isVal = c == CondIdle || c == CondLouder || c == CondQuieter;
		form->setRowVisible(text, isText);
		form->setRowVisible(srcCombo, isSrc);
		form->setRowVisible(time, c == CondTime);
		form->setRowVisible(value, isVal);
		form->setRowVisible(hold, c != CondTime && c != CondMediaEnded && c != CondIdle);
		textLabel->setText(c == CondTitle ? T("Myobs.Switch.TitleContains") : T("Myobs.Switch.Program"));
		text->setPlaceholderText(c == CondTitle ? "Minecraft" : "game.exe");
		if (c == CondIdle) {
			valueLabel->setText(T("Myobs.Switch.IdleFor"));
			value->setRange(1, 86400);
			value->setSuffix(" s");
		} else {
			valueLabel->setText(T("Myobs.Switch.Level"));
			value->setRange(-100, 0);
			value->setSuffix(" dB");
		}
		srcCombo->clear();
		srcCombo->addItems(SourceList(c == CondMediaEnded ? 0 : OBS_SOURCE_AUDIO));
		if (c == CondMediaEnded) {
			QStringList media;
			for (const QString &s : SourceList(0)) {
				OBSSourceAutoRelease src = obs_get_source_by_name(s.toUtf8().constData());
				if (obs_source_get_output_flags(src) & OBS_SOURCE_CONTROLLABLE_MEDIA)
					media << s;
			}
			srcCombo->clear();
			srcCombo->addItems(media);
		}
		srcCombo->setCurrentText(QString::fromStdString(r.text));
		hint->setText(T(QString("Myobs.Switch.Hint.%1").arg(CondKeys[c]).toUtf8().constData()));

		form->setRowVisible(scene, a <= ActToggle);
		form->setRowVisible(source, a >= ActShow && a <= ActToggle);
		sceneLabel->setText(a == ActScene ? T("Myobs.Switch.Scene") : T("Myobs.Switch.InScene"));
		fillScenes();
		fillSources();
		d.adjustSize();
	};

	if (r.cond == CondTime)
		time->setTime(QTime::fromString(QString::fromStdString(r.text), "HH:mm"));
	else
		time->setTime(QTime::currentTime());
	update();
	value->setValue(r.cond == CondIdle ? (r.value > 0 ? r.value : 300) : (r.value < 0 ? r.value : -40));

	QObject::connect(cond, &QComboBox::currentIndexChanged, &d, [&]() {
		r.text.clear();
		update();
		value->setValue(cond->currentIndex() == CondIdle ? 300 : -40);
	});
	QObject::connect(act, &QComboBox::currentIndexChanged, &d, [&]() { update(); });
	QObject::connect(scene, &QComboBox::activated, &d, [&]() {
		r.scene = scene->currentData().toString().toStdString();
		fillSources();
	});

	if (d.exec() != QDialog::Accepted)
		return false;
	r.cond = cond->currentIndex();
	if (r.cond == CondTitle || r.cond == CondProcess)
		r.text = text->text().trimmed().toStdString();
	else if (r.cond == CondTime)
		r.text = time->time().toString("HH:mm").toStdString();
	else
		r.text = srcCombo->currentText().toStdString();
	r.value = value->value();
	r.hold = hold->value();
	r.action = act->currentIndex();
	r.scene = r.action <= ActToggle ? scene->currentData().toString().toStdString() : "";
	r.source = r.action >= ActShow && r.action <= ActToggle ? source->currentText().toStdString() : "";
	r.wasTrue = r.fired = false;
	return true;
}

/* ---- dock ---- */

class SwitcherWidget;
QPointer<SwitcherWidget> switcherInstance;

class SwitcherWidget : public QWidget {
	OBSBasic *main;
	vector<Rule> rules;
	map<string, unique_ptr<Meter>> meters;
	QCheckBox *enabled;
	QListWidget *list;
	QLabel *status;
	QTimer timer;
	Focus lastFocus;
	bool loading = false;

public:
	SwitcherWidget(OBSBasic *main_, QWidget *parent) : QWidget(parent), main(main_)
	{
		switcherInstance = this;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		enabled = new QCheckBox(T("Myobs.Switch.Enabled"));
		enabled->setObjectName("myobsSwitchEnabled");
		v->addWidget(enabled);
		list = new QListWidget;
		list->setObjectName("myobsSwitchRules");
		list->setWordWrap(true);
		v->addWidget(list, 1);
		auto *row = new QHBoxLayout;
		auto mk = [&](const char *key, auto fn) {
			auto *b = new QPushButton(T(key));
			row->addWidget(b);
			connect(b, &QPushButton::clicked, this, fn);
			return b;
		};
		mk("Myobs.Switch.Add", [this]() {
			Rule r;
			if (EditRule(this, r)) {
				rules.push_back(r);
				Refresh(true);
			}
		});
		mk("Myobs.Switch.Edit", [this]() { EditCurrent(); });
		mk("Myobs.Switch.Remove", [this]() {
			int i = list->currentRow();
			if (i >= 0 && i < (int)rules.size()) {
				rules.erase(rules.begin() + i);
				Refresh(true);
			}
		});
		mk("\u2191", [this]() { Move(-1); });
		mk("\u2193", [this]() { Move(1); });
		v->addLayout(row);
		status = new QLabel;
		status->setWordWrap(true);
		status->setObjectName("myobsSwitchStatus");
		v->addWidget(status);

		connect(list, &QListWidget::itemDoubleClicked, this, [this]() { EditCurrent(); });
		connect(list, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
			int i = list->row(item);
			if (i >= 0 && i < (int)rules.size() && !loading) {
				rules[i].enabled = item->checkState() == Qt::Checked;
				obs_frontend_save();
			}
		});
		connect(enabled, &QCheckBox::toggled, this, [this](bool) {
			for (Rule &r : rules)
				r.wasTrue = r.fired = false;
			if (!loading)
				obs_frontend_save();
		});

		timer.setInterval(250);
		connect(&timer, &QTimer::timeout, this, [this]() { Tick(); });
		timer.start();

		AddCollectionData(
			main, "myobs_autoswitch", [this](obs_data_t *d) { Load(d); }, [this](obs_data_t *d) { Save(d); });

		/* dev test: MYOBS_UITEST_AUTOSWITCH = JSON array of rules, replaces the rules */
		QByteArray test = qgetenv("MYOBS_UITEST_AUTOSWITCH");
		if (!test.isEmpty()) {
			OBSDataAutoRelease d = obs_data_create_from_json(("{\"rules\":" + test + "}").constData());
			obs_data_set_bool(d, "enabled", true);
			Load(d);
			blog(LOG_INFO, "[myobs] uitest autoswitch: %d rule(s)", (int)rules.size());
		}
	}

	void EditCurrent()
	{
		int i = list->currentRow();
		if (i < 0 || i >= (int)rules.size())
			return;
		Rule copy = rules[i]; /* the dialog runs an event loop: rules may change meanwhile */
		if (EditRule(this, copy) && i < (int)rules.size()) {
			rules[i] = copy;
			Refresh(true);
		}
	}

	void Move(int dir)
	{
		int i = list->currentRow(), j = i + dir;
		if (i < 0 || j < 0 || j >= (int)rules.size())
			return;
		swap(rules[i], rules[j]);
		Refresh(true);
		list->setCurrentRow(j);
	}

	void Refresh(bool changed)
	{
		loading = true;
		int cur = list->currentRow();
		list->clear();
		for (const Rule &r : rules) {
			auto *item = new QListWidgetItem(Summary(r));
			item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
			item->setCheckState(r.enabled ? Qt::Checked : Qt::Unchecked);
			list->addItem(item);
		}
		list->setCurrentRow(min(cur, list->count() - 1));
		loading = false;
		if (changed)
			obs_frontend_save();
	}

	void Load(obs_data_t *data)
	{
		loading = true;
		rules.clear();
		meters.clear();
		if (data) {
			enabled->setChecked(obs_data_get_bool(data, "enabled"));
			OBSDataArrayAutoRelease arr = obs_data_get_array(data, "rules");
			for (size_t i = 0; i < obs_data_array_count(arr); i++) {
				OBSDataAutoRelease o = obs_data_array_item(arr, i);
				rules.push_back(RuleFromData(o));
			}
		} else {
			enabled->setChecked(false);
		}
		loading = false;
		Refresh(false);
	}

	void Save(obs_data_t *data)
	{
		obs_data_set_bool(data, "enabled", enabled->isChecked());
		OBSDataArrayAutoRelease arr = obs_data_array_create();
		for (const Rule &r : rules) {
			OBSDataAutoRelease o = obs_data_create();
			RuleToData(r, o);
			obs_data_array_push_back(arr, o);
		}
		obs_data_set_array(data, "rules", arr);
	}

	map<string, float> levels; /* this tick */

	float Level(const string &name)
	{
		auto cached = levels.find(name);
		if (cached != levels.end())
			return cached->second;
		float l = ReadLevel(name);
		levels[name] = l;
		return l;
	}

	float ReadLevel(const string &name)
	{
		auto &m = meters[name];
		OBSSourceAutoRelease src = m ? obs_weak_source_get_source(m->source) : nullptr;
		if (!src) {
			m.reset();
			OBSSourceAutoRelease s = obs_get_source_by_name(name.c_str());
			if (!s)
				return -INFINITY;
			m = make_unique<Meter>();
			m->source = OBSGetWeakRef(s);
			m->vm = obs_volmeter_create(OBS_FADER_LOG);
			obs_volmeter_attach_source(m->vm, s);
			obs_volmeter_add_callback(m->vm, Meter::Cb, m.get());
			return -INFINITY;
		}
		float p = m->peak.exchange(-INFINITY);
		/* fast attack, ~1 s release so speech pauses don't flicker */
		m->level = isfinite(p) && p > m->level ? p : max(m->level - 15.0f * 0.25f, isfinite(p) ? p : -100.0f);
		return m->level;
	}

	bool Evaluate(Rule &r, const Focus &f, double idle)
	{
		switch (r.cond) {
		case CondTitle:
			return !r.text.empty() &&
			       QString::fromStdString(f.title).contains(QString::fromStdString(r.text), Qt::CaseInsensitive);
		case CondProcess: {
			QString want = QString::fromStdString(r.text), have = QString::fromStdString(f.process);
			if (want.isEmpty())
				return false;
			if (!want.endsWith(".exe", Qt::CaseInsensitive))
				want += ".exe";
			return have.compare(want, Qt::CaseInsensitive) == 0;
		}
		case CondIdle:
			return idle >= r.value;
		case CondTime:
			return QTime::currentTime().toString("HH:mm").toStdString() == r.text;
		case CondLouder:
			return Level(r.text) >= r.value;
		case CondQuieter:
			return Level(r.text) < r.value;
		case CondMediaEnded: {
			OBSSourceAutoRelease s = obs_get_source_by_name(r.text.c_str());
			return s && obs_source_media_get_state(s) == OBS_MEDIA_STATE_ENDED;
		}
		}
		return false;
	}

	void Run(const Rule &r, int index)
	{
		blog(LOG_INFO, "[myobs] autoswitch: rule %d fired: %s", index + 1,
		     Summary(r).replace(QString::fromUtf8("\u2192"), "->").toUtf8().constData());
		status->setText(QString(T("Myobs.Switch.Fired")).arg(QTime::currentTime().toString("HH:mm:ss"), Summary(r)));
		switch (r.action) {
		case ActScene: {
			OBSSourceAutoRelease s = obs_get_source_by_name(r.scene.c_str());
			OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
			if (s && obs_scene_from_source(s) && s != cur)
				obs_frontend_set_current_scene(s);
			break;
		}
		case ActShow:
		case ActHide:
		case ActToggle: {
			OBSSourceAutoRelease ss = r.scene.empty() ? obs_frontend_get_current_scene()
								  : obs_get_source_by_name(r.scene.c_str());
			obs_scene_t *scene = obs_scene_from_source(ss);
			obs_sceneitem_t *item = scene ? obs_scene_find_source_recursive(scene, r.source.c_str()) : nullptr;
			if (item) {
				bool vis = r.action == ActShow ? true
					   : r.action == ActHide ? false
								 : !obs_sceneitem_visible(item);
				obs_sceneitem_set_visible(item, vis);
			}
			break;
		}
		case ActRecStart:
			if (!obs_frontend_recording_active())
				obs_frontend_recording_start();
			break;
		case ActRecStop:
			if (obs_frontend_recording_active())
				obs_frontend_recording_stop();
			break;
		case ActStreamStart:
			if (!obs_frontend_streaming_active())
				obs_frontend_streaming_start();
			break;
		case ActStreamStop:
			if (obs_frontend_streaming_active())
				obs_frontend_streaming_stop();
			break;
		}
	}

	void Tick()
	{
		if (!enabled->isChecked() || rules.empty())
			return;
		Focus f = GetFocus();
		if (f.own)
			f = lastFocus; /* clicking into myobs to edit things should not trigger rules */
		else
			lastFocus = f;
		double idle = IdleSeconds();
		levels.clear();
		uint64_t now = os_gettime_ns();
		for (size_t i = 0; i < rules.size(); i++) {
			Rule &r = rules[i];
			if (!r.enabled)
				continue;
			bool on = Evaluate(r, f, idle);
			if (on && !r.wasTrue)
				r.trueSince = now;
			if (!on)
				r.fired = false;
			r.wasTrue = on;
			if (on && !r.fired && (now - r.trueSince) / 1e9 >= r.hold) {
				r.fired = true;
				Run(r, (int)i);
			}
		}
	}
};

} // namespace

QDockWidget *CreateAutoSwitcherDock(OBSBasic *main)
{
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsAutoSwitcherDock");
	dock->setWindowTitle(T("Myobs.Switch"));
	dock->setWidget(new SwitcherWidget(main, dock));
	dock->setMinimumWidth(240);
	dock->setVisible(false);
	return dock;
}

} // namespace myobs
