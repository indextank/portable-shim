# Portable environment shim for Electron applications (`version.dll`)

**English** | [简体中文](README.zh-CN.md)

A drop-in `version.dll` that is placed next to an Electron application's main
executable. Electron/Chromium statically imports `VERSION.dll` on Windows, so the
local copy is loaded before any application code runs. The shim then:

1. **Forwards all 17 `version.dll` exports** to `C:\Windows\System32\version.dll`
   (lazy initialization on first use, verified by `tests/run-tests.ps1`).
2. **Redirects the environment to a portable data root** and creates the target
   directories: `<app>\data` by default (configurable). With an absolute
   `dataDirName` such as `D:\UserData` the root is shared: every application
   gets its own subdirectory named after its application directory, e.g.
   `D:\UserData\CodeBuddy CN` for `D:\Common\CodeTools\CodeBuddy CN`. All
   processes of the application share the same root (Chromium child processes
   inherit the already-modified environment).
3. **Disables the official electron-updater configuration by default**:
   `resources\app-update.yml` is renamed to `app-update.yml.off` at process
   start when `disableOfficialUpdates=1`. Set it to `0` to keep/enable the
   application's own updater.
4. **Launcher mode** for applications that can never load the shim (they are
   linked with `/DEPENDENTLOADFLAG:0x800`, see `portable-launch.exe` below):
   the launcher applies the same `portable.ini` to its own environment and then
   starts the real program.
5. **Relocates fixed cache directories** with directory junctions
   (`[redirect] dirs`), for caches that no environment variable controls, e.g.
   QuarkCloudDrive's `D:\ProgramData\QuarkCloudDrive\videoCache` -> `%TEMP%\videoCache`.

## Build

Requirements: Visual Studio 2022 C++ build tools + Windows 10/11 SDK.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run-tests.ps1
```

`dist\` holds only the two files that are deployed: `version.dll` and
`portable.ini`. The test programs are built to `build\` (`probe.exe`,
`import_probe.exe`, `import_probe_hardened.exe`, `env_probe.exe`) together with
`build\portable-launch.exe` (launcher mode, see below).

The tests create isolated "app" directories under `tests\sandbox`, load the shim
into `probe.exe` processes with simulated Electron command lines and verify:

- environment redirection (`USERPROFILE`, `APPDATA`, `LOCALAPPDATA`, `TEMP`, `TMP`)
- unified data root independent of current working directory
- `USERPROFILE`, `APPDATA`, `LOCALAPPDATA` and `TEMP`/`TMP` are redirected and
  their target directories are created before the application runs (Electron 44
  fails to resolve `userData` when `APPDATA`/`LOCALAPPDATA` do not exist yet)
- only the redirect targets are pre-created (no `Documents`, no `AppData\LocalLow`)
- Chromium child processes (`--type=...`) skip re-redirecting
- `portable.ini` overrides (custom directory, templates, ensure list, update policy)
- official update file renaming/restoring
- `requireElectron` detection
- shared data root: an absolute `dataDirName` gives
  `<dataDirName>\<application directory name>`, one directory per application
  (names with spaces / non-ASCII characters, trailing backslash, forward
  slashes, UTF-16 `portable.ini`); nothing is created next to the DLL
- plain names and relative paths (`data`, `..\SharedRel`) keep the original behaviour
- the loader path: a static `VERSION.dll` import maps the shim from the application
  directory, while a program linked with `/DEPENDENTLOADFLAG:0x800` ignores it
- launcher mode: `portable-launch.exe` redirects the environment of the program it
  starts (shared root, `[env]` extras, working directory, exit code, missing target)
- directory junctions: created for `[redirect] dirs`, written through, recognised
  again on the next start (no failure logged), target recreated after a cleanup,
  empty real directory converted, non-empty directory or a foreign link left
  alone; `%VAR%` / `{temp}` expansion; relative and UNC targets refused
- Inno Setup updater: disabled by default (renamed, logged, restored when
  `disableInnoUpdates=0`), uninstall registration repointed with a `.reg` backup
- `HOME` / `HOMEDRIVE` / `HOMEPATH` follow the redirect when the launching
  environment defines them (git, shells consult them before `USERPROFILE`)
- all 17 exports and real forwarding to the system DLL

## Deploy (DeepSeek Harness or any Electron app)

The application must be **fully closed** (including the tray icon); `version.dll`
is mapped into every running process. Whether you use `apply.ps1` or copy by
hand, the application directory only ever needs `version.dll` and `portable.ini`.

```powershell
# install dir defaults to the parent of this project folder
powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1
# or explicitly:
powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1 -TargetDir "D:\apps\MyElectronApp"
```

`apply.ps1`:

- refuses to run while any process from the target directory is running;
- checks which programs there can load `version.dll` and refuses when none can
  (see "Programs that never load the shim" below); `-SkipCompatibilityCheck` deploys anyway;
- backs up the existing `version.dll` / `portable.ini` to
  `<target>\portable-shim-backup\<timestamp>\`;
- copies the new `version.dll`;
- copies the default `portable.ini` only when no configuration exists yet;
- prints the data root the shim will use, resolved from `portable.ini`.

After starting the application, verify:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\verify-after-restart.ps1
```

Rollback:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\rollback.ps1
```

## Configuration (`portable.ini`)

The file is read from the shim's own directory on every process start. Missing
file = built-in defaults (all redirects enabled, official updates disabled,
`data` directory name, logs at `<TEMP>\version.dll.log`).

| Section | Key | Default | Meaning |
|---|---|---|---|
| general | `dataDirName` | `data` | Plain name or relative path: data directory next to the DLL (unchanged). Absolute path: shared root, data goes to `<dataDirName>\<application directory>` (see below) |
| general | `logLevel` | `1` | `0` off, `1` warnings/errors, `2` verbose |
| general | `requireElectron` | `0` | `1` = only act when the directory looks like a packaged Electron app |
| redirect | `enabled` | `1` | `0` = do not touch the environment |
| redirect | `skipChromiumChildren` | `1` | `1` = Chromium child processes (`--type=...`) inherit instead of redirecting |
| redirect | `USERPROFILE`, `APPDATA`, `LOCALAPPDATA`, `TEMP`, `TMP` | see template | Target templates; `{base}` / `{moduleDir}` tokens; empty = leave untouched |
| redirect | `ensure` | `{base}\TEMP` | Semicolon-separated directories created at startup |
| redirect | `dirs` | empty | `<link>=<target>` pairs (semicolon-separated): a directory junction is created at `<link>` - which must be the exact path the application uses. Supports `{base}`, `{moduleDir}`, `{temp}` (system TEMP) and `%VAR%` |
| updates | `disableOfficialUpdates` | `1` | `1` = rename `app-update.yml` to `.off`; `0` = leave/restore it |
| updates | `updateFileName` | `app-update.yml` | Official updater config file name |
| updates | `disabledSuffix` | `.off` | Suffix used when disabling |
| updates | `disableInnoUpdates` | `1` | Inno Setup apps (`unins000.exe`/`.dat`): `1` = rename `tools\inno_updater.exe` to `.portable-off`; `0` = keep updates (use `apply.ps1 -InnoUpdates module`, see below) |

Default resulting layout (unified for all processes):

```text
<app>\data\
  TEMP\                                (pre-created; also the shim log)
  AppData\Roaming\                     (pre-created; Electron appData / userData)
  AppData\Local\                       (pre-created; Electron caches)
```

### Shared data root (absolute `dataDirName`)

Every application that ships `version.dll` + `portable.ini` can keep its data
under one common root instead of inside its own directory. Set `dataDirName` to
an absolute path; each application then gets a subdirectory named after the
directory that contains its `version.dll` and `portable.ini`:

```ini
[general]
dataDirName=D:\UserData
```

```text
D:\Common\CodeTools\CodeBuddy CN\   (version.dll, portable.ini)  ->  D:\UserData\CodeBuddy CN\
D:\Common\CodeTools\Qoder CN IDE\   (version.dll, portable.ini)  ->  D:\UserData\Qoder CN IDE\
D:\Common\CodeTools\cursor\         (version.dll, portable.ini)  ->  D:\UserData\cursor\
```

The root and the application subdirectory are created on the first start, together
with `AppData\Roaming` and `AppData\Local`; spaces and non-ASCII characters in the
application directory name are kept as-is. The layout below the subdirectory is the
same as under `<app>\data` (`TEMP\` is pre-created, `AppData\...` is used by the
application).

- Plain names (`data`, `portable-data`) and relative paths keep the original
  behaviour: the data directory stays relative to the DLL directory.
- Moving an existing installation to a shared root does **not** migrate data by
  itself. With the application closed, move `<app>\data` to `<dataDirName>\<app>`
  first, otherwise the application starts with an empty profile. (DeepSeek
  Harness additionally imports a legacy `<app>\data` on its own first start -
  let it finish, it copies several GB.)

## Launcher mode (`portable-launch.exe`)

Some applications can never load the shim: `WorkBuddy.exe` 5.11.3 is linked with
`/DEPENDENTLOADFLAG:0x800`, so Windows resolves its imports from `System32` only.
For these, copy `build\portable-launch.exe` next to the program and let it apply
the redirect before the program starts:

1. copy `portable-launch.exe` into the application directory;
2. add a `[launch]` section to `portable.ini` (same file the shim reads):

   ```ini
   [launch]
   exe=WorkBuddy.exe
   wait=1
   showErrors=1
   ```

3. point the shortcuts, the `workbuddy://` protocol handler and any autostart
   entry at `portable-launch.exe` instead of the program;
4. start the application once with the launcher and migrate the previous data
   (`%USERPROFILE%\.workbuddy`, `%USERPROFILE%\WorkBuddy`, ...) into
   `<dataDirName>\<application directory>` while it is closed.

The launcher also applies the `[updates]` policy, waits for the program and
returns its exit code. `verify-after-restart.ps1` detects this mode and checks
the launcher target instead of the DLL import.

Notes:

- The launcher sets the variables for the program it starts; the program's own
  children inherit them. Nothing is changed for other programs.
- `[env]` adds variables of your own, e.g. `WORKBUDDY_CONFIG_DIR={base}\.workbuddy`.
- An application update that replaces the program keeps working, because the
  shortcuts point at the launcher, not at the program file.

## Redirecting a fixed cache directory (junction)

Some applications write caches to a path that no environment variable can move.
`[redirect] dirs` creates a directory junction there before the program starts, so
the application writes into the target instead:

```ini
[redirect]
; <link>=<target>, semicolon separated; {base} {moduleDir} {temp} and %VAR% work
dirs=D:\ProgramData\QuarkCloudDrive\videoCache={temp}\videoCache
```

**`<link>` must be the exact path the application uses.** Do not derive it from
environment variables: start the application once without a rule and look where
the directory really appears. (`{temp}` is the TEMP the program would have seen
without the redirect, i.e. the system TEMP.)

QuarkCloudDrive (`D:\Common\QuarkCloudDrive`, a Chromium application whose root
`quark_cloud_drive.exe` loads its versioned files through an SxS manifest, so the
shim belongs in the root) is the instructive case:

- `version.dll` + `portable.ini` in the application root redirect user data and
  logs (`%LOCALAPPDATA%\QuarkCloudDrive` -> `<root>\<app>\AppData\Local`, ...).
- Its video cache is always `<drive>:\ProgramData\QuarkCloudDrive\videoCache`.
  The application picks `<drive>` itself - measured: neither the TEMP directory,
  nor the `ProgramData` environment variable, nor the drive with the most free
  space has any influence (on this machine it is `D:`, the drive the program is
  installed on). So a rule with `%ProgramData%` (= `C:\ProgramData`) has no
  effect; the junction has to sit on the real path.
- The junction needs its parent directories: `D:\ProgramData\QuarkCloudDrive\`
  therefore still exists, but only holds the link. The video data lands in
  `%TEMP%\videoCache`.

Rules of the feature:

- the target directory is re-created on every start (a cache under `%TEMP%` gets
  cleaned now and then; a dangling junction would break the application);
- an empty real directory at the path (what the application leaves behind) is
  converted; a directory that still contains data is never replaced;
- a junction to a different target is never touched;
- every skipped or failed rule is written to the shim log with its reason, and
  `verify-after-restart.ps1` reports each rule as `dir redirect '<name>' -> ...`;
- junctions need NTFS and write access to the parent directory, not
  administrator rights.

## Inno Setup applications (`Qoder CN IDE` style)

Inno Setup packages (`unins000.exe` + `unins000.dat` next to the program) do not use
`app-update.yml`. They ship their own updater at `tools\inno_updater.exe` (e.g. Qoder CN
IDE, version 1.42.1), which:

1. **installs into the directory recorded in the uninstall registry key**
   (`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\{...}_is1` →
   `InstallLocation` / `Inno Setup: App Path`). A copied portable folder therefore
   keeps receiving no updates - every update lands in the original location, typically
   `%LOCALAPPDATA%\Programs\<app>`; and
2. **empties the installation directory before copying the new files in** - measured:
   it also removed `version.dll`, `portable.ini` and the `portable-shim-backup` folder,
   and the application is restarted afterwards without the shim, so that session runs
   unredirected.

Because of (2), an in-place automatic update cannot keep a portable shim working, so by
default the updater is disabled: `disableInnoUpdates=1` renames `tools\inno_updater.exe`
to `inno_updater.exe.portable-off` at every start (recoverable, logged, and renamed back
when set to `0`). The application keeps working; only its update check fails.

If updates are wanted anyway:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1 -TargetDir "D:\Common\CodeTools\Qoder CN IDE" -InnoUpdates module
```

This sets `disableInnoUpdates=0` and repoints matching uninstall registry entries
(same folder name as the application directory) to the application directory, with a
`.reg` backup under `portable-shim-backup\<timestamp>\inno-registry\`. Updates then
install in place - but every update deletes `version.dll` and `portable.ini`, so
`apply.ps1` has to be run again afterwards, and the relaunch that the installer performs
runs one session without the redirect.

`verify-after-restart.ps1` reports the updater state. Registry entries under `HKLM`
(machine-wide installations) cannot be changed without administrator rights; the
updater then either has to be disabled or the update installs to its default directory.

For Inno Setup applications `apply.ps1` keeps its backups under
`<data root>\portable-shim-backup\` instead of the application directory: the updater
empties that directory, which would delete a backup stored there (observed).

## Known limitations / notes

- **Some programs never load the shim.** Windows only maps the local `version.dll`
  when the program is x64, imports `VERSION.dll`, and was not linked with a
  `/DEPENDENTLOADFLAG` that leaves out its own directory. `WorkBuddy.exe` (5.11.3)
  sets `DependentLoadFlags=0x800` (`LOAD_LIBRARY_SEARCH_SYSTEM32`): its imports are
  resolved from `System32` only and the shim next to it is silently ignored - no
  redirect, no log, no error. `apply.ps1` refuses such directories and
  `verify-after-restart.ps1` reports the reason; use **launcher mode** above for
  them. WorkBuddy honours `WORKBUDDY_CONFIG_DIR`, `WORKBUDDY_DATA_DIR` and
  `WORKBUDDY_USER_DATA_DIR`, and its `os.homedir()` follows `USERPROFILE`.
- **Electron userData is not at the data root.** Electron resolves its `appData`
  through the Windows Known Folder (`%USERPROFILE%\AppData\Roaming`), so with
  `USERPROFILE=<app>\data` userData lands at `data\AppData\Roaming\<app name>`.
  With a shared root it lands at `<dataDirName>\<app>\AppData\Roaming\<app name>`.
  Environment-variable redirects cannot move it to `data\<app name>` without
  patching the application.
- **Only electron-updater style updates are disabled** (presence of
  `resources\app-update.yml`). Squirrel.Windows / other updaters are not covered.
- **A renamed `app-update.yml` can put an application's updater into a retry
  loop.** The rename only removes the file electron-updater reads for
  `updaterCacheDirName`; it does not stop the application's *own* update check.
  An application that checks for updates through its own API (or
  `setFeedURL`) and then calls `autoUpdater.downloadUpdate()` fails with
  `ENOENT ... app-update.yml` on every attempt. If it retries a failed download
  without backoff the updater spins at ~15 cycles/second:
  `checking → update-available → downloading → ENOENT → re-check`. Observed with
  **ZCode 4.1.x** (2026-12): its `download-failed` handler immediately calls
  `checkForUpdates()` again. Symptoms: the title-bar update pill (label `更新`)
  mounts and unmounts continuously, the application log grows ~1.2 MB/minute
  (500 MB/day), and CPU is burned. Fix: keep `app-update.yml` renamed (so a
  manual update cannot install over the portable directory) but turn off the
  application's own auto-download switch - ZCode: in-app 设置 → "自动下载并安装更新",
  or `autoDownloadAndInstallUpdates: false` in
  `<data root>\ZCode\.zcode\v2\setting.json` (picked up live, no restart needed).
  Then the app polls every 2 minutes and just keeps `update-available`; the pill
  stays put instead of flashing. Resume the renamed file if the application's
  updater is the only way it can be updated. `find-update-loop.ps1` detects this
  pattern from an application log.
- If the application directory is **read-only** (e.g. under `Program Files`),
  renaming the update file fails (logged) but the environment redirect still
  applies. Portable directories should be writable by the user.
- Chromium child processes are skipped by default because they inherit the
  browser process environment. Set `skipChromiumChildren=0` only if a child
  process is launched with a different environment.
- The shim is **unsigned**. Some antivirus/EDR products may flag a locally
  shipped `version.dll`; sign the build for wider distribution.
- Official auto-updates are disabled by default for portable applications.
  Updates must be applied by extracting the new application package over the
  portable directory (see the planned `electron-builder-checked` tool), which
  preserves `data\`, `version.dll` and `portable.ini`.
- For this DeepSeek Harness tree with the "unified data root" decision:
  Node host/runner processes also use `<install>\data` now, so the previous
  per-profile data root (`data\.dsh\profiles\desktop\data`) is no longer
  selected by the environment. Live session data must be migrated **before**
  deleting the old profile data directory.

## Current build

- `dist\version.dll`: 226816 bytes, SHA-256 `1A0847FF8671DD974F1339108AA1220A0B877337DDE79066B0802C4D419AA971`
  (creates the directories of the redirected environment variables, applies
  `[redirect] dirs` junctions, and handles Inno Setup updaters; the build is
  reproducible, run `build.ps1` to confirm the hash)
- Imports: `KERNEL32.dll` only
- Exports: the 17 standard `version.dll` names
- `build\portable-launch.exe`: 201216 bytes, SHA-256 `570147175BB033570A049B8DA595A9CFCD1E9C5FF950A60CEB8501897CC13ED5`
  (launcher mode: redirect + `[launch]`/`[env]` + `dirs` + update policy,
  returns the program's exit code)


