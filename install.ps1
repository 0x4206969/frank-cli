# Run from a verified, extracted release. No admin rights, PATH or registry changes.
[CmdletBinding()]
param([string]$Destination = (Join-Path $env:LOCALAPPDATA 'Programs\frank'),[switch]$Rollback)
$ErrorActionPreference = 'Stop'
if ($Destination -notmatch '^[a-zA-Z]:[\\/]') { throw 'Use an absolute local installation directory.' }
$versions = Join-Path $Destination 'versions'
foreach ($path in @($Destination,$versions)) {
    $dir = [IO.Directory]::CreateDirectory($path)
    if ($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Unexpected installation junction.' }
}
$state = Join-Path $Destination 'selected.json'
$lock = [IO.File]::Open((Join-Path $Destination 'install.lock'),'OpenOrCreate','ReadWrite','None')
function Publish($path,$text) {
    $temp = Join-Path $Destination ([guid]::NewGuid().ToString('N') + '.tmp')
    [IO.File]::WriteAllText($temp,$text)
    if (Test-Path -LiteralPath $path) { [IO.File]::Replace($temp,$path,"$temp.bak"); [IO.File]::Delete("$temp.bak") }
    else { [IO.File]::Move($temp,$path) }
}
try {
    $old = if (Test-Path -LiteralPath $state) { [IO.File]::ReadAllText($state) | ConvertFrom-Json }
    if ($Rollback) {
        $next = $old.previous
        if (!$next) { throw 'No previous installation.' }
    } else {
        $source = Join-Path $PSScriptRoot 'frank.exe'
        $hash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
        $id = [guid]::NewGuid().ToString('N')
        $dir = Join-Path $versions $id
        New-Item -ItemType Directory -Path $dir | Out-Null
        foreach ($file in 'frank.exe','parallel.ps1','README.md','CHANGELOG.md','LICENSE','NOTICE.md','pi-mono-LICENSE.txt','nlohmann-json-LICENSE.txt','Microsoft-FreeHand-LICENSE.txt') {
            Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination $dir
        }
        foreach ($folder in 'assets','docs','research','tests') {
            Copy-Item -LiteralPath (Join-Path $PSScriptRoot $folder) -Destination $dir -Recurse
        }
        $next = @{id=$id;sha256=$hash}
    }
    if ($next.id -cnotmatch '^[0-9a-f]{32}$') { throw 'Invalid version.' }
    $exe = Join-Path $versions "$($next.id)\frank.exe"
    if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne $next.sha256) { throw 'Installation hash mismatch.' }
    $version = & $exe --version
    if ($LASTEXITCODE -or $version -notmatch '^frank \d+\.\d+\.\d+(-rc\.[1-9]\d*)?$') { throw 'Installed executable failed startup check.' }
    Publish (Join-Path $Destination 'frank.ps1') @'
$ErrorActionPreference = 'Stop'
$active = ([IO.File]::ReadAllText("$PSScriptRoot\selected.json") | ConvertFrom-Json).active
if ($active.id -cnotmatch '^[0-9a-f]{32}$') { throw 'Invalid installation.' }
$exe = Join-Path $PSScriptRoot "versions\$($active.id)\frank.exe"
if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne $active.sha256) { throw 'Installed executable changed.' }
& $exe @args
exit $LASTEXITCODE
'@
    Publish $state (@{active=$next;previous=$old.active} | ConvertTo-Json -Depth 4)
    $launcher = Join-Path $Destination 'frank.ps1'
    Write-Host "$version installed. Run: & '$launcher'"
    $existing = Get-Command frank -ErrorAction SilentlyContinue
    if ($existing -and $existing.Source -ne $launcher) {
        Write-Warning "Another frank command takes precedence. Check Get-Command frank -All. Use the launcher above. PATH was not changed."
    }
} finally { $lock.Dispose() }
