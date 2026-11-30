/* myobs: Clips dock (Docks > Clips), a helper for the replay buffer. "Clip it" (button or
 * hotkey) saves the last seconds; every saved clip is listed with a picture of the moment it
 * was saved and its length. Open, show in folder, rename or delete (to the Recycle Bin).
 * Optionally starts the replay buffer by itself when you go live or start recording.
 * The list is kept in config/obs-studio/myobs-clips.json, pictures in myobs-clips/. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

extern "C" {
#include <libavformat/avformat.h>
}

#include <QCheckBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

using namespace std;

namespace myobs {

QImage CaptureImage(obs_source_t *source); /* MyobsScreenshot.cpp */

namespace {

config_t *Cfg()
{
	return App()->GetUserConfig();
}

QString ListFile()
{
	return QFileInfo(QString::fromStdString((ConfigDir() / "myobs-clips.json").u8string())).absoluteFilePath();
}

QString ThumbDir()
{
	QString d = QFileInfo(QString::fromStdString((ConfigDir() / "myobs-clips").u8string())).absoluteFilePath();
	QDir().mkpath(d);
	return d;
}

double FileDuration(const QString &path)
{
	AVFormatContext *ctx = nullptr;
	if (avformat_open_input(&ctx, path.toUtf8().constData(), nullptr, nullptr) < 0)
		return 0.0;
	double secs = 0.0;
	if (avformat_find_stream_info(ctx, nullptr) >= 0 && ctx->duration > 0)
		secs = ctx->duration / (double)AV_TIME_BASE;
	avformat_close_input(&ctx);
	return secs;
}

QString FormatDuration(double s)
{
	int t = (int)(s + 0.5);
	return t >= 3600 ? QString("%1:%2:%3").arg(t / 3600).arg(t / 60 % 60, 2, 10, QChar('0')).arg(t % 60, 2, 10, QChar('0'))
			 : QString("%1:%2").arg(t / 60).arg(t % 60, 2, 10, QChar('0'));
}

struct Clip {
	QString path, thumb;
	double duration = 0;
	QDateTime saved;
};

class ClipsWidget;
QPointer<ClipsWidget> clipsInstance;

class ClipsWidget : public QWidget {
	OBSBasic *main;
	QPushButton *clipIt, *startStop;
	QLabel *state;
	QCheckBox *autoStart;
	QListWidget *list;
	QPushButton *open, *folder, *rename, *remove;
	vector<Clip> clips;
	bool weStarted = false;
	QImage pendingThumb;

public:
	obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;

	ClipsWidget(OBSBasic *main_, QWidget *parent) : QWidget(parent), main(main_)
	{
		clipsInstance = this;
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		clipIt = new QPushButton(T("Myobs.Clips.ClipIt"));
		clipIt->setObjectName("myobsClipIt");
		clipIt->setMinimumHeight(40);
		QFont f = clipIt->font();
		f.setBold(true);
		f.setPointSizeF(f.pointSizeF() * 1.2);
		clipIt->setFont(f);
		v->addWidget(clipIt);
		auto *row = new QHBoxLayout;
		state = new QLabel;
		row->addWidget(state, 1);
		startStop = new QPushButton;
		row->addWidget(startStop);
		v->addLayout(row);
		autoStart = new QCheckBox(T("Myobs.Clips.AutoStart"));
		autoStart->setChecked(config_get_bool(Cfg(), "myobs", "ClipsAutoStart"));
		v->addWidget(autoStart);

		list = new QListWidget;
		list->setObjectName("myobsClipsList");
		list->setIconSize(QSize(112, 63));
		list->setWordWrap(true);
		list->setTextElideMode(Qt::ElideMiddle);
		list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		list->setUniformItemSizes(true);
		list->setSpacing(2);
		list->setContextMenuPolicy(Qt::CustomContextMenu);
		v->addWidget(list, 1);
		auto *brow = new QHBoxLayout;
		open = new QPushButton(T("Myobs.Clips.Open"));
		folder = new QPushButton(T("Myobs.Clips.Folder"));
		rename = new QPushButton(T("Myobs.Clips.Rename"));
		remove = new QPushButton(T("Myobs.Clips.Delete"));
		for (QPushButton *b : {open, folder, rename, remove})
			brow->addWidget(b);
		v->addLayout(brow);

		connect(clipIt, &QPushButton::clicked, this, [this]() { ClipIt(); });
		connect(startStop, &QPushButton::clicked, this, [this]() {
			if (obs_frontend_replay_buffer_active())
				obs_frontend_replay_buffer_stop();
			else
				obs_frontend_replay_buffer_start();
		});
		connect(autoStart, &QCheckBox::toggled, this, [](bool on) {
			config_set_bool(Cfg(), "myobs", "ClipsAutoStart", on);
			config_save_safe(Cfg(), "tmp", nullptr);
		});
		connect(list, &QListWidget::itemDoubleClicked, this, [this]() { Open(); });
		connect(list, &QListWidget::currentRowChanged, this, [this]() { UpdateButtons(); });
		connect(open, &QPushButton::clicked, this, [this]() { Open(); });
		connect(folder, &QPushButton::clicked, this, [this]() { ShowInFolder(); });
		connect(rename, &QPushButton::clicked, this, [this]() { Rename(); });
		connect(remove, &QPushButton::clicked, this, [this]() { Delete(true); });
		connect(list, &QListWidget::customContextMenuRequested, this, [this](const QPoint &p) {
			if (!list->itemAt(p))
				return;
			QMenu m(this);
			m.addAction(T("Myobs.Clips.Open"), this, [this]() { Open(); });
			m.addAction(T("Myobs.Clips.Folder"), this, [this]() { ShowInFolder(); });
			m.addAction(T("Myobs.Clips.Rename"), this, [this]() { Rename(); });
			m.addAction(T("Myobs.Clips.Delete"), this, [this]() { Delete(true); });
			m.exec(list->viewport()->mapToGlobal(p));
		});

		obs_frontend_add_event_callback(OnEvent, this);
		Load();
		UpdateState();
	}

	~ClipsWidget() override { obs_frontend_remove_event_callback(OnEvent, this); }

	static void OnEvent(enum obs_frontend_event event, void *data)
	{
		auto *w = static_cast<ClipsWidget *>(data);
		switch (event) {
		case OBS_FRONTEND_EVENT_REPLAY_BUFFER_SAVED:
			w->Saved();
			break;
		case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		case OBS_FRONTEND_EVENT_RECORDING_STARTED:
			if (w->autoStart->isChecked() && !obs_frontend_replay_buffer_active()) {
				w->weStarted = true;
				obs_frontend_replay_buffer_start();
			}
			break;
		case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
			if (w->weStarted && !obs_frontend_streaming_active() && !obs_frontend_recording_active()) {
				w->weStarted = false;
				obs_frontend_replay_buffer_stop();
			}
			break;
		case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED:
		case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED:
		case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
		case OBS_FRONTEND_EVENT_FINISHED_LOADING:
			w->UpdateState();
			break;
		default:
			break;
		}
	}

	void UpdateState()
	{
		OBSOutputAutoRelease rb = obs_frontend_get_replay_buffer_output();
		bool active = obs_frontend_replay_buffer_active();
		if (!rb) {
			state->setText(T("Myobs.Clips.Off"));
			startStop->setText(T("Myobs.Clips.HowTo"));
			startStop->setEnabled(false);
			startStop->setToolTip(T("Myobs.Clips.HowToTip"));
		} else {
			state->setText(active ? T("Myobs.Clips.On") : T("Myobs.Clips.Stopped"));
			startStop->setText(active ? T("Myobs.Clips.Stop") : T("Myobs.Clips.Start"));
			startStop->setEnabled(true);
		}
		state->setStyleSheet(active ? "color: #e05050; font-weight: bold;" : "color: gray;");
		clipIt->setEnabled(rb != nullptr);
		clipIt->setToolTip(active ? QString() : T("Myobs.Clips.StartsFirst"));
	}

	void ClipIt()
	{
		pendingThumb = CaptureImage(nullptr);
		if (obs_frontend_replay_buffer_active()) {
			obs_frontend_replay_buffer_save();
			return;
		}
		/* not running: start it so the next click has something to save */
		obs_frontend_replay_buffer_start();
		Notify(main, T("Myobs.Clips.StartedNow"));
	}

	void Saved()
	{
		char *p = obs_frontend_get_last_replay();
		QString path = p ? QString::fromUtf8(p) : QString();
		bfree(p);
		if (path.isEmpty())
			return;
		Clip c;
		c.path = QFileInfo(path).absoluteFilePath();
		c.saved = QDateTime::currentDateTime();
		QImage img = pendingThumb.isNull() ? CaptureImage(nullptr) : pendingThumb;
		pendingThumb = QImage();
		if (!img.isNull()) {
			QString hash = QCryptographicHash::hash(c.path.toUtf8(), QCryptographicHash::Md5).toHex().left(12);
			c.thumb = ThumbDir() + "/" + hash + ".jpg";
			img.scaled(256, 144, Qt::KeepAspectRatio, Qt::SmoothTransformation).save(c.thumb, "JPG", 85);
		}
		c.duration = FileDuration(c.path);
		clips.insert(clips.begin(), c);
		Save();
		Fill();
		list->setCurrentRow(0);
		blog(LOG_INFO, "[myobs] clip saved: %s (%.1f s)", c.path.toUtf8().constData(), c.duration);
		Notify(main, QString(T("Myobs.Clips.Saved")).arg(QFileInfo(c.path).fileName(), FormatDuration(c.duration)));
	}

	void Load()
	{
		clips.clear();
		QFile f(ListFile());
		if (f.open(QIODevice::ReadOnly)) {
			for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).array()) {
				QJsonObject o = v.toObject();
				Clip c{o["path"].toString(), o["thumb"].toString(), o["duration"].toDouble(),
				       QDateTime::fromString(o["saved"].toString(), Qt::ISODate)};
				if (QFile::exists(c.path)) /* forget clips deleted outside myobs */
					clips.push_back(c);
			}
		}
		Fill();
	}

	void Save()
	{
		QJsonArray arr;
		for (const Clip &c : clips)
			arr.append(QJsonObject{{"path", c.path},
					       {"thumb", c.thumb},
					       {"duration", c.duration},
					       {"saved", c.saved.toString(Qt::ISODate)}});
		QFile f(ListFile());
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
			f.write(QJsonDocument(arr).toJson());
	}

	void Fill()
	{
		int row = list->currentRow();
		list->clear();
		for (const Clip &c : clips) {
			auto *it = new QListWidgetItem(QIcon(QPixmap(c.thumb)),
						       QFileInfo(c.path).completeBaseName() + "\n" + FormatDuration(c.duration) +
							       "  \u00b7  " + c.saved.toString("ddd hh:mm"));
			it->setToolTip(c.path);
			list->addItem(it);
		}
		if (list->count() == 0) {
			auto *it = new QListWidgetItem(T("Myobs.Clips.Empty"));
			it->setFlags(Qt::NoItemFlags);
			list->addItem(it);
		}
		list->setCurrentRow(min(row, (int)clips.size() - 1));
		UpdateButtons();
	}

	void UpdateButtons()
	{
		bool sel = Current() >= 0;
		for (QPushButton *b : {open, folder, rename, remove})
			b->setEnabled(sel);
	}

	int Current()
	{
		int r = list->currentRow();
		return r >= 0 && r < (int)clips.size() ? r : -1;
	}

	void Open()
	{
		int i = Current();
		if (i >= 0)
			QDesktopServices::openUrl(QUrl::fromLocalFile(clips[i].path));
	}

	void ShowInFolder()
	{
		int i = Current();
		if (i < 0)
			return;
#ifdef _WIN32
		QProcess::startDetached("explorer.exe", {"/select,", QDir::toNativeSeparators(clips[i].path)});
#else
		QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(clips[i].path).absolutePath()));
#endif
	}

	bool RenameTo(int i, QString name)
	{
		name = name.trimmed();
		name.replace(QRegularExpression("[\\\\/:*?\"<>|]"), "_");
		if (name.isEmpty())
			return false;
		QFileInfo fi(clips[i].path);
		QString to = fi.absoluteDir().filePath(name + "." + fi.suffix());
		if (to == clips[i].path)
			return true;
		if (QFile::exists(to) || !QFile::rename(clips[i].path, to)) {
			QMessageBox::warning(this, T("Myobs.Clips.Rename"), T("Myobs.Clips.RenameFailed"));
			return false;
		}
		clips[i].path = to;
		Save();
		Fill();
		return true;
	}

	void Rename()
	{
		int i = Current();
		if (i < 0)
			return;
		bool ok = false;
		QString name = QInputDialog::getText(this, T("Myobs.Clips.Rename"), T("Myobs.Clips.NewName"),
						     QLineEdit::Normal, QFileInfo(clips[i].path).completeBaseName(), &ok);
		if (ok)
			RenameTo(i, name);
	}

	void Delete(bool ask)
	{
		int i = Current();
		if (i < 0)
			return;
		if (ask && QMessageBox::question(this, T("Myobs.Clips.Delete"),
						 QString(T("Myobs.Clips.DeleteAsk")).arg(QFileInfo(clips[i].path).fileName())) !=
				   QMessageBox::Yes)
			return;
		if (QFile::exists(clips[i].path) && !QFile::moveToTrash(clips[i].path))
			QFile::remove(clips[i].path);
		QFile::remove(clips[i].thumb);
		clips.erase(clips.begin() + i);
		Save();
		Fill();
	}

	/* test hook: start, stop, clip, rename:<name>, delete (no question), log */
	void Test(const QString &arg)
	{
		QString cmd = arg.section(':', 0, 0), v = arg.section(':', 1);
		if (cmd == "start")
			obs_frontend_replay_buffer_start();
		else if (cmd == "stop")
			obs_frontend_replay_buffer_stop();
		else if (cmd == "clip")
			ClipIt();
		else if (cmd == "rename" && Current() >= 0)
			RenameTo(Current(), v);
		else if (cmd == "delete") {
			/* test cleanup: really remove, not to the Recycle Bin */
			int i = Current();
			if (i >= 0) {
				QFile::remove(clips[i].path);
				QFile::remove(clips[i].thumb);
				clips.erase(clips.begin() + i);
				Save();
				Fill();
			}
		}
		blog(LOG_INFO, "[myobs] uitest clips %s: replay buffer %d, %d clip(s)%s%s", cmd.toUtf8().constData(),
		     obs_frontend_replay_buffer_active(), (int)clips.size(), clips.empty() ? "" : ", first ",
		     clips.empty() ? "" : (QFileInfo(clips[0].path).fileName() + " " + FormatDuration(clips[0].duration))
							  .toUtf8()
							  .constData());
	}
};

} // namespace

QDockWidget *CreateClipsDock(OBSBasic *main)
{
	/* dev test: MYOBS_CLIPS_TEST=1 turns the replay buffer on (5 s) in the simple output mode */
	if (qEnvironmentVariableIsSet("MYOBS_CLIPS_TEST")) {
		config_set_bool(main->Config(), "SimpleOutput", "RecRB", true);
		config_set_int(main->Config(), "SimpleOutput", "RecRBTime", 5);
		MyobsBridge::ResetOutputs(main);
	}
	auto *dock = new QDockWidget(main);
	dock->setObjectName("myobsClipsDock");
	dock->setWindowTitle(T("Myobs.Clips"));
	auto *w = new ClipsWidget(main, dock);
	dock->setWidget(w);
	dock->setMinimumWidth(220);
	dock->setVisible(false);

	w->hotkey = obs_hotkey_register_frontend(
		"myobs_clip_it", T("Myobs.Clips.Hotkey").toUtf8().constData(),
		[](void *, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (pressed)
				QMetaObject::invokeMethod(clipsInstance, []() {
					if (clipsInstance)
						clipsInstance->ClipIt();
				});
		},
		nullptr);
	const char *json = config_get_string(main->Config(), "Hotkeys", "myobs_clip_it");
	if (json) {
		OBSDataAutoRelease d = obs_data_create_from_json(json);
		OBSDataArrayAutoRelease arr = obs_data_get_array(d, "bindings");
		obs_hotkey_load(w->hotkey, arr);
	}
	obs_frontend_add_save_callback(
		[](obs_data_t *, bool saving, void *) {
			if (!saving || !clipsInstance)
				return;
			auto *m = static_cast<OBSBasic *>(App()->GetMainWindow());
			OBSDataArrayAutoRelease arr = obs_hotkey_save(clipsInstance->hotkey);
			OBSDataAutoRelease d = obs_data_create();
			obs_data_set_array(d, "bindings", arr);
			config_set_string(m->Config(), "Hotkeys", "myobs_clip_it", obs_data_get_json(d));
		},
		nullptr);
	return dock;
}

void ClipsTest(const QString &arg)
{
	if (clipsInstance)
		clipsInstance->Test(arg);
}

} // namespace myobs
