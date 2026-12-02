cmake_minimum_required(VERSION 3.28...3.30)

add_library(myobs-vfx MODULE)
add_library(OBS::myobs-vfx ALIAS myobs-vfx)

target_sources(
  myobs-vfx
  PRIVATE
    myobs-vfx.c
    vfx-common.c
    vfx-common.h
    vfx-audio.c
    vfx-audio.h
    transform3d-filter.c
    retro-filters.c
    retro-fx-filter.c
    bloom-filter.c
    shake-filter.c
    shader-filter.c
    transitions3d.c
    move-transition.c
    transitions-fx.c
    animate-filter.c
    move-filters.c
    zoom-filters.c
    sgs-filter.c
    scene-transition.c
    timewarp-filter.c
    advmask-filter.c
    audio-visualizer.c
    vfx3d-common.c
    vfx3d-common.h
    shapes3d-filter.c
    depth3d-filter.c
    holo3d-filter.c
    tunnel3d-filter.c
    fold3d-filter.c
    stereo3d-filter.c
)

target_link_libraries(myobs-vfx PRIVATE OBS::libobs $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in myobs-vfx.rc)
  target_sources(myobs-vfx PRIVATE myobs-vfx.rc)
endif()

set_target_properties_obs(myobs-vfx PROPERTIES FOLDER plugins PREFIX "")
myobs_relax_warnings(myobs-vfx)

