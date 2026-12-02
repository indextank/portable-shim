# Inno Setup install registration redirection.
#
# An Inno Setup application (unins000.exe + unins000.dat next to the program) keeps
# the directory of its installation in the per-user uninstall registry key. Its
# updater installs into that recorded directory, not into the directory the program
# is started from. After copying such an application to a portable folder, the key
# still points at the old location, so every update lands there.
#
# This helper repoints those keys at the portable application directory.
# Dot-sourced by apply.ps1 and by the tests; not a standalone script.
#
# Note: an in-place Inno update empties the installation directory first (it
# deletes version.dll, portable.ini and backup folders). Redirecting the update is
# therefore only useful together with re-deploying the shim after each update; the
# shim disables the Inno updater by default (disableInnoUpdates=1).

function Test-InnoInstallation {
    param([Parameter(Mandatory = $true)][string]$TargetDir)
    return (Test-Path -LiteralPath (Join-Path $TargetDir 'unins000.exe')) -and
           (Test-Path -LiteralPath (Join-Path $TargetDir 'unins000.dat'))
}

function Get-InnoUninstallEntries {
    # Uninstall entries of the current user that carry the Inno Setup markers.
    $root = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall'
    if (-not (Test-Path -LiteralPath $root)) { return @() }
    $out = @()
    foreach ($child in (Get-ChildItem -LiteralPath $root -ErrorAction SilentlyContinue)) {
        $props = Get-ItemProperty -LiteralPath $child.PSPath -ErrorAction SilentlyContinue
        if (-not $props) { continue }
        $appPath = $null
        $installLocation = $null
        if ($props.PSObject.Properties['Inno Setup: App Path']) { $appPath = [string]$props.'Inno Setup: App Path' }
        if ($props.PSObject.Properties['InstallLocation']) { $installLocation = [string]$props.InstallLocation }
        $recorded = if ($appPath) { $appPath } else { $installLocation }
        if ([string]::IsNullOrWhiteSpace($recorded)) { continue }
        $out += [pscustomobject]@{
            Name            = $child.PSChildName
            KeyPath         = $child.PSPath
            RegPath         = 'HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\' + $child.PSChildName
            DisplayName     = $(if ($props.PSObject.Properties['DisplayName']) { [string]$props.DisplayName } else { '' })
            AppPath         = $appPath
            InstallLocation = $installLocation
            Recorded        = $recorded.TrimEnd('\')
        }
    }
    return $out
}

function Set-InnoInstallDir {
    <#
      Repoints Inno Setup uninstall entries whose recorded directory has the same
      folder name as $TargetDir (but is a different directory) to $TargetDir.
      Without -Apply it only reports what would change.
    #>
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [string]$BackupDir,
        [switch]$Apply
    )

    $target = (Resolve-Path -LiteralPath $TargetDir).Path.TrimEnd('\')
    $targetName = Split-Path -Leaf $target
    if (-not (Test-InnoInstallation -TargetDir $target)) { return @() }

    $results = @()
    foreach ($entry in (Get-InnoUninstallEntries)) {
        $old = $entry.Recorded
        $oldName = Split-Path -Leaf $old
        if ($oldName -ine $targetName) { continue }
        if ($old.TrimEnd('\') -ieq $target) { continue }

        # Only entries that really describe an Inno installation of this program.
        $looksLikeInstall = (Test-Path -LiteralPath (Join-Path $old 'unins000.exe')) -or
                            (Test-Path -LiteralPath (Join-Path $old 'unins000.dat')) -or
                            (-not (Test-Path -LiteralPath $old))
        if (-not $looksLikeInstall) { continue }

        $result = [pscustomobject]@{
            Name     = $entry.Name
            Display  = $entry.DisplayName
            OldPath  = $old
            NewPath  = $target
            Backup   = ''
            Changed  = $false
            Error    = ''
        }

        if ($Apply) {
            try {
                if ($BackupDir) {
                    New-Item -ItemType Directory -Force -Path $BackupDir | Out-Null
                    $safe = ($entry.Name -replace '[^A-Za-z0-9._-]', '_')
                    $file = Join-Path $BackupDir ('uninstall-' + $safe + '.reg')
                    $null = reg export $entry.RegPath $file /y 2>&1
                    if (Test-Path -LiteralPath $file) { $result.Backup = $file }
                }

                $props = Get-ItemProperty -LiteralPath $entry.KeyPath -ErrorAction Stop
                $hadTrailingSlash = $entry.InstallLocation -and $entry.InstallLocation.EndsWith('\')

                if ($props.PSObject.Properties['InstallLocation']) {
                    $value = if ($hadTrailingSlash) { $target + '\' } else { $target }
                    Set-ItemProperty -LiteralPath $entry.KeyPath -Name 'InstallLocation' -Value $value
                }
                if ($props.PSObject.Properties['Inno Setup: App Path']) {
                    Set-ItemProperty -LiteralPath $entry.KeyPath -Name 'Inno Setup: App Path' -Value $target
                }
                $uninsQuoted = '"' + (Join-Path $target 'unins000.exe') + '"'
                if ($props.PSObject.Properties['UninstallString']) {
                    Set-ItemProperty -LiteralPath $entry.KeyPath -Name 'UninstallString' -Value $uninsQuoted
                }
                if ($props.PSObject.Properties['QuietUninstallString']) {
                    Set-ItemProperty -LiteralPath $entry.KeyPath -Name 'QuietUninstallString' -Value ($uninsQuoted + ' /SILENT')
                }
                if ($props.PSObject.Properties['DisplayIcon']) {
                    $icon = [string]$props.DisplayIcon
                    if ($icon -and $old -and $icon.StartsWith($old, [StringComparison]::OrdinalIgnoreCase)) {
                        $icon = $target + $icon.Substring($old.Length)
                        Set-ItemProperty -LiteralPath $entry.KeyPath -Name 'DisplayIcon' -Value $icon
                    }
                }
                $result.Changed = $true
            } catch {
                $result.Error = $_.Exception.Message
            }
        }

        $results += $result
    }
    return $results
}
