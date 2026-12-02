# Build the portable version.dll shim (and the test probe) with MSVC x64.
# Usage:  powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

$vcvarsCandidates = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat'
)
$vcvars = $vcvarsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) {
    $vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($path) { $vcvars = Join-Path $path 'VC\Auxiliary\Build\vcvars64.bat' }
    }
}
if (-not $vcvars -or -not (Test-Path $vcvars)) { throw 'vcvars64.bat not found (Visual Studio C++ build tools required).' }

New-Item -ItemType Directory -Force -Path (Join-Path $root 'build'), (Join-Path $root 'dist') | Out-Null

# dist\ holds only the two deployable files (version.dll, portable.ini); the test
# programs are built to build\ so they are never mistaken for something to deploy.
$cmd = @(
    "call `"$vcvars`" >nul",
    "cd /d `"$root`"",
    "rc /nologo /fo build\version.res src\version.rc",
    "cl /nologo /W4 /utf-8 /Brepro /LD /O2 /MT /EHsc /DUNICODE /D_UNICODE /Fo:build\ /Fd:build\ src\version_dll.cpp build\version.res /link /DEF:src\version.def /OUT:dist\version.dll /IMPLIB:build\version_dll.lib /PDB:build\version.dll.pdb /SUBSYSTEM:WINDOWS /MACHINE:X64",
    "cl /nologo /W4 /utf-8 /Brepro /O2 /MT /DUNICODE /D_UNICODE /Fo:build\probe.obj /Fe:build\probe.exe src\probe.cpp",
    "cl /nologo /W4 /utf-8 /Brepro /O2 /MT /DUNICODE /D_UNICODE /Fo:build\import_probe.obj /Fe:build\import_probe.exe src\import_probe.cpp",
    "cl /nologo /W4 /utf-8 /Brepro /O2 /MT /DUNICODE /D_UNICODE /Fo:build\import_probe_hardened.obj /Fe:build\import_probe_hardened.exe src\import_probe.cpp /link /DEPENDENTLOADFLAG:0x800",
    "cl /nologo /W4 /utf-8 /Brepro /O2 /MT /DUNICODE /D_UNICODE /Fo:build\launcher.obj /Fe:build\portable-launch.exe src\launcher.cpp /link /SUBSYSTEM:WINDOWS",
    "cl /nologo /W4 /utf-8 /Brepro /O2 /MT /DUNICODE /D_UNICODE /Fo:build\env_probe.obj /Fe:build\env_probe.exe src\env_probe.cpp"
) -join ' && '

cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }

Copy-Item -LiteralPath (Join-Path $root 'portable.ini') -Destination (Join-Path $root 'dist\portable.ini') -Force

Write-Host ''
Write-Host 'Build OK:'
Get-ChildItem (Join-Path $root 'dist') | Select-Object Name, Length | Format-Table -AutoSize
Write-Host "test programs (not part of the deployment): $(Join-Path $root 'build')  probe.exe, import_probe.exe, import_probe_hardened.exe, env_probe.exe"
Write-Host "launcher for applications that ignore version.dll: $(Join-Path $root 'build\portable-launch.exe')"

# Show exports for a quick sanity check.
$dumpbin = Join-Path (Split-Path $vcvars) '..\..\..\..\VC\Tools\MSVC'
cmd /c "call `"$vcvars`" >nul && dumpbin /exports `"$root\dist\version.dll`"" | Select-String -Pattern '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+\w+' | Select-Object -First 20




