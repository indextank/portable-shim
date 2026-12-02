# Verify the portable shim after the application has been restarted.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\verify-after-restart.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\verify-after-restart.ps1 -TargetDir "D:\apps\MyElectronApp"

param(
    [string]$TargetDir = (Split-Path -Parent $PSScriptRoot),
    [string]$ProbeExe = (Join-Path $PSScriptRoot 'build\probe.exe')
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'data-root.ps1')
. (Join-Path $PSScriptRoot 'exe-load-check.ps1')
. (Join-Path $PSScriptRoot 'inno-install.ps1')
$failures = New-Object System.Collections.Generic.List[string]
$checks = 0

function Check([bool]$cond, [string]$message) {
    $script:checks++
    if (-not $cond) { $script:failures.Add($message); Write-Host ("[FAIL] " + $message) -ForegroundColor Red }
    else { Write-Host ("[ok]   " + $message) }
}

# Value of a key in the application's portable.ini, looked up in the sections
# where the shim accepts it (keys are case-insensitive).
function Get-IniSetting([string]$key, [string[]]$sections) {
    if (-not (Test-Path -LiteralPath $iniPath)) { return '' }
    $current = ''
    foreach ($line in (Get-Content -LiteralPath $iniPath -Encoding UTF8)) {
        $t = $line.Trim()
        if ($t -eq '' -or $t[0] -eq ';' -or $t[0] -eq '#') { continue }
        if ($t[0] -eq '[') { $current = ($t -replace '^\[|\].*$', '').Trim().ToLower(); continue }
        $i = $t.IndexOf('=')
        if ($i -gt 0 -and ($sections -contains $current) -and $t.Substring(0, $i).Trim().ToLower() -eq $key) {
            return $t.Substring($i + 1).Trim()
        }
    }
    return ''
}

Write-Host "target: $TargetDir"
Write-Host ''

$iniPath = Join-Path $TargetDir 'portable.ini'
$targetDll = Join-Path $TargetDir 'version.dll'
Check (Test-Path -LiteralPath $targetDll) 'version.dll present'
if (Test-Path -LiteralPath $targetDll) {
    $hash = (Get-FileHash -LiteralPath $targetDll -Algorithm SHA256).Hash
    Write-Host "       sha256: $hash"
}

# A program only loads that version.dll when its import search includes its own directory.
# Applications that cannot load it at all use launcher mode: portable-launch.exe applies
# the same portable.ini to its environment and then starts the real program.
$launchExe = Get-IniSetting 'exe' @('', 'launch')
$launcherPath = Join-Path $TargetDir 'portable-launch.exe'
$launcherMode = ($launchExe -ne '') -and (Test-Path -LiteralPath $launcherPath)

$compat = @(Get-ChildItem -LiteralPath $TargetDir -File -Filter '*.exe' | ForEach-Object { Get-ExeShimSupport -Path $_.FullName })
$loadable = @($compat | Where-Object { $_.Supported })
$ignored = @($compat | Where-Object { -not $_.Supported })
$detail = ''
if ($ignored.Count) { $detail = ' [' + (($ignored | ForEach-Object { $_.Name + ': ' + $_.Reason }) -join '; ') + ']' }
if ($launcherMode) {
    Write-Host "       launcher mode: [launch] exe=$launchExe (version.dll is not needed by the main program)"
    $launchTarget = if ([IO.Path]::IsPathRooted($launchExe)) { $launchExe } else { Join-Path $TargetDir $launchExe }
    Check (Test-Path -LiteralPath $launchTarget) ("launcher target present ($launchExe)")
} else {
    Check ($loadable.Count -gt 0) ('a program in the directory loads version.dll' + $detail)
}

$appProcesses = @(Get-Process -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and ($_.Path.StartsWith($TargetDir, [System.StringComparison]::OrdinalIgnoreCase))
})
Check ($appProcesses.Count -gt 0) ("application is running ({0} processes)" -f $appProcesses.Count)

# Inno Setup applications: the updater either has to be disabled or has to point here.
if (Test-InnoInstallation -TargetDir $TargetDir) {
    $updater = Join-Path $TargetDir 'tools\inno_updater.exe'
    $disabledUpdater = $updater + '.portable-off'
    if (Test-Path -LiteralPath $updater) {
        Write-Host '       info: Inno updater is enabled (disableInnoUpdates=0)'
    } elseif (Test-Path -LiteralPath $disabledUpdater) {
        Check $true 'Inno Setup updater disabled (inno_updater.exe.portable-off)'
    } else {
        Write-Host '       info: no tools\inno_updater.exe (nothing to disable)'
    }
    $name = Split-Path -Leaf (Resolve-Path -LiteralPath $TargetDir).Path.TrimEnd('\')
    foreach ($entry in (Get-InnoUninstallEntries | Where-Object { (Split-Path -Leaf $_.Recorded) -ieq $name })) {
        if ($entry.Recorded.TrimEnd('\') -ieq (Resolve-Path -LiteralPath $TargetDir).Path.TrimEnd('\')) {
            Check $true ("Inno install registration points here ({0})" -f $entry.Name)
        } else {
            Check $false ("Inno install registration still points at {0} - an update would install there" -f $entry.Recorded)
        }
    }
}

$dataDir = Get-PortableDataRoot -AppDir $TargetDir   # <target>\data, or <dataDirName>\<target name>
Write-Host "data root: $dataDir"
Check (Test-Path -LiteralPath $dataDir -PathType Container) 'data root exists'
# The application itself may create these; they only matter as a hint.
foreach ($rel in 'Documents', 'AppData\LocalLow') {
    if (Test-Path -LiteralPath (Join-Path $dataDir $rel)) {
        Write-Host ("       info: {0} exists in the data root (created by the application)" -f $rel)
    }
}

# [redirect] dirs: every configured path must really be a junction to its target.
$dirsLine = Get-IniSetting 'dirs' @('', 'general', 'redirect', 'updates')
if ($dirsLine -ne '') {
    foreach ($rule in ($dirsLine -split '[;,]')) {
        $rule = $rule.Trim()
        $eq = $rule.IndexOf('=')
        if ($eq -le 0) { continue }
        $expand = {
            param([string]$s)
            $s = $s.Replace('{base}', $dataDir).Replace('{moduleDir}', $TargetDir).Replace('{dataDir}', $dataDir)
            $s = $s.Replace('{temp}', $env:TEMP)
            [Environment]::ExpandEnvironmentVariables($s).Replace('/', '\')
        }
        $link = & $expand $rule.Substring(0, $eq).Trim()
        $wanted = & $expand $rule.Substring($eq + 1).Trim()
        $name = Split-Path -Leaf $link
        if (-not (Test-Path -LiteralPath $link)) {
            Check $false "dir redirect '$name' is not in effect: $link is missing"
            continue
        }
        $item = Get-Item -LiteralPath $link -Force
        if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -eq 0) {
            Check $false ("dir redirect '$name' is not in effect: {0} is a plain directory (not empty, or not yet redirected - see the shim log)" -f $link)
            continue
        }
        $actual = [string]($item.Target -join '; ')
        Check ($actual -eq $wanted) "dir redirect '$name' -> $wanted"
    }
}

$updateFile = Join-Path $TargetDir 'resources\app-update.yml'
$updateOff = $updateFile + '.off'
if (Test-Path -LiteralPath $updateFile) {
    Check $false 'resources\app-update.yml is still present (official updates enabled)'
} elseif (Test-Path -LiteralPath $updateOff) {
    Check $true 'resources\app-update.yml disabled (renamed to .off)'
} else {
    Write-Host '       info: no resources\app-update.yml (the application does not ship an electron-updater config)'
}

# Run the probe from the target directory to validate the shim in a fresh process.
if (Test-Path -LiteralPath $ProbeExe) {
    $tmpProbe = Join-Path $TargetDir 'portable-shim-probe.exe'
    Copy-Item -LiteralPath $ProbeExe -Destination $tmpProbe -Force
    try {
        $outFile = Join-Path $env:TEMP ('portable-shim-probe-' + [guid]::NewGuid().ToString('N') + '.txt')
        $p = Start-Process -FilePath $tmpProbe -WorkingDirectory $TargetDir -Wait -PassThru `
            -NoNewWindow -RedirectStandardOutput $outFile
        $text = Get-Content -LiteralPath $outFile -Raw -Encoding UTF8
        Remove-Item -LiteralPath $outFile -Force -ErrorAction SilentlyContinue
        $map = @{}
        foreach ($line in ($text -split "`r?`n")) {
            $i = $line.IndexOf('=')
            if ($i -gt 0) { $map[$line.Substring(0, $i)] = $line.Substring($i + 1) }
        }
        Check ($p.ExitCode -eq 0) 'probe process exited 0'
        Check ($map['EXPORTS'] -eq '17/17') 'all 17 version.dll exports present'
        Check ($map['ENV_USERPROFILE'] -eq $dataDir) 'probe USERPROFILE redirected to data root'
        Check (-not [string]::IsNullOrEmpty($map['ENV_TEMP']) -and
               (Test-Path -LiteralPath $map['ENV_TEMP'] -PathType Container)) 'probe TEMP directory exists'
        $size = 0
        [void][int]::TryParse($map['PROXY_SIZE'], [ref]$size)
        Check ($size -gt 0) 'version API forwarding works'
    } finally {
        Remove-Item -LiteralPath $tmpProbe -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host "       (probe not found: $ProbeExe - skipping forwarding check)"
}

Write-Host ''
if ($failures.Count -gt 0) {
    Write-Host ("VERIFY FAILED: {0}/{1}" -f $failures.Count, $checks) -ForegroundColor Red
    exit 1
}
Write-Host ("VERIFY PASS: {0} checks" -f $checks) -ForegroundColor Green
exit 0
