# Resolve the portable data root exactly the way version.dll does.
# Dot-sourced by apply.ps1 and verify-after-restart.ps1; not a standalone script.
#
#   dataDirName = plain name / relative path  ->  <app dir>\<dataDirName>
#   dataDirName = absolute path               ->  <dataDirName>\<app dir name>
#
# Mirrors ResolveDataBase() in src\version_dll.cpp; keep both in sync.

function Get-PortableDataRoot {
    param(
        [Parameter(Mandatory = $true)][string]$AppDir,
        [string]$IniPath = (Join-Path $AppDir 'portable.ini')
    )

    # Same lookup as LoadConfig(): the key is case-insensitive and accepted with
    # no section or under [general] / [redirect] / [updates].
    $dataDirName = 'data'
    if (Test-Path -LiteralPath $IniPath) {
        $section = ''
        foreach ($line in (Get-Content -LiteralPath $IniPath -Encoding UTF8)) {
            $t = $line.Trim()
            if ($t -eq '' -or $t.StartsWith(';') -or $t.StartsWith('#')) { continue }
            if ($t.StartsWith('[')) {
                if ($t -match '^\[([^\]]*)\]') { $section = $Matches[1].Trim().ToLower() }
                continue
            }
            $i = $t.IndexOf('=')
            if ($i -lt 1 -or $section -notin @('', 'general', 'redirect', 'updates')) { continue }
            if ($t.Substring(0, $i).Trim().ToLower() -eq 'datadirname') {
                $dataDirName = $t.Substring($i + 1).Trim()
            }
        }
    }

    # ExpandTokens() in the shim turns "/" into "\" in every environment variable.
    if ($dataDirName -eq '') { return ($AppDir -replace '/', '\') }
    if ($dataDirName -notmatch '^(.:[\\/]|\\\\)') { return ((Join-Path $AppDir $dataDirName) -replace '/', '\') }

    $appDirName = (($AppDir.TrimEnd('\', '/') -split '[\\/]')[-1]) -replace '[<>:"/\\|?*]', '_'
    if ($appDirName -eq '') { return ($dataDirName -replace '/', '\') }
    return ((Join-Path $dataDirName $appDirName) -replace '/', '\')
}
