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

/* test hooks */
void DskTest(const QString &arg);
void NotesTest(const QString &arg);

} // namespace myobs
