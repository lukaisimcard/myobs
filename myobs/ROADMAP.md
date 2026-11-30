# myobs roadmap

What makes myobs more than OBS Studio. Status: **done**, **next** (planned soon), **later**.
Everything new goes into `plugins/myobs-filters`, `plugins/myobs-vfx`, `plugins/myobs-tools` and `frontend/myobs` so upstream
OBS merges stay easy.

## 1. Fixes for what users complain about in OBS

| Complaint | myobs fix | Status |
|---|---|---|
| Overwhelming for beginners, hard first setup | "Quick Start" wizard: pick *Stream / Record / Virtual cam*, auto-detect GPU encoder (NVENC/AMF/QSV), mic and webcam, build a starter scene (webcam + screen + mic with noise suppression) | **done** |
| Black screen in Display/Game Capture | Capture doctor: detects black frames on a capture source, explains why (wrong GPU on laptops, admin rights, protected window) and offers one-click fixes (switch capture method, WGC) | **done** (detects and explains; fixes are manual) |
| "Encoding overloaded", dropped frames | Live health panel: shows the bottleneck (CPU, GPU, disk, network) in plain words, one-click "fix" that switches to the hardware encoder or lowers preset/bitrate | **done** |
| Mic too quiet / loud, hard to set levels | Auto-level: one button records 5 s of speech and sets gain, noise gate, compressor and limiter | **done** (Auto Level filter, live AGC + limiter) |
| Hearing your own voice twice, silent alerts | Audio routing check that warns about monitoring loops and browser sources not routed through myobs | later |
| Audio device change breaks audio | Auto-reconnect devices by name when Windows renumbers them, with a toast notification | **done** |
| Crashes / lost settings | Auto backup of profiles and scene collections on every change (keep last 20), one-click restore; safe mode offered after a crash | **done** (safe mode prompt is still OBS's) |
| Docks hard to arrange | Layout presets (Streamer, Recorder, Podcast, Minimal) and lock/unlock layout | **done** |
| Multistreaming needs plugins | Built-in multi-output: stream to several services at once (Twitch, YouTube, Kick...) | **done** (Multistream dock) |
| No master output meter | Master mix meter and loudness (LUFS) meter in the mixer | **done** |
| No per-source stats | Per-source GPU/CPU time and fps overlay in the preview | later |
| Virtual camera has no audio | Virtual mic alongside the virtual camera | later |
| Hard to know what each setting does | Inline help text on every setting and a search box in Settings | **done** (search box; inline help later) |

## 2. Upscaling

| Feature | Status |
|---|---|
| **Upscale filter** on any source or scene: scale factor (1x to 4x), canvas size or custom size; Lanczos, Bicubic, Bilinear, Nearest (pixel art); anti-ringing; contrast adaptive sharpening | **done** |
| Edge-directed upscaler (FSR 1 style EASU + RCAS) for cleaner diagonals | **done** |
| AI super resolution using NVIDIA RTX Video / Maxine VFX SuperRes when an RTX GPU is present, falling back to the shader upscaler | later |
| "Upscale output": record or stream at a higher resolution than the canvas (e.g. 1080p canvas, 1440p YouTube upload for better bitrate) | later |
| Webcam enhance preset: upscale + denoise + sharpen in one click for cheap 720p webcams | **done** (Webcam Enhance filter) |

## 3. Webcam effects

- **Background**: blur, replace with image/video, or remove (green-screen free), with edge feathering and hair-detail mode (NVIDIA on RTX, ONNX segmentation model on other GPUs). later (Blur pack region blur is done; AI segmentation plan in `plugins/myobs-filters/BACKGROUND.md`)
- **Auto-framing**: follows your face and keeps you centred, smooth zoom like Apple Center Stage.
- **Beauty / skin smoothing** and **low-light boost** with temporal denoise. **done**
- **Portrait lighting**: virtual key light that relights your face from a chosen direction. **done**
- **Eye contact** correction (NVIDIA).
- **LUT looks** with one-click presets (Cinematic, Film, Cyberpunk, B&W noir) and a live before/after split. **done**
- **Rounded / circle / shape webcam masks** with animated border and glow, no image masks needed. **done**
- **Reactive webcam**: border pulses with mic volume. **done**

## 4. Scene and transition effects

- **3D transforms**: rotate any source in 3D (perspective tilt, flip, orbit) with keyframes. Lets you build floating screens and angled monitors. **done**
- **3D transitions**: cube spin, page curl, card flip, zoom-through, glass shatter. **done**
- **Motion blur** for moving sources and transitions. **done**
- **Shake / zoom punch** on hotkey (great for reactions), or on every beat of your music (React to audio, also on Glitch, VHS, Pixelate, Bloom, 3D Transform). **done**
- **Animated move transitions** built in (sources glide between scenes, like the Move plugin). **done**
- **Depth of field**: blur background sources based on a chosen layer order.
- **Parallax backgrounds** that move slightly with the webcam head position.
- **Replay with slow-motion** and instant replay scene. **done** (Instant Replay source)

## 5. VFX

- **Glitch / datamosh**, **VHS / CRT** (scanlines, chromatic aberration, bloom), **pixelate / mosaic**. **done**
- **Bloom and glow** for bright parts of a game capture. **done**
- **Particles**: confetti, snow, sparks, triggered by hotkey or by chat events / alerts. **done**
- **Audio visualiser** source (bars, circle, waveform) that reacts to any audio source. **done**
- **Shader source / filter**: load custom HLSL shaders (ShaderToy style) with live editing. **done**
- **Green-screen pro**: better chroma key with spill suppression and light wrap. **done**
- **Face tracking overlays**: hats, masks and stickers that follow your face.

## 6. Workflow

- Command palette (Ctrl+K) to search any scene, source, filter or setting. **done**
- Scene templates gallery (Just Chatting, Gaming, Podcast, Tutorial). **done**
- Undo history panel.
- Per-scene audio presets.
- Built-in chat dock: Twitch anonymous + Chat overlay source **done**; YouTube/Kick not yet (YouTube needs an API key).
- 3D effects pack (shapes, depth, hologram, tunnel, shatter/fold + transition, stereo) **done**. Key Light v2 **done**.
- Themes: myobs Aero Dark (black/white glass), myobs Black, Theme Editor with .myobstheme sharing **done**.
- AI Detect (object detection, tracking, masks, zones) **done**.
- AI Face Framing, AI Upscale, AI Noise Removal (DeepFilterNet) **done**.
- Clips dock (replay buffer, thumbnails) **done**. Compact Stats strip in Health dock **done**.
- Auto chapter markers in recordings when the scene changes. **done**
- Background auto-update from myobs GitHub releases.

## 6. Best of the OBS plugin forum, built in and improved

| Forum plugin | myobs version | Status |
|---|---|---|
| Source Clone (Exeldro) | Source Clone: also Program/Preview, crop, freeze, delay, recursion guard | **done** |
| Freeze filter | Freeze with fade, auto-unfreeze | **done** |
| Replay source | Instant Replay with slow motion + frame blending | **done** |
| Gradient source | Gradient: 4 shapes, Oklab, animated | **done** |
| Countdown/Clock scripts | Timer / Clock source, scene switch at end | **done** |
| Move (Exeldro) | Move Source + Move Value, chaining, loops | **done** |
| Scale to Sound | Scale to Sound (beat or level) | **done** |
| Zoominator | Mouse Zoom | **done** |
| Stroke Glow Shadow | Stroke, Glow, Shadow (audio react) | **done** |
| Scene as Transition | Scene Transition | **done** |
| Time Warp Scan | Time Warp Scan filter | **done** |
| Downstream Keyer | Downstream Keyer dock | **done** |
| Scene Notes Dock | Scene Notes dock | **done** |
| Advanced Scene Switcher | Auto Scene Switcher dock | **done** |
| Source Record | Source Record filter | **done** |
| ntsc-rs (not a forum plugin) | NTSC / VHS live filter on the real ntsc-rs engine | **done** |
| Aitum Vertical | Vertical canvas | **done** (stream + virtual camera not tested live) |
| Quick Access Utility | Quick Access dock | **done** |
| Scene tree folders | Scene Tree dock | **done** |
| Remember to Talk | Remember to Talk warning | **done** |
| Better Screenshot | Screenshot tools + hotkeys | **done** |
| VinciFlow Lower Thirds | Lower Thirds dock + source | **done** |
| Advanced Masks | Advanced Mask filter | **done** |
| obs-shaderfilter | Shader preset library (23) | **done** |
| Background Removal | AI Background (any GPU) + Low-light | **done** |
| LocalVocal | Live Captions (offline) | **done** (stream captions not tested live) |
