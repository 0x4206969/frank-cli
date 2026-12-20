# Real launcher, updater and installer; substitute only the nested build to avoid recursive CTest.
param([string]$Exe)
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('fhwin update ' + [guid]::NewGuid().ToString('N'))
$src = Split-Path $PSScriptRoot
$legacy = Join-Path $root 'out\recovery'
[void][IO.Directory]::CreateDirectory($legacy)
function Must-Fail([scriptblock]$operation) {
    try { & $operation } catch { return }
    throw 'Expected failure'
}
try {
    Copy-Item -LiteralPath $Exe -Destination "$legacy\fhwin.exe"
    foreach ($file in 'update.ps1','install.ps1','parallel.ps1','README.md') { Copy-Item "$src\$file" $root }
    $updater = Join-Path $root 'update.ps1'
    # Dot-source in a child scope so fixture paths cannot be replaced by update.ps1's locals.
    & {
        . $updater Status
        $a = @{suite=1;cases=@{speed=@{median_us=500};io=@{median_us=1000}}} | ConvertTo-Json -Depth 6 | ConvertFrom-Json
        $b = @{suite=1;cases=@{speed=@{median_us=200};io=@{median_us=1000}}} | ConvertTo-Json -Depth 6 | ConvertFrom-Json
        if (!(Compare-Runs @($a,$b,$a,$b,$a,$b)).eligible) { throw 'Missed improvement.' }
        $b.cases.io.median_us = 1500
        if ((Compare-Runs @($a,$b,$a,$b,$a,$b)).eligible) { throw 'Regression accepted.' }
        if ((Compare-Runs @($a,$a,$a,$a,$a,$a)).eligible) { throw 'Noise accepted.' }
    }
    $env:FHWIN_HOME = Join-Path $root 'data'
    $env:TEST_EXE = $Exe
    Set-Content "$root\build.ps1" -Encoding ascii -Value 'throw "fixture failure"'
    Must-Fail { & $updater Build }
    if ((& $updater Resolve) -ne "$legacy\fhwin.exe") { throw 'Failed build was selected.' }
    Set-Content "$root\build.ps1" -Encoding ascii -Value 'param($LocalId) Copy-Item $env:TEST_EXE "$PSScriptRoot\out\local\$LocalId\fhwin.exe"'
    & $updater Build
    $selected = & $updater Resolve
    if ($selected -eq "$legacy\fhwin.exe" -or !(Test-Path $selected)) { throw 'New build not selected.' }
    Must-Fail { & $updater Accept }
    & $updater Rollback
    if ((& $updater Resolve) -ne "$legacy\fhwin.exe") { throw 'Rollback failed.' }
    & $updater Rollback
    [IO.File]::AppendAllText($selected,'corrupt')
    Must-Fail { & $updater Resolve }
    & $updater Rollback
    if ((& $updater Resolve) -ne "$legacy\fhwin.exe") { throw 'Cannot recover from corrupted build.' }
    Copy-Item -LiteralPath $Exe -Destination "$root\fhwin.exe"
    Copy-Item "$src\src\prompts\Microsoft-FreeHand-LICENSE.txt" $root
    Set-Content "$root\nlohmann-json-LICENSE.txt" -Encoding ascii -Value 'fixture'
    $dest = Join-Path $root 'install'
    & "$root\install.ps1" -Destination $dest
    $initial = (Get-Content -Raw "$dest\selected.json" | ConvertFrom-Json).active.id
    & "$root\install.ps1" -Destination $dest
    & "$root\install.ps1" -Destination $dest -Rollback
    if ((Get-Content -Raw "$dest\selected.json" | ConvertFrom-Json).active.id -ne $initial) { throw 'Installer rollback failed.' }
    if ((& "$dest\fhwin.ps1" --version) -notmatch '^fhwin ') { throw 'Launcher failed.' }
} finally { Remove-Item -LiteralPath $root -Force -Recurse }
