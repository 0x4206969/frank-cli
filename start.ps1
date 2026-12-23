# Start the project agent with automatic session continuation. No host permission
# is granted here. A full -Resume ID can also hand off from an older fhwin.
[CmdletBinding()]
param(
    [ValidatePattern('^[0-9a-f]{32}$')][string]$Resume,
    [switch]$Rebuild,
    [ValidateNotNullOrEmpty()][string]$Project
)
$ErrorActionPreference = 'Stop'
# Resolve relative paths in the caller's directory, before building or waiting.
if ($Project) {
    $target = Get-Item -LiteralPath $Project -Force
    if ($target -isnot [IO.DirectoryInfo]) { throw 'Project must be an existing filesystem directory.' }
}
$updater = Join-Path $PSScriptRoot 'update.ps1'
if ($Resume) {
    $data = if ($env:FRANK_HOME) { $env:FRANK_HOME } elseif ($env:FHWIN_HOME) { $env:FHWIN_HOME } else {
        $current = Join-Path $env:LOCALAPPDATA 'FrankCLI'
        $legacy = Join-Path $env:LOCALAPPDATA 'FreeHandCpp'
        if (!(Test-Path -LiteralPath $current) -and (Test-Path -LiteralPath $legacy -PathType Container)) { $legacy } else { $current }
    }
    $lock = Join-Path $data "locks\$Resume.lock"
    if (Test-Path -LiteralPath $lock) {
        $file = [IO.File]::Open($lock, 'Open', 'ReadWrite', 'ReadWrite')
        try {
            $notified = $false
            while ($true) {
                try { $file.Lock(0,1); break }
                catch [IO.IOException] {
                    if (($_.Exception.GetBaseException().HResult -band 65535) -ne 33) { throw }
                    if (!$notified) {
                        Write-Host 'Waiting for the previous session. Type /quit there to finish the handoff.'
                        $notified = $true
                    }
                    Start-Sleep -Milliseconds 500
                }
            }
            $file.Unlock(0,1)
        } finally { $file.Dispose() }
    }
}
$exe = & $updater Resolve
if ($Rebuild -or !$exe) {
    & $updater Build
    $exe = & $updater Resolve
}
$options = @('--persistent')
if ($Resume) { $options += @('--resume', $Resume) }
if ($Project) { Push-Location -LiteralPath $target.FullName }
try {
    & $exe @options
    $code = $LASTEXITCODE
} finally {
    if ($Project) { Pop-Location }
}
exit $code
