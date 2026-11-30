/* myobs: Theme Editor (MyobsThemeEditor.cpp). Edits any installed theme's variables with live
 * preview, saves user themes (com.myobs.user.<name>) into the config "themes" folder OBS scans,
 * and exports/imports shareable *.myobstheme packages. */
#pragma once

#include <QString>

class OBSBasic;
class QWidget;

namespace myobs {

/* Tools > Theme Editor..., the Settings > Appearance button and the MYOBS_THEMEEDITOR_TEST hook */
void InitThemeEditor(OBSBasic *main);
void ShowThemeEditor(OBSBasic *main, QWidget *parent = nullptr);
/* installs a *.myobstheme file into the user themes folder and selects it, returns the theme id
 * (empty on failure, *error says why). quiet: no dialogs (tests, drag and drop already confirmed). */
QString ImportThemePackage(OBSBasic *main, const QString &path, QString *error, bool quiet);

} // namespace myobs
