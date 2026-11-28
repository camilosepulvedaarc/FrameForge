# End-to-end check of the FrameForge app (window + preview + hotkeys) on the test clip.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build\Release\FrameForge.exe'
$shots = Join-Path $root 'screenshots'
New-Item -ItemType Directory -Force $shots | Out-Null

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using System.Drawing;
public static class Ap {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint f);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, IntPtr extra);
  public static string Title(IntPtr h) { var s = new StringBuilder(256); GetWindowText(h, s, 256); return s.ToString(); }
  public static void CtrlAlt(byte key) {
    keybd_event(0x11, 0, 0, IntPtr.Zero); keybd_event(0x12, 0, 0, IntPtr.Zero); keybd_event(key, 0, 0, IntPtr.Zero);
    keybd_event(key, 0, 2, IntPtr.Zero); keybd_event(0x12, 0, 2, IntPtr.Zero); keybd_event(0x11, 0, 2, IntPtr.Zero);
  }
  public static void Shot(string path) {
    int w = GetSystemMetrics(0), h = GetSystemMetrics(1);
    using (var bmp = new Bitmap(w, h)) using (var g = Graphics.FromImage(bmp)) {
      g.CopyFromScreen(0, 0, 0, 0, new Size(w, h)); bmp.Save(path, System.Drawing.Imaging.ImageFormat.Png);
    }
  }
}
'@
[Ap]::SetProcessDPIAware() | Out-Null
$sw = [Ap]::GetSystemMetrics(0)
$null_ = [NullString]::Value

function Stop-Clips {
  for ($i = 0; $i -lt 10; $i++) {
    $h = [Ap]::FindWindow($null_, 'FrameForge test clip'); if ($h -eq [IntPtr]::Zero) { break }
    [Ap]::PostMessage($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500
  }
  Start-Sleep 1
  Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*FrameForgeEdgeProfile*' } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}
Stop-Clips

$edge = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe", "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
$clip = 'file:///' + ((Join-Path $PSScriptRoot 'testclip.html') -replace '\\', '/' -replace ' ', '%20') + '?dup&pan=5&box=7'
Start-Process $edge "--user-data-dir=`"$(Join-Path $env:TEMP 'FrameForgeEdgeProfile')`" --no-first-run --app=$clip --window-position=0,0 --window-size=960,580"
Start-Sleep 3

$snapDir = Join-Path (Split-Path $exe -Parent) 'snapshots'
$snapsBefore = @(Get-ChildItem $snapDir -Filter *.bmp -ErrorAction SilentlyContinue).Count
$p = Start-Process $exe -ArgumentList '--source "FrameForge test clip"' -PassThru
Start-Sleep 5
$app = [Ap]::FindWindow('FrameForgeApp', $null_)
"app window found: $($app -ne [IntPtr]::Zero)"
[Ap]::SetWindowPos($app, [IntPtr]::Zero, $sw - 1620, 20, 0, 0, 0x0001 -bor 0x0004) | Out-Null  # move right, keep size
Start-Sleep 3
[Ap]::Shot((Join-Path $shots 'app-1-running.png'))

[Ap]::CtrlAlt(0x4D); Start-Sleep 2   # M: Fast -> Blend
[Ap]::Shot((Join-Path $shots 'app-2-blend.png'))
[Ap]::CtrlAlt(0x4D); Start-Sleep 1   # Blend -> Off
[Ap]::CtrlAlt(0x4D); Start-Sleep 1   # Off -> Fast

[Ap]::CtrlAlt(0x53); Start-Sleep 3   # S: snapshot
"snapshot files saved: $(@(Get-ChildItem $snapDir -Filter *.bmp -ErrorAction SilentlyContinue).Count - $snapsBefore)"

[Ap]::CtrlAlt(0x46); Start-Sleep 3   # F: fullscreen on
$ov = [Ap]::FindWindow('FrameForgeOverlay', $null_)
"fullscreen overlay open: $($ov -ne [IntPtr]::Zero), focused window: '$([Ap]::Title([Ap]::GetForegroundWindow()))'"
[Ap]::Shot((Join-Path $shots 'app-3-fullscreen.png'))
[Ap]::CtrlAlt(0x46); Start-Sleep 2   # F: fullscreen off
"after leaving fullscreen: overlay open: $([Ap]::FindWindow('FrameForgeOverlay', $null_) -ne [IntPtr]::Zero), app still running: $(-not $p.HasExited)"
Start-Sleep 2
[Ap]::Shot((Join-Path $shots 'app-4-back.png'))

[Ap]::PostMessage($app, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null  # close the app
"app closed cleanly: $($p.WaitForExit(8000))"
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Stop-Clips
"--- session.log ---"
Get-Content (Join-Path (Split-Path $exe -Parent) 'session.log') -Encoding UTF8
