[CmdletBinding()]
param(
    [ValidateSet('windows', 'debug', 'continuity', 'context', 'paper', 'recovery')][string]$Preset = 'windows',
    [ValidateRange(1, 64)][int]$Jobs = 4,
    [switch]$SkipTests,
    [switch]$Package,
    [ValidatePattern('^[0-9a-f]{32}$')][string]$LocalId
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
    $dir = "out/$Preset"
    $configure = @('--preset',$Preset,"-DBUILD_TESTING=$testing")
    if ($LocalId) {
        if ($SkipTests -or $Package -or $Preset -ne 'windows') { throw 'Local updates require a tested release build.' }
        $dir = "out/local/$LocalId"
        $configure += @('-B',$dir)
        $deps = "$PSScriptRoot/out/windows/vcpkg_installed"
        if ((Test-Path "$deps/x64-windows-static/share/catch2") -and (Test-Path "$deps/x64-windows-static/share/nlohmann_json")) {
            $configure += @("-DVCPKG_INSTALLED_DIR=$deps",'-DVCPKG_MANIFEST_INSTALL=OFF')
        }
    }
    cmake @configure
    if ($LASTEXITCODE) { throw 'CMake configure failed.' }
    cmake --build $dir --parallel $Jobs
    if ($LASTEXITCODE) { throw 'Build failed.' }
    if (-not $SkipTests) {
        ctest --test-dir $dir --no-tests=error --output-on-failure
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
