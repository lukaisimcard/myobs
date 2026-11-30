# myobs

myobs is a personal fork of [OBS Studio](https://github.com/obsproject/obs-studio).
It starts as plain OBS and new features get added on top. Everything specific to
myobs lives in the `myobs/` folder or is listed below, so upstream OBS updates can
be merged in with few conflicts.

Licence: GPL v2 or later, same as OBS (see `COPYING`).

## Build it (first time)

Everything is downloaded into this folder. Nothing is installed on C:.

1. Install **Python 3.12+** (https://www.python.org/downloads/, tick "Add python.exe to PATH")
   and **Git** (https://git-scm.com/download/win).
2. Open `cmd` in this folder and run:
   ```
   myobs\scripts\setup.bat
   ```
   Downloads CMake and the Visual Studio 2026 Build Tools (MSVC 14.44, Windows SDK
   10.0.26100) into `tools\`. About 3 GB. Type `y` to accept Microsoft's licence.
3. Build:
   ```
   myobs\scripts\build.bat
   ```
   The first build also downloads OBS's prebuilt dependencies (FFmpeg, Qt, CEF) into
   `.deps\`. It takes a while (20 to 60 minutes the first time, much less afterwards).
4. Run:
   ```
   myobs\scripts\run.bat
   ```
   myobs runs in portable mode: its settings, scenes and logs are kept in
   `build_x64\rundir\RelWithDebInfo\config`, separate from any installed OBS.

## Folders

| Folder | What it is | In git? |
|---|---|---|
| `myobs/` | myobs scripts and docs | yes |
| everything else tracked | OBS source | yes |
| `tools/` | Downloaded CMake and VS Build Tools | no |
| `.deps/` | OBS prebuilt dependencies | no |
| `build_x64/`, `build_x86/` | Build output | no |
| `.cache/` | Download cache and logs | no |

## Updating from upstream OBS

```
git fetch upstream --tags
git merge upstream/master
```

## Changes to OBS files

| File | Change | Why |
|---|---|---|
| `cmake/windows/architecture.cmake` | Pass toolset and VS instance to the 32-bit helper sub-build | Lets it use the portable VS Build Tools in `tools\vs` |
| `.gitignore` | Allow `myobs/` and `MYOBS.md` | Track myobs files |
| `frontend/widgets/OBSBasic.cpp` | Title bar shows `myobs <release>` (latest git tag, e.g. `myobs 33.0.1`), then portable mode, profile and scenes | Own name |
| `frontend/widgets/OBSBasic_SysTray.cpp` | Tray tooltip and notifications say `myobs` | Own name |
| `frontend/cmake/windows/obs.rc.in` | Exe FileDescription and ProductName are `myobs` | Own name in Task Manager and file properties |
| `frontend/data/themes/Yami_myobs.ovt` (new) | myobs theme: Yami variant with neutral greys, teal accent, rounder corners, underlined dock titles, red live buttons | Own look, still OBS-like. Pick another in Settings > Appearance |
| `frontend/cmake/templates/ui-config.h.in` | `DEFAULT_THEME` is `com.myobs.Yami.Myobs` | myobs theme by default |

## History

The earlier "Hub" prototype (own app, Qt shell) is kept on the `hub-prototype` branch.
