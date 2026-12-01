cmake_minimum_required(VERSION 3.28...3.30)

# myobs-captions: offline live captions with whisper.cpp (MIT), built here as a static library.
# whisper.cpp and the default model are downloaded at configure time from pinned URLs and checked against SHA256
# hashes (nothing binary is committed). CPU inference by default. CUDA is possible (MYOBS_CAPTIONS_CUDA) but off:
# it makes the build much slower and needs the CUDA runtime next to the plugin.

option(MYOBS_CAPTIONS_CUDA "Build whisper.cpp for myobs-captions with CUDA" OFF)

if(NOT OS_WINDOWS OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(WARNING "myobs-captions: only 64-bit Windows is tested, plugin disabled")
  add_custom_target(myobs-captions)
  target_disable(myobs-captions)
  return()
endif()

set(MYOBS_CAPTIONS_DEPS "${CMAKE_BINARY_DIR}/_deps/myobs-captions")
set(_whisper_version 1.9.6)
set(_whisper_url "https://github.com/ggml-org/whisper.cpp/archive/refs/tags/v${_whisper_version}.tar.gz")
set(_whisper_sha 7ab15dc88022d2425ad94dcffd8abbf1b6d7018089b4e48d6b40780738e0b445)
# multilingual base model (8-bit), so language select and translate-to-English work; ~80 MB
set(_model_name ggml-base-q8_0.bin)
set(
  _model_url
  "https://huggingface.co/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1/${_model_name}"
)
set(_model_sha c577b9a86e7e048a0b7eada054f4dd79a56bbfa911fbdacf900ac5b567cbb7d9)

function(_myobs_captions_fetch url sha256 dest)
  if(EXISTS "${dest}")
    file(SHA256 "${dest}" _have)
    if(_have STREQUAL sha256)
      return()
    endif()
    file(REMOVE "${dest}")
  endif()
  message(STATUS "myobs-captions: downloading ${url}")
  file(
    DOWNLOAD "${url}" "${dest}.part"
    EXPECTED_HASH SHA256=${sha256}
    TLS_VERIFY ON
    STATUS _st
  )
  list(GET _st 0 _code)
  if(NOT _code EQUAL 0)
    file(REMOVE "${dest}.part")
    message(FATAL_ERROR "myobs-captions: download failed (${_st}): ${url}")
  endif()
  file(RENAME "${dest}.part" "${dest}")
endfunction()

_myobs_captions_fetch("${_whisper_url}" "${_whisper_sha}" "${MYOBS_CAPTIONS_DEPS}/whisper-${_whisper_version}.tar.gz")
_myobs_captions_fetch("${_model_url}" "${_model_sha}" "${MYOBS_CAPTIONS_DEPS}/models/${_model_name}")

set(_whisper_src "${MYOBS_CAPTIONS_DEPS}/whisper.cpp-${_whisper_version}")
if(NOT EXISTS "${_whisper_src}/.extracted-${_whisper_sha}")
  file(REMOVE_RECURSE "${_whisper_src}")
  file(
    ARCHIVE_EXTRACT
    INPUT "${MYOBS_CAPTIONS_DEPS}/whisper-${_whisper_version}.tar.gz"
    DESTINATION "${MYOBS_CAPTIONS_DEPS}"
  )
  file(TOUCH "${_whisper_src}/.extracted-${_whisper_sha}")
endif()

# whisper.cpp + ggml as static libraries, nothing else
block(SCOPE_FOR VARIABLES)
  # whisper.cpp declares cmake_minimum_required(3.5), so its option(BUILD_SHARED_LIBS) ignored the OFF below and took a
  # BUILD_SHARED_LIBS=ON cache entry on fresh configures: whisper.dll / ggml*.dll were then neither linked in nor
  # installed, myobs-captions.dll failed to load and myobs refused to start (1.2.0)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  # the preset passes "x64,version=<sdk>", which ggml's arch detection does not recognise (it would fall back
  # to the slow generic CPU code)
  set(CMAKE_GENERATOR_PLATFORM x64)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_COMPILE_WARNING_AS_ERROR OFF)
  set(WHISPER_BUILD_TESTS OFF)
  set(WHISPER_BUILD_EXAMPLES OFF)
  set(WHISPER_BUILD_SERVER OFF)
  set(WHISPER_ALL_WARNINGS OFF)
  set(WHISPER_CURL OFF)
  set(WHISPER_SDL2 OFF)
  set(GGML_NATIVE OFF)
  set(GGML_AVX ON)
  set(GGML_AVX2 ON)
  set(GGML_FMA ON)
  set(GGML_F16C ON)
  set(GGML_OPENMP OFF)
  set(GGML_BACKEND_DL OFF)
  set(GGML_CPU_ALL_VARIANTS OFF)
  set(GGML_CCACHE OFF)
  set(GGML_CUDA ${MYOBS_CAPTIONS_CUDA})
  set(GGML_VULKAN OFF)
  add_subdirectory("${_whisper_src}" "${CMAKE_CURRENT_BINARY_DIR}/whisper" EXCLUDE_FROM_ALL SYSTEM)
endblock()
foreach(_t IN ITEMS whisper ggml ggml-base ggml-cpu)
  if(TARGET ${_t})
    set_target_properties(${_t} PROPERTIES FOLDER "plugins/myobs-captions/whisper" COMPILE_WARNING_AS_ERROR OFF)
  endif()
endforeach()

add_library(myobs-captions MODULE)
add_library(OBS::myobs-captions ALIAS myobs-captions)

target_sources(
  myobs-captions
  PRIVATE
    myobs-captions.c
    captions.h
    captions-engine.c
    captions-filter.c
    captions-source.c
    captions-text.c
)

target_link_libraries(myobs-captions PRIVATE OBS::libobs OBS::frontend-api OBS::w32-pthreads whisper)

configure_file(cmake/windows/obs-module.rc.in myobs-captions.rc)
target_sources(myobs-captions PRIVATE myobs-captions.rc)

set_target_properties_obs(myobs-captions PROPERTIES FOLDER plugins PREFIX "")
myobs_relax_warnings(myobs-captions)

# default model into the module data folder (models/), rundir and install
set(_cap_dest "${OBS_PLUGIN_DESTINATION}/myobs-captions/data/models")
add_custom_command(
  TARGET myobs-captions
  POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${OBS_OUTPUT_DIR}/$<CONFIG>/${_cap_dest}"
  COMMAND
    "${CMAKE_COMMAND}" -E copy_if_different "${MYOBS_CAPTIONS_DEPS}/models/${_model_name}"
    "${OBS_OUTPUT_DIR}/$<CONFIG>/${_cap_dest}"
  COMMENT "Copy the whisper model for myobs-captions"
  VERBATIM
)
install(FILES "${MYOBS_CAPTIONS_DEPS}/models/${_model_name}" DESTINATION "${_cap_dest}" COMPONENT Runtime)
install(FILES "${_whisper_src}/LICENSE" DESTINATION "${OBS_PLUGIN_DESTINATION}/myobs-captions/licenses/whisper.cpp"
        COMPONENT Runtime
)
