# Gives the Homefront window keyboard focus for N seconds, then returns focus to the previous window.
# Used to measure behaviour that differs between foreground and background (e.g. frame pacing).
param([int]$Seconds = 8)
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class HfFocus {
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, IntPtr pid);
  [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint a, uint b, bool attach);
  [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
  public static void Focus(IntPtr h) {
    uint me = GetCurrentThreadId(), fg = GetWindowThreadProcessId(GetForegroundWindow(), IntPtr.Zero);
    AttachThreadInput(me, fg, true); SetForegroundWindow(h); AttachThreadInput(me, fg, false);
  }
}
'@
$p = Get-Process Homefront2_Release -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $p) { throw 'game window not found' }
$prev = [HfFocus]::GetForegroundWindow()
[HfFocus]::Focus($p.MainWindowHandle)
Start-Sleep -Seconds $Seconds
"foreground_was_game=$([HfFocus]::GetForegroundWindow() -eq $p.MainWindowHandle)"
if ($prev -ne [IntPtr]::Zero) { [HfFocus]::Focus($prev) }
