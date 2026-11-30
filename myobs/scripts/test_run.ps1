# Starts myobs, waits, saves a screenshot of the main window and prints the log lines that
# match a pattern, then closes myobs. Run it through with_lock.bat:
#   myobs\scripts\with_lock.bat powershell -NoProfile -ExecutionPolicy Bypass -File myobs\scripts\test_run.ps1 -Out .cache\shot.png -Pattern "myobs|error"
param([string]$Out = ".cache\myobs_shot.png", [string]$Pattern = "myobs|error|warning", [int]$Wait = 15, [string]$Collection = "")
Set-Location (Join-Path $PSScriptRoot "..\..")
Add-Type @'
using System; using System.Runtime.InteropServices;
public class S {
  [StructLayout(LayoutKind.Sequential)] public struct R { public int L, T, Ri, B; }
  [DllImport("user32")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32")] public static extern bool SetProcessDPIAware();
}
'@
Add-Type -AssemblyName System.Drawing
[S]::SetProcessDPIAware() | Out-Null

# Never touch a myobs/OBS the user is running (virtual camera, streams). Only close our own process.
if (Get-Process obs64 -ErrorAction SilentlyContinue) {
  "SKIPPED: myobs is already running (the user may be using it). Not starting a test."
  exit 2
}
function Close-Obs($proc) {
  if (-not $proc) { return }
  $proc.CloseMainWindow() | Out-Null
  for ($i = 0; $i -lt 20 -and -not $proc.HasExited; $i++) { Start-Sleep -Milliseconds 500 }
  if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force }
}
# test runs only: forget unclean shutdowns so the crash dialog does not block the window
Remove-Item build_x64\rundir\RelWithDebInfo\config\obs-studio\.sentinel\run_* -ErrorAction SilentlyContinue
Start-Sleep 1
$bin = "build_x64\rundir\RelWithDebInfo\bin\64bit"
$own = Start-Process -PassThru -FilePath "$bin\obs64.exe" -WorkingDirectory $bin -ArgumentList (@("--disable-shutdown-check") + $(if ($Collection) { @("--collection", "`"$Collection`"") } else { @() }))
Start-Sleep $Wait

$p = Get-Process -Id $own.Id -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 }
if ($p) {
  "TITLE: " + $p.MainWindowTitle
  $h = $p.MainWindowHandle
  [S]::ShowWindow($h, 9) | Out-Null
  Start-Sleep -Milliseconds 500
  $r = New-Object S+R
  [S]::GetWindowRect($h, [ref]$r) | Out-Null
  $bmp = New-Object Drawing.Bitmap ($r.Ri - $r.L), ($r.B - $r.T)
  $g = [Drawing.Graphics]::FromImage($bmp)
  $dc = $g.GetHdc(); [S]::PrintWindow($h, $dc, 2) | Out-Null; $g.ReleaseHdc($dc)
  $bmp.Save((Join-Path (Get-Location) $Out))
  "SAVED $Out"
} else { "NO WINDOW (crash?)" }

$log = Get-ChildItem "build_x64\rundir\RelWithDebInfo\config\obs-studio\logs" | Sort-Object LastWriteTime | Select-Object -Last 1
"LOG: " + $log.FullName
Select-String -Path $log.FullName -Pattern $Pattern | Where-Object { $_.Line -notmatch "VST3 Scanner" } | Select-Object -First 40 | ForEach-Object { $_.Line }

Close-Obs $own
Remove-Item build_x64\rundir\RelWithDebInfo\config\obs-studio\.sentinel\run_* -ErrorAction SilentlyContinue


