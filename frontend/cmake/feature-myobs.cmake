target_sources(
  obs-studio
  PRIVATE
    myobs/Myobs.cpp
    myobs/Myobs.hpp
    myobs/Myobs3DPreviewNav.cpp
    myobs/MyobsAudioReconnect.cpp
    myobs/MyobsAutoSwitcher.cpp
    myobs/MyobsBackup.cpp
    myobs/MyobsCategories.cpp
    myobs/MyobsCategories.hpp
    myobs/MyobsChapters.cpp
    myobs/MyobsChat.cpp
    myobs/MyobsClips.cpp
    myobs/MyobsCollectionData.cpp
    myobs/MyobsCommandPalette.cpp
    myobs/MyobsCompactStats.cpp
    myobs/MyobsConfigDir.cpp
    myobs/MyobsControl.cpp
    myobs/MyobsControl.hpp
    myobs/MyobsDownstreamKeyer.cpp
    myobs/MyobsEncoders.cpp
    myobs/MyobsGameMode.cpp
    myobs/MyobsHealthDock.cpp
    myobs/MyobsLayouts.cpp
    myobs/MyobsLowerThirds.cpp
    myobs/MyobsMasterMeter.cpp
    myobs/MyobsMultiRecord.cpp
    myobs/MyobsQuickAccess.cpp
    myobs/MyobsQuickStart.cpp
    myobs/MyobsSceneNotes.cpp
    myobs/MyobsSceneTree.cpp
    myobs/MyobsScreenshot.cpp
    myobs/MyobsSettingsSearch.cpp
    myobs/MyobsTalk.cpp
    myobs/MyobsTemplates.cpp
    myobs/MyobsTheme.cpp
    myobs/MyobsThemeEditor.cpp
    myobs/MyobsThemeEditor.hpp
    myobs/MyobsUpdater.cpp
    myobs/MyobsUpdater.hpp
    myobs/MyobsPlugins.cpp
    myobs/MyobsVersion.hpp
)

# myobs: see myobs_relax_warnings in plugins/CMakeLists.txt
if(NOT OS_WINDOWS)
  file(GLOB _myobs_frontend_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/myobs/*.cpp")
  set_source_files_properties(${_myobs_frontend_sources} PROPERTIES COMPILE_OPTIONS -Wno-error)
endif()
