/* myobs: "Remember to talk". While streaming or recording, warns when the mic has been silent
 * (or muted) for longer than N seconds: a toast, a red line at the top of the Health dock and,
 * optionally, a short beep that only plays on the monitoring device (never on stream).
 * Tools > Remember to Talk... (settings in the user config, section myobs: Talk*). */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QSpinBox>
#include <QTimer>

#include <atomic>
#include <cmath>

using namespace std;

namespace myobs {

namespace {

constexpr int BeepChannel = 59;
constexpr float LoudDb = -45.0f;

config_t *Cfg()
{
	return App()->GetUserConfig();
}

bool Enabled()
{
	return config_get_bool(Cfg(), "myobs", "TalkEnabled");
}
int Seconds()
{
	int s = (int)config_get_int(Cfg(), "myobs", "TalkSeconds");
	return s > 0 ? s : 60;
}
QString SourceName()
{
	return QString::fromUtf8(config_get_string(Cfg(), "myobs", "TalkSource"));
}
bool Sound()
{
	return config_get_bool(Cfg(), "myobs", "TalkSound");
}

bool IsMic(obs_source_t *s)
{
	const char *id = obs_source_get_unversioned_id(s);
	return strcmp(id, "wasapi_input_capture") == 0 || strcmp(id, "pulse_input_capture") == 0 ||
	       strcmp(id, "coreaudio_input_capture") == 0 || strcmp(id, "alsa_input_capture") == 0 ||
	       strcmp(id, "dshow_input") == 0;
}

/* picked source, or the first microphone (Mic/Aux first) */
OBSSource FindMic()
{
	QString name = SourceName();
	if (!name.isEmpty()) {
		OBSSourceAutoRelease s = obs_get_source_by_name(name.toUtf8().constData());
		return s.Get();
	}
	for (int ch = 3; ch <= 6; ch++) {
		OBSSourceAutoRelease s = obs_get_output_source(ch);
		if (s && IsMic(s))
			return s.Get();
	}
	OBSSource found;
	obs_enum_sources(
		[](void *p, obs_source_t *s) {
			if (IsMic(s) && (obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)) {
				*static_cast<OBSSource *>(p) = s;
				return false;
			}
			return true;
		},
		&found);
	return found;
}

/* writes a short two-tone beep wav once */
QString BeepFile()
{
	QString path = QFileInfo(QString::fromStdString((ConfigDir() / "myobs-talk-beep.wav").u8string())).absoluteFilePath();
	if (QFile::exists(path))
		return path;
	const int rate = 48000, n = rate * 3 / 10;
	QByteArray pcm;
	pcm.resize(n * 2);
	auto *samples = reinterpret_cast<int16_t *>(pcm.data());
	for (int i = 0; i < n; i++) {
		double t = (double)i / rate;
		double f = i < n / 2 ? 880.0 : 660.0;
		double env = min(1.0, min(i, n - i) / 600.0);
		samples[i] = (int16_t)(sin(2 * M_PI * f * t) * env * 9000);
	}
	auto u32 = [](QByteArray &b, uint32_t v) { b.append(reinterpret_cast<const char *>(&v), 4); };
	auto u16 = [](QByteArray &b, uint16_t v) { b.append(reinterpret_cast<const char *>(&v), 2); };
	QByteArray wav = "RIFF";
	u32(wav, 36 + pcm.size());
	wav += "WAVEfmt ";
	u32(wav, 16);
	u16(wav, 1);
	u16(wav, 1);
	u32(wav, rate);
	u32(wav, rate * 2);
	u16(wav, 2);
	u16(wav, 16);
	wav += "data";
	u32(wav, pcm.size());
	wav += pcm;
	QFile f(path);
	if (f.open(QIODevice::WriteOnly))
		f.write(wav);
	return path;
}

class Talk : public QObject {
	OBSBasic *main;
	QTimer timer;
	OBSWeakSource watched;
	obs_volmeter_t *vm = nullptr;
	atomic<float> peak{-INFINITY};
	uint64_t lastLoud = 0;
	bool warned = false;
	QPointer<QLabel> healthLabel;

	static void Cb(void *data, const float[MAX_AUDIO_CHANNELS], const float p[MAX_AUDIO_CHANNELS],
		       const float[MAX_AUDIO_CHANNELS])
	{
		auto *t = static_cast<Talk *>(data);
		float m = -INFINITY;
		for (int i = 0; i < MAX_AUDIO_CHANNELS; i++)
			if (!isnan(p[i]))
				m = max(m, p[i]);
		float cur = t->peak.load();
		while (m > cur && !t->peak.compare_exchange_weak(cur, m)) {
		}
	}

	void Detach()
	{
		if (vm) {
			obs_volmeter_remove_callback(vm, Cb, this);
			obs_volmeter_destroy(vm);
			vm = nullptr;
		}
		watched = nullptr;
	}

public:
	Talk(OBSBasic *main_) : QObject(main_), main(main_)
	{
		timer.setInterval(500);
		connect(&timer, &QTimer::timeout, this, [this]() { Tick(); });
		timer.start();
		obs_frontend_add_event_callback(OnEvent, this);
	}
	~Talk() override
	{
		obs_frontend_remove_event_callback(OnEvent, this);
		Detach();
	}

	static void OnEvent(enum obs_frontend_event event, void *data)
	{
		auto *t = static_cast<Talk *>(data);
		if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP || event == OBS_FRONTEND_EVENT_EXIT) {
			t->Detach();
			t->Clear();
			obs_set_output_source(BeepChannel, nullptr);
		}
		if (event == OBS_FRONTEND_EVENT_STREAMING_STARTED || event == OBS_FRONTEND_EVENT_RECORDING_STARTED)
			t->lastLoud = os_gettime_ns(); /* count from going live */
	}

	QLabel *HealthLabel()
	{
		if (healthLabel)
			return healthLabel;
		auto *dock = main->findChild<QDockWidget *>("myobsHealthDock");
		auto *box = dock && dock->widget() ? qobject_cast<QBoxLayout *>(dock->widget()->layout()) : nullptr;
		if (!box)
			return nullptr;
		healthLabel = new QLabel;
		healthLabel->setObjectName("myobsTalkWarning");
		healthLabel->setWordWrap(true);
		healthLabel->setStyleSheet("QLabel { background: rgba(170, 60, 40, 235); color: white; "
					   "border-radius: 4px; padding: 6px; font-weight: bold; }");
		healthLabel->hide();
		box->insertWidget(0, healthLabel);
		return healthLabel;
	}

	void Clear()
	{
		warned = false;
		if (healthLabel)
			healthLabel->hide();
	}

	void Beep()
	{
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "local_file", BeepFile().toUtf8().constData());
		obs_data_set_bool(s, "is_local_file", true);
		OBSSourceAutoRelease src = obs_source_create_private("ffmpeg_source", "myobs talk beep", s);
		obs_source_set_monitoring_enabled(src, true);
		obs_source_set_audio_mixers(src, 0); /* on no track: never on stream or recording */
		obs_set_output_source(BeepChannel, src);
		QTimer::singleShot(1500, this, []() { obs_set_output_source(BeepChannel, nullptr); });
	}

	void Tick()
	{
		bool live = obs_frontend_streaming_active() || obs_frontend_recording_active();
		if (!Enabled() || !live) {
			if (warned)
				Clear();
			lastLoud = os_gettime_ns();
			return;
		}
		OBSSource mic = FindMic();
		OBSSourceAutoRelease cur = obs_weak_source_get_source(watched);
		if (mic != cur.Get()) {
			Detach();
			if (mic) {
				vm = obs_volmeter_create(OBS_FADER_LOG);
				obs_volmeter_attach_source(vm, mic);
				obs_volmeter_add_callback(vm, Cb, this);
				watched = OBSGetWeakRef(mic);
			}
			lastLoud = os_gettime_ns();
			return;
		}
		if (!mic)
			return;
		uint64_t now = os_gettime_ns();
		bool muted = obs_source_muted(mic);
		if (!muted && peak.exchange(-INFINITY) > LoudDb) {
			lastLoud = now;
			if (warned)
				Clear();
			return;
		}
		double silent = (now - lastLoud) / 1e9;
		if (warned || silent < Seconds())
			return;
		warned = true;
		QString name = QString::fromUtf8(obs_source_get_name(mic));
		QString text = muted ? QString(T("Myobs.Talk.Muted")).arg(name, QString::number((int)silent))
				     : QString(T("Myobs.Talk.Silent")).arg(name, QString::number((int)silent));
		blog(LOG_INFO, "[myobs] talk: %s", text.toUtf8().constData());
		Notify(main, text, true);
		if (QLabel *l = HealthLabel()) {
			l->setText(text);
			l->show();
		}
		if (Sound())
			Beep();
	}
};

void ShowTalkSettings(OBSBasic *main)
{
	QDialog d(main);
	d.setObjectName("myobsTalkSettings");
	d.setWindowTitle(T("Myobs.Talk"));
	auto *form = new QFormLayout(&d);
	auto *hint = new QLabel(T("Myobs.Talk.Hint"));
	hint->setWordWrap(true);
	form->addRow(hint);
	auto *on = new QCheckBox(T("Myobs.Talk.Enable"));
	on->setChecked(Enabled());
	form->addRow(on);
	auto *secs = new QSpinBox;
	secs->setRange(5, 3600);
	secs->setSuffix(" s");
	secs->setValue(Seconds());
	form->addRow(T("Myobs.Talk.After"), secs);
	auto *src = new QComboBox;
	src->addItem(T("Myobs.Talk.Auto"), QString());
	obs_enum_sources(
		[](void *p, obs_source_t *s) {
			if (obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)
				static_cast<QComboBox *>(p)->addItem(QString::fromUtf8(obs_source_get_name(s)),
								     QString::fromUtf8(obs_source_get_name(s)));
			return true;
		},
		src);
	int idx = src->findData(SourceName());
	src->setCurrentIndex(max(idx, 0));
	form->addRow(T("Myobs.Talk.Mic"), src);
	auto *sound = new QCheckBox(T("Myobs.Talk.Sound"));
	sound->setChecked(Sound());
	form->addRow(sound);
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	form->addRow(buttons);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
	if (d.exec() != QDialog::Accepted)
		return;
	config_set_bool(Cfg(), "myobs", "TalkEnabled", on->isChecked());
	config_set_int(Cfg(), "myobs", "TalkSeconds", secs->value());
	config_set_string(Cfg(), "myobs", "TalkSource", src->currentData().toString().toUtf8().constData());
	config_set_bool(Cfg(), "myobs", "TalkSound", sound->isChecked());
	config_save_safe(Cfg(), "tmp", nullptr);
}

} // namespace

void InitRememberToTalk(OBSBasic *main)
{
	/* dev test: MYOBS_TALK_TEST=<source>:<seconds> turns it on for this run */
	QString test = qEnvironmentVariable("MYOBS_TALK_TEST");
	if (!test.isEmpty()) {
		config_set_bool(Cfg(), "myobs", "TalkEnabled", true);
		config_set_string(Cfg(), "myobs", "TalkSource", test.section(':', 0, 0).toUtf8().constData());
		config_set_int(Cfg(), "myobs", "TalkSeconds", test.section(':', 1).toInt());
		config_set_bool(Cfg(), "myobs", "TalkSound", true);
	}
	new Talk(main);
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QAction *a = new QAction(T("Myobs.Talk.Menu"), main);
	a->setObjectName("myobsTalk");
	ui->menuTools->insertAction(ui->autoConfigure, a);
	QObject::connect(a, &QAction::triggered, main, [main]() { ShowTalkSettings(main); });
}

} // namespace myobs
