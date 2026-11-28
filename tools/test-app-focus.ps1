# Focus check: while FrameForge's window is on top, the stream must keep focus, clicking FrameForge's buttons
# must not take it, and clicking the game picture must reach the stream. The test clip draws "focus yes/no · clicks N".
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
# Run a private copy, so a FrameForge that Cam has open is never touched (separate exe, log and WebView data).
$testDir = Join-Path $env:TEMP 'FrameForgeTest'
Remove-Item $testDir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $testDir | Out-Null
Copy-Item (Join-Path $root 'build\Release\FrameForge.exe') $testDir
Copy-Item (Join-Path $root 'build\Release\ui') $testDir -Recurse
Copy-Item (Join-Path $root 'build\Release\shaders') $testDir -Recurse
$exe = Join-Path $testDir 'FrameForge.exe'
$shots = Join-Path $root 'screenshots'

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using System.Drawing;
public static class Fo {
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint f);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, uint d, IntPtr e);
  public static string Title(IntPtr h) { var s = new StringBuilder(256); GetWindowText(h, s, 256); return s.ToString(); }
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  // The FrameForge app window that belongs to one process (not any other copy that may be open).
  public static IntPtr AppWindowOf(int pid) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p); var c = new StringBuilder(64); GetClassName(h, c, 64);
      if (p == (uint)pid && c.ToString() == "FrameForgeApp") { found = h; return false; } return true; }, IntPtr.Zero);
    return found;
  }
  public static void Click(IntPtr h, int x, int y) {
    var p = new POINT { X = x, Y = y }; ClientToScreen(h, ref p); SetCursorPos(p.X, p.Y);
    System.Threading.Thread.Sleep(120); mouse_event(2, 0, 0, 0, IntPtr.Zero); System.Threading.Thread.Sleep(60); mouse_event(4, 0, 0, 0, IntPtr.Zero);
  }
  public static void Shot(string path) {
    int w = GetSystemMetrics(0), h = GetSystemMetrics(1);
    using (var bmp = new Bitmap(w, h)) using (var g = Graphics.FromImage(bmp)) {
      g.CopyFromScreen(0, 0, 0, 0, new Size(w, h)); bmp.Save(path, System.Drawing.Imaging.ImageFormat.Png);
    }
  }
}
'@
[Fo]::SetProcessDPIAware() | Out-Null
$n = [NullString]::Value
function Stop-Clips {
  for ($i = 0; $i -lt 10; $i++) { $h = [Fo]::FindWindow($n, 'FrameForge test clip'); if ($h -eq [IntPtr]::Zero) { break }; [Fo]::PostMessage($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500 }
  Start-Sleep 1
  Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*FrameForgeEdgeProfile*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}
Stop-Clips
$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
$clip = 'file:///' + ((Join-Path $PSScriptRoot 'testclip.html') -replace '\\', '/' -replace ' ', '%20') + '?dup'
Start-Process $edge "--user-data-dir=`"$(Join-Path $env:TEMP 'FrameForgeEdgeProfile')`" --no-first-run --app=$clip --window-position=0,0 --window-size=1280,760"
Start-Sleep 3
$p = Start-Process $exe -ArgumentList '--source "FrameForge test clip"' -PassThru
Start-Sleep 5
$app = [Fo]::AppWindowOf($p.Id)
"test app window found: $($app -ne [IntPtr]::Zero)"
[Fo]::SetWindowPos($app, [IntPtr]::Zero, 300, 120, 0, 0, 0x0001 -bor 0x0004 -bor 0x0010) | Out-Null  # over the clip, no activation
Start-Sleep 2
"1. app open over the clip, focused window: '$([Fo]::Title([Fo]::GetForegroundWindow()))'"
[Fo]::Click($app, 467, 615); Start-Sleep 1.5          # click Blend in FrameForge
"2. after clicking a FrameForge button, focused window: '$([Fo]::Title([Fo]::GetForegroundWindow()))'"
[Fo]::Click($app, 900, 300); Start-Sleep 2            # click on the game picture
"3. after clicking the game picture, focused window: '$([Fo]::Title([Fo]::GetForegroundWindow()))'"
"   log: $((Get-Content (Join-Path (Split-Path $exe -Parent) 'session.log') -Encoding UTF8 | Where-Object { $_ -like 'Click passed*' }) -join '; ')"
[Fo]::SetWindowPos($app, [IntPtr]::Zero, 300, 560, 0, 0, 0x0001 -bor 0x0004 -bor 0x0010) | Out-Null  # uncover the clip's text
Start-Sleep 1
[Fo]::Shot((Join-Path $shots 'app-7-focus.png'))
[Fo]::Click($app, 80, 239); Start-Sleep 1.5           # Settings page: FrameForge may take focus for typing
[Fo]::Click($app, 1000, 300); Start-Sleep 1
"4. on the Settings page after a click, focused window: '$([Fo]::Title([Fo]::GetForegroundWindow()))'"
[Fo]::PostMessage($app, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
"app closed cleanly: $($p.WaitForExit(8000))"
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Stop-Clips
