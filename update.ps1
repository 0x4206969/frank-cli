# Local source updates. Never pull, publish, replace a running program or change session files.
[CmdletBinding()]
param([ValidateSet('Build','Status','Resolve','Rollback','Evaluate','Accept')][string]$Action = 'Build')
$ErrorActionPreference = 'Stop'
$out = Join-Path $PSScriptRoot 'out'
$root = Join-Path $out 'local'
$state = Join-Path $root 'active.json'
function Check-Directory($path) {
    $dir = [IO.Directory]::CreateDirectory($path)
    if ($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Unexpected junction: $path" }
}
function Check-Build($entry) {
    $id = $entry.id
    if ($id -cnotmatch '^(recovery|windows|[a-f0-9]{32})$') { throw 'Invalid build ID' }
    $parent = if ($id.Length -eq 32) { $root } else { $out }
    $dir = Join-Path $parent $id
    $exe = Join-Path $dir 'frank.exe'
    if (!(Test-Path -LiteralPath $exe)) { $exe = Join-Path $dir 'fhwin.exe' }
    foreach ($path in @($dir,$exe)) {
        if ((Get-Item -LiteralPath $path).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Unexpected link: $path" }
    }
    if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne $entry.sha256) { throw "Build changed: $exe" }
    return $exe
}
function Describe-Build($id,$exe) {
    return @{id=$id;sha256=(Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()}
}
# Measure each executable in alternating order; compare medians of three independent runs.
function Evaluate-Build($before,$after) {
    # Legacy clients hit MAX_PATH with nested SHA-256 object names. Keep the scratch home short.
    $benchHome = Join-Path $out 'bench'
    $runs = @()
    foreach ($round in 1..3) {
        foreach ($program in $before,$after) {
            $raw = & $program benchmark --json --home $benchHome
            if ($LASTEXITCODE) { throw "Benchmark failed ($program): $raw. No activation." }
            $runs += ($raw | ConvertFrom-Json)
        }
    }
    return Compare-Runs $runs
}
function Compare-Runs($runs) {
    if ($runs.Count -ne 6) { throw 'Expected three pairs of measurements.' }
    $names = @($runs[0].cases.PSObject.Properties.Name | Sort-Object)
    foreach ($run in $runs) {
        if (!$names.Count -or $run.suite -ne $runs[0].suite -or ($names -join ',') -ne (($run.cases.PSObject.Properties.Name | Sort-Object) -join ',')) {
            throw 'Incompatible benchmark suites.'
        }
    }
    $wins = 0
    $losses = 0
    $summary = foreach ($name in $names) {
        foreach ($run in $runs) {
            $median = $run.cases.$name.median_us
            if ($null -eq $median -or [long]$median -lt 0) { throw 'Invalid measurement.' }
        }
        $a = @(0,2,4 | ForEach-Object { [long]$runs[$_].cases.$name.median_us } | Sort-Object)[1]
        $b = @(1,3,5 | ForEach-Object { [long]$runs[$_].cases.$name.median_us } | Sort-Object)[1]
        $result = 'neutral'
        if ($b -gt 1.25*$a -and $b-$a -gt 250) { $losses++; $result='regression' }
        if ($b -lt 0.9*$a -and $a-$b -gt 50) { $wins++; $result='improved' }
        Write-Host "$name : $a -> $b us ($result)"
        @{name=$name;baseline_us=$a;candidate_us=$b;result=$result}
    }
    return @{runs=$runs;summary=$summary;eligible=($wins -gt 0 -and $losses -eq 0)}
}
function Publish-Json($path,$value) {
    $temp = Join-Path $root ([guid]::NewGuid().ToString('N') + '.tmp')
    [IO.File]::WriteAllText($temp, ($value | ConvertTo-Json -Depth 12))
    if (Test-Path -LiteralPath $path) { [IO.File]::Replace($temp,$path,"$temp.bak"); [IO.File]::Delete("$temp.bak") }
    else { [IO.File]::Move($temp,$path) }
}
$proposal = Join-Path $root 'proposal.json'
Check-Directory $out
Check-Directory $root
$lock = $null
Push-Location -LiteralPath $PSScriptRoot
try {
    if ($Action -in 'Build','Rollback','Evaluate','Accept') {
        $lock = [IO.File]::Open((Join-Path $root 'update.lock'),'OpenOrCreate','ReadWrite','None')
    }
    $current = $previous = $null
    if (Test-Path -LiteralPath $state) {
        $data = [IO.File]::ReadAllText($state) | ConvertFrom-Json
        $current = $data.active
        $previous = $data.previous
        if (!$current) { throw 'Invalid update record' }
    } else {
        foreach ($id in 'recovery','windows') {
            $path = Join-Path $out "$id\frank.exe"
            if (!(Test-Path -LiteralPath $path)) { $path = Join-Path $out "$id\fhwin.exe" }
            if (Test-Path -LiteralPath $path) { $current = Describe-Build $id $path; break }
        }
    }
    if ($Action -eq 'Accept') {
        if (!(Test-Path -LiteralPath $proposal)) { throw 'Evaluate a candidate first.' }
        $record = [IO.File]::ReadAllText($proposal) | ConvertFrom-Json
        if (!$current -or $record.baseline.id -ne $current.id -or $record.baseline.sha256 -ne $current.sha256 -or $record.eligible -ne $true) {
            throw 'No eligible proposal against the selected build.'
        }
        $null = Check-Build $current
        $next = $record.candidate
    } elseif ($Action -eq 'Rollback') {
        if (!$previous) { throw 'No previous build available' }
        $next = $previous
    } else {
        $exe = if ($current) { Check-Build $current }
        if ($Action -eq 'Resolve') { return $exe }
        if ($Action -eq 'Status') { Write-Host "Active: $exe`nPrevious: $($previous.id)"; return }
        if ($Action -eq 'Evaluate' -and !$exe) { throw 'Select a baseline build first.' }
        if (Test-Path -LiteralPath $proposal) { [IO.File]::Delete($proposal) }
        $id = [guid]::NewGuid().ToString('N')
        $dir = Join-Path $root $id
        New-Item -ItemType Directory -Path $dir | Out-Null
        Write-Host "Building and testing $dir"
        & "$PSScriptRoot\build.ps1" -LocalId $id | Out-Host
        $candidate = Join-Path $dir 'frank.exe'
        $version = & $candidate --version
        if ($LASTEXITCODE -or $version -notmatch '^frank \d+\.\d+\.\d+(-rc\.[1-9]\d*)?$') { throw 'Startup check failed.' }
        $next = Describe-Build $id $candidate
        if ($Action -eq 'Evaluate') {
            $report = Evaluate-Build $exe $candidate
            $report.baseline = $current
            $report.candidate = $next
            $report.time = [datetime]::UtcNow.ToString('o')
            $path = Join-Path $dir 'comparison.json'
            Publish-Json $path $report
            Write-Host "Evidence: $path"
            if ($report.eligible) {
                Publish-Json $proposal $report
                Write-Host 'Candidate eligible for /update accept after review. No switch made.'
            } else { Write-Host 'No qualifying improvement or a regression. No switch made. Review /diff or /undo.' }
            return
        }
    }
    $exe = Check-Build $next
    Publish-Json $state @{active=$next;previous=$current}
    if (Test-Path -LiteralPath $proposal) { [IO.File]::Delete($proposal) }
    Write-Host "Selected $exe`nSHA256 $($next.sha256)"
} finally {
    if ($lock) { $lock.Dispose() }
    Pop-Location
}
