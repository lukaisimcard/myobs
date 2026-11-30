/* Capture doctor UI: Tools menu toggle (saved in plugin_config/myobs-tools/capture-doctor.json)
 * and the non-modal notification shown when a capture source stays black. */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include "myobs-tools.h"

#include <QAction>
#include <QApplication>
#include <QMainWindow>
#include <QMessageBox>
#include <QMetaObject>
#include <QString>
#include <QTimer>

static QString T(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

static char *doctor_config_file()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	return obs_module_config_path("capture-doctor.json");
}

extern "C" bool myobs_capture_doctor_enabled_saved(void)
{
	char *path = doctor_config_file();
	obs_data_t *data = path ? obs_data_create_from_json_file_safe(path, "bak") : nullptr;
	bfree(path);
	bool enabled = true;
	if (data) {
		obs_data_set_default_bool(data, "enabled", true);
		enabled = obs_data_get_bool(data, "enabled");
		obs_data_release(data);
	}
	return enabled;
}

static void save_enabled(bool enabled)
{
	obs_data_t *data = obs_data_create();
	obs_data_set_bool(data, "enabled", enabled);
	char *path = doctor_config_file();
	if (path)
		obs_data_save_json_safe(data, path, "tmp", "bak");
	bfree(path);
	obs_data_release(data);
}

static void frontend_event(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_EXIT)
		myobs_capture_doctor_shutdown();
}

extern "C" void myobs_capture_doctor_ui_load(void)
{
	auto *action = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(obs_module_text("CaptureDoctor.Menu")));
	if (action) {
		action->setCheckable(true);
		action->setChecked(myobs_capture_doctor_enabled_saved());
		action->setToolTip(T("CaptureDoctor.MenuTip"));
		QObject::connect(action, &QAction::toggled, [](bool on) {
			myobs_capture_doctor_set_enabled(on);
			save_enabled(on);
			blog(LOG_INFO, "[myobs] capture doctor %s", on ? "on" : "off");
		});
	}
	obs_frontend_add_event_callback(frontend_event, nullptr);
}

extern "C" void myobs_capture_doctor_notify(const char *source_name, const char *source_type, const char *hints)
{
	QString name = QString::fromUtf8(source_name);
	QString type = QString::fromUtf8(source_type);
	QString text = QString::fromUtf8(hints);

	QMetaObject::invokeMethod(
		qApp,
		[name, type, text]() {
			auto *main = static_cast<QWidget *>(obs_frontend_get_main_window());
			auto *box = new QMessageBox(main);
			box->setAttribute(Qt::WA_DeleteOnClose);
			box->setIcon(QMessageBox::Warning);
			box->setWindowTitle(T("CaptureDoctor.Title"));
			box->setText(T("CaptureDoctor.Black").arg(name));
			QString html = text.toHtmlEscaped().replace("\n", "<br>");
			box->setInformativeText(html);
			box->setTextFormat(Qt::RichText);
			box->setStandardButtons(QMessageBox::Ok);
			box->setWindowModality(Qt::NonModal);
			box->setObjectName("myobsCaptureDoctorBox");
			box->show();
			const char *dir = getenv("MYOBS_TOOLS_SHOT_DIR");
			if (dir && *dir) {
				QString path = QString::fromUtf8(dir) + "/capture-doctor.png";
				QTimer::singleShot(500, box, [box, path]() { box->grab().save(path); });
			}
		},
		Qt::QueuedConnection);
}
