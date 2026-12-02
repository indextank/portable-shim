// dir_redirect.h - directory junction helpers shared by version.dll and
// portable-launch.exe.
//
// Some applications keep caches at a path that no environment variable controls
// (QuarkCloudDrive always uses <drive>:\ProgramData\QuarkCloudDrive\videoCache,
// where <drive> is chosen by the application itself). A directory junction at
// that path makes the application write somewhere else without touching it.
// Junctions work on local NTFS volumes and need no administrator rights, only
// write access to the parent directory of the link.

#ifndef PORTABLE_SHIM_DIR_REDIRECT_H
#define PORTABLE_SHIM_DIR_REDIRECT_H

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <string>
#include <vector>

// Result of applying one redirect. GetLastError() holds a loggable reason for
// everything except PjCreated / PjAlreadyCorrect.
enum PjResult {
    PjCreated,          // junction created now
    PjAlreadyCorrect,   // already a junction to the wanted target
    PjSkippedNotEmpty,  // a real directory with contents is in the way
    PjOtherLink,        // a junction / symlink to a different target is in the way
    PjFailed            // nothing done (bad path, no permission, ...)
};

// Own definitions: REPARSE_DATA_BUFFER is not exposed by every SDK configuration.
// A mount point has no Flags member (only the symbolic link variant has one).
struct PjMountPointData {
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
    WCHAR PathBuffer[1];
};

struct PjReparseBuffer {
    ULONG ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    PjMountPointData MountPointReparseBuffer;
};

// Comparable form of a path: slash direction, the "extended" prefix (\\?\), the
// mount point substitute prefix (\??\), trailing separators and case.
static std::wstring PjNormalize(const std::wstring& path) {
    std::wstring s = path;
    for (auto& c : s) if (c == L'/') c = L'\\';
    while (s.size() >= 4 && s[0] == L'\\' && s[1] == L'\\' && s[2] == L'?' && s[3] == L'\\')
        s = s.substr(4);
    while (s.size() >= 4 && s[0] == L'\\' && s[1] == L'?' && s[2] == L'?' && s[3] == L'\\')
        s = s.substr(4);
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static bool PjPathExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static bool PjIsDirectory(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static bool PjIsReparsePoint(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

// A junction target must be a local, drive-absolute path; relative paths and
// UNC shares cannot be stored in a mount point.
static bool PjIsLocalAbsolutePath(const std::wstring& path) {
    return path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

static std::wstring PjParent(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    if (p == std::wstring::npos || p == 0) return std::wstring();
    if (p == 2 && path[1] == L':') return path.substr(0, 3);
    return path.substr(0, p);
}

// Reads the target of an existing junction.
static bool PjReadJunctionTarget(const std::wstring& path, std::wstring& target) {
    HANDLE h = CreateFileW(path.c_str(), 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    std::vector<BYTE> buffer(16 * 1024, 0);
    DWORD returned = 0;
    bool ok = false;
    if (DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0,
                        buffer.data(), (DWORD)buffer.size(), &returned, nullptr)) {
        const PjReparseBuffer* rb = (const PjReparseBuffer*)buffer.data();
        if (rb->ReparseTag == IO_REPARSE_TAG_MOUNT_POINT &&
            rb->MountPointReparseBuffer.SubstituteNameLength > 0) {
            size_t offset = rb->MountPointReparseBuffer.SubstituteNameOffset / sizeof(WCHAR);
            size_t length = rb->MountPointReparseBuffer.SubstituteNameLength / sizeof(WCHAR);
            target.assign(rb->MountPointReparseBuffer.PathBuffer + offset, length);
            ok = true;
        }
    }
    CloseHandle(h);
    return ok;
}

static bool PjIsEmptyDirectory(const std::wstring& path) {
    std::wstring pattern = path;
    if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
    pattern += L"*";
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool empty = true;
    do {
        if (wcscmp(data.cFileName, L".") != 0 && wcscmp(data.cFileName, L"..") != 0) {
            empty = false;
            break;
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return empty;
}

// Creates the directory and any missing parents. GetLastError() describes why not.
static bool PjEnsureDirectory(const std::wstring& path) {
    if (path.empty()) { SetLastError(ERROR_BAD_PATHNAME); return false; }
    if (PjIsDirectory(path)) return true;
    if (PjPathExists(path)) { SetLastError(ERROR_ACCESS_DENIED); return false; } // a file is in the way

    std::wstring p = path;
    for (auto& c : p) if (c == L'/') c = L'\\';
    size_t start = 0;
    if (p.size() >= 4 && p[0] == L'\\' && p[1] == L'\\' && p[2] == L'?' && p[3] == L'\\') start = 4;
    for (size_t i = start; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == L'\\') {
            if (i > start && p[i - 1] != L':') {
                std::wstring part = p.substr(0, i);
                CreateDirectoryW(part.c_str(), nullptr);
            }
        }
    }
    if (PjIsDirectory(path)) return true;
    if (GetLastError() == ERROR_SUCCESS) SetLastError(ERROR_ACCESS_DENIED);
    return false;
}

// Turns the (missing or existing, empty) directory `link` into a junction.
static bool PjCreateJunction(const std::wstring& link, const std::wstring& target) {
    std::wstring parent = PjParent(link);
    if (!parent.empty() && !PjEnsureDirectory(parent)) return false;

    if (!CreateDirectoryW(link.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;

    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    std::wstring substitute = L"\\??\\" + target;
    const size_t subBytes = substitute.size() * sizeof(WCHAR);
    const size_t printBytes = target.size() * sizeof(WCHAR);
    // Mount point data: 4 USHORT offsets (8 bytes) followed by the substitute
    // name and the print name, each null terminated.
    const size_t pathBytes = subBytes + sizeof(WCHAR) + printBytes + sizeof(WCHAR);
    const size_t headerBytes = FIELD_OFFSET(PjReparseBuffer, MountPointReparseBuffer.PathBuffer);
    const size_t total = headerBytes + pathBytes;

    std::vector<BYTE> raw(total, 0);
    PjReparseBuffer* rb = (PjReparseBuffer*)raw.data();
    rb->ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
    rb->Reserved = 0;
    rb->ReparseDataLength = (USHORT)(8 + pathBytes);
    rb->MountPointReparseBuffer.SubstituteNameOffset = 0;
    rb->MountPointReparseBuffer.SubstituteNameLength = (USHORT)subBytes;
    rb->MountPointReparseBuffer.PrintNameOffset = (USHORT)(subBytes + sizeof(WCHAR));
    rb->MountPointReparseBuffer.PrintNameLength = (USHORT)printBytes;
    memcpy(rb->MountPointReparseBuffer.PathBuffer, substitute.c_str(), subBytes);
    memcpy((BYTE*)rb->MountPointReparseBuffer.PathBuffer + subBytes + sizeof(WCHAR),
           target.c_str(), printBytes);

    DWORD returned = 0;
    // Input size = 8-byte reparse header (tag, data length, reserved) + the
    // MountPointReparseBuffer data described by ReparseDataLength.
    const DWORD inputSize = (DWORD)(8 + rb->ReparseDataLength);
    BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, raw.data(), inputSize,
                              nullptr, 0, &returned, nullptr);
    CloseHandle(h);
    return ok != FALSE;
}

// Makes `link` a junction to `target`.
//   - the target directory is created on every call: a cache under %TEMP% is
//     likely to be cleaned up, and a dangling junction would break the application
//   - a real directory is replaced only when it is empty
//   - a link to another target is never touched
static PjResult PjApplyRedirect(const std::wstring& link, const std::wstring& target) {
    if (link.empty() || target.empty() || !PjIsLocalAbsolutePath(target) ||
        PjNormalize(link) == PjNormalize(target)) {
        SetLastError(ERROR_BAD_PATHNAME);
        return PjFailed;
    }
    if (!PjEnsureDirectory(target)) return PjFailed;

    if (PjPathExists(link)) {
        if (PjIsReparsePoint(link)) {
            std::wstring current;
            if (PjReadJunctionTarget(link, current) && PjNormalize(current) == PjNormalize(target))
                return PjAlreadyCorrect;
            SetLastError(ERROR_ALREADY_EXISTS);
            return PjOtherLink;
        }
        if (!PjIsDirectory(link)) { SetLastError(ERROR_ACCESS_DENIED); return PjFailed; }
        if (!PjIsEmptyDirectory(link)) { SetLastError(ERROR_DIR_NOT_EMPTY); return PjSkippedNotEmpty; }
        if (!RemoveDirectoryW(link.c_str())) return PjFailed;
    }

    return PjCreateJunction(link, target) ? PjCreated : PjFailed;
}

#endif // PORTABLE_SHIM_DIR_REDIRECT_H
