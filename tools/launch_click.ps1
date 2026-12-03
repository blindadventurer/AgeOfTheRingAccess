# Clicks a point of the launcher's window: run elevated by tools\launch_game.ps1.
# Why (2026-12-03): AotR_Launcher.exe runs elevated (its path and command line are hidden from a normal
# process; UAC here elevates without a prompt, ConsentPromptBehaviorAdmin 0), so Windows drops the mouse
# and keys a normal process sends it (UIPI): the cursor moved, the button lit, nothing happened.
param([long]$Hwnd, [int]$X, [int]$Y, [string]$Log)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class LC {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint x, uint y, uint d, UIntPtr e);
  [DllImport("user32.dll")] public static extern void keybd_event(byte k, byte s, uint f, UIntPtr e);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[LC]::SetProcessDPIAware() | Out-Null
$h = [IntPtr]$Hwnd
[LC]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [LC]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
[LC]::ShowWindow($h, 9) | Out-Null
[LC]::SetForegroundWindow($h) | Out-Null
Start-Sleep -Milliseconds 500
[LC]::SetCursorPos($X, $Y) | Out-Null
Start-Sleep -Milliseconds 200
[LC]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 90; [LC]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero)
if ($Log) { "clicked $X,$Y $(Get-Date -Format HH:mm:ss)" | Out-File -FilePath $Log -Encoding utf8 }
