/* myobs 3D Studio: shared material library UI (Materials dock, material picker, drag & drop assign,
 * Ctrl+L link materials). The data lives in the scene (scene-materials.c); every edit is one undo step. */
#pragma once

#include <QVBoxLayout>
#include <obs.h>
#include "myobs3d.h"

class QMainWindow;
class QDockWidget;
class QWidget;

namespace ed {

class Editor;

/* mime type of a dragged library material (payload: decimal material id) */
extern const char *const kMaterialMime;

/* Materials dock (list with swatches + user counts, New / Duplicate / Rename / Delete / Assign), placed
 * under `below`. Also installs Ctrl+L and material drops on the viewport and the outliner. */
QDockWidget *CreateMaterialsDock(QMainWindow *win, Editor *ed, QDockWidget *below, QWidget *viewport, QWidget *outliner);
/* object properties, Material tab: library picker + "Make single-user" */
void BuildMaterialPicker(QWidget *owner, Editor *ed, QVBoxLayout *l, m3d_id node);
/* assign a library material (0 = own copy) to a mesh, one undo step. false if not a mesh. */
bool AssignMaterial(Editor *ed, m3d_id node, m3d_id mat);
/* Ctrl+L: every selected mesh gets the active object's material */
void LinkMaterialToSelected(Editor *ed);
/* after an imported model has loaded: its materials become library entries (one undo step) */
void ImportModelMaterials(Editor *ed, m3d_id node);
/* MYOBS_3D_MATERIALS_TEST=<dir>: scripted shared-material test (call at FINISHED_LOADING) */
void MaterialsTestHook();

} // namespace ed
