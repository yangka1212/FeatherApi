#pragma once

#include "platform/windows.h"

// Windows 8.1+ sends this message even when built with Windows 7 headers.
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

namespace uiDpi {
void initialize();
UINT system();
UINT forWindow(HWND window);
void adjustFrame(RECT& frame, DWORD style, DWORD exStyle, UINT dpi);
}
