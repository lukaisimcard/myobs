#!/usr/bin/env pwsh
# Packages the cmake --install output of a Windows build as
#   myobs-<ver>-windows-x64-setup.exe  (NSIS installer)
#   myobs-<ver>-windows-x64-portable.zip (unzip anywhere, portable_mode.txt)
# plus a .sha256 per file, into <repo>/release.
# pwsh myobs/packaging/windows/package.ps1 -Version 1.0.0 [-InstallDir build_x64/install]
param(
    [Parameter(Mandatory)] [string] $Version,
    [string] $InstallDir = 'build_x64/install',
    [string] $OutDir = 'release'
)
$ErrorActionPreference = 'Stop'
$Root = Resolve-Path "$PSScriptRoot/../../.."
Set-Location $Root
$InstallDir = Resolve-Path $InstallDir
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = Resolve-Path $OutDir
$Stage = Join-Path $Root 'release_stage/myobs'
if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
New-Item -ItemType Directory -Force $Stage | Out-Null

# Runtime files only: bin, core, data, obs-plugins. No headers, import libs, cmake files or pdbs.
foreach ($top in 'bin', 'core', 'data', 'obs-plugins') {
    $src = Join-Path $InstallDir $top
    if (Test-Path $src) { Copy-Item -Recurse $src (Join-Path $Stage $top) }
}
if (!(Test-Path "$Stage/bin/64bit/obs64.exe")) { throw "obs64.exe not found under $InstallDir/bin/64bit" }
Get-ChildItem $Stage -Recurse -File -Include *.pdb, *.ilk, *.exp, *.lib | Remove-Item -Force
foreach ($d in 'include', 'cmake', 'lib') {
    Get-ChildItem "$Stage/bin" -Directory -Recurse -Filter $d -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
}

# App-local Visual C++ runtime so users without the VC++ redistributable can start myobs.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -property installationPath
    $crt = Get-ChildItem "$vs\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT" -Directory -ErrorAction SilentlyContinue |
        Sort-Object FullName | Select-Object -Last 1
    if ($crt) {
        Write-Host "Bundling VC runtime from $($crt.FullName)"
        Copy-Item "$($crt.FullName)\*.dll" "$Stage/bin/64bit/" -Force
    } else { Write-Warning 'VC runtime redist folder not found, not bundled' }
}

$base = "myobs-$Version-windows-x64"

# Every module must find its DLL imports, or myobs stops at startup (1.2.0 shipped without whisper.dll)
& python "$PSScriptRoot/../../scripts/check_deps.py" $Stage
if ($LASTEXITCODE) { throw 'check_deps.py: a packaged module has missing DLL imports' }

# Portable zip
$portable = Join-Path $OutDir "$base-portable.zip"
if (Test-Path $portable) { Remove-Item $portable }
New-Item -ItemType File "$Stage/portable_mode.txt" -Force | Out-Null
Push-Location $Stage
if (Get-Command 7z -ErrorAction SilentlyContinue) {
    & 7z a -tzip -mx=7 -bso0 -bsp0 $portable '*'
    if ($LASTEXITCODE) { throw "7z failed ($LASTEXITCODE)" }
} else {
    Compress-Archive -Path * -DestinationPath $portable -CompressionLevel Optimal
}
Pop-Location
Remove-Item "$Stage/portable_mode.txt"

# NSIS installer
$makensis = (Get-Command makensis -ErrorAction SilentlyContinue).Source
if (!$makensis) {
    foreach ($p in "${env:ProgramFiles(x86)}\NSIS\makensis.exe", "$env:ProgramFiles\NSIS\makensis.exe") {
        if (Test-Path $p) { $makensis = $p; break }
    }
}
if (!$makensis) {
    Write-Host 'Installing NSIS with choco'
    choco install nsis -y --no-progress | Out-Host
    $makensis = "${env:ProgramFiles(x86)}\NSIS\makensis.exe"
}
$setup = Join-Path $OutDir "$base-setup.exe"
& $makensis /V2 "/DVERSION=$Version" "/DSRCDIR=$Stage" "/DOUTFILE=$setup" "/DROOT=$Root" "$PSScriptRoot\myobs.nsi"
if ($LASTEXITCODE) { throw "makensis failed ($LASTEXITCODE)" }

foreach ($f in $portable, $setup) {
    $h = (Get-FileHash -Algorithm SHA256 $f).Hash.ToLower()
    "$h  $(Split-Path -Leaf $f)" | Set-Content -NoNewline -Encoding ascii "$f.sha256"
    Write-Host ("{0} {1:N1} MB {2}" -f (Split-Path -Leaf $f), ((Get-Item $f).Length / 1MB), $h)
}
