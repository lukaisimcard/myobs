/* myobs 3D Studio: Modifiers section of the object properties (modifier stack UI, see scene/modifiers.h). */
#pragma once

#include <QWidget>
#include "myobs3d.h"

namespace ed {

class Editor;

/* Self-refreshing "Modifiers" group for one mesh node: Add Modifier menu and, per modifier, collapsible
 * params, viewport / render toggles, move up / down, duplicate, apply and delete. Every edit is an undo step. */
QWidget *CreateModifiersSection(Editor *ed, m3d_id id);

} // namespace ed
