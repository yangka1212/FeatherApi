#pragma once

#include "domain/models.h"
#include <optional>

std::wstring win32DataPath();
bool loadAppDataFromPath(const std::wstring& path, AppData& data);
bool saveAppDataToPath(const AppData& data, const std::wstring& path);

enum class WorkspaceLoad { Loaded, Missing, Unreadable, Corrupt, CorruptUnbacked, DatabaseMissing, Unsupported };
enum class WorkspaceSave { Saved, Failed, Conflict, Protected, BackupFailed };

// One session per open workspace. Only a successful load or a confirmed missing
// file grants permission to save. The revision belongs to the bytes we loaded.
class WorkspaceStore {
public:
    explicit WorkspaceStore(const std::wstring& path) : path_(path) {}
    WorkspaceLoad load(AppData& data);
    WorkspaceSave save(const AppData& data);
    bool saveLayout(const AppData& data);
    bool restoreBackup();
    std::wstring saveConflictCopy(const AppData& data) const;

    // Preserve layout and conflict exports when SQLite owns the document.
    void attachLayout(AppData& data);
    bool publishMigration(const std::wstring& temporary, const std::wstring& destination,
                          const AppData& data) const;

private:
    std::wstring path_, corruptCopy_;
    WorkspaceLoad state_ = WorkspaceLoad::Unreadable;
    std::optional<size_t> revision_;
    std::string previousLayout_;
};

bool saveEnvironmentSettings(const EnvironmentSettings& data, const std::wstring& workspace,
                             const EnvironmentSettings* previous = nullptr);
bool loadEnvironmentSettings(EnvironmentSettings& data,const std::wstring& workspace);
