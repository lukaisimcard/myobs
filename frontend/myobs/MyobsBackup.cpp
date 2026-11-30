/* myobs: automatic backups of scene collections and profiles (last 20 versions each),
 * kept in config/obs-studio/myobs-backups, and File > Restore Backup... */
#include "Myobs.hpp"

#include <qt-wrappers.hpp>

#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileSystemWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <fstream>
#include <functional>
#include <sstream>

namespace fs = std::filesystem;
using namespace std;

namespace myobs {

static constexpr size_t kKeep = 20;
static constexpr const char *kTimeFormat = "yyyyMMdd-HHmmss";

static fs::path BackupRoot()
{
	return ConfigDir() / "myobs-backups";
}
static fs::path ScenesDir()
{
	return App()->userScenesLocation / "obs-studio" / "basic" / "scenes";
}
static fs::path ProfilesDir()
{
	return App()->userProfilesLocation / "obs-studio" / "basic" / "profiles";
}

static string ReadFile(const fs::path &p)
{
	ifstream f(p, ios::binary);
	stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

/* Backup entries of one item, newest first. Names are timestamps so they sort by time. */
static vector<fs::path> Entries(const fs::path &dir)
{
	vector<fs::path> out;
	error_code ec;
	if (!fs::is_directory(dir, ec))
		return out;
	for (auto &e : fs::directory_iterator(dir, ec))
		out.push_back(e.path());
	sort(out.begin(), out.end(), [](auto &a, auto &b) { return a.filename() > b.filename(); });
	return out;
}

static void Prune(const fs::path &dir)
{
	auto entries = Entries(dir);
	error_code ec;
	for (size_t i = kKeep; i < entries.size(); i++)
		fs::remove_all(entries[i], ec);
}

static string Stamp()
{
	return QDateTime::currentDateTime().toString(kTimeFormat).toStdString();
}

static void BackupSceneFile(const fs::path &file)
{
	string data = ReadFile(file);
	if (data.empty())
		return;
	fs::path dir = BackupRoot() / "scenes" / file.stem();
	auto entries = Entries(dir);
	if (!entries.empty() && ReadFile(entries.front()) == data)
		return;
	error_code ec;
	fs::create_directories(dir, ec);
	fs::path dst = dir / (Stamp() + ".json");
	ofstream(dst, ios::binary) << data;
	Prune(dir);
}

static string ProfileFingerprint(const fs::path &dir)
{
	string all;
	vector<fs::path> files;
	error_code ec;
	for (auto &e : fs::directory_iterator(dir, ec))
		if (e.is_regular_file())
			files.push_back(e.path());
	sort(files.begin(), files.end());
	for (auto &f : files)
		all += f.filename().u8string() + '\n' + ReadFile(f) + '\n';
	return all;
}

static void BackupProfileDir(const fs::path &profile)
{
	error_code ec;
	if (!fs::exists(profile / "basic.ini", ec))
		return;
	fs::path dir = BackupRoot() / "profiles" / profile.filename();
	auto entries = Entries(dir);
	if (!entries.empty() && ProfileFingerprint(entries.front()) == ProfileFingerprint(profile))
		return;
	fs::path dst = dir / Stamp();
	fs::create_directories(dst, ec);
	for (auto &e : fs::directory_iterator(profile, ec))
		if (e.is_regular_file())
			fs::copy_file(e.path(), dst / e.path().filename(), fs::copy_options::overwrite_existing, ec);
	Prune(dir);
}

static void BackupAll()
{
	error_code ec;
	for (auto &e : fs::directory_iterator(ScenesDir(), ec)) {
		if (e.is_regular_file() && e.path().extension() == ".json")
			BackupSceneFile(e.path());
	}
	for (auto &e : fs::directory_iterator(ProfilesDir(), ec)) {
		if (e.is_directory())
			BackupProfileDir(e.path());
	}
}

static QTimer *backupTimer = nullptr;

static void ScheduleBackup()
{
	if (backupTimer)
		backupTimer->start();
}

void InitBackup(OBSBasic *main)
{
	backupTimer = new QTimer(main);
	backupTimer->setSingleShot(true);
	backupTimer->setInterval(3000);
	QObject::connect(backupTimer, &QTimer::timeout, main, []() {
		try {
			BackupAll();
		} catch (const exception &e) {
			blog(LOG_WARNING, "[myobs] backup failed: %s", e.what());
		}
	});

	/* scene collections are saved through the save callback; profiles are plain files */
	obs_frontend_add_save_callback([](obs_data_t *, bool saving, void *) {
		if (saving)
			QMetaObject::invokeMethod(backupTimer, [] { ScheduleBackup(); }, Qt::QueuedConnection);
	}, nullptr);

	auto *watcher = new QFileSystemWatcher(main);
	auto watchProfiles = [watcher]() {
		if (!watcher->directories().isEmpty())
			watcher->removePaths(watcher->directories());
		watcher->addPath(QString::fromStdString(ScenesDir().u8string()));
		error_code ec;
		for (auto &e : fs::directory_iterator(ProfilesDir(), ec))
			if (e.is_directory())
				watcher->addPath(QString::fromStdString(e.path().u8string()));
	};
	watchProfiles();
	QObject::connect(watcher, &QFileSystemWatcher::directoryChanged, main, [](const QString &) { ScheduleBackup(); });

	obs_frontend_add_event_callback(
		[](enum obs_frontend_event event, void *param) {
			auto *watch = static_cast<function<void()> *>(param);
			switch (event) {
			case OBS_FRONTEND_EVENT_FINISHED_LOADING:
			case OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED:
			case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
			case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
				(*watch)();
				ScheduleBackup();
				break;
			case OBS_FRONTEND_EVENT_EXIT:
				BackupAll();
				break;
			default:
				break;
			}
		},
		new function<void()>(watchProfiles));
}

/* ------------------------------------------------------------------ */
/* Restore dialog                                                       */

static QString Pretty(const fs::path &entry)
{
	QString stem = QString::fromStdString(entry.stem().u8string());
	QDateTime t = QDateTime::fromString(stem, kTimeFormat);
	return t.isValid() ? t.toString("yyyy-MM-dd HH:mm:ss") : stem;
}

static QString SceneName(const fs::path &file)
{
	OBSDataAutoRelease data = obs_data_create_from_json_file(file.u8string().c_str());
	const char *name = obs_data_get_string(data, "name");
	return (name && *name) ? QString::fromUtf8(name) : QString::fromStdString(file.parent_path().filename().u8string());
}

static QString ProfileName(const fs::path &dir)
{
	ConfigFile config;
	if (config.Open((dir / "basic.ini").u8string().c_str(), CONFIG_OPEN_EXISTING) == CONFIG_SUCCESS) {
		const char *name = config_get_string(config, "General", "Name");
		if (name && *name)
			return QString::fromUtf8(name);
	}
	return QString::fromStdString(dir.parent_path().filename().u8string());
}

static string SafeFileName(const QString &name)
{
	string out;
	for (QChar c : name)
		out += (c.isLetterOrNumber() || c == '-' || c == '_') ? c.toLatin1() ? c.toLatin1() : '_' : '_';
	return out;
}

static bool RestoreScene(OBSBasic *main, const fs::path &entry, QString &newName)
{
	OBSDataAutoRelease data = obs_data_create_from_json_file(entry.u8string().c_str());
	if (!data)
		return false;
	QString base = SceneName(entry) + " (" + QString(T("Myobs.Backup.Suffix")).arg(Pretty(entry)) + ")";
	newName = base;
	for (int i = 2; MyobsBridge::HasSceneCollection(main, newName.toStdString()); i++)
		newName = base + " " + QString::number(i);
	obs_data_set_string(data, "name", newName.toUtf8().constData());

	fs::path file = ScenesDir() / (SafeFileName(newName) + ".json");
	for (int i = 2; fs::exists(file); i++)
		file = ScenesDir() / (SafeFileName(newName) + "_" + to_string(i) + ".json");
	if (!obs_data_save_json_safe(data, file.u8string().c_str(), "tmp", "bak"))
		return false;
	MyobsBridge::RefreshSceneCollections(main);
	return true;
}

static bool RestoreProfile(OBSBasic *main, const fs::path &entry, QString &newName)
{
	QString base = ProfileName(entry) + " (" + QString(T("Myobs.Backup.Suffix")).arg(Pretty(entry)) + ")";
	newName = base;
	for (int i = 2; MyobsBridge::HasProfile(main, newName.toStdString()); i++)
		newName = base + " " + QString::number(i);

	fs::path dir = ProfilesDir() / SafeFileName(newName);
	for (int i = 2; fs::exists(dir); i++)
		dir = ProfilesDir() / (SafeFileName(newName) + "_" + to_string(i));
	error_code ec;
	fs::create_directories(dir, ec);
	for (auto &e : fs::directory_iterator(entry, ec))
		if (e.is_regular_file())
			fs::copy_file(e.path(), dir / e.path().filename(), fs::copy_options::overwrite_existing, ec);

	ConfigFile config;
	if (config.Open((dir / "basic.ini").u8string().c_str(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS)
		return false;
	config_set_string(config, "General", "Name", newName.toUtf8().constData());
	config.SaveSafe("tmp");
	MyobsBridge::RefreshProfiles(main);
	return true;
}

void ShowRestoreDialog(OBSBasic *main)
{
	BackupAll(); /* make sure the current state is in the list too */

	QDialog dlg(main);
	dlg.setObjectName("myobsRestore");
	dlg.setWindowTitle(T("Myobs.Backup.Title"));
	dlg.resize(620, 460);
	auto *layout = new QVBoxLayout(&dlg);
	auto *help = new QLabel(T("Myobs.Backup.Help"));
	help->setWordWrap(true);
	layout->addWidget(help);

	auto *tree = new QTreeWidget;
	tree->setHeaderHidden(true);
	layout->addWidget(tree);

	enum { RolePath = Qt::UserRole, RoleKind };
	auto addGroup = [&](const char *titleKey, const fs::path &root, int kind) {
		auto *group = new QTreeWidgetItem(tree, {T(titleKey)});
		group->setFlags(Qt::ItemIsEnabled);
		error_code ec;
		vector<fs::path> items;
		for (auto &e : fs::directory_iterator(root, ec))
			if (e.is_directory())
				items.push_back(e.path());
		for (auto &itemDir : items) {
			auto entries = Entries(itemDir);
			if (entries.empty())
				continue;
			QString name = kind == 0 ? SceneName(entries.front()) : ProfileName(entries.front());
			auto *item = new QTreeWidgetItem(group, {name});
			item->setFlags(Qt::ItemIsEnabled);
			for (auto &entry : entries) {
				auto *child = new QTreeWidgetItem(item, {Pretty(entry)});
				child->setData(0, RolePath, QString::fromStdString(entry.u8string()));
				child->setData(0, RoleKind, kind);
			}
		}
		if (!group->childCount())
			new QTreeWidgetItem(group, {T("Myobs.Backup.Empty")});
		group->setExpanded(true);
	};
	addGroup("Myobs.Backup.SceneCollections", BackupRoot() / "scenes", 0);
	addGroup("Myobs.Backup.Profiles", BackupRoot() / "profiles", 1);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
	QPushButton *restoreBtn = buttons->addButton(T("Myobs.Backup.RestoreButton"), QDialogButtonBox::ActionRole);
	QPushButton *folderBtn = buttons->addButton(T("Myobs.Backup.OpenFolder"), QDialogButtonBox::ActionRole);
	restoreBtn->setEnabled(false);
	layout->addWidget(buttons);

	QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	QObject::connect(tree, &QTreeWidget::currentItemChanged, &dlg, [restoreBtn](QTreeWidgetItem *cur) {
		restoreBtn->setEnabled(cur && !cur->data(0, RolePath).toString().isEmpty());
	});
	QObject::connect(folderBtn, &QPushButton::clicked, &dlg, []() {
		error_code ec;
		fs::create_directories(BackupRoot(), ec);
		QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(BackupRoot().u8string())));
	});

	auto doRestore = [&]() {
		QTreeWidgetItem *cur = tree->currentItem();
		if (!cur || cur->data(0, RolePath).toString().isEmpty())
			return;
		fs::path entry = fs::u8path(cur->data(0, RolePath).toString().toStdString());
		int kind = cur->data(0, RoleKind).toInt();
		QString newName;
		bool ok = kind == 0 ? RestoreScene(main, entry, newName) : RestoreProfile(main, entry, newName);
		if (!ok) {
			OBSMessageBox::warning(&dlg, T("Myobs.Backup.Title"), T("Myobs.Backup.Failed"));
			return;
		}
		auto answer = OBSMessageBox::question(&dlg, T("Myobs.Backup.Title"),
						      QString(T("Myobs.Backup.SwitchNow")).arg(newName));
		if (answer == QMessageBox::Yes) {
			if (kind == 0) {
				obs_frontend_set_current_scene_collection(newName.toUtf8().constData());
			} else if (main->Active()) {
				OBSMessageBox::warning(&dlg, T("Myobs.Backup.Title"), T("Myobs.Backup.ProfileActive"));
			} else {
				obs_frontend_set_current_profile(newName.toUtf8().constData());
			}
			dlg.accept();
		}
		Notify(main, QString(T("Myobs.Backup.Restored")).arg(newName));
	};
	QObject::connect(restoreBtn, &QPushButton::clicked, &dlg, doRestore);
	QObject::connect(tree, &QTreeWidget::itemDoubleClicked, &dlg, doRestore);

	dlg.exec();
}

} // namespace myobs
