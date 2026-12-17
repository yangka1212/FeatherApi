# FeatherApi

**Say goodbye to bloat and debug APIs with the power of a feather.**

[中文](README.zh-CN.md)

FeatherApi is an ultra-lightweight API debugging tool for Windows.

![FeatherApi overview](docs/images/featherapi-overview.png)

## Why FeatherApi?

- **No bloat**: Built with the native Windows Win32 UI and system networking stack, without Electron or a bundled browser runtime.
- **Fast and portable**: A native single-file application that is convenient to carry on a USB drive, in a developer toolkit, or on a CI workstation.
- **API organization**: Manage folders, subfolders, APIs, request examples, and copy, move, or rename APIs.
- **Complete request editing**: Supports GET, POST, PUT, PATCH, and DELETE, with editable query parameters, headers, JSON, raw, and form requests.
- **Readable responses**: View elapsed time, response headers, and raw or formatted response bodies; hover over the duration to see the status code.
- **JSON tools**: Built-in JSON validation, formatting, and minification, with errors located as precisely as possible by line and column.
- **OpenAPI / Swagger**: Import OpenAPI 3 and Swagger 2 documents to automatically generate folders, request parameters, and JSON examples.
- **Local-first**: API data is stored locally, with no login or cloud account required.

## Lightweight Metrics

| Item | Current status |
| --- | --- |
| Core language | C++17 |
| UI technology | **Native Windows Win32 API + Common Controls** |
| HTTP implementation | Windows WinHTTP |
| Workspace | Windows built-in SQLite (winsqlite3.dll) |
| Third-party runtime | No Electron / No .NET Runtime required |
| x64 Release size | v3.4.0 unsigned build, approximately 671 KiB ZIP and 1212 KiB EXE |

FeatherApi stays lightweight by relying only on Windows system components, so no additional dependencies are required.

## Download and Build

### Download a Release

Windows x64 users can download the portable ZIP package from the [latest release](https://github.com/yangka1212/FeatherApi/releases/latest).

### CMake

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Action Test
```

The script discovers the Visual Studio C++ toolchain and writes artifacts to `build/release`. See the [architecture and development guide](docs/architecture.md) (Chinese) for module boundaries, Debug builds, and packaging.

To test the production EXE against live APIs, exercise core catalog workflows, and capture its actual UI styling on an interactive Windows desktop:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-real.ps1
```

See the [real scenario test guide](docs/real-testing.md) (Chinese) for scope, requirements, and how to select your own live API.

## Data Location

On Windows 10 and 11, FeatherApi uses the system SQLite library and stores the workspace in

```text
%LOCALAPPDATA%\FeatherApi-Win32\data.db
```

Close older versions and back up the workspace folder before upgrading. Version 3.4.0 opens existing 3.2.0 and 3.3.0 databases directly. If the folder contains only a legacy `data.json`, the app imports it and preserves the original. Subsequent changes to the database and the old JSON file do not sync.

Ctrl+S saves the current request or case and pending catalog changes. Other tabs keep their drafts. Ctrl+Shift+S saves all changes. Both shortcuts save in the background. Edits made while saving remain unsaved until the next save. Saved response bodies load when you view them.

## License

FeatherApi is licensed under the [MIT License](LICENSE).

## Code signing policy

Windows code signing is being prepared; existing releases are unsigned.
See the [code signing policy and privacy policy](docs/code-signing.md) for the
planned SignPath Foundation integration, maintainer roles, and signing status.
