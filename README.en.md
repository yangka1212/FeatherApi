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

Windows 11 x64 · i5-13600KF · Blank GET, signed out · Median of 5 warm starts · 10 s idle

![FeatherApi 3.5.10 vs Postman 12.42.3. FeatherApi starts in about one sixth of the time (6.6× speedup). Download 1.32 vs 210.71 MiB, idle memory 18.8 vs 403.3 MiB, startup time 365 vs 2408 ms](docs/images/benchmark-core-en.svg?v=3)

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
