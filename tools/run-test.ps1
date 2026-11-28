# Milestone 1 check: test clip on the left, FrameForge on the right, screenshots while it runs.
# Usage: powershell -File tools\run-test.ps1 [-Fullscreen] [-Seconds 8]
param([switch]$Fullscreen, [switch]$Dup, [switch]$Big, [string]$ClipArgs = '', [int]$Seconds = 8, [string]$Extra = '', [int]$ShotCount = 6, [int]$ShotGapMs = 230)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build\Release\frameforge-cli.exe'
$shots = Join-Path $root 'screenshots'
New-Item -ItemType Directory -Force $shots | Out-Null

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using System.Drawing;
public static class Win {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  public static void Shot(string path) {
    int w = GetSystemMetrics(0), h = GetSystemMetrics(1);
    using (var bmp = new Bitmap(w, h)) using (var g = Graphics.FromImage(bmp)) {
      g.CopyFromScreen(0, 0, 0, 0, new Size(w, h));
      bmp.Save(path, System.Drawing.Imaging.ImageFormat.Png);
    }
  }
}
'@
[Win]::SetProcessDPIAware() | Out-Null

# Close every test clip window (found by its title only, so Cam's own browser windows are never touched).
function Close-Clips {
  for ($i = 0; $i -lt 10; $i++) {
    $h = [Win]::FindWindow($null, 'FrameForge test clip')
    if ($h -eq [IntPtr]::Zero) { return }
    [Win]::PostMessage($h, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    Start-Sleep -Milliseconds 500
  }
}
Close-Clips
$sw = [Win]::GetSystemMetrics(0); $sh = [Win]::GetSystemMetrics(1)

$edge = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe", "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
$clip = 'file:///' + ((Join-Path $PSScriptRoot 'testclip.html') -replace '\\', '/' -replace ' ', '%20')
$query = @(); if ($Dup) { $query += 'dup' }; if ($ClipArgs) { $query += $ClipArgs }
if ($query) { $clip += '?' + ($query -join '&') }
$profileDir = Join-Path $env:TEMP 'FrameForgeEdgeProfile'   # separate profile: never touches Cam's own Edge windows
Start-Process $edge "--user-data-dir=`"$profileDir`" --no-first-run --app=$clip --window-position=0,0 --window-size=$(if ($Big) { "$sw,$sh" } else { "$([int]($sw/2)),$([int]($sw/2*9/16)+40)" })"
Start-Sleep 3

$log = Join-Path $root 'run.log'
$ffArgs = "--window `"FrameForge test clip`" --seconds $Seconds"
if (-not $Fullscreen) { $ffArgs += ' --windowed' }
if ($Extra) { $ffArgs += " $Extra" }
$noInput = Join-Path $env:TEMP 'frameforge-empty-input.txt'; Set-Content $noInput '' -NoNewline  # skips the "Press Enter" at exit
$p = Start-Process $exe -ArgumentList $ffArgs -RedirectStandardOutput $log -RedirectStandardInput $noInput -PassThru
Start-Sleep 3
$tag = $(if ($Fullscreen) { 'full' } else { 'win' }) + $(if ($Dup) { '-dup' } else { '' })
1..$ShotCount | ForEach-Object { [Win]::Shot((Join-Path $shots "$tag-$_.png")); Start-Sleep -Milliseconds $ShotGapMs }
$p.WaitForExit(($Seconds + 10) * 1000) | Out-Null
"exit code: $($p.ExitCode)"

Close-Clips
# Edge keeps the test profile running in the background after its window closes. Stop only processes
# started with the test profile folder; Cam's own Edge never uses it.
Start-Sleep 1
Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*FrameForgeEdgeProfile*' } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
Get-Content $log -Encoding Unicode
