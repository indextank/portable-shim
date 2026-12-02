# Detect the updater "retry loop" that a renamed app-update.yml can cause.
#
# Why: `[updates] disableOfficialUpdates=1` renames `resources\app-update.yml` to
# `.off`. That only removes the file electron-updater reads for
# `updaterCacheDirName`; it does not stop an application's own update check.
# Applications that check for updates through their own API and then call
# `autoUpdater.downloadUpdate()` fail with `ENOENT ... app-update.yml` on every
# attempt. When such an application retries a failed download without backoff
# (ZCode 4.1.x re-checks immediately in its `download-failed` handler) the
# updater spins at ~15 cycles/second: the title-bar update pill flashes, the
# application log grows hundreds of megabytes per day, and CPU is burned.
#
# This script is read-only: it samples the tail of the application's log and
# reports how many update-download attempts failed inside a time window.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\find-update-loop.ps1 `
#       -LogDir "D:\portable-data\ZCode"
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\find-update-loop.ps1 `
#       -LogPath "D:\portable-data\ZCode\.zcode\v2\logs\2026-12-02.log" -Minutes 30

param(
    [string]$LogPath,
    [string]$LogDir,
    [int]$Minutes = 15,
    [int]$TailMB = 32,
    [string]$FailurePattern = 'app-update\.yml|download update failed|Downloading update from',
    [switch]$Quiet
)

$ErrorActionPreference = 'Stop'

function Write-Line([string]$text) {
    if (-not $Quiet) { Write-Host $text }
}

# Newest *.log below -LogDir (logs of Electron applications are usually nested).
function Find-NewestLog([string]$dir) {
    if (-not (Test-Path -LiteralPath $dir)) { throw "log directory not found: $dir" }
    $newest = $null
    foreach ($f in Get-ChildItem -LiteralPath $dir -Recurse -File -Filter '*.log' -ErrorAction SilentlyContinue) {
        if ($null -eq $newest -or $f.LastWriteTimeUtc -gt $newest.LastWriteTimeUtc) { $newest = $f }
    }
    return $newest
}

if (-not $LogPath) {
    if (-not $LogDir) { throw 'pass -LogPath or -LogDir' }
    $f = Find-NewestLog $LogDir
    if ($null -eq $f) { throw "no *.log found below $LogDir" }
    $LogPath = $f.FullName
}

if (-not (Test-Path -LiteralPath $LogPath)) { throw "log file not found: $LogPath" }

$cutoff = (Get-Date).AddMinutes(-1 * $Minutes)
$file = Get-Item -LiteralPath $LogPath
$tailBytes = [int64]$TailMB * 1MB
$start = [Math]::Max(0, $file.Length - $tailBytes)

$fs = [System.IO.File]::Open($LogPath, 'Open', 'Read', 'ReadWrite')
try {
    [void]$fs.Seek($start, 'Begin')
    $buf = New-Object byte[] ($file.Length - $start)
    $read = 0
    while ($read -lt $buf.Length) {
        $n = $fs.Read($buf, $read, $buf.Length - $read)
        if ($n -le 0) { break }
        $read += $n
    }
} finally {
    $fs.Close()
}

$text = [System.Text.Encoding]::UTF8.GetString($buf, 0, $read)
$lines = $text -split "`n"

$tsRe = '^\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}(?:\.\d+)?)\]'
$failRe = New-Object System.Text.RegularExpressions.Regex($FailurePattern)

$inWindow = 0
$tsSeen = 0
$failures = 0
$downloads = 0
$checks = 0
$recentFailures = 0
$recentChecks = 0
$firstTs = $null
$lastTs = $null
$recentCutoff = (Get-Date).AddSeconds(-60)

foreach ($line in $lines) {
    $m = [regex]::Match($line, $tsRe)
    if (-not $m.Success) { continue }
    $ts = [datetime]::MinValue
    $ok = [datetime]::TryParse($m.Groups[1].Value, [System.Globalization.CultureInfo]::InvariantCulture,
        [System.Globalization.DateTimeStyles]::None, [ref]$ts)
    if (-not $ok) { continue }
    $tsSeen++
    if ($ts -lt $cutoff) { continue }
    $inWindow++
    if ($null -eq $firstTs -or $ts -lt $firstTs) { $firstTs = $ts }
    if ($null -eq $lastTs -or $ts -gt $lastTs) { $lastTs = $ts }
    $isFailure = $failRe.IsMatch($line)
    $isCheck = $line -match 'checking for update|Checking for update'
    if ($isFailure) { $failures++ }
    if ($line -match 'Downloading update from') { $downloads++ }
    if ($isCheck) { $checks++ }
    if ($ts -ge $recentCutoff) {
        if ($isFailure) { $recentFailures++ }
        if ($isCheck) { $recentChecks++ }
    }
}

Write-Line "log:      $LogPath"
Write-Line ("size:     {0:N1} MB (sampled last {1} MB)" -f ($file.Length / 1MB), $TailMB)
Write-Line "window:   last $Minutes minute(s), $inWindow timestamped line(s)"
if ($null -ne $firstTs) {
    Write-Line ("coverage: {0:HH:mm:ss} - {1:HH:mm:ss}" -f $firstTs, $lastTs)
}
Write-Line "check lines:    $checks (window) / $recentChecks (last 60 s)"
Write-Line "download attempts: $downloads"
Write-Line "failure lines:  $failures (window) / $recentFailures (last 60 s)"

Write-Line ''
if ($recentFailures -ge 5) {
    Write-Line 'VERDICT: updater retry loop ACTIVE.'
    Write-Line '  The application keeps retrying a download that cannot succeed because'
    Write-Line '  resources\app-update.yml was renamed to .off. Turn off the application''s own'
    Write-Line '  "automatically download updates" switch so it stops calling downloadUpdate();'
    Write-Line '  keep app-update.yml renamed so a manual update cannot install over the'
    Write-Line '  portable directory. See README.md, "Known limitations / notes".'
    exit 2
} elseif ($failures -ge 20) {
    Write-Line 'VERDICT: retry loop seen earlier in the window, quiet in the last 60 s.'
    Write-Line '  Confirm the application''s auto-download switch is off and the failure count'
    Write-Line '  stays at 0 on the next run.'
    exit 1
} elseif ($failures -gt 0) {
    Write-Line 'VERDICT: occasional update-download failures (below loop threshold).'
    exit 1
} else {
    Write-Line 'VERDICT: no update-download failure in the window.'
    exit 0
}
