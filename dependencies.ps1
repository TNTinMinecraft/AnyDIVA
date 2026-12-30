# Compatibility entry point. Versions and hashes live in cmake/Dependencies.cmake.
param(
    [switch]$CoreOnly,
    [switch]$Offline,
    [string]$ArchiveDirectory = (Join-Path $PSScriptRoot 'deps')
)
$ErrorActionPreference = 'Stop'
$cmake = Join-Path $PSScriptRoot 'build-tmp\tooling\cmake\data\bin\cmake.exe'
if (!(Test-Path -LiteralPath $cmake)) { $cmake = 'cmake' }
$desktop = if ($CoreOnly) { 'OFF' } else { 'ON' }
& $cmake "-DANYDIVA_DESKTOP=$desktop" "-DANYDIVA_OFFLINE=$($Offline.IsPresent)" `
    "-DANYDIVA_ARCHIVE_DIR=$ArchiveDirectory" -P (Join-Path $PSScriptRoot 'cmake/Dependencies.cmake')
if ($LASTEXITCODE -ne 0) { throw 'Could not prepare the AnyDIVA dependency archives' }
