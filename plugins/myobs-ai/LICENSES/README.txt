Third-party components of myobs-ai
==================================

Nothing below is committed to the repository. CMake downloads each file at configure time from a pinned URL
and checks its SHA256 (see ../CMakeLists.txt). The build then copies the files next to myobs-ai.dll and into
data/models.

ONNX Runtime 1.24.4, DirectML build (Microsoft.ML.OnnxRuntime.DirectML on nuget.org)
  onnxruntime.dll, onnxruntime_providers_shared.dll
  Copyright (c) Microsoft Corporation. License: MIT (onnxruntime-LICENSE-MIT.txt). The package's
  ThirdPartyNotices.txt is installed with it into licenses/onnxruntime.

DirectML 1.15.4 (Microsoft.AI.DirectML on nuget.org)
  DirectML.dll
  Microsoft Software License Terms (DirectML-LICENSE.txt). Section 1a allows redistribution inside
  applications that run on Windows.

Models. These are the ONNX conversions shipped by obs-backgroundremoval 1.5.0 (locaal-ai/obs-backgroundremoval,
commit b425e4c74ffb741cb02e660eaaaff3d03581a7bf, data/models). The licenses come from the .license files next
to each model in that repository:

  mediapipe.onnx                     MediaPipe Selfie Segmentation (landscape)  Google LLC, Katsuya Hyodo
                                     (conversion)                               Apache-2.0
  selfie_segmentation.onnx           MediaPipe Selfie Segmentation (square)     Google LLC, Katsuya Hyodo
                                                                                Apache-2.0
  selfie_multiclass_256x256.onnx     MediaPipe Selfie Multiclass                Google LLC, Katsuya Hyodo
                                                                                Apache-2.0
  pphumanseg_fp32.onnx               PP-HumanSeg (PaddleSeg)                    PaddlePaddle Authors  Apache-2.0
  semantic_guided_llie_180x324.onnx  Semantic-Guided Zero-Shot Low-light        ShenZheng2000, Katsuya Hyodo
                                     Enhancement                                MIT
  rvm_mobilenetv3_fp32.onnx          Robust Video Matting (MobileNetV3)         Peter Lin  GPL-3.0-only
  The conversion and packaging of all six files is also credited to Roy Shilkrot and Kaito Udagawa.
  License texts: Apache-2.0.txt, MIT.txt, GPL-3.0-only.txt

Note on RVM: the Robust Video Matting weights are GPL-3.0-only. myobs is GPL-2.0-or-later, so a build that
bundles RVM is distributed under GPL-3.0 as a whole. To leave it out, configure with
-DMYOBS_AI_GPL3_MODELS=OFF; the model then disappears from the filter's model list.

myobs-ai's own code (C and shaders) was written for myobs and is GPL-2.0-or-later like OBS. No code from
obs-backgroundremoval is used. Only its published model files are downloaded.
