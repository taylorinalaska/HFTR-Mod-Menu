# Sends hardware-level key presses (scan codes) to the Homefront window, then gives focus back.
# Usage: key.ps1 enter [esc] [up] [down] ...   (interim test helper until the bridge can inject input)
param([Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Keys, [int]$HoldMs = 80, [int]$GapMs = 400)
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class HfKey {
  [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
  [StructLayout(LayoutKind.Explicit, Size = 40)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
  [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] inp, int size);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, IntPtr pid);
  [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint a, uint b, bool attach);
  [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
  public static void Focus(IntPtr h) {
    uint me = GetCurrentThreadId(), fg = GetWindowThreadProcessId(GetForegroundWindow(), IntPtr.Zero);
    AttachThreadInput(me, fg, true); SetForegroundWindow(h); AttachThreadInput(me, fg, false);
  }
  public static void Key(ushort scan, bool ext, bool up) {
    INPUT[] i = new INPUT[1]; i[0].type = 1; i[0].ki.wScan = scan;
    i[0].ki.dwFlags = 8u | (ext ? 1u : 0u) | (up ? 2u : 0u);
    SendInput(1, i, 40);
  }
}
'@
$map = @{ enter = 0x1C, $false; esc = 0x01, $false; space = 0x39, $false; up = 0x48, $true; down = 0x50, $true; left = 0x4B, $true; right = 0x4D, $true
          w = 0x11, $false; a = 0x1E, $false; s = 0x1F, $false; d = 0x20, $false; e = 0x12, $false; f = 0x21, $false; tab = 0x0F, $false; tilde = 0x29, $false; k1 = 0x02, $false; k2 = 0x03, $false; k3 = 0x04, $false }
$p = Get-Process Homefront2_Release -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $p) { throw 'game window not found' }
$prev = [HfKey]::GetForegroundWindow()
[HfKey]::Focus($p.MainWindowHandle); Start-Sleep -Milliseconds 300
foreach ($k in $Keys) {
  if (-not $map.ContainsKey($k)) { throw "unknown key '$k'" }
  [HfKey]::Key($map[$k][0], $map[$k][1], $false); Start-Sleep -Milliseconds $HoldMs
  [HfKey]::Key($map[$k][0], $map[$k][1], $true); Start-Sleep -Milliseconds $GapMs
}
if ($prev -ne [IntPtr]::Zero) { [HfKey]::Focus($prev) }
"sent: $($Keys -join ' ')"
