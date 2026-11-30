/* Multistream (myobs): extra RTMP outputs next to the main stream.
 *
 * Each target is an rtmp_output with a private rtmp_custom service. It either shares the main
 * stream's encoders (no extra CPU/GPU cost) or runs its own encoder of the same type with its own
 * bitrate. Enabled targets start when the main stream starts and stop when it stops; the dock
 * can also start/stop them by hand. Settings live in plugin_config/myobs-tools/multistream.json. */

#include "multistream.hpp"
#include "myobs-tools.h"

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

static QString T(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

struct Platform {
	const char *id;
	const char *label;
	const char *server;
};

static const Platform platforms[] = {
	{"twitch", "Twitch", "rtmp://live.twitch.tv/app"},
	{"youtube", "YouTube", "rtmp://a.rtmp.youtube.com/live2"},
	{"facebook", "Facebook", "rtmps://live-api-s.facebook.com:443/rtmp/"},
	{"custom", "Custom", ""},
};

static const Platform *find_platform(const QString &id)
{
	for (const Platform &p : platforms)
		if (id == p.id)
			return &p;
	return &platforms[3];
}

static QPointer<MultistreamDock> g_dock;

/* ------------------------------------------------------------------------- */
/* output signals (called on output threads, forwarded to the UI thread)      */

static void post_status(obs_output_t *output, const QString &status)
{
	if (!g_dock)
		return;
	QMetaObject::invokeMethod(g_dock.data(), "OutputStatus", Qt::QueuedConnection, Q_ARG(void *, output),
				  Q_ARG(QString, status));
}

static void on_output_start(void *, calldata_t *cd)
{
	post_status((obs_output_t *)calldata_ptr(cd, "output"), T("Multistream.Status.Live"));
}

static void on_output_reconnect(void *, calldata_t *cd)
{
	post_status((obs_output_t *)calldata_ptr(cd, "output"), T("Multistream.Status.Reconnecting"));
}

static QString stop_reason(obs_output_t *output, long long code)
{
	const char *key = nullptr;
	switch (code) {
	case OBS_OUTPUT_SUCCESS:
		return T("Multistream.Status.Off");
	case OBS_OUTPUT_BAD_PATH:
		key = "Multistream.Error.BadPath";
		break;
	case OBS_OUTPUT_CONNECT_FAILED:
		key = "Multistream.Error.ConnectFailed";
		break;
	case OBS_OUTPUT_INVALID_STREAM:
		key = "Multistream.Error.InvalidStream";
		break;
	case OBS_OUTPUT_DISCONNECTED:
		key = "Multistream.Error.Disconnected";
		break;
	case OBS_OUTPUT_ENCODE_ERROR:
		key = "Multistream.Error.Encode";
		break;
	default:
		key = "Multistream.Error.Generic";
		break;
	}
	QString s = T(key);
	const char *last = output ? obs_output_get_last_error(output) : nullptr;
	if (last && *last)
		s += QStringLiteral(" (%1)").arg(QString::fromUtf8(last));
	return s;
}

static void on_output_stop(void *, calldata_t *cd)
{
	obs_output_t *output = (obs_output_t *)calldata_ptr(cd, "output");
	post_status(output, stop_reason(output, calldata_int(cd, "code")));
}

static void connect_signals(obs_output_t *output, bool connect)
{
	signal_handler_t *sh = obs_output_get_signal_handler(output);
	if (connect) {
		signal_handler_connect(sh, "start", on_output_start, nullptr);
		signal_handler_connect(sh, "reconnect", on_output_reconnect, nullptr);
		signal_handler_connect(sh, "stop", on_output_stop, nullptr);
	} else {
		signal_handler_disconnect(sh, "start", on_output_start, nullptr);
		signal_handler_disconnect(sh, "reconnect", on_output_reconnect, nullptr);
		signal_handler_disconnect(sh, "stop", on_output_stop, nullptr);
	}
}

/* ------------------------------------------------------------------------- */

MultistreamDock::MultistreamDock(QWidget *parent) : QWidget(parent)
{
	setObjectName("myobsMultistreamDock");

	list = new QListWidget(this);
	list->setSelectionMode(QAbstractItemView::SingleSelection);

	addButton = new QPushButton(T("Multistream.Add"), this);
	editButton = new QPushButton(T("Multistream.Edit"), this);
	removeButton = new QPushButton(T("Multistream.Remove"), this);
	startButton = new QPushButton(T("Multistream.StartAll"), this);

	hint = new QLabel(T("Multistream.Hint"), this);
	hint->setWordWrap(true);
	hint->setStyleSheet("color: palette(mid);");

	auto *buttons = new QHBoxLayout();
	buttons->addWidget(addButton);
	buttons->addWidget(editButton);
	buttons->addWidget(removeButton);
	buttons->addStretch();
	buttons->addWidget(startButton);

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(4, 4, 4, 4);
	layout->addWidget(list, 1);
	layout->addLayout(buttons);
	layout->addWidget(hint);

	connect(addButton, &QPushButton::clicked, this, &MultistreamDock::AddTarget);
	connect(editButton, &QPushButton::clicked, this, &MultistreamDock::EditTarget);
	connect(removeButton, &QPushButton::clicked, this, &MultistreamDock::RemoveTarget);
	connect(startButton, &QPushButton::clicked, this, &MultistreamDock::StartStopClicked);
	connect(list, &QListWidget::itemChanged, this, &MultistreamDock::ItemChanged);
	connect(list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) { EditTarget(); });
	connect(list, &QListWidget::currentRowChanged, this, [this](int) { UpdateButtons(); });

	Load();
}

MultistreamDock::~MultistreamDock()
{
	ReleaseAll();
}

/* ------------------------------------------------------------------------- */
/* settings                                                                    */

static char *config_file()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	return obs_module_config_path("multistream.json");
}

void MultistreamDock::Load()
{
	char *path = config_file();
	obs_data_t *data = path ? obs_data_create_from_json_file_safe(path, "bak") : nullptr;
	bfree(path);
	targets.clear();
	if (data) {
		obs_data_array_t *arr = obs_data_get_array(data, "targets");
		size_t n = obs_data_array_count(arr);
		for (size_t i = 0; i < n; i++) {
			obs_data_t *d = obs_data_array_item(arr, i);
			obs_data_set_default_bool(d, "enabled", true);
			obs_data_set_default_bool(d, "share_encoder", true);
			obs_data_set_default_int(d, "video_bitrate", 4500);
			obs_data_set_default_int(d, "audio_bitrate", 160);
			MultistreamTarget t;
			t.name = QString::fromUtf8(obs_data_get_string(d, "name"));
			t.platform = QString::fromUtf8(obs_data_get_string(d, "platform"));
			t.server = QString::fromUtf8(obs_data_get_string(d, "server"));
			t.key = QString::fromUtf8(obs_data_get_string(d, "key"));
			t.enabled = obs_data_get_bool(d, "enabled");
			t.share_encoder = obs_data_get_bool(d, "share_encoder");
			t.video_bitrate = (int)obs_data_get_int(d, "video_bitrate");
			t.audio_bitrate = (int)obs_data_get_int(d, "audio_bitrate");
			t.status = T("Multistream.Status.Off");
			targets.push_back(t);
			obs_data_release(d);
		}
		obs_data_array_release(arr);
		obs_data_release(data);
	}
	blog(LOG_INFO, "[myobs] multistream: %zu target(s) loaded", targets.size());
	Refresh();
}

void MultistreamDock::Save()
{
	obs_data_t *data = obs_data_create();
	obs_data_array_t *arr = obs_data_array_create();
	for (const MultistreamTarget &t : targets) {
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "name", t.name.toUtf8().constData());
		obs_data_set_string(d, "platform", t.platform.toUtf8().constData());
		obs_data_set_string(d, "server", t.server.toUtf8().constData());
		obs_data_set_string(d, "key", t.key.toUtf8().constData());
		obs_data_set_bool(d, "enabled", t.enabled);
		obs_data_set_bool(d, "share_encoder", t.share_encoder);
		obs_data_set_int(d, "video_bitrate", t.video_bitrate);
		obs_data_set_int(d, "audio_bitrate", t.audio_bitrate);
		obs_data_array_push_back(arr, d);
		obs_data_release(d);
	}
	obs_data_set_array(data, "targets", arr);
	char *path = config_file();
	if (path && !obs_data_save_json_safe(data, path, "tmp", "bak"))
		blog(LOG_WARNING, "[myobs] multistream: could not save %s", path);
	bfree(path);
	obs_data_array_release(arr);
	obs_data_release(data);
}

/* ------------------------------------------------------------------------- */
/* list                                                                        */

void MultistreamDock::Refresh()
{
	refreshing = true;
	int row = list->currentRow();
	list->clear();
	for (const MultistreamTarget &t : targets) {
		const Platform *p = find_platform(t.platform);
		QString enc = t.share_encoder ? T("Multistream.SharedEncoder")
					      : T("Multistream.OwnEncoder").arg(t.video_bitrate);
		auto *item = new QListWidgetItem(
			QStringLiteral("%1  [%2, %3]  %4").arg(t.name, QString::fromUtf8(p->label), enc, t.status));
		item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
		item->setCheckState(t.enabled ? Qt::Checked : Qt::Unchecked);
		item->setToolTip(T("Multistream.ItemTip"));
		list->addItem(item);
	}
	if (row >= 0 && row < list->count())
		list->setCurrentRow(row);
	refreshing = false;
	UpdateButtons();
}

bool MultistreamDock::AnyActive() const
{
	for (const MultistreamTarget &t : targets)
		if (t.output && obs_output_active(t.output))
			return true;
	return false;
}

void MultistreamDock::UpdateButtons()
{
	int row = list->currentRow();
	bool sel = row >= 0 && row < (int)targets.size();
	bool live = sel && targets[row].output && obs_output_active(targets[row].output);
	editButton->setEnabled(sel && !live);
	removeButton->setEnabled(sel && !live);
	startButton->setText(AnyActive() ? T("Multistream.StopAll") : T("Multistream.StartAll"));
	startButton->setEnabled(!targets.empty());
}

void MultistreamDock::ItemChanged(QListWidgetItem *item)
{
	if (refreshing)
		return;
	int row = list->row(item);
	if (row < 0 || row >= (int)targets.size())
		return;
	targets[row].enabled = item->checkState() == Qt::Checked;
	Save();
}

void MultistreamDock::OutputStatus(void *output, const QString &status)
{
	for (MultistreamTarget &t : targets) {
		if (t.output == output) {
			t.status = status;
			blog(LOG_INFO, "[myobs] multistream: '%s' -> %s", t.name.toUtf8().constData(),
			     status.toUtf8().constData());
		}
	}
	Refresh();
}

/* ------------------------------------------------------------------------- */
/* edit dialog                                                                 */

bool MultistreamDock::EditDialog(MultistreamTarget &t, const QString &title)
{
	QDialog dlg(this);
	dlg.setWindowTitle(title);
	dlg.setMinimumWidth(460);

	auto *name = new QLineEdit(t.name, &dlg);
	auto *platform = new QComboBox(&dlg);
	for (const Platform &p : platforms)
		platform->addItem(QString::fromUtf8(p.label), QString::fromUtf8(p.id));
	int pi = platform->findData(t.platform.isEmpty() ? QStringLiteral("twitch") : t.platform);
	platform->setCurrentIndex(pi < 0 ? 0 : pi);

	auto *server = new QLineEdit(t.server, &dlg);
	server->setPlaceholderText("rtmp://server/app");
	auto *key = new QLineEdit(t.key, &dlg);
	key->setEchoMode(QLineEdit::Password);
	auto *showKey = new QCheckBox(T("Multistream.ShowKey"), &dlg);

	auto *encoder = new QComboBox(&dlg);
	encoder->addItem(T("Multistream.Encoder.Share"), true);
	encoder->addItem(T("Multistream.Encoder.Own"), false);
	encoder->setCurrentIndex(t.share_encoder ? 0 : 1);

	auto *vbitrate = new QSpinBox(&dlg);
	vbitrate->setRange(200, 50000);
	vbitrate->setSingleStep(250);
	vbitrate->setSuffix(" Kbps");
	vbitrate->setValue(t.video_bitrate);

	auto *abitrate = new QComboBox(&dlg);
	for (int b : {64, 96, 128, 160, 192, 256, 320})
		abitrate->addItem(QStringLiteral("%1 Kbps").arg(b), b);
	int ai = abitrate->findData(t.audio_bitrate);
	abitrate->setCurrentIndex(ai < 0 ? 3 : ai);

	auto *encHint = new QLabel(&dlg);
	encHint->setWordWrap(true);

	auto *form = new QFormLayout();
	form->addRow(T("Multistream.Name"), name);
	form->addRow(T("Multistream.Platform"), platform);
	form->addRow(T("Multistream.Server"), server);
	form->addRow(T("Multistream.Key"), key);
	form->addRow(QString(), showKey);
	form->addRow(T("Multistream.Encoder"), encoder);
	form->addRow(T("Multistream.VideoBitrate"), vbitrate);
	form->addRow(T("Multistream.AudioBitrate"), abitrate);
	form->addRow(QString(), encHint);

	auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	auto *layout = new QVBoxLayout(&dlg);
	layout->addLayout(form);
	layout->addWidget(box);

	auto platformChanged = [&](int) {
		const Platform *p = find_platform(platform->currentData().toString());
		if (*p->server)
			server->setText(QString::fromUtf8(p->server));
		if (name->text().isEmpty() || find_platform(name->text().toLower()) != &platforms[3] ||
		    name->text() == "Custom")
			name->setText(QString::fromUtf8(p->label));
	};
	auto encoderChanged = [&](int) {
		bool share = encoder->currentData().toBool();
		vbitrate->setEnabled(!share);
		abitrate->setEnabled(!share);
		encHint->setText(share ? T("Multistream.Encoder.ShareHint") : T("Multistream.Encoder.OwnHint"));
	};
	QObject::connect(platform, &QComboBox::currentIndexChanged, &dlg, platformChanged);
	QObject::connect(encoder, &QComboBox::currentIndexChanged, &dlg, encoderChanged);
	QObject::connect(showKey, &QCheckBox::toggled, &dlg,
			 [&](bool on) { key->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password); });
	QObject::connect(box, &QDialogButtonBox::accepted, &dlg, [&]() {
		if (server->text().trimmed().isEmpty() || key->text().trimmed().isEmpty()) {
			QMessageBox::warning(&dlg, title, T("Multistream.NeedServerKey"));
			return;
		}
		dlg.accept();
	});
	QObject::connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

	if (t.server.isEmpty())
		platformChanged(platform->currentIndex());
	encoderChanged(encoder->currentIndex());

	if (dlg.exec() != QDialog::Accepted)
		return false;

	t.name = name->text().trimmed();
	if (t.name.isEmpty())
		t.name = platform->currentText();
	t.platform = platform->currentData().toString();
	t.server = server->text().trimmed();
	t.key = key->text().trimmed();
	t.share_encoder = encoder->currentData().toBool();
	t.video_bitrate = vbitrate->value();
	t.audio_bitrate = abitrate->currentData().toInt();
	return true;
}

void MultistreamDock::AddTarget()
{
	MultistreamTarget t;
	t.platform = "twitch";
	t.status = T("Multistream.Status.Off");
	if (!EditDialog(t, T("Multistream.AddTitle")))
		return;
	targets.push_back(t);
	Save();
	Refresh();
	list->setCurrentRow((int)targets.size() - 1);
}

void MultistreamDock::EditTarget()
{
	int row = list->currentRow();
	if (row < 0 || row >= (int)targets.size())
		return;
	MultistreamTarget &t = targets[row];
	if (t.output && obs_output_active(t.output)) {
		QMessageBox::information(this, T("Multistream.Title"), T("Multistream.StopFirst"));
		return;
	}
	MultistreamTarget copy = t;
	if (!EditDialog(copy, T("Multistream.EditTitle")))
		return;
	ReleaseTarget(t);
	t.name = copy.name;
	t.platform = copy.platform;
	t.server = copy.server;
	t.key = copy.key;
	t.share_encoder = copy.share_encoder;
	t.video_bitrate = copy.video_bitrate;
	t.audio_bitrate = copy.audio_bitrate;
	Save();
	Refresh();
}

void MultistreamDock::RemoveTarget()
{
	int row = list->currentRow();
	if (row < 0 || row >= (int)targets.size())
		return;
	if (QMessageBox::question(this, T("Multistream.Title"), T("Multistream.ConfirmRemove").arg(targets[row].name)) !=
	    QMessageBox::Yes)
		return;
	ReleaseTarget(targets[row]);
	targets.erase(targets.begin() + row);
	Save();
	Refresh();
}

void MultistreamDock::StartStopClicked()
{
	if (AnyActive())
		StopAll();
	else
		StartAll(false);
}

/* ------------------------------------------------------------------------- */
/* outputs                                                                     */

void MultistreamDock::ReleaseTarget(MultistreamTarget &t)
{
	if (t.output) {
		connect_signals(t.output, false);
		if (obs_output_active(t.output))
			obs_output_force_stop(t.output);
		obs_output_release(t.output);
		t.output = nullptr;
	}
	obs_service_release(t.service);
	obs_encoder_release(t.venc);
	obs_encoder_release(t.aenc);
	t.service = nullptr;
	t.venc = nullptr;
	t.aenc = nullptr;
}

void MultistreamDock::ReleaseAll()
{
	for (MultistreamTarget &t : targets)
		ReleaseTarget(t);
}

bool MultistreamDock::StartTarget(MultistreamTarget &t, bool with_main)
{
	ReleaseTarget(t);
	const QByteArray name = t.name.toUtf8();

	obs_output_t *main_out = obs_frontend_get_streaming_output();
	obs_encoder_t *main_v = main_out ? obs_output_get_video_encoder(main_out) : nullptr;
	obs_encoder_t *main_a = main_out ? obs_output_get_audio_encoder(main_out, 0) : nullptr;
	bool main_live = main_out && obs_output_active(main_out);

	obs_encoder_t *venc = nullptr;
	obs_encoder_t *aenc = nullptr;
	bool shared = t.share_encoder && main_live && main_v && main_a;

	if (shared) {
		venc = main_v;
		aenc = main_a;
	} else {
		/* own encoder: same encoder type and settings as the main stream, own bitrate */
		const char *vid = main_v ? obs_encoder_get_id(main_v) : "obs_x264";
		obs_data_t *vs = obs_data_create();
		if (main_v) {
			obs_data_t *ms = obs_encoder_get_settings(main_v);
			obs_data_apply(vs, ms);
			obs_data_release(ms);
		} else {
			obs_data_set_string(vs, "preset", "veryfast");
		}
		obs_data_set_string(vs, "rate_control", "CBR");
		obs_data_set_int(vs, "bitrate", t.video_bitrate);
		obs_data_set_int(vs, "keyint_sec", 2);

		QByteArray vname = "myobs multistream video: " + name;
		t.venc = obs_video_encoder_create(vid, vname.constData(), vs, nullptr);
		obs_data_release(vs);
		if (!t.venc && strcmp(vid, "obs_x264") != 0) {
			obs_data_t *fs = obs_data_create();
			obs_data_set_string(fs, "rate_control", "CBR");
			obs_data_set_int(fs, "bitrate", t.video_bitrate);
			obs_data_set_int(fs, "keyint_sec", 2);
			obs_data_set_string(fs, "preset", "veryfast");
			t.venc = obs_video_encoder_create("obs_x264", vname.constData(), fs, nullptr);
			obs_data_release(fs);
		}

		obs_data_t *as = obs_data_create();
		obs_data_set_int(as, "bitrate", t.audio_bitrate);
		QByteArray aname = "myobs multistream audio: " + name;
		t.aenc = obs_audio_encoder_create("ffmpeg_aac", aname.constData(), as, 0, nullptr);
		obs_data_release(as);

		if (!t.venc || !t.aenc) {
			obs_output_release(main_out);
			t.status = T("Multistream.Error.NoEncoder");
			blog(LOG_WARNING, "[myobs] multistream: '%s' could not create encoders", name.constData());
			ReleaseTarget(t);
			return false;
		}
		obs_encoder_set_video(t.venc, obs_get_video());
		obs_encoder_set_audio(t.aenc, obs_get_audio());
		venc = t.venc;
		aenc = t.aenc;
	}
	obs_output_release(main_out);

	obs_data_t *ss = obs_data_create();
	obs_data_set_string(ss, "server", t.server.toUtf8().constData());
	obs_data_set_string(ss, "key", t.key.toUtf8().constData());
	obs_data_set_bool(ss, "use_auth", false);
	t.service = obs_service_create_private("rtmp_custom", ("myobs multistream: " + name).constData(), ss);
	obs_data_release(ss);

	t.output = obs_output_create("rtmp_output", ("myobs multistream: " + name).constData(), nullptr, nullptr);
	if (!t.service || !t.output) {
		t.status = T("Multistream.Error.Generic");
		ReleaseTarget(t);
		return false;
	}

	obs_output_set_video_encoder(t.output, venc);
	obs_output_set_audio_encoder(t.output, aenc, 0);
	obs_output_set_service(t.output, t.service);
	obs_output_set_reconnect_settings(t.output, 25, 2);
	connect_signals(t.output, true);

	blog(LOG_INFO, "[myobs] multistream: starting '%s' -> %s (%s encoder%s)", name.constData(),
	     t.server.toUtf8().constData(), shared ? "shared" : obs_encoder_get_id(venc),
	     with_main ? ", with main stream" : "");

	t.status = T("Multistream.Status.Connecting");
	if (!obs_output_start(t.output)) {
		const char *err = obs_output_get_last_error(t.output);
		t.status = T("Multistream.Error.Generic");
		if (err && *err)
			t.status += QStringLiteral(" (%1)").arg(QString::fromUtf8(err));
		blog(LOG_WARNING, "[myobs] multistream: '%s' failed to start: %s", name.constData(),
		     err ? err : "unknown error");
		return false;
	}
	return true;
}

void MultistreamDock::StartAll(bool with_main)
{
	int started = 0;
	for (MultistreamTarget &t : targets) {
		if (!t.enabled)
			continue;
		if (t.output && obs_output_active(t.output))
			continue;
		if (StartTarget(t, with_main))
			started++;
	}
	blog(LOG_INFO, "[myobs] multistream: started %d target(s)", started);
	Refresh();
}

void MultistreamDock::StopAll()
{
	for (MultistreamTarget &t : targets) {
		if (t.output && obs_output_active(t.output)) {
			blog(LOG_INFO, "[myobs] multistream: stopping '%s'", t.name.toUtf8().constData());
			obs_output_stop(t.output);
		}
	}
	Refresh();
}

/* ------------------------------------------------------------------------- */

static void frontend_event(enum obs_frontend_event event, void *)
{
	if (!g_dock)
		return;
	switch (event) {
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		g_dock->StartAll(true);
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		g_dock->StopAll();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		g_dock->ReleaseAll();
		break;
	default:
		break;
	}
}

extern "C" void myobs_multistream_load(void)
{
	auto *dock = new MultistreamDock();
	g_dock = dock;
	if (!obs_frontend_add_dock_by_id("myobs_multistream", obs_module_text("Multistream.Title"), dock)) {
		blog(LOG_WARNING, "[myobs] multistream: could not add dock");
	}
	obs_frontend_add_event_callback(frontend_event, nullptr);

	/* test hook: MYOBS_MULTISTREAM_AUTOSTART=<seconds> starts the enabled targets after a delay
	 * (without the main stream) and stops them 10 s later */
	const char *autostart = getenv("MYOBS_MULTISTREAM_AUTOSTART");
	if (autostart && *autostart) {
		int secs = atoi(autostart);
		QTimer::singleShot(secs * 1000, dock, [dock]() { dock->StartAll(false); });
		QTimer::singleShot((secs + 10) * 1000, dock, [dock]() { dock->StopAll(); });
		/* show the dock and save a picture of it while live (MYOBS_TOOLS_SHOT_DIR) */
		QTimer::singleShot(500, dock, [dock]() {
			if (dock->parentWidget())
				dock->parentWidget()->setVisible(true);
		});
		const char *dir = getenv("MYOBS_TOOLS_SHOT_DIR");
		if (dir && *dir) {
			QString path = QString::fromUtf8(dir) + "/multistream-dock.png";
			QTimer::singleShot((secs + 3) * 1000, dock, [dock, path]() {
				QWidget *w = dock->parentWidget() ? dock->parentWidget() : dock;
				w->grab().save(path);
			});
		}
	}
	blog(LOG_INFO, "[myobs] multistream loaded");
}

extern "C" void myobs_multistream_unload(void)
{
	obs_frontend_remove_event_callback(frontend_event, nullptr);
	if (g_dock)
		g_dock->ReleaseAll();
}
