// portable-launch.exe - launcher for applications that cannot load the shim.
//
// Some applications are linked with /DEPENDENTLOADFLAG:0x800 (WorkBuddy 5.11.3),
// so Windows resolves their imports from System32 only and the version.dll shim
// next to them is never loaded. For those, this launcher applies the same
// portable.ini redirect to its own environment and then starts the real program:
//
//   portable-launch.exe [target arguments...]
//
// Configuration: portable.ini next to this launcher.
//   [general]  dataDirName, logLevel                     (same meaning as the shim)
//   [redirect] USERPROFILE, APPDATA, LOCALAPPDATA, TEMP, TMP   (same templates)
//   [launch]   exe=<program to start>, wait=1, showErrors=1
//   [env]      NAME=value           extra variables for the child (e.g. app specific)
//
// The child inherits the redirected environment; this process waits for it and
// returns its exit code (wait=1).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>
#include <vector>
#include <cstdarg>
#include <cstdio>
#include <cwchar>

#pragma comment(lib, "user32.lib")

#include "dir_redirect.h"

// ---------------------------------------------------------------------------
// logging
// ---------------------------------------------------------------------------

static std::wstring g_logPath;
static int g_logLevel = 1;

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
// small path / string helpers (same semantics as the shim)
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
    if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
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

static bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring FileApiPath(const std::wstring& p) {
    if (p.size() < 250) return p;
    if (p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.compare(0, 2, L"\\\\") == 0) return std::wstring(L"\\\\?\\UNC\\") + p.substr(2);
    return std::wstring(L"\\\\?\\") + p;
}

static bool EnsureDir(const std::wstring& path) {
    if (path.empty()) return false;
    if (DirExists(path)) return true;

    std::wstring p = path;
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
// configuration
// ---------------------------------------------------------------------------

struct Config {
    std::wstring dataDirName = L"data";
    int logLevel = 1;

    std::wstring userProfile = L"{base}";
    std::wstring appData = L"{base}\\AppData\\Roaming";
    std::wstring localAppData = L"{base}\\AppData\\Local";
    std::wstring temp = L"{base}\\TEMP";
    std::wstring tmp = L"{base}\\TEMP";

    std::wstring launchExe;
    bool wait = true;
    bool showErrors = true;

    bool disableOfficialUpdates = true;
    std::wstring updateFileName = L"app-update.yml";
    std::wstring disabledSuffix = L".off";

    // Inno Setup applications run their own updater (tools\inno_updater.exe),
    // which empties the installation directory (deleting this launcher as well).
    bool disableInnoUpdates = true;

    // <link>=<target> pairs: a directory junction is created at <link>.
    std::vector<std::pair<std::wstring, std::wstring>> dirRedirects;

    std::vector<std::pair<std::wstring, std::wstring>> extraEnv;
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
        std::wstring key = Trim(t.substr(0, eq));
        std::wstring val = Trim(t.substr(eq + 1));

        if (section == L"env") {
            if (!key.empty()) cfg.extraEnv.push_back(std::make_pair(key, val));
            continue;
        }
        if (!(section.empty() || section == L"general" || section == L"redirect" ||
              section == L"launch" || section == L"updates")) {
            continue;
        }

        std::wstring lowerKey = Lower(key);
        if (lowerKey == L"datadirname") cfg.dataDirName = val;
        else if (lowerKey == L"loglevel") cfg.logLevel = _wtoi(val.c_str());
        else if (lowerKey == L"userprofile") cfg.userProfile = val;
        else if (lowerKey == L"appdata") cfg.appData = val;
        else if (lowerKey == L"localappdata") cfg.localAppData = val;
        else if (lowerKey == L"temp") cfg.temp = val;
        else if (lowerKey == L"tmp") cfg.tmp = val;
        else if (lowerKey == L"disableofficialupdates") cfg.disableOfficialUpdates = ParseBool(val, cfg.disableOfficialUpdates);
        else if (lowerKey == L"updatefilename") cfg.updateFileName = val;
        else if (lowerKey == L"disabledsuffix") cfg.disabledSuffix = val;
        else if (lowerKey == L"disableinnoupdates") cfg.disableInnoUpdates = ParseBool(val, cfg.disableInnoUpdates);
        else if (lowerKey == L"dirs") {
            for (const auto& item : SplitList(val)) {
                size_t sep = item.find(L'=');
                if (sep == std::wstring::npos || sep == 0) continue;
                std::wstring link = Trim(item.substr(0, sep));
                std::wstring target = Trim(item.substr(sep + 1));
                if (!link.empty() && !target.empty())
                    cfg.dirRedirects.push_back(std::make_pair(link, target));
            }
        }
        else if (section == L"launch" || section.empty()) {
            if (lowerKey == L"exe") cfg.launchExe = val;
            else if (lowerKey == L"wait") cfg.wait = ParseBool(val, cfg.wait);
            else if (lowerKey == L"showerrors") cfg.showErrors = ParseBool(val, cfg.showErrors);
        }
    }
}

// Same policy as the shim: keep the application's official updater disabled.
static void ApplyUpdatePolicy(const std::wstring& moduleDir, const Config& cfg) {    std::wstring resourcesDir = JoinPath(moduleDir, L"resources");
    std::wstring original = JoinPath(resourcesDir, cfg.updateFileName);
    std::wstring disabled = original + cfg.disabledSuffix;

    if (cfg.disableOfficialUpdates) {
        if (!FileExists(original)) return;
        DeleteFileW(FileApiPath(disabled).c_str());
        if (MoveFileW(FileApiPath(original).c_str(), FileApiPath(disabled).c_str()))
            LogLine(1, L"disabled official update config: %ls", original.c_str());
        else
            LogLine(1, L"failed to disable official update config %ls (error %lu)",
                    original.c_str(), (unsigned long)GetLastError());
    } else {
        if (!FileExists(original) && FileExists(disabled)) {
            if (MoveFileW(FileApiPath(disabled).c_str(), FileApiPath(original).c_str()))
                LogLine(1, L"re-enabled official update config: %ls", original.c_str());
            else
                LogLine(1, L"failed to re-enable official update config (error %lu)",
                        (unsigned long)GetLastError());
        }
    }
}

// Same rule as ResolveDataBase() in src\version_dll.cpp.
static std::wstring ResolveDataBase(const std::wstring& moduleDir, const std::wstring& dataDirName) {
    if (!IsAbsPath(dataDirName)) return JoinPath(moduleDir, dataDirName);

    std::wstring appDirName = BaseName(moduleDir);
    for (auto& c : appDirName)
        if (c < 0x20 || wcschr(L"<>:\"/\\|?*", c) != nullptr) c = L'_';
    if (appDirName.empty()) return dataDirName;
    return JoinPath(dataDirName, appDirName);
}

// ---------------------------------------------------------------------------
// environment
// ---------------------------------------------------------------------------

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

// HOME, HOMEDRIVE and HOMEPATH name the profile directory as well, and some tools
// and scripts consult them before USERPROFILE. When the launching environment
// defines them they follow the redirected USERPROFILE; nothing is invented for a
// launcher that did not have them.
static void ApplyHomeFollowers(const std::wstring& profile) {
    if (profile.empty()) return;
    wchar_t probe[2];

    if (GetEnvironmentVariableW(L"HOME", probe, _countof(probe)) != 0) {
        if (SetEnvironmentVariableW(L"HOME", profile.c_str()))
            LogLine(2, L"env HOME=%ls", profile.c_str());
    }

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

// Inno Setup applications ship their own updater (tools\inno_updater.exe) that
// empties the installation directory before copying the new version in, deleting
// this launcher and the shim as well. Disabled by default by renaming the file.
static void ApplyInnoUpdaterPolicy(const std::wstring& moduleDir, const Config& cfg) {
    if (!FileExists(JoinPath(moduleDir, L"unins000.exe")) ||
        !FileExists(JoinPath(moduleDir, L"unins000.dat")))
        return;

    std::wstring updater = JoinPath(moduleDir, L"tools\\inno_updater.exe");
    std::wstring disabled = updater + L".portable-off";

    if (cfg.disableInnoUpdates) {
        if (!FileExists(updater)) return;
        DeleteFileW(disabled.c_str());
        if (MoveFileW(updater.c_str(), disabled.c_str()))
            LogLine(1, L"Inno Setup updater disabled: %ls", updater.c_str());
        else
            LogLine(1, L"failed to disable the Inno Setup updater %ls (error %lu)",
                    updater.c_str(), (unsigned long)GetLastError());
    } else if (!FileExists(updater) && FileExists(disabled)) {
        if (MoveFileW(disabled.c_str(), updater.c_str()))
            LogLine(1, L"Inno Setup updater enabled again: %ls", updater.c_str());
    }
}

static void ApplyEnvVar(const wchar_t* name, const std::wstring& rawValue,
                        const std::wstring& base, const std::wstring& moduleDir) {
    std::wstring value = ExpandTokens(rawValue, base, moduleDir);
    if (value.empty()) return;
    if (SetEnvironmentVariableW(name, value.c_str())) {
        LogLine(2, L"env %ls=%ls", name, value.c_str());
        if (!EnsureDir(value))
            LogLine(1, L"failed to create directory for %ls: %ls", name, value.c_str());
    } else {
        LogLine(1, L"failed to set %ls (error %lu)", name, (unsigned long)GetLastError());
    }
}

// Command line with argv[0] removed, so the child sees the caller's arguments.
static std::wstring ChildArguments() {
    const wchar_t* cmd = GetCommandLineW();
    if (cmd == nullptr) return std::wstring();
    const wchar_t* p = cmd;
    if (*p == L'"') {
        ++p;
        while (*p && *p != L'"') ++p;
        if (*p == L'"') ++p;
    } else {
        while (*p && !iswspace(*p)) ++p;
    }
    while (*p && iswspace(*p)) ++p;
    return std::wstring(p);
}

static void ShowError(const std::wstring& message) {
    MessageBoxW(nullptr, message.c_str(), L"portable-launch", MB_ICONERROR | MB_OK);
}

static int RunLauncher() {
    std::wstring modulePath = GetModulePath(nullptr);
    std::wstring moduleDir = DirName(modulePath);

    Config cfg;
    LoadConfig(JoinPath(moduleDir, L"portable.ini"), cfg);
    g_logLevel = cfg.logLevel;

    std::wstring base = ResolveDataBase(moduleDir, cfg.dataDirName);
    std::wstring logDir = ExpandTokens(cfg.temp.empty() ? L"{base}\\TEMP" : cfg.temp, base, moduleDir);
    if (logDir.empty()) logDir = JoinPath(base, L"TEMP");
    EnsureDir(logDir);
    g_logPath = JoinPath(logDir, L"portable-launch.log");

    LogLine(2, L"launcher start: module=%ls base=%ls", moduleDir.c_str(), base.c_str());

    if (cfg.launchExe.empty()) {
        LogLine(1, L"[launch] exe is not configured in portable.ini");
        if (cfg.showErrors) ShowError(L"portable.ini is missing the [launch] exe setting.");
        return 2;
    }

    std::wstring target = IsAbsPath(cfg.launchExe) ? cfg.launchExe
                                                   : JoinPath(moduleDir, cfg.launchExe);
    if (_wcsicmp(target.c_str(), modulePath.c_str()) == 0) {
        LogLine(1, L"[launch] exe points at the launcher itself");
        if (cfg.showErrors) ShowError(L"The [launch] exe setting points at portable-launch.exe itself.");
        return 2;
    }
    if (!FileExists(target)) {
        LogLine(1, L"target not found: %ls", target.c_str());
        if (cfg.showErrors) ShowError(L"Target program not found:\n" + target);
        return 3;
    }

    // TEMP before the redirect; {temp} in [redirect] dirs refers to it.
    wchar_t tempBuffer[32768];
    DWORD tempLen = GetEnvironmentVariableW(L"TEMP", tempBuffer, _countof(tempBuffer));
    std::wstring systemTemp = (tempLen > 0 && tempLen < _countof(tempBuffer))
                                  ? std::wstring(tempBuffer, tempLen)
                                  : std::wstring();

    EnsureDir(base);
    ApplyEnvVar(L"USERPROFILE", cfg.userProfile, base, moduleDir);
    ApplyEnvVar(L"APPDATA", cfg.appData, base, moduleDir);
    ApplyEnvVar(L"LOCALAPPDATA", cfg.localAppData, base, moduleDir);
    ApplyEnvVar(L"TEMP", cfg.temp, base, moduleDir);
    ApplyEnvVar(L"TMP", cfg.tmp, base, moduleDir);
    if (!cfg.userProfile.empty()) ApplyHomeFollowers(ExpandTokens(cfg.userProfile, base, moduleDir));
    for (const auto& kv : cfg.extraEnv) {
        std::wstring value = ExpandTokens(kv.second, base, moduleDir);
        if (value.empty()) continue;
        if (SetEnvironmentVariableW(kv.first.c_str(), value.c_str()))
            LogLine(2, L"env %ls=%ls", kv.first.c_str(), value.c_str());
        else
            LogLine(1, L"failed to set %ls (error %lu)", kv.first.c_str(), (unsigned long)GetLastError());
    }

    std::wstring args = ChildArguments();
    std::wstring cmdline = L"\"" + target + L"\"";
    if (!args.empty()) cmdline += L" " + args;

    ApplyDirRedirects(cfg, base, moduleDir, systemTemp);
    ApplyUpdatePolicy(moduleDir, cfg);
    ApplyInnoUpdaterPolicy(moduleDir, cfg);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    // A GUI-subsystem process does not hand its (possibly redirected) standard
    // handles to a console child automatically, so pass explicit duplicates.
    HANDLE dupIn = nullptr, dupOut = nullptr, dupErr = nullptr;
    const DWORD which[3] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
    HANDLE* dups[3] = { &dupIn, &dupOut, &dupErr };
    bool anyStd = false;
    for (int i = 0; i < 3; ++i) {
        HANDLE h = GetStdHandle(which[i]);
        if (h == nullptr || h == INVALID_HANDLE_VALUE) continue;
        if (DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), dups[i], 0,
                            TRUE, DUPLICATE_SAME_ACCESS)) {
            anyStd = true;
        } else {
            *dups[i] = nullptr;
        }
    }
    if (anyStd) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdInput = dupIn;
        si.hStdOutput = dupOut;
        si.hStdError = dupErr;
    }
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    LogLine(2, L"starting: %ls", cmdline.c_str());
    BOOL created = CreateProcessW(target.c_str(), &cmdline[0], nullptr, nullptr, TRUE, 0,
                                  nullptr, moduleDir.c_str(), &si, &pi);
    DWORD createError = created ? 0 : GetLastError();
    if (dupIn) CloseHandle(dupIn);
    if (dupOut) CloseHandle(dupOut);
    if (dupErr) CloseHandle(dupErr);
    if (!created) {
        DWORD err = createError;
        LogLine(1, L"CreateProcess failed (error %lu)", (unsigned long)err);
        if (cfg.showErrors) ShowError(L"Could not start\n" + target + L"\nerror " + std::to_wstring(err));
        return 4;
    }

    CloseHandle(pi.hThread);
    int result = 0;
    if (cfg.wait) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code)) result = (int)code;
        LogLine(2, L"target exited with %d", result);
    }
    CloseHandle(pi.hProcess);
    return result;
}

// GUI subsystem: no console window flashes when the launcher is started from a
// shortcut, a protocol handler or the shell.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    return RunLauncher();
}
