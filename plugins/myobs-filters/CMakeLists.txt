cmake_minimum_required(VERSION 3.28...3.30)

add_library(myobs-filters MODULE)
add_library(OBS::myobs-filters ALIAS myobs-filters)

target_sources(
  myobs-filters
  PRIVATE myobs-filters.c
          myobs-common.h
          upscale-filter.c
          enhance-filter.c
          denoise-core.h
          denoise-video-filter.c
          looks-filter.c
          shape-filter.c
          keylight-filter.c
          keylight-audio.c
          keylight-audio.h
          motionblur-filter.c
          greenscreen-filter.c
          particles-source.c
          autolevel-dsp.h
          autolevel-filter.c
          blur-filter.c
)

target_link_libraries(myobs-filters PRIVATE OBS::libobs $<$<PLATFORM_ID:Windows>:OBS::w32-pthreads>)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in myobs-filters.rc)
  target_sources(myobs-filters PRIVATE myobs-filters.rc)
endif()

set_target_properties_obs(myobs-filters PROPERTIES FOLDER plugins PREFIX "")
myobs_relax_warnings(myobs-filters)
