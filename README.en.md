<p align="right"><a href="README.md">简体中文</a> &nbsp;·&nbsp; <strong>English</strong></p>

<h1 align="center">
  <img src="docs/images/featherapi-logo.png" width="176" alt="FeatherApi app icon"><br>
  FeatherApi
</h1>

<p align="center">
  <strong>A native HTTP client for Windows</strong><br>
  <strong>Single 1.32 MiB EXE</strong> &nbsp;·&nbsp; No installer &nbsp;·&nbsp; No sign-in
</p>

<p align="center">
  <a href="https://github.com/yangka1212/FeatherApi/releases/latest"><img src="docs/images/download-windows.svg" alt="Download the latest FeatherApi release for Windows x64"></a>
</p>

![FeatherApi showing a POST request to create an order, its JSON body and the 201 Created response](docs/images/featherapi-create-order-en.png)

## FeatherApi vs Postman

We launched each app five times on the same Windows 11 x64 PC, signed out with one blank GET request. Comparing warm-start medians, FeatherApi showed the **Send button about 2 seconds sooner** and used **about 95% less memory at idle**.

| Metric | FeatherApi 3.5.10 | Postman 12.42.3 |
| --- | --- | --- |
| File size | **1.32 MiB** EXE | 210.71 MiB installer |
| Window visible | **102 ms** | 671 ms |
| Send visible | **365 ms** | 2,408 ms |
| Idle memory | **18.8 MiB** | 403.3 MiB |
| Process count | **1** | 5 |
| Editor tabs | **3** | 7 |
| Tap to zoom | [<img src="docs/images/featherapi-3.5.10-get.png" width="320" alt="FeatherApi with a blank GET request and the local folder tree">](docs/images/featherapi-3.5.10-get.png) | [<img src="docs/images/postman-12.42.3-get.png" width="320" alt="Postman lightweight API Client with a blank GET request and the history sidebar">](docs/images/postman-12.42.3-get.png) |

FeatherApi groups request options under **Params, Headers and Body**. Browse endpoints and cases in one tree and switch hosts without signing in. The [Postman lightweight API Client](https://learning.postman.com/docs/getting-started/basics/using-api-client/) adds Authorization, Pre-request Script, Tests and Settings. Sign in to a workspace to use collections and environments.

<details>
<summary><strong>Test method and all five runs</strong></summary>

- **Downloads.** The [FeatherApi EXE](https://github.com/yangka1212/FeatherApi/releases/tag/v3.5.10) was 1,379,840 bytes, about 1/160 the size of the [official Postman installer](https://dl.pstmn.io/download/version/12.42.3/windows_64) (220,949,984 bytes). The installer matched the [WinGet checksum](https://github.com/microsoft/winget-pkgs/blob/master/manifests/p/Postman/Postman/12.42.3/Postman.Postman.installer.yaml). We launched Postman directly from the extracted app files, which totaled 556.45 MiB.
- **Setup.** Windows 11 x64 on an Intel Core i5-13600KF. After first-run setup we alternated apps, exiting between runs and keeping the OS cache warm. Times and memory figures above are medians. Results vary with hardware and workspace contents.
- **Launch.** Both launch timers started just before process creation. We recorded when the main window first became visible and when a window capture first showed the blue Send button. Timings include detection overhead. We sent no requests and did not measure API latency.
- **Memory.** Ten seconds after Send appeared, we summed the [private working sets](https://learn.microsoft.com/en-us/windows/win32/api/psapi/ns-psapi-process_memory_counters_ex2) of all processes with the same executable name as the app from that run, excluding shared pages and third-party input tools.

| In run order | FeatherApi | Postman |
| --- | --- | --- |
| Window (ms) | 105.1, 102.4, 102.3, 102.0, 102.1 | 684.9, 651.6, 674.3, 670.6, 669.1 |
| Send (ms) | 1106.7, 372.7, 335.1, 364.7, 337.8 | 2433.1, 2323.4, 2514.6, 2408.1, 2404.7 |
| Idle (MiB) | 19.5, 18.7, 18.8, 18.8, 18.9 | 415.5, 400.5, 403.3, 406.0, 401.8 |

</details>

## One endpoint, two cases

The [order lookup example](docs/images/featherapi-overview-en.png) shows two cases for the same endpoint. Open the failed case to see exactly which parameters produced the error. The app's controls are in Chinese.

1. **Send a request.** Run `FeatherApi.exe`, create a request and select `GET`. Press <kbd>Ctrl</kbd> + <kbd>L</kbd> to focus the address bar, enter your own endpoint URL and press <kbd>Ctrl</kbd> + <kbd>Enter</kbd> to send.
2. **Keep a successful response.** In the example, `id=1042` returns a paid order. Open the dropdown next to **Save** (保存), select **Save as case** (另存为用例) and name it `200 · Paid`.
3. **Reproduce a failure.** In the same tab, change `id` to an order number that doesn't exist, send again and save it as `404 · Not found`. Open either case in the sidebar to inspect its saved response or resend it against another host.

If you edit a parameter value after sending, FeatherApi warns you that saving a new case will keep only the request. Send it again to capture a matching response.

## Everyday debugging

- **Import endpoints.** Right-click a folder, choose **Import OpenAPI/Swagger** (导入 OpenAPI/Swagger) and paste the URL of an OpenAPI 3 or Swagger 2 JSON document. FeatherApi generates folders, parameters and example requests.
- **Edit requests.** The URL and Params table stay in sync. Toggle individual parameters and headers. Use `GET`, `POST`, `PUT`, `PATCH`, `DELETE`, `HEAD` or `OPTIONS` with JSON, raw text, URL-encoded forms or multipart file uploads.
- **Inspect responses.** Check status, timing and headers. Switch between raw and formatted views or press <kbd>Ctrl</kbd> + <kbd>F</kbd> to find a field. The JSON editor can validate, format and minify input.
- **Keep other tabs as drafts.** <kbd>Ctrl</kbd> + <kbd>S</kbd> saves the current request or case and pending folder changes. <kbd>Ctrl</kbd> + <kbd>Shift</kbd> + <kbd>S</kbd> saves everything.

## Downloads and development

The [latest Windows x64 release](https://github.com/yangka1212/FeatherApi/releases/latest) offers a standalone EXE and a portable ZIP. The [v3.5.10 build](https://github.com/yangka1212/FeatherApi/tree/v3.5.10) produces a **1.32 MiB EXE** and a **740 KiB ZIP**. The ZIP contains only `FeatherApi.exe` and the license.

FeatherApi uses C++17, Win32 and WinHTTP, with SQLite compiled into the EXE. It runs without Electron, a bundled browser or the .NET runtime.

<details>
<summary><strong>Local data, backups and upgrades</strong></summary>

Requests and cases live in `%LOCALAPPDATA%\FeatherApi-Win32\data.db` by default. Environment settings live in `environments.json` in the same folder. **Copying the EXE alone leaves your data behind.** Close all instances and back up the entire folder before upgrading or moving to another machine. Workspaces and backups can contain plaintext tokens. Redact them before sharing.

Version 3.5.10 opens databases from v3.2.0 through v3.5.9 directly. If only a legacy `data.json` exists, FeatherApi imports it on first launch and keeps the original. Subsequent changes do not sync between the two files.

FeatherApi queues saves in the background. Edits made after the last save command remain drafts. Saved response bodies load on demand when you view them.

If a save conflict makes a previous response unavailable, you can export drafts to `data.json.drafts-*.json`. The `MissingResponseCaseIds` field lists affected cases. See [backup and recovery](docs/interaction.md#工作区备份与恢复) (Chinese).

</details>

<details>
<summary><strong>Build and test from source</strong></summary>

Install the Visual Studio C++ x64 tools, Windows SDK, CMake 3.20+ and Ninja. From the repository root, run the following command to build the Release configuration and run the offline tests. The output goes to `build/release`.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Action Test
```

To test live APIs, exercise catalog operations and capture the production UI, run the following script on an interactive Windows desktop with Python 3.10+.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-real.ps1
```

Further reading in Chinese · [Architecture](docs/architecture.md) · [Live testing](docs/real-testing.md) · [Signing setup](docs/signing-setup.zh-CN.md)

</details>

## License and code signing

FeatherApi is available under the [MIT License](LICENSE). Version 3.5.10 is unsigned. See the [code signing and privacy policy](docs/code-signing.md) for the planned SignPath Foundation integration and maintainer responsibilities.
