[CmdletBinding()]
param(
    [ValidateSet('windows', 'debug', 'continuity', 'context', 'paper')][string]$Preset = 'windows',
    [ValidateRange(1, 64)][int]$Jobs = 4,
    [switch]$SkipTests,
    [switch]$Package
)
$ErrorActionPreference = 'Stop'
Push-Location -LiteralPath $PSScriptRoot
try {
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue) -or $env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
        $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio Build Tools with Desktop development with C++.' }
        $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $vs) { throw 'No x64 MSVC installation found.' }
        $vcpkgRoot = $env:VCPKG_ROOT
        & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
        if ($vcpkgRoot) { $env:VCPKG_ROOT = $vcpkgRoot }
    }
    if (-not $env:VCPKG_ROOT) { $env:VCPKG_ROOT = Join-Path $env:VSINSTALLDIR 'VC\vcpkg' }
    if (-not (Test-Path -LiteralPath (Join-Path $env:VCPKG_ROOT 'scripts\buildsystems\vcpkg.cmake'))) {
        throw 'Install vcpkg and set VCPKG_ROOT to its root folder.'
    }
    $testing = if ($SkipTests) { 'OFF' } else { 'ON' }
    cmake --preset $Preset "-DBUILD_TESTING=$testing"
    if ($LASTEXITCODE) { throw 'CMake configure failed.' }
    cmake --build --preset $Preset --parallel $Jobs
    if ($LASTEXITCODE) { throw 'Build failed.' }
    if (-not $SkipTests) {
        ctest --preset $Preset --output-on-failure
        if ($LASTEXITCODE) { throw 'Tests failed.' }
    }
    if ($Package) {
        if ($Preset -ne 'windows') { throw 'Package the release preset only.' }
        cpack --config "out/$Preset/CPackConfig.cmake" -B "out/$Preset"
        if ($LASTEXITCODE) { throw 'Packaging failed.' }
    }
}
finally {
    Pop-Location
}
