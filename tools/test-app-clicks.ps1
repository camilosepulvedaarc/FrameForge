# Checks that real mouse clicks reach the app's page (it forwards mouse input to WebView2 itself).
# Clicks Blend, the "Stats in fullscreen" switch and "Change window", then checks fullscreen shows the stats text.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build\Release\FrameForge.exe'
$shots = Join-Path $root 'screenshots'

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Drawing;
public static class Mc {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, uint d, IntPtr e);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, IntPtr extra);
  // Click at page coordinates (page pixels = client pixels at 100% scaling).
  public static void Click(IntPtr h, int x, int y) {
    var p = new POINT { X = x, Y = y }; ClientToScreen(h, ref p); SetCursorPos(p.X, p.Y);
    System.Threading.Thread.Sleep(120); mouse_event(2, 0, 0, 0, IntPtr.Zero); System.Threading.Thread.Sleep(60); mouse_event(4, 0, 0, 0, IntPtr.Zero);
  }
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
[Mc]::SetProcessDPIAware() | Out-Null
$n = [NullString]::Value
function Stop-Clips {
  for ($i = 0; $i -lt 10; $i++) { $h = [Mc]::FindWindow($n, 'FrameForge test clip'); if ($h -eq [IntPtr]::Zero) { break }; [Mc]::PostMessage($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500 }
  Start-Sleep 1
  Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like '*FrameForgeEdgeProfile*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}
Stop-Clips
$edge = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe", "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
$clip = 'file:///' + ((Join-Path $PSScriptRoot 'testclip.html') -replace '\\', '/' -replace ' ', '%20') + '?dup&pan=5&box=7'
Start-Process $edge "--user-data-dir=`"$(Join-Path $env:TEMP 'FrameForgeEdgeProfile')`" --no-first-run --app=$clip --window-position=0,0 --window-size=960,580"
Start-Sleep 3
$p = Start-Process $exe -ArgumentList '--source "FrameForge test clip"' -PassThru
Start-Sleep 6
$app = [Mc]::FindWindow('FrameForgeApp', $n)
[Mc]::SetForegroundWindow($app) | Out-Null
Start-Sleep 1

# Page layout at 1600x820: Blend button, "Stats in fullscreen" switch, "Change window" button.
$blend = $null; $stats = $null; $change = $null
$log = Join-Path (Split-Path $exe -Parent) 'session.log'
[Mc]::Click($app, 467, 615); Start-Sleep 2.5      # Blend (centre of the 3-way switch's middle button)
"after clicking Blend, last log line: $((Get-Content $log -Encoding UTF8 | Select-Object -Last 1) -replace '.*\| (mode \w+) \|.*', '$1')"
[Mc]::Click($app, 1152, 581); Start-Sleep 0.5      # Stats in fullscreen switch
[Mc]::Click($app, 1382, 145); Start-Sleep 1.5      # Change window
[Mc]::Shot((Join-Path $shots 'app-5-clicks.png'))
[Mc]::CtrlAlt(0x46); Start-Sleep 3                 # fullscreen: stats text should show top-left
[Mc]::Shot((Join-Path $shots 'app-6-fullscreen-stats.png'))
[Mc]::CtrlAlt(0x46); Start-Sleep 1.5
[Mc]::PostMessage($app, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
"app closed cleanly: $($p.WaitForExit(8000))"
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Stop-Clips
