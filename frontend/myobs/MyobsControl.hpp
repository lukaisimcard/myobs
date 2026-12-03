/* myobs control lane: Downstream Keyer, Scene Notes and Auto Scene Switcher docks.
 * Kept apart from Myobs.hpp; Myobs.cpp only calls MyobsControlInit. */
#pragma once

#include "Myobs.hpp"

#include <functional>

namespace myobs {

/* per scene collection data (MyobsCollectionData.cpp): load(nullptr) on collection unload */
void AddCollectionData(OBSBasic *main, const char *key, std::function<void(obs_data_t *)> load,
		       std::function<void(obs_data_t *)> save);

QDockWidget *CreateDownstreamKeyerDock(OBSBasic *main);
QDockWidget *CreateSceneNotesDock(OBSBasic *main);
QDockWidget *CreateAutoSwitcherDock(OBSBasic *main);
QDockWidget *CreateQuickAccessDock(OBSBasic *main);
QDockWidget *CreateSceneTreeDock(OBSBasic *main);
void InitRememberToTalk(OBSBasic *main);
void InitBetterScreenshot(OBSBasic *main);
QDockWidget *CreateLowerThirdsDock(OBSBasic *main);
QDockWidget *CreateChatDock(OBSBasic *main);
QDockWidget *CreateClipsDock(OBSBasic *main);
QDockWidget *CreateMultiRecordDock(OBSBasic *main);
void InitCompactStats(OBSBasic *main);

/* test hooks */
void DskTest(const QString &arg);
void NotesTest(const QString &arg);
void QuickTest(const QString &arg);
void TreeTest(const QString &arg);
void ShotTest(OBSBasic *main, const QString &arg);
void LowerThirdsTest(const QString &arg);
void ChatTest(const QString &arg);
void ClipsTest(const QString &arg);
void MultiRecordTest(const QString &arg);
void StatsTest(const QString &arg);

} // namespace myobs
