/* myobs: own config folder for installed (non-portable) myobs.
 *
 * Real OBS Studio keeps its settings in <user config>/obs-studio (%APPDATA%\obs-studio,
 * ~/Library/Application Support/obs-studio, ~/.config/obs-studio). An installed myobs used the same
 * folder and overwrote OBS settings. GetAppConfigPath / GetAppConfigPathPtr (OBSApp.cpp) now put
 * everything under <user config>/myobs, so the layout is <user config>/myobs/obs-studio/..., the
 * same as the portable rundir (config/obs-studio/...). Portable mode is unchanged.
 *
 * First start of an installed myobs with no <user config>/myobs but an existing OBS Studio folder:
 * one-time "Import settings from OBS Studio" (copy, never move). */
#include <util/platform.h>
#include <util/config-file.h>
#include <util/util.hpp>

#include <QMessageBox>
#include <QPushButton>

#include <filesystem>
#include <string>
#include <system_error>

namespace fs = std::filesystem;

namespace {

bool checked = false;
bool fresh = false; /* no myobs folder yet, an OBS Studio folder exists: offer the import */

fs::path UserConfigBase()
{
	BPtr<char> base = os_get_config_path_ptr(nullptr);
	return base ? fs::u8path(base.Get()) : fs::path();
}

void CheckFresh()
{
	if (checked)
		return;
	checked = true;
	fs::path base = UserConfigBase();
	std::error_code ec;
	if (base.empty())
		return;
	fresh = !fs::exists(base / "myobs", ec) && fs::exists(base / "obs-studio" / "basic", ec);
}

/* caches, logs and crash dumps are not worth copying (and the browser cache can be huge) */
bool SkipDir(const fs::path &p)
{
	static const char *const skip[] = {"logs", "crashes", "updates", "profiler_data", ".sentinel",
					   "Cache", "Code Cache", "GPUCache", "shader-cache"};
	const std::string n = p.filename().u8string();
	for (const char *s : skip)
		if (n == s)
			return true;
	return false;
}

bool CopyTree(const fs::path &from, const fs::path &to, size_t &files)
{
	std::error_code ec;
	fs::create_directories(to, ec);
	fs::recursive_directory_iterator it(from, fs::directory_options::skip_permission_denied, ec), end;
	if (ec)
		return false;
	for (; it != end; it.increment(ec)) {
		if (ec)
			return false;
		const fs::path &src = it->path();
		if (it->is_directory(ec)) {
			if (SkipDir(src)) {
				it.disable_recursion_pending();
				continue;
			}
			fs::create_directories(to / fs::relative(src, from, ec), ec);
		} else if (it->is_regular_file(ec)) {
			fs::path dst = to / fs::relative(src, from, ec);
			fs::create_directories(dst.parent_path(), ec);
			if (fs::copy_file(src, dst, fs::copy_options::skip_existing, ec))
				files++;
		}
	}
	return true;
}

/* global.ini may name the old base folder explicitly as a location: drop those, so the copy
 * uses the myobs folder instead of writing into OBS Studio's again */
void FixLocations(const fs::path &base, const fs::path &globalIni)
{
	config_t *cfg = nullptr;
	if (config_open(&cfg, globalIni.u8string().c_str(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS)
		return;
	std::error_code ec;
	bool changed = false;
	for (const char *key : {"Configuration", "SceneCollections", "Profiles", "PluginManagerSettings"}) {
		const char *v = config_get_string(cfg, "Locations", key);
		if (!v || !*v)
			continue;
		if (fs::equivalent(fs::u8path(v), base, ec)) {
			config_remove_value(cfg, "Locations", key);
			changed = true;
		}
	}
	if (changed)
		config_save_safe(cfg, "tmp", nullptr);
	config_close(cfg);
}

} // namespace

/* "obs-studio/basic" -> "myobs/obs-studio/basic", nullptr -> "myobs" (non-portable only) */
std::string MyobsConfigSubpath(const char *name)
{
	CheckFresh();
	std::string s = "myobs";
	if (name && *name) {
		s += '/';
		s += name;
	}
	return s;
}

/* OBSApp::AppInit, before any user folder is created. Non-portable only. */
void MyobsOfferConfigImport()
{
	CheckFresh();
	if (!fresh)
		return;
	fresh = false;
	const fs::path base = UserConfigBase();
	const fs::path obsDir = base / "obs-studio";
	const fs::path myDir = base / "myobs";

	QMessageBox box;
	box.setWindowTitle("myobs");
	box.setIcon(QMessageBox::Question);
	box.setText("Import your settings from OBS Studio?");
	box.setInformativeText(QString("myobs keeps its own settings, separate from OBS Studio, in\n%1\n\n"
				       "Import copies your OBS Studio scenes, profiles, settings and plugin settings "
				       "into it. OBS Studio itself is not changed.")
				       .arg(QString::fromStdString(myDir.u8string())));
	QPushButton *yes = box.addButton("Import settings from OBS Studio", QMessageBox::AcceptRole);
	box.addButton("Start fresh", QMessageBox::RejectRole);
	box.setDefaultButton(yes);
	box.exec();

	std::error_code ec;
	fs::create_directories(myDir, ec); /* one-time: the folder now exists either way */
	if (box.clickedButton() != yes) {
		blog(LOG_INFO, "[myobs] config: starting fresh in %s", myDir.u8string().c_str());
		return;
	}
	size_t files = 0;
	bool ok = CopyTree(obsDir, myDir / "obs-studio", files);
	FixLocations(base, myDir / "obs-studio" / "global.ini");
	blog(LOG_INFO, "[myobs] config: imported %zu files from %s to %s%s", files, obsDir.u8string().c_str(),
	     myDir.u8string().c_str(), ok ? "" : " (with errors)");
	if (!ok)
		QMessageBox::warning(nullptr, "myobs",
				     "Some OBS Studio settings could not be copied. myobs starts with what was copied.");
}
