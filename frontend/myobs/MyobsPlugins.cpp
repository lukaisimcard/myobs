/* myobs: choose which myobs effect/plugin modules load.
 *
 * - The Windows installer components page (All effects / None / Custom) writes
 *   <install dir>/myobs-setup-plugins.ini: [Plugins] Disabled=a,b  Stamp=<install time>.
 *   Silent installs (updater) do not write it, so an update keeps the user's choice.
 * - The user's choice lives in <config>/obs-studio/myobs-plugins.ini ([Plugins] Disabled=...).
 *   A new installer stamp replaces it once ([Plugins] SetupStamp remembers the applied one).
 * - Before core modules load, every disabled myobs module is passed to obs_add_disabled_module
 *   (libobs lets myobs-* core modules be disabled). A disabled module costs nothing: no DLL load.
 * - Tools > myobs Effects & Plugins... changes the choice (restart to apply).
 * Test hooks: MYOBS_PLUGINS_DISABLED=a,b (extra, not saved). MYOBS_PLUGINS_SHOT=<png> opens the dialog after start, saves a grab and closes it. */
#include "Myobs.hpp"

#include <OBSApp.hpp>

#include <obs.h>
#include <util/config-file.h>
#include <util/util.hpp>

#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include <set>
#include <string>
#include <vector>

extern bool restart;

namespace {

struct PluginInfo {
	const char *module;
	const char *label;
	const char *desc;
};

const PluginInfo kPlugins[] = {
	{"myobs-vfx", "Video effects", "Move, Mouse Zoom, Scale to Sound, Stroke/Glow/Shadow, 3D transitions"},
	{"myobs-filters", "Webcam filters", "Upscale, Webcam Enhance, Looks, Shape Mask, Virtual Key Light"},
	{"myobs-ai", "AI effects", "AI Background, Low-light, Face Framing, AI Upscale, Noise Removal"},
	{"myobs-ntsc", "Retro NTSC / VHS", "ntsc-rs analog video look"},
	{"myobs-sources", "Extra sources", "Source Clone, Freeze, Instant Replay, Gradient, Timer / Clock"},
	{"myobs-record", "Recording and overlays", "Source Record, Lower Third, Chat"},
	{"myobs-captions", "Live captions", "Speech to text captions filter and source"},
	{"myobs-3d", "3D scenes", "3D Scene source and editor"},
	{"myobs-vertical", "Vertical canvas", "Second 9:16 canvas for vertical streams"},
	{"myobs-tools", "Tools", "Multistream, Capture Doctor"},
};

std::string UserIniPath()
{
	char path[512];
	if (GetAppConfigPath(path, sizeof(path), "obs-studio/myobs-plugins.ini") <= 0)
		return {};
	return path;
}

std::string SetupIniPath()
{
	/* obs64.exe lives in <install>/bin/64bit */
	QDir dir(QCoreApplication::applicationDirPath());
	return QDir::cleanPath(dir.absoluteFilePath("../../myobs-setup-plugins.ini")).toStdString();
}

std::set<std::string> Split(const char *s)
{
	std::set<std::string> out;
	std::string cur;
	for (const char *p = s ? s : ""; ; p++) {
		if (*p == ',' || *p == ';' || *p == 0) {
			size_t a = cur.find_first_not_of(" \t"), b = cur.find_last_not_of(" \t");
			if (a != std::string::npos)
				out.insert(cur.substr(a, b - a + 1));
			cur.clear();
			if (!*p)
				break;
		} else {
			cur += *p;
		}
	}
	return out;
}

std::string Join(const std::set<std::string> &s)
{
	std::string out;
	for (auto &x : s)
		out += (out.empty() ? "" : ",") + x;
	return out;
}

bool Known(const std::string &m)
{
	for (auto &p : kPlugins)
		if (m == p.module)
			return true;
	return false;
}

std::set<std::string> LoadDisabled()
{
	std::set<std::string> disabled;
	const std::string user = UserIniPath();
	ConfigFile cfg;
	if (user.empty() || cfg.Open(user.c_str(), CONFIG_OPEN_ALWAYS) != CONFIG_SUCCESS)
		return disabled;
	disabled = Split(config_get_string(cfg, "Plugins", "Disabled"));

	ConfigFile setup;
	const std::string setupPath = SetupIniPath();
	if (setup.Open(setupPath.c_str(), CONFIG_OPEN_EXISTING) == CONFIG_SUCCESS) {
		const char *stamp = config_get_string(setup, "Plugins", "Stamp");
		const char *applied = config_get_string(cfg, "Plugins", "SetupStamp");
		if (stamp && *stamp && (!applied || strcmp(stamp, applied) != 0)) {
			disabled = Split(config_get_string(setup, "Plugins", "Disabled"));
			config_set_string(cfg, "Plugins", "Disabled", Join(disabled).c_str());
			config_set_string(cfg, "Plugins", "SetupStamp", stamp);
			cfg.SaveSafe("tmp");
			blog(LOG_INFO, "[myobs] plugins: applied installer choice (disabled: %s)",
			     disabled.empty() ? "none" : Join(disabled).c_str());
		}
	}
	return disabled;
}

void SaveDisabled(const std::set<std::string> &disabled)
{
	const std::string user = UserIniPath();
	ConfigFile cfg;
	if (user.empty() || cfg.Open(user.c_str(), CONFIG_OPEN_ALWAYS) != CONFIG_SUCCESS)
		return;
	config_set_string(cfg, "Plugins", "Disabled", Join(disabled).c_str());
	cfg.SaveSafe("tmp");
}

bool Present(const char *module)
{
	return obs_get_module(module) || obs_get_disabled_module(module);
}

QDialog *MakeDialog(OBSBasic *main)
{
	auto *dlg = new QDialog(main);
	dlg->setObjectName("myobsPluginsDialog");
	dlg->setWindowTitle("myobs Effects & Plugins");
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	auto *lay = new QVBoxLayout(dlg);

	auto *intro = new QLabel("Choose which myobs effects load. Turned-off plugins are not loaded at all, so they "
				 "use no memory, CPU or GPU. Changes apply after a restart.");
	intro->setWordWrap(true);
	lay->addWidget(intro);

	auto *all = new QRadioButton("All effects (recommended)");
	auto *none = new QRadioButton("None (plain OBS)");
	auto *custom = new QRadioButton("Custom:");
	lay->addWidget(all);
	lay->addWidget(none);
	lay->addWidget(custom);

	auto *listBox = new QWidget;
	auto *list = new QVBoxLayout(listBox);
	list->setContentsMargins(24, 0, 0, 0);
	const std::set<std::string> disabled = LoadDisabled();
	std::vector<std::pair<std::string, QCheckBox *>> boxes;
	for (auto &p : kPlugins) {
		if (!Present(p.module))
			continue;
		auto *cb = new QCheckBox(QString("%1  -  %2").arg(p.label, p.desc));
		cb->setChecked(!disabled.count(p.module));
		cb->setToolTip(p.module);
		list->addWidget(cb);
		boxes.emplace_back(p.module, cb);
	}
	lay->addWidget(listBox);

	size_t on = 0;
	for (auto &b : boxes)
		on += b.second->isChecked();
	(on == boxes.size() ? all : on == 0 ? none : custom)->setChecked(true);

	auto setAll = [boxes](bool v) {
		for (auto &b : boxes)
			b.second->setChecked(v);
	};
	QObject::connect(all, &QRadioButton::clicked, dlg, [setAll] { setAll(true); });
	QObject::connect(none, &QRadioButton::clicked, dlg, [setAll] { setAll(false); });
	for (auto &b : boxes)
		QObject::connect(b.second, &QCheckBox::clicked, dlg, [custom] { custom->setChecked(true); });

	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	lay->addWidget(bb);
	QObject::connect(bb, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
	QObject::connect(bb, &QDialogButtonBox::accepted, dlg, [dlg, boxes, disabled, main] {
		std::set<std::string> next;
		for (auto &d : disabled)
			if (!Known(d)) /* keep entries we do not show */
				next.insert(d);
		for (auto &b : boxes)
			if (!b.second->isChecked())
				next.insert(b.first);
		dlg->accept();
		if (next == disabled)
			return;
		SaveDisabled(next);
		blog(LOG_INFO, "[myobs] plugins: choice saved (disabled: %s)",
		     next.empty() ? "none" : Join(next).c_str());
		if (QMessageBox::question(main, "myobs", "Restart myobs now to apply the change?") ==
		    QMessageBox::Yes) {
			restart = true;
			main->close();
		}
	});
	return dlg;
}

} // namespace

/* PluginManager::preLoad, before obs_load_core_modules */
void MyobsApplyPluginChoice()
{
	std::set<std::string> off = LoadDisabled();
	if (const char *test = getenv("MYOBS_PLUGINS_DISABLED")) /* test hook, not saved */
		for (auto &m : Split(test))
			off.insert(m);
	for (const std::string &m : off) {
		obs_add_disabled_module(m.c_str());
		blog(LOG_INFO, "[myobs] plugins: '%s' turned off (Tools > myobs Effects & Plugins)", m.c_str());
	}
}

namespace myobs {
void InitPluginChoice(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	auto *act = new QAction("myobs Effects && Plugins...", main);
	act->setObjectName("myobsPluginsAction");
	ui->menuTools->addAction(act);
	QObject::connect(act, &QAction::triggered, main, [main] { MakeDialog(main)->show(); });

	const char *shot = getenv("MYOBS_PLUGINS_SHOT");
	if (shot && *shot) {
		std::string path = shot;
		QTimer::singleShot(4000, main, [main, path] {
			QDialog *dlg = MakeDialog(main);
			dlg->show();
			QTimer::singleShot(800, dlg, [dlg, path] {
				bool ok = dlg->grab().save(QString::fromStdString(path));
				blog(LOG_INFO, "[myobs] plugins: dialog shot %s %s", path.c_str(), ok ? "saved" : "FAILED");
				dlg->reject();
			});
		});
	}
}
} // namespace myobs
