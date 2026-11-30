# Rules for parallel agents working on myobs

Several agents share this one working tree and one build folder. Follow these rules exactly.

## Ownership (only edit your own files)

| Lane | Owns |
|---|---|
| vfx-3d | `plugins/myobs-vfx/**` |
| webcam-upscale | `plugins/myobs-filters/**` |
| frontend-ux | `frontend/**` (except `frontend/data/themes/Yami_myobs.ovt`), `UI/` none |
| ntsc | `plugins/myobs-ntsc/**` |
| sources | `plugins/myobs-sources/**` |
| control | `plugins/myobs-record/**`, `frontend/myobs/**` (new files only, wiring via feature-myobs.cmake) |
| coordinator | `MYOBS.md`, `myobs/ROADMAP.md`, `plugins/CMakeLists.txt`, `myobs/scripts/**`, everything else |

Need a change outside your files? Message the coordinator instead of editing it.

## Testing while the user has myobs open (preferred, always safe)

```
python myobs\scripts\private_run.py --name <lane> --collection <lane>-test --wait 15 --shot .cache\<lane>.png --pattern "myobs|error"
```
Runs a private copy in `.cache\private\<lane>` with your freshly built plugin DLLs (from
`build_x64\plugins\<plugin>\RelWithDebInfo`) and obs64.exe. Webcams/capture cards are stripped from the
copy. It closes only the process it started. Never kill or close any other obs64.exe (the user's).
Put test collections in `build_x64\rundir\RelWithDebInfo\config\obs-studio\basic\scenes\<lane>-test.json`.
Use `--env KEY=VAL` for test hooks. Look at the screenshot to check rendering.
The test window opens off-screen, without focus and without a taskbar button (user request: no windows popping up),
and --shot still captures it. Never pass --visible unless the user asks. No stress/soak runs in visible windows.

Build one target: `myobs\scripts\with_lock.bat myobs\scripts\build_target.bat <target>`. While the user
runs myobs, the copy into rundir may fail because the DLL is locked. That is fine if your .dll in
`build_x64\plugins\<plugin>\RelWithDebInfo` is fresh (compile and link succeeded).

New plugin folder: add exactly one line `add_core_module(<plugin>)` after `add_core_module(myobs-vfx)` in
`plugins/CMakeLists.txt` with an exact-match edit (nothing else). Then, through the lock: run
`cmake --preset windows-x64 -T v143` once (else build_target fails with MSB1009 for the new target),
build `libobs-core-modules` then `libobs` (the core module allowlist lives in obs.dll; private_run copies
the fresh obs.dll), then your plugin.

New work is handed out by DM. Do not add todos to your lane (that spawns duplicate workers).

## Building and testing (old way, only when the user's myobs is closed)

- Never run `build.bat`, `cmake`, `obs64.exe` or `taskkill obs64` directly. Always go through the lock:
  ```
  myobs\scripts\with_lock.bat myobs\scripts\build.bat
  myobs\scripts\with_lock.bat powershell -NoProfile -ExecutionPolicy Bypass -File myobs\scripts\test_run.ps1 -Out .cache\<lane>-shot.png -Pattern "myobs|error" -Collection "<lane>-test"
  ```
  `test_run.ps1` starts myobs, screenshots the main window, prints matching log lines and closes it. If myobs is already running it refuses (exit 2): that is the user's copy (virtual camera, streams). Never close or kill it, wait and ask the coordinator.
- Test with your own scene collection: write `build_x64\rundir\RelWithDebInfo\config\obs-studio\basic\scenes\<lane>-test.json`
  (copy the structure of `Untitled.json`, add your sources/filters with settings) and pass `-Collection "<lane>-test"`.
  Do not modify `Untitled.json`.
- To check a filter or transition actually renders, put it on a source in your test collection, run
  `test_run.ps1`, then look at the screenshot (read the png). A color source (`color_source_v3`) or an
  image source with a picture is easy to verify.
- Build errors in another lane's files are not yours to fix: wait and retry, or message the coordinator.
- Keep the lock short: do not hold it while thinking. One build or one test run per call.

## Git

- Commit only your own paths: `git add <your paths>` then `git commit -m "myobs <lane>: ..." -- <your paths>`.
- Never `git add -A`, `git stash`, `git reset`, `git checkout -- .` or anything that touches other files.
- Commit after each working feature (build passes, test run shows it working).

## Code notes

- Plugins: register in the module's `obs_module_load`, strings in `data/locale/en-US.ini`, shaders in `data/*.effect`
  (loaded with `obs_module_file`). Look at `plugins/obs-filters` and `plugins/obs-transitions` for patterns and at
  `plugins/myobs-filters/upscale-filter.c` for a two-pass filter with a texrender.
- Effects are HLSL-like OBS `.effect` files, D3D11 on Windows. A shader compile error shows in the log as
  `effect` / `Could not compile` lines.
- SDR (`GS_RGBA`) is fine; skip the filter for HDR sources like `sharpness-filter.c` does.
- Name things `myobs_<name>` (ids) and "<Name> (myobs)" (display names).

## Performance rule (user request)
Keep every plugin, effect and the frontend as fast as possible without lowering quality: no per-frame allocations or texture re-creation, skip work when the filter is disabled / source not visible / setting at zero, cache uniforms and resources, use the GPU, keep AI and heavy work off the render and audio threads, avoid redundant render passes, only shrink resolution where it is visually identical. Measure ms per frame at 1080p before and after and report it.


## Gaming rule (user request)
myobs must not make games lag. Zero cost when unused: filters/sources/docks/editors that are not visible or not live do no rendering, no inference and no polling. No busy loops; worker threads sleep on events; background threads below normal priority; never block the graphics thread (uploads in small chunks, no sync readbacks on the hot path, double-buffered stage surfaces). Editor viewports render only when visible and when something changed. Report idle CPU % and GPU ms of your feature with a game-like load in mind.

