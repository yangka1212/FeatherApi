cmake_minimum_required(VERSION 3.20)
project(FeatherApi LANGUAGES C CXX)

if(NOT WIN32)
  message(FATAL_ERROR "FeatherApi requires Windows and the Windows SDK.")
endif()
enable_language(RC)
include(CTest)
include(cmake/MsvcDependencies.cmake)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Use the same static runtime for development and the portable release package.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
  # Prefer size and let the linker discard unused data alongside unused code.
  add_compile_options("$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/Os;/Gw;/Zc:inline>")
  add_link_options("$<$<CONFIG:Release>:/OPT:REF,ICF>")
  # Limit automatic inlining without overriding a custom inlining level.
  # The application uses exceptions but no dynamic_cast or typeid.
  string(REPLACE "/Ob2" "/Ob1" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
  string(REPLACE "/Ob2" "/Ob1" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
  add_compile_options("$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/GR->")
endif()

add_library(FeatherBuildOptions INTERFACE)
target_include_directories(FeatherBuildOptions INTERFACE "${PROJECT_SOURCE_DIR}/src")
target_compile_definitions(FeatherBuildOptions INTERFACE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
  WINVER=0x0601 _WIN32_WINNT=0x0601)
if(MSVC)
  target_compile_options(FeatherBuildOptions INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4;/WX;/permissive-;/Gy>")
endif()

# Domain code has no Windows, persistence, network or UI dependencies.
add_library(FeatherDomain STATIC src/domain/interaction_state.cpp src/domain/save_delta.cpp)
target_link_libraries(FeatherDomain PUBLIC FeatherBuildOptions)

add_library(FeatherPlatform STATIC src/platform/encoding.cpp src/platform/identity.cpp src/platform/files.cpp)
target_link_libraries(FeatherPlatform PUBLIC FeatherBuildOptions PRIVATE ole32)

add_library(FeatherJson STATIC src/json/json.cpp)
target_link_libraries(FeatherJson PUBLIC FeatherBuildOptions PRIVATE FeatherPlatform)

add_library(FeatherApplication STATIC src/application/openapi_import.cpp src/application/request_operations.cpp
  src/application/url_query.cpp)
target_link_libraries(FeatherApplication PUBLIC FeatherDomain PRIVATE FeatherJson FeatherPlatform)

add_library(FeatherSQLite STATIC third_party/sqlite/sqlite3.c)
target_include_directories(FeatherSQLite PUBLIC third_party/sqlite)
# Regenerate the parser and keyword tables with the same options when changing
# this list. See third_party/sqlite/README.md for the offline build procedure.
set(sqlite_options_file "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite/options.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sqlite_options_file}")
file(STRINGS "${sqlite_options_file}" sqlite_options)
target_compile_definitions(FeatherSQLite PRIVATE WINVER=0x0601 _WIN32_WINNT=0x0601
  ${sqlite_options})
if(MSVC)
  target_compile_options(FeatherSQLite PRIVATE /utf-8 "$<$<CONFIG:Release>:/Gy>")
endif()

add_library(FeatherInfrastructure STATIC src/infrastructure/storage.cpp src/infrastructure/sqlite_workspace.cpp
  src/infrastructure/http_client.cpp)
target_link_libraries(FeatherInfrastructure PUBLIC FeatherDomain PRIVATE FeatherJson FeatherPlatform winhttp FeatherSQLite shell32 ole32)

set(FEATHER_UI_COMPONENTS src/ui/dpi.cpp src/ui/environment_page.cpp src/ui/editor/code_editor.cpp src/ui/sidebar_tree.cpp
  src/ui/response/response_search.cpp src/ui/openapi_download.cpp)
add_library(FeatherUi STATIC src/ui/main_window.cpp ${FEATHER_UI_COMPONENTS})
target_include_directories(FeatherUi PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(FeatherUi PUBLIC FeatherBuildOptions PRIVATE
  FeatherApplication FeatherInfrastructure FeatherJson FeatherPlatform comctl32 comdlg32 shlwapi)

set_property(SOURCE resources.rc APPEND PROPERTY OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/FeatherApi.ico")
add_executable(FeatherApi WIN32 src/app/main.cpp resources.rc app.manifest)
target_link_libraries(FeatherApi PRIVATE FeatherUi FeatherInfrastructure)
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  target_sources(FeatherApi PRIVATE src/platform/msvc_clock.cpp)
endif()
install(TARGETS FeatherApi RUNTIME DESTINATION . COMPONENT Runtime)

if(BUILD_TESTING)
  if(MSVC)
    add_test(NAME FeatherWindowsImports COMMAND "${CMAKE_COMMAND}"
      "-DLINKER=${CMAKE_LINKER}" "-DEXE=$<TARGET_FILE:FeatherApi>"
      -P "${PROJECT_SOURCE_DIR}/cmake/CheckWindowsImports.cmake")
  endif()
  add_test(NAME FeatherArchitecture COMMAND "${CMAKE_COMMAND}"
    "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}" -P "${PROJECT_SOURCE_DIR}/cmake/CheckArchitecture.cmake")
  add_executable(FeatherApiSelfTests tests/self_tests.cpp)
  target_link_libraries(FeatherApiSelfTests PRIVATE
    FeatherApplication FeatherInfrastructure FeatherJson FeatherPlatform comctl32 ws2_32)
  add_test(NAME FeatherApiSelfTests COMMAND FeatherApiSelfTests)
  add_executable(FeatherSaveDeltaTests tests/save_delta_tests.cpp)
  target_link_libraries(FeatherSaveDeltaTests PRIVATE FeatherDomain)
  add_test(NAME FeatherSaveDeltaTests COMMAND FeatherSaveDeltaTests)
  add_executable(FeatherSqliteTests tests/sqlite_tests.cpp)
  target_link_libraries(FeatherSqliteTests PRIVATE FeatherApplication FeatherInfrastructure FeatherPlatform FeatherSQLite)
  add_test(NAME FeatherSqliteTests COMMAND FeatherSqliteTests)

  add_executable(FeatherApiHttpStreamTests tests/http_stream_tests.cpp)
  target_link_libraries(FeatherApiHttpStreamTests PRIVATE
    FeatherInfrastructure FeatherJson FeatherPlatform ws2_32)
  add_test(NAME FeatherApiHttpStreamTests COMMAND FeatherApiHttpStreamTests)
  set_tests_properties(FeatherApiHttpStreamTests PROPERTIES TIMEOUT 60)

  # Runs only from scripts/test-real.ps1: it calls a live remote service and
  # must not make the offline CTest suite depend on internet availability.
  add_executable(FeatherApiLiveHttpTests tests/live_http_tests.cpp)
  target_link_libraries(FeatherApiLiveHttpTests PRIVATE
    FeatherApplication FeatherInfrastructure FeatherJson FeatherPlatform)

  # White-box controller tests compile the UI once in the test translation unit.
  add_executable(FeatherApiUiTests tests/ui_self_tests.cpp ${FEATHER_UI_COMPONENTS} resources.rc app.manifest)
  target_include_directories(FeatherApiUiTests PRIVATE "${PROJECT_SOURCE_DIR}")
  target_link_libraries(FeatherApiUiTests PRIVATE
    FeatherApplication FeatherInfrastructure FeatherJson FeatherPlatform comctl32 comdlg32 shlwapi)
  add_test(NAME FeatherApiUiTests COMMAND FeatherApiUiTests --test)
  foreach(scenario locked retry recover loading)
    add_test(NAME Workspace_${scenario} COMMAND FeatherApiUiTests --${scenario})
    set_tests_properties(Workspace_${scenario} PROPERTIES TIMEOUT 15)
  endforeach()
  set_tests_properties(FeatherApiSelfTests FeatherApiUiTests PROPERTIES TIMEOUT 60)
endif()
