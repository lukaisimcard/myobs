cmake_minimum_required(VERSION 3.28...3.30)

find_package(Qt6 REQUIRED Widgets)

add_library(myobs-vertical MODULE)
add_library(OBS::myobs-vertical ALIAS myobs-vertical)

target_sources(myobs-vertical PRIVATE myobs-vertical.cpp)

target_link_libraries(
  myobs-vertical
  PRIVATE OBS::frontend-api OBS::libobs Qt::Widgets $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in myobs-vertical.rc)
  target_sources(myobs-vertical PRIVATE myobs-vertical.rc)
endif()

set_target_properties_obs(myobs-vertical PROPERTIES FOLDER plugins PREFIX "" AUTOMOC ON)
myobs_relax_warnings(myobs-vertical)
