/* myobs: entry points and shared helpers for the myobs frontend features. */
#include "Myobs.hpp"
#include "MyobsCategories.hpp"
#include "MyobsThemeEditor.hpp"
#include "MyobsUpdater.hpp"

#include <obs-frontend-api.h>

#include <utility/platform.hpp>

#include <util/platform.h>
#include <util/source-profiler.h>
#include <util/text-lookup.h>

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QTimer>
#include <QTreeWidget>

#include <functional>
#include <memory>

using namespace std;

void MyobsLoadLocale(lookup_t *lookup, const std::string &locale)
{
	string path;
	/* new myobs strings: English first as fallback, then the user's language */
	if (GetDataFilePath("myobs/locale/en-US.ini", path))
		text_lookup_add(lookup, path.c_str());
	if (locale != "en-US" && GetDataFilePath(("myobs/locale/" + locale + ".ini").c_str(), path))
		text_lookup_add(lookup, path.c_str());

	/* "OBS Studio" -> "myobs" in visible strings, only where we have a matching language file */
	if (GetDataFilePath(("myobs/rebrand/" + locale + ".ini").c_str(), path))
		text_lookup_add(lookup, path.c_str());
	else if (locale.rfind("en", 0) == 0 && GetDataFilePath("myobs/rebrand/en-US.ini", path))
		text_lookup_add(lookup, path.c_str());
}

namespace myobs {

filesystem::path ConfigDir()
{
	return App()->userConfigLocation / "obs-studio";
}

/* Small toast in the bottom-right corner of the main window, plus status bar and tray. */
void Notify(OBSBasic *main, const QString &text, bool warning)
{
	blog(LOG_INFO, "[myobs] %s", text.toUtf8().constData());

	static QPointer<QLabel> toast;
	if (!toast) {
		toast = new QLabel(main);
		toast->setObjectName("myobsToast");
		toast->setWordWrap(true);
		toast->setMargin(12);
		toast->setAttribute(Qt::WA_TransparentForMouseEvents);
	}
	toast->setStyleSheet(QString("QLabel#myobsToast { background: %1; color: white; border-radius: 6px; }")
				     .arg(warning ? "rgba(170, 60, 40, 235)" : "rgba(98, 54, 224, 235)"));
	toast->setText(text);
	toast->setFixedWidth(360);
	toast->adjustSize();
	QRect r = main->rect();
	int bottom = r.bottom() - (main->statusBar() ? main->statusBar()->height() : 0) - 16;
	toast->move(r.right() - toast->width() - 16, bottom - toast->height());
	toast->raise();
	toast->show();

	static QTimer *hideTimer = nullptr;
	if (!hideTimer) {
		hideTimer = new QTimer(main);
		hideTimer->setSingleShot(true);
		QObject::connect(hideTimer, &QTimer::timeout, main, []() {
			if (toast)
				toast->hide();
		});
	}
	hideTimer->start(7000);

	if (main->statusBar())
		main->statusBar()->showMessage(text, 10000);
	if (!main->isActiveWindow())
		main->SysTrayNotify(text, warning ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information);
}

/* Opens Settings and selects a page by its title (a Basic.Settings.* locale key). */
void OpenSettingsPage(OBSBasic *main, const char *pageKey)
{
	QString page = T(pageKey);
	auto tries = make_shared<int>(0);
	QTimer *timer = new QTimer(main);
	timer->setInterval(50);
	QObject::connect(timer, &QTimer::timeout, main, [timer, tries, page]() {
		for (QWidget *w : QApplication::topLevelWidgets()) {
			if (!w->inherits("OBSBasicSettings") || !w->isVisible())
				continue;
			if (auto *list = w->findChild<QListWidget *>("listWidget")) {
				for (int i = 0; i < list->count(); i++) {
					if (list->item(i)->text() == page) {
						list->setCurrentRow(i);
						break;
					}
				}
			}
			timer->deleteLater();
			return;
		}
		if (++(*tries) > 100)
			timer->deleteLater();
	});
	timer->start();
	MyobsBridge::OpenSettings(main);
}

} // namespace myobs

using namespace myobs;

void MyobsUiTest(OBSBasic *main);
void MyobsControlInit(OBSBasic *main);
void MyobsThemeInit(OBSBasic *main);

static void InsertAfter(QMenu *menu, QAction *anchor, QAction *action)
{
	QList<QAction *> actions = menu->actions();
	int idx = actions.indexOf(anchor);
	if (idx >= 0 && idx + 1 < actions.size())
		menu->insertAction(actions[idx + 1], action);
	else
		menu->addAction(action);
}

namespace myobs {
void Init3DPreviewNav(OBSBasic *main); /* Myobs3DPreviewNav.cpp */
}

void MyobsInit(OBSBasic *main)
{
	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	MyobsThemeInit(main); /* MyobsTheme.cpp: myobs Black migration, dock title caps */

	/* File > Restore Backup... */
	QAction *restore = new QAction(T("Myobs.Backup.Restore"), main);
	restore->setObjectName("myobsRestoreBackup");
	InsertAfter(ui->menu_File, ui->actionShowProfileFolder, restore);
	QObject::connect(restore, &QAction::triggered, main, [main]() { ShowRestoreDialog(main); });

	/* Tools > Quick Start..., Command Palette... */
	QAction *quick = new QAction(T("Myobs.QuickStart"), main);
	quick->setObjectName("myobsQuickStart");
	ui->menuTools->insertAction(ui->autoConfigure, quick);
	QObject::connect(quick, &QAction::triggered, main, [main]() { ShowQuickStart(main); });

	QAction *palette = new QAction(T("Myobs.Palette"), main);
	palette->setObjectName("myobsCommandPalette");
	palette->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_K));
	InsertAfter(ui->menuTools, ui->autoConfigure, palette);
	QObject::connect(palette, &QAction::triggered, main, [main]() { ShowCommandPalette(main); });

	InitBackup(main);
	main->AddDockWidget(CreateHealthDock(main), Qt::RightDockWidgetArea);
	InitAudioReconnect(main);
	InitLayouts(main);
	InitMasterMeter(main);
	InitSettingsSearch(main);
	InitTemplates(main);
	InitChapters(main);
	InitGameMode(main); /* MyobsGameMode.cpp: Tools > Game Mode */
	MyobsControlInit(main); /* MyobsControl.cpp: Downstream Keyer, Scene Notes, Auto Scene Switcher */
	InitCategories(main); /* MyobsCategories.cpp: dev test only, menus hook in directly */
	InitThemeEditor(main); /* MyobsThemeEditor.cpp: Tools > Theme Editor..., Settings button */
	Init3DPreviewNav(main); /* Myobs3DPreviewNav.cpp: Alt+drag 3D camera in the preview */
	InitUpdater(main); /* MyobsUpdater.cpp: GitHub release updates, stock OBS updater off */
	InitPluginChoice(main); /* MyobsPlugins.cpp: Tools > myobs Effects & Plugins... */
	MyobsUiTest(main);
}

void MyobsFirstRun(OBSBasic *main)
{
	ShowQuickStart(main);
}

/* Dev UI test: MYOBS_UITEST=step,step,... runs steps 1.5 s apart after startup and saves
 * screenshots to MYOBS_UITEST_OUT. Steps: layout:<Preset>, palette:<query>, quickstart,
 * restore, notify, shot:<name>, perf:<seconds>. Used by myobs/scripts/test_ui.ps1, does nothing otherwise. */
static void LogPerfSource(obs_source_t *src, const char *indent)
{
	profiler_result_t r = {};
	if (!source_profiler_fill_result(src, &r) || (!r.render_sum && !r.tick_avg))
		return;
	blog(LOG_INFO, "[myobs] perf %s%-28s render cpu %7.3f ms gpu %7.3f ms (sum/frame cpu %7.3f gpu %7.3f) tick %6.3f ms",
	     indent, obs_source_get_name(src), r.render_avg / 1e6, r.render_gpu_avg / 1e6, r.render_sum / 1e6,
	     r.render_gpu_sum / 1e6, r.tick_avg / 1e6);
}

/* Renders the current scene at the base resolution and saves it as <out>/<name>.png (exact
 * pixels, for before/after comparisons of filters). */
static void SaveProgram(const QString &path)
{
	OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
	obs_video_info ovi = {};
	if (!scene || !obs_get_video_info(&ovi))
		return;
	const uint32_t cx = ovi.base_width, cy = ovi.base_height;
	QImage img(cx, cy, QImage::Format_RGBA8888);
	bool ok = false;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *stage = gs_stagesurface_create(cx, cy, GS_RGBA);
	if (gs_texrender_begin(tr, cx, cy)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(scene);
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(stage, gs_texrender_get_texture(tr));
		uint8_t *data;
		uint32_t linesize;
		if (gs_stagesurface_map(stage, &data, &linesize)) {
			for (uint32_t y = 0; y < cy; y++)
				memcpy(img.scanLine(y), data + (size_t)y * linesize, (size_t)cx * 4);
			gs_stagesurface_unmap(stage);
			ok = true;
		}
	}
	gs_stagesurface_destroy(stage);
	gs_texrender_destroy(tr);
	obs_leave_graphics();
	ok = ok && img.save(path);
	blog(LOG_INFO, "[myobs] uitest program %s: %s", path.toUtf8().constData(), ok ? "saved" : "FAILED");
}

static void LogPerf(os_cpu_usage_info_t *cpu)
{
	blog(LOG_INFO, "[myobs] perf frame %.3f ms, process cpu %.1f%%, lagged %u/%u",
	     obs_get_average_frame_time_ns() / 1e6, cpu ? os_cpu_usage_info_query(cpu) : -1.0,
	     obs_get_lagged_frames(), obs_get_total_frames());
	auto each = [](void *, obs_source_t *src) {
		LogPerfSource(src, "");
		obs_source_enum_filters(
			src, [](obs_source_t *, obs_source_t *f, void *) { LogPerfSource(f, "  filter "); }, nullptr);
		return true;
	};
	obs_enum_scenes(each, nullptr);
	obs_enum_sources(each, nullptr);
	if (cpu)
		os_cpu_usage_info_destroy(cpu);
}

static QWidget *FindTop(const char *objectName)
{
	for (QWidget *w : QApplication::topLevelWidgets())
		if (w->isVisible() && w->objectName() == objectName)
			return w;
	return nullptr;
}

void MyobsUiTest(OBSBasic *main)
{
	QString steps = qEnvironmentVariable("MYOBS_UITEST");
	if (steps.isEmpty())
		return;
	QString out = qEnvironmentVariable("MYOBS_UITEST_OUT", ".");
	auto shot = [out](QWidget *w, const QString &name) {
		if (!w)
			return;
		bool ok = w->grab().save(out + "/" + name + ".png");
		blog(LOG_INFO, "[myobs] uitest shot %s: %s", name.toUtf8().constData(), ok ? "saved" : "FAILED");
	};
	int t = 4000;
	auto at = [&](int delay, function<void()> fn) { QTimer::singleShot(t + delay, main, fn); };
	for (const QString &step : steps.split(',')) {
		QString name = step.section(':', 0, 0), arg = step.section(':', 1);
		if (name == "layout") {
			at(0, [main, arg]() { ApplyLayout(main, arg); });
			at(1000, [main, shot, arg]() { shot(main, "layout_" + arg); });
		} else if (name == "palette") {
			at(0, [main, arg]() {
				ShowCommandPalette(main);
				if (QWidget *p = FindTop("myobsCommandPalette"))
					p->findChild<QLineEdit *>()->setText(arg);
			});
			at(800, [shot, arg]() {
				QWidget *p = FindTop("myobsCommandPalette");
				shot(p, "palette_" + QString(arg).replace(' ', '_'));
				if (p)
					p->close();
			});
		} else if (name == "quickstart") {
			at(0, [main]() { ShowQuickStart(main); });
			for (int page = 0; page < 3; page++) {
				at(800 + page * 700, [shot, page]() {
					QWidget *d = FindTop("myobsQuickStart");
					shot(d, QString("quickstart_%1").arg(page + 1));
					if (!d)
						return;
					if (page < 2) {
						if (auto *next = d->findChild<QPushButton *>("myobsNext"))
							next->click();
					} else {
						static_cast<QDialog *>(d)->reject();
					}
				});
			}
			t += 2000;
		} else if (name == "quickstart-finish") {
			at(0, [main]() { ShowQuickStart(main); });
			at(800, []() {
				QWidget *d = FindTop("myobsQuickStart");
				auto *next = d ? d->findChild<QPushButton *>("myobsNext") : nullptr;
				for (int i = 0; next && i < 3; i++)
					next->click();
			});
			at(3000, [shot]() {
				QWidget *s = QApplication::activeModalWidget();
				shot(s, "quickstart_settings");
				if (auto *dlg = qobject_cast<QDialog *>(s))
					dlg->reject();
			});
			at(4000, [main, shot]() { shot(main, "quickstart_done"); });
			t += 3500;
		} else if (name == "restore-first") {
			at(0, [main]() { ShowRestoreDialog(main); });
			at(800, []() {
				QWidget *d = FindTop("myobsRestore");
				auto *tree = d ? d->findChild<QTreeWidget *>() : nullptr;
				if (!tree)
					return;
				QTreeWidgetItem *leaf = tree->topLevelItem(0)->child(0);
				leaf = leaf ? leaf->child(0) : nullptr;
				if (!leaf)
					return;
				tree->setCurrentItem(leaf);
				for (auto *b : d->findChildren<QPushButton *>())
					if (b->text() == T("Myobs.Backup.RestoreButton"))
						QTimer::singleShot(0, b, &QPushButton::click);
			});
			at(1800, [shot]() {
				/* "switch now?" question: answer No */
				auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
				shot(box, "restore_question");
				if (box && box->button(QMessageBox::No))
					box->button(QMessageBox::No)->click();
			});
			at(2600, [shot]() {
				QWidget *d = FindTop("myobsRestore");
				shot(d, "restore_after");
				if (d)
					static_cast<QDialog *>(d)->reject();
			});
			t += 1500;
		} else if (name == "audio-reconnect") {
			/* a mic source whose device id vanished, but whose device name is still present */
			auto holder = make_shared<OBSSource>();
			at(0, [holder]() {
				obs_properties_t *props = obs_get_source_properties("wasapi_input_capture");
				obs_property_t *p = obs_properties_get(props, "device_id");
				QString devName;
				for (size_t i = 0; p && i < obs_property_list_item_count(p); i++)
					if (strcmp(obs_property_list_item_string(p, i), "default") != 0) {
						devName = QString::fromUtf8(obs_property_list_item_name(p, i));
						break;
					}
				obs_properties_destroy(props);
				blog(LOG_INFO, "[myobs] uitest audio-reconnect: pretending '%s' got a new id",
				     devName.toUtf8().constData());
				OBSDataAutoRelease s = obs_data_create();
				obs_data_set_string(s, "device_id", "{myobs-uitest-gone-device}");
				OBSSourceAutoRelease src =
					obs_source_create("wasapi_input_capture", "myobs-uitest-mic", s, nullptr);
				OBSDataAutoRelease priv = obs_source_get_private_settings(src);
				obs_data_set_string(priv, "myobs_device_name", ("2- " + devName).toUtf8().constData());
				*holder = src.Get();
			});
			at(6000, [holder]() {
				OBSDataAutoRelease s = obs_source_get_settings(*holder);
				blog(LOG_INFO, "[myobs] uitest audio-reconnect: device_id now %s",
				     obs_data_get_string(s, "device_id"));
				obs_source_remove(*holder);
				*holder = nullptr;
			});
			t += 6000;
		} else if (name == "settings-search") {
			at(0, [main]() { MyobsBridge::OpenSettings(main); });
			at(0, [arg]() {
				QTimer::singleShot(1500, [arg]() {
					QWidget *s = QApplication::activeModalWidget();
					auto *edit = s ? s->findChild<QLineEdit *>("myobsSettingsSearch") : nullptr;
					blog(LOG_INFO, "[myobs] uitest settings-search: box %s", edit ? "found" : "MISSING");
					if (edit)
						edit->setText(arg);
				});
				QTimer::singleShot(2500, [arg]() {
					QWidget *s = QApplication::activeModalWidget();
					if (!s)
						return;
					auto *list = s->findChild<QListWidget *>("listWidget");
					QStringList shown;
					for (int i = 0; list && i < list->count(); i++)
						if (!list->item(i)->isHidden())
							shown << list->item(i)->text() + "(" + list->item(i)->toolTip() + ")";
					blog(LOG_INFO, "[myobs] uitest settings-search '%s': %s", arg.toUtf8().constData(),
					     shown.join(", ").toUtf8().constData());
					bool ok = s->grab().save(qEnvironmentVariable("MYOBS_UITEST_OUT", ".") + "/settings_" +
								 QString(arg).replace(' ', '_') + ".png");
					blog(LOG_INFO, "[myobs] uitest shot settings: %s", ok ? "saved" : "FAILED");
					if (auto *dlg = qobject_cast<QDialog *>(s))
						dlg->reject();
				});
			});
			t += 2500;
		} else if (name == "template") {
			/* template:<Id>[:<collection name>] creates a collection from the gallery, then switches back */
			QString id = arg.section(':', 0, 0), coll = arg.section(':', 1);
			if (coll.isEmpty())
				coll = "uitest-" + id;
			at(0, [main]() { ShowTemplateGallery(main); });
			at(600, [shot, id, coll]() {
				QWidget *d = FindTop("myobsTemplates");
				auto *list = d ? d->findChild<QListWidget *>() : nullptr;
				for (int i = 0; list && i < list->count(); i++)
					if (list->item(i)->data(Qt::UserRole).toString() == id)
						list->setCurrentRow(i);
				if (auto *e = d ? d->findChild<QLineEdit *>("myobsTemplateName") : nullptr)
					e->setText(coll);
				shot(d, "template_gallery_" + id);
				if (auto *b = d ? d->findChild<QPushButton *>("myobsTemplateCreate") : nullptr)
					b->click();
			});
			at(3500, [main, shot, id]() {
				char **names = obs_frontend_get_scene_names();
				QStringList list;
				for (char **n = names; n && *n; n++)
					list << *n;
				bfree(names);
				OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
				blog(LOG_INFO, "[myobs] uitest template %s: scenes [%s], current '%s'", id.toUtf8().constData(),
				     list.join(", ").toUtf8().constData(), cur ? obs_source_get_name(cur) : "");
				shot(main, "template_" + id);
				obs_frontend_take_screenshot(); /* program output, saved next to recordings */
			});
			t += 3000;
		} else if (name == "chapters") {
			/* records ~6 s in Hybrid MP4 while switching through the scenes, then deletes the file */
			auto orig = make_shared<QString>();
			at(0, [main, orig]() {
				config_t *cfg = obs_frontend_get_profile_config();
				const char *sec = strcmp(config_get_string(cfg, "Output", "Mode"), "Advanced") == 0
							  ? "AdvOut"
							  : "SimpleOutput";
				*orig = config_get_string(cfg, sec, "RecFormat2");
				if (*orig != "hybrid_mp4") {
					config_set_string(cfg, sec, "RecFormat2", "hybrid_mp4");
					MyobsBridge::ResetOutputs(main);
				}
				obs_frontend_recording_start();
			});
			for (int i = 1; i <= 3; i++)
				at(1500 * i, [i]() {
					obs_frontend_source_list scenes = {};
					obs_frontend_get_scenes(&scenes);
					if (scenes.sources.num)
						obs_frontend_set_current_scene(scenes.sources.array[i % scenes.sources.num]);
					obs_frontend_source_list_free(&scenes);
				});
			at(6000, []() { obs_frontend_recording_stop(); });
			at(8000, [main, orig]() {
				char *file = obs_frontend_get_last_recording();
				blog(LOG_INFO, "[myobs] uitest chapters: recorded %s", file ? file : "(nothing)");
				if (file && qEnvironmentVariable("MYOBS_UITEST_KEEP").isEmpty())
					QFile::remove(QString::fromUtf8(file));
				bfree(file);
				config_t *cfg = obs_frontend_get_profile_config();
				const char *sec = strcmp(config_get_string(cfg, "Output", "Mode"), "Advanced") == 0
							  ? "AdvOut"
							  : "SimpleOutput";
				if (*orig != "hybrid_mp4") {
					config_set_string(cfg, sec, "RecFormat2", orig->toUtf8().constData());
					MyobsBridge::ResetOutputs(main);
				}
			});
			t += 7500;
		} else if (name == "tone") {
			/* plays MYOBS_UITEST_TONE (a wav file) on output channel 7 for 8 s, logs the master meter */
			at(0, []() {
				OBSDataAutoRelease s = obs_data_create();
				obs_data_set_string(s, "local_file", qEnvironmentVariable("MYOBS_UITEST_TONE").toUtf8().constData());
				obs_data_set_bool(s, "looping", true);
				OBSSourceAutoRelease src = obs_source_create_private("ffmpeg_source", "myobs-uitest-tone", s);
				obs_set_output_source(7, src);
			});
			for (int sec = 2; sec <= 8; sec += 2)
				at(sec * 1000, [main]() {
					blog(LOG_INFO, "[myobs] uitest master: %s",
					     MasterMeterSummary(main).toUtf8().constData());
				});
			at(8100, [main, shot]() {
				shot(main->findChild<QWidget *>("myobsMasterMeter"), "master_meter");
				shot(main, "master_main");
				obs_set_output_source(7, nullptr);
			});
			t += 8000;
		} else if (name == "restore") {
			at(0, [main]() { ShowRestoreDialog(main); });
			at(1000, [shot]() {
				QWidget *d = FindTop("myobsRestore");
				shot(d, "restore");
				if (d)
					static_cast<QDialog *>(d)->reject();
			});
		} else if (name == "notify") {
			at(0, [main]() { Notify(main, "myobs test notification"); });
			at(500, [main, shot]() { shot(main, "notify"); });
		} else if (name == "shot") {
			at(0, [main, shot, arg]() { shot(main, arg); });
		} else if (name == "perf") {
			/* perf:<seconds> logs per source / filter CPU and GPU render time (libobs source
			 * profiler, includes the sources below a filter) and the process CPU use */
			int secs = arg.isEmpty() ? 8 : arg.toInt();
			auto cpu = make_shared<os_cpu_usage_info_t *>(nullptr);
			at(0, [cpu]() {
				source_profiler_enable(true);
				source_profiler_gpu_enable(true);
				*cpu = os_cpu_usage_info_start();
			});
			at(secs * 1000, [cpu]() { LogPerf(*cpu); });
			t += secs * 1000;
		} else if (name == "docks") {
			/* docks:on shows every myobs dock (plugins' too), docks:off hides them */
			at(0, [main, arg]() {
				int n = 0;
				for (QDockWidget *d : main->findChildren<QDockWidget *>())
					if (d->objectName().startsWith("myobs")) {
						d->setVisible(arg != "off");
						n++;
					}
				blog(LOG_INFO, "[myobs] uitest docks %s: %d", arg.toUtf8().constData(), n);
			});
		} else if (name == "gamemode") {
			at(0, [arg]() { GameModeTest(arg); });
		} else if (name == "program") {
			at(0, [out, arg]() { SaveProgram(out + "/" + (arg.isEmpty() ? QString("program") : arg) + ".png"); });
		}
		t += 1500;
	}
}
