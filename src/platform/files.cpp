#include "platform/files.h"
#include "platform/encoding.h"
#include "platform/identity.h"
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

bool BackupRotation::stage(const std::wstring& path, std::wstring& pending) {
    if (lock_ || pending.empty()) return false;
    const auto base = path + L".bak.";
    // Some SQLite errors release the database write lock before COMMIT
    // returns. Keep other rotations out until this one is accepted or undone.
    lock_.handle = CreateFileW((base + L"lock").c_str(), DELETE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (!lock_) return false;
    // Shift only the prefix before the first gap. If all slots are full,
    // keep the oldest backup under a temporary name until the commit.
    slots_[0] = pending;
    int gap = 1;
    for (; gap <= 3; ++gap) {
        slots_[gap] = base + std::to_wstring(gap);
        const DWORD attrs = GetFileAttributesW(slots_[gap].c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
            break;
        }
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) || (gap == 3 && (attrs & FILE_ATTRIBUTE_READONLY))) return false;
    }
    if (gap == 4) slots_[4] = base + toWide(newId());
    gap_ = gap;
    for (int i = gap - 1; i >= 0; --i) {
        if (MoveFileExW(slots_[i].c_str(), slots_[i + 1].c_str(), MOVEFILE_WRITE_THROUGH)) continue;
        undo(i + 1);
        return false;
    }
    pending.clear();
    return true;
}

void BackupRotation::undo(int first) noexcept {
    // Reverse only completed moves. Never overwrite a file created by
    // another program, or remove an old backup if a move back is blocked.
    for (int i = first; i < gap_; ++i) {
        if (!MoveFileExW(slots_[i + 1].c_str(), slots_[i].c_str(), MOVEFILE_WRITE_THROUGH)) break;
        if (i == 0) DeleteFileW(slots_[0].c_str()); // Our uncommitted snapshot.
    }
    gap_ = 0;
}

BackupRotation::~BackupRotation() { undo(0); }

void BackupRotation::commit() noexcept {
    if (gap_ == 4) DeleteFileW(slots_[4].c_str());
    gap_ = 0;
    lock_.close();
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
