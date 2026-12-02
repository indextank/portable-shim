# Electron 应用便携化环境 shim（`version.dll`）

[English](README.md) | **简体中文**

把 `version.dll` 放在 Electron 应用主程序旁边就能生效——Windows 上
Electron/Chromium 会静态导入 `VERSION.dll`，所以本地这一份会在任何应用代码
执行之前被加载。随后 shim 会：

1. **把 `version.dll` 的 17 个导出全部转发**给 `C:\Windows\System32\version.dll`
   （首次调用时惰性初始化，由 `tests/run-tests.ps1` 验证）。
2. **把环境变量重定向到便携数据根**并创建目标目录：默认 `<app>\data`
   （可配置）。若 `dataDirName` 写成绝对路径（如 `D:\UserData`），则共用根目录：
   每个应用在其中以自身所在目录名单独建子目录，例如
   `D:\Common\CodeTools\CodeBuddy CN` 会得到 `D:\UserData\CodeBuddy CN`。应用的
   所有进程共用同一根目录（Chromium 子进程继承已经改好的环境）。
3. **默认禁用官方 electron-updater 配置**：`disableOfficialUpdates=1` 时，进程
   启动时把 `resources\app-update.yml` 改名为 `app-update.yml.off`。设为 `0` 则
   保留/启用应用自己的更新器。
4. **启动器模式**，适用于永远加载不到 shim 的应用（它们用
   `/DEPENDENTLOADFLAG:0x800` 链接，见下文 `portable-launch.exe`）：启动器把同一份
   `portable.ini` 应用到自己的环境，然后启动真正的程序。
5. **用目录联接迁移固定缓存目录**（`[redirect] dirs`），用于任何环境变量都控制
   不了的缓存，例如夸克网盘的
   `D:\ProgramData\QuarkCloudDrive\videoCache` -> `%TEMP%\videoCache`。

## 构建

依赖：Visual Studio 2022 C++ 生成工具 + Windows 10/11 SDK。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run-tests.ps1
```

`dist\` 只放要部署的两个文件：`version.dll` 和 `portable.ini`。测试程序编译到
`build\`（`probe.exe`、`import_probe.exe`、`import_probe_hardened.exe`、
`env_probe.exe`），同时产出 `build\portable-launch.exe`（启动器模式，见下文）。

测试会在 `tests\sandbox` 下创建隔离的“应用”目录，把 shim 加载进 `probe.exe`
进程并模拟 Electron 命令行，验证：

- 环境重定向（`USERPROFILE`、`APPDATA`、`LOCALAPPDATA`、`TEMP`、`TMP`）
- 数据根统一，且与当前工作目录无关
- `USERPROFILE`、`APPDATA`、`LOCALAPPDATA` 和 `TEMP`/`TMP` 都被重定向，且目标
  目录在应用运行前就创建好（Electron 44 在 `APPDATA`/`LOCALAPPDATA` 尚不存在时
  会解析 `userData` 失败）
- 只预创建重定向目标（不会顺手建 `Documents`，也不会建 `AppData\LocalLow`）
- Chromium 子进程（`--type=...`）不重复重定向
- `portable.ini` 的各种覆盖（自定义目录、模板、ensure 列表、更新策略）
- 官方更新文件的改名/还原
- `requireElectron` 探测
- 共用数据根：绝对路径 `dataDirName` 得到 `<dataDirName>\<应用目录名>`，一应用
  一目录（含空格 / 非 ASCII 名字、结尾反斜杠、正斜杠、UTF-16 编码的
  `portable.ini`）；DLL 旁边不产生任何东西
- 纯名称与相对路径（`data`、`..\SharedRel`）保持原有行为
- 加载路径：静态导入 `VERSION.dll` 的程序会从应用目录加载 shim，而用
  `/DEPENDENTLOADFLAG:0x800` 链接的程序会忽略它
- 启动器模式：`portable-launch.exe` 重定向它启动的程序的环境（共用根、`[env]`
  额外变量、工作目录、退出码、目标不存在）
- 目录联接：为 `[redirect] dirs` 创建、写入落到目标、下次启动能识别（不记失败
  日志）、清理后目标重新创建、空真实目录被转换、非空目录或指向他处的联接不动；
  `%VAR%` / `{temp}` 展开；相对路径和 UNC 目标被拒绝
- Inno Setup 更新器：默认禁用（改名、记日志，`disableInnoUpdates=0` 时还原），
  卸载注册项被改写并留 `.reg` 备份
- `HOME` / `HOMEDRIVE` / `HOMEPATH` 在启动环境定义了它们时跟随重定向（git、shell
  会先看它们再看 `USERPROFILE`）
- 17 个导出齐全，且真实转发到系统 DLL

## 部署（DeepSeek Harness 或任意 Electron 应用）

应用必须**完全关闭**（包括托盘图标）；`version.dll` 会被映射进每个正在运行的
进程。无论用 `apply.ps1` 还是手工复制，应用目录最终只需要 `version.dll` 和
`portable.ini`。

```powershell
# 不指定时，安装目录默认是本项目目录的上一级
powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1
# 或显式指定：
powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1 -TargetDir "D:\apps\MyElectronApp"
```

`apply.ps1` 会：

- 目标目录里有进程在跑时拒绝执行；
- 先检查该目录里有没有程序能加载 `version.dll`，全都不能时拒绝部署（见下文
  「有些程序永远加载不到 shim」）；`-SkipCompatibilityCheck` 可跳过检查强制部署；
- 把现有的 `version.dll` / `portable.ini` 备份到
  `<target>\portable-shim-backup\<时间戳>\`；
- 复制新的 `version.dll`；
- 只有还没有配置时才复制默认 `portable.ini`；
- 打印按 `portable.ini` 解析出的、shim 将使用的数据根。

启动应用后验证：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\verify-after-restart.ps1
```

回滚：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\rollback.ps1
```

## 配置（`portable.ini`）

每个进程启动时都会从 shim 所在目录读取该文件。文件不存在 = 使用内置默认值
（所有重定向开启、官方更新禁用、数据目录名为 `data`、日志写到
`<TEMP>\version.dll.log`）。

| 区段 | 键 | 默认值 | 说明 |
|---|---|---|---|
| general | `dataDirName` | `data` | 纯名称或相对路径：数据目录在 DLL 旁边的子目录（原有行为）。绝对路径：共用根，数据落到 `<dataDirName>\<应用目录>`（见下文） |
| general | `logLevel` | `1` | `0` 关闭，`1` 仅警告/错误，`2` 详细 |
| general | `requireElectron` | `0` | `1` = 仅当目录看起来是打包后的 Electron 应用时才生效 |
| redirect | `enabled` | `1` | `0` = 完全不修改环境变量 |
| redirect | `skipChromiumChildren` | `1` | `1` = Chromium 子进程（`--type=...`）继承环境，不重复重定向 |
| redirect | `USERPROFILE`、`APPDATA`、`LOCALAPPDATA`、`TEMP`、`TMP` | 见模板 | 目标模板；支持 `{base}` / `{moduleDir}` 占位符；留空 = 不改动 |
| redirect | `ensure` | `{base}\TEMP` | 启动时确保存在的目录，分号分隔 |
| redirect | `dirs` | 空 | `<源目录>=<目标目录>` 对（分号分隔）：在 `<源目录>` 建立目录联接，源目录必须是应用真正使用的那个完整路径。支持 `{base}`、`{moduleDir}`、`{temp}`（系统 TEMP）与 `%VAR%` |
| updates | `disableOfficialUpdates` | `1` | `1` = 把 `app-update.yml` 改名为 `.off`；`0` = 保留/还原 |
| updates | `updateFileName` | `app-update.yml` | 官方更新器配置文件名 |
| updates | `disabledSuffix` | `.off` | 禁用时使用的后缀 |
| updates | `disableInnoUpdates` | `1` | Inno Setup 类应用（`unins000.exe`/`.dat`）：`1` = 把 `tools\inno_updater.exe` 改名为 `.portable-off`；`0` = 保留更新（需 `apply.ps1 -InnoUpdates module`，见下文） |

默认产生的目录结构（所有进程统一）：

```text
<app>\data\
  TEMP\                                (预创建；也是 shim 日志目录)
  AppData\Roaming\                     (预创建；Electron appData / userData)
  AppData\Local\                       (预创建；Electron 缓存)
```

### 共用数据根（`dataDirName` 为绝对路径）

每个带 `version.dll` + `portable.ini` 的应用都可以把数据放在同一个公共根下，而
不是自己的目录里。把 `dataDirName` 设为绝对路径，每个应用就会在其中得到一个以
“放着它的 `version.dll` 和 `portable.ini` 的目录名”命名的子目录：

```ini
[general]
dataDirName=D:\UserData
```

```text
D:\Common\CodeTools\CodeBuddy CN\   (version.dll, portable.ini)  ->  D:\UserData\CodeBuddy CN\
D:\Common\CodeTools\Qoder CN IDE\   (version.dll, portable.ini)  ->  D:\UserData\Qoder CN IDE\
D:\Common\CodeTools\cursor\         (version.dll, portable.ini)  ->  D:\UserData\cursor\
```

根目录与应用子目录在第一次启动时创建，同时创建 `AppData\Roaming` 和
`AppData\Local`；应用目录名里的空格和非 ASCII 字符原样保留。子目录下的结构与
`<app>\data` 相同（预创建 `TEMP\`，`AppData\...` 由应用使用）。

- 纯名称（`data`、`portable-data`）和相对路径保持原有行为：数据目录仍相对 DLL
  目录。
- 把已有安装迁到共用根**不会**自动迁移数据。请在应用关闭时先把 `<app>\data` 移到
  `<dataDirName>\<app>`，否则应用会以空档案启动。（DeepSeek Harness 还会在自己
  首次启动时导入旧的 `<app>\data`——让它跑完，它会复制好几个 GB。）

## 启动器模式（`portable-launch.exe`）

有些应用永远加载不到 shim：`WorkBuddy.exe` 5.11.3 用 `/DEPENDENTLOADFLAG:0x800`
链接，Windows 只从 `System32` 解析它的导入。对这类程序，把
`build\portable-launch.exe` 放到程序旁边，由它在程序启动前应用重定向：

1. 把 `portable-launch.exe` 复制到应用目录；
2. 在 `portable.ini`（shim 读的同一个文件）里加 `[launch]` 段：

   ```ini
   [launch]
   exe=WorkBuddy.exe
   wait=1
   showErrors=1
   ```

3. 把快捷方式、`workbuddy://` 协议处理程序以及任何自启动项都指向
   `portable-launch.exe`，而不是程序本体；
4. 用启动器启动一次，并在应用关闭时把旧数据（`%USERPROFILE%\.workbuddy`、
   `%USERPROFILE%\WorkBuddy`……）迁到 `<dataDirName>\<应用目录>`。

启动器同样会应用 `[updates]` 策略，等待程序结束并返回它的退出码。
`verify-after-restart.ps1` 能识别该模式，改为检查启动器目标而不是 DLL 导入。

说明：

- 启动器只为自己启动的程序设置变量；该程序的子进程会继承。不影响其他程序。
- `[env]` 可以追加自定义变量，例如 `WORKBUDDY_CONFIG_DIR={base}\.workbuddy`。
- 应用升级替换了程序文件也照常可用，因为快捷方式指向启动器，而不是程序文件。

## 重定向固定缓存目录（目录联接）

有些应用会把缓存写到任何环境变量都搬不走的路径。`[redirect] dirs` 会在程序启动
前在该路径建立目录联接，于是应用实际写进目标目录：

```ini
[redirect]
; <源目录>=<目标目录>，分号分隔；支持 {base} {moduleDir} {temp} 和 %VAR%
dirs=D:\ProgramData\QuarkCloudDrive\videoCache={temp}\videoCache
```

**`<源目录>` 必须是应用真正使用的那个完整路径。** 不要用环境变量去推导：先不加
规则启动一次，看目录实际出现在哪里。（`{temp}` 是这个程序在没有重定向时会看到的
TEMP，即系统 TEMP。）

夸克网盘（`D:\Common\QuarkCloudDrive`，它是 Chromium 应用，但根目录的
`quark_cloud_drive.exe` 通过 SxS 清单加载自己那批带版本号的文件，所以 shim 要放在
根目录）是很有说明性的例子：

- 根目录里的 `version.dll` + `portable.ini` 会重定向用户数据和日志
  （`%LOCALAPPDATA%\QuarkCloudDrive` -> `<root>\<app>\AppData\Local`，……）。
- 它的视频缓存永远是 `<盘符>:\ProgramData\QuarkCloudDrive\videoCache`。这个盘符是
  应用自己挑的——实测：TEMP 目录、`ProgramData` 环境变量、剩余空间最大的盘，都
  不影响它（本机是 `D:`，也就是程序安装所在的盘）。所以用 `%ProgramData%`
  （= `C:\ProgramData`）写规则没有效果，联接必须落在真实路径上。
- 联接需要它的父目录，所以 `D:\ProgramData\QuarkCloudDrive\` 仍然存在，但里面只有
  这个联接。视频数据落到 `%TEMP%\videoCache`。

这套特性的规则：

- 目标目录每次启动都会重新创建（`%TEMP%` 下的缓存会被时不时清掉；悬空的联接会让
  应用出错）；
- 路径上是空真实目录（应用留下的）会被转换；仍然有数据的目录永远不会被替换；
- 指向其他目标的联接永远不会被动；
- 每一条被跳过或失败的规则都会连同原因写进 shim 日志，`verify-after-restart.ps1`
  会把每条规则报告为 `dir redirect '<name>' -> ...`；
- 目录联接需要 NTFS 和对父目录的写权限，不需要管理员权限。

## Inno Setup 类应用（`Qoder CN IDE` 风格）

Inno Setup 打包的程序（程序旁边有 `unins000.exe` + `unins000.dat`）不使用
`app-update.yml`。它们在 `tools\inno_updater.exe` 自带更新器（例如 Qoder CN IDE
1.42.1），它会：

1. **装到卸载注册表项里记录的目录**
   （`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\{...}_is1` →
   `InstallLocation` / `Inno Setup: App Path`）。所以复制出来的便携目录永远收不到
   更新——每次更新都落到原位置，通常是 `%LOCALAPPDATA%\Programs\<app>`；并且
2. **在复制新文件前清空安装目录**——实测：它连 `version.dll`、`portable.ini` 和
   `portable-shim-backup` 目录一起删掉，随后重启应用时没有 shim，那次会话就是未
   重定向的。

因为第 (2) 点，原地自动更新无法让便携 shim 继续工作，所以默认禁用更新器：
`disableInnoUpdates=1` 会在每次启动时把 `tools\inno_updater.exe` 改名为
`inno_updater.exe.portable-off`（可恢复、有日志，设为 `0` 时改回）。应用照常
工作；只是它的更新检查会失败。

如果确实要更新：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\apply.ps1 -TargetDir "D:\Common\CodeTools\Qoder CN IDE" -InnoUpdates module
```

这会把 `disableInnoUpdates=0`，并把与应用目录同名的卸载注册表项改指向应用目录，
同时把 `.reg` 备份放到 `portable-shim-backup\<时间戳>\inno-registry\`。之后更新会
原地安装——但每次更新都会删掉 `version.dll` 和 `portable.ini`，所以事后要重新跑
一次 `apply.ps1`，而且安装器触发的重启会有一次会话没有重定向。

`verify-after-restart.ps1` 会报告更新器状态。`HKLM` 下的注册表项（全机安装）没有
管理员权限改不了；这种情况下只能禁用更新器，或者让更新装到它的默认目录。

对 Inno Setup 应用，`apply.ps1` 把备份放在 `<数据根>\portable-shim-backup\` 而不是
应用目录：更新器会清空应用目录，存在那里的备份会被删掉（已实测）。

## 已知限制 / 注意事项

- **有些程序永远加载不到 shim。** Windows 只有在程序是 x64、导入了
  `VERSION.dll`、且没有用 `/DEPENDENTLOADFLAG` 把自身目录排除掉时，才会映射本地
  的 `version.dll`。`WorkBuddy.exe`（5.11.3）设了 `DependentLoadFlags=0x800`
  （`LOAD_LIBRARY_SEARCH_SYSTEM32`）：它的导入只从 `System32` 解析，放在旁边的
  shim 被静默忽略——没有重定向、没有日志、没有报错。`apply.ps1` 会拒绝这类目录，
  `verify-after-restart.ps1` 会报出原因；这类程序请用上面的**启动器模式**。
  WorkBuddy 认 `WORKBUDDY_CONFIG_DIR`、`WORKBUDDY_DATA_DIR` 和
  `WORKBUDDY_USER_DATA_DIR`，它的 `os.homedir()` 跟随 `USERPROFILE`。
- **Electron 的 userData 不在数据根下。** Electron 通过 Windows Known Folder
  （`%USERPROFILE%\AppData\Roaming`）解析 `appData`，所以当
  `USERPROFILE=<app>\data` 时 userData 落在 `data\AppData\Roaming\<app 名>`。用
  共用根时落在 `<dataDirName>\<app>\AppData\Roaming\<app 名>`。不修改应用的
  情况下，环境变量重定向无法把它搬到 `data\<app 名>`。
- **只禁用 electron-updater 风格的更新**（存在 `resources\app-update.yml`）。
  Squirrel.Windows / 其他更新器不在覆盖范围内。
- **改名后的 `app-update.yml` 可能让应用的更新器陷入失败重试循环。** 改名只是去掉
  electron-updater 用来读 `updaterCacheDirName` 的那个文件，并不能阻止应用自己的
  更新检查。应用若通过自己的接口（或 `setFeedURL`）查到新版本后调用
  `autoUpdater.downloadUpdate()`，每次都会以 `ENOENT ... app-update.yml` 失败；
  如果它对下载失败不延时重试，更新器就会以约 15 次/秒空转：
  `checking → update-available → downloading → ENOENT → re-check`。已在
  **ZCode 4.1.x**（2026-12）观察到：它的 `download-failed` 处理器会立刻再调
  `checkForUpdates()`。症状：标题栏的更新胶囊（文字“更新”）反复挂载/卸载，应用
  日志以约 1.2 MB/分钟增长（每天 500 MB），CPU 空转。处理办法：保留改名（防止
  手动更新覆盖便携目录），但关掉应用自己的“自动下载”开关——ZCode：设置里的
  “自动下载并安装更新”，或 `<数据根>\ZCode\.zcode\v2\setting.json` 里的
  `autoDownloadAndInstallUpdates: false`（改完立即生效，无需重启）。之后应用每
  2 分钟查一次，状态停在 `update-available`，胶囊不再闪。如果更新器的自动安装是
  该应用唯一的升级方式，就把改名的文件还原。`find-update-loop.ps1` 可以从应用日志
  里判定这种模式。
- 应用目录**只读**时（例如在 `Program Files` 下），改名更新文件会失败（有日志），
  但环境重定向仍然生效。便携目录应当对用户可写。
- Chromium 子进程默认跳过，因为它们继承浏览器进程的环境。只有子进程以不同环境
  启动时才设 `skipChromiumChildren=0`。
- shim **未签名**。部分杀软/EDR 可能拦截本地放置的 `version.dll`；要广泛分发请
  签名。
- 便携应用默认禁用官方自动更新。升级时把新的应用包解压覆盖到便携目录（见规划中的
  `electron-builder-checked` 工具），这样会保留 `data\`、`version.dll` 和
  `portable.ini`。
- 对本 DeepSeek Harness 目录树采用“统一数据根”的决定：Node host/runner 进程现在
  也用 `<install>\data`，所以原先按 profile 的数据根
  （`data\.dsh\profiles\desktop\data`）不再被环境选中。删除旧 profile 数据目录
  **之前**必须先迁移现网会话数据。

## 当前构建

- `dist\version.dll`：226816 字节，SHA-256 `1A0847FF8671DD974F1339108AA1220A0B877337DDE79066B0802C4D419AA971`
  （创建重定向环境变量的目录、应用 `[redirect] dirs` 联接、处理 Inno Setup
  更新器；构建可复现，跑 `build.ps1` 可核对哈希）
- 导入表：仅 `KERNEL32.dll`
- 导出：17 个标准 `version.dll` 名称
- `build\portable-launch.exe`：201216 字节，SHA-256 `570147175BB033570A049B8DA595A9CFCD1E9C5FF950A60CEB8501897CC13ED5`
  （启动器模式：重定向 + `[launch]`/`[env]` + `dirs` + 更新策略，返回程序的
  退出码）
