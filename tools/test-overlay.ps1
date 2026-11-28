# Overlay check: FrameForge must sit on top of the stream without taking focus or clicks,
# and Ctrl+Alt+F must close it. Uses the test clip in its own Edge profile.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build\Release\frameforge-cli.exe'
$shots = Join-Path $root 'screenshots'
New-Item -ItemType Directory -Force $shots | Out-Null

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using System.Drawing;
public static class Ov {
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(POINT p);
  [DllImport("user32.dll")] public static extern IntPtr GetAncestor(IntPtr h, uint f);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern int GetWindowLong(IntPtr h, int i);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, IntPtr extra);
  public static string Title(IntPtr h) { var s = new StringBuilder(256); GetWindowText(h, s, 256); return s.ToString(); }
  public static IntPtr AtCenter() { var p = new POINT { X = GetSystemMetrics(0) / 2, Y = GetSystemMetrics(1) / 2 }; return GetAncestor(WindowFromPoint(p), 2); }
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
[Ov]::SetProcessDPIAware() | Out-Null
$sw = [Ov]::GetSystemMetrics(0); $sh = [Ov]::GetSystemMetrics(1)

function Stop-Clips {
  for ($i = 0; $i -lt 10; $i++) {
    $h = [Ov]::FindWindow($null, 'FrameForge test clip'); if ($h -eq [IntPtr]::Zero) { break }
    [Ov]::PostMessage($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500
  }
  Start-Sleep 1
  Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*FrameForgeEdgeProfile*' } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}
Stop-Clips

$edge = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe", "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
$clip = 'file:///' + ((Join-Path $PSScriptRoot 'testclip.html') -replace '\\', '/' -replace ' ', '%20') + '?dup&pan=5&box=7'
Start-Process $edge "--user-data-dir=`"$(Join-Path $env:TEMP 'FrameForgeEdgeProfile')`" --no-first-run --app=$clip --window-position=0,0 --window-size=$sw,$sh"
Start-Sleep 3
$clipH = [Ov]::FindWindow($null, 'FrameForge test clip')
[Ov]::SetForegroundWindow($clipH) | Out-Null
Start-Sleep -Milliseconds 500
"before start, focused window: '$([Ov]::Title([Ov]::GetForegroundWindow()))'"

$log = Join-Path $root 'overlay.log'
$noInput = Join-Path $env:TEMP 'frameforge-empty-input.txt'; Set-Content $noInput '' -NoNewline  # skips the "Press Enter" at exit
$p = Start-Process $exe -ArgumentList '--window "FrameForge test clip" --crop 0,33,0,0' -RedirectStandardOutput $log -RedirectStandardInput $noInput -PassThru
Start-Sleep 4

$ov = [Ov]::FindWindow('FrameForgeOutput', [NullString]::Value)
"overlay window found: $($ov -ne [IntPtr]::Zero)"
$ex = [Ov]::GetWindowLong($ov, -20)
"overlay visible: $([Ov]::IsWindowVisible($ov)), topmost: $(($ex -band 0x8) -ne 0), click-through: $(($ex -band 0x20) -ne 0), no-activate: $(($ex -band 0x08000000) -ne 0)"
"while running, focused window: '$([Ov]::Title([Ov]::GetForegroundWindow()))'"
"a click at screen centre would go to: '$([Ov]::Title([Ov]::AtCenter()))'"
[Ov]::Shot((Join-Path $shots 'overlay-running.png'))

$snapDir = Join-Path (Split-Path $exe -Parent) 'snapshots'
$before = @(Get-ChildItem $snapDir -Filter *.bmp -ErrorAction SilentlyContinue).Count
[Ov]::CtrlAlt(0x53); Start-Sleep 2   # S: snapshot
"Ctrl+Alt+S saved $(@(Get-ChildItem $snapDir -Filter *.bmp -ErrorAction SilentlyContinue).Count - $before) snapshot files"
[Ov]::CtrlAlt(0x4D); Start-Sleep 1.5  # M: Fast -> Blend
[Ov]::CtrlAlt(0x4D); Start-Sleep 1.5  # M: Blend -> Off
[Ov]::CtrlAlt(0x46)                   # F: stop
$closed = $p.WaitForExit(5000)
"after Ctrl+Alt+F, FrameForge closed: $closed"
if (-not $closed) { Stop-Process -Id $p.Id -Force; "  (had to stop it)" }
Stop-Clips
Get-Content $log -Encoding Unicode
"--- session.log ---"
Get-Content (Join-Path (Split-Path $exe -Parent) 'session.log') -Encoding UTF8
