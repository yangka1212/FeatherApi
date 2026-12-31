<p align="right"><strong>简体中文</strong> &nbsp;·&nbsp; <a href="README.en.md">English</a></p>

<h1 align="center">
  <img src="docs/images/featherapi-logo.png" width="176" alt="FeatherApi 应用图标"><br>
  FeatherApi
</h1>

<p align="center">
  <strong>Windows 原生 HTTP 调试工具 · 单文件 1.32 MiB</strong><br>
  免安装，免登录。把请求和响应一起存成用例。
</p>

<p align="center">
  <a href="https://github.com/yangka1212/FeatherApi/releases/latest"><img src="docs/images/download-windows.svg" alt="下载最新版 FeatherApi · Windows x64"></a>
</p>

<p align="center">
  <a href="#featherapi-vs-postman">对比 Postman</a> &nbsp;·&nbsp;
  <a href="docs/interaction.md">使用指南</a> &nbsp;·&nbsp;
  <a href="https://github.com/yangka1212/FeatherApi/releases">版本记录</a> &nbsp;·&nbsp;
  <a href="https://github.com/yangka1212/FeatherApi/issues">反馈问题</a>
</p>

![FeatherApi 订单查询示例，同一接口下保存了已支付和订单不存在两个用例，右侧显示请求参数与 JSON 响应](docs/images/featherapi-overview.png)

## FeatherApi vs Postman

两款 Windows 桌面客户端都能免登录发请求。用 FeatherApi，**整理接口、保存用例、切换环境**也无需账号。

| 使用场景 | FeatherApi | Postman |
| --- | --- | --- |
| 首次运行 | **双击 EXE**，无需安装 | 运行 [Windows 安装程序](https://learning.postman.com/docs/getting-started/installation/install-app/) |
| 复用请求 | **本地目录分组**，每个接口可存多组请求和响应 | [轻量客户端](https://learning.postman.com/docs/getting-started/basics/using-api-client/)保留本地历史，登录后可将请求存入集合 |
| 切换环境 | **直接切换 Host**，保留路径和查询参数 | 登录工作区后可管理环境和变量 |
| 适合场景 | 个人 HTTP 调试，工作区保存在本机 | 多协议调试、脚本测试和[团队协作](https://learning.postman.com/docs/collaborating-in-postman/using-workspaces/overview) |

## 一个接口，两个用例

截图里的「查询订单」存了两个用例。下次排查订单为何查不到，点开 `404 · 订单不存在` 就能看到当时的参数和响应。

1. **发送请求。** 运行 `FeatherApi.exe`，新建 `GET` 接口。按 <kbd>Ctrl</kbd> + <kbd>L</kbd> 定位到地址栏，填入自己的接口地址，按 <kbd>Ctrl</kbd> + <kbd>Enter</kbd> 发送。
2. **保留成功响应。** 示例中 `id=1042` 返回已支付订单。打开「保存」旁的下拉菜单，选择「另存为用例」，命名为 `200 · 已支付`。
3. **复现异常。** 在同一接口标签里，把 `id` 改成不存在的编号，重新发送，再另存为 `404 · 订单不存在`。以后也可以切到测试环境重发这两条请求。

如果改了参数值却还没重新发送，FeatherApi 会提示只保存请求，避免把旧响应配给新参数。

## 日常调试

- **导入接口**　右键目录，选择「导入 OpenAPI/Swagger」，粘贴 OpenAPI 3 或 Swagger 2 的 JSON 文档地址，自动生成目录、参数和请求示例。
- **编辑请求**　URL 和 Params 双向同步，参数和请求头可逐项开关。支持 `GET`、`POST`、`PUT`、`PATCH`、`DELETE`、`HEAD`、`OPTIONS`，可发送 JSON、Raw、URL 编码表单或通过 Multipart 上传文件。
- **检查响应**　查看状态码、耗时和响应头，在原文与格式化视图之间切换。按 <kbd>Ctrl</kbd> + <kbd>F</kbd> 查找字段。内置 JSON 校验、格式化和压缩。
- **保留草稿**　<kbd>Ctrl</kbd> + <kbd>S</kbd> 保存当前接口或用例及目录变更，其他标签保留草稿。<kbd>Ctrl</kbd> + <kbd>Shift</kbd> + <kbd>S</kbd> 保存全部。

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
