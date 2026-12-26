# Real launcher, updater and installer; substitute only the nested build to avoid recursive CTest.
param([string]$Exe)
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ('frank update ' + [guid]::NewGuid().ToString('N'))
$src = Split-Path $PSScriptRoot
$legacy = Join-Path $root 'out\recovery'
[void][IO.Directory]::CreateDirectory($legacy)
function Must-Fail([scriptblock]$operation) {
    try { & $operation } catch { return }
    throw 'Expected failure'
}
try {
    Copy-Item -LiteralPath $Exe -Destination "$legacy\fhwin.exe"
    foreach ($file in 'update.ps1','start.ps1','install.ps1','parallel.ps1','README.md','CHANGELOG.md','LICENSE','NOTICE.md') { Copy-Item "$src\$file" $root }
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
    # Resolve data directories in a private fixture; no real sessions or login required.
    $before = $env:LOCALAPPDATA
    try {
        $env:FRANK_HOME = $null
        $env:FHWIN_HOME = $null
        $env:LOCALAPPDATA = (New-Item -ItemType Directory -Path "$root\fresh").FullName
        function Check-Home($expected) {
            $actual = (& $Exe doctor --json | ConvertFrom-Json).home
            if ($LASTEXITCODE -ne 0 -or [IO.Path]::GetFullPath($actual) -ne $expected) { throw "Unexpected home: $actual (wanted $expected)" }
        }
        Check-Home "$root\fresh\FrankCLI"
        $env:LOCALAPPDATA = (New-Item -ItemType Directory -Path "$root\upgrade").FullName
        [void][IO.Directory]::CreateDirectory("$root\upgrade\FreeHandCpp")
        Check-Home "$root\upgrade\FreeHandCpp"
        $env:FHWIN_HOME = "$root\older override"
        Check-Home $env:FHWIN_HOME
        $env:FRANK_HOME = "$root\current override"
        Check-Home $env:FRANK_HOME
    } finally { $env:LOCALAPPDATA = $before; $env:FRANK_HOME = $null }
    $env:FHWIN_HOME = Join-Path $root 'data'
    $env:TEST_EXE = $Exe
    Set-Content "$root\build.ps1" -Encoding ascii -Value 'throw "fixture failure"'
    Must-Fail { & $updater Build }
    if ((& $updater Resolve) -ne "$legacy\fhwin.exe") { throw 'Failed build was selected.' }
    Set-Content "$root\build.ps1" -Encoding ascii -Value 'param($LocalId) Copy-Item $env:TEST_EXE "$PSScriptRoot\out\local\$LocalId\frank.exe"'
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
    Copy-Item -LiteralPath $Exe -Destination "$root\frank.exe"
    Copy-Item "$src\src\prompts\Microsoft-FreeHand-LICENSE.txt" $root
    Copy-Item "$src\src\prompts\pi-mono-LICENSE.txt" $root
    foreach ($folder in 'assets','docs','research','tests') { [void][IO.Directory]::CreateDirectory("$root\$folder") }
    Copy-Item "$src\docs\guide.md" "$root\docs"
    Set-Content "$root\nlohmann-json-LICENSE.txt" -Encoding ascii -Value 'fixture'
    $dest = Join-Path $root 'install'
    & "$root\install.ps1" -Destination $dest
    $initial = (Get-Content -Raw "$dest\selected.json" | ConvertFrom-Json).active.id
    if (!(Test-Path "$dest\versions\$initial\docs\guide.md")) { throw 'Missing installed user guide.' }
    & "$root\install.ps1" -Destination $dest
    & "$root\install.ps1" -Destination $dest -Rollback
    if ((Get-Content -Raw "$dest\selected.json" | ConvertFrom-Json).active.id -ne $initial) { throw 'Installer rollback failed.' }
    if ((& "$dest\frank.ps1" --version) -notmatch '^frank ') { throw 'Launcher failed.' }

    # Exercise the source launcher without an interactive terminal or provider.
    # Substitute a probe for the selected command, using the real offline doctor.
    Set-Content -LiteralPath $updater -Encoding ascii -Value @'
if ($args[0] -ne 'Resolve') { throw 'Expected a local build lookup.' }
Join-Path $PSScriptRoot 'probe.ps1'
'@
    Set-Content -LiteralPath "$root\probe.ps1" -Encoding ascii -Value @'
if ($args[0] -ne '--persistent') { throw 'Missing project persistence.' }
& $env:TEST_EXE doctor --json
'@
    $launcher = Join-Path $root 'start.ps1'
    $first = [IO.Directory]::CreateDirectory((Join-Path $root 'project one'))
    $second = [IO.Directory]::CreateDirectory((Join-Path $root 'project [two]'))
    Push-Location -LiteralPath $first.FullName
    try {
        $here = & $launcher | ConvertFrom-Json
        $there = & $launcher -Project '..\project [two]' | ConvertFrom-Json
        if ($here.cwd -ne (& $Exe doctor --json | ConvertFrom-Json).cwd -or
            $there.cwd -eq $here.cwd -or (Split-Path -Leaf $there.cwd) -ne $second.Name -or
            $there.trusted -or (Get-Location).Path -ne $first.FullName) { throw 'Incorrect project selection.' }
        Must-Fail { & $launcher -Project 'missing' }
        Must-Fail { & $launcher -Project $launcher }
    } finally { Pop-Location }
} finally { Remove-Item -LiteralPath $root -Force -Recurse }
