# 开发架构

FeatherApi 使用 C++17、Win32 和 WinHTTP。模块在编译时形成静态库，最终仍输出一个原生 EXE；不引入第三方运行时。CMake 是源码清单、编译选项、链接依赖和测试注册的唯一入口。

## 目录与职责

| 目录 | 职责 | CMake 目标 |
| --- | --- | --- |
| `src/domain` | 请求、用例、目录、响应模型；编辑基线、脏状态比较、导航及搜索规则；字段规范化 | `FeatherDomain` |
| `src/application` | OpenAPI / Swagger 文档映射、导入冲突处理、请求复制和 URL 参数同步 | `FeatherApplication` |
| `src/infrastructure` | SQLite 工作区、JSON 迁移、布局与环境配置、备份恢复、WinHTTP、表单编码与文件读取 | `FeatherInfrastructure` |
| `src/json` | JSON 解析、校验、格式化和序列化公共能力 | `FeatherJson` |
| `src/platform` | Windows 头文件配置、UTF-8 转换、GUID 生成、文件与时钟兼容处理 | `FeatherPlatform`、`FeatherApi` |
| `third_party/sqlite` | 从 SQLite 官方源码按工作区配置生成的合并源码与头文件 | `FeatherSQLite` |
| `src/ui` | Win32 窗口、控件、事件、异步任务及界面状态 | `FeatherUi` |
| `src/app` | 程序入口及生产依赖组装 | `FeatherApi` |
| `tests` | 功能、增量保存、SQLite、流式上传和真实 Win32 控制器回归 | 五个离线测试 EXE，另有公网测试入口 |
| `cmake` | 构建辅助、Visual Studio 兼容入口、依赖边界检查 | `FeatherArchitecture` 测试 |
| `scripts` | 工具链发现、构建、测试、打包入口 | — |

```mermaid
flowchart TD
    App[app：组装生产依赖] --> UI[ui：Win32 控制器]
    App --> Infra[infrastructure：存储 / HTTP]
    UI --> Application[application：导入 / 复制]
    UI --> Infra
    UI --> Domain[domain：数据与交互规则]
    Application --> Domain
    Infra --> Domain
    Application --> Json[json：解析 / 校验 / 格式化]
    Infra --> Json
    Json --> Platform[platform：Windows 基础能力]
```

图中展示主要调用关系。UI 也直接使用 JSON 工具和平台工具；JSON 使用 domain 中的文本比较函数。`domain` 只使用标准库，不包含 Windows、UI、网络或文件存储接口。应用逻辑不调用存储层，导入函数接收文档内容和目标目录，由调用方决定如何获取文档与保存结果。

## 模块接口与约束

- 按需包含模块头文件，例如 `application/openapi_import.h`，不再使用聚合全部声明的 `app.h`。
- `domain/models.h` 只定义数据模型，不持有 HWND、HINTERNET 或线程；这些运行时资源归 UI / HTTP 实现所有。
- `json/json.h` 是校验、格式化的公共接口。`json/detail/value.h` 是应用导入和存储序列化共享的内部 JSON 表示；界面不应直接操作它。
- `src/app/main.cpp` 为当前工作区创建一个 `SqliteWorkspace`，通过 `MainWindowServices` 提供读写、恢复、另存副本和布局保存操作。测试使用独立文件和可控的对话框结果，不访问日常数据。
- 保留 WinHTTP 取消句柄接口和原有任务生命周期。HTTP 抽象、窗口内部状态对象及更细的控件拆分可随具体功能继续演进。
- `FeatherArchitecture` 检查模块间的本地头文件依赖，阻止 domain 依赖基础设施、应用逻辑反向依赖 UI 等情况。新增模块时需要明确更新允许关系。

UI 测试目前仍通过包含 `ui/main_window.cpp` 访问内部控制器，测试目标不再链接 `FeatherUi`，因此不会重复定义。依赖替换已改为 `MainWindowServices`，不再通过宏重命名生产函数。主窗口仍是单窗口控制器，内部保留原有状态与事件处理；本次重构没有把它改造成完整的 MVC 框架。

## 界面样式与绘制

- `src/ui/theme.h` 集中定义颜色、字体规格和常用布局尺寸。主窗口用 `px()` 缩放 96 DPI 下的逻辑尺寸，小弹窗用 `dialogPx()`。环境管理页沿用资源模板字体和对话框单位，带 `_DLU` 的尺寸由 `MapDialogRect` 换算。
- `src/ui/button_style.h` 根据按钮类型和悬停、按下、禁用、焦点状态返回配色。控件负责读取 Win32 状态、绘制文字和专用图标，并决定焦点框何时显示。
- `src/ui/drawing.h` 提供圆角、焦点框、填充和双缓冲。绘图函数接收设备像素，圆角值表示椭圆直径。`PaintBuffer` 保留原坐标，离开作用域时将指定区域复制回目标 DC，应在 `EndPaint` 前完成。

## 单文件体积

MSVC Release 构建限制 C 和 C++ 自动内联，链接时移除未使用的函数和数据、合并相同的代码。C++ 保留异常处理，关闭当前未用的运行时类型信息。以后若引入 `dynamic_cast` 或 `typeid`，需要重新检查 `/GR-`。

JSON 输出共用字符串和文件两种写入方式。临时文件用 32 KiB 缓冲区合并小块写入，大段响应分块直接写入，成功关闭后才替换目标。HTTP 响应头按行解析，布局数值由 `std::from_chars` 读取，备份恢复前使用 Win32 分块比较文件。这样避免将通用流和区域设置相关代码静态链接到主程序。

使用 MSVC 19.51 构建时，未签名 x64 EXE 从 v3.5.0 的 1,585,152 字节减至精简 SQLite 后的 1,516,032 字节，再经上述 C++ 和文件读写优化减至 1,317,376 字节。加入编辑器加载优化后，v3.5.2 为 1,317,888 字节。不同工具链的结果可能略有差异。

工作区使用独立的文件连接，JSON 字段由 `FeatherJson` 解析。裁剪范围见 [SQLite 构建说明](../third_party/sqlite/README.md)。保留线程安全、事务、WAL、在线备份、触发器和完整性检查。升级 SQLite 时需同时跑 Debug 和 Release 回归，尤其要验证已有数据库的读写、冲突检测和备份恢复。

## Windows 兼容性

- 以 Windows 7 SP1 x64 为兼容目标，编译时设置 `WINVER` 和 `_WIN32_WINNT` 为 `0x0601`。MSVC 构建的 `FeatherWindowsImports` 测试检查最终 EXE 是否直接导入已知不兼容的函数和 DLL。导入检查无法覆盖所有运行时差异，发布前仍需在目标系统验证。
- DPI 感知由清单优先声明。`ui/dpi.cpp` 动态查询新版 User32 接口，Windows 8.1 可通过 Shcore 查询显示器 DPI。旧系统使用系统 DPI、`GetDeviceCaps` 和 `AdjustWindowRectEx`，读取失败时按 96 DPI 处理。
- 工作区文件检查和目录创建使用传统 Win32 接口，避免新版 MSVC 文件系统实现引入 `CreateFile2`。64 位 MSVC 静态运行库的精确时间查询通过 `msvc_clock.cpp` 按需解析，旧系统使用 `GetSystemTimeAsFileTime`。
- WinHTTP 不支持自动代理时使用系统默认代理配置。不支持单独设置响应头超时时保留常规接收超时。HTTPS 仍由系统的 TLS 支持和证书配置决定。

## 后台保存与响应缓存

- 启动、重新读取及确认恢复时，`WindowRead<WorkspaceRead>` 在后台读取工作区和环境设置、整理查询参数并创建保存基线。窗口先显示读取状态，成功后在主线程接收模型并构建目录树。读取期间停用编辑与保存，退出时等待任务结束，丢弃尚未应用的结果。
- 接口、用例、编辑基线、后台保存任务和 HTTP 快照通过 `RequestBody` 共享不可变的 UTF-8 请求正文。编辑时替换当前版本，旧版本在最后一个引用释放时回收。比较时先检查是否共享正文，再按需比较字节。普通接口保留上次成功发送的请求供另存为用例时核对，已有用例在请求完成后释放发送快照。
- 请求和用例共用一个正文编辑器。首次显示文本正文时才转换为 UTF-16 并载入，成功后由 `gBodyOwner` 记录所属标签。切换请求或导入覆盖时解除绑定，尚未绑定时保存、发送和复制直接使用模型里的正文。同一标签内切换 Params、Headers 和 Body 会复用已有编辑器。
- SQLite 和旧 JSON 共用 `winFiles::BackupRotation`。写入方先取得临时轮换锁，再将备份依次移向首个空位。三份齐全时先暂存最旧一份，等 SQLite 提交成功或 JSON 替换成功后才清理。移动、提交或替换失败时按相反顺序恢复，遇到外部占用或同名文件则保留尚未归位的副本。独立的轮换锁可防止 SQLite 提前释放写锁后其他窗口同时移动备份。
- 普通保存和保存全部先由 `prepareSave` 比较请求字段和响应快照标识，`SaveJob` 复制候选行、目录变更和布局信息。后台通过 `SavePlan::compareResponses` 按需读取旧正文，逐列比较并排除无变化的行，再执行备份和事务。即使没有内容变化，手动保存也在后台核对库版本、目录版本并按需写入布局。关闭、导入和另存用例需要先取得保存结果。
- 从 v3.5.7 起，后台写入尚未结束时，下一笔保存按已提交到队列的快照计算差异。规划时只读取前序任务的请求、候选用例和目录快照，避免与后台正在写入的 `delta.cases` 并发访问。相邻且范围相同的排队任务可以合并，涉及目录结构的任务保留原快照，以免带入后续的父接口或用例修改。写入串行执行，失败时清空后续任务，保留编辑器草稿。关闭窗口前等待队列完成。
- 冲突导出时，当前和备用视图中与用例共享同一快照的响应可以直接提供原文和格式化正文。导出结束后恢复按需读取器。完整副本要求所有原响应都能取得。经用户确认后，允许另行导出带有缺失标记的草稿文件。两个模式都使用临时文件，写入失败时不发布副本。SQLite 表结构保持不变。
- 主线程只在提交成功后更新基线。若新旧响应正文相同，即使耗时或响应头有变化，也复用原有的按需读取器。只将仍指向提交快照的标签绑定到已保存的响应，保存期间继续输入的内容和新到达的响应仍是草稿。
- SQLite 启动时检查响应列类型。首次迁移会完整读取响应并与旧工作区比对。恢复备份时逐行检查用例字段、响应原文和格式化正文，直接使用 SQLite 当前行的 BLOB，避免同时保留所有用例的响应。
- 打开用例正文页时，后台任务在独立的 `ResponseBody` 副本上按用例 ID 和版本读取原文与格式化正文。每个窗口同时只读取一份需显示的响应。任务完成后复核当前标签和正文版本，快速切换期间只补读最终需要的正文。响应头页无需发起读取。
- 同一 SQLite 会话的读取器共用一把锁，保证事务提交和版本更新对读取器一起生效。查询和大正文复制在锁外完成。若旧版本查询未命中，读取器仅跟进本地元数据更新或使用为副本保留的原文。外部改写或本地替换后的新响应不会冒充旧版本。
- 复制接口时，接口和用例都获得新 ID，用例响应共享不可变快照。保存副本时，SQLite 在更新或删除原行前用 `INSERT … SELECT` 按源 ID 和版本复制正文。分开保存时，若原行即将消失或被覆盖，事务会为未提交的副本保留一份旧正文，提交成功后才交给旧版本的读取器。最后一个引用释放时回收这份正文。
- HTTP 工作线程直接保留有效的 UTF-8 字节。对不超过 2 MiB 的 JSON 响应，校验时估算缩进、标点和换行所需空间，格式化时直接写出 CRLF。展开上限仍按 LF 计算为 8 MiB。原文、重复键和数字写法保持不变。
- Rich Edit 从头显示超过 256 K 个 UTF-16 码元的正文时，先写入约 128 K 个码元。消息队列空闲时用独立的 TOM 文本范围分批追加，避开 CRLF 与代理对的中间位置。已有查找词或需要恢复选区、滚动位置时一次载入全文。自动查找等待分批载入完成，显式导航和全选会补齐剩余内容，切换到其他正文时丢弃未完成的批次。
- 除当前视图外，最多保留一个已完成渲染的备用响应编辑器。跨标签缓存要求显示内容超过 32 KiB 且不超过 2 MiB，原文和独立格式化正文合计不超过 4 MiB。同一标签切换原始与格式化模式时，两者共享正文，备用视图可显示最多 4 MiB。重复请求仅与已加载的正文比较，内容相同时复用控件并更新响应元数据。
- 大响应减少语法着色。显示内容达到 256 KiB 时，查找输入暂停 120 ms 后执行，回车可立即查找。小型多行 JSON 请求体在单行修改前后均有效时支持局部着色。

## 编辑与搜索（v3.3.0）

- `ui/sidebar_tree.cpp` 按先序遍历排列节点，每个分支占用连续的索引范围。增删目录、接口或用例时同步调整父节点索引和搜索缓存，保留其他节点的地址和 Win32 树项句柄。删除分支时，节点对象保留到树控件处理完删除通知。恢复绘制后，用原来首个仍存在的可见节点校准滚动位置。
- 未筛选时，重命名直接更新选中树项的文本。普通保存、改名、修改地址和切换搜索词均保留仍显示的树项句柄。刷新时只移除不再显示的分支，按原顺序补入新增的行，并更新同名接口的路径提示。只有加载工作区或节点索引缺失父级时才重建整棵树。
- 新查询在输入暂停 45 ms 后处理，清空、方向键和回车可提前刷新。搜索期间缓存宽字符名称、URL 和各项自身是否命中。先向子节点传递目录或请求的命中状态，再向上补齐祖先，避免仅一个用例匹配时显示其他用例。搜索缓存也标记搜索前的首行和选中项，清空搜索时按原展开状态恢复视图并释放缓存。
- Rich Edit 的正文修改先标记当前标签，暂停输入 120 ms 后合并读取，输入法组词期间推迟。保存、发送、切换、复制和关闭等操作使用草稿前同步正文。JSON 校验复用解析器的标量规则，以栈记录待闭合的括号，格式化直接使用校验结果。请求格式化输出和压缩输入最多 8 MiB，发送和格式化输入仍限 2 MiB。
- 响应查找保留非重叠匹配规则。少量命中用 32 位偏移量，密集命中按 512 个字符分块，用位图和块前累计数量定位。相邻同色高亮合并为一个 Rich Edit 范围，当前命中保持独立。
- SQLite 沿用版本 1 的表结构。用例分别比较字段 JSON、响应原文和格式化响应，按变化列生成 UPDATE，整行共用一个版本号。大响应字段借用不可变数据，语句完成时立即解除绑定。待写用例的响应尚未加载或已加载正文合计达到 1 MiB 时，单次写入连接的页缓存目标为 8 MiB，仅固定磁盘尝试映射数据库前 64 MiB 用于读取。连接关闭后释放，日志与同步策略不变。映射读取的磁盘 I/O 错误可能导致进程退出，具体限制见 [SQLite 内存映射说明](https://www.sqlite.org/mmap.html)。

## 工作区保存与响应刷新（v3.2.0）

- 当前构建将 [SQLite 源码](../third_party/sqlite/README.md) 静态链接到程序与数据库测试中。主库为 `data.db`，以 `PRAGMA user_version` 标记格式。遇到不支持的格式或读取错误时停用编辑和保存。
- 首次迁移沿用 `WorkspaceStore` 的 JSON 读取、损坏保护和环境迁移逻辑。先在同目录临时库写入并重读、比对内容，再持旧工作区锁复核原文件版本，发布时禁止替换已存在的主库。已有数据库的后续启动不会读取旧 JSON。检测到孤立备份或事务日志时阻止自动建库。
- `catalog` 记录节点类型、ID、父节点和显示顺序。每个请求、用例的字段分别保存在 `requests` 和 `cases` 的单条 JSON 记录中，大响应使用独立 BLOB 列。启动时读取所有记录的元数据。编辑后由 `prepareSave` 按目标 ID 计算差异，跳过其他草稿。只有结构发生变化时才生成目录变更。提交后 `acceptSave` 更新相应基线，失败时恢复暂存的用例并保留编辑器草稿。
- 每次写入使用 `BEGIN IMMEDIATE`、目录版本和逐条记录版本校验。不同窗口修改不同记录可独立提交，同一记录冲突时整笔回滚。目录结构被其他窗口改动时需要重开。无修改保存只检查库版本和目录版本。每次打开工作区后首次写入前制作快照，在事务内写入并核对记录后暂存备份轮换，只有 `COMMIT` 成功才标记本次会话已备份。失败后重试会重新取得最新快照。默认 DELETE 日志模式在持有写入保留锁、尚未改页时复制主文件，其他日志模式使用 SQLite 在线备份 API。
- `data.json.layout.json` 单独记录侧栏宽度、请求面板高度和目录展开状态。加载时按目录 ID 应用展开状态。无待保存内容时退出只检查布局变化，不重写工作区。环境配置仍独立写入 `environments.json`。
- 请求开始、取消或网络失败时，界面只更新请求状态和相关控件，避免重复写入和着色上次响应正文。收到新响应后再刷新当前视图和查找结果。

备份顺序、恢复条件与文件位置见[工作区备份与恢复](interaction.md#工作区备份与恢复)。

## 数据流与性能（v3.1.0）

- `application/url_query.cpp` 处理 URL 草稿、查询项解析和元数据合并。单值修改原地更新。批量修改先按解码后的参数名和值匹配，再按同名参数的剩余顺序分配类型和说明。相同键值对按原顺序逐个使用，停用行不参与。
- `application/request_operations.cpp` 的 `sameRequestForResponse` 用于另存用例时核对发送快照。比较时保留有效参数顺序，忽略说明和普通类型标签，Multipart 仍区分文件与文本。编辑状态和保存差异继续用 `sameEntries` 比较完整字段。
- Rich Edit 的正文读取、纯文本载入、着色和选词集中在 `ui/editor/code_editor.cpp`。请求正文通过 `EM_SETTEXTEX` 一次写入 UTF-16 文本，避免长段落分批载入时反复排版。遇到 RTF 文件头或写入失败时，用 `EM_STREAMIN` 显式按纯文本载入。
- `WorkspaceContent` 在加载或保存成功时记录基线。编辑检查按引用比较，发现首处差异即可返回。目录顺序、嵌套关系和未打开的请求仍参与比较。读取旧工作区时，同类对象的重复 ID 保留第一次出现的值，后续对象分配新 ID，防止放弃修改时还原到另一条记录。
- 保存时只读取目录节点的展开状态。OpenAPI 导入按目录合并新增节点，覆盖已有接口时复用原节点。搜索产生的临时展开状态不写入布局。
- `ResponseBody` 在用例、标签和保存基线间共享不可变正文。原文与格式化文本相同时只保留一份。普通请求使用 `ResponseMode::Compact`，导入使用 `RawOnly`。查找时从 Rich Edit 读取实际字符位置，避免 CRLF 导致偏移，关闭查找后释放全文索引。可见区域高亮在 `ui/response/response_search.cpp` 中处理。
- `ui/openapi_download.cpp` 在下载线程校验 HTTP 结果并调用 `prepareOpenApiImport`。JSON 对象保留字段顺序和同名键后值覆盖规则。解析内部 `$ref` 时，`ImportSource` 只为查到的、含至少 64 个键的对象建立索引，同一文档内重复引用可复用索引。导入计划不引用活动工作区。UI 收到完成消息后根据 ID 重新查找目录，预览和应用各自对当前目录建立索引，避免复制整个子树或二次解析。文档内按目录、方法和 URL 忽略大小写去重，已有请求的 URL 保持区分大小写。
- Multipart 发送前打开并测量文件，按 64 KiB 分块读取并用 `WinHttpWriteData` 写出。请求体与请求头使用同一边界。只有 WinHTTP 明确要求重发时才回到文件开头，最多重发 10 次。普通传输错误不会自动重发。每次请求使用独立会话，避免自动 Cookie 跨标签复用。

## 开发命令

构建需要 Visual Studio C/C++ x64 工具、Windows SDK、CMake 3.20+ 和 Ninja。仓库包含 SQLite 源码，构建时无需联网下载。推荐安装 Visual Studio 的 C++ CMake 工具组件。脚本通过 `vswhere` 发现安装位置。

在项目根目录运行：

```powershell
# 默认 Release 构建；产物位于 build/release
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1

# Debug 构建并运行所有回归
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Action Test -Configuration Debug

# Release 构建并运行所有回归
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Action Test

# 只构建主程序
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Target FeatherApi

# 重新编译；Clean 操作只清理当前配置的构建产物
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Rebuild

# 打包至 dist/FeatherApi.exe，也可传入其他 EXE 文件名
.\package-exe.cmd
.\package-exe.cmd FeatherApi-custom.exe
```

打包会覆盖 `dist` 下的同名 EXE，保留构建缓存，便于重复打包。Debug 和 Release 都使用静态 MSVC 运行库；Release 开启链接时优化和函数级链接。

已经初始化 x64 开发环境时，也可直接使用预设：

```powershell
cmake --preset release
cmake --build --preset release
ctest --preset release
```

已有三个 `.vcxproj` 保留为 Visual Studio Makefile 兼容入口，转发到同一构建脚本，不再重复列出编译源文件。推荐在 Visual Studio 中直接打开项目文件夹，使用 CMake。各兼容入口共享同配置的构建目录，应依次构建；Clean 会清理该配置的全部目标。

常规 CMake 配置仍受支持，例如 `cmake -S . -B build/custom -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF` 可只生成产品目标；此时使用 `cmake --build build/custom --target FeatherApi`。自定义 Ninja 构建需先初始化工具链。

## 测试与开发规则

- `FeatherArchitecture`：模块依赖边界。
- `FeatherApiSelfTests` 覆盖数据往返、旧格式兼容、并发保存、备份轮转与恢复、布局独立保存、JSON、OpenAPI、请求复制、编辑状态、本地 HTTP、响应大小限制与取消。
- `FeatherSaveDeltaTests` 验证草稿隔离与增量基线。`FeatherSqliteTests` 使用与主程序相同的静态 SQLite 检查旧工作区迁移、事务回滚、锁冲突、备份恢复、WAL 数据库与快照完整性及版本保护。
- `FeatherApiHttpStreamTests` 使用回环服务检查 Multipart 的实际字节、大小限制、重定向、取消、超时、Cookie 隔离和响应格式。
- `FeatherApiUiTests --test` 验证真实 Win32 控制器的保存失败、关闭确认、标签页、键盘导航、布局及响应正文刷新次数。测试使用 EXE 旁的独立 `ui-sandbox` 目录。
- CTest 的 `Workspace_locked`、`Workspace_retry`、`Workspace_recover`、`Workspace_loading` 分别验证读取受阻后安全退出、解除占用后重试、确认恢复后遇到外部修改时保留草稿、启动读取期间退出。
- 在 Windows 交互式桌面上运行 `python -B scripts/local_e2e.py` 可用本机 HTTP 服务驱动 Release 程序，验证真实读写、请求、查找、双实例、损坏保护及 5000 个接口的导入。可传 `--exe` 指定已打包的程序。

新增源文件只需加入对应 CMake 目标；修改界面行为时更新控制器回归，修改导入、存储或请求行为时更新功能回归。避免把业务规则重新放进窗口消息分发或存储代码。各头文件自行包含所需依赖。

自动测试不能代替真实显示器上的视觉、鼠标和输入法检查。
