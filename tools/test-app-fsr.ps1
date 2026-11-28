# FSR 1 check on a private copy of the app: the clip is shown fullscreen (upscaled from ~1266x720 to 2560x1440),
# once with sharpening on (default) and once with the split so the raw stream is on the left.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$shots = Join-Path $root 'screenshots'
$testDir = Join-Path $env:TEMP 'FrameForgeTest'
Remove-Item $testDir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $testDir | Out-Null
Copy-Item (Join-Path $root 'build\Release\FrameForge.exe') $testDir
Copy-Item (Join-Path $root 'build\Release\ui') $testDir -Recurse
Copy-Item (Join-Path $root 'build\Release\shaders') $testDir -Recurse
$exe = Join-Path $testDir 'FrameForge.exe'

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text; using System.Drawing;
public static class Fs {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint f);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  public static IntPtr AppWindowOf(int pid) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p); var c = new StringBuilder(64); GetClassName(h, c, 64);
      if (p == (uint)pid && c.ToString() == "FrameForgeApp") { found = h; return false; } return true; }, IntPtr.Zero);
    return found;
  }
  public static void Shot(string path) {
    int w = GetSystemMetrics(0), h = GetSystemMetrics(1);
    using (var bmp = new Bitmap(w, h)) using (var g = Graphics.FromImage(bmp)) {
      g.CopyFromScreen(0, 0, 0, 0, new Size(w, h)); bmp.Save(path, System.Drawing.Imaging.ImageFormat.Png);
    }
  }
}
'@
[Fs]::SetProcessDPIAware() | Out-Null
$n = [NullString]::Value
function Stop-Clips {
  for ($i = 0; $i -lt 10; $i++) { $h = [Fs]::FindWindow($n, 'FrameForge test clip'); if ($h -eq [IntPtr]::Zero) { break }; [Fs]::PostMessage($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500 }
  Start-Sleep 1
  Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*FrameForgeEdgeProfile*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}
Stop-Clips
$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
$clip = 'file:///' + ((Join-Path $PSScriptRoot 'testclip.html') -replace '\\', '/' -replace ' ', '%20') + '?dup&pan=2'
Start-Process $edge "--user-data-dir=`"$(Join-Path $env:TEMP 'FrameForgeEdgeProfile')`" --no-first-run --app=$clip --window-position=0,0 --window-size=1280,760"
Start-Sleep 3
$p = Start-Process $exe -ArgumentList '--source "FrameForge test clip"' -PassThru
Start-Sleep 6
$app = [Fs]::AppWindowOf($p.Id)
[Fs]::SetWindowPos($app, [IntPtr]::Zero, 0, 0, 2560, 1400, 0x0004 -bor 0x0010) | Out-Null   # big window: preview upscales
Start-Sleep 4
[Fs]::Shot((Join-Path $shots 'app-8-fsr-split.png'))
"--- log ---"
Get-Content (Join-Path $testDir 'session.log') -Encoding UTF8 | Select-Object -Last 3
[Fs]::PostMessage($app, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
"app closed cleanly: $($p.WaitForExit(8000))"
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Stop-Clips
