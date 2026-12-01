cmake_minimum_required(VERSION 3.28...3.30)

find_package(Qt6 REQUIRED Widgets)

add_library(myobs-tools MODULE)
add_library(OBS::myobs-tools ALIAS myobs-tools)

target_sources(
  myobs-tools
  PRIVATE
    myobs-tools.c
    myobs-tools.h
    multistream.cpp
    multistream.hpp
    capture-doctor.c
    capture-doctor-ui.cpp
)

target_link_libraries(
  myobs-tools
  PRIVATE OBS::frontend-api OBS::libobs Qt::Widgets $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in myobs-tools.rc)
  target_sources(myobs-tools PRIVATE myobs-tools.rc)
endif()

set_target_properties_obs(myobs-tools PROPERTIES FOLDER plugins PREFIX "" AUTOMOC ON)
myobs_relax_warnings(myobs-tools)
