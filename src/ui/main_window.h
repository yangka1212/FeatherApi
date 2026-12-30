#pragma once

#include "domain/save_delta.h"
#include "infrastructure/storage.h"
#include "platform/windows.h"
#include <commctrl.h>
#include <functional>

// Dependencies are supplied by the executable composition root (or a test fixture).
struct MainWindowServices {
    std::function<WorkspaceLoad(AppData&)> loadData;
    std::function<WorkspaceSave(const AppData&)> saveData;
    std::function<bool(EnvironmentSettings&)> loadEnvironments;
    std::function<bool(const EnvironmentSettings&, const EnvironmentSettings&)> saveEnvironments;
    HRESULT (WINAPI *showTaskDialog)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
    std::function<bool(const AppData&)> saveLayout;
    std::function<bool()> restoreBackup;
    std::function<ConflictCopyResult(const AppData&, ConflictCopyMode)> exportConflictCopy;
    std::function<WorkspaceSave(const AppData&, const SaveDelta&)> saveChanges{};
    std::function<ResponseBody(const std::string&)> storedResponse{};
};

int runMainWindow(HINSTANCE instance, int showCommand, const MainWindowServices& services);
