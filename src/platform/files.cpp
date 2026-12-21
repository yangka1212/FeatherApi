#include "platform/files.h"
#include <cstring>
#include <filesystem>

namespace winFiles {
bool sameContents(const std::wstring& first, const std::wstring& second) {
    const auto open = [](const std::wstring& path) {
        return FileHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    };
    auto a = open(first), b = open(second);
    if (!a || !b) return false;
    char left[32768], right[32768];
    DWORD n = 0, m = 0;
    do {
        if (!ReadFile(a.handle, left, sizeof left, &n, nullptr) ||
            !ReadFile(b.handle, right, sizeof right, &m, nullptr) ||
            n != m || std::memcmp(left, right, n)) return false;
    } while (n);
    return true;
}


// Use std::filesystem for path manipulation only. Recent static MSVC runtimes
// can import CreateFile2 (Windows 8+) for filesystem status queries.
State state(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return State::Present;
    const auto error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
        ? State::Missing : State::Error;
}

bool ensureParentDirectory(const std::wstring& path) {
    if (path.empty()) return false;
    const auto parent = std::filesystem::path(path).parent_path();
    if (parent.empty()) return true;
    const auto attributes = GetFileAttributesW(parent.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

    const auto relative = parent.relative_path();
    if (relative.empty()) return false;
    auto current = parent.root_path();
    for (const auto& part : relative) {
        current /= part;
        if (CreateDirectoryW(current.c_str(), nullptr)) continue;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
        const auto existing = GetFileAttributesW(current.c_str());
        if (existing == INVALID_FILE_ATTRIBUTES || !(existing & FILE_ATTRIBUTE_DIRECTORY)) return false;
    }
    return true;
}
}
