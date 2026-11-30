#Requires -Version 7.0
[CmdletBinding()]
param(
    [string]$Stage = 'out/stage',
    [string]$Output = 'out/ffxi-fsr-validation.zip',
    [string]$Dependencies = 'deps'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$Stage = (Resolve-Path -LiteralPath $Stage).Path
$Dependencies = (Resolve-Path -LiteralPath $Dependencies).Path
$Output = [IO.Path]::GetFullPath($Output)
if (Test-Path -LiteralPath $Output) { throw "Refusing to replace $Output." }
$required = @(
    'probe/ffxi-fsr-probe.exe', 'probe/probe.ini',
    'ffxi-fsr-runtime/ffxi-fsr-runtime.exe', 'ffxi-fsr-runtime/runtime.ini',
    'trace/ffxi-pass-trace.addon32', 'trace/ffxi-share-client.exe'
)
$temp = Join-Path ([IO.Path]::GetTempPath()) ("ffxi-validation-" + [Guid]::NewGuid().ToString('n'))
try {
    New-Item -ItemType Directory -Path $temp | Out-Null
    foreach ($file in $required) {
        $target = Join-Path $temp $file
        New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $Stage $file) -Destination $target
    }
    foreach ($name in @('README.md', 'BUILDING.md', 'ARCHITECTURE.md', 'COMPATIBILITY.md', 'TESTING.md', 'KNOWN_ISSUES.md', 'CREDITS.md', 'THIRD_PARTY_LICENSES.md')) {
        Copy-Item -LiteralPath (Join-Path $root $name) -Destination $temp
    }
    Copy-Item -LiteralPath (Join-Path $root 'docs') -Destination $temp -Recurse
    $scripts = New-Item -ItemType Directory -Path (Join-Path $temp 'scripts')
    foreach ($name in @('Fetch-Dependencies.ps1', 'dependencies.json')) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $scripts.FullName
    }
    $licenses = New-Item -ItemType Directory -Path (Join-Path $temp 'licenses')
    Copy-Item -LiteralPath (Join-Path $Dependencies 'amd/docs/license.md') -Destination (Join-Path $licenses.FullName 'AMD-FSR-SDK.md')
    Copy-Item -LiteralPath (Join-Path $Dependencies 'reshade/LICENSE.md') -Destination (Join-Path $licenses.FullName 'ReShade.md')
    Set-Content -LiteralPath (Join-Path $licenses.FullName 'AMD-Header-Copyright.txt') -Value 'Copyright (C) 2026 Advanced Micro Devices, Inc.'
    Set-Content -LiteralPath (Join-Path $licenses.FullName 'ReShade-API-Copyright.txt') -Value 'Copyright (C) 2021 Patrick Mours. SPDX-License-Identifier: BSD-3-Clause OR MIT.'
    New-Item -ItemType Directory -Path (Split-Path -Parent $Output) -Force | Out-Null
    Compress-Archive -Path (Join-Path $temp '*') -DestinationPath $Output
    $hash = Get-FileHash -LiteralPath $Output -Algorithm SHA256
    Write-Output "$($hash.Hash)  $Output"
} finally {
    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Recurse -Force }
}
