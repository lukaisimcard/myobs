/* myobs control lane: adds the Downstream Keyer, Scene Notes and Auto Scene Switcher docks.
 *
 * Dev test: MYOBS_CONTROL_TEST=step,step,... runs steps 1.5 s apart after startup and saves
 * screenshots to MYOBS_UITEST_OUT. Steps: dsk:add:<scene>, dsk:show:<i>, dsk:hide:<i>,
 * notes:set:<html>, notes:log, quick:search:<text>, quick:fav:<source>, tree:folder:<name>:<scene>...,
 * tree:collapse:<name>, tree:click:<scene>, bshot:program|source:<name>|region:XxYxWxH,
 * lt:new|set:<name>|<title>|show|hide|person:<name>|<title>|showperson:<i>,
 * chat:feed|overlay:on|overlay:off|source, clips:start|stop|clip|rename:<name>|delete|log, stats:log,
 * combo:<file>:<dock>+<dock> (docks side by side with the Program output, one PNG), dock:<objectName>, scene:<name>, record:start|stop, save,
 * wait:<ms>, shot:<name>, log, screenshot (program output, saved as program.png), rmrec. */
#include "MyobsControl.hpp"

#include <obs-frontend-api.h>

#include <QApplication>
#include <QFile>
#include <QPainter>
#include <QTimer>

using namespace std;
using namespace myobs;

namespace myobs {
QImage CaptureImage(obs_source_t *source); /* MyobsScreenshot.cpp */
}

/* one picture: the given docks (shown docked, real grabs) next to the Program output */
static void Combo(OBSBasic *main, const QString &out, const QString &name, const QStringList &docks)
{
	QImage program = CaptureImage(nullptr);
	QList<QImage> parts;
	for (const QString &d : docks)
		if (auto *w = main->findChild<QDockWidget *>(d))
			parts << w->grab().toImage();
	int h = 720, x = 0;
	QImage prog = program.isNull() ? QImage() : program.scaledToHeight(h, Qt::SmoothTransformation);
	int w = prog.width();
	for (const QImage &p : parts)
		w += p.width() + 8;
	QImage img(w, h, QImage::Format_RGB32);
	img.fill(QColor(20, 20, 24));
	QPainter painter(&img);
	for (const QImage &p : parts) {
		painter.drawImage(x, 0, p.height() > h ? p.scaledToHeight(h, Qt::SmoothTransformation) : p);
		x += p.width() + 8;
	}
	painter.drawImage(x, 0, prog);
	painter.end();
	bool ok = img.save(out + "/" + name + ".png");
	blog(LOG_INFO, "[myobs] controltest combo %s: %s", name.toUtf8().constData(), ok ? "saved" : "FAILED");
}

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
		} else if (name == "multirec") {
			at(0, [arg]() { MultiRecordTest(arg); });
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
		} else if (name == "combo") {
			/* combo:<file>:<dock>+<dock>... ; the docks are made visible first */
			QString file = arg.section(':', 0, 0);
			QStringList docks = arg.section(':', 1).split('+', Qt::SkipEmptyParts);
			at(0, [main, docks]() {
				for (const QString &d : docks)
					if (auto *w = main->findChild<QDockWidget *>(d)) {
						w->setFloating(true);
						w->resize(380, 720);
						w->show();
					}
			});
			at(900, [main, out, file, docks]() { Combo(main, out, file, docks); });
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
	main->AddDockWidget(CreateMultiRecordDock(main), Qt::RightDockWidgetArea);
	InitCompactStats(main);
	ControlTest(main);
}
