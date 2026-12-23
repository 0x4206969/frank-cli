#requires -Version 5.1
[CmdletBinding()]
param(
    [Alias('Fhwin')][string]$Frank,
    [Parameter(Mandatory)][ValidateCount(2,4)][string[]]$Tasks,
    [switch]$AllowHostExec,
    [ValidateRange(0,1000)][decimal]$TotalBudgetUsd = 0,
    [ValidateRange(1,1000)][int]$MaxTurns = 8,
    [ValidateRange(1,86400)][int]$DeadlineSeconds = 900
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($env:FHWIN_WORKER) { throw 'Nested worker runs are disabled.' }
if (-not $AllowHostExec) { throw 'Workers run host commands. Review the tasks and opt in with -AllowHostExec.' }
if (!$Frank) {
    if (Test-Path -LiteralPath "$PSScriptRoot\frank.exe") { $Frank = "$PSScriptRoot\frank.exe" }
    else { $Frank = & "$PSScriptRoot\update.ps1" Resolve }
}
$budgetFlag = ''
if ($TotalBudgetUsd) {
    $perWorker = ($TotalBudgetUsd / $Tasks.Count).ToString([Globalization.CultureInfo]::InvariantCulture)
    $budgetFlag = " --max-cost $perWorker"
}
if ($Frank -notmatch '^(?:[A-Za-z]:[\\/]|\\\\[^\\/]+[\\/][^\\/]+[\\/])') {
    throw 'Supply an absolute path to frank.exe.'
}
$exe = Get-Item -LiteralPath $Frank
if ($exe.PSIsContainer -or $exe.Name -ine 'frank.exe') { throw 'Invalid executable.' }
foreach ($task in $Tasks) {
    if ([string]::IsNullOrWhiteSpace($task)) { throw 'Tasks must be nonempty.' }
}
$git = (Get-Command git.exe -CommandType Application | Select-Object -First 1).Source
$killer = Join-Path ([Environment]::SystemDirectory) 'taskkill.exe'
$cwd = (Get-Location -PSProvider FileSystem).ProviderPath
$utf8 = New-Object System.Text.UTF8Encoding($false)
$workers = @()
$trees = @()
$active = New-Object System.Collections.ArrayList
Write-Warning 'Workers have unrestricted host execution. Worktrees do not sandbox commands or protect credentials.'
Write-Host "Starting $($Tasks.Count) workers at HEAD, $MaxTurns requests each, $DeadlineSeconds second group deadline."
$timer = [Diagnostics.Stopwatch]::StartNew()

function Assert-Deadline {
    if ($timer.Elapsed.TotalSeconds -ge $DeadlineSeconds) { throw 'Deadline exceeded.' }
}
function Start-Child($file, $arguments, $directory, $capture) {
    Assert-Deadline
    $p = New-Object Diagnostics.Process
    $s = $p.StartInfo
    $s.FileName = $file
    $s.Arguments = $arguments
    $s.WorkingDirectory = $directory
    $s.UseShellExecute = $false
    $s.CreateNoWindow = $true
    $s.RedirectStandardInput = $true
    $s.RedirectStandardOutput = $true
    $s.RedirectStandardError = $true
    $s.StandardOutputEncoding = $utf8
    $s.EnvironmentVariables.Remove('FREEHAND_SESSION')
    $s.EnvironmentVariables['FHWIN_WORKER'] = '1'
    $s.EnvironmentVariables['GIT_TERMINAL_PROMPT'] = '0'
    if (-not $p.Start()) { throw 'Process launch failed.' }
    [void]$active.Add($p)
    $errDrain = $p.StandardError.BaseStream.CopyToAsync([IO.Stream]::Null)
    if ($capture) { $outDrain = $p.StandardOutput.ReadToEndAsync() }
    else { $outDrain = $p.StandardOutput.BaseStream.CopyToAsync([IO.Stream]::Null) }
    [pscustomobject]@{ Process=$p; Out=$outDrain; Err=$errDrain; InputTask=$null; Closed=$false }
}
function Invoke-RepoGit($directory, $arguments) {
    $job = Start-Child $git $arguments $directory $true
    $job.Process.StandardInput.Close()
    while (-not ($job.Process.HasExited -and $job.Out.IsCompleted -and $job.Err.IsCompleted)) {
        Assert-Deadline
        Start-Sleep -Milliseconds 50
    }
    if ($job.Process.ExitCode -ne 0 -or $job.Out.IsFaulted -or $job.Err.IsFaulted) {
        throw 'Git operation failed.'
    }
    return $job.Out.Result
}
function Format-SafePath([string]$path) {
    return [regex]::Replace($path, '[^a-zA-Z0-9._/\\: -]', {
        param($m)
        '\u{0:X4}' -f [int][char]$m.Value
    })
}
try {
    $commit = (Invoke-RepoGit $cwd 'rev-parse --verify HEAD^{commit}').Trim()
    if ($commit -notmatch '^(?:[0-9a-f]{40}|[0-9a-f]{64})$') { throw 'Invalid commit.' }
    $root = [IO.Path]::GetFullPath((Invoke-RepoGit $cwd 'rev-parse --show-toplevel').TrimEnd("`r","`n"))
    Write-Host "Base commit: $commit (uncommitted changes excluded)"
    $base = Join-Path ([IO.Path]::GetTempPath()) ('frank-' + [guid]::NewGuid().ToString('N'))
    foreach ($dir in @($cwd,$root)) {
        if ($base.StartsWith($dir.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw 'Temporary directory is inside the working directory or repository.'
        }
    }
    [void][IO.Directory]::CreateDirectory($base)
    for ($i = 0; $i -lt $Tasks.Count; $i++) {
        $tree = Join-Path $base ('worker-' + ($i + 1))
        Write-Host ('Worker {0}: {1}' -f ($i + 1), (Format-SafePath $tree))
        [void](Invoke-RepoGit $cwd ('worktree add --detach -- "{0}" {1}' -f $tree,$commit))
        $trees += $tree
    }
    for ($i = 0; $i -lt $Tasks.Count; $i++) {
        $job = Start-Child $exe.FullName ("--allow-host-exec --max-turns $MaxTurns$budgetFlag -p -") $trees[$i] $false
        $workers += $job
        $bytes = $utf8.GetBytes($Tasks[$i])
        $job.InputTask = $job.Process.StandardInput.BaseStream.WriteAsync($bytes,0,$bytes.Length)
    }
    do {
        Assert-Deadline
        $pending = $false
        foreach ($job in $workers) {
            if ($job.InputTask.IsFaulted -or $job.Out.IsFaulted -or $job.Err.IsFaulted) { throw 'Worker I/O failed.' }
            if (-not $job.Closed -and $job.InputTask.IsCompleted) {
                $job.Process.StandardInput.BaseStream.Close()
                $job.Closed = $true
            }
            if ($job.Process.HasExited -and $job.Process.ExitCode -ne 0) { throw 'Worker failed.' }
            if (-not ($job.Closed -and $job.Process.HasExited -and $job.Out.IsCompleted -and $job.Err.IsCompleted)) { $pending = $true }
        }
        if ($pending) { Start-Sleep -Milliseconds 100 }
    } while ($pending)
    $owners = @{}
    $totals = @{input=0L;output=0L;cached=0L;elapsed=0L;cost=0.0;known=$true}
    $results = @()
    for ($i = 0; $i -lt $trees.Count; $i++) {
        $job = Start-Child $exe.FullName 'performance --json' $trees[$i] $true
        $job.Process.StandardInput.Close()
        while (-not ($job.Process.HasExited -and $job.Out.IsCompleted)) { Assert-Deadline; Start-Sleep -Milliseconds 50 }
        if ($job.Process.ExitCode -ne 0) { throw 'Cannot read worker metrics.' }
        $stats = $job.Out.Result | ConvertFrom-Json
        $totals.input += $stats.input_tokens
        $totals.output += $stats.output_tokens
        $totals.cached += $stats.cached_tokens
        $totals.elapsed += $stats.elapsed_us
        if ($stats.cost_known) { $totals.cost += $stats.cost_usd } else { $totals.known = $false }
        $results += @{worker=$i+1;session=$stats.session;metrics=$stats}
        Write-Host "Worker $($i+1): session $($stats.session), $($stats.input_tokens) input, $($stats.output_tokens) output. Use frank history in its worktree."
        $paths = (Invoke-RepoGit $trees[$i] "diff --no-ext-diff --no-renames --name-only -z $commit --") +
                 (Invoke-RepoGit $trees[$i] 'ls-files --others --exclude-standard -z --')
        foreach ($path in ($paths.Split([char]0) | Sort-Object -Unique)) {
            if ($path) { $owners[$path] = @($owners[$path]) + ($i + 1) }
        }
    }
    $count = 0
    foreach ($path in $owners.Keys) {
        $ids = @($owners[$path] | Where-Object { $null -ne $_ })
        if ($ids.Count -gt 1) {
            Write-Host ('Overlap [{0}] {1}' -f ($ids -join ','),(Format-SafePath $path))
            $count++
        }
    }
    $report = Join-Path $base 'summary.json'
    [IO.File]::WriteAllText($report,(@{commit=$commit;totals=$totals;workers=$results;overlaps=$count;wall_ms=$timer.ElapsedMilliseconds} | ConvertTo-Json -Depth 10),$utf8)
    Write-Host "Total: $($totals.input) input, $($totals.output) output. Metrics: $(Format-SafePath $report)"
    Write-Host ("Overlapping files: $count. Worktrees retained for review. No merge performed.")
} finally {
    foreach ($p in $active) {
        try {
            if (-not $p.HasExited) { & $killer /PID $p.Id /T /F *> $null }
        } catch { Write-Warning 'Process tree cleanup could not be verified.' }
        $p.Dispose()
    }
}
