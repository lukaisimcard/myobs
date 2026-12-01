myobs is OBS Studio with the features people install plugins for built in, plus a 3D studio, AI filters and a game-friendly core.

## New in myobs

- **3D**: 3D Studio editor, 3D Scene source, glTF/GLB and OBJ import, 3D effects pack, 3D transitions
- **AI**: Background, Low-light, Face Framing, Upscale, Noise Removal, Detect, Live Captions
- **Lighting**: Virtual Key Light v2 with up to 4 animated lights
- **Effects**: VFX pack, Custom Shader presets, NTSC / VHS (ntsc-rs), React to audio
- **Sources**: Source Clone, Instant Replay, Gradient, Timer / Clock, Audio Visualizer, Chat, Lower Third
- **Output**: Multistream, Vertical canvas, Source Record, Clips, auto chapter markers
- **Docks**: Health, Downstream Keyer, Scene Notes, Auto Scene Switcher, Quick Access, Scene Tree, Screenshot
- **Setup**: Quick Start, scene templates, layout presets, command palette (Ctrl+K), Settings search
- **Look**: myobs Aero Dark and myobs Black themes, Theme Editor, `.myobstheme` sharing
- **Gaming**: Game Mode lowers myobs priority and pauses the preview while you play. Hidden features cost nothing.

## Downloads

| Platform | Installer | Portable |
|---|---|---|
| Windows x64 | `myobs-VERSION-windows-x64-setup.exe` | `myobs-VERSION-windows-x64-portable.zip` (unzip anywhere, settings stay in the folder) |
| macOS Apple Silicon | `myobs-VERSION-macos-arm64.dmg` | `myobs-VERSION-macos-arm64-app.zip` |
| macOS Intel | `myobs-VERSION-macos-x86_64.dmg` | `myobs-VERSION-macos-x86_64-app.zip` |
| Linux x86_64 | `myobs-VERSION-linux-amd64.deb` | `myobs-VERSION-linux-x86_64.AppImage` |

Each file has a `.sha256` checksum next to it.

## Notes

- **Windows**: the installer is not code signed yet. If SmartScreen shows a warning, click "More info" then "Run anyway". The installed myobs uses the same settings folder as OBS Studio (`%APPDATA%\obs-studio`). Use the portable zip to keep them separate.
- **macOS**: the app is not notarized. The first time, right-click myobs.app and choose Open, then Open again. Or run `xattr -dr com.apple.quarantine /Applications/myobs.app`.
- **Linux**: `chmod +x myobs-*.AppImage` and run it. The .deb installs to `/opt/myobs` and adds a `myobs` command.
- AI filters use the GPU through DirectML on Windows. Other platforms fall back to the CPU where a feature is available.

myobs is based on OBS Studio and licensed under the GNU GPL v2.0 or later.
