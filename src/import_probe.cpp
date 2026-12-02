// Test program with a static VERSION.dll import, the way Electron applications have
// it: Windows maps the version.dll found in the program's directory before main()
// runs, so the portable shim is exercised through the loader instead of through an
// explicit LoadLibrary() like probe.exe does.
//
// Built twice by build.ps1:
//   build\import_probe.exe            plain link
//   build\import_probe_hardened.exe   /DEPENDENTLOADFLAG:0x800 - import DLLs are
//                                     resolved from System32 only (WorkBuddy.exe
//                                     is linked this way and therefore never sees
//                                     the version.dll placed next to it)
//
// Output format: one KEY=VALUE per line (UTF-8 bytes on stdout).

#include <windows.h>
#include <psapi.h>
#include <cstdio>
#include <string>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "version.lib")

static std::wstring GetEnvW(const wchar_t* name) {
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(name, buf, _countof(buf));
    if (n == 0 || n >= _countof(buf)) return std::wstring();
    return std::wstring(buf, n);
}

static std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static void Out(const char* key, const std::wstring& value) {
    printf("%s=%s\n", key, ToUtf8(value).c_str());
}

int wmain() {
    // Keeps VERSION.dll in the import table.
    volatile DWORD versionSize = GetFileVersionInfoSizeW(L"", nullptr);
    (void)versionSize;

    // First match in load order: the module the loader mapped for the import. (Once a
    // version API has been called the shim has also loaded the system version.dll.)
    std::wstring mapped = L"(none)";
    HMODULE mods[2048];
    DWORD bytes = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &bytes)) {
        DWORD count = bytes / sizeof(HMODULE);
        for (DWORD i = 0; i < count && i < 2048; ++i) {
            wchar_t path[MAX_PATH * 4];
            DWORD n = GetModuleFileNameW(mods[i], path, _countof(path));
            if (n == 0) continue;
            std::wstring p(path, n);
            size_t slash = p.find_last_of(L"\\/");
            if (_wcsicmp((slash == std::wstring::npos ? p : p.substr(slash + 1)).c_str(), L"version.dll") == 0) {
                mapped = p;
                break;
            }
        }
    }

    Out("VERSION_DLL_MAPPED", mapped);
    Out("ENV_USERPROFILE", GetEnvW(L"USERPROFILE"));
    Out("ENV_APPDATA", GetEnvW(L"APPDATA"));
    Out("ENV_LOCALAPPDATA", GetEnvW(L"LOCALAPPDATA"));
    Out("ENV_TEMP", GetEnvW(L"TEMP"));
    Out("ENV_TMP", GetEnvW(L"TMP"));
    return 0;
}
