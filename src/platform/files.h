#pragma once

#include "platform/windows.h"
#include <string>

namespace winFiles {
struct FileHandle {
    HANDLE handle;
    explicit FileHandle(HANDLE value) : handle(value) {}
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    bool close() {
        const bool ok = handle != INVALID_HANDLE_VALUE && CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
        return ok;
    }
    ~FileHandle() { close(); }
    explicit operator bool() const { return handle != INVALID_HANDLE_VALUE; }
};

bool sameContents(const std::wstring& first, const std::wstring& second);

// Stage while the writer owns the workspace. A successful stage takes
// ownership of the temporary file. Commit only after the workspace commits.
class BackupRotation {
public:
    bool stage(const std::wstring& path, std::wstring& pending);
    void commit() noexcept;
    ~BackupRotation();

private:
    FileHandle lock_{INVALID_HANDLE_VALUE};
    std::wstring slots_[5];
    int gap_ = 0;
    void undo(int first) noexcept;
};

enum class State { Present, Missing, Error };
State state(const std::wstring& path);
bool ensureParentDirectory(const std::wstring& path);
}
