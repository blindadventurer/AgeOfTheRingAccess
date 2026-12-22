# Builds AotRAccess-Setup.exe, the installer players and testers run. It holds no mod files (it
# downloads the newest release from GitHub). make_release.ps1 builds it with every release and
# names it in the zip's setup.txt, so older installers update themselves to it.
# Raise kSetupVersion in setup.cpp whenever the installer changes: that is what they compare.
# Usage: tools\installer\build-setup.ps1 -OutExe <path> [-AsInvoker] [-Source <setup.cpp>]
param(
    [Parameter(Mandatory = $true)][string]$OutExe,
    # Test builds only: no administrator request, so tests run without the UAC window.
    [switch]$AsInvoker,
    # Test builds only: another copy of setup.cpp (a newer installer, for the self-update).
    [string]$Source
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$cpp = if ($Source) { [IO.Path]::GetFullPath($Source) } else { "$here\setup.cpp" }
# A work folder for each source and level, so two builds can run at the same time.
$work = Join-Path (Split-Path (Split-Path $here)) "build\setup\$([IO.Path]::GetFileNameWithoutExtension($cpp))$(if ($AsInvoker) { '-test' })"
New-Item -ItemType Directory -Force $work | Out-Null
$OutExe = [IO.Path]::GetFullPath($OutExe)
New-Item -ItemType Directory -Force (Split-Path $OutExe) | Out-Null

# Version resource from the installer's own version (kSetupVersion in setup.cpp).
$m = Select-String -Path $cpp -Pattern 'kSetupVersion\[\] = L"([0-9.]+)"'
if (-not $m) { throw 'kSetupVersion not found in setup.cpp' }
$Version = $m.Matches[0].Groups[1].Value
$nums = @($Version -split '\.' | Where-Object { $_ -ne '' })
while ($nums.Count -lt 4) { $nums += '0' }
$v = ($nums[0..3] -join ',')
$rc = @(
    '#include <winver.h>', '',
    "VS_VERSION_INFO VERSIONINFO FILEVERSION $v PRODUCTVERSION $v",
    'BEGIN', ' BLOCK "StringFileInfo"', ' BEGIN', '  BLOCK "040904B0"', '  BEGIN',
    '   VALUE "FileDescription", "AotR Access setup"',
    '   VALUE "ProductName", "AotR Access"',
    "   VALUE `"FileVersion`", `"$Version`"",
    "   VALUE `"ProductVersion`", `"$Version`"",
    '   VALUE "LegalCopyright", "MIT licence, AgeOfTheRingAccess contributors"',
    "   VALUE `"OriginalFilename`", `"$(Split-Path $OutExe -Leaf)`"",
    '  END', ' END', ' BLOCK "VarFileInfo"', ' BEGIN', '  VALUE "Translation", 0x409, 1200', ' END', 'END')
[IO.File]::WriteAllText("$work\setup.rc", ($rc -join "`r`n"), (New-Object Text.ASCIIEncoding))

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio C++ build tools not found' }
# 64-bit, though the game is 32-bit: a 32-bit process would see System32 (tar.exe) redirected.
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$env:PATH = "$(Split-Path $vswhere);$env:PATH"  # vcvars calls vswhere by bare name
$level = if ($AsInvoker) { 'asInvoker' } else { 'requireAdministrator' }
$cmd = "`"$vcvars`" >nul && rc /nologo /fo `"$work\setup.res`" `"$work\setup.rc`" && " +
       "cl /nologo /std:c++17 /O2 /MT /EHsc /utf-8 /W3 `"$cpp`" `"$work\setup.res`" " +
       "/Fo`"$work\\`" /Fe`"$OutExe`" /link /SUBSYSTEM:WINDOWS " +
       "user32.lib shell32.lib ole32.lib advapi32.lib comctl32.lib winhttp.lib bcrypt.lib " +
       "/MANIFEST:EMBED /MANIFESTUAC:`"level='$level' uiAccess='false'`""
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "setup build failed ($LASTEXITCODE)" }
Write-Host "Built $OutExe (installer $Version)"
