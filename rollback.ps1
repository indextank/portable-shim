# Restore the previous version.dll from the newest portable-shim backup.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\rollback.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\rollback.ps1 -TargetDir "D:\apps\MyElectronApp"

param(
    [string]$TargetDir = (Split-Path -Parent $PSScriptRoot)
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'data-root.ps1')

$running = Get-Process -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and ($_.Path.StartsWith($TargetDir, [System.StringComparison]::OrdinalIgnoreCase))
}
if ($running) {
    Write-Host 'Close the application first:' -ForegroundColor Red
    $running | Select-Object Id, ProcessName, Path | Format-Table -AutoSize
    throw 'application is still running'
}

# Backups are kept in the application directory, except for Inno Setup applications
# where the updater empties that directory (see apply.ps1): look under the data root too.
$candidates = @(
    (Join-Path $TargetDir 'portable-shim-backup'),
    (Join-Path (Get-PortableDataRoot -AppDir $TargetDir) 'portable-shim-backup')
) | Where-Object { Test-Path -LiteralPath $_ }
if (-not $candidates) { throw "no backup directory found for $TargetDir" }

$latest = $null
foreach ($root in $candidates) {
    $candidate = Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending | Select-Object -First 1
    if ($candidate -and (-not $latest -or $candidate.Name -gt $latest.Name)) { $latest = $candidate }
}
if (-not $latest) { throw "no backup snapshot found under: $($candidates -join '; ')" }

$targetDll = Join-Path $TargetDir 'version.dll'
$backupDll = Join-Path $latest.FullName 'version.dll'
if (Test-Path -LiteralPath $backupDll) {
    Copy-Item -LiteralPath $backupDll -Destination $targetDll -Force
    Write-Host "restored: $targetDll (from $($latest.Name))"
} else {
    Remove-Item -LiteralPath $targetDll -Force -ErrorAction SilentlyContinue
    Write-Host "removed shim: $targetDll (no previous version.dll existed)"
}

$backupIni = Join-Path $latest.FullName 'portable.ini'
$targetIni = Join-Path $TargetDir 'portable.ini'
if (Test-Path -LiteralPath $backupIni) {
    Copy-Item -LiteralPath $backupIni -Destination $targetIni -Force
    Write-Host "restored: $targetIni"
}

Write-Host 'rollback complete; start the application to confirm.'
