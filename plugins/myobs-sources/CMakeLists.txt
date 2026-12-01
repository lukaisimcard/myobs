cmake_minimum_required(VERSION 3.28...3.30)

add_library(myobs-sources MODULE)
add_library(OBS::myobs-sources ALIAS myobs-sources)

target_sources(
  myobs-sources
  PRIVATE myobs-sources.c
          sources-common.h
          clone-source.c
          freeze-filter.c
          replay-source.c
          gradient-source.c
          timer-source.c
)

target_link_libraries(
  myobs-sources
  PRIVATE OBS::libobs OBS::frontend-api $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in myobs-sources.rc)
  target_sources(myobs-sources PRIVATE myobs-sources.rc)
endif()

set_target_properties_obs(myobs-sources PROPERTIES FOLDER plugins PREFIX "")
myobs_relax_warnings(myobs-sources)
