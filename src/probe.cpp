#include <windows.h>
#include <string>
#include <cstdio>
#include <cstdarg>
#include <cwchar>

// Probe used to validate the portable version.dll shim in isolated processes.
// Output format: one KEY=VALUE per line (UTF-8 bytes on stdout).

static std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static void Out(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static std::wstring GetEnvW(const wchar_t* name) {
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(name, buf, _countof(buf));
    if (n == 0 || n >= _countof(buf)) return std::wstring();
    return std::wstring(buf, n);
}

static std::wstring ExeDir() {
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(nullptr, buf, _countof(buf));
    std::wstring p(buf, n);
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring() : p.substr(0, pos);
}

static std::wstring Join(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    return a + L"\\" + b;
}

static bool Exists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES;
}

int wmain() {
    SetConsoleOutputCP(CP_UTF8);
    std::wstring exeDir = ExeDir();
    std::wstring dllPath = Join(exeDir, L"version.dll");

    Out("EXE_DIR=%s\n", ToUtf8(exeDir).c_str());
    Out("DLL_PATH=%s\n", ToUtf8(dllPath).c_str());

    HMODULE h = LoadLibraryW(dllPath.c_str());
    Out("LOAD_RESULT=%s LOAD_ERROR=%lu\n", h ? "ok" : "fail", h ? 0UL : (unsigned long)GetLastError());
    if (!h) return 2;

    // Give any async work (none expected) a chance, then dump environment.
    Sleep(50);

    const wchar_t* envNames[] = { L"USERPROFILE", L"APPDATA", L"LOCALAPPDATA", L"TEMP", L"TMP",
                                  L"HOME", L"HOMEDRIVE", L"HOMEPATH" };
    for (auto name : envNames) {
        Out("ENV_%s=%s\n", ToUtf8(name).c_str(), ToUtf8(GetEnvW(name)).c_str());
    }

    std::wstring dataDir = Join(exeDir, L"data");
    Out("DATA_DIR=%s\n", ToUtf8(dataDir).c_str());
    Out("DATA_EXISTS=%d\n", Exists(dataDir) ? 1 : 0);
    Out("DATA_TEMP_EXISTS=%d\n", Exists(Join(dataDir, L"TEMP")) ? 1 : 0);
    Out("DATA_DOCUMENTS_EXISTS=%d\n", Exists(Join(dataDir, L"Documents")) ? 1 : 0);
    Out("DATA_APPLOCALLOW_EXISTS=%d\n", Exists(Join(dataDir, L"AppData\\LocalLow")) ? 1 : 0);

    std::wstring resources = Join(exeDir, L"resources");
    std::wstring updateFile = Join(resources, L"app-update.yml");
    std::wstring updateOff = updateFile + L".off";
    Out("UPDATE_ORIGINAL_EXISTS=%d\n", Exists(updateFile) ? 1 : 0);
    Out("UPDATE_DISABLED_EXISTS=%d\n", Exists(updateOff) ? 1 : 0);

    // Export table sanity + forwarding check.
    const char* names[] = {
        "GetFileVersionInfoA", "GetFileVersionInfoByHandle", "GetFileVersionInfoExA",
        "GetFileVersionInfoExW", "GetFileVersionInfoSizeA", "GetFileVersionInfoSizeExA",
        "GetFileVersionInfoSizeExW", "GetFileVersionInfoSizeW", "GetFileVersionInfoW",
        "VerFindFileA", "VerFindFileW", "VerInstallFileA", "VerInstallFileW",
        "VerLanguageNameA", "VerLanguageNameW", "VerQueryValueA", "VerQueryValueW",
    };
    int found = 0;
    for (auto n : names) if (GetProcAddress(h, n) != nullptr) ++found;
    Out("EXPORTS=%d/17\n", found);

    typedef UINT(WINAPI* PFN_SizeW)(LPCWSTR, LPDWORD);
    auto sizeFn = (PFN_SizeW)GetProcAddress(h, "GetFileVersionInfoSizeW");
    if (sizeFn) {
        DWORD handle = 0;
        DWORD size = sizeFn(L"C:\\Windows\\System32\\notepad.exe", &handle);
        Out("PROXY_SIZE=%lu\n", (unsigned long)size);
    } else {
        Out("PROXY_SIZE=0\n");
    }

    // Print log tail if present (default location, or the redirected TEMP).
    std::wstring logPath = Join(Join(dataDir, L"TEMP"), L"version.dll.log");
    std::wstring tempDir = GetEnvW(L"TEMP");
    if (!Exists(logPath) && !tempDir.empty()) logPath = Join(tempDir, L"version.dll.log");
    HANDLE lf = CreateFileW(logPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lf != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size;
        GetFileSizeEx(lf, &size);
        LARGE_INTEGER from;
        from.QuadPart = size.QuadPart > 4096 ? size.QuadPart - 4096 : 0;
        SetFilePointerEx(lf, from, nullptr, FILE_BEGIN);
        std::string data((size_t)(size.QuadPart - from.QuadPart), '\0');
        DWORD read = 0;
        ReadFile(lf, data.empty() ? nullptr : &data[0], (DWORD)data.size(), &read, nullptr);
        CloseHandle(lf);
        data.resize(read);
        Out("LOG_BEGIN\n%s\nLOG_END\n", data.c_str());
    } else {
        Out("LOG_BEGIN\nLOG_END\n");
    }

    FreeLibrary(h);
    return 0;
}
