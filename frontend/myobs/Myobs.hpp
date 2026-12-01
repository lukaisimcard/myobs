/* myobs: shared header for the myobs frontend features (frontend/myobs).
 * Everything myobs adds to the main window lives in this folder. OBS files only call
 * MyobsInit / MyobsFirstRun / MyobsLoadLocale, and OBSBasic befriends MyobsBridge. */
#pragma once

#include <OBSApp.hpp>
#include <models/SceneCollection.hpp>
#include <widgets/OBSBasic.hpp>

#include <QDockWidget>
#include <QString>

#include <filesystem>

/* Access to the few OBSBasic internals myobs needs. */
class MyobsBridge {
public:
	static Ui::OBSBasic *ui(OBSBasic *m) { return m->ui.get(); }
	static void RefreshSceneCollections(OBSBasic *m) { m->RefreshSceneCollections(true); }
	static void RefreshProfiles(OBSBasic *m) { m->RefreshProfiles(true); }
	static void ResetDocks(OBSBasic *m) { m->on_resetDocks_triggered(true); }
	static void AutoConfigure(OBSBasic *m) { m->on_autoConfigure_triggered(); }
	static void OpenSettings(OBSBasic *m) { m->on_action_Settings_triggered(); }
	static QDockWidget *ControlsDock(OBSBasic *m) { return m->controlsDock; }
	static QDockWidget *StatsDock(OBSBasic *m) { return m->statsDock; }
	static bool HasSceneCollection(OBSBasic *m, const std::string &name)
	{
		return m->GetSceneCollectionByName(name).has_value();
	}
	static bool HasProfile(OBSBasic *m, const std::string &name) { return m->GetProfileByName(name).has_value(); }
	static bool NewSceneCollection(OBSBasic *m, const QString &name) { return m->CreateNewSceneCollection(name); }
	static void ResetOutputs(OBSBasic *m) { m->ResetOutputs(); }
	/* main preview display on/off without changing the user's preview setting */
	static void ShowPreview(OBSBasic *m, bool on) { m->EnablePreviewDisplay(on); }
	static bool PreviewWanted(OBSBasic *m) { return m->previewEnabled || m->IsPreviewProgramMode(); }
};

namespace myobs {

inline QString T(const char *key)
{
	return QTStr(key);
}

std::filesystem::path ConfigDir(); /* .../config/obs-studio */
void Notify(OBSBasic *main, const QString &text, bool warning = false);
void OpenSettingsPage(OBSBasic *main, const char *pageKey);

/* encoders (MyobsEncoders.cpp) */
QString HardwareEncoder();                 /* simple-mode name: nvenc / amd / qsv, or empty */
QString HardwareEncoderLabel(const QString &simpleName);
bool UsingSoftwareEncoder(OBSBasic *main);
QString UseHardwareEncoder(OBSBasic *main, bool forRecording); /* returns description, empty on failure */
int StreamBitrate(OBSBasic *main);
QString SetStreamBitrate(OBSBasic *main, int kbps);
QString FasterPreset(OBSBasic *main); /* empty if no faster preset */
void ApplyOutputChanges(OBSBasic *main);

/* features */
void InitBackup(OBSBasic *main);
void ShowRestoreDialog(OBSBasic *main);
void ShowQuickStart(OBSBasic *main);
QDockWidget *CreateHealthDock(OBSBasic *main);
void InitAudioReconnect(OBSBasic *main);
void ShowCommandPalette(OBSBasic *main);
void InitLayouts(OBSBasic *main);
void ApplyLayout(OBSBasic *main, const QString &preset);
void InitMasterMeter(OBSBasic *main);
QString MasterMeterSummary(OBSBasic *main);
void InitSettingsSearch(OBSBasic *main);
void InitTemplates(OBSBasic *main);
void ShowTemplateGallery(OBSBasic *main);
void InitChapters(OBSBasic *main);

/* game mode (MyobsGameMode.cpp) */
void InitGameMode(OBSBasic *main);
bool GameModeEngaged(); /* a game is focused: skip UI-only work (meters, stats) */
bool GameModeArmed();   /* Game Mode or its automatic mode is on */
QString GameModeStatus();
void ToggleGameMode(OBSBasic *main);
void InitPluginChoice(OBSBasic *main); /* MyobsPlugins.cpp */
void GameModeTest(const QString &arg);

} // namespace myobs
