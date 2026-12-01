; myobs Windows installer (NSIS 3, Unicode)
; makensis /DVERSION=1.0.0 /DSRCDIR=<staged install dir> /DOUTFILE=<setup.exe> /DROOT=<repo root> myobs.nsi
; SRCDIR layout: bin\64bit\obs64.exe, data\, obs-plugins\64bit\ (cmake --install output)

Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma
RequestExecutionLevel admin

!ifndef VERSION
  !define VERSION "0.0.0"
!endif
!ifndef SRCDIR
  !error "SRCDIR must be defined"
!endif
!ifndef OUTFILE
  !define OUTFILE "myobs-${VERSION}-windows-x64-setup.exe"
!endif
!ifndef ROOT
  !define ROOT "..\..\.."
!endif

!define APPNAME "myobs"
!define PUBLISHER "myobs"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\myobs"
!define EXE "bin\64bit\obs64.exe"

!include "MUI2.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "Sections.nsh"

Name "${APPNAME} ${VERSION}"
OutFile "${OUTFILE}"
InstallDir "$PROGRAMFILES64\myobs"
InstallDirRegKey HKLM "Software\myobs" "InstallDir"
BrandingText "${APPNAME} ${VERSION}"

!define MUI_ICON "${ROOT}\frontend\cmake\windows\obs-studio.ico"
!define MUI_UNICON "${ROOT}\frontend\cmake\windows\obs-studio.ico"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Launch myobs"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${ROOT}\COPYING"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

VIProductVersion "0.0.0.0"
VIAddVersionKey "ProductName" "${APPNAME}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "${APPNAME} installer"
VIAddVersionKey "LegalCopyright" "GPL-2.0-or-later"

; Components page presets. NSIS shows "Custom" by itself when the ticks differ from both.
InstType "All effects (recommended)"
InstType "None (plain OBS)"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "myobs requires 64-bit Windows."
    Abort
  ${EndIf}
  SetRegView 64
FunctionEnd

Function un.onInit
  SetRegView 64
FunctionEnd

Section "myobs (required)" SecMain
  SectionIn RO
  SetOutPath "$INSTDIR"
  ; drop files of an older version first so removed plugins do not linger
  RMDir /r "$INSTDIR\bin"
  RMDir /r "$INSTDIR\obs-plugins"
  RMDir /r "$INSTDIR\data"
  RMDir /r "$INSTDIR\core"
  File /r "${SRCDIR}\*.*"

  WriteUninstaller "$INSTDIR\uninstall.exe"
  WriteRegStr HKLM "Software\myobs" "InstallDir" "$INSTDIR"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayName" "${APPNAME}"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINST_KEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\${EXE}"
  WriteRegStr HKLM "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKLM "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegStr HKLM "${UNINST_KEY}" "URLInfoAbout" "https://github.com/lukaisimcard/myobs"
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKLM "${UNINST_KEY}" "EstimatedSize" "$0"

  SetShellVarContext all
  ; working directory must be bin\64bit (OBS finds data relative to it)
  SetOutPath "$INSTDIR\bin\64bit"
  CreateDirectory "$SMPROGRAMS\myobs"
  CreateShortcut "$SMPROGRAMS\myobs\myobs.lnk" "$INSTDIR\${EXE}" "" "$INSTDIR\${EXE}" 0
  CreateShortcut "$SMPROGRAMS\myobs\Uninstall myobs.lnk" "$INSTDIR\uninstall.exe"
SectionEnd

Section "Desktop shortcut" SecDesktop
  SectionIn 1 2
  SetShellVarContext all
  SetOutPath "$INSTDIR\bin\64bit"
  CreateShortcut "$DESKTOP\myobs.lnk" "$INSTDIR\${EXE}" "" "$INSTDIR\${EXE}" 0
SectionEnd

; myobs effects: every plugin is always installed (so it can be turned on later in
; Tools > myobs Effects & Plugins). Unticked ones are written to myobs-setup-plugins.ini and
; myobs does not load them. Silent installs (the updater) keep the user's current choice.
SectionGroup /e "myobs effects" SecFx
  Section "Video effects" SecFxVfx
    SectionIn 1
  SectionEnd
  Section "Webcam filters" SecFxFilters
    SectionIn 1
  SectionEnd
  Section "AI effects" SecFxAi
    SectionIn 1
  SectionEnd
  Section "Retro NTSC / VHS" SecFxNtsc
    SectionIn 1
  SectionEnd
  Section "Extra sources" SecFxSources
    SectionIn 1
  SectionEnd
  Section "Recording and overlays" SecFxRecord
    SectionIn 1
  SectionEnd
  Section "Live captions" SecFxCaptions
    SectionIn 1
  SectionEnd
  Section "3D scenes" SecFx3d
    SectionIn 1
  SectionEnd
  Section "Vertical canvas" SecFxVertical
    SectionIn 1
  SectionEnd
  Section "Tools" SecFxTools
    SectionIn 1
  SectionEnd
SectionGroupEnd

!macro MYOBS_FX_OFF SEC MOD
  ${IfNot} ${SectionIsSelected} ${SEC}
    StrCpy $R0 "$R0${MOD},"
  ${EndIf}
!macroend

Section "-myobs effects choice"
  ${IfNot} ${Silent}
    StrCpy $R0 ""
    !insertmacro MYOBS_FX_OFF ${SecFxVfx} "myobs-vfx"
    !insertmacro MYOBS_FX_OFF ${SecFxFilters} "myobs-filters"
    !insertmacro MYOBS_FX_OFF ${SecFxAi} "myobs-ai"
    !insertmacro MYOBS_FX_OFF ${SecFxNtsc} "myobs-ntsc"
    !insertmacro MYOBS_FX_OFF ${SecFxSources} "myobs-sources"
    !insertmacro MYOBS_FX_OFF ${SecFxRecord} "myobs-record"
    !insertmacro MYOBS_FX_OFF ${SecFxCaptions} "myobs-captions"
    !insertmacro MYOBS_FX_OFF ${SecFx3d} "myobs-3d"
    !insertmacro MYOBS_FX_OFF ${SecFxVertical} "myobs-vertical"
    !insertmacro MYOBS_FX_OFF ${SecFxTools} "myobs-tools"
    ${GetTime} "" "L" $0 $1 $2 $3 $4 $5 $6
    Delete "$INSTDIR\myobs-setup-plugins.ini"
    WriteINIStr "$INSTDIR\myobs-setup-plugins.ini" "Plugins" "Disabled" "$R0"
    WriteINIStr "$INSTDIR\myobs-setup-plugins.ini" "Plugins" "Stamp" "$2$1$0$4$5$6"
  ${EndIf}
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} "myobs program files, Start menu entry and uninstaller."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} "Put a myobs shortcut on the desktop."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFx} "myobs effects to load. Unticked ones are not loaded (no CPU/GPU cost). Change later in Tools > myobs Effects & Plugins."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxVfx} "Move, Mouse Zoom, Scale to Sound, Stroke/Glow/Shadow, 3D transitions."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxFilters} "Upscale, Webcam Enhance, Looks, Shape Mask, Virtual Key Light."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxAi} "AI Background, Low-light, Face Framing, AI Upscale, Noise Removal."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxNtsc} "ntsc-rs analog video look."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxSources} "Source Clone, Freeze, Instant Replay, Gradient, Timer / Clock."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxRecord} "Source Record, Lower Third, Chat."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxCaptions} "Speech to text captions filter and source."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFx3d} "3D Scene source and editor."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxVertical} "Second 9:16 canvas for vertical streams."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecFxTools} "Multistream, Capture Doctor."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  SetShellVarContext all
  Delete "$DESKTOP\myobs.lnk"
  RMDir /r "$SMPROGRAMS\myobs"
  ; program files only. User settings and scenes in %APPDATA% are kept.
  RMDir /r "$INSTDIR\bin"
  RMDir /r "$INSTDIR\data"
  RMDir /r "$INSTDIR\obs-plugins"
  RMDir /r "$INSTDIR\core"
  Delete "$INSTDIR\uninstall.exe"
  Delete "$INSTDIR\myobs-setup-plugins.ini"
  RMDir "$INSTDIR"
  DeleteRegKey HKLM "${UNINST_KEY}"
  DeleteRegKey HKLM "Software\myobs"
SectionEnd
