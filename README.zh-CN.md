# FeatherApi

**告别臃肿，以羽毛之力调试 API。**

[English](README.md)

FeatherApi 是一款面向 Windows 的极致轻量级 API 调试工具。

![FeatherApi 概览](docs/images/featherapi-overview.png)

## 为什么是 FeatherApi？

- **告别臃肿**：基于 Windows 原生 Win32 界面和系统网络栈，不依赖 Electron，也不捆绑浏览器运行时。
- **轻巧启动**：单文件原生应用形态，适合放在 U 盘、开发工具箱或 CI 工作机中使用。
- **接口管理**：支持目录、子目录、接口、请求用例和接口复制、移动、重命名。
- **完整请求编辑**：支持 GET、POST、PUT、PATCH、DELETE 等常见方法，查询参数、请求头、JSON、Raw 和表单请求均可编辑。
- **响应可读**：显示请求耗时、响应头和原始或格式化后的响应体，悬停耗时可查看状态码。
- **JSON 工具**：内置 JSON 校验、格式化和压缩，错误信息尽量定位到行列。
- **OpenAPI / Swagger**：可导入 OpenAPI 3 和 Swagger 2 文档，自动生成目录、请求参数与 JSON 示例。
- **本地优先**：接口数据保存到本机，不要求登录或云端账号。

## 轻量化指标

| 项目 | 当前情况 |
| --- | --- |
| 底层开发语言 | C++17 |
| UI 技术 | **Windows 原生 Win32 API + Common Controls** |
| HTTP 实现 | Windows WinHTTP |
| 工作区 | SQLite 静态编译进 EXE |
| 第三方运行时 | 无 Electron / 无 .NET Runtime 要求 |
| x64 Release 体积 | 含 SQLite 的未签名 EXE 约 1.32 MiB |

EXE 已包含 SQLite，界面与网络使用 Windows 系统组件。旧系统会自动回退到传统 DPI 和 WinHTTP 代理接口。

## 获取与构建

### 下载发行版

Windows x64 用户可以从[最新发行版](https://github.com/yangka1212/FeatherApi/releases/latest)下载可直接运行的 ZIP 包。

### CMake

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Action Test
```

构建脚本自动发现 Visual Studio 工具链；产物位于 `build/release`。模块职责、Debug 构建与打包流程见 [开发架构](docs/architecture.md)。

要运行正式 EXE、真实公网 API、目录与接口核心流程，以及实际窗口样式截图测试，请在可交互的 Windows 桌面执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-real.ps1
```

测试范围、可配置的真实 API 地址与环境要求见 [真实场景测试](docs/real-testing.md)。

## 数据位置

日常操作、快捷键与交互回归说明见 [交互说明](docs/interaction.md)。

默认工作区的 SQLite 数据文件位于

```text
%LOCALAPPDATA%\FeatherApi-Win32\data.db
```

v3.5.10 可直接打开 v3.2.0 至 v3.5.9 创建的数据库。首次运行时如果只有旧版 `data.json`，程序会自动导入并保留原文件。之后数据库与旧 JSON 各自保存，数据不会双向同步。升级前请先退出旧版本，备份整个工作区文件夹。

Ctrl+S 保存当前接口或用例以及待提交的目录结构变更。其他标签的草稿会保留。Ctrl+Shift+S 保存全部。两种操作都在后台执行，连续保存会排队处理。最后一次按键后的修改仍保留为草稿。已保存的用例响应正文在查看时按需加载。

如果其他窗口修改了用例，导致旧响应无法读取，保存冲突时可选择将草稿单独导出到 `data.json.drafts-*.json`。其中的 `MissingResponseCaseIds` 列出缺少响应正文的用例 ID。

## 许可证

FeatherApi 采用 [MIT 许可证](LICENSE)开源。

## Code signing policy（代码签名政策）

Windows 代码签名正在准备中，现有发行文件尚未签名。
计划接入 SignPath Foundation，维护者职责、签名状态与隐私说明见
[代码签名政策](docs/code-signing.md)，申请和接入步骤见
[签名接入说明](docs/signing-setup.zh-CN.md)。
