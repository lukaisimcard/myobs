/* myobs control lane: adds the Downstream Keyer, Scene Notes and Auto Scene Switcher docks.
 *
 * Dev test: MYOBS_CONTROL_TEST=step,step,... runs steps 1.5 s apart after startup and saves
 * screenshots to MYOBS_UITEST_OUT. Steps: dsk:add:<scene>, dsk:show:<i>, dsk:hide:<i>,
 * notes:set:<html>, notes:log, quick:search:<text>, quick:fav:<source>, tree:folder:<name>:<scene>...,
 * tree:collapse:<name>, tree:click:<scene>, bshot:program|source:<name>|region:XxYxWxH,
 * lt:new|set:<name>|<title>|show|hide|person:<name>|<title>|showperson:<i>,
 * chat:feed|overlay:on|overlay:off|source, clips:start|stop|clip|rename:<name>|delete|log, stats:log, dock:<objectName>, scene:<name>, record:start|stop, save,
 * wait:<ms>, shot:<name>, log, screenshot (program output, saved as program.png), rmrec. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QApplication>
#include <QFile>
#include <QTimer>

using namespace std;
using namespace myobs;

static void ControlTest(OBSBasic *main)
{
	QString steps = qEnvironmentVariable("MYOBS_CONTROL_TEST");
	if (steps.isEmpty())
		return;
	QString out = qEnvironmentVariable("MYOBS_UITEST_OUT", ".");
	auto shot = [out](QWidget *w, const QString &name) {
		if (!w)
			return;
		bool ok = w->grab().save(out + "/" + name + ".png");
		blog(LOG_INFO, "[myobs] controltest shot %s: %s", name.toUtf8().constData(), ok ? "saved" : "FAILED");
	};
	int t = 5000;
	for (const QString &step : steps.split(',')) {
		QString name = step.section(':', 0, 0), arg = step.section(':', 1);
		auto at = [&](int delay, function<void()> fn) { QTimer::singleShot(t + delay, main, fn); };
		if (name == "dsk") {
			at(0, [arg]() { DskTest(arg); });
		} else if (name == "quick") {
			at(0, [arg]() { QuickTest(arg); });
		} else if (name == "bshot") {
			at(0, [main, arg]() { ShotTest(main, arg); });
		} else if (name == "lt") {
			at(0, [arg]() { LowerThirdsTest(arg); });
		} else if (name == "chat") {
			at(0, [arg]() { ChatTest(arg); });
		} else if (name == "clips") {
			at(0, [arg]() { ClipsTest(arg); });
		} else if (name == "stats") {
			at(0, [arg]() { StatsTest(arg); });
		} else if (name == "tree") {
			at(0, [arg]() { TreeTest(arg); });
		} else if (name == "notes") {
			at(0, [arg]() { NotesTest(arg); });
		} else if (name == "dock") {
			at(0, [main, arg]() {
				if (auto *d = main->findChild<QDockWidget *>(arg)) {
					d->setFloating(true);
					d->resize(340, 440);
					d->show();
				}
			});
			at(700, [main, shot, arg]() { shot(main->findChild<QDockWidget *>(arg), "dock_" + arg); });
		} else if (name == "scene") {
			at(0, [arg]() {
				OBSSourceAutoRelease s = obs_get_source_by_name(arg.toUtf8().constData());
				if (s)
					obs_frontend_set_current_scene(s);
			});
		} else if (name == "record") {
			at(0, [arg]() {
				if (arg == "start")
					obs_frontend_recording_start();
				else
					obs_frontend_recording_stop();
			});
		} else if (name == "save") {
			at(0, []() { obs_frontend_save(); });
		} else if (name == "wait") {
			t += arg.toInt();
			continue;
		} else if (name == "shot") {
			at(0, [main, shot, arg]() { shot(main, arg); });
		} else if (name == "screenshot") {
			at(0, []() { obs_frontend_take_screenshot(); });
			at(1200, []() {
				char *f = obs_frontend_get_last_screenshot();
				blog(LOG_INFO, "[myobs] controltest screenshot: %s", f ? f : "(none)");
				if (f && !qEnvironmentVariableIsSet("MYOBS_CONTROL_KEEP")) {
					QString out = qEnvironmentVariable("MYOBS_UITEST_OUT", ".") + "/program.png";
					QFile::remove(out);
					QFile::copy(QString::fromUtf8(f), out);
					QFile::remove(QString::fromUtf8(f));
				}
				bfree(f);
			});
		} else if (name == "rmrec") {
			/* deletes the main recording the test made */
			at(0, []() {
				char *f = obs_frontend_get_last_recording();
				blog(LOG_INFO, "[myobs] controltest: removing test recording %s", f ? f : "(none)");
				if (f)
					QFile::remove(QString::fromUtf8(f));
				bfree(f);
			});
		} else if (name == "log") {
			at(0, []() {
				OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
				blog(LOG_INFO, "[myobs] controltest: scene '%s', recording %d", cur ? obs_source_get_name(cur) : "",
				     obs_frontend_recording_active());
			});
		}
		t += 1500;
	}
}

void MyobsControlInit(OBSBasic *main)
{
	main->AddDockWidget(CreateDownstreamKeyerDock(main), Qt::RightDockWidgetArea);
	main->AddDockWidget(CreateSceneNotesDock(main), Qt::RightDockWidgetArea);
	main->AddDockWidget(CreateAutoSwitcherDock(main), Qt::RightDockWidgetArea);
	main->AddDockWidget(CreateQuickAccessDock(main), Qt::RightDockWidgetArea);
	main->AddDockWidget(CreateSceneTreeDock(main), Qt::LeftDockWidgetArea);
	InitRememberToTalk(main);
	InitBetterScreenshot(main);
	main->AddDockWidget(CreateLowerThirdsDock(main), Qt::RightDockWidgetArea);
	main->AddDockWidget(CreateChatDock(main), Qt::RightDockWidgetArea);
	main->AddDockWidget(CreateClipsDock(main), Qt::RightDockWidgetArea);
	InitCompactStats(main);
	ControlTest(main);
}
