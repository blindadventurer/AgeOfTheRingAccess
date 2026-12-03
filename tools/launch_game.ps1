# Starts Age of the Ring through its launcher with no help from the player, or closes it.
#   tools\launch_game.ps1 start    launcher -> LAUNCH GAME -> game.dat -> the mod's dev server answers
#   tools\launch_game.ps1 stop     closes the game (game.dat) and the launcher
#   tools\launch_game.ps1 status   what runs now
# Why (player 2026-12-03): the game starts properly only through AotR_Launcher.exe; Claude starts it
# alone while the player is away (ЦЕЛИ.txt). What was learnt that morning:
# - open_application (computer-use) opened a new launcher each time (three windows): one launcher only;
# - Unigram took the foreground: the window comes forward by SetForegroundWindow after an Alt tap;
# - the launcher scans its files for ~2.5 min after it starts ("Delete: ...", "Replace: game.dat" in
#   app.log are a report, nothing is removed); the scan ends with "AOTR requires patching";
# - the launcher exposes no UI Automation elements: the button is clicked by its place in the window.
param([ValidateSet('start', 'stop', 'status')][string]$Action = 'status', [int]$Tries = 3)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$launcherExe = 'F:\games\AgeoftheRing\AotR_Launcher.exe'
$appLog = "$env:APPDATA\Age of the Ring\Launcher Files\app.log"
$gameNames = @('game.dat', 'game', 'lotrbfme2ep1')

Add-Type @"
using System; using System.Runtime.InteropServices;
public static class LG {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint x, uint y, uint d, UIntPtr e);
  [DllImport("user32.dll")] public static extern void keybd_event(byte k, byte s, uint f, UIntPtr e);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[LG]::SetProcessDPIAware() | Out-Null

function Say($t) { Write-Host "$(Get-Date -Format HH:mm:ss) $t" }
function GameProc { Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -in $gameNames } }
function Launchers { @(Get-Process AotR_Launcher -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Sort-Object StartTime) }
function DevPing {
    $out = & python -I "$root\tools\dev.py" ping 2>$null
    if ($LASTEXITCODE -eq 0 -and $out) { return ($out -join ' ') }
    return $null
}
function Front($h) {
    [LG]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [LG]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
    [LG]::ShowWindow($h, 9) | Out-Null
    [LG]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 400
    return [LG]::GetForegroundWindow() -eq $h
}

if ($Action -eq 'status') {
    $g = GameProc
    Say "game: $(if ($g) { ($g | ForEach-Object { "$($_.Name) $($_.Id)" }) -join ', ' } else { 'not running' })"
    Say "launchers with a window: $((Launchers).Count)"
    Say "dev server: $(DevPing)"
    exit 0
}

if ($Action -eq 'stop') {
    # The game and the launcher run elevated: a normal process may not end them ("access denied",
    # 2026-12-03 11:35); taskkill runs elevated (UAC elevates without a prompt here).
    $names = @('game.dat', 'lotrbfme2ep1.exe', 'AotR_Launcher.exe')
    $args = @('/F') + ($names | ForEach-Object { '/IM'; $_ })
    Start-Process taskkill -Verb RunAs -WindowStyle Hidden -Wait -ArgumentList $args
    Start-Sleep 2
    $left = @(GameProc) + @(Get-Process AotR_Launcher -ErrorAction SilentlyContinue)
    Say "stopped$(if ($left) { '; still running: ' + (($left | ForEach-Object Name) -join ', ') })"
    exit $(if ($left) { 1 } else { 0 })
}

# start
if (GameProc) {
    Say "the game runs already: $((GameProc | ForEach-Object Name) -join ', '); dev server: $(DevPing)"
    exit 0
}
for ($try = 1; $try -le $Tries; $try++) {
    Say "try $try"
    # One launcher: the oldest window stays, the others go.
    $ls = Launchers
    if ($ls.Count -gt 1) { $ls | Select-Object -Skip 1 | ForEach-Object { Say "closing an extra launcher $($_.Id)"; Stop-Process -Id $_.Id -Force } }
    $fresh = $false
    if ((Launchers).Count -eq 0) {
        Say "starting the launcher"
        Start-Process -FilePath $launcherExe -WorkingDirectory (Split-Path $launcherExe)
        $fresh = $true
    }
    $deadline = (Get-Date).AddSeconds(60)
    while ((Launchers).Count -eq 0 -and (Get-Date) -lt $deadline) { Start-Sleep 1 }
    $l = (Launchers)[0]
    if (-not $l) { Say "STEP launcher: no launcher window in 60 s"; continue }
    # The file scan: from the launcher's start to "AOTR requires patching" / "is up to date" (4 min at most).
    $since = $l.StartTime
    $deadline = (Get-Date).AddMinutes(4)
    $scanned = $false
    while ((Get-Date) -lt $deadline) {
        $tail = Get-Content $appLog -Tail 60 -ErrorAction SilentlyContinue
        foreach ($line in $tail) {
            if ($line -match '^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d).*AOTR (requires patching|is up to date)') {
                if ([datetime]::ParseExact($Matches[1], 'yyyy-MM-dd HH:mm:ss', $null) -ge $since.AddSeconds(-1)) { $scanned = $true }
            }
        }
        if ($scanned) { break }
        Start-Sleep 3
    }
    Say "launcher scan $(if ($scanned) { 'done' } else { 'not seen in app.log, going on' })"
    Start-Sleep 2
    if (-not (Front $l.MainWindowHandle)) { Say "the launcher did not come forward, trying again"; Front $l.MainWindowHandle | Out-Null }
    # LAUNCH GAME: lower left of the window (screenshot 2026-12-03: window 274..1182 x 104..700 in a
    # 1456x819 frame, button centre 430, 612 -> 17 % across, 85 % down).
    $r = New-Object LG+RECT
    [LG]::GetWindowRect($l.MainWindowHandle, [ref]$r) | Out-Null
    $x = [int]($r.L + 0.172 * ($r.R - $r.L)); $y = [int]($r.T + 0.852 * ($r.B - $r.T))
    Say "window $($r.L),$($r.T)-$($r.R),$($r.B); clicking LAUNCH GAME at $x,$y"
    # The launcher runs elevated: the click comes from an elevated helper (UIPI drops a normal process's input).
    $clickLog = "$env:TEMP\aotr-launch-click.txt"
    Remove-Item $clickLog -ErrorAction SilentlyContinue
    Start-Process powershell -Verb RunAs -WindowStyle Hidden -Wait -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File',
        "`"$PSScriptRoot\launch_click.ps1`"", '-Hwnd', [long]$l.MainWindowHandle, '-X', $x, '-Y', $y, '-Log', "`"$clickLog`"")
    Say "helper: $(Get-Content $clickLog -ErrorAction SilentlyContinue)"
    $deadline = (Get-Date).AddSeconds(45)
    while (-not (GameProc) -and (Get-Date) -lt $deadline) { Start-Sleep 1 }
    if (-not (GameProc)) { Say "STEP click: no game process 45 s after the click"; continue }
    Say "game process: $((GameProc | ForEach-Object { "$($_.Name) $($_.Id)" }) -join ', ')"
    $deadline = (Get-Date).AddSeconds(150)
    $ping = $null
    while (-not ($ping = DevPing) -and (Get-Date) -lt $deadline) { Start-Sleep 3 }
    if ($ping) { Say "dev server: $ping"; exit 0 }
    Say "STEP dev: the game runs, the dev server did not answer in 150 s"
    exit 3
}
Say "FAILED after $Tries tries"
exit 1
