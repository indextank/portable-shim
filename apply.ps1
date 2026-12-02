# Apply the portable version.dll shim to the DeepSeek Harness install directory.
#
# The application must be fully closed first (including tray icon), because
# version.dll is mapped into every running process.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1 -TargetDir "D:\apps\MyElectronApp"
#   ... -SkipCompatibilityCheck   deploy even though no program there can load version.dll
#   ... -InnoUpdates module       Inno Setup apps: let updates install into this directory
#                                 (default off: the shim disables the Inno updater)

param(
    [string]$TargetDir = (Split-Path -Parent $PSScriptRoot),
    [string]$SourceDll = (Join-Path $PSScriptRoot 'dist\version.dll'),
    [string]$SourceIni = (Join-Path $PSScriptRoot 'dist\portable.ini'),
    [switch]$SkipCompatibilityCheck,
    [ValidateSet('off', 'module')][string]$InnoUpdates = 'off'
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'data-root.ps1')
. (Join-Path $PSScriptRoot 'exe-load-check.ps1')
. (Join-Path $PSScriptRoot 'inno-install.ps1')

function Set-IniValue([string]$Path, [string]$Section, [string]$Key, [string]$Value) {
    $enc = New-Object Text.UTF8Encoding $false
    $text = [IO.File]::ReadAllText($Path, $enc)
    $lines = New-Object 'System.Collections.Generic.List[string]'
    foreach ($l in $text.Split([char]"`n")) { $lines.Add($l) }

    $headerIndex = -1
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i].Trim() -match '^\[(.+)\]$' -and $Matches[1].Trim().ToLower() -eq $Section.ToLower()) {
            $headerIndex = $i
            break
        }
    }

    if ($headerIndex -ge 0) {
        $insertAt = $headerIndex + 1
        for ($i = $headerIndex + 1; $i -lt $lines.Count; $i++) {
            if ($lines[$i].Trim() -match '^\[.+\]$') { break }
            $t = $lines[$i].Trim()
            $eq = $t.IndexOf('=')
            if ($eq -gt 0 -and $t.Substring(0, $eq).Trim().ToLower() -eq $Key.ToLower()) {
                $lines[$i] = $t.Substring(0, $eq).Trim() + '=' + $Value
                [IO.File]::WriteAllText($Path, ($lines -join "`n"), $enc)
                return
            }
            if ($t -ne '' -and -not $t.StartsWith(';') -and -not $t.StartsWith('#')) { $insertAt = $i + 1 }
        }
        $lines.Insert($insertAt, ($Key + '=' + $Value))
    } else {
        if (-not $text.EndsWith("`n")) { $lines.Add('') }
        $lines.Add('[' + $Section + ']')
        $lines.Add($Key + '=' + $Value)
    }
    [IO.File]::WriteAllText($Path, ($lines -join "`n"), $enc)
}

if (-not (Test-Path -LiteralPath $SourceDll)) { throw "missing build output: $SourceDll (run build.ps1)" }
if (-not (Test-Path -LiteralPath $TargetDir)) { throw "target directory not found: $TargetDir" }

$exeCandidates = @(Get-ChildItem -LiteralPath $TargetDir -File -Filter '*.exe' -ErrorAction SilentlyContinue)
if (-not $exeCandidates) { throw "no exe found in target directory: $TargetDir" }

# Windows only maps the local version.dll for programs that import it without
# restricting their import search (see exe-load-check.ps1).
$compat = @($exeCandidates | ForEach-Object { Get-ExeShimSupport -Path $_.FullName })
foreach ($c in $compat) {
    if ($c.Supported) { Write-Host ("  {0,-40} loads version.dll" -f $c.Name) }
    else { Write-Host ("  {0,-40} ignores version.dll: {1}" -f $c.Name, $c.Reason) -ForegroundColor Yellow }
}
if (-not $SkipCompatibilityCheck -and -not @($compat | Where-Object { $_.Supported }).Count) {
    throw ("none of the programs in {0} can load version.dll, so the shim would have no effect. " -f $TargetDir) +
           'Use launcher mode instead: copy portable-launch.exe next to the program, add [launch] exe=<program> to portable.ini, and point shortcuts / protocol handlers at portable-launch.exe (see README).'
}

$running = Get-Process -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and ($_.Path.StartsWith($TargetDir, [System.StringComparison]::OrdinalIgnoreCase))
}
if ($running) {
    Write-Host 'The following processes are using the target directory; close the application first:' -ForegroundColor Red
    $running | Select-Object Id, ProcessName, Path | Format-Table -AutoSize
    throw 'application is still running'
}

$targetDll = Join-Path $TargetDir 'version.dll'
$targetIni = Join-Path $TargetDir 'portable.ini'
$innoInstallation = Test-InnoInstallation -TargetDir $TargetDir

# Backups live in the application directory - except for Inno Setup applications:
# their updater empties the application directory, so a backup stored there would be
# deleted by the first update. Those go under the data root, which updates never touch.
$prospectiveIni = if (Test-Path -LiteralPath $targetIni) { $targetIni } else { $SourceIni }
$dataRoot = Get-PortableDataRoot -AppDir $TargetDir -IniPath $prospectiveIni
$backupRoot = if ($innoInstallation) { Join-Path $dataRoot 'portable-shim-backup' }
              else { Join-Path $TargetDir 'portable-shim-backup' }
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$backupDir = Join-Path $backupRoot $stamp
New-Item -ItemType Directory -Force -Path $backupDir | Out-Null

if (Test-Path -LiteralPath $targetDll) {
    Copy-Item -LiteralPath $targetDll -Destination (Join-Path $backupDir 'version.dll') -Force
    Write-Host "backup: $backupDir\version.dll"
} else {
    Set-Content -LiteralPath (Join-Path $backupDir 'version.dll.absent') -Value 'no version.dll was present' -Encoding ASCII
    Write-Host 'backup: no original version.dll (system DLL was used)'
}
if (Test-Path -LiteralPath $targetIni) {
    Copy-Item -LiteralPath $targetIni -Destination (Join-Path $backupDir 'portable.ini') -Force
}

Copy-Item -LiteralPath $SourceDll -Destination $targetDll -Force
if (-not (Test-Path -LiteralPath $targetIni)) {
    Copy-Item -LiteralPath $SourceIni -Destination $targetIni -Force
    Write-Host "created default configuration: $targetIni"
} else {
    Write-Host "kept existing configuration: $targetIni"
}

$hash = (Get-FileHash -LiteralPath $targetDll -Algorithm SHA256).Hash

# Inno Setup applications (unins000.exe/.dat) have their own updater, which empties
# the installation directory and installs to the directory recorded in the uninstall
# registry key. Either disable it (default) or repoint the registration here.
if ($innoInstallation) {
    Write-Host ''
    Write-Host 'Inno Setup installation detected (unins000.exe/unins000.dat).'
    if ($InnoUpdates -eq 'module') {
        Set-IniValue -Path $targetIni -Section 'updates' -Key 'disableInnoUpdates' -Value '0'
        Write-Host '  inno updates: allowed, installing into this directory'
        Write-Host '  note: the Inno updater clears the directory before installing, so version.dll'
        Write-Host '        and portable.ini are removed by every update - re-run apply.ps1 afterwards.'
        $repoint = @(Set-InnoInstallDir -TargetDir $TargetDir -BackupDir (Join-Path $backupDir 'inno-registry') -Apply)
        if (-not $repoint.Count) {
            Write-Host '  WARNING: no matching uninstall registry entry found; the updater would install' -ForegroundColor Yellow
            Write-Host '           into its own default directory. Registry entries under HKLM cannot be' -ForegroundColor Yellow
            Write-Host '           changed without administrator rights.' -ForegroundColor Yellow
        }
        foreach ($r in $repoint) {
            if ($r.Error) {
                Write-Host ("  registry NOT changed ({0}): {1}" -f $r.Name, $r.Error) -ForegroundColor Red
            } else {
                Write-Host ("  registry: {0}`n    {1}`n    -> {2}" -f $r.Display, $r.OldPath, $r.NewPath)
                if ($r.Backup) { Write-Host ("    backup: {0}" -f $r.Backup) }
            }
        }
    } else {
        Set-IniValue -Path $targetIni -Section 'updates' -Key 'disableInnoUpdates' -Value '1'
        Write-Host '  inno updates: disabled (disableInnoUpdates=1); tools\inno_updater.exe is renamed'
        Write-Host '  use -InnoUpdates module to let updates install into this directory instead'
    }
}

Write-Host ''
Write-Host "applied: $targetDll"
Write-Host "sha256 : $hash"
Write-Host "backup : $backupDir"
Write-Host "data root: $dataRoot"
Write-Host ''
Write-Host 'Next: start the application and verify:'
Write-Host "  - the data root shown above exists"
Write-Host '  - resources\app-update.yml was renamed to app-update.yml.off'
Write-Host '  - run verify-after-restart.ps1 for an automated check'
Write-Host "Rollback: powershell -NoProfile -ExecutionPolicy Bypass -File `"$PSScriptRoot\rollback.ps1`" -TargetDir `"$TargetDir`""
