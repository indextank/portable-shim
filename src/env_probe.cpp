// env_probe.exe - test target for portable-launch.exe.
//
// Prints the redirected environment and the working directory as KEY=VALUE lines
// (UTF-8 bytes on stdout). --exit=<n> makes it exit with that code, which lets the
// tests check that the launcher propagates the exit code.

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>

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

static std::wstring GetEnvW(const wchar_t* name) {
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(name, buf, _countof(buf));
    if (n == 0 || n >= _countof(buf)) return std::wstring();
    return std::wstring(buf, n);
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);

    int exitCode = 0;
    for (int i = 1; i < argc; ++i) {
        int value = 0;
        if (swscanf_s(argv[i], L"--exit=%d", &value) == 1) exitCode = value;
    }

    wchar_t cwd[32768];
    DWORD n = GetCurrentDirectoryW(_countof(cwd), cwd);
    Out("CWD", n ? std::wstring(cwd, n) : std::wstring());

    std::wstring exePath = std::wstring();
    wchar_t module[MAX_PATH * 4];
    DWORD m = GetModuleFileNameW(nullptr, module, _countof(module));
    if (m) {
        std::wstring p(module, m);
        size_t pos = p.find_last_of(L"\\/");
        exePath = pos == std::wstring::npos ? p : p.substr(0, pos);
    }
    Out("EXE_DIR", exePath);

    const wchar_t* names[] = { L"USERPROFILE", L"APPDATA", L"LOCALAPPDATA", L"TEMP", L"TMP" };
    for (auto name : names) {
        std::string key = "ENV_";
        key += ToUtf8(name);
        Out(key.c_str(), GetEnvW(name));
    }

    // Any extra variable configured in [env] is echoed as EXTRA_<name>.
    for (int i = 1; i < argc; ++i) {
        if (wcsncmp(argv[i], L"--echo=", 7) == 0) {
            std::wstring name = argv[i] + 7;
            std::string key = "EXTRA_";
            key += ToUtf8(name);
            Out(key.c_str(), GetEnvW(name.c_str()));
        }
    }
    return exitCode;
}
