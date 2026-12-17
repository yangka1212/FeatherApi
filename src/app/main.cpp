#include "ui/main_window.h"
#include "infrastructure/sqlite_workspace.h"

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto legacyPath = win32DataPath();
    SqliteWorkspace workspace(legacyPath);
    const MainWindowServices services{
        [&](AppData& data){return workspace.load(data);},
        {},
        [&](EnvironmentSettings& env){return loadEnvironmentSettings(env,legacyPath);},
        [&](const EnvironmentSettings& previous,const EnvironmentSettings& next){
            return saveEnvironmentSettings(next,legacyPath,&previous);
        }, TaskDialogIndirect,
        [&](const AppData& data){return workspace.saveLayout(data);},
        [&]{return workspace.restoreBackup();},
        [&](const AppData& data){return workspace.saveConflictCopy(data);},
        [&](const AppData& data,const SaveDelta& changes){return workspace.saveChanges(data,changes);},
        [&](const std::string& id){return workspace.storedResponse(id);}};
    return runMainWindow(instance, showCommand, services);
}
