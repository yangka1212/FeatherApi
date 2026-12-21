#include "ui/dpi.h"

namespace uiDpi {
namespace {
template<class Function>
Function resolve(HMODULE module, const char* name) {
    if (!module) return nullptr;
    return reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(module, name)));
}

const HMODULE user32 = GetModuleHandleW(L"user32.dll");
}

void initialize() {
    // The manifest normally sets awareness first. Never override that choice.
    const auto setContext = resolve<BOOL (WINAPI*)(HANDLE)>(user32, "SetProcessDpiAwarenessContext");
    const auto perMonitorV2 = reinterpret_cast<HANDLE>(-4);
    if (setContext && (setContext(perMonitorV2) || GetLastError() == ERROR_ACCESS_DENIED)) return;
    if (!IsProcessDPIAware()) SetProcessDPIAware();
}

UINT system() {
    static const auto getDpi = resolve<UINT (WINAPI*)()>(user32, "GetDpiForSystem");
    if (getDpi) {
        const UINT dpi = getDpi();
        if (dpi) return dpi;
    }
    HDC dc = GetDC(nullptr);
    if (!dc) return 96;
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    return dpi > 0 ? static_cast<UINT>(dpi) : 96;
}

UINT forWindow(HWND window) {
    if (!window) return system();
    static const auto getDpi = resolve<UINT (WINAPI*)(HWND)>(user32, "GetDpiForWindow");
    if (getDpi) {
        const UINT dpi = getDpi(window);
        if (dpi) return dpi;
    }
    // Windows 8.1 supports per-monitor awareness via the manifest and Shcore.
    static const auto getMonitorDpi = resolve<HRESULT (WINAPI*)(HMONITOR, int, UINT*, UINT*)>(
        LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), "GetDpiForMonitor");
    if (getMonitorDpi) {
        UINT x = 0, y = 0;
        const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        if (SUCCEEDED(getMonitorDpi(monitor, 0 /* MDT_EFFECTIVE_DPI */, &x, &y)) && x) return x;
    }
    return system();
}

void adjustFrame(RECT& frame, DWORD style, DWORD exStyle, UINT dpi) {
    static const auto adjust = resolve<BOOL (WINAPI*)(RECT*, DWORD, BOOL, DWORD, UINT)>(
        user32, "AdjustWindowRectExForDpi");
    RECT adjusted = frame;
    if (adjust && adjust(&adjusted, style, FALSE, exStyle, dpi)) frame = adjusted;
    else AdjustWindowRectEx(&frame, style, FALSE, exStyle);
}
}
