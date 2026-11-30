# Runs myobs with the built-in UI test (MYOBS_UITEST, see frontend/myobs/Myobs.cpp) and saves
# screenshots of myobs dialogs into -OutDir. Run it through with_lock.bat:
#   myobs\scripts\with_lock.bat powershell -NoProfile -ExecutionPolicy Bypass -File myobs\scripts\test_ui.ps1 -Steps "layout:Streamer,palette:audio,quickstart,restore"
param([string]$Steps = "layout:Streamer,palette:set,quickstart,restore,notify", [string]$OutDir = ".cache\uitest", [int]$Wait = 0)
Set-Location (Join-Path $PSScriptRoot "..\..")
New-Item -ItemType Directory -Force $OutDir | Out-Null
Remove-Item "$OutDir\*.png" -ErrorAction SilentlyContinue
$env:MYOBS_UITEST = $Steps
$env:MYOBS_UITEST_OUT = (Resolve-Path $OutDir).Path
if ($Wait -le 0) { $Wait = 10 + 3 * ($Steps.Split(',').Count) }
# own scene collection, so the test never changes collections other tests use
$scenes = "build_x64\rundir\RelWithDebInfo\config\obs-studio\basic\scenes"
$coll = "$scenes\myobs-ui-test.json"
if (-not (Test-Path $coll)) {
  [IO.File]::WriteAllText((Join-Path (Get-Location) $coll), '{"name":"myobs-ui-test","current_scene":"Scene","current_program_scene":"Scene","scene_order":[{"name":"Scene"}],"sources":[{"id":"scene","versioned_id":"scene","name":"Scene","uuid":"7d8f0d3e-7a59-4a3e-9d4c-6b1d1b3c0a01","settings":{"items":[]}}]}')
}
& (Join-Path $PSScriptRoot "test_run.ps1") -Out "$OutDir\main.png" -Pattern "\[myobs\]|error" -Wait $Wait -Collection "myobs-ui-test"
Remove-Item Env:MYOBS_UITEST, Env:MYOBS_UITEST_OUT
Get-ChildItem $OutDir -Filter *.png | ForEach-Object { "PNG " + $_.Name }
