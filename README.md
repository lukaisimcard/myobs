<p align="center">
  <img src="docs/img/logo.svg" alt="myobs logo" width="128" height="128">
</p>

<h1 align="center">myobs</h1>

<p align="center">
  OBS Studio with the features people install plugins for, built in, plus a 3D studio, AI filters and a game-friendly core.
</p>

<p align="center">
  <a href="https://github.com/lukaisimcard/myobs/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/lukaisimcard/myobs?label=download&color=white&labelColor=000"></a>
  <img alt="Platforms: Windows, macOS, Linux" src="https://img.shields.io/badge/platforms-Windows%20%7C%20macOS%20%7C%20Linux-000">
  <img alt="Based on OBS Studio 33" src="https://img.shields.io/badge/based%20on-OBS%20Studio%2033-302E31?logo=obsstudio&logoColor=white">
  <img alt="License: GPL-2.0" src="https://img.shields.io/badge/license-GPL--2.0-blue">
</p>

<p align="center">
  <img src="docs/img/hero-main.png" alt="myobs main window" width="900">
</p>

## Downloads

Get the latest build from **[Releases](https://github.com/lukaisimcard/myobs/releases/latest)**. Every file has a `.sha256` next to it.

| Platform | Installer | Portable |
|---|---|---|
| Windows 10/11 x64 | [`myobs-<ver>-windows-x64-setup.exe`](https://github.com/lukaisimcard/myobs/releases/latest) | [`myobs-<ver>-windows-x64-portable.zip`](https://github.com/lukaisimcard/myobs/releases/latest) |
| macOS (Apple Silicon, Intel) | [`myobs-<ver>-macos-<arch>.dmg`](https://github.com/lukaisimcard/myobs/releases/latest) | [`myobs-<ver>-macos-<arch>` app `.zip`](https://github.com/lukaisimcard/myobs/releases/latest) |
| Linux x86_64 | [`myobs-<ver>-linux-amd64.deb`](https://github.com/lukaisimcard/myobs/releases/latest) | [`myobs-<ver>-linux-x86_64.AppImage`](https://github.com/lukaisimcard/myobs/releases/latest) |

- **Installer**: myobs uses its own settings folder, separate from OBS Studio, so both can be installed. The first start offers a one-time import of your OBS Studio settings (copied, never moved).
- **Portable**: nothing to install. The Windows zip keeps settings, scenes and logs in a `config` folder next to the app.
- **Windows**: not code signed yet. If SmartScreen warns, click **More info** then **Run anyway**.
- **macOS**: not notarized yet. The first time, right-click myobs.app and choose **Open**, then **Open** again.
- **Linux**: `chmod +x myobs-*.AppImage` and run it. The `.deb` installs to `/opt/myobs` and adds a `myobs` command.
- **Updates**: myobs checks GitHub releases at most once a day (never while live or in Game Mode). Windows builds update themselves after a sha256 check, macOS and Linux open the release page. Help > Check for Updates checks now.

## Why myobs

myobs is a fork of [OBS Studio](https://github.com/obsproject/obs-studio). It keeps everything OBS does and adds:

- **Built in, not bolted on.** Source Clone, Move, Vertical canvas, Downstream Keyer, Background Removal, captions and more ship with the app and are maintained together.
- **Easier for beginners.** Quick Start sets up the encoder, scene and audio in one dialog. The Health dock explains problems in plain words and offers one-click fixes.
- **Does not make games lag.** Features that are not visible or live cost nothing, and Game Mode steps myobs out of the way while you play.
- **Easy to keep current.** myobs code lives in its own plugins and `frontend/myobs`, so upstream OBS releases merge with few conflicts.

## Features

### 3D Studio and 3D Scene source

<img src="docs/img/studio-3d.png" alt="3D Studio" width="800">

- **3D Scene** source with a PBR renderer, shadows and fog.
- **3D Studio**, a standalone editor window: viewport, outliner, properties, undo, G/R/S transforms, gizmos and numpad views.
- Import **glTF 2.0 / GLB** and **OBJ/MTL** models, including textures, scene lights, cameras and animation playback. Imports run in the background.
- Alt+drag in the main preview to move the 3D camera. Double-click a 3D Scene to open it in the 3D Studio.

### 3D effects and VFX

<img src="docs/img/vfx-3d.png" alt="3D effects" width="800">

- **3D effects pack**: 3D Shapes (cube, sphere, cylinder, donut, page curl, flag, ripple and more), Depth 2.5D (photo parallax, relief, voxels, points, wireframe, contour), Hologram, Tunnel / Kaleido 3D, Fold / Shatter 3D (also as a transition) and Stereo 3D (anaglyph, side by side, wiggle). 0.06 to 0.86 ms at 1080p.
- **VFX**: 3D Transform, Animate (presets and keyframes), Glitch, VHS/CRT, Pixelate, Bloom, Shake / Zoom punch, Stroke / Glow / Shadow, Advanced Mask, Time Warp Scan, Motion Blur, Particles.
- **Custom Shader** with hot reload and 23 built-in presets, uniforms shown as properties.
- **NTSC / VHS** filter running the real ntsc-rs engine live, with all 60 settings and preset files.
- **React to audio**: Shake, Glitch, VHS/CRT, Pixelate, Bloom and 3D Transform hit on every beat or follow the volume.
- **Transitions**: Cube, Flip, Zoom, Move, Page Curl, Shatter, Fold / Shatter 3D and Scene Transition (play any scene over the cut).

### Virtual Key Light

<img src="docs/img/lights.png" alt="Virtual Key Light" width="800">

- Up to 4 lights (spot, soft box, point, strip, ring, rim, beam) with falloffs and blend modes.
- Solid, gradient, rainbow, palette and Kelvin colors. Orbit, sway, wander and searchlight paths. Pulse, candle, neon and strobe animations. Audio react.
- Fake 3D shading, specular, skin protection, haze and lens flare. 15 presets and hotkeys. 0.12 to 0.41 ms at 1080p.

### Themes and Theme Editor

<img src="docs/img/theme-editor.png" alt="Theme Editor" width="800">

- **myobs Aero Dark** (default): black, white and silver glass with glossy buttons and meters. Tools > Aero Glass adds the Windows 11 acrylic caption and blurred menus.
- **myobs Black**: true black with a violet accent and flat controls.
- **Theme Editor** (Tools > Theme Editor): every theme variable in grouped tabs, quick accent, darkness, roundness, density and font controls, live preview, user themes and `.myobstheme` export and import.

### Game Mode

<img src="docs/img/game-mode.png" alt="Game Mode" width="800">

- Turns on from the Tools menu, with Ctrl+Shift+G or a global hotkey, or automatically for fullscreen and known games.
- When nothing is recording or streaming, myobs drops its CPU and GPU priority below normal. Audio threads stay at normal priority.
- When recording or streaming, the process keeps your Process Priority setting and only the UI and myobs worker threads go below normal.
- Pauses the main preview and main-window repaints, suspends Aero Glass and skips meter and Health updates. Everything comes back when you leave the game.

### Filters, sources and AI

<img src="docs/img/filters.png" alt="Filters" width="800">

- **AI** (ONNX Runtime DirectML, any GPU, CPU fallback): AI Background (blur, remove, replace, green screen, mask), AI Low-light Enhance, AI Face Framing, AI Upscale, AI Noise Removal (DeepFilterNet 3) and AI Detect (objects and faces, tracking, masks, zones, triggers).
- **Live Captions**: offline whisper.cpp captions on any audio source, translation to English, `.srt` next to recordings and stream captions.
- **Webcam**: Webcam Enhance (denoise, low light, skin smoothing, sharpen), Looks (presets and `.cube` LUTs), Shape Mask + Border, Green Screen Pro.
- **Upscale** filter: Lanczos with anti-ringing and sharpening, Nearest for pixel art, edge-adaptive FSR 1 style mode.
- **Sources**: Source Clone, Freeze, Instant Replay (slow motion), Gradient, Timer / Clock, Audio Visualizer, Lower Third, Chat.
- **Motion**: Move Source / Move Value, Scale to Sound, Mouse Zoom.
- **Recording**: Source Record (one source to its own file), auto chapter markers on scene change, Vertical canvas with its own scenes, recording, stream and virtual camera.
- Add Filter and Add Source menus are grouped by category, with search and Recently used.

### Health and workflow

<img src="docs/img/health.png" alt="Health dock" width="800">

- **Health dock**: CPU, rendering, encoding, network and disk in plain words, with fix buttons (hardware encoder, faster preset, lower bitrate). A Compact Stats strip shows FPS, lag, drops, bitrate and disk at a glance.
- **Quick Start**: pick Stream, Record or Virtual camera, plus screen, webcam and mic. myobs picks the hardware encoder and builds the scene.
- **Command palette** (Ctrl+K): search scenes, sources, filters, menu items and Settings pages.
- **Docks**: Multistream, Clips, Chat (Twitch), Downstream Keyer, Scene Notes, Auto Scene Switcher, Quick Access, Scene Tree, Screenshot, Lower Thirds.
- **Safety**: auto backup of scene collections and profiles (last 20), audio device auto-reconnect, Capture doctor for black captures, Remember to Talk.
- Layout presets, scene templates, Settings search and a master LUFS meter.

## New in myobs

| Area | Feature |
|---|---|
| 3D | 3D Studio editor, 3D Scene source, glTF/GLB and OBJ import, 3D effects pack, 3D transitions |
| AI | Background, Low-light, Face Framing, Upscale, Noise Removal, Detect, Live Captions |
| Lighting | Virtual Key Light v2 with up to 4 animated lights |
| Effects | VFX pack, Custom Shader presets, NTSC / VHS (ntsc-rs), React to audio |
| Sources | Source Clone, Instant Replay, Gradient, Timer / Clock, Audio Visualizer, Chat, Lower Third |
| Output | Multistream, Vertical canvas, Source Record, Clips, auto chapter markers |
| Docks | Health, Downstream Keyer, Scene Notes, Auto Scene Switcher, Quick Access, Scene Tree, Screenshot |
| Setup | Quick Start, scene templates, layout presets, command palette, Settings search |
| Look | myobs Aero Dark and myobs Black themes, Theme Editor, `.myobstheme` sharing |

## Improved over OBS Studio

| Area | OBS Studio | myobs |
|---|---|---|
| Performance | Docks and meters update on timers | Idle and hidden docks stop polling, meters skip redundant work, the vertical canvas does not render while its dock is hidden |
| Performance | Effects usually come from separate plugins | Built-in filters skip no-op passes and render once per frame (see numbers below) |
| Gaming | Same priority while you play | Game Mode lowers CPU and GPU priority and pauses the preview while a game is in front. AI and caption workers always run below normal |
| Gaming | No rule for idle cost | Features that are not visible or live do no rendering, inference or polling |
| UI | Stock themes | Aero Dark and Black themes, a full Theme Editor, categorized Add Filter / Add Source menus |
| Setup | Auto-Configuration Wizard | Quick Start builds a working scene and picks the hardware encoder |
| Reliability | One missing core module stops later plugins from loading | It is logged and skipped |
| Reliability | A broken style sheet can break the UI | The active sheet is checked at startup and falls back to myobs Black |
| Reliability | Lost settings, renumbered audio devices | Auto backup with restore, audio devices rebound by name |

## Performance

Performance pass results. Each change was checked by exact PNG diff, so output is unchanged.

| Item | Before | After |
|---|---|---|
| Particles | 0.22 ms | 0.14 ms |
| Webcam Enhance | 0.38 ms | 0.27 ms (skipped when neutral) |
| ntsc-rs, drawn 3 times | 1.37 ms | 0.66 ms (runs once per frame) |

Feature costs. AI timings are on GPU, measured on an RTX 3060 Ti where noted.

| Feature | Cost |
|---|---|
| AI Background (MediaPipe, RTX 3060 Ti) | 4.5 ms inference |
| AI Low-light Enhance | about 1 ms |
| AI Face Framing | about 2.4 ms per detect |
| AI Upscale, 320x180 to 1280x720 (RTX 3060 Ti) | about 28 ms |
| AI Detect (RTX 3060 Ti) | 25 to 34 ms per detect, faces 12 ms |
| AI Noise Removal | 3.6 ms per 10 ms of audio, 1 CPU thread |
| Virtual Key Light, 1080p | 0.12 to 0.41 ms |
| 3D effects, 1080p | 0.06 to 0.86 ms |
| NTSC / VHS at 480p processing | about 7 to 10 ms per frame, async |

## Getting started

myobs builds on Windows x64. Everything is downloaded into the repository folder, nothing is installed system-wide.

1. Install **Python 3.12+** (tick "Add python.exe to PATH") and **Git**.
2. Download the build tools (CMake and Visual Studio Build Tools, about 3 GB):
   ```
   myobs\scripts\setup.bat
   ```
3. Build. The first build also downloads OBS's prebuilt dependencies (FFmpeg, Qt, CEF) and takes 20 to 60 minutes:
   ```
   myobs\scripts\build.bat
   ```
4. Run:
   ```
   myobs\scripts\run.bat
   ```

myobs runs in portable mode. Settings, scenes and logs stay in `build_x64\rundir\RelWithDebInfo\config`, separate from any installed OBS. The NTSC / VHS filter needs Rust (`cargo`) to build.

For tests, `myobs\scripts\private_run.py` starts a private copy that never touches your running myobs. Its windows open off-screen without focus or a taskbar button.

More detail: [MYOBS.md](MYOBS.md) (changes to OBS files, upstream merges) and [myobs/ROADMAP.md](myobs/ROADMAP.md).

## Credits

myobs is built on [OBS Studio](https://obsproject.com) by the OBS Project and its contributors. The original OBS readme is in [README-OBS.rst](README-OBS.rst).

Several features are reworked versions of community plugins, including Exeldro's Source Clone and Move, Downstream Keyer, Source Record, Aitum Vertical, obs-shaderfilter, Background Removal, LocalVocal and obs-detect. Thanks to their authors. Third-party engines and models (ntsc-rs, whisper.cpp, ONNX Runtime, DeepFilterNet, MediaPipe, EdgeYOLO, YuNet, cgltf, stb_image) keep their own licenses.

## License

myobs is licensed under the GNU General Public License v2.0 or later, the same as OBS Studio. See [COPYING](COPYING).
