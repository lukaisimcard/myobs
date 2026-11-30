# myobs-ntsc: NTSC / VHS (ntsc-rs) filter

Right-click a source or scene > Filters > + > **NTSC / VHS (ntsc-rs) (myobs)**.

Runs the real [ntsc-rs](https://github.com/ntsc-rs/ntsc-rs) effect core (v0.9.7, commit 8cfc510) live:

- The source is rendered at the **processing resolution** (default 480 lines, like real NTSC), copied to the
  CPU through a staging surface and processed by ntsc-rs on a worker thread (its own rayon pool). The result is
  uploaded and stretched back to the source size. About 1 to 2 frames of latency. The render thread never
  waits: if the worker is still busy, that frame is dropped and the last processed frame is shown.
- **Every ntsc-rs setting** is a property, in the same order and groups as the ntsc-rs app (the list is
  generated from ntsc-rs's own setting descriptors). OBS setting names are the ntsc-rs preset JSON keys.
- **Presets**: built-in looks (ntsc-rs default, Broadcast TV, VHS SP, VHS EP, Home camcorder, Dying tape),
  **Load ntsc-rs preset** (JSON saved by the ntsc-rs app, ntscQT presets too) and **Export as ntsc-rs preset**
  (loads in the ntsc-rs app).
- Temporal noise is driven by a frame counter (one per OBS video frame).
- With "Log ms/frame" on, the log gets a line every 10 s:
  `[myobs-ntsc] 'NTSC': 854x480, 6.87 ms/frame avg, ... dropped`.
- SDR only (HDR sources pass through unchanged).

## Build

`ntsc-ffi/` is a tiny Rust staticlib exposing a C ABI (`ntsc-ffi.h`). CMake runs `cargo build --release --locked`
before every build of the plugin (cargo must be installed, e.g. `%USERPROFILE%\.cargo\bin`). The first build
downloads ntsc-rs and its crates. Without cargo the plugin is skipped with a warning.

A brand-new plugin folder also needs `libobs` rebuilt once (the core module list is compiled into obs.dll).

## Test

```
python plugins\myobs-ntsc\test\ntsc_test_setup.py
python myobs\scripts\private_run.py --name ntsc --collection ntsc-test --wait 30 --shot .cache\ntsc.png --pattern "myobs-ntsc|error"
```
Test hooks (env): `MYOBS_NTSC_TEST_BUILTIN=<index>`, `MYOBS_NTSC_TEST_IMPORT=<preset.json>`,
`MYOBS_NTSC_TEST_EXPORT=<out.json>` (run on the 30th frame through the same code as the buttons, and log a
property count check).

## Licenses

See `LICENSES/`. ntsc-rs is MIT OR ISC OR Apache-2.0, used under MIT.
