<p align="right"><strong>简体中文</strong> &nbsp;·&nbsp; <a href="README.en.md">English</a></p>

<h1 align="center">
  <img src="docs/images/featherapi-logo.png" width="176" alt="FeatherApi 应用图标"><br>
  FeatherApi
</h1>

<p align="center">
  <strong>Windows 原生 HTTP 调试工具</strong><br>
  <strong>单文件 1.32 MiB</strong> &nbsp;·&nbsp; 免安装 &nbsp;·&nbsp; 免登录
</p>

<p align="center">
  <a href="https://github.com/yangka1212/FeatherApi/releases/latest"><img src="docs/images/download-windows.svg" alt="下载最新版 FeatherApi · Windows x64"></a>
</p>

![FeatherApi 创建订单示例，展示 POST 请求的 JSON 正文和 201 Created 响应](docs/images/featherapi-create-order-zh.png)

## FeatherApi vs Postman

Windows 11 x64 · i5-13600KF · 免登录空白 GET · 5 次热启动中位数 · 空闲 10 秒

![FeatherApi 3.5.10 与 Postman 12.42.3 对比，启动速度约为 Postman 的 6.6 倍，下载 1.32 与 210.71 MiB，空闲内存 18.8 与 403.3 MiB，启动耗时 365 与 2408 ms](docs/images/benchmark-core-zh.svg?v=3)

## 下载与开发

[**下载 Windows x64 最新版**](https://github.com/yangka1212/FeatherApi/releases/latest)，可选独立 EXE 或便携 ZIP。以 [v3.5.10](https://github.com/yangka1212/FeatherApi/tree/v3.5.10) 的构建产物为例，**EXE 约 1.32 MiB，ZIP 约 740 KiB**。压缩包内只有 `FeatherApi.exe` 和许可证。

FeatherApi 使用 C++17、Win32 和 WinHTTP，SQLite 已编入 EXE。无需安装 .NET 运行时，也不捆绑 Electron 或浏览器。

<details>
<summary><strong>工作区位置、备份与升级</strong></summary>

接口和用例默认保存在 `%LOCALAPPDATA%\FeatherApi-Win32\data.db`，环境配置保存在同目录的 `environments.json`。**只复制 EXE 不会带走数据。** 升级或换机前，请退出所有实例，备份整个工作区文件夹。工作区和备份可能包含明文令牌，分享前请先脱敏。

v3.5.10 可直接打开 v3.2.0 至 v3.5.9 的数据库。如果只有旧版 `data.json`，首次启动会导入并保留原文件。之后数据库与旧 JSON 不会互相同步。

连续保存时，程序会在后台排队写入。最后一次按下保存键后的修改仍是草稿。已保存的用例响应正文会在查看时按需加载。

保存遇到冲突且原响应无法读取时，可将草稿导出为 `data.json.drafts-*.json`。其中的 `MissingResponseCaseIds` 列出缺失响应正文的用例。详见[工作区备份与恢复](docs/interaction.md#工作区备份与恢复)。

</details>

<details>
<summary><strong>从源码构建与测试</strong></summary>

需要 Visual Studio C++ x64 工具、Windows SDK、CMake 3.20+ 和 Ninja。在仓库根目录运行以下命令，构建 Release 并执行离线测试。产物位于 `build/release`。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Action Test
```

如需测试公网 API、目录操作和实际窗口截图，请在装有 Python 3.10+ 的交互式 Windows 桌面运行下面的脚本。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-real.ps1
```

[开发架构](docs/architecture.md) · [真实场景测试](docs/real-testing.md) · [签名接入说明](docs/signing-setup.zh-CN.md)

</details>

## 许可证与代码签名

FeatherApi 采用 [MIT 许可证](LICENSE)。v3.5.10 尚未签名。SignPath Foundation 接入计划、维护者职责和隐私说明见[代码签名政策](docs/code-signing.md)。
