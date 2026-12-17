#pragma once

#include "domain/save_delta.h"
#include "infrastructure/storage.h"

// The supplied path is the legacy JSON path, also used to locate the
// environment and layout sidecars. The adjacent .db becomes authoritative.
class SqliteWorkspace {
public:
    explicit SqliteWorkspace(const std::wstring& legacyJsonPath);
    ~SqliteWorkspace();
    WorkspaceLoad load(AppData& data);
    WorkspaceSave saveChanges(const AppData& data, const SaveDelta& changes);
    ResponseBody storedResponse(const std::string& id) const;
    bool saveLayout(const AppData& data);
    bool restoreBackup();
    std::wstring saveConflictCopy(const AppData& data) const;

private:
    struct Session;
    WorkspaceStore legacy_;
    std::wstring path_, damagedCopy_;
    bool missingWithBackup_ = false;
    std::unique_ptr<Session> session_;
};
