/* myobs: auto updater from GitHub releases.
 *
 * - 20 s after startup (low priority thread, at most once per 24 h, never while Game Mode is on or
 *   while streaming / recording) GET releases/latest of MYOBS_GITHUB_REPO, compare tag_name (vX.Y.Z)
 *   with MYOBS_VERSION. Errors are silent in the background check.
 * - Newer: status bar button + non-modal dialog with the release notes: Update now / Later / Skip.
 * - Update now: download myobs-<ver>-windows-x64.zip (sha256 checked if a .sha256 asset exists) to
 *   %TEMP%\myobs-update, extract to a staging folder, write a PowerShell script that waits for this
 *   process to exit, copies the staged files over the install (bin, core, data, obs-plugins; never
 *   config) and relaunches obs64.exe.
 * - Help > Check for Updates... and Tools > myobs Updates (auto check on/off, check now).
 * - The stock OBS updater (obsproject.com) is turned off: opt_disable_updater + menu items hidden.
 *
 * Test hooks (env): MYOBS_UPDATE_URL=<url or file:///path to a releases/latest style JSON> (also
 * skips the 24 h limit), MYOBS_UPDATE_DELAY=<s>, MYOBS_UPDATE_SHOT=<png> (dialog grabs itself),
 * MYOBS_UPDATE_DRYRUN=1 (prepare everything, do not run the script or quit),
 * MYOBS_UPDATE_AUTOINSTALL=1 (press Update now by itself). */
#include "Myobs.hpp"
#include "MyobsUpdater.hpp"
#include "MyobsVersion.hpp"

#include <obs-frontend-api.h>

#include <curl/curl.h>

#include <QAction>
#include <QApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QStatusBar>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <atomic>
#include <functional>

extern bool opt_disable_updater; /* obs-main.cpp: turns off the stock OBS updater */
extern bool portable_mode;        /* obs-main.cpp: portable rundir (zip) or installed (setup.exe) */

namespace myobs {

int CompareVersions(const QString &a, const QString &b)
{
	auto parse = [](QString s, QList<int> &nums, QString &pre) {
		s = s.trimmed();
		if (s.startsWith('v') || s.startsWith('V'))
			s.remove(0, 1);
		int dash = s.indexOf('-');
		if (dash >= 0) {
			pre = s.mid(dash + 1);
			s = s.left(dash);
		}
		int plus = s.indexOf('+');
		if (plus >= 0)
			s = s.left(plus);
		for (const QString &p : s.split('.'))
			nums << p.toInt();
		while (nums.size() < 3)
			nums << 0;
	};
	QList<int> na, nb;
	QString pa, pb;
	parse(a, na, pa);
	parse(b, nb, pb);
	for (int i = 0; i < qMax(na.size(), nb.size()); i++) {
		int x = i < na.size() ? na[i] : 0, y = i < nb.size() ? nb[i] : 0;
		if (x != y)
			return x < y ? -1 : 1;
	}
	if (pa.isEmpty() != pb.isEmpty()) /* 1.0.0 > 1.0.0-beta */
		return pa.isEmpty() ? 1 : -1;
	return QString::compare(pa, pb);
}

namespace {

/* ---------------------------------------------------------------------------------------------- */
/* Background HTTP (libcurl) or file:// fetch, into memory or a file, sha256 while writing.        */

class Fetch : public QThread {
public:
	QString url;
	QString outPath; /* empty: keep in memory */
	bool api = false;
	QPointer<QObject> ctx;
	std::function<void(qint64, qint64)> onProgress;
	std::function<void(bool, const QByteArray &, const QString &, const QString &)> onDone;
	std::atomic<bool> cancel{false};

private:
	QByteArray mem;
	QFile file;
	QCryptographicHash hash{QCryptographicHash::Sha256};
	qint64 lastEmit = 0;
	bool writeFailed = false;

	bool Write(const char *data, qint64 n)
	{
		hash.addData(QByteArrayView(data, n));
		if (outPath.isEmpty()) {
			mem.append(data, n);
			return mem.size() < 64 * 1024 * 1024; /* JSON / checksum only */
		}
		if (file.write(data, n) != n) {
			writeFailed = true;
			return false;
		}
		return true;
	}

	void Progress(qint64 now, qint64 total)
	{
		qint64 t = QDateTime::currentMSecsSinceEpoch();
		if (!onProgress || !ctx || (t - lastEmit < 150 && now != total))
			return;
		lastEmit = t;
		auto cb = onProgress;
		QMetaObject::invokeMethod(ctx, [cb, now, total]() { cb(now, total); }, Qt::QueuedConnection);
	}

	static size_t WriteCb(char *ptr, size_t size, size_t nmemb, void *user)
	{
		Fetch *f = static_cast<Fetch *>(user);
		size_t n = size * nmemb;
		return f->Write(ptr, (qint64)n) ? n : 0;
	}

	static int XferCb(void *user, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t)
	{
		Fetch *f = static_cast<Fetch *>(user);
		if (f->cancel)
			return 1;
		f->Progress((qint64)now, (qint64)total);
		return 0;
	}

	bool RunFile(QString &err)
	{
		QString path = url.startsWith("file:", Qt::CaseInsensitive) ? QUrl(url).toLocalFile() : url;
		QFile in(path);
		if (!in.open(QIODevice::ReadOnly)) {
			err = "cannot open " + path;
			return false;
		}
		qint64 total = in.size(), done = 0;
		QByteArray buf;
		while (!(buf = in.read(1 << 20)).isEmpty()) {
			if (cancel) {
				err = "cancelled";
				return false;
			}
			if (!Write(buf.constData(), buf.size())) {
				err = "write failed";
				return false;
			}
			done += buf.size();
			Progress(done, total);
		}
		return true;
	}

	bool RunCurl(QString &err)
	{
		CURL *c = curl_easy_init();
		if (!c) {
			err = "curl init failed";
			return false;
		}
		char errbuf[CURL_ERROR_SIZE] = {};
		struct curl_slist *headers = nullptr;
		headers = curl_slist_append(headers, "User-Agent: myobs/" MYOBS_VERSION);
		if (api) {
			headers = curl_slist_append(headers, "Accept: application/vnd.github+json");
			headers = curl_slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");
		}
		QByteArray u = url.toUtf8();
		curl_easy_setopt(c, CURLOPT_URL, u.constData());
		curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
		curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
		curl_easy_setopt(c, CURLOPT_MAXREDIRS, 10L);
		curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
		curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
		curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
		if (api || outPath.isEmpty())
			curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
		curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
		curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
		curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, WriteCb);
		curl_easy_setopt(c, CURLOPT_WRITEDATA, this);
		curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
		curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, XferCb);
		curl_easy_setopt(c, CURLOPT_XFERINFODATA, this);
		CURLcode rc = curl_easy_perform(c);
		curl_slist_free_all(headers);
		curl_easy_cleanup(c);
		if (rc != CURLE_OK) {
			err = cancel ? QString("cancelled")
				     : writeFailed ? QString("cannot write the download (disk full?)")
						   : QString("%1 (%2)").arg(errbuf[0] ? errbuf : curl_easy_strerror(rc)).arg((int)rc);
			return false;
		}
		return true;
	}

protected:
	void run() override
	{
		QString err;
		bool ok = true;
		if (!outPath.isEmpty()) {
			QDir().mkpath(QFileInfo(outPath).absolutePath());
			file.setFileName(outPath);
			if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
				ok = false;
				err = "cannot write " + outPath;
			}
		}
		if (ok) {
			bool local = url.startsWith("file:", Qt::CaseInsensitive) || QFileInfo(url).isAbsolute();
			ok = local ? RunFile(err) : RunCurl(err);
		}
		if (file.isOpen())
			file.close();
		if (!ok && !outPath.isEmpty())
			QFile::remove(outPath);
		QString sha = QString::fromLatin1(hash.result().toHex());
		if (ctx && onDone) {
			auto cb = onDone;
			QByteArray data = mem;
			QMetaObject::invokeMethod(ctx, [cb, ok, data, err, sha]() { cb(ok, data, err, sha); },
						  Qt::QueuedConnection);
		}
	}
};

QList<QPointer<Fetch>> fetches;

Fetch *StartFetch(QObject *ctx, const QString &url, const QString &outPath, bool api,
		  std::function<void(bool, const QByteArray &, const QString &, const QString &)> done,
		  std::function<void(qint64, qint64)> progress = nullptr)
{
	Fetch *f = new Fetch;
	f->url = url;
	f->outPath = outPath;
	f->api = api;
	f->ctx = ctx;
	f->onDone = std::move(done);
	f->onProgress = std::move(progress);
	QObject::connect(f, &QThread::finished, f, &QObject::deleteLater);
	fetches << f;
	f->start(QThread::LowPriority);
	return f;
}

/* ---------------------------------------------------------------------------------------------- */

struct Release {
	QString version; /* without the v */
	QString tag, name, notes, page;
	QString zipUrl, shaUrl, zipName; /* the asset for this install: portable zip or setup.exe */
	qint64 zipSize = 0;
	bool setup = false; /* installed myobs: run the setup.exe with /S after exit */
};

struct Updater {
	OBSBasic *main = nullptr;
	QAction *autoAct = nullptr;
	QAction *checkAct = nullptr;
	QAction *helpAct = nullptr;
	QPointer<QPushButton> statusBtn;
	QPointer<QDialog> dlg;
	QPointer<Fetch> active;
	bool checking = false;
	bool busy = false; /* download / extract running */
	Release rel;
};

Updater *u = nullptr;

config_t *Cfg()
{
	return App()->GetUserConfig();
}

QString EnvStr(const char *name)
{
	return qEnvironmentVariable(name);
}

bool OutputsActive()
{
	return obs_frontend_streaming_active() || obs_frontend_recording_active() ||
	       obs_frontend_replay_buffer_active();
}

/* gaming rule: never touch the network or disk while a game or the outputs need the machine */
bool BackgroundBlocked()
{
	return GameModeArmed() || GameModeEngaged() || OutputsActive();
}

QString Tr(const char *key, const char *fallback)
{
	QString s = T(key);
	return s == key ? QString::fromUtf8(fallback) : s;
}

QString UpdateDir()
{
	return QDir(QDir::tempPath()).filePath("myobs-update");
}

QString InstallDir()
{
	/* <install>\bin\64bit\obs64.exe */
	return QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../..");
}

QString HumanSize(qint64 b)
{
	if (b >= 1024 * 1024)
		return QString::number(b / 1048576.0, 'f', 1) + " MB";
	return QString::number(b / 1024.0, 'f', 0) + " KB";
}

bool ParseRelease(const QByteArray &json, Release &r, QString &err)
{
	QJsonParseError pe;
	QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
	if (!doc.isObject()) {
		err = "bad JSON: " + pe.errorString();
		return false;
	}
	QJsonObject o = doc.object();
	if (o.value("draft").toBool() || o.value("prerelease").toBool()) {
		err = "latest is a draft or pre-release";
		return false;
	}
	r.tag = o.value("tag_name").toString();
	static const QRegularExpression re("^[vV]?(\\d+)\\.(\\d+)(?:\\.(\\d+))?([-+].*)?$");
	auto m = re.match(r.tag.trimmed());
	if (!m.hasMatch()) {
		err = "tag_name is not vX.Y.Z: " + r.tag;
		return false;
	}
	r.version = r.tag.trimmed();
	if (r.version.startsWith('v') || r.version.startsWith('V'))
		r.version.remove(0, 1);
	r.name = o.value("name").toString();
	r.notes = o.value("body").toString();
	r.page = o.value("html_url").toString();
#ifdef _WIN32
	/* portable rundir: swap the files from the zip; installed: run the setup silently */
	r.setup = !portable_mode;
	r.zipName = QString(r.setup ? "myobs-%1-windows-x64-setup.exe" : "myobs-%1-windows-x64-portable.zip")
			    .arg(r.version);
#else
	/* macOS / Linux: notify only, Update now opens the release page */
	r.zipName.clear();
#endif
	for (const QJsonValue &v : r.zipName.isEmpty() ? QJsonArray() : o.value("assets").toArray()) {
		QJsonObject a = v.toObject();
		QString n = a.value("name").toString();
		if (n.compare(r.zipName, Qt::CaseInsensitive) == 0) {
			r.zipUrl = a.value("browser_download_url").toString();
			r.zipSize = (qint64)a.value("size").toDouble();
		} else if (n.compare(r.zipName + ".sha256", Qt::CaseInsensitive) == 0) {
			r.shaUrl = a.value("browser_download_url").toString();
		}
	}
	return true;
}

void ShowDialog(bool activate);

void ShowStatusButton()
{
	QStatusBar *sb = u->main->statusBar();
	if (!sb)
		return;
	if (!u->statusBtn) {
		u->statusBtn = new QPushButton(sb);
		u->statusBtn->setObjectName("myobsUpdateButton");
		u->statusBtn->setFlat(true);
		u->statusBtn->setCursor(Qt::PointingHandCursor);
		u->statusBtn->setStyleSheet("QPushButton#myobsUpdateButton { color: #7cd38a; font-weight: bold; "
					    "padding: 0 8px; border: none; background: transparent; }");
		QObject::connect(u->statusBtn, &QPushButton::clicked, u->main, []() { ShowDialog(true); });
		sb->insertPermanentWidget(0, u->statusBtn);
	}
	u->statusBtn->setText(QString(Tr("Myobs.Update.Available", "Update available: myobs %1")).arg(u->rel.version));
	u->statusBtn->setToolTip(Tr("Myobs.Update.ButtonTip", "Click to see what's new and update"));
	u->statusBtn->show();
}

void HideStatusButton()
{
	if (u->statusBtn)
		u->statusBtn->hide();
}

void Finished(bool ok, const QByteArray &data, const QString &err, bool manual)
{
	u->checking = false;
	u->checkAct->setEnabled(true);
	u->helpAct->setEnabled(true);
	if (!ok) {
		blog(LOG_INFO, "[myobs] update check failed: %s", err.toUtf8().constData());
		if (manual)
			QMessageBox::warning(u->main, Tr("Myobs.Update.Title", "myobs Update"),
					     QString(Tr("Myobs.Update.CheckFailed",
							"Could not check for updates:\n%1")).arg(err));
		return;
	}
	Release r;
	QString perr;
	if (!ParseRelease(data, r, perr)) {
		blog(LOG_INFO, "[myobs] update check: %s", perr.toUtf8().constData());
		if (manual)
			QMessageBox::warning(u->main, Tr("Myobs.Update.Title", "myobs Update"),
					     QString(Tr("Myobs.Update.CheckFailed",
							"Could not check for updates:\n%1")).arg(perr));
		return;
	}
	const bool newer = CompareVersions(r.version, MYOBS_VERSION) > 0;
	blog(LOG_INFO, "[myobs] update check: latest %s, running %s%s", r.version.toUtf8().constData(), MYOBS_VERSION,
	     newer ? " -> update available" : "");
	if (!newer) {
		HideStatusButton();
		if (manual)
			QMessageBox::information(u->main, Tr("Myobs.Update.Title", "myobs Update"),
						 QString(Tr("Myobs.Update.UpToDate",
							    "You have the latest version of myobs (%1).")).arg(MYOBS_VERSION));
		return;
	}
	u->rel = r;
	const char *skip = config_get_string(Cfg(), "myobs", "UpdateSkip");
	if (!manual && skip && r.version == QString::fromUtf8(skip)) {
		blog(LOG_INFO, "[myobs] update %s skipped by the user", skip);
		return;
	}
	ShowStatusButton();
	/* background: do not steal focus from whatever the user is doing */
	ShowDialog(manual);
}

void StartCheck(bool manual)
{
	if (u->checking)
		return;
	u->checking = true;
	u->checkAct->setEnabled(false);
	u->helpAct->setEnabled(false);
	QString url = EnvStr("MYOBS_UPDATE_URL");
	if (url.isEmpty())
		url = MYOBS_UPDATE_API;
	config_set_int(Cfg(), "myobs", "UpdateLastCheck", (int64_t)QDateTime::currentSecsSinceEpoch());
	config_save_safe(Cfg(), "tmp", nullptr);
	blog(LOG_INFO, "[myobs] checking for updates (%s)", url.toUtf8().constData());
	u->active = StartFetch(u->main, url, QString(), true,
			       [manual](bool ok, const QByteArray &data, const QString &err, const QString &) {
				       Finished(ok, data, err, manual);
			       });
}

/* every hour (and 20 s after startup): check if it is time, the user wants it and nothing is busy */
void TryBackgroundCheck()
{
	if (!u || !config_get_bool(Cfg(), "myobs", "UpdateAuto") || u->checking || u->busy)
		return;
	const bool test = !EnvStr("MYOBS_UPDATE_URL").isEmpty();
	if (BackgroundBlocked()) {
		/* look again in 10 minutes, it stays at most once per 24 h */
		QTimer::singleShot(10 * 60 * 1000, u->main, []() { TryBackgroundCheck(); });
		return;
	}
	const int64_t last = config_get_int(Cfg(), "myobs", "UpdateLastCheck");
	const int64_t now = QDateTime::currentSecsSinceEpoch();
	if (!test && last > 0 && now - last < 24 * 3600 && now >= last)
		return;
	StartCheck(false);
}

/* ---------------------------------------------------------------------------------------------- */
/* Install                                                                                          */

QString FindStageRoot(const QString &stage)
{
	auto ok = [](const QString &d) { return QFileInfo::exists(d + "/bin/64bit/obs64.exe"); };
	if (ok(stage))
		return stage;
	for (const QFileInfo &fi : QDir(stage).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
		if (ok(fi.absoluteFilePath()))
			return fi.absoluteFilePath();
	return QString();
}

QString PsQuote(const QString &s)
{
	QString q = QDir::toNativeSeparators(s);
	q.replace("'", "''");
	return "'" + q + "'";
}

bool InstallWritable(const QString &dir)
{
	QFile probe(dir + "/.myobs-update-probe");
	if (!probe.open(QIODevice::WriteOnly))
		return false;
	probe.close();
	probe.remove();
	return true;
}

QString WriteScript(const QString &stageRoot, const QString &cleanup, bool relaunch, bool setup)
{
	const QString install = InstallDir();
	const QString log = QDir(UpdateDir()).filePath("update-log.txt");
	const QString path = QDir(UpdateDir()).filePath(QString("update-%1.ps1").arg(u->rel.version));
	QString s;
	s += "# myobs updater: waits for myobs to exit, copies the new files, keeps config\\\n";
	s += "$ErrorActionPreference = 'Continue'\n";
	s += QString("$waitPid = %1\n").arg(QCoreApplication::applicationPid());
	s += (setup ? "$setup = " : "$stage = ") + PsQuote(stageRoot) + "\n";
	s += "$install = " + PsQuote(install) + "\n";
	s += "$cleanup = " + PsQuote(cleanup) + "\n";
	s += "$log = " + PsQuote(log) + "\n";
	s += QString("$relaunch = %1\n").arg(relaunch ? "$true" : "$false");
	s += "\"myobs update to " + u->rel.version + " $(Get-Date)\" | Out-File -FilePath $log -Encoding utf8\n";
	s += "$deadline = (Get-Date).AddSeconds(15)\n";
	s += "while ((Get-Process -Id $waitPid -ErrorAction SilentlyContinue) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 300 }\n";
	s += "if (Get-Process -Id $waitPid -ErrorAction SilentlyContinue) {\n";
	s += "  \"force-stopping lingering pid $waitPid\" | Out-File -FilePath $log -Append -Encoding utf8\n";
	s += "  Stop-Process -Id $waitPid -Force -ErrorAction SilentlyContinue\n";
	s += "  Start-Sleep -Seconds 1\n";
	s += "}\n";
	s += "Get-Process -Name 'obs64','obs-ffmpeg-mux' -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($install, [System.StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force -ErrorAction SilentlyContinue\n";
	s += "Start-Sleep -Milliseconds 500\n";
	if (setup) {
		/* installed myobs: the NSIS setup, silent; /D= must be last and unquoted per NSIS spec */
		s += "try { $p = Start-Process -FilePath $setup -ArgumentList (\"/S /D=\" + $install) -Wait -PassThru; $rc = $p.ExitCode } "
		     "catch { $rc = -1; $_ | Out-File -FilePath $log -Append -Encoding utf8 }\n";
		s += "\"setup exit $rc\" | Out-File -FilePath $log -Append -Encoding utf8\n";
		s += "if ($rc -ne 0) {\n";
	} else {
		s += "robocopy $stage $install /E /XD (Join-Path $stage 'config') /R:10 /W:1 /NP /NJH /NDL | "
		     "Out-File -FilePath $log -Append -Encoding utf8\n";
		s += "$rc = $LASTEXITCODE\n";
		s += "\"robocopy exit $rc\" | Out-File -FilePath $log -Append -Encoding utf8\n";
		s += "if ($rc -ge 8) {\n";
	}
	s += "  Add-Type -AssemblyName PresentationFramework\n";
	s += "  [System.Windows.MessageBox]::Show(\"The myobs update did not finish (code $rc).`n"
	     "Log: $log\", 'myobs Update') | Out-Null\n";
	s += "  exit 1\n}\n";
	s += "Remove-Item -LiteralPath $cleanup -Recurse -Force -ErrorAction SilentlyContinue\n";
	s += "if ($relaunch) {\n";
	s += "  $bin = Join-Path $install 'bin\\64bit'\n";
	s += "  Start-Process -FilePath (Join-Path $bin 'obs64.exe') -WorkingDirectory $bin\n}\n";
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
		return QString();
	f.write("\xEF\xBB\xBF"); /* BOM: Windows PowerShell reads the paths as UTF-8 */
	f.write(s.toUtf8());
	f.close();
	return path;
}

void SetStatus(const QString &text, bool error = false);
void SetProgress(qint64 now, qint64 total);
void SetButtonsBusy(bool busy);

void Fail(const QString &why)
{
	u->busy = false;
	blog(LOG_WARNING, "[myobs] update failed: %s", why.toUtf8().constData());
	SetProgress(-1, -1);
	SetStatus(QString(Tr("Myobs.Update.Failed", "Update failed: %1")).arg(why), true);
	SetButtonsBusy(false);
}

void Ready(const QString &stageRoot, const QString &cleanup, bool setup)
{
	u->busy = false;
	SetProgress(-1, -1);
	const bool dry = EnvStr("MYOBS_UPDATE_DRYRUN") == "1";
	QMessageBox box(u->dlg ? (QWidget *)u->dlg.data() : (QWidget *)u->main);
	box.setWindowTitle(Tr("Myobs.Update.Title", "myobs Update"));
	box.setIcon(QMessageBox::Question);
	box.setText(QString(Tr("Myobs.Update.ReadyText", "myobs %1 is ready to install.\n\nRestart myobs now? "
							 "Your settings, scenes and profiles are kept."))
			    .arg(u->rel.version));
	QPushButton *now = box.addButton(Tr("Myobs.Update.RestartNow", "Restart now"), QMessageBox::AcceptRole);
	box.addButton(Tr("Myobs.Update.OnExit", "Install when I close myobs"), QMessageBox::RejectRole);
	if (dry)
		QTimer::singleShot(500, &box, [&box, now]() { now->click(); });
	box.exec();
	const bool restart = box.clickedButton() == now;

	QString script = WriteScript(stageRoot, cleanup, restart, setup);
	if (script.isEmpty()) {
		Fail(Tr("Myobs.Update.NoScript", "cannot write the update script"));
		return;
	}
	blog(LOG_INFO, "[myobs] update %s staged in %s, script %s, restart %d%s", u->rel.version.toUtf8().constData(),
	     QDir::toNativeSeparators(stageRoot).toUtf8().constData(),
	     QDir::toNativeSeparators(script).toUtf8().constData(), restart, dry ? " (dry run, not started)" : "");
	if (dry) {
		SetStatus(Tr("Myobs.Update.DryRun", "Dry run: update staged, script written, not started."));
		return;
	}
	const bool started = QProcess::startDetached(
		"powershell.exe", {"-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-WindowStyle",
				   "Hidden", "-File", QDir::toNativeSeparators(script)});
	if (!started) {
		Fail(Tr("Myobs.Update.NoPowerShell", "cannot start PowerShell"));
		return;
	}
	config_set_string(Cfg(), "myobs", "UpdateSkip", "");
	if (restart) {
		if (u->dlg)
			u->dlg->close();
		QTimer::singleShot(0, u->main, []() {
			u->main->close();
			QCoreApplication::quit();
		});
	} else {
		SetStatus(Tr("Myobs.Update.WillInstall", "The update installs when you close myobs."));
		if (u->statusBtn)
			u->statusBtn->setText(Tr("Myobs.Update.Pending", "Update installs on exit"));
	}
}

void Extract(const QString &zip, const QString &work)
{
	const QString stage = QDir(work).filePath("stage");
	QDir(stage).removeRecursively();
	QDir().mkpath(stage);
	SetStatus(Tr("Myobs.Update.Extracting", "Extracting..."));
	SetProgress(0, 0);

	QProcess *p = new QProcess(u->main);
	const QString tar = QDir(qEnvironmentVariable("SystemRoot", "C:\\Windows")).filePath("System32/tar.exe");
	auto finish = [p, stage, work](bool ok) {
		p->deleteLater();
		QString root = ok ? FindStageRoot(stage) : QString();
		if (root.isEmpty()) {
			Fail(Tr("Myobs.Update.BadZip", "the download is not a myobs release (no bin\\64bit\\obs64.exe)"));
			return;
		}
		Ready(root, work, false);
	};
	if (QFileInfo::exists(tar)) {
		p->setProgram(tar);
		p->setArguments({"-xf", QDir::toNativeSeparators(zip), "-C", QDir::toNativeSeparators(stage)});
	} else {
		p->setProgram("powershell.exe");
		p->setArguments({"-NoProfile", "-NonInteractive", "-Command",
				 QString("Expand-Archive -LiteralPath %1 -DestinationPath %2 -Force")
					 .arg(PsQuote(zip), PsQuote(stage))});
	}
	QObject::connect(p, &QProcess::finished, u->main, [p, finish](int code, QProcess::ExitStatus st) {
		if (code != 0 || st != QProcess::NormalExit)
			blog(LOG_WARNING, "[myobs] update extract exit %d: %s", code,
			     p->readAllStandardError().constData());
		finish(code == 0 && st == QProcess::NormalExit);
	});
	QObject::connect(p, &QProcess::errorOccurred, u->main, [finish](QProcess::ProcessError e) {
		if (e == QProcess::FailedToStart)
			finish(false);
	});
	p->start();
}

void DownloadZip(const QString &expectedSha)
{
	const QString work = QDir(UpdateDir()).filePath(u->rel.version);
	const QString zip = QDir(work).filePath(u->rel.zipName);
	SetStatus(Tr("Myobs.Update.Downloading", "Downloading..."));
	u->active = StartFetch(
		u->main, u->rel.zipUrl, zip, false,
		[zip, work, expectedSha](bool ok, const QByteArray &, const QString &err, const QString &sha) {
			if (!ok) {
				Fail(err);
				return;
			}
			if (!expectedSha.isEmpty() && sha.compare(expectedSha, Qt::CaseInsensitive) != 0) {
				QFile::remove(zip);
				Fail(Tr("Myobs.Update.BadHash", "the download is damaged (sha256 does not match)"));
				return;
			}
			blog(LOG_INFO, "[myobs] update downloaded %s sha256 %s%s", zip.toUtf8().constData(),
			     sha.toUtf8().constData(), expectedSha.isEmpty() ? " (no .sha256 asset)" : " verified");
			if (u->rel.setup)
				Ready(zip, work, true);
			else
				Extract(zip, work);
		},
		[](qint64 now, qint64 total) { SetProgress(now, total); });
}

void UpdateNow()
{
	if (u->busy)
		return;
	if (u->rel.zipUrl.isEmpty()) {
		/* macOS / Linux, or no asset for this install type: download from the release page */
		if (!u->rel.page.isEmpty())
			QDesktopServices::openUrl(QUrl(u->rel.page));
		SetStatus(Tr("Myobs.Update.OpenedPage", "Opened the release page: download and install the update from there."));
		return;
	}
	if (OutputsActive()) {
		SetStatus(Tr("Myobs.Update.StopOutputs", "Stop streaming and recording first."), true);
		return;
	}
	const QString install = InstallDir();
	if (!u->rel.setup && (!QFileInfo::exists(install + "/bin/64bit/obs64.exe") || !InstallWritable(install))) {
		SetStatus(Tr("Myobs.Update.NotWritable",
			     "Cannot write to the myobs folder. Download the update from the release page."),
			  true);
		if (!u->rel.page.isEmpty())
			QDesktopServices::openUrl(QUrl(u->rel.page));
		return;
	}
	u->busy = true;
	SetButtonsBusy(true);
	SetProgress(0, u->rel.zipSize);
	if (u->rel.shaUrl.isEmpty()) {
		DownloadZip(QString());
		return;
	}
	SetStatus(Tr("Myobs.Update.Checksum", "Getting the checksum..."));
	u->active = StartFetch(u->main, u->rel.shaUrl, QString(), false,
			       [](bool ok, const QByteArray &data, const QString &err, const QString &) {
				       if (!ok) {
					       Fail(err);
					       return;
				       }
				       static const QRegularExpression hex("[0-9a-fA-F]{64}");
				       auto m = hex.match(QString::fromLatin1(data));
				       if (!m.hasMatch()) {
					       Fail(Tr("Myobs.Update.BadSha", "the .sha256 file has no checksum"));
					       return;
				       }
				       DownloadZip(m.captured(0));
			       });
}

/* ---------------------------------------------------------------------------------------------- */
/* Dialog                                                                                           */

QLabel *statusLabel(QDialog *d)
{
	return d ? d->findChild<QLabel *>("myobsUpdateStatus") : nullptr;
}

void SetStatus(const QString &text, bool error)
{
	if (QLabel *l = statusLabel(u->dlg)) {
		l->setText(text);
		l->setStyleSheet(error ? "color: #ff7a6b;" : "");
		l->setVisible(!text.isEmpty());
	}
}

void SetProgress(qint64 now, qint64 total)
{
	QProgressBar *bar = u->dlg ? u->dlg->findChild<QProgressBar *>("myobsUpdateProgress") : nullptr;
	if (!bar)
		return;
	if (now < 0) {
		bar->hide();
		return;
	}
	bar->show();
	if (total <= 0) {
		bar->setRange(0, 0);
		return;
	}
	bar->setRange(0, 1000);
	bar->setValue((int)(now * 1000 / total));
	bar->setFormat(QString("%1 / %2").arg(HumanSize(now), HumanSize(total)));
}

void SetButtonsBusy(bool busy)
{
	if (!u->dlg)
		return;
	for (const char *n : {"myobsUpdateNow", "myobsUpdateSkip"})
		if (auto *b = u->dlg->findChild<QPushButton *>(n))
			b->setEnabled(!busy);
	if (auto *b = u->dlg->findChild<QPushButton *>("myobsUpdateLater"))
		b->setText(busy ? Tr("Myobs.Update.Cancel", "Cancel") : Tr("Myobs.Update.Later", "Later"));
}

void ShowDialog(bool activate)
{
	if (u->dlg) {
		u->dlg->show();
		if (activate) {
			u->dlg->raise();
			u->dlg->activateWindow();
		}
		return;
	}
	const Release &r = u->rel;
	QDialog *d = new QDialog(u->main);
	u->dlg = d;
	d->setObjectName("myobsUpdateDialog");
	d->setAttribute(Qt::WA_DeleteOnClose);
	d->setModal(false);
	d->setWindowTitle(Tr("Myobs.Update.Title", "myobs Update"));
	d->resize(560, 460);

	auto *lay = new QVBoxLayout(d);
	auto *head = new QLabel(QString(Tr("Myobs.Update.Head", "<b>myobs %1 is available.</b> You have %2."))
					.arg(r.version.toHtmlEscaped(), MYOBS_VERSION),
				d);
	head->setProperty("class", "text-large");
	head->setWordWrap(true);
	lay->addWidget(head);
	if (!r.name.isEmpty() && r.name != r.tag && r.name != r.version) {
		auto *name = new QLabel(r.name.toHtmlEscaped(), d);
		name->setWordWrap(true);
		lay->addWidget(name);
	}

	auto *notes = new QTextBrowser(d);
	notes->setObjectName("myobsUpdateNotes");
	notes->setOpenExternalLinks(true);
	if (r.notes.trimmed().isEmpty())
		notes->setPlainText(Tr("Myobs.Update.NoNotes", "No release notes."));
	else
		notes->setMarkdown(r.notes);
	lay->addWidget(notes, 1);

	if (!r.page.isEmpty()) {
		auto *link = new QLabel(QString("<a href=\"%1\">%2</a>")
						.arg(r.page.toHtmlEscaped(),
						     Tr("Myobs.Update.Page", "Open the release page on GitHub")),
					d);
		link->setOpenExternalLinks(true);
		lay->addWidget(link);
	}

	auto *bar = new QProgressBar(d);
	bar->setObjectName("myobsUpdateProgress");
	bar->setTextVisible(true);
	bar->hide();
	lay->addWidget(bar);

	auto *status = new QLabel(d);
	status->setObjectName("myobsUpdateStatus");
	status->setWordWrap(true);
	status->hide();
	lay->addWidget(status);

	auto *row = new QHBoxLayout;
	auto *skip = new QPushButton(Tr("Myobs.Update.Skip", "Skip this version"), d);
	skip->setObjectName("myobsUpdateSkip");
	auto *later = new QPushButton(Tr("Myobs.Update.Later", "Later"), d);
	later->setObjectName("myobsUpdateLater");
	auto *now = new QPushButton(Tr("Myobs.Update.Now", "Update now"), d);
	now->setObjectName("myobsUpdateNow");
	now->setDefault(true);
	now->setProperty("class", "btn-primary");
	if (r.zipUrl.isEmpty())
		now->setToolTip(Tr("Myobs.Update.NoAssetTip", "Opens the release page"));
	else if (r.zipSize > 0)
		now->setToolTip(HumanSize(r.zipSize));
	row->addWidget(skip);
	row->addStretch(1);
	row->addWidget(later);
	row->addWidget(now);
	lay->addLayout(row);

	QObject::connect(now, &QPushButton::clicked, d, []() { UpdateNow(); });
	QObject::connect(later, &QPushButton::clicked, d, [d]() {
		if (u->busy && u->active) {
			u->active->cancel = true;
			return; /* Fail() resets the buttons when the thread stops */
		}
		d->close();
	});
	QObject::connect(skip, &QPushButton::clicked, d, [d]() {
		config_set_string(Cfg(), "myobs", "UpdateSkip", u->rel.version.toUtf8().constData());
		config_save_safe(Cfg(), "tmp", nullptr);
		HideStatusButton();
		d->close();
	});

	if (!activate)
		d->setAttribute(Qt::WA_ShowWithoutActivating);
	d->show();
	if (activate) {
		d->raise();
		d->activateWindow();
	}

	const QString shot = EnvStr("MYOBS_UPDATE_SHOT");
	if (!shot.isEmpty())
		QTimer::singleShot(1500, d, [d, shot]() {
			bool ok = d->grab().save(shot);
			blog(LOG_INFO, "[myobs] update dialog screenshot %s: %s", ok ? "saved" : "FAILED",
			     shot.toUtf8().constData());
		});
	if (EnvStr("MYOBS_UPDATE_AUTOINSTALL") == "1")
		QTimer::singleShot(2500, d, []() { UpdateNow(); });
}

} // namespace

void CheckForUpdatesNow(OBSBasic *)
{
	if (!u)
		return;
	if (u->checking)
		return;
	if (u->busy) { /* download running: just bring the dialog back */
		ShowDialog(true);
		return;
	}
	StartCheck(true);
}

void InitUpdater(OBSBasic *main)
{
	u = new Updater;
	u->main = main;
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	config_t *cfg = Cfg();
	config_set_default_bool(cfg, "myobs", "UpdateAuto", true);

	/* stock OBS updater (obsproject.com channels) off: TimedCheckForUpdates returns, the
	 * update group in Settings > General is hidden */
	opt_disable_updater = true;
	for (QAction *a : {ui->actionCheckForUpdates, ui->actionRepair, ui->actionShowWhatsNew})
		if (a)
			a->setVisible(false);

	/* Help > Check for Updates... (where the OBS item was) */
	u->helpAct = new QAction(Tr("Myobs.Update.HelpCheck", "Check for Updates..."), main);
	u->helpAct->setObjectName("myobsCheckForUpdates");
	ui->menuBasic_MainMenu_Help->insertAction(ui->actionCheckForUpdates, u->helpAct);
	QObject::connect(u->helpAct, &QAction::triggered, main, [main]() { CheckForUpdatesNow(main); });

	/* Tools > myobs Updates > automatic check, check now */
	QMenu *menu = new QMenu(Tr("Myobs.Update.Menu", "myobs Updates"), main);
	menu->setObjectName("myobsUpdatesMenu");
	u->autoAct = menu->addAction(Tr("Myobs.Update.Auto", "Check for Updates Automatically (once a day)"));
	u->autoAct->setObjectName("myobsUpdateAuto");
	u->autoAct->setCheckable(true);
	u->autoAct->setChecked(config_get_bool(cfg, "myobs", "UpdateAuto"));
	u->autoAct->setToolTip(Tr("Myobs.Update.AutoTip", "Never while Game Mode is on or while streaming or recording"));
	u->checkAct = menu->addAction(Tr("Myobs.Update.CheckNow", "Check Now"));
	u->checkAct->setObjectName("myobsUpdateCheckNow");
	menu->addSeparator();
	QAction *ver = menu->addAction(QString(Tr("Myobs.Update.Version", "You have myobs %1")).arg(MYOBS_VERSION));
	ver->setEnabled(false);
	ui->menuTools->addSeparator();
	ui->menuTools->addMenu(menu);
	QObject::connect(u->autoAct, &QAction::toggled, main, [](bool on) {
		config_set_bool(Cfg(), "myobs", "UpdateAuto", on);
		config_save_safe(Cfg(), "tmp", nullptr);
		if (on)
			TryBackgroundCheck();
	});
	QObject::connect(u->checkAct, &QAction::triggered, main, [main]() { CheckForUpdatesNow(main); });

	/* first check 20 s after startup, then look every hour (still at most once per 24 h) */
	bool okDelay = false;
	int delay = EnvStr("MYOBS_UPDATE_DELAY").toInt(&okDelay);
	if (!okDelay || delay < 0)
		delay = 20;
	QTimer::singleShot(delay * 1000, main, []() { TryBackgroundCheck(); });
	QTimer *hourly = new QTimer(main);
	hourly->setInterval(60 * 60 * 1000);
	QObject::connect(hourly, &QTimer::timeout, main, []() { TryBackgroundCheck(); });
	hourly->start();

	/* never leave a curl thread running past shutdown */
	QObject::connect(App(), &QCoreApplication::aboutToQuit, main, []() {
		for (const QPointer<Fetch> &f : fetches) {
			if (f && f->isRunning()) {
				f->cancel = true;
				f->wait(5000);
			}
		}
	});
}

} // namespace myobs
