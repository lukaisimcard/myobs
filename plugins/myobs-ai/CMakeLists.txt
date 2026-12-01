cmake_minimum_required(VERSION 3.28...3.30)

# myobs-ai: AI Background (segmentation / matting), AI Low-light Enhance, AI Face Framing, AI Upscale (video),
# AI Detect (objects / faces, tracking, masks, zones) and AI Noise Removal (audio) filters.
# Inference runs on ONNX Runtime with the DirectML execution provider (any DirectX 12 GPU: NVIDIA, AMD, Intel,
# Qualcomm), with a CPU fallback. ONNX Runtime, DirectML and the models are downloaded at configure time from
# pinned URLs and checked against SHA256 hashes (nothing binary is committed). See LICENSES/README.txt.

option(MYOBS_AI_GPL3_MODELS "Bundle the GPL-3.0 Robust Video Matting model with myobs-ai" ON)

if(NOT OS_WINDOWS OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(WARNING "myobs-ai: only 64-bit Windows is supported (ONNX Runtime DirectML), plugin disabled")
  add_custom_target(myobs-ai)
  target_disable(myobs-ai)
  return()
endif()

set(MYOBS_AI_DEPS "${CMAKE_BINARY_DIR}/_deps/myobs-ai")

# name|url|sha256
set(
  _ai_packages
  "onnxruntime-directml-1.24.4|https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime.DirectML/1.24.4|57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681"
  "directml-1.15.4|https://www.nuget.org/api/v2/package/Microsoft.AI.DirectML/1.15.4|4e7cb7ddce8cf837a7a75dc029209b520ca0101470fcdf275c1f49736a3615b9"
)

# The models as published by obs-backgroundremoval 1.5.0 (ONNX conversions), pinned to the release commit.
set(_ai_model_base
    "https://raw.githubusercontent.com/locaal-ai/obs-backgroundremoval/b425e4c74ffb741cb02e660eaaaff3d03581a7bf/data/models"
)
set(
  _ai_models
  "mediapipe.onnx|7f785cf032261a07af7b845f891cab30da3f0757c7b362310e089e3aa8e8860a"
  "selfie_segmentation.onnx|1511ab5564cb0ae179cba9bcad6ad931003ccc71656f11fd270967023678c6a5"
  "selfie_multiclass_256x256.onnx|c240a93fd9cc7bc0874cef6ad46e186318764abb869dcdd56f2a422d8051a8ba"
  "pphumanseg_fp32.onnx|6913acd125be55fd08e76072ed464146925223392954c437f3aa700e4da84b17"
  "semantic_guided_llie_180x324.onnx|0038a073bcf60831041cd2dce649f5267e71d7f6e650725ceccdd2c22bd16e44"
)
if(MYOBS_AI_GPL3_MODELS)
  list(APPEND _ai_models "rvm_mobilenetv3_fp32.onnx|88d4531297118f595bf2fd60f6f566aec2e559393802d1f436c380f0cbbd2828")
endif()

function(_myobs_ai_fetch url sha256 dest)
  if(EXISTS "${dest}")
    file(SHA256 "${dest}" _have)
    if(_have STREQUAL sha256)
      return()
    endif()
    file(REMOVE "${dest}")
  endif()
  message(STATUS "myobs-ai: downloading ${url}")
  file(
    DOWNLOAD "${url}" "${dest}.part"
    EXPECTED_HASH SHA256=${sha256}
    TLS_VERIFY ON
    STATUS _st
  )
  list(GET _st 0 _code)
  if(NOT _code EQUAL 0)
    file(REMOVE "${dest}.part")
    message(FATAL_ERROR "myobs-ai: download failed (${_st}): ${url}")
  endif()
  file(RENAME "${dest}.part" "${dest}")
endfunction()

foreach(_pkg IN LISTS _ai_packages)
  string(REPLACE "|" ";" _pkg "${_pkg}")
  list(GET _pkg 0 _name)
  list(GET _pkg 1 _url)
  list(GET _pkg 2 _sha)
  set(_file "${MYOBS_AI_DEPS}/${_name}.nupkg")
  _myobs_ai_fetch("${_url}" "${_sha}" "${_file}")
  if(NOT EXISTS "${MYOBS_AI_DEPS}/${_name}/.extracted-${_sha}")
    file(REMOVE_RECURSE "${MYOBS_AI_DEPS}/${_name}")
    file(ARCHIVE_EXTRACT INPUT "${_file}" DESTINATION "${MYOBS_AI_DEPS}/${_name}")
    file(TOUCH "${MYOBS_AI_DEPS}/${_name}/.extracted-${_sha}")
  endif()
endforeach()

set(MYOBS_ORT_DIR "${MYOBS_AI_DEPS}/onnxruntime-directml-1.24.4")
set(MYOBS_DML_DIR "${MYOBS_AI_DEPS}/directml-1.15.4")
set(
  MYOBS_AI_RUNTIME_FILES
  "${MYOBS_ORT_DIR}/runtimes/win-x64/native/onnxruntime.dll"
  "${MYOBS_ORT_DIR}/runtimes/win-x64/native/onnxruntime_providers_shared.dll"
  "${MYOBS_DML_DIR}/bin/x64-win/DirectML.dll"
)

set(MYOBS_AI_MODEL_FILES)
# Models from other pinned sources: name|url|sha256
set(
  _ai_models_ext
  # Ultra-Light-Fast-Generic-Face-Detector-1MB, RFB-320 (MIT), ONNX model zoo
  "ultraface-rfb-320.onnx|https://github.com/onnx/models/raw/4c46cd00fbdb7cd30b6c1c17ab54f2e1f4f7b177/validated/vision/body_analysis/ultraface/models/version-RFB-320.onnx|34cd7e60aeff28744c657de7a3dc64e872d506741de66987f3426f2b79f88017"
  # Real-ESRGAN realesr-general-x4v3 (BSD-3-Clause), ONNX export of the official v0.2.5.0 weights
  "realesr-general-x4v3.onnx|https://huggingface.co/SteveShines-0123/realesr-general-x4v3-onnx/resolve/dc03059ed8bdff19810de722e46573a9e2fe6008/realesr-general-x4v3.onnx|7bc44e7f543da864a669e1840e30d82f8ae39ed213507b458415ec472e479aeb"
  # DeepFilterNet 3 (MIT or Apache-2.0), torchDF single-graph streaming export
  "deepfilternet3_streaming.onnx|https://huggingface.co/kimtos-labs/denoiser-dfn3/resolve/888f33c41851d7168ae31c3637c323b9e2f3c2a4/denoiser_model.onnx|fe5eb64fa2e4154c83f8e4935e82871c850c154387ee892e0ab65fe179e7d8c9"
  # EdgeYOLO tiny (Apache-2.0, LSH9832/edgeyolo) COCO 80 classes at three input sizes, and YuNet 2023mar (MIT,
  # OpenCV Zoo), as published by royshil/obs-detect (archived), pinned to its last commit
  "edgeyolo_tiny_lrelu_coco_256x416.onnx|https://raw.githubusercontent.com/royshil/obs-detect/a4f4928e26b915ceaf0fc2d545d284ca1ea4bbfa/data/models/edgeyolo_tiny_lrelu_coco_256x416.onnx|02e81cfd493692d31903dd55997005bd83d54e2538fff8a20a61c9b173983f5b"
  "edgeyolo_tiny_lrelu_coco_480x800.onnx|https://raw.githubusercontent.com/royshil/obs-detect/a4f4928e26b915ceaf0fc2d545d284ca1ea4bbfa/data/models/edgeyolo_tiny_lrelu_coco_480x800.onnx|aaa550095e6b2f57899bd683fa5a71cbc6f9db87b54527d6e9271ded1e83b371"
  "edgeyolo_tiny_lrelu_coco_736x1280.onnx|https://raw.githubusercontent.com/royshil/obs-detect/a4f4928e26b915ceaf0fc2d545d284ca1ea4bbfa/data/models/edgeyolo_tiny_lrelu_coco_736x1280.onnx|52f19e710544d49998452fb43b1af56a5d9ab98ea45ff83dd46c516691a6716a"
  "face_detection_yunet_2023mar.onnx|https://raw.githubusercontent.com/royshil/obs-detect/a4f4928e26b915ceaf0fc2d545d284ca1ea4bbfa/data/models/face_detection_yunet_2023mar.onnx|8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4"
)

foreach(_m IN LISTS _ai_models)
  string(REPLACE "|" ";" _m "${_m}")
  list(GET _m 0 _name)
  list(GET _m 1 _sha)
  _myobs_ai_fetch("${_ai_model_base}/${_name}" "${_sha}" "${MYOBS_AI_DEPS}/models/${_name}")
  list(APPEND MYOBS_AI_MODEL_FILES "${MYOBS_AI_DEPS}/models/${_name}")
endforeach()
foreach(_m IN LISTS _ai_models_ext)
  string(REPLACE "|" ";" _m "${_m}")
  list(GET _m 0 _name)
  list(GET _m 1 _url)
  list(GET _m 2 _sha)
  _myobs_ai_fetch("${_url}" "${_sha}" "${MYOBS_AI_DEPS}/models/${_name}")
  list(APPEND MYOBS_AI_MODEL_FILES "${MYOBS_AI_DEPS}/models/${_name}")
endforeach()

add_library(myobs-ai MODULE)
add_library(OBS::myobs-ai ALIAS myobs-ai)

target_sources(
  myobs-ai
  PRIVATE
    myobs-ai.c
    ai-ort.c
    ai-ort.h
    ai-imgproc.c
    ai-imgproc.h
    ai-capture.c
    ai-capture.h
    background-filter.c
    lowlight-filter.c
    face-filter.c
    upscale-filter.c
    denoise-filter.c
    detect-filter.c
    detect-filter.h
    detect-model.c
    detect-render.c
    detect-sort.c
    detect-sort.h
    detect-rules.c
    ai-font.c
    ai-font.h
)

# ONNX Runtime is loaded at runtime from the plugin folder (LoadLibraryEx with the full path), never linked: Windows
# ships an old onnxruntime.dll / DirectML.dll in System32 that would otherwise win the DLL search.
target_include_directories(myobs-ai PRIVATE "${MYOBS_ORT_DIR}/build/native/include")
target_compile_definitions(myobs-ai PRIVATE MYOBS_AI_HAVE_RVM=$<BOOL:${MYOBS_AI_GPL3_MODELS}>)
target_link_libraries(myobs-ai PRIVATE OBS::libobs OBS::frontend-api OBS::w32-pthreads dxgi dxguid)

configure_file(cmake/windows/obs-module.rc.in myobs-ai.rc)
target_sources(myobs-ai PRIVATE myobs-ai.rc)

set_target_properties_obs(myobs-ai PROPERTIES FOLDER plugins PREFIX "")
myobs_relax_warnings(myobs-ai)

# Runtime DLLs next to the plugin DLL (build folder, rundir and install), models into data/models.
set(_ai_dest "${OBS_PLUGIN_DESTINATION}/myobs-ai")
add_custom_command(
  TARGET myobs-ai
  POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${MYOBS_AI_RUNTIME_FILES} "$<TARGET_FILE_DIR:myobs-ai>"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${OBS_OUTPUT_DIR}/$<CONFIG>/${_ai_dest}"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${MYOBS_AI_RUNTIME_FILES} "${OBS_OUTPUT_DIR}/$<CONFIG>/${_ai_dest}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${OBS_OUTPUT_DIR}/$<CONFIG>/${_ai_dest}/data/models"
  COMMAND
    "${CMAKE_COMMAND}" -E copy_if_different ${MYOBS_AI_MODEL_FILES} "${OBS_OUTPUT_DIR}/$<CONFIG>/${_ai_dest}/data/models"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:myobs-ai>/models"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${MYOBS_AI_MODEL_FILES} "$<TARGET_FILE_DIR:myobs-ai>/models"
  COMMENT "Copy ONNX Runtime, DirectML and models for myobs-ai"
  VERBATIM
)
install(FILES ${MYOBS_AI_RUNTIME_FILES} DESTINATION "${_ai_dest}" COMPONENT Runtime)
install(FILES ${MYOBS_AI_MODEL_FILES} DESTINATION "${_ai_dest}/data/models" COMPONENT Runtime)
install(
  FILES "${MYOBS_ORT_DIR}/LICENSE" "${MYOBS_ORT_DIR}/ThirdPartyNotices.txt"
  DESTINATION "${_ai_dest}/licenses/onnxruntime"
  COMPONENT Runtime
)
install(FILES "${MYOBS_DML_DIR}/LICENSE.txt" DESTINATION "${_ai_dest}/licenses/directml" COMPONENT Runtime)
install(DIRECTORY LICENSES/ DESTINATION "${_ai_dest}/licenses" COMPONENT Runtime)
