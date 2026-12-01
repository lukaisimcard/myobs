# Background blur / removal in myobs

## What works today (NVIDIA RTX)

myobs builds OBS's own `nv-filters` plugin (`ENABLE_NVVFX=ON` in `build_x64/CMakeCache.txt`), so on a
PC with an RTX GPU these filters are available on any video source:

| Filter (Filters dialog name) | id | What it does |
|---|---|---|
| NVIDIA Background Removal | `nv_greenscreen_filter` | AI person segmentation; background becomes transparent. Modes: Quality / Performance (+ chair removal on newer SDKs), threshold, "mask refresh every N frames" to save GPU |
| NVIDIA Background Blur Filter | `nv_background_blur_filter` | Same mask, background blurred instead of removed, blur intensity slider |
| NVIDIA Blur Filter | `nv_blur_filter` | Whole frame blur (not person aware) |

Requirements (checked at runtime by `plugins/nv-filters/nv-filters.c`):

1. Direct3D 11 renderer (default on Windows).
2. The **NVIDIA Video Effects SDK redistributable** must be installed. It is a separate download from
   NVIDIA (search "NVIDIA Broadcast / Video Effects SDK redistributable", pick the build for your GPU
   generation). It installs to `%ProgramFiles%\NVIDIA Corporation\NVIDIA Video Effects`, or to the folder
   in the `NV_VIDEO_EFFECTS_PATH` environment variable.
3. If the SDK is missing the filters are simply not registered (they do not appear in the Filters list).
   Nothing in myobs breaks.

### Recommended webcam chain in myobs

On the webcam source, in this order:

1. `NVIDIA Background Removal` (or `NVIDIA Background Blur Filter`)
2. `Webcam Enhance (myobs)`: denoise, low light, skin smoothing, sharpen. For a very grainy webcam put
   `Webcam Denoise (myobs)` first instead (same engine with spatial + chroma denoise, detail restore and
   auto noise level) and set the Enhance denoise slider to 0
3. `Virtual Key Light (myobs)` and/or `Looks (myobs)`
4. `Shape Mask + Border (myobs)` last, so the border is drawn around the final image

To *replace* the background, use Background Removal and put an image/video source below the webcam in
the scene.

## Non-RTX GPUs (later)

There is no cross-vendor segmentation yet. Plan:

- Add a `myobs-segment` filter running a small person segmentation model (MediaPipe Selfie
  Segmentation / MODNet / RVM, 256x256 input) with **ONNX Runtime + DirectML** so it runs on AMD, Intel
  and NVIDIA GPUs.
- Blocker: `onnxruntime` is not part of OBS's prebuilt dependencies (`.deps`), so it has to be added to
  the build (prebuilt `onnxruntime-directml` NuGet package, ~20 MB DLL) and the model files shipped in
  `data/`.
- Mask post-processing can reuse shader work from this plugin: temporal smoothing of the mask (like the
  Webcam Enhance denoise pass), edge feathering, and light wrap.
- The UI would expose one "Background" filter with Blur / Replace / Remove, picking NVIDIA when the
  RTX SDK is present and ONNX otherwise.
