#include "platform/windows.h"

namespace {
void WINAPI systemTime(FILETIME* value) {
    using Clock = decltype(&GetSystemTimeAsFileTime);
    static const auto precise = reinterpret_cast<Clock>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetSystemTimePreciseAsFileTime")));
    if (precise) precise(value);
    else GetSystemTimeAsFileTime(value);
}
}

// The 64-bit MSVC static STL can reference this Windows 8 import from its
// mutex implementation even for untimed locks (notably in Debug). Supply
// the import pointer at link time so the Windows 7 loader can start the EXE.
extern "C" const decltype(&GetSystemTimeAsFileTime) __imp_GetSystemTimePreciseAsFileTime = systemTime;
