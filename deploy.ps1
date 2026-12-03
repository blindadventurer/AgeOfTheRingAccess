# Builds the mod and copies it into the game.
# The game closed: everything. The game running: the data files and the core only (hot reload: the
# loader notices the new AotRAccessCore.dll within 2 s and swaps it in, the game goes on); the
# loader, winmm.dll and prism.dll stay, and a changed loader is reported as needing a restart.
# Game folder changes are listed in NOTEBOOK.md.
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$game = 'F:\games\AgeoftheRing\rotwk'
$data = "$game\scripts\AotRAccess"

$running = Get-Process -ErrorAction SilentlyContinue | Where-Object {
    $_.Name -in @('game.dat', 'game', 'lotrbfme2ep1') }

if ($running) {
    # The loader cannot change in a running game: build the core alone, and say when the loader's
    # sources are newer than the deployed loader (a restart is needed for them).
    & "$root\build.ps1" -CoreOnly
    $asi = Get-Item "$game\scripts\AotRAccess.asi"
    $newer = Get-ChildItem "$root\src\loader\*", "$root\src\loader_api.h", "$root\src\log.cpp", "$root\src\memory.cpp" |
        Where-Object { $_.LastWriteTime -gt $asi.LastWriteTime }
    if ($newer) { Write-Host "Loader sources changed since the deployed loader: $($newer.Name -join ', '). Restart the game after a full deploy." }
} else {
    & "$root\build.ps1"
}

$files = @(
    @{ From = "$root\vendor\ual-9.7.4\dinput8.dll"; To = "$game\winmm.dll"; Loader = $true },
    @{ From = "$root\build\AotRAccess.asi";         To = "$game\scripts\AotRAccess.asi"; Loader = $true },
    @{ From = "$root\lib\prism-x86\prism.dll";      To = "$data\prism.dll"; Loader = $true },
    @{ From = "$root\data\labels.ini";              To = "$data\labels.ini" },
    @{ From = "$root\data\guides.ini";              To = "$data\guides.ini" },
    @{ From = "$root\data\guides-auto.ini";         To = "$data\guides-auto.ini" },
    @{ From = "$root\data\stealth.ini";             To = "$data\stealth.ini" },
    @{ From = "$root\data\nocatch.ini";             To = "$data\nocatch.ini" },
    @{ From = "$root\data\assist.ini";              To = "$data\assist.ini" },
    @{ From = "$root\data\maptext.txt";             To = "$data\maptext.txt" },
    @{ From = "$root\data\roads.txt";               To = "$data\roads.txt" },
    @{ From = "$root\data\gates.txt";               To = "$data\gates.txt" },
    @{ From = "$root\data\objscripts.txt";          To = "$data\objscripts.txt" },
    @{ From = "$root\data\naval.txt";              To = "$data\naval.txt" },
    @{ From = "$root\data\protect.txt";            To = "$data\protect.txt" },
    @{ From = "$root\lib\prism\third-party\prism\mpl-2.0.txt"; To = "$data\third-party\prism\mpl-2.0.txt" },
    @{ From = "$root\lib\prism\third-party\prism\NOTICE";      To = "$data\third-party\prism\NOTICE" },
    # last: its new write time starts the hot reload, after the data it reads is in place
    @{ From = "$root\build\AotRAccessCore.dll";     To = "$data\AotRAccessCore.dll" }
)
New-Item -ItemType Directory -Force "$data\third-party\prism" | Out-Null
foreach ($f in $files) {
    $same = (Test-Path $f.To) -and ((Get-FileHash $f.From).Hash -eq (Get-FileHash $f.To).Hash)
    if ($running -and $f.Loader) { continue }
    if ((Test-Path $f.To) -and ($f.To -like '*\winmm.dll') -and -not $same) {
        throw "$($f.To) exists and is not our loader. Not overwriting."
    }
    Copy-Item $f.From $f.To -Force
    Write-Host "Copied $($f.From) -> $($f.To)"
}
if ($running) { Write-Host 'Game running: core copied, the loader reloads it within a few seconds.' }
