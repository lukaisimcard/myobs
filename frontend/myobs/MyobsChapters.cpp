/* myobs: automatic chapter markers. While recording, every scene change adds a chapter named
 * after the new scene. Chapters are supported by the Hybrid MP4/MOV recording formats; with other
 * formats the first attempt fails quietly and the feature waits for the next recording.
 * Toggle: Tools > Chapter Marker on Scene Change (config myobs/AutoChapters, default on). */
#include "Myobs.hpp"

#include <obs-frontend-api.h>

#include <QAction>
#include <QMenu>

using namespace std;

namespace myobs {

namespace {

struct ChapterState {
	OBSBasic *main = nullptr;
	bool supported = true; /* false after the output refused a chapter */
	string last;           /* scene of the last chapter, to skip re-selecting the same scene */
	int added = 0;
};

ChapterState state;

bool Enabled()
{
	config_t *cfg = App()->GetUserConfig();
	return !config_has_user_value(cfg, "myobs", "AutoChapters") || config_get_bool(cfg, "myobs", "AutoChapters");
}

string CurrentSceneName()
{
	OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
	return scene ? obs_source_get_name(scene) : "";
}

void OnEvent(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_RECORDING_STARTED:
		/* the muxer names the part before the first marker "Start"; the first scene is known anyway */
		state.supported = true;
		state.last = CurrentSceneName();
		state.added = 0;
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
		if (state.added)
			blog(LOG_INFO, "[myobs] chapters: %d chapter marker(s) added to the recording", state.added);
		break;
	case OBS_FRONTEND_EVENT_SCENE_CHANGED: {
		if (!Enabled() || !state.supported || !obs_frontend_recording_active() ||
		    obs_frontend_recording_paused())
			return;
		string name = CurrentSceneName();
		if (name.empty() || name == state.last)
			return;
		if (obs_frontend_recording_add_chapter(name.c_str())) {
			state.last = name;
			state.added++;
			blog(LOG_INFO, "[myobs] chapters: marker '%s'", name.c_str());
		} else {
			state.supported = false;
			blog(LOG_INFO, "[myobs] chapters: recording format has no chapters (use Hybrid MP4/MOV)");
		}
		break;
	}
	default:
		break;
	}
}

} // namespace

void InitChapters(OBSBasic *main)
{
	state.main = main;
	obs_frontend_add_event_callback(OnEvent, nullptr);

	Ui::OBSBasic *ui = MyobsBridge::ui(main);
	QAction *a = new QAction(T("Myobs.Chapters.Toggle"), main);
	a->setObjectName("myobsAutoChapters");
	a->setCheckable(true);
	a->setChecked(Enabled());
	a->setToolTip(T("Myobs.Chapters.Tooltip"));
	ui->menuTools->insertAction(ui->autoConfigure, a);
	QObject::connect(a, &QAction::toggled, main, [](bool on) {
		config_set_bool(App()->GetUserConfig(), "myobs", "AutoChapters", on);
	});
}

} // namespace myobs
