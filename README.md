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

在同一台 Windows 11 x64 电脑上，两款客户端都免登录打开一个空白 GET 请求。取 5 轮热启动的中位数，FeatherApi 的「发送」按钮**提前约 2 秒出现**，空闲内存占用**低约 95%**。

| Win64 | FeatherApi 3.5.10 | Postman 12.42.3 |
| --- | --- | --- |
| 下载大小 | **1.32 MiB** 独立 EXE | 210.71 MiB 安装包 |
| 窗口出现 | **102 ms** | 671 ms |
| 发送按钮可见 | **365 ms** | 2,408 ms |
| 空闲内存 | **18.8 MiB** | 403.3 MiB |
| 应用进程 | **1 个** | 5 个 |
| 请求编辑页签 | **3 个** | 7 个 |
| 点击放大 | [<img src="docs/images/featherapi-3.5.10-get.png" width="320" alt="FeatherApi 空白 GET 请求，左侧为接口目录，右侧为请求和响应">](docs/images/featherapi-3.5.10-get.png) | [<img src="docs/images/postman-12.42.3-get.png" width="320" alt="Postman 轻量客户端的空白 GET 请求，左侧为历史记录">](docs/images/postman-12.42.3-get.png) |

FeatherApi 的请求区只保留 **Params、Headers、Body** 三个页签。无需登录，就能在左侧目录展开接口和用例，或在地址栏切换 Host。[Postman 轻量客户端](https://learning.postman.com/docs/getting-started/basics/using-api-client/)还提供授权、预请求脚本、测试和设置，登录工作区后可使用集合与环境。

<details>
<summary><strong>测试方法与 5 轮原始数据</strong></summary>

- **版本与下载**　[FeatherApi 独立 EXE](https://github.com/yangka1212/FeatherApi/releases/tag/v3.5.10) 为 1,379,840 字节，约为 [Postman 官方安装包](https://dl.pstmn.io/download/version/12.42.3/windows_64)（220,949,984 字节）的 1/160。Postman 安装包与 [WinGet 校验值](https://github.com/microsoft/winget-pkgs/blob/master/manifests/p/Postman/Postman/12.42.3/Postman.Postman.installer.yaml)一致。测试时直接从解包目录运行 Postman，程序文件合计 556.45 MiB。
- **测试环境**　Windows 11 x64，Intel Core i5-13600KF。两款应用完成首次启动后交替运行，每次退出再启动，保留系统缓存。表中耗时与内存取中位数，结果会随机器和工作区变化。
- **启动计时**　在创建进程前开始计时，分别记录主窗口首次可见、窗口截图中首次出现蓝色发送按钮的时间。计时包含检测开销。全程未发送请求，不涉及接口响应时间。
- **内存**　显示发送按钮后静置 10 秒，合计本次启动的同名应用进程的[私有工作集](https://learn.microsoft.com/en-us/windows/win32/api/psapi/ns-psapi-process_memory_counters_ex2)，不计共享内存和第三方输入法进程。

| 按轮次排列 | FeatherApi | Postman |
| --- | --- | --- |
| 主窗口 ms | 105.1, 102.4, 102.3, 102.0, 102.1 | 684.9, 651.6, 674.3, 670.6, 669.1 |
| 发送按钮 ms | 1106.7, 372.7, 335.1, 364.7, 337.8 | 2433.1, 2323.4, 2514.6, 2408.1, 2404.7 |
| 空闲内存 MiB | 19.5, 18.7, 18.8, 18.8, 18.9 | 415.5, 400.5, 403.3, 406.0, 401.8 |

</details>

## 一个接口，两个用例

[「查询订单」示例](docs/images/featherapi-overview.png)里存了两个用例。下次排查订单为何查不到，点开 `404 · 订单不存在` 就能看到当时的参数和响应。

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
