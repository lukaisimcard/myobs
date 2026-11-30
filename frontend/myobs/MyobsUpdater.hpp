/* myobs: auto updater from GitHub releases (MyobsUpdater.cpp). */
#pragma once

#include <QString>

class OBSBasic;

namespace myobs {

void InitUpdater(OBSBasic *main);         /* Help > Check for Updates..., Tools > myobs Updates, 20 s check */
void CheckForUpdatesNow(OBSBasic *main);  /* manual check, reports "up to date" and errors */
int CompareVersions(const QString &a, const QString &b); /* semver: <0, 0, >0; leading 'v' ignored */

} // namespace myobs
