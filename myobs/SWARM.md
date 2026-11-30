# Rules for parallel agents working on myobs

Several agents share this one working tree and one build folder. Follow these rules exactly.

## Ownership (only edit your own files)

| Lane | Owns |
|---|---|
| vfx-3d | `plugins/myobs-vfx/**` |
| webcam-upscale | `plugins/myobs-filters/**` |
| frontend-ux | `frontend/**` (except `frontend/data/themes/Yami_myobs.ovt`), `UI/` none |
| coordinator | `MYOBS.md`, `myobs/ROADMAP.md`, `plugins/CMakeLists.txt`, `myobs/scripts/**`, everything else |

Need a change outside your files? Message the coordinator instead of editing it.

## Building and testing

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
