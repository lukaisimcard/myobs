cmake_minimum_required(VERSION 3.28...3.30)

# myobs-3d: Blender-like 3D scenes (engine, model import, 3D Studio editor).
# Lanes: engine = src/scene src/asset src/render src/source include, import = src/import (+ src/asset/loaders.c,
# deps/), editor = src/editor. Import and editor files are picked up by the globs below (re-run cmake after
# adding a file).

find_package(Qt6 REQUIRED Widgets)

add_library(myobs-3d MODULE)
add_library(OBS::myobs-3d ALIAS myobs-3d)

target_sources(
  myobs-3d
  PRIVATE
    include/myobs3d.h
    src/myobs-3d.c
    src/scene/scene.h
    src/scene/scene.c
    src/scene/scene-io.c
    src/scene/scene-materials.c
    src/scene/fx.c
    src/scene/anim.c
    src/scene/modifiers.h
    src/scene/modifiers.c
    src/scene/view.c
    src/scene/nav.c
    src/asset/asset.h
    src/asset/asset.c
    src/asset/primitives.c
    src/asset/loaders.c
    src/render/renderer.h
    src/render/renderer.c
    src/render/overlays.c
    src/render/fx-render.c
    src/render/pick.c
    src/source/scene-source.c
)

file(GLOB _m3d_import CONFIGURE_DEPENDS src/import/*.c src/import/*.h)
file(GLOB _m3d_editor CONFIGURE_DEPENDS src/editor/*.cpp src/editor/*.hpp src/editor/*.h)
target_sources(myobs-3d PRIVATE ${_m3d_import} ${_m3d_editor})

target_include_directories(myobs-3d PRIVATE include src deps)

target_link_libraries(
  myobs-3d
  PRIVATE OBS::libobs OBS::frontend-api Qt::Widgets $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in myobs-3d.rc)
  target_sources(myobs-3d PRIVATE myobs-3d.rc)
endif()

set_target_properties_obs(myobs-3d PROPERTIES FOLDER plugins PREFIX "" AUTOMOC ON)
myobs_relax_warnings(myobs-3d)
