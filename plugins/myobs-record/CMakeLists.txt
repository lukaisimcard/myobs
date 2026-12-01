cmake_minimum_required(VERSION 3.28...3.30)

add_library(myobs-record MODULE)
add_library(OBS::myobs-record ALIAS myobs-record)

target_sources(myobs-record PRIVATE chat-source.c lower-third.c myobs-record.c source-record.c)

target_link_libraries(
  myobs-record
  PRIVATE OBS::frontend-api OBS::libobs $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in myobs-record.rc)
  target_sources(myobs-record PRIVATE myobs-record.rc)
endif()

set_target_properties_obs(myobs-record PROPERTIES FOLDER plugins PREFIX "")
myobs_relax_warnings(myobs-record)
