# Captures the Homefront game window's client area to a PNG (default build\shot.png).
# Uses PrintWindow so only the game's own pixels are captured, even when other windows cover it.
param([string]$Out = (Join-Path $PSScriptRoot '..\build\shot.png'), [switch]$Screen)
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class HfWin {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int cx, int cy, uint f);
}
'@
[HfWin]::SetProcessDPIAware() | Out-Null
$p = Get-Process Homefront2_Release -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $p) { throw 'game window not found' }
$r = New-Object HfWin+RECT
[HfWin]::GetClientRect($p.MainWindowHandle, [ref]$r) | Out-Null
$bmp = New-Object System.Drawing.Bitmap $r.R, $r.B
$g = [System.Drawing.Graphics]::FromImage($bmp)
if ($Screen) {
  # Desktop copy of the client rectangle; the tiny game window is raised (without focus) first
  # so that nothing else is in the captured area.
  $pt = New-Object HfWin+POINT
  [HfWin]::ClientToScreen($p.MainWindowHandle, [ref]$pt) | Out-Null
  [HfWin]::SetWindowPos($p.MainWindowHandle, [IntPtr](-1), 0, 0, 0, 0, 0x13) | Out-Null  # TOPMOST, NOSIZE|NOMOVE|NOACTIVATE
  Start-Sleep -Milliseconds 250
  $g.CopyFromScreen($pt.X, $pt.Y, 0, 0, $bmp.Size); $ok = 'screen'
} else {
  $hdc = $g.GetHdc()
  $ok = [HfWin]::PrintWindow($p.MainWindowHandle, $hdc, 3)  # PW_CLIENTONLY | PW_RENDERFULLCONTENT
  $g.ReleaseHdc($hdc)
}
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$g.Dispose(); $bmp.Dispose()
"$Out $($r.R)x$($r.B) printwindow=$ok"
