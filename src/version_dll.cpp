// version.dll — portable environment shim for Electron applications
//
// Purpose:
//   1. Forward all 17 version.dll exports to C:\Windows\System32\version.dll.
//   2. At DLL_PROCESS_ATTACH, redirect environment variables to a portable data
//      root derived from dataDirName:
//        plain name / relative path  ->  <dll dir>\<dataDirName>
//        absolute path               ->  <dataDirName>\<dll dir name>
//      (all processes of an application share the same root; Chromium child
//      processes inherit it).
//   3. Optionally disable the application's official electron-updater config by
//      renaming resources\app-update.yml to a disabled name.
//   4. Create the directory junctions of [redirect] dirs, for caches the
//      application keeps at a path no environment variable controls.
//
// Configuration: portable.ini next to this DLL. Missing file = built-in defaults.
//
// Build: see build.ps1 (MSVC x64, /MT, exports via version.def).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>
#include <vector>
#include <cstdarg>
#include <cstdio>
#include <cwchar>

#include "dir_redirect.h"

// ---------------------------------------------------------------------------
// logging
// ---------------------------------------------------------------------------

static std::wstring g_logPath;
static int g_logLevel = 1; // 0 off, 1 errors/warnings, 2 info

static void LogLine(int level, const wchar_t* fmt, ...) {
    if (g_logLevel < level || g_logPath.empty()) return;

    wchar_t msg[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(msg, _countof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[2400];
    _snwprintf_s(line, _countof(line), _TRUNCATE,
                 L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu] %ls\r\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                 st.wMilliseconds, (unsigned long)GetCurrentProcessId(), msg);

    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return;
    std::string utf8((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, line, -1, &utf8[0], n, nullptr, nullptr);

    HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    CloseHandle(h);
}

// ---------------------------------------------------------------------------
// small path / string helpers
// ---------------------------------------------------------------------------

static std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

static std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static bool IEq(const std::wstring& a, const wchar_t* b) {
    return _wcsicmp(a.c_str(), b) == 0;
}

static bool IsAbsPath(const std::wstring& p) {
    if (p.size() >= 3 && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) return true;
    if (p.size() >= 2 && (p[0] == L'\\' && p[1] == L'\\')) return true;
    return false;
}

static std::wstring DirName(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    if (p == std::wstring::npos) return std::wstring();
    return path.substr(0, p);
}

static std::wstring BaseName(const std::wstring& dir) {
    size_t end = dir.size();
    while (end > 0 && (dir[end - 1] == L'\\' || dir[end - 1] == L'/')) --end;
    size_t start = end;
    while (start > 0 && dir[start - 1] != L'\\' && dir[start - 1] != L'/') --start;
    return dir.substr(start, end - start);
}

static std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    wchar_t last = a.back();
    if (last == L'\\' || last == L'/') return a + b;
    return a + L"\\" + b;
}

static std::wstring ReplaceAll(std::wstring s, const std::wstring& from, const std::wstring& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::wstring::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

static bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// Convert a path for Win32 file APIs that may exceed MAX_PATH.
static std::wstring FileApiPath(const std::wstring& p) {
    if (p.size() < 250) return p;
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.compare(0, 2, L"\\\\") == 0)
        return std::wstring(L"\\\\?\\UNC\\") + p.substr(2);
    return std::wstring(L"\\\\?\\") + p;
}

static bool EnsureDir(const std::wstring& path) {
    if (path.empty()) return false;
    if (DirExists(path)) return true;

    std::wstring p = path;
    // Normalize slash direction.
    for (auto& c : p) if (c == L'/') c = L'\\';

    size_t start = 0;
    if (p.compare(0, 4, L"\\\\?\\") == 0) start = 4;
    if (p.compare(0, 8, L"\\\\?\\UNC\\") == 0) start = 8;

    for (size_t i = start; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == L'\\') {
            if (i > start && p[i - 1] != L':') {
                std::wstring part = p.substr(0, i);
                std::wstring api = FileApiPath(part);
                CreateDirectoryW(api.c_str(), nullptr);
            }
        }
    }
    return DirExists(path);
}

static std::wstring GetModulePath(HMODULE module) {
    std::wstring buf(1024, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(module, &buf[0], (DWORD)buf.size());
        if (n == 0) return std::wstring();
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        buf.resize(buf.size() * 2);
        if (buf.size() > 32768) return std::wstring();
    }
}

// ---------------------------------------------------------------------------
// configuration
// ---------------------------------------------------------------------------

struct Config {
    std::wstring dataDirName = L"data";
    int logLevel = 1;
    bool logFileAuto = true;

    bool redirect = true;
    bool skipChromiumChildren = true;
    bool requireElectron = false;

    std::wstring userProfile = L"{base}";
    std::wstring appData = L"{base}\\AppData\\Roaming";
    std::wstring localAppData = L"{base}\\AppData\\Local";
    std::wstring temp = L"{base}\\TEMP";
    std::wstring tmp = L"{base}\\TEMP";
    std::vector<std::wstring> ensure{ L"{base}\\TEMP" };
    // <link>=<target> pairs: a directory junction is created at <link>.
    std::vector<std::pair<std::wstring, std::wstring>> dirRedirects;

    bool disableOfficialUpdates = true;
    std::wstring updateFileName = L"app-update.yml";
    std::wstring disabledSuffix = L".off";

    // Inno Setup installers (unins000.exe/.dat) run their own updater
    // (tools\inno_updater.exe). It clears the whole installation directory before
    // copying the new files in, which also deletes this shim, and it installs to
    // the path recorded in the uninstall registry key. Disabled by default.
    bool disableInnoUpdates = true;
};

static bool ParseBool(const std::wstring& v, bool def) {
    if (IEq(v, L"1") || IEq(v, L"true") || IEq(v, L"yes") || IEq(v, L"on")) return true;
    if (IEq(v, L"0") || IEq(v, L"false") || IEq(v, L"no") || IEq(v, L"off")) return false;
    return def;
}

static std::vector<std::wstring> SplitList(const std::wstring& v) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : v) {
        if (c == L';' || c == L',') {
            std::wstring t = Trim(cur);
            if (!t.empty()) out.push_back(t);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    std::wstring t = Trim(cur);
    if (!t.empty()) out.push_back(t);
    return out;
}

static bool ReadTextFileW(const std::wstring& path, std::wstring& out) {
    HANDLE h = CreateFileW(FileApiPath(path).c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(h, nullptr);
    if (size == INVALID_FILE_SIZE || size > 4 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::string data((size_t)size, '\0');
    DWORD read = 0;
    BOOL ok = ReadFile(h, data.empty() ? nullptr : &data[0], size, &read, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    data.resize(read);

    const unsigned char* p = (const unsigned char*)data.data();
    size_t n = data.size();
    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
        size_t count = (n - 2) / 2;
        out.resize(count);
        for (size_t i = 0; i < count; ++i)
            out[i] = (wchar_t)((unsigned)p[2 + i * 2] | ((unsigned)p[2 + i * 2 + 1] << 8));
        return true;
    }
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        p += 3; n -= 3;
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char*)p, (int)n, nullptr, 0);
    if (wlen < 0) return false;
    out.resize((size_t)wlen);
    if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, (const char*)p, (int)n, &out[0], wlen);
    return true;
}

static void LoadConfig(const std::wstring& iniPath, Config& cfg) {
    std::wstring text;
    if (!ReadTextFileW(iniPath, text)) return;

    std::wstring section;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t eol = text.find(L'\n', pos);
        std::wstring line = (eol == std::wstring::npos) ? text.substr(pos) : text.substr(pos, eol - pos);
        pos = (eol == std::wstring::npos) ? text.size() + 1 : eol + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        std::wstring t = Trim(line);
        if (t.empty() || t[0] == L';' || t[0] == L'#') continue;
        if (t[0] == L'[') {
            size_t rb = t.find(L']');
            if (rb != std::wstring::npos) section = Lower(Trim(t.substr(1, rb - 1)));
            continue;
        }
        size_t eq = t.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = Lower(Trim(t.substr(0, eq)));
        std::wstring val = Trim(t.substr(eq + 1));

        if (section.empty() || section == L"general" || section == L"redirect" ||
            section == L"updates") {
            // dispatch below
        } else {
            continue;
        }

        if (key == L"datadirname") cfg.dataDirName = val;
        else if (key == L"loglevel") cfg.logLevel = _wtoi(val.c_str());
        else if (key == L"logfile") { cfg.logFileAuto = IEq(val, L"auto") || val.empty(); }
        else if (key == L"requireelectron") cfg.requireElectron = ParseBool(val, cfg.requireElectron);
        else if (key == L"enabled") cfg.redirect = ParseBool(val, cfg.redirect);
        else if (key == L"redirect") cfg.redirect = ParseBool(val, cfg.redirect);
        else if (key == L"skipchromiumchildren") cfg.skipChromiumChildren = ParseBool(val, cfg.skipChromiumChildren);
        else if (key == L"userprofile") cfg.userProfile = val;
        else if (key == L"appdata") cfg.appData = val;
        else if (key == L"localappdata") cfg.localAppData = val;
        else if (key == L"temp") cfg.temp = val;
        else if (key == L"tmp") cfg.tmp = val;
        else if (key == L"ensure") cfg.ensure = SplitList(val);
        else if (key == L"dirs") {
            for (const auto& item : SplitList(val)) {
                size_t sep = item.find(L'=');
                if (sep == std::wstring::npos || sep == 0) continue;
                std::wstring link = Trim(item.substr(0, sep));
                std::wstring target = Trim(item.substr(sep + 1));
                if (!link.empty() && !target.empty())
                    cfg.dirRedirects.push_back(std::make_pair(link, target));
            }
        }
        else if (key == L"disableofficialupdates") cfg.disableOfficialUpdates = ParseBool(val, cfg.disableOfficialUpdates);
        else if (key == L"updatefilename") cfg.updateFileName = val;
        else if (key == L"disabledsuffix") cfg.disabledSuffix = val;
        else if (key == L"disableinnoupdates") cfg.disableInnoUpdates = ParseBool(val, cfg.disableInnoUpdates);
    }
}

static std::wstring ExpandTokens(const std::wstring& in, const std::wstring& base,
                                 const std::wstring& moduleDir) {
    std::wstring s = in;
    s = ReplaceAll(s, L"{base}", base);
    s = ReplaceAll(s, L"{moduleDir}", moduleDir);
    s = ReplaceAll(s, L"{dataDir}", base);
    for (auto& c : s) if (c == L'/') c = L'\\';
    return s;
}

// ---------------------------------------------------------------------------
// electron / process detection
// ---------------------------------------------------------------------------

static bool IsElectronApp(const std::wstring& moduleDir) {
    const wchar_t* markers[] = {
        L"resources\\app.asar",
        L"resources\\app",
        L"resources\\default_app.asar",
        L"resources\\electron.asar",
        L"chrome_100_percent.pak",
        L"v8_context_snapshot.bin",
    };
    for (auto m : markers) {
        std::wstring p = JoinPath(moduleDir, m);
        if (FileExists(p) || DirExists(p)) return true;
    }
    return false;
}

// Chromium child process command line contains a "--type=..." switch.
static bool HasChromiumTypeSwitch() {
    const wchar_t* cmd = GetCommandLineW();
    if (cmd == nullptr) return false;
    const std::wstring needle = L"--type=";
    const wchar_t* p = cmd;
    while (*p) {
        bool boundary = (p == cmd) || iswspace(p[-1]) || p[-1] == L'"';
        if (boundary && _wcsnicmp(p, needle.c_str(), needle.size()) == 0) {
            wchar_t next = p[needle.size()];
            if (next != L'\0' && !iswspace(next) && next != L'"') return true;
        }
        ++p;
    }
    return false;
}

// ---------------------------------------------------------------------------
// portable environment implementation
// ---------------------------------------------------------------------------

static void ApplyEnvVar(const wchar_t* name, const std::wstring& rawValue,
                        const std::wstring& base, const std::wstring& moduleDir,
                        bool& anySet) {
    if (rawValue.empty()) return; // empty value = leave variable untouched
    std::wstring value = ExpandTokens(rawValue, base, moduleDir);
    if (value.empty()) return;
    if (SetEnvironmentVariableW(name, value.c_str())) {
        anySet = true;
        LogLine(2, L"env %ls=%ls", name, value.c_str());
        // Every redirected variable names a directory its consumer expects to exist.
        // Electron (v44 and later) fails to resolve userData when APPDATA or
        // LOCALAPPDATA is missing, so create the target right away instead of
        // relying on the [redirect] ensure list.
        if (!EnsureDir(value))
            LogLine(1, L"failed to create directory for %ls: %ls", name, value.c_str());
    } else {
        LogLine(1, L"failed to set %ls (error %lu)", name, (unsigned long)GetLastError());
    }
}

// Resolve the portable data root for this process:
//   plain name / relative path  ->  <dll dir>\<dataDirName>        (unchanged)
//   absolute path               ->  <dataDirName>\<dll dir name>   (shared root)
// An absolute dataDirName is a common root for every application that points at
// it; each one keeps its data in a subdirectory named after the directory that
// holds version.dll and portable.ini, e.g. dataDirName=D:\UserData for
// D:\Common\CodeTools\CodeBuddy CN resolves to D:\UserData\CodeBuddy CN.
static std::wstring ResolveDataBase(const std::wstring& moduleDir, const std::wstring& dataDirName) {
    if (!IsAbsPath(dataDirName)) return JoinPath(moduleDir, dataDirName);

    std::wstring appDirName = BaseName(moduleDir);
    // Only a drive root (e.g. "C:") carries characters Windows rejects in a name.
    for (auto& c : appDirName)
        if (c < 0x20 || wcschr(L"<>:\"/\\|?*", c) != nullptr) c = L'_';
    if (appDirName.empty()) return dataDirName; // no per-application name available
    return JoinPath(dataDirName, appDirName);
}

// HOME, HOMEDRIVE and HOMEPATH name the profile directory as well, and some tools
// and scripts consult them before USERPROFILE (git, shells, `process.env.HOME ||
// process.env.USERPROFILE`). When the launching environment defines them they
// would keep pointing at the real profile, so they follow the redirected
// USERPROFILE. Only variables that already exist are changed: nothing is invented
// for a launcher that did not have them.
static void ApplyHomeFollowers(const std::wstring& profile) {
    if (profile.empty()) return;
    wchar_t probe[2];

    if (GetEnvironmentVariableW(L"HOME", probe, _countof(probe)) != 0) {
        if (SetEnvironmentVariableW(L"HOME", profile.c_str()))
            LogLine(2, L"env HOME=%ls", profile.c_str());
    }

    // HOMEDRIVE + HOMEPATH spell a drive-absolute path; other forms have no split.
    if (profile.size() >= 3 && profile[1] == L':') {
        std::wstring drive = profile.substr(0, 2);
        std::wstring rest = profile.substr(2);
        if (GetEnvironmentVariableW(L"HOMEDRIVE", probe, _countof(probe)) != 0 &&
            SetEnvironmentVariableW(L"HOMEDRIVE", drive.c_str()))
            LogLine(2, L"env HOMEDRIVE=%ls", drive.c_str());
        if (GetEnvironmentVariableW(L"HOMEPATH", probe, _countof(probe)) != 0 &&
            SetEnvironmentVariableW(L"HOMEPATH", rest.c_str()))
            LogLine(2, L"env HOMEPATH=%ls", rest.c_str());
    }
}

static std::wstring ExpandEnvVars(const std::wstring& in) {
    if (in.find(L'%') == std::wstring::npos) return in;
    DWORD n = ExpandEnvironmentStringsW(in.c_str(), nullptr, 0);
    if (n == 0) return in;
    std::wstring out(n, L'\0');
    DWORD written = ExpandEnvironmentStringsW(in.c_str(), &out[0], n);
    if (written == 0) return in;
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

// Creates the configured directory junctions (e.g. a cache directory that the
// application would otherwise put into ProgramData).
static void ApplyDirRedirects(const Config& cfg, const std::wstring& base,
                              const std::wstring& moduleDir, const std::wstring& systemTemp) {
    if (cfg.dirRedirects.empty()) return;

    for (const auto& item : cfg.dirRedirects) {
        auto expand = [&](std::wstring s) {
            s = ReplaceAll(s, L"{base}", base);
            s = ReplaceAll(s, L"{moduleDir}", moduleDir);
            s = ReplaceAll(s, L"{dataDir}", base);
            if (!systemTemp.empty()) s = ReplaceAll(s, L"{temp}", systemTemp);
            s = ExpandEnvVars(s);
            for (auto& c : s) if (c == L'/') c = L'\\';
            return s;
        };

        std::wstring link = expand(item.first);
        std::wstring target = expand(item.second);
        if (link.empty() || target.empty()) {
            LogLine(1, L"dir redirect skipped: empty path in configuration");
            continue;
        }
        if (link.find(L'{') != std::wstring::npos || target.find(L'{') != std::wstring::npos) {
            LogLine(1, L"dir redirect skipped, unknown token in: %ls = %ls", link.c_str(), target.c_str());
            continue;
        }

        switch (PjApplyRedirect(link, target)) {
        case PjCreated:
            LogLine(1, L"dir redirect created: %ls -> %ls", link.c_str(), target.c_str());
            break;
        case PjAlreadyCorrect:
            LogLine(2, L"dir redirect already in place: %ls -> %ls", link.c_str(), target.c_str());
            break;
        case PjSkippedNotEmpty:
            LogLine(1, L"dir redirect skipped, directory is not empty (move or delete its contents): %ls",
                    link.c_str());
            break;
        case PjOtherLink:
            LogLine(1, L"dir redirect skipped, another link is in the way: %ls (wanted -> %ls)",
                    link.c_str(), target.c_str());
            break;
        default:
            LogLine(1, L"dir redirect failed for %ls -> %ls (error %lu)",
                    link.c_str(), target.c_str(), (unsigned long)GetLastError());
            break;
        }
    }
}

// Inno Setup based applications (Qoder CN IDE and others) ship their own updater at
// tools\inno_updater.exe. It empties the installation directory before copying the
// new version in - including version.dll, portable.ini and any backup folder - and
// the installer targets the directory stored in the uninstall registry key. That
// makes an in-place automatic update incompatible with a portable shim, so the
// updater is disabled by default by renaming it; the file stays in place (recoverable)
// and is renamed back when disableInnoUpdates=0.
static void ApplyInnoUpdaterPolicy(const std::wstring& moduleDir, const Config& cfg) {
    if (!FileExists(JoinPath(moduleDir, L"unins000.exe")) ||
        !FileExists(JoinPath(moduleDir, L"unins000.dat")))
        return;   // not an Inno Setup installation

    std::wstring updater = JoinPath(moduleDir, L"tools\\inno_updater.exe");
    std::wstring disabled = updater + L".portable-off";

    if (cfg.disableInnoUpdates) {
        if (!FileExists(updater)) {
            LogLine(2, L"Inno Setup updater not present: %ls", updater.c_str());
            return;
        }
        DeleteFileW(disabled.c_str());
        if (MoveFileW(updater.c_str(), disabled.c_str()))
            LogLine(1, L"Inno Setup updater disabled: %ls", updater.c_str());
        else
            LogLine(1, L"failed to disable the Inno Setup updater %ls (error %lu)",
                    updater.c_str(), (unsigned long)GetLastError());
    } else if (!FileExists(updater) && FileExists(disabled)) {
        if (MoveFileW(disabled.c_str(), updater.c_str()))
            LogLine(1, L"Inno Setup updater enabled again: %ls", updater.c_str());
        else
            LogLine(1, L"failed to re-enable the Inno Setup updater (error %lu)",
                    (unsigned long)GetLastError());
    }
}

static void ApplyUpdatePolicy(const std::wstring& moduleDir, const Config& cfg) {
    std::wstring resourcesDir = JoinPath(moduleDir, L"resources");
    std::wstring original = JoinPath(resourcesDir, cfg.updateFileName);
    std::wstring disabled = original + cfg.disabledSuffix;

    if (cfg.disableOfficialUpdates) {
        if (!FileExists(original)) {
            LogLine(2, L"official update config not present: %ls", original.c_str());
            return;
        }
        DeleteFileW(FileApiPath(disabled).c_str());
        if (MoveFileW(FileApiPath(original).c_str(), FileApiPath(disabled).c_str())) {
            LogLine(1, L"disabled official update config: %ls -> %ls",
                    original.c_str(), disabled.c_str());
        } else {
            LogLine(1, L"failed to disable official update config %ls (error %lu)",
                    original.c_str(), (unsigned long)GetLastError());
        }
    } else {
        if (!FileExists(original) && FileExists(disabled)) {
            if (MoveFileW(FileApiPath(disabled).c_str(), FileApiPath(original).c_str())) {
                LogLine(1, L"re-enabled official update config: %ls", original.c_str());
            } else {
                LogLine(1, L"failed to re-enable official update config (error %lu)",
                        (unsigned long)GetLastError());
            }
        }
    }
}

static void ApplyPortableEnvironment(HMODULE module) {
    std::wstring modulePath = GetModulePath(module);
    if (modulePath.empty()) return;
    std::wstring moduleDir = DirName(modulePath);

    // Remember the system TEMP before the redirect; {temp} in [redirect] dirs
    // refers to it (e.g. videoCache -> %TEMP%\videoCache).
    wchar_t tempBuffer[32768];
    DWORD tempLen = GetEnvironmentVariableW(L"TEMP", tempBuffer, _countof(tempBuffer));
    std::wstring systemTemp = (tempLen > 0 && tempLen < _countof(tempBuffer))
                                  ? std::wstring(tempBuffer, tempLen)
                                  : std::wstring();

    Config cfg;
    LoadConfig(JoinPath(moduleDir, L"portable.ini"), cfg);
    g_logLevel = cfg.logLevel;

    std::wstring base = ResolveDataBase(moduleDir, cfg.dataDirName);

    // Log file lives in the configured TEMP directory (default <base>\TEMP).
    std::wstring logDir = ExpandTokens(cfg.temp.empty() ? L"{base}\\TEMP" : cfg.temp,
                                        base, moduleDir);
    if (logDir.empty()) logDir = JoinPath(base, L"TEMP");
    std::wstring logPath = JoinPath(logDir, L"version.dll.log");

    if (cfg.requireElectron && !IsElectronApp(moduleDir)) {
        LogLine(1, L"not an Electron application layout, skipping redirect (module dir: %ls)",
                moduleDir.c_str());
        return;
    }

    if (cfg.skipChromiumChildren && HasChromiumTypeSwitch()) {
        LogLine(2, L"Chromium child process: inherit environment, skip redirect");
        return;
    }

    // Ensure directories first so logging and TEMP are usable.
    EnsureDir(base);
    for (const auto& e : cfg.ensure) {
        std::wstring p = ExpandTokens(e, base, moduleDir);
        if (!p.empty()) EnsureDir(p);
    }
    EnsureDir(DirName(logPath));
    g_logPath = logPath;

    LogLine(2, L"portable shim attach: module=%ls base=%ls", moduleDir.c_str(), base.c_str());

    if (!cfg.redirect) {
        LogLine(2, L"redirect disabled by configuration");
    } else {
        bool anySet = false;
        ApplyEnvVar(L"USERPROFILE", cfg.userProfile, base, moduleDir, anySet);
        ApplyEnvVar(L"APPDATA", cfg.appData, base, moduleDir, anySet);
        ApplyEnvVar(L"LOCALAPPDATA", cfg.localAppData, base, moduleDir, anySet);
        ApplyEnvVar(L"TEMP", cfg.temp, base, moduleDir, anySet);
        ApplyEnvVar(L"TMP", cfg.tmp, base, moduleDir, anySet);
        if (!anySet) LogLine(1, L"no environment variable was updated");
        if (!cfg.userProfile.empty()) ApplyHomeFollowers(ExpandTokens(cfg.userProfile, base, moduleDir));
    }

    ApplyDirRedirects(cfg, base, moduleDir, systemTemp);
    ApplyUpdatePolicy(moduleDir, cfg);
    ApplyInnoUpdaterPolicy(moduleDir, cfg);
}

// ---------------------------------------------------------------------------
// version.dll forwarding
// ---------------------------------------------------------------------------

typedef BOOL(WINAPI* PFN_GetFileVersionInfoA)(LPCSTR, DWORD, DWORD, LPVOID);
typedef BOOL(WINAPI* PFN_GetFileVersionInfoByHandle)(DWORD, HANDLE, DWORD, LPVOID);
typedef BOOL(WINAPI* PFN_GetFileVersionInfoExA)(DWORD, LPCSTR, DWORD, DWORD, LPVOID);
typedef BOOL(WINAPI* PFN_GetFileVersionInfoExW)(DWORD, LPCWSTR, DWORD, DWORD, LPVOID);
typedef DWORD(WINAPI* PFN_GetFileVersionInfoSizeA)(LPCSTR, LPDWORD);
typedef DWORD(WINAPI* PFN_GetFileVersionInfoSizeExA)(DWORD, LPCSTR, LPDWORD);
typedef DWORD(WINAPI* PFN_GetFileVersionInfoSizeExW)(DWORD, LPCWSTR, LPDWORD);
typedef DWORD(WINAPI* PFN_GetFileVersionInfoSizeW)(LPCWSTR, LPDWORD);
typedef BOOL(WINAPI* PFN_GetFileVersionInfoW)(LPCWSTR, DWORD, DWORD, LPVOID);
typedef DWORD(WINAPI* PFN_VerFindFileA)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
typedef DWORD(WINAPI* PFN_VerFindFileW)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
typedef DWORD(WINAPI* PFN_VerInstallFileA)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT);
typedef DWORD(WINAPI* PFN_VerInstallFileW)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT);
typedef UINT(WINAPI* PFN_VerLanguageNameA)(UINT, LPSTR, UINT);
typedef UINT(WINAPI* PFN_VerLanguageNameW)(UINT, LPWSTR, UINT);
typedef BOOL(WINAPI* PFN_VerQueryValueA)(LPCVOID, LPCSTR, LPVOID*, PUINT);
typedef BOOL(WINAPI* PFN_VerQueryValueW)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

static const char* kExportNames[17] = {
    "GetFileVersionInfoA",
    "GetFileVersionInfoByHandle",
    "GetFileVersionInfoExA",
    "GetFileVersionInfoExW",
    "GetFileVersionInfoSizeA",
    "GetFileVersionInfoSizeExA",
    "GetFileVersionInfoSizeExW",
    "GetFileVersionInfoSizeW",
    "GetFileVersionInfoW",
    "VerFindFileA",
    "VerFindFileW",
    "VerInstallFileA",
    "VerInstallFileW",
    "VerLanguageNameA",
    "VerLanguageNameW",
    "VerQueryValueA",
    "VerQueryValueW",
};

static HMODULE g_realVersion = nullptr;
static FARPROC g_realFns[17] = {};
static INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK InitVersionOnce(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t systemDir[MAX_PATH] = {};
    UINT n = GetSystemDirectoryW(systemDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return TRUE;

    std::wstring realPath = JoinPath(systemDir, L"version.dll");
    g_realVersion = LoadLibraryW(realPath.c_str());
    if (g_realVersion == nullptr) {
        LogLine(1, L"failed to load system version.dll (error %lu)", (unsigned long)GetLastError());
        return TRUE;
    }
    for (int i = 0; i < 17; ++i)
        g_realFns[i] = GetProcAddress(g_realVersion, kExportNames[i]);
    LogLine(2, L"loaded system version.dll from %ls", realPath.c_str());
    return TRUE;
}

static void* ResolveExport(int index) {
    InitOnceExecuteOnce(&g_initOnce, InitVersionOnce, nullptr, nullptr);
    return (void*)g_realFns[index];
}

static BOOL FailWithProcNotFound() {
    SetLastError(ERROR_PROC_NOT_FOUND);
    return FALSE;
}

extern "C" BOOL WINAPI Shim_GetFileVersionInfoA(LPCSTR filename, DWORD handle, DWORD len, LPVOID data) {
    auto f = (PFN_GetFileVersionInfoA)ResolveExport(0);
    if (!f) return FailWithProcNotFound();
    return f(filename, handle, len, data);
}
extern "C" BOOL WINAPI Shim_GetFileVersionInfoByHandle(DWORD flags, HANDLE file, DWORD len, LPVOID data) {
    auto f = (PFN_GetFileVersionInfoByHandle)ResolveExport(1);
    if (!f) return FailWithProcNotFound();
    return f(flags, file, len, data);
}
extern "C" BOOL WINAPI Shim_GetFileVersionInfoExA(DWORD flags, LPCSTR filename, DWORD handle, DWORD len, LPVOID data) {
    auto f = (PFN_GetFileVersionInfoExA)ResolveExport(2);
    if (!f) return FailWithProcNotFound();
    return f(flags, filename, handle, len, data);
}
extern "C" BOOL WINAPI Shim_GetFileVersionInfoExW(DWORD flags, LPCWSTR filename, DWORD handle, DWORD len, LPVOID data) {
    auto f = (PFN_GetFileVersionInfoExW)ResolveExport(3);
    if (!f) return FailWithProcNotFound();
    return f(flags, filename, handle, len, data);
}
extern "C" DWORD WINAPI Shim_GetFileVersionInfoSizeA(LPCSTR filename, LPDWORD handle) {
    auto f = (PFN_GetFileVersionInfoSizeA)ResolveExport(4);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(filename, handle);
}
extern "C" DWORD WINAPI Shim_GetFileVersionInfoSizeExA(DWORD flags, LPCSTR filename, LPDWORD handle) {
    auto f = (PFN_GetFileVersionInfoSizeExA)ResolveExport(5);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(flags, filename, handle);
}
extern "C" DWORD WINAPI Shim_GetFileVersionInfoSizeExW(DWORD flags, LPCWSTR filename, LPDWORD handle) {
    auto f = (PFN_GetFileVersionInfoSizeExW)ResolveExport(6);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(flags, filename, handle);
}
extern "C" DWORD WINAPI Shim_GetFileVersionInfoSizeW(LPCWSTR filename, LPDWORD handle) {
    auto f = (PFN_GetFileVersionInfoSizeW)ResolveExport(7);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(filename, handle);
}
extern "C" BOOL WINAPI Shim_GetFileVersionInfoW(LPCWSTR filename, DWORD handle, DWORD len, LPVOID data) {
    auto f = (PFN_GetFileVersionInfoW)ResolveExport(8);
    if (!f) return FailWithProcNotFound();
    return f(filename, handle, len, data);
}
extern "C" DWORD WINAPI Shim_VerFindFileA(DWORD flags, LPCSTR filename, LPCSTR winDir, LPCSTR appDir,
                                     LPSTR curDir, PUINT curDirLen, LPSTR destDir, PUINT destDirLen) {
    auto f = (PFN_VerFindFileA)ResolveExport(9);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(flags, filename, winDir, appDir, curDir, curDirLen, destDir, destDirLen);
}
extern "C" DWORD WINAPI Shim_VerFindFileW(DWORD flags, LPCWSTR filename, LPCWSTR winDir, LPCWSTR appDir,
                                     LPWSTR curDir, PUINT curDirLen, LPWSTR destDir, PUINT destDirLen) {
    auto f = (PFN_VerFindFileW)ResolveExport(10);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(flags, filename, winDir, appDir, curDir, curDirLen, destDir, destDirLen);
}
extern "C" DWORD WINAPI Shim_VerInstallFileA(DWORD flags, LPCSTR srcFileName, LPCSTR destFileName,
                                        LPCSTR srcDir, LPCSTR destDir, LPCSTR curDir,
                                        LPSTR tmpFile, PUINT tmpFileLen) {
    auto f = (PFN_VerInstallFileA)ResolveExport(11);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(flags, srcFileName, destFileName, srcDir, destDir, curDir, tmpFile, tmpFileLen);
}
extern "C" DWORD WINAPI Shim_VerInstallFileW(DWORD flags, LPCWSTR srcFileName, LPCWSTR destFileName,
                                        LPCWSTR srcDir, LPCWSTR destDir, LPCWSTR curDir,
                                        LPWSTR tmpFile, PUINT tmpFileLen) {
    auto f = (PFN_VerInstallFileW)ResolveExport(12);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(flags, srcFileName, destFileName, srcDir, destDir, curDir, tmpFile, tmpFileLen);
}
extern "C" UINT WINAPI Shim_VerLanguageNameA(UINT lang, LPSTR buffer, UINT size) {
    auto f = (PFN_VerLanguageNameA)ResolveExport(13);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(lang, buffer, size);
}
extern "C" UINT WINAPI Shim_VerLanguageNameW(UINT lang, LPWSTR buffer, UINT size) {
    auto f = (PFN_VerLanguageNameW)ResolveExport(14);
    if (!f) { SetLastError(ERROR_PROC_NOT_FOUND); return 0; }
    return f(lang, buffer, size);
}
extern "C" BOOL WINAPI Shim_VerQueryValueA(LPCVOID block, LPCSTR subBlock, LPVOID* buffer, PUINT len) {
    auto f = (PFN_VerQueryValueA)ResolveExport(15);
    if (!f) return FailWithProcNotFound();
    return f(block, subBlock, buffer, len);
}
extern "C" BOOL WINAPI Shim_VerQueryValueW(LPCVOID block, LPCWSTR subBlock, LPVOID* buffer, PUINT len) {
    auto f = (PFN_VerQueryValueW)ResolveExport(16);
    if (!f) return FailWithProcNotFound();
    return f(block, subBlock, buffer, len);
}

// ---------------------------------------------------------------------------
// DLL entry point
// ---------------------------------------------------------------------------

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    (void)reserved;
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(module);
        __try {
            ApplyPortableEnvironment(module);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine(1, L"portable shim failed with SEH exception 0x%08lX",
                    (unsigned long)GetExceptionCode());
        }
        return TRUE;
    case DLL_PROCESS_DETACH:
        // The forwarded system DLL is intentionally not freed here: process
        // teardown owns it. Avoid FreeLibrary inside the loader lock.
        break;
    default:
        break;
    }
    return TRUE;
}
