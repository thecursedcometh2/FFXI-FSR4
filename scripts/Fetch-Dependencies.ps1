#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$Destination = (Join-Path $PSScriptRoot '../deps'),
    [switch]$Runtime,
    [string]$InstallRuntimeTo
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$Destination = [IO.Path]::GetFullPath($Destination)
$lock = Get-Content -Raw (Join-Path $PSScriptRoot 'dependencies.json') | ConvertFrom-Json -AsHashtable

function Receive-VerifiedFile([string]$Uri, [string]$Path, [string]$Digest) {
    if (Test-Path -LiteralPath $Path) {
        if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Digest) {
            throw "SHA-256 mismatch at $Path. Move the existing file aside before retrying."
        }
        return
    }
    New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force | Out-Null
    $temp = "$Path.$([Guid]::NewGuid().ToString('n')).download"
    try {
        Invoke-WebRequest -Uri $Uri -OutFile $temp -TimeoutSec 180
        if ((Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash -ne $Digest) {
            throw "SHA-256 mismatch from $Uri"
        }
        Move-Item -LiteralPath $temp -Destination $Path
    } finally {
        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp }
    }
}

function Invoke-Git {
    & git @args
    if ($LASTEXITCODE -ne 0) { throw "Git exited with code $LASTEXITCODE." }
}

$amdRoot = Join-Path $Destination 'amd'
$amdUri = "https://raw.githubusercontent.com/$($lock.amd.repository)/$($lock.amd.commit)"
foreach ($entry in $lock.amd.headersAndLicense.GetEnumerator()) {
    Receive-VerifiedFile "$amdUri/$($entry.Key)" (Join-Path $amdRoot $entry.Key) $entry.Value
}

$reShade = Join-Path $Destination 'reshade'
if (!(Test-Path -LiteralPath $reShade)) {
    $tempRepo = "$reShade.$([Guid]::NewGuid().ToString('n')).download"
    try {
        Invoke-Git clone --quiet --depth 1 --branch $lock.reshade.tag "https://github.com/$($lock.reshade.repository).git" $tempRepo
        $head = Invoke-Git -C $tempRepo rev-parse --verify HEAD
        if ($head -ne $lock.reshade.commit) { throw 'ReShade release commit mismatch.' }
        Move-Item -LiteralPath $tempRepo -Destination $reShade
    } finally {
        if (Test-Path -LiteralPath $tempRepo) { Remove-Item -LiteralPath $tempRepo -Recurse -Force }
    }
}
$head = Invoke-Git -C $reShade rev-parse --verify HEAD
$changes = Invoke-Git -C $reShade status --porcelain --untracked-files=all -- include LICENSE.md
if ($head -ne $lock.reshade.commit -or $changes) { throw 'ReShade headers require a clean pinned checkout.' }

if ($InstallRuntimeTo) {
    $hasProbe = Test-Path -LiteralPath (Join-Path $InstallRuntimeTo 'ffxi-fsr-probe.exe') -PathType Leaf
    $hasWorker = Test-Path -LiteralPath (Join-Path $InstallRuntimeTo 'ffxi-fsr-runtime.exe') -PathType Leaf
    if (!$hasProbe -and !$hasWorker) {
        throw 'InstallRuntimeTo must contain ffxi-fsr-probe.exe or ffxi-fsr-runtime.exe.'
    }
}

if ($Runtime -or $InstallRuntimeTo) {
    foreach ($entry in $lock.amd.runtime.GetEnumerator()) {
        $source = Join-Path $amdRoot $entry.Key
        Receive-VerifiedFile "$amdUri/$($entry.Key)" $source $entry.Value
        if ($InstallRuntimeTo) {
            $target = Join-Path $InstallRuntimeTo (Split-Path -Leaf $source)
            if (Test-Path -LiteralPath $target) {
                if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $entry.Value) {
                    throw "Refusing to replace $target."
                }
            } else {
                Copy-Item -LiteralPath $source -Destination $target
            }
        }
    }
}

Write-Output "Verified pinned dependencies in $Destination."
