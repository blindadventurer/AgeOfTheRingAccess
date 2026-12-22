# Builds the mod with the MSVC x86 toolset:
#   build\AotRAccess.asi      the loader (src\loader + log.cpp, memory.cpp): stays in the game
#   build\AotRAccessCore.dll  the core (src\*.cpp): swapped while the game runs (hot reload)
# -Release leaves the development server out of the core (no socket, no fake keys).
# -CoreOnly skips the loader (deploy.ps1 while the game runs).
param([switch]$Release, [switch]$CoreOnly)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio C++ build tools not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars32.bat'
$env:PATH = "$(Split-Path $vswhere);$env:PATH"  # vcvars calls vswhere by bare name
New-Item -ItemType Directory -Force "$root\build\core", "$root\build\loader" | Out-Null
# /MP4: four files at a time, so a build stays short and leaves the running game its processor.
$common = "/nologo /MP4 /std:c++17 /O2 /MT /EHsc /utf-8 /W3 /I`"$root\lib\prism\include`""

function Quote($files) { ($files | ForEach-Object { "`"$($_.FullName)`"" }) -join ' ' }

$coreSources = Quote (Get-ChildItem "$root\src\*.cpp")
$dev = if ($Release) { '' } else { '/DAOTR_DEV' }
$cmd = "`"$vcvars`" >nul && cl $common $dev /FI`"$root\src\devkeys.h`" /LD $coreSources " +
       "/Fo`"$root\build\core\\`" /Fe`"$root\build\AotRAccessCore.dll`" /link /DLL user32.lib version.lib shell32.lib ws2_32.lib"
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "core build failed ($LASTEXITCODE)" }
Write-Host "Built $root\build\AotRAccessCore.dll$(if ($Release) { ' (release)' } else { ' (dev server on)' })"

if (-not $CoreOnly) {
    $loaderSources = Quote ((Get-ChildItem "$root\src\loader\*.cpp") + (Get-Item "$root\src\log.cpp", "$root\src\memory.cpp"))
    $cmd = "`"$vcvars`" >nul && cl $common /LD $loaderSources " +
           "/Fo`"$root\build\loader\\`" /Fe`"$root\build\AotRAccess.asi`" /link /DLL user32.lib version.lib shell32.lib"
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "loader build failed ($LASTEXITCODE)" }
    Write-Host "Built $root\build\AotRAccess.asi"
}
