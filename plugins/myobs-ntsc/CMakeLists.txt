cmake_minimum_required(VERSION 3.28...3.30)

# myobs-ntsc: NTSC / VHS filter running the ntsc-rs core (Rust, built by Cargo as a static library).

find_program(
  MYOBS_CARGO
  cargo
  HINTS "$ENV{CARGO_HOME}/bin" "$ENV{USERPROFILE}/.cargo/bin" "C:/Users/dubby/.cargo/bin"
)

if(NOT MYOBS_CARGO OR NOT OS_WINDOWS)
  message(WARNING "myobs-ntsc: cargo (Rust) not found or unsupported platform, plugin disabled")
  add_custom_target(myobs-ntsc)
  target_disable(myobs-ntsc)
  return()
endif()

set(NTSC_FFI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ntsc-ffi")
set(NTSC_CARGO_TARGET_DIR "${CMAKE_CURRENT_BINARY_DIR}/cargo")
set(NTSC_FFI_LIB "${NTSC_CARGO_TARGET_DIR}/release/myobs_ntsc_ffi.lib")

# The MSVC linker and library folders for rustc (the portable VS Build Tools are not registered, so rustc cannot
# find them on its own).
cmake_path(GET CMAKE_LINKER PARENT_PATH _ntsc_link_dir)
cmake_path(ABSOLUTE_PATH _ntsc_link_dir NORMALIZE)
set(_ntsc_msvc_lib "${_ntsc_link_dir}/../../../lib/x64")
cmake_path(NORMAL_PATH _ntsc_msvc_lib)
set(_ntsc_sdk_root "$ENV{CMAKE_WINDOWS_KITS_10_DIR}")
if(NOT _ntsc_sdk_root AND CMAKE_WINDOWS_KITS_10_DIR)
  set(_ntsc_sdk_root "${CMAKE_WINDOWS_KITS_10_DIR}")
endif()
set(_ntsc_sdk_ver "${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}")
set(NTSC_LIB_DIRS "${_ntsc_msvc_lib}")
if(_ntsc_sdk_root AND _ntsc_sdk_ver)
  file(TO_CMAKE_PATH "${_ntsc_sdk_root}" _ntsc_sdk_root)
  list(APPEND NTSC_LIB_DIRS "${_ntsc_sdk_root}/Lib/${_ntsc_sdk_ver}/um/x64" "${_ntsc_sdk_root}/Lib/${_ntsc_sdk_ver}/ucrt/x64")
endif()
list(JOIN NTSC_LIB_DIRS "|" NTSC_LIB_DIRS_PIPE)

configure_file(cmake/cargo-build.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/cargo-build.cmake" @ONLY)

add_library(myobs-ntsc MODULE)
add_library(OBS::myobs-ntsc ALIAS myobs-ntsc)

target_sources(myobs-ntsc PRIVATE myobs-ntsc.c ntsc-filter.c ntsc-ffi.h ntsc-ffi/Cargo.toml ntsc-ffi/src/lib.rs)
set_source_files_properties(ntsc-ffi/Cargo.toml ntsc-ffi/src/lib.rs PROPERTIES HEADER_FILE_ONLY TRUE)

# Run cargo before every build of the plugin (also with build_target.bat, which skips project references). Cargo is
# incremental, a no-op run takes well under a second, and the linker relinks when the .lib changes.
add_custom_command(
  TARGET myobs-ntsc
  PRE_BUILD
  COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/cargo-build.cmake"
  WORKING_DIRECTORY "${NTSC_FFI_DIR}"
  COMMENT "Building ntsc-rs core (cargo)"
  VERBATIM
)

target_link_libraries(
  myobs-ntsc
  PRIVATE
    OBS::libobs
    OBS::w32-pthreads
    "${NTSC_FFI_LIB}"
    kernel32
    ntdll
    userenv
    ws2_32
    dbghelp
    synchronization
    bcrypt
)

configure_file(cmake/windows/obs-module.rc.in myobs-ntsc.rc)
target_sources(myobs-ntsc PRIVATE myobs-ntsc.rc)

set_target_properties_obs(myobs-ntsc PROPERTIES FOLDER plugins PREFIX "")
myobs_relax_warnings(myobs-ntsc)
