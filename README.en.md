<p align="right"><a href="README.md">简体中文</a> &nbsp;·&nbsp; <strong>English</strong></p>

<h1 align="center">
  <img src="docs/images/featherapi-logo.png" width="176" alt="FeatherApi app icon"><br>
  FeatherApi
</h1>

<p align="center">
  <strong>A 1.32 MiB native HTTP client for Windows</strong><br>
  No installer or account required. Save a request with its response and replay it later.
</p>

<p align="center">
  <a href="https://github.com/yangka1212/FeatherApi/releases/latest"><img src="docs/images/download-windows.svg" alt="Download the latest FeatherApi release for Windows x64"></a>
</p>

<p align="center">
  <a href="#featherapi-vs-postman">vs Postman</a> &nbsp;·&nbsp;
  <a href="docs/interaction.md">Guide (中文)</a> &nbsp;·&nbsp;
  <a href="https://github.com/yangka1212/FeatherApi/releases">Releases</a> &nbsp;·&nbsp;
  <a href="https://github.com/yangka1212/FeatherApi/issues">Issues</a>
</p>

![FeatherApi showing two saved cases for an order lookup, the request parameters and the JSON response for a paid order](docs/images/featherapi-overview-en.png)

## FeatherApi vs Postman

Both Windows desktop apps let you send requests without signing in. With FeatherApi, you can also **organize endpoints, save cases and switch hosts** without an account.

| Task | FeatherApi | Postman |
| --- | --- | --- |
| Start | **Run a single EXE** | Run the [Windows installer](https://learning.postman.com/docs/getting-started/installation/install-app/) |
| Reuse | **Save cases in local folders.** Each case can include its response. | Browse [local history](https://learning.postman.com/docs/getting-started/basics/using-api-client/). Sign in to save requests to collections. |
| Hosts | **Switch hosts** and keep the path and query. | Sign in to manage host variables in a workspace. |
| Focus | Portable HTTP debugging with local storage | Multiple protocols, scripted tests and [team sync](https://learning.postman.com/docs/collaborating-in-postman/using-workspaces/overview) |

## One endpoint, two cases

The screenshot shows two ways to look up an order. Saving both cases lets you revisit a failure later with the exact parameters that produced it. The app's controls are in Chinese.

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
