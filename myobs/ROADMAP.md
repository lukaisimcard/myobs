# myobs roadmap

What makes myobs more than OBS Studio. Status: **done**, **next** (planned soon), **later**.
Everything new goes into `plugins/myobs-filters` (and later more `myobs-*` plugins) so upstream
OBS merges stay easy.

## 1. Fixes for what users complain about in OBS

| Complaint | myobs fix | Status |
|---|---|---|
| Overwhelming for beginners, hard first setup | "Quick Start" wizard: pick *Stream / Record / Virtual cam*, auto-detect GPU encoder (NVENC/AMF/QSV), mic and webcam, build a starter scene (webcam + screen + mic with noise suppression) | next |
| Black screen in Display/Game Capture | Capture doctor: detects black frames on a capture source, explains why (wrong GPU on laptops, admin rights, protected window) and offers one-click fixes (switch capture method, WGC) | next |
| "Encoding overloaded", dropped frames | Live health panel: shows the bottleneck (CPU, GPU, disk, network) in plain words, one-click "fix" that switches to the hardware encoder or lowers preset/bitrate | next |
| Mic too quiet / loud, hard to set levels | Auto-level: one button records 5 s of speech and sets gain, noise gate, compressor and limiter | next |
| Hearing your own voice twice, silent alerts | Audio routing check that warns about monitoring loops and browser sources not routed through myobs | later |
| Audio device change breaks audio | Auto-reconnect devices by name when Windows renumbers them, with a toast notification | next |
| Crashes / lost settings | Auto backup of profiles and scene collections on every change (keep last 20), one-click restore; safe mode offered after a crash | next |
| Docks hard to arrange | Layout presets (Streamer, Recorder, Podcast, Minimal) and lock/unlock layout | later |
| Multistreaming needs plugins | Built-in multi-output: stream to several services at once (Twitch, YouTube, Kick...) | later |
| No master output meter | Master mix meter and loudness (LUFS) meter in the mixer | next |
| No per-source stats | Per-source GPU/CPU time and fps overlay in the preview | later |
| Virtual camera has no audio | Virtual mic alongside the virtual camera | later |
| Hard to know what each setting does | Inline help text on every setting and a search box in Settings | later |

## 2. Upscaling

| Feature | Status |
|---|---|
| **Upscale filter** on any source or scene: scale factor (1x to 4x), canvas size or custom size; Lanczos, Bicubic, Bilinear, Nearest (pixel art); anti-ringing; contrast adaptive sharpening | **done** |
| Edge-directed upscaler (FSR 1 style EASU + RCAS) for cleaner diagonals | next |
| AI super resolution using NVIDIA RTX Video / Maxine VFX SuperRes when an RTX GPU is present, falling back to the shader upscaler | later |
| "Upscale output": record or stream at a higher resolution than the canvas (e.g. 1080p canvas, 1440p YouTube upload for better bitrate) | later |
| Webcam enhance preset: upscale + denoise + sharpen in one click for cheap 720p webcams | next |

## 3. Webcam effects

- **Background**: blur, replace with image/video, or remove (green-screen free), with edge feathering and hair-detail mode (NVIDIA on RTX, ONNX segmentation model on other GPUs).
- **Auto-framing**: follows your face and keeps you centred, smooth zoom like Apple Center Stage.
- **Beauty / skin smoothing** and **low-light boost** with temporal denoise.
- **Portrait lighting**: virtual key light that relights your face from a chosen direction.
- **Eye contact** correction (NVIDIA).
- **LUT looks** with one-click presets (Cinematic, Film, Cyberpunk, B&W noir) and a live before/after split.
- **Rounded / circle / shape webcam masks** with animated border and glow, no image masks needed.
- **Reactive webcam**: border pulses with mic volume.

## 4. Scene and transition effects

- **3D transforms**: rotate any source in 3D (perspective tilt, flip, orbit) with keyframes. Lets you build floating screens and angled monitors.
- **3D transitions**: cube spin, page curl, card flip, zoom-through, glass shatter.
- **Motion blur** for moving sources and transitions.
- **Shake / zoom punch** on hotkey (great for reactions).
- **Animated move transitions** built in (sources glide between scenes, like the Move plugin).
- **Depth of field**: blur background sources based on a chosen layer order.
- **Parallax backgrounds** that move slightly with the webcam head position.
- **Replay with slow-motion** and instant replay scene.

## 5. VFX

- **Glitch / datamosh**, **VHS / CRT** (scanlines, chromatic aberration, bloom), **pixelate / mosaic**.
- **Bloom and glow** for bright parts of a game capture.
- **Particles**: confetti, snow, sparks, triggered by hotkey or by chat events / alerts.
- **Audio visualiser** source (bars, circle, waveform) that reacts to any audio source.
- **Shader source / filter**: load custom HLSL shaders (ShaderToy style) with live editing.
- **Green-screen pro**: better chroma key with spill suppression and light wrap.
- **Face tracking overlays**: hats, masks and stickers that follow your face.

## 6. Workflow

- Command palette (Ctrl+K) to search any scene, source, filter or setting.
- Scene templates gallery (Just Chatting, Gaming, Podcast, Tutorial).
- Undo history panel.
- Per-scene audio presets.
- Built-in chat dock (Twitch / YouTube / Kick in one view).
- Auto chapter markers in recordings when the scene changes.
- Background auto-update from myobs GitHub releases.
