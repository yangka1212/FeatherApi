cmake_minimum_required(VERSION 3.20)
# Check the linked executable, including imports introduced by the static CRT.
execute_process(COMMAND "${LINKER}" /dump /imports "${EXE}"
  OUTPUT_VARIABLE imports COMMAND_ERROR_IS_FATAL ANY)
string(TOLOWER "${imports}" imports)
if(NOT imports MATCHES "kernel32[.]dll")
  message(FATAL_ERROR "Could not read Windows imports from ${EXE}")
endif()
foreach(symbol winsqlite3.dll sqlite3.dll shcore.dll CreateFile2
    GetDpiForSystem GetDpiForWindow SetProcessDpiAwarenessContext
    AdjustWindowRectExForDpi GetSystemMetricsForDpi SystemParametersInfoForDpi
    GetSystemTimePreciseAsFileTime GetTempPath2W WaitOnAddress WakeByAddressSingle
    WakeByAddressAll SetThreadDescription)
  string(TOLOWER "${symbol}" name)
  if(imports MATCHES "[ \t]${name}[ \t\r\n]")
    message(FATAL_ERROR "${EXE} has an incompatible static import: ${symbol}")
  endif()
endforeach()
