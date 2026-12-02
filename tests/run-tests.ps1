# Isolated validation for the portable version.dll shim.
# Each scenario runs probe.exe in its own sandbox "app directory" that contains
# a copy of version.dll. The probe loads the DLL and prints observed state.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$distDll = Join-Path $root 'dist\version.dll'
$probe = Join-Path $root 'build\probe.exe'
$sandbox = Join-Path $PSScriptRoot 'sandbox'

if (-not (Test-Path $distDll)) { throw "missing $distDll - run build.ps1 first" }
if (-not (Test-Path $probe)) { throw "missing $probe - run build.ps1 first" }
. (Join-Path $root 'data-root.ps1')   # must resolve the same data root as the shim
. (Join-Path $root 'exe-load-check.ps1')
. (Join-Path $root 'inno-install.ps1')

function Remove-TestTree([string]$path) {
    # Unlink reparse points first, so a junction never leads the recursion into its target.
    if (-not (Test-Path -LiteralPath $path)) { return }
    $stack = New-Object System.Collections.Generic.Stack[string]
    $stack.Push($path)
    while ($stack.Count -gt 0) {
        $d = $stack.Pop()
        foreach ($e in (New-Object IO.DirectoryInfo $d).GetFileSystemInfos()) {
            if (($e.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
                if (($e.Attributes -band [IO.FileAttributes]::Directory) -ne 0) { [IO.Directory]::Delete($e.FullName, $false) }
                else { [IO.File]::Delete($e.FullName) }
            } elseif (($e.Attributes -band [IO.FileAttributes]::Directory) -ne 0) { $stack.Push($e.FullName) }
        }
    }
    Remove-Item -LiteralPath $path -Recurse -Force
}

function Get-ShimLog([string]$appDir) {
    $log = Join-Path (Get-PortableDataRoot -AppDir $appDir) 'TEMP\version.dll.log'
    if (Test-Path -LiteralPath $log) { return (Get-Content -LiteralPath $log -Raw -Encoding UTF8) }
    return ''
}
# Target of the junction at $path, or $null when the path is missing or is not a link.
function Get-LinkTarget([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    $item = Get-Item -LiteralPath $path -Force
    if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -eq 0) { return $null }
    return [string]($item.Target -join '; ')
}

Remove-TestTree $sandbox
New-Item -ItemType Directory -Force -Path $sandbox | Out-Null

$script:failures = New-Object System.Collections.Generic.List[string]
$script:checks = 0

function Check([bool]$cond, [string]$message) {
    $script:checks++
    if (-not $cond) { $script:failures.Add($message); Write-Host ("  [FAIL] " + $message) }
    else { Write-Host ("  [ok]   " + $message) }
}

function New-App([string]$name, [hashtable]$files = @{}) {
    $dir = Join-Path $sandbox $name
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Copy-Item -LiteralPath $distDll -Destination (Join-Path $dir 'version.dll')
    Copy-Item -LiteralPath $probe -Destination (Join-Path $dir 'probe.exe')
    foreach ($rel in $files.Keys) {
        $p = Join-Path $dir $rel
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $p) | Out-Null
        Set-Content -LiteralPath $p -Value $files[$rel] -Encoding UTF8
    }
    return $dir
}

function Invoke-Probe {
    param(
        [string]$appDir,
        [string[]]$probeArgs = @(),
        [string]$cwd = $appDir,
        [hashtable]$env = @{},
        [string]$exeName = 'probe.exe'
    )
    $old = @{}
    foreach ($k in $env.Keys) { $old[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $env[$k]) }
    try {
        $outFile = Join-Path $appDir 'probe.out.txt'
        $startArgs = @{
            FilePath = (Join-Path $appDir $exeName)
            WorkingDirectory = $cwd
            Wait = $true
            PassThru = $true
            NoNewWindow = $true
            RedirectStandardOutput = $outFile
        }
        if ($probeArgs.Count -gt 0) { $startArgs['ArgumentList'] = $probeArgs }
        $p = Start-Process @startArgs
        $text = Get-Content -LiteralPath $outFile -Raw -Encoding UTF8
        $map = @{}
        foreach ($line in ($text -split "`r?`n")) {
            $i = $line.IndexOf('=')
            if ($i -gt 0) { $map[$line.Substring(0, $i)] = $line.Substring($i + 1) }
        }
        $map['__log'] = $text
        return @{ exit = $p.ExitCode; map = $map }
    } finally {
        foreach ($k in $old.Keys) { [Environment]::SetEnvironmentVariable($k, $old[$k]) }
    }
}

# $dataPath is the expected data root, wherever it lives (next to the application
# directory, or under a shared root configured by an absolute dataDirName).
function Assert-Redirected($map, [string]$dataPath) {
    Check (Test-Path -LiteralPath $dataPath -PathType Container) 'data directory created'
    Check (Test-Path -LiteralPath (Join-Path $dataPath 'TEMP') -PathType Container) 'data\TEMP created'
    Check ($map['ENV_USERPROFILE'] -eq $dataPath) ("USERPROFILE -> " + $dataPath)
    Check ($map['ENV_APPDATA'] -eq (Join-Path $dataPath 'AppData\Roaming')) 'APPDATA -> data\AppData\Roaming'
    Check ($map['ENV_LOCALAPPDATA'] -eq (Join-Path $dataPath 'AppData\Local')) 'LOCALAPPDATA -> data\AppData\Local'
    Check ($map['ENV_TEMP'] -eq (Join-Path $dataPath 'TEMP')) 'TEMP -> data\TEMP'
    Check ($map['ENV_TMP'] -eq (Join-Path $dataPath 'TEMP')) 'TMP -> data\TEMP'
    Check ($map['DATA_DOCUMENTS_EXISTS'] -eq '0') 'no unconditional Documents directory'
    Check ($map['DATA_APPLOCALLOW_EXISTS'] -eq '0') 'no unconditional AppData\LocalLow directory'
    Check ($map['EXPORTS'] -eq '17/17') 'all 17 version.dll exports present'
    $size = 0
    [void][int]::TryParse($map['PROXY_SIZE'], [ref]$size)
    Check ($size -gt 0) ('forwarded GetFileVersionInfoSizeW returned ' + $map['PROXY_SIZE'])
}

# -------- Scenario A: browser main process, default config -------------------
Write-Host "`n== A: browser process (default config) =="
$appA = New-App 'appA' @{ 'resources\app-update.yml' = "provider: generic`n"; 'resources\app.asar' = 'stub' }
$rA = Invoke-Probe -appDir $appA -cwd $appA
Check ($rA.exit -eq 0) 'probe exited 0'
$dataA = Join-Path $appA 'data'
Assert-Redirected $rA.map $dataA
Check (Test-Path -LiteralPath (Join-Path $dataA 'AppData\Roaming') -PathType Container) 'AppData\Roaming created for Electron userData'
Check (Test-Path -LiteralPath (Join-Path $dataA 'AppData\Local') -PathType Container) 'AppData\Local created for Electron caches'
Check ((Get-PortableDataRoot -AppDir $appA) -eq $dataA) 'data-root.ps1 agrees with the shim (default)'
Check ($rA.map['UPDATE_ORIGINAL_EXISTS'] -eq '0') 'app-update.yml renamed away'
Check ($rA.map['UPDATE_DISABLED_EXISTS'] -eq '1') 'app-update.yml.off exists'
Check (Test-Path (Join-Path $appA 'resources\app-update.yml.off')) 'disabled update file present on disk'

# -------- Scenario B: Chromium child process --------------------------------
Write-Host "`n== B: Chromium child (--type=renderer), default skip =="
$appB = New-App 'appB' @{ 'resources\app-update.yml' = 'x' }
$rB = Invoke-Probe -appDir $appB -probeArgs @('--type=renderer') -cwd $appB
Check ($rB.exit -eq 0) 'probe exited 0'
Check ($rB.map['DATA_EXISTS'] -eq '0') 'child: no data directory created'
Check ($rB.map['UPDATE_ORIGINAL_EXISTS'] -eq '1') 'child: update file untouched'
Check ([string]$rB.map['ENV_USERPROFILE'] -eq [string]$env:USERPROFILE) 'child: inherits USERPROFILE unchanged'

# -------- Scenario C: Node mode process, unified base -----------------------
Write-Host "`n== C: Node mode (ELECTRON_RUN_AS_NODE=1), unified base =="
$appC = New-App 'appC'
$rC = Invoke-Probe -appDir $appC -cwd $sandbox -env @{ 'ELECTRON_RUN_AS_NODE' = '1' }
Check ($rC.exit -eq 0) 'probe exited 0'
$dataC = Join-Path $appC 'data'
Check ($rC.map['DATA_EXISTS'] -eq '1') 'node: data directory created'
Check ($rC.map['ENV_USERPROFILE'] -eq $dataC) 'node: USERPROFILE -> DLL dir\data (cwd independent, unified root)'

# -------- Scenario D: portable.ini overrides ---------------------------------
Write-Host "`n== D: portable.ini overrides (custom dir + child redirect + re-enable updates) =="
$iniD = @"
[general]
dataDirName=portable-data
logLevel=2
[redirect]
skipChromiumChildren=0
USERPROFILE={base}
APPDATA={base}\RoamingX
LOCALAPPDATA={base}\LocalX
TEMP={base}\TEMPX
TMP={base}\TEMPX
ensure={base}\TEMPX
[updates]
disableOfficialUpdates=0
"@
$appD = New-App 'appD' @{ 'portable.ini' = $iniD; 'resources\app-update.yml.off' = 'was-disabled' }
$rD = Invoke-Probe -appDir $appD -probeArgs @('--type=renderer') -cwd $appD
Check ($rD.exit -eq 0) 'probe exited 0'
$dataD = Join-Path $appD 'portable-data'
Check ((Test-Path (Join-Path $appD 'portable-data'))) 'custom dataDirName respected'
Check ($rD.map['ENV_USERPROFILE'] -eq $dataD) 'custom base -> USERPROFILE'
Check ($rD.map['ENV_APPDATA'] -eq (Join-Path $dataD 'RoamingX')) 'custom APPDATA template'
Check ($rD.map['ENV_LOCALAPPDATA'] -eq (Join-Path $dataD 'LocalX')) 'custom LOCALAPPDATA template'
Check ($rD.map['ENV_TEMP'] -eq (Join-Path $dataD 'TEMPX')) 'custom TEMP template'
Check (Test-Path (Join-Path $dataD 'TEMPX')) 'custom ensure path created'
Check ($rD.map['UPDATE_ORIGINAL_EXISTS'] -eq '1') 'disabled update file restored when disable=0'
Check ($rD.map['UPDATE_DISABLED_EXISTS'] -eq '0') 'no .off file after restore'
Check ((Test-Path (Join-Path $appD 'portable-data\TEMPX\version.dll.log'))) 'custom log path written'
Check ((Get-PortableDataRoot -AppDir $appD) -eq $dataD) 'data-root.ps1 agrees with the shim (custom name)'

# -------- Scenario E: --type= lookalike must not be treated as child ---------
Write-Host "`n== E: --typewriter must not count as Chromium child =="
$appE = New-App 'appE' @{ 'resources\app-update.yml' = 'x' }
$rE = Invoke-Probe -appDir $appE -probeArgs @('--typewriter') -cwd $appE
Check ($rE.map['DATA_EXISTS'] -eq '1') 'redirect still applied for --typewriter'
Check ($rE.map['UPDATE_ORIGINAL_EXISTS'] -eq '0') 'update disabled for --typewriter'

# -------- Scenario F: requireElectron=1 on non-Electron layout ---------------
Write-Host "`n== F: requireElectron=1 skips non-Electron directory =="
$iniF = "[general]`r`nrequireElectron=1`r`nlogLevel=2`r`n"
$appF = New-App 'appF' @{ 'portable.ini' = $iniF; 'resources\app-update.yml' = 'x' }
$rF = Invoke-Probe -appDir $appF -cwd $appF
Check ($rF.map['DATA_EXISTS'] -eq '0') 'non-Electron: no data directory'
Check ($rF.map['UPDATE_ORIGINAL_EXISTS'] -eq '1') 'non-Electron: update file untouched'
Check (([string]$rF.map['ENV_USERPROFILE']) -eq [string]$env:USERPROFILE) 'non-Electron: environment unchanged'

# -------- Scenario G: requireElectron=1 on a real Electron marker ------------
Write-Host "`n== G: requireElectron=1 accepts resources\app.asar =="
$appG = New-App 'appG' @{ 'portable.ini' = $iniF; 'resources\app.asar' = 'stub'; 'chrome_100_percent.pak' = 'stub' }
$rG = Invoke-Probe -appDir $appG -cwd $appG
Check ($rG.map['DATA_EXISTS'] -eq '1') 'Electron marker: redirect applied'

# -------- Scenario H: absolute dataDirName = shared root ----------------------
# Mirrors the real layout: applications keep version.dll + portable.ini in their
# own directory and all point at the same absolute dataDirName. Each one then
# gets a subdirectory named after its own directory.
Write-Host "`n== H: absolute dataDirName -> shared root\<application directory name> =="
$rootH = Join-Path $sandbox 'UserData'
$appH = New-App 'CodeBuddy CN' @{ 'portable.ini' = "[general]`r`ndataDirName=$rootH`r`nlogLevel=2`r`n"; 'resources\app-update.yml' = 'x' }
$rH = Invoke-Probe -appDir $appH -cwd $appH
Check ($rH.exit -eq 0) 'probe exited 0'
$dataH = Join-Path $rootH 'CodeBuddy CN'
Check ($rH.map['DATA_EXISTS'] -eq '0') 'shared root: no data directory created next to the DLL'
Assert-Redirected $rH.map $dataH
Check (Test-Path -LiteralPath (Join-Path $dataH 'TEMP\version.dll.log')) 'shared root: shim log written under the redirected TEMP'
Check (Test-Path -LiteralPath (Join-Path $dataH 'AppData\Roaming') -PathType Container) 'shared root: AppData\Roaming created on the very first start'
Check (Test-Path -LiteralPath (Join-Path $dataH 'AppData\Local') -PathType Container) 'shared root: AppData\Local created on the very first start'
Check ($rH.map['UPDATE_ORIGINAL_EXISTS'] -eq '0') 'shared root: update file still disabled in the application directory'
Check ((Get-PortableDataRoot -AppDir $appH) -eq $dataH) 'data-root.ps1 agrees with the shim (shared root, name with spaces)'

# -------- Scenario I: several applications sharing one root --------------------
Write-Host "`n== I: applications pointing at the same root get separate directories =="
$iniI = "[general]`r`ndataDirName=$rootH`r`n"
$appI1 = New-App 'Qoder CN IDE' @{ 'portable.ini' = $iniI }
$appI2 = New-App 'DeepSeek Harness' @{ 'portable.ini' = "[general]`r`ndataDirName=$rootH\`r`n" }   # trailing backslash
$appI3 = New-App 'cursor' @{ 'portable.ini' = $iniI }
$rI1 = Invoke-Probe -appDir $appI1 -cwd $sandbox
$rI2 = Invoke-Probe -appDir $appI2 -cwd $sandbox
Check ($rI1.exit -eq 0) 'probe exited 0'
Check ($rI2.exit -eq 0) 'probe exited 0'
Assert-Redirected $rI1.map (Join-Path $rootH 'Qoder CN IDE')
Assert-Redirected $rI2.map (Join-Path $rootH 'DeepSeek Harness')
Check ((Get-PortableDataRoot -AppDir $appI2) -eq (Join-Path $rootH 'DeepSeek Harness')) 'data-root.ps1 tolerates a trailing backslash'

# A Chromium child process must not touch the shared root either.
$rI3 = Invoke-Probe -appDir $appI3 -probeArgs @('--type=renderer') -cwd $appI3
Check ($rI3.exit -eq 0) 'child: probe exited 0'
Check (-not (Test-Path -LiteralPath (Join-Path $rootH 'cursor'))) 'child: no directory created in the shared root'
Check ([string]$rI3.map['ENV_USERPROFILE'] -eq [string]$env:USERPROFILE) 'child: inherits USERPROFILE unchanged'

$names = @((Get-ChildItem -LiteralPath $rootH -Directory).Name | Sort-Object)
Check (($names -join '|') -eq 'CodeBuddy CN|DeepSeek Harness|Qoder CN IDE') 'shared root holds exactly one directory per application'

# -------- Scenario J: non-ASCII application / root names, UTF-16 ini ----------
Write-Host "`n== J: non-ASCII application and root names =="
# CJK characters spelled by code point to keep this script pure ASCII.
$appJName = (-join [char[]](0x4EE3, 0x7801)) + ' Tools'
$rootJ = Join-Path $sandbox (-join [char[]](0x7528, 0x6237, 0x6570, 0x636E))
$appJ = New-App $appJName @{ 'portable.ini' = "[general]`r`ndataDirName=$rootJ`r`n" }
$rJ = Invoke-Probe -appDir $appJ -cwd $appJ
Check ($rJ.exit -eq 0) 'probe exited 0'
$dataJ = Join-Path $rootJ $appJName
Assert-Redirected $rJ.map $dataJ
Check ((Get-PortableDataRoot -AppDir $appJ) -eq $dataJ) 'data-root.ps1 agrees with the shim (non-ASCII names)'

# The same configuration saved as UTF-16LE with BOM.
$appJ2 = New-App 'appJ2'
[IO.File]::WriteAllText((Join-Path $appJ2 'portable.ini'), "[general]`r`ndataDirName=$rootJ`r`n", [Text.Encoding]::Unicode)
$rJ2 = Invoke-Probe -appDir $appJ2 -cwd $appJ2
Check ($rJ2.map['ENV_USERPROFILE'] -eq (Join-Path $rootJ 'appJ2')) 'UTF-16 ini: shared root applied'
Check ((Get-PortableDataRoot -AppDir $appJ2) -eq (Join-Path $rootJ 'appJ2')) 'data-root.ps1 reads the UTF-16 ini'

# -------- Scenario K: non-absolute dataDirName keeps the original behaviour ----
Write-Host "`n== K: relative dataDirName stays relative to the DLL directory =="
$appK1 = New-App 'appK1' @{ 'portable.ini' = "[general]`r`ndataDirName=..\SharedRel`r`n" }
$appK2 = New-App 'appK2' @{ 'portable.ini' = "[general]`r`ndataDirName=..\SharedRel`r`n" }
$rK1 = Invoke-Probe -appDir $appK1 -cwd $appK1
$rK2 = Invoke-Probe -appDir $appK2 -cwd $appK2
$sharedRel = Join-Path $sandbox 'SharedRel'
Check ([IO.Path]::GetFullPath([string]$rK1.map['ENV_USERPROFILE']) -eq $sharedRel) 'relative path: still <dll dir>\..\SharedRel (no per-application directory)'
Check ([IO.Path]::GetFullPath([string]$rK2.map['ENV_USERPROFILE']) -eq $sharedRel) 'relative path: shared by both applications as before'
Check ((Get-PortableDataRoot -AppDir $appK1) -eq [string]$rK1.map['ENV_USERPROFILE']) 'data-root.ps1 agrees with the shim (relative path)'

# -------- Scenario L: absolute dataDirName written with forward slashes --------
Write-Host "`n== L: absolute dataDirName with forward slashes =="
$rootL = $sandbox.Replace('\', '/') + '/UserDataFwd'
$appL = New-App 'appL' @{ 'portable.ini' = "[general]`r`ndataDirName=$rootL`r`n" }
$rL = Invoke-Probe -appDir $appL -cwd $appL
$dataL = Join-Path $sandbox 'UserDataFwd\appL'
Assert-Redirected $rL.map $dataL
Check ((Get-PortableDataRoot -AppDir $appL) -eq $dataL) 'data-root.ps1 agrees with the shim (forward slashes)'

# -------- Scenario M: static VERSION.dll import loads the shim through the loader --
Write-Host "`n== M: static VERSION.dll import (how Electron applications load the shim) =="
$appM = New-App 'appM'
Copy-Item -LiteralPath (Join-Path $root 'build\import_probe.exe') -Destination (Join-Path $appM 'import_probe.exe')
$rM = Invoke-Probe -appDir $appM -exeName 'import_probe.exe'
Check ($rM.exit -eq 0) 'probe exited 0'
Check ($rM.map['VERSION_DLL_MAPPED'] -ieq (Join-Path $appM 'version.dll')) 'shim mapped from the application directory before main()'
Check ($rM.map['ENV_USERPROFILE'] -eq (Join-Path $appM 'data')) 'environment redirected'
Check (Test-Path -LiteralPath (Join-Path $appM 'data\TEMP')) 'data\TEMP created'

# -------- Scenario N: DependentLoadFlags hardened program ignores the shim ---------
Write-Host "`n== N: DependentLoadFlags=0x800 (WorkBuddy.exe style) ignores the shim =="
$appN = New-App 'appN'
Copy-Item -LiteralPath (Join-Path $root 'build\import_probe_hardened.exe') -Destination (Join-Path $appN 'import_probe_hardened.exe')
$rN = Invoke-Probe -appDir $appN -exeName 'import_probe_hardened.exe'
Check ($rN.exit -eq 0) 'probe exited 0'
Check ($rN.map['VERSION_DLL_MAPPED'] -ieq (Join-Path $env:SystemRoot 'System32\version.dll')) 'system version.dll mapped instead of the shim'
Check ([string]$rN.map['ENV_USERPROFILE'] -eq [string]$env:USERPROFILE) 'environment untouched'
Check (-not (Test-Path -LiteralPath (Join-Path $appN 'data'))) 'no data directory created'

# -------- Scenario O: compatibility check ------------------------------------------
Write-Host "`n== O: Get-ExeShimSupport =="
$plain = Get-ExeShimSupport -Path (Join-Path $root 'build\import_probe.exe')
$hardened = Get-ExeShimSupport -Path (Join-Path $root 'build\import_probe_hardened.exe')
$loaderless = Get-ExeShimSupport -Path (Join-Path $root 'build\probe.exe')
Check ($plain.Supported -and $plain.ImportsVersionDll -and $plain.Machine -eq 'x64' -and $plain.DependentLoadFlags -eq 0) 'import_probe.exe: x64, VERSION.dll import, no load flags -> supported'
Check (-not $hardened.Supported -and $hardened.DependentLoadFlags -eq 0x800 -and $hardened.Reason -match '^DependentLoadFlags=0x800') 'import_probe_hardened.exe: DependentLoadFlags=0x800 detected'
Check (-not $loaderless.Supported -and -not $loaderless.ImportsVersionDll -and $loaderless.Reason -match 'no static VERSION.dll import') 'probe.exe: no static VERSION.dll import -> not supported'
Check ((Get-ExeShimSupport -Path (Join-Path $root 'portable.ini')).Reason -match '^unreadable') 'non-PE file: reported as unreadable, no exception'

# -------- Scenario P: launcher mode (applications that ignore version.dll) --------
Write-Host "`n== P: portable-launch.exe redirects the environment for the real program =="
$rootP = Join-Path $sandbox 'LauncherRoot'
$linkP = Join-Path $sandbox 'LauncherProgramData\cache'
$appP = New-App 'Launcher App' @{
    'portable.ini' = @"
[general]
dataDirName=$rootP
logLevel=2
[redirect]
dirs=$linkP={base}\launcherCache
[launch]
exe=env_probe.exe
wait=1
showErrors=0
[env]
WORKBUDDY_CONFIG_DIR={base}\.workbuddy
"@
}
Copy-Item -LiteralPath (Join-Path $root 'build\portable-launch.exe') -Destination (Join-Path $appP 'portable-launch.exe')
Copy-Item -LiteralPath (Join-Path $root 'build\env_probe.exe') -Destination (Join-Path $appP 'env_probe.exe')
$rP = Invoke-Probe -appDir $appP -cwd $sandbox -exeName 'portable-launch.exe' `
    -probeArgs @('--echo=WORKBUDDY_CONFIG_DIR', '--echo=HOME', '--echo=HOMEDRIVE', '--echo=HOMEPATH', '--exit=7') `
    -env @{ 'HOME' = 'C:\Users\someone'; 'HOMEDRIVE' = 'C:'; 'HOMEPATH' = '\Users\someone' }
$dataP = Join-Path $rootP 'Launcher App'
$driveP = [IO.Path]::GetPathRoot($dataP)
Check ($rP.exit -eq 7) 'launcher returns the exit code of the program it started'
Check ($rP.map['EXE_DIR'] -eq $appP) 'launcher started the configured program'
Check ($rP.map['CWD'] -eq $appP) 'working directory is the launcher directory (independent of the caller)'
Check ($rP.map['ENV_USERPROFILE'] -eq $dataP) 'USERPROFILE redirected to the shared root'
Check ($rP.map['ENV_APPDATA'] -eq (Join-Path $dataP 'AppData\Roaming')) 'APPDATA redirected'
Check ($rP.map['ENV_LOCALAPPDATA'] -eq (Join-Path $dataP 'AppData\Local')) 'LOCALAPPDATA redirected'
Check ($rP.map['ENV_TEMP'] -eq (Join-Path $dataP 'TEMP')) 'TEMP redirected'
Check ($rP.map['EXTRA_WORKBUDDY_CONFIG_DIR'] -eq (Join-Path $dataP '.workbuddy')) '[env] variables are expanded and passed on'
Check ((Get-LinkTarget $linkP) -eq (Join-Path $dataP 'launcherCache')) 'launcher applies the [redirect] dirs junction before the program starts'
Check ($rP.map['EXTRA_HOME'] -eq $dataP) 'launcher: HOME follows the redirect'
Check ($rP.map['EXTRA_HOMEDRIVE'] -ieq $driveP.TrimEnd('\')) 'launcher: HOMEDRIVE follows the redirect'
Check ($rP.map['EXTRA_HOMEPATH'] -eq $dataP.Substring($driveP.Length - 1)) 'launcher: HOMEPATH follows the redirect'
foreach ($d in 'AppData\Roaming', 'AppData\Local', 'TEMP') {
    Check (Test-Path -LiteralPath (Join-Path $dataP $d) -PathType Container) ("launcher created " + $d)
}
Check (Test-Path -LiteralPath (Join-Path $dataP 'TEMP\portable-launch.log')) 'launcher log written'

Write-Host "`n== Q: launcher reports a missing program instead of failing silently =="
$appQ = New-App 'Launcher Missing' @{
    'portable.ini' = @"
[general]
dataDirName=data
logLevel=1
[launch]
exe=does-not-exist.exe
showErrors=0
"@
}
Copy-Item -LiteralPath (Join-Path $root 'build\portable-launch.exe') -Destination (Join-Path $appQ 'portable-launch.exe')
$rQ = Invoke-Probe -appDir $appQ -cwd $appQ -exeName 'portable-launch.exe'
Check ($rQ.exit -eq 3) 'missing program: exit code 3'
Check (Test-Path -LiteralPath (Join-Path $appQ 'data\TEMP\portable-launch.log')) 'missing program: reason written to the log'

# -------- Scenario R: directory junction redirect --------------------------------
Write-Host "`n== R: directory junction redirect (caches written outside the data root) =="

function New-DirsApp([string]$name, [string]$dirs) {
    New-App $name @{ 'portable.ini' = "[general]`r`ndataDirName=$rootR`r`nlogLevel=2`r`n[redirect]`r`ndirs=$dirs`r`n" }
}

$rootR = Join-Path $sandbox 'JunctionRoot'
$envRoot = Join-Path $sandbox 'EnvExpanded'
$sysTempDir = Join-Path $sandbox 'SystemTemp'
foreach ($p in (Join-Path $sandbox 'FakeProgramData'), $rootR, $envRoot, (Join-Path $sandbox 'OtherTarget')) { Remove-TestTree $p }
New-Item -ItemType Directory -Force -Path $sysTempDir | Out-Null

# R1: the path does not exist yet.
$link = Join-Path $sandbox 'FakeProgramData\QuarkCloudDrive\videoCache'
$appR = New-DirsApp 'appR' "$link={base}\videoCache"
$baseR = Get-PortableDataRoot -AppDir $appR
$target = Join-Path $baseR 'videoCache'
$rR = Invoke-Probe -appDir $appR -cwd $appR
Check ($rR.exit -eq 0) 'R1 probe exited 0'
Check ((Get-LinkTarget $link) -eq $target) 'R1 configured path is a junction to the target'
Check (Test-Path -LiteralPath $target -PathType Container) 'R1 target directory created'
Check ((Get-ShimLog $appR) -match 'dir redirect created:') 'R1 creation logged'
Set-Content -LiteralPath (Join-Path $link 'through-junction.txt') -Value 'x'
Check (Test-Path -LiteralPath (Join-Path $target 'through-junction.txt')) 'R1 writes through the junction land in the target'
Check ($rR.map['ENV_USERPROFILE'] -eq $baseR) 'R1 environment redirect still applied'

# R2: the next start must recognise its own junction instead of reporting a failure.
$rR2 = Invoke-Probe -appDir $appR -cwd $appR
$logR2 = Get-ShimLog $appR
Check ($rR2.exit -eq 0) 'R2 probe exited 0'
Check ((Get-LinkTarget $link) -eq $target) 'R2 junction still points to the target'
Check ($logR2 -match 'dir redirect already in place:') 'R2 existing junction is recognised as in place'
Check (-not ($logR2 -match 'dir redirect (failed|skipped)')) 'R2 no failure or skip is logged'
Check (Test-Path -LiteralPath (Join-Path $target 'through-junction.txt')) 'R2 data behind the junction is left alone'

# R3: the target was cleaned up (typical for a cache under %TEMP%): it is recreated.
Remove-TestTree $target
$rR3 = Invoke-Probe -appDir $appR -cwd $appR
Check ($rR3.exit -eq 0) 'R3 probe exited 0'
Check (Test-Path -LiteralPath $target -PathType Container) 'R3 missing target directory is recreated'
Set-Content -LiteralPath (Join-Path $link 'after-cleanup.txt') -Value 'y'
Check (Test-Path -LiteralPath (Join-Path $target 'after-cleanup.txt')) 'R3 junction is usable again after the target comes back'

# R4: an empty real directory at the path (what the application leaves behind) is converted.
$linkEmpty = Join-Path $sandbox 'FakeProgramData\QuarkCloudDrive\emptyCache'
New-Item -ItemType Directory -Force -Path $linkEmpty | Out-Null
$appR4 = New-DirsApp 'appR4' "$linkEmpty={base}\empty-target"
$null = Invoke-Probe -appDir $appR4 -cwd $appR4
Check ((Get-LinkTarget $linkEmpty) -eq (Join-Path (Join-Path $rootR 'appR4') 'empty-target')) 'R4 empty real directory becomes a junction'

# R5: a real directory that still holds data must never be replaced.
$busy = Join-Path $sandbox 'FakeProgramData\busy'
New-Item -ItemType Directory -Force -Path $busy | Out-Null
Set-Content -LiteralPath (Join-Path $busy 'keep.txt') -Value 'keep'
$appR5 = New-DirsApp 'appR5' "$busy={base}\busy-target"
$null = Invoke-Probe -appDir $appR5 -cwd $appR5
Check ((Test-Path -LiteralPath (Join-Path $busy 'keep.txt')) -and ($null -eq (Get-LinkTarget $busy))) 'R5 non-empty directory is not touched'
Check ((Get-ShimLog $appR5) -match 'dir redirect skipped, directory is not empty') 'R5 reason logged'

# R6: a junction to another target is not touched either.
$linkOther = Join-Path $sandbox 'FakeProgramData\otherLink'
$otherTarget = Join-Path $sandbox 'OtherTarget'
New-Item -ItemType Directory -Force -Path $otherTarget | Out-Null
$null = New-Item -ItemType Junction -Path $linkOther -Target $otherTarget
$appR6 = New-DirsApp 'appR6' "$linkOther={base}\wanted-target"
$null = Invoke-Probe -appDir $appR6 -cwd $appR6
Check ((Get-LinkTarget $linkOther) -eq $otherTarget) 'R6 a junction to another target is not touched'
Check ((Get-ShimLog $appR6) -match 'another link is in the way') 'R6 reason logged'

# R7: {temp} is the TEMP the program had before the redirect; %VAR% comes from the environment.
$linkEnv = Join-Path $sandbox 'FakeProgramData\envCache'
$linkTemp = Join-Path $sandbox 'FakeProgramData\tempCache'
$appR7 = New-DirsApp 'appR7' "$linkEnv=%QC_TEST_ROOT%\envCache;$linkTemp={temp}\videoCache"
$rR7 = Invoke-Probe -appDir $appR7 -cwd $appR7 -env @{ 'QC_TEST_ROOT' = $envRoot; 'TEMP' = $sysTempDir }
Check ($rR7.exit -eq 0) 'R7 probe exited 0'
Check ((Get-LinkTarget $linkEnv) -eq (Join-Path $envRoot 'envCache')) 'R7 %VAR% expanded in both paths'
Check ((Get-LinkTarget $linkTemp) -eq (Join-Path $sysTempDir 'videoCache')) 'R7 {temp} resolves to the system TEMP'

# R8: targets that a junction cannot hold, and unknown tokens, are refused without side effects.
$linkRelative = Join-Path $sandbox 'FakeProgramData\relativeCache'
$linkUnc = Join-Path $sandbox 'FakeProgramData\uncCache'
$appR8 = New-DirsApp 'appR8' "$linkRelative=relative\cache;$linkUnc=\\localhost\c$\nowhere\x"
$null = Invoke-Probe -appDir $appR8 -cwd $appR8
Check (-not (Test-Path -LiteralPath $linkRelative) -and -not (Test-Path -LiteralPath $linkUnc)) 'R8 relative and UNC targets create nothing'
Check (@(Select-String -LiteralPath (Join-Path $rootR 'appR8\TEMP\version.dll.log') -Pattern 'dir redirect failed').Count -eq 2) 'R8 both refusals are logged as failures'
$linkToken = Join-Path $sandbox 'FakeProgramData\tokenCache'
$appR9 = New-DirsApp 'appR9' "$linkToken={unknown}\cache"
$null = Invoke-Probe -appDir $appR9 -cwd $appR9
Check (-not (Test-Path -LiteralPath $linkToken) -and ((Get-ShimLog $appR9) -match 'unknown token')) 'R9 unknown {token} is refused and logged'

# -------- Scenario S: HOME / HOMEDRIVE / HOMEPATH follow the redirect ------------------
Write-Host "`n== S: HOME, HOMEDRIVE and HOMEPATH follow the redirect when the launcher had them =="
$appS = New-App 'appS'
$dataS = Join-Path $appS 'data'
$rootS = [IO.Path]::GetPathRoot($dataS)
$rS = Invoke-Probe -appDir $appS -cwd $appS -env @{ 'HOME' = 'C:\Users\someone'; 'HOMEDRIVE' = 'C:'; 'HOMEPATH' = '\Users\someone' }
Check ($rS.exit -eq 0) 'S1 probe exited 0'
Check ($rS.map['ENV_HOME'] -eq $dataS) 'S1 HOME -> data root'
Check ($rS.map['ENV_HOMEDRIVE'] -ieq $rootS.TrimEnd('\')) 'S1 HOMEDRIVE -> drive of the data root'
Check ($rS.map['ENV_HOMEPATH'] -eq $dataS.Substring($rootS.Length - 1)) 'S1 HOMEPATH -> rest of the data root'

# A launcher without these variables gets none: the shim must not invent them.
$appS2 = New-App 'appS2'
$dataS2 = Join-Path $appS2 'data'
$rS2 = Invoke-Probe -appDir $appS2 -cwd $appS2 -env @{ 'HOME' = $null; 'HOMEDRIVE' = $null; 'HOMEPATH' = $null }
Check ([string]::IsNullOrEmpty([string]$rS2.map['ENV_HOME'])) 'S2 HOME stays unset'
Check ([string]::IsNullOrEmpty([string]$rS2.map['ENV_HOMEDRIVE'])) 'S2 HOMEDRIVE stays unset'
Check ([string]::IsNullOrEmpty([string]$rS2.map['ENV_HOMEPATH'])) 'S2 HOMEPATH stays unset'
Check ($rS2.map['ENV_USERPROFILE'] -eq $dataS2) 'S2 USERPROFILE still redirected'

# -------- Scenario T: Inno Setup updater handling --------------------------------------
Write-Host "`n== T: Inno Setup applications (Qoder CN IDE style) =="

function New-InnoApp([string]$name, [string]$iniText) {
    $files = @{
        'unins000.exe'            = 'fake uninstaller'
        'unins000.dat'            = 'fake uninstall log'
        'tools\inno_updater.exe'  = 'fake updater'
    }
    if ($iniText) { $files['portable.ini'] = $iniText }
    return New-App $name $files
}

# T1: default configuration disables the updater (it would delete the shim on update).
$appT = New-InnoApp 'appT' $null
$rT = Invoke-Probe -appDir $appT -cwd $appT
Check ($rT.exit -eq 0) 'T1 probe exited 0'
Check (-not (Test-Path -LiteralPath (Join-Path $appT 'tools\inno_updater.exe'))) 'T1 tools\inno_updater.exe removed'
Check (Test-Path -LiteralPath (Join-Path $appT 'tools\inno_updater.exe.portable-off')) 'T1 updater renamed to .portable-off (recoverable)'
Check ((Get-ShimLog $appT) -match 'Inno Setup updater disabled') 'T1 disabling is logged'
Check ($rT.map['ENV_USERPROFILE'] -eq (Join-Path $appT 'data')) 'T1 environment still redirected'

# T2: disableInnoUpdates=0 keeps the updater, and a previously disabled one is restored.
$appT2 = New-InnoApp 'appT2' "[general]`r`ndataDirName=data`r`nlogLevel=2`r`n[updates]`r`ndisableInnoUpdates=0`r`n"
$rT2 = Invoke-Probe -appDir $appT2 -cwd $appT2
Check ($rT2.exit -eq 0) 'T2 probe exited 0'
Check (Test-Path -LiteralPath (Join-Path $appT2 'tools\inno_updater.exe')) 'T2 updater kept when disableInnoUpdates=0'
$offT2 = Join-Path $appT2 'tools\inno_updater.exe.portable-off'
Rename-Item -LiteralPath (Join-Path $appT2 'tools\inno_updater.exe') -NewName 'inno_updater.exe.portable-off'
$rT3 = Invoke-Probe -appDir $appT2 -cwd $appT2
Check (Test-Path -LiteralPath (Join-Path $appT2 'tools\inno_updater.exe')) 'T2 a previously disabled updater is renamed back'
Check (-not (Test-Path -LiteralPath $offT2)) 'T2 no .portable-off file is left'

# T4: a non-Inno application is not touched.
$appT4 = New-App 'appT4'
$null = New-Item -ItemType Directory -Force -Path (Join-Path $appT4 'tools') | Out-Null
Set-Content -LiteralPath (Join-Path $appT4 'tools\inno_updater.exe') -Value 'x'
$null = Invoke-Probe -appDir $appT4 -cwd $appT4
Check (Test-Path -LiteralPath (Join-Path $appT4 'tools\inno_updater.exe')) 'T4 updater left alone without unins000.exe/.dat'

# T5: the uninstall registration is repointed to the portable directory.
$appT5 = New-InnoApp 'appT5' "[general]`r`ndataDirName=data`r`n"
$oldDir = Join-Path $sandbox 'OldInstall\appT5'
New-Item -ItemType Directory -Force -Path $oldDir | Out-Null
Set-Content -LiteralPath (Join-Path $oldDir 'unins000.exe') -Value 'old'
$testKeyName = '{PORTABLE-SHIM-TEST-' + [guid]::NewGuid().ToString('N').Substring(0, 8) + '}_is1'
$testKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\' + $testKeyName
try {
    New-Item -Path $testKey -Force | Out-Null
    Set-ItemProperty -Path $testKey -Name 'DisplayName' -Value 'appT5 (User)'
    Set-ItemProperty -Path $testKey -Name 'InstallLocation' -Value ($oldDir + '\')
    Set-ItemProperty -Path $testKey -Name 'Inno Setup: App Path' -Value $oldDir
    Set-ItemProperty -Path $testKey -Name 'UninstallString' -Value ('"' + (Join-Path $oldDir 'unins000.exe') + '"')
    Set-ItemProperty -Path $testKey -Name 'DisplayIcon' -Value ((Join-Path $oldDir 'unins000.exe') + ',0')

    $report = @(Set-InnoInstallDir -TargetDir $appT5 -BackupDir (Join-Path $sandbox 'regbackup'))
    Check ($report.Count -eq 1) 'T5 the matching uninstall entry is found'
    Check ($report[0].OldPath -eq $oldDir) 'T5 the recorded old path is reported'

    $applied = @(Set-InnoInstallDir -TargetDir $appT5 -BackupDir (Join-Path $sandbox 'regbackup') -Apply)
    $props = Get-ItemProperty -LiteralPath $testKey
    Check ($applied.Count -eq 1 -and $applied[0].Changed) 'T5 repoint applied'
    Check ($props.InstallLocation -eq ($appT5 + '\')) 'T5 InstallLocation -> portable directory (trailing slash kept)'
    Check ($props.'Inno Setup: App Path' -eq $appT5) 'T5 Inno Setup: App Path -> portable directory'
    Check ($props.UninstallString -eq ('"' + (Join-Path $appT5 'unins000.exe') + '"')) 'T5 UninstallString -> portable uninstaller'
    Check ($props.DisplayIcon -eq ((Join-Path $appT5 'unins000.exe') + ',0')) 'T5 DisplayIcon -> portable uninstaller'
    Check ($applied[0].Backup -ne '' -and (Test-Path -LiteralPath $applied[0].Backup)) 'T5 a .reg backup was written'

    # A second run is a no-op.
    $again = @(Set-InnoInstallDir -TargetDir $appT5 -BackupDir (Join-Path $sandbox 'regbackup') -Apply)
    Check ($again.Count -eq 0) 'T5 entry already pointing here is left alone'
} finally {
    if (Test-Path -LiteralPath $testKey) { Remove-Item -Path $testKey -Recurse -Force }
}

Write-Host ''
if ($script:failures.Count -gt 0) {
    Write-Host ("FAILED: {0}/{1} checks failed" -f $script:failures.Count, $script:checks) -ForegroundColor Red
    $script:failures | ForEach-Object { Write-Host ("  - " + $_) }
    exit 1
}
Write-Host ("PASS: {0} checks" -f $script:checks) -ForegroundColor Green
exit 0
