# MiniSys v1 架构文档

> 基线:仓库 efd9e63(2026-09)· 全量代码审阅:16 个 .cpp / 19 个 .h,约 3,000 行
> v2 演进方案见 [DESIGN-v2.md](DESIGN-v2.md);本文只描述**已实现**的 v1 架构。
>
> **更新(2026-09-29)**:DESIGN-v2 的 M0–M4 已按路线图实施完毕(SessionService/Presenter、GuardRails+QuarantineOp+PlanBuilder、VolumeIndex USN 索引与增量、DelegateOp、崩溃 minidump),现状架构见 [DESIGN-v2-实施报告.md](DESIGN-v2-实施报告.md)。本文保留为 v1 基线的评审依据;第 13 节风险表在 v2 中的处置:R-001/R-002/R-004/R-006/R-008 已修复,R-003/R-005/R-007/R-011 部分缓解,R-009/R-010 维持。

## 1. Overview

MiniSys 是面向 Windows 的单进程 Win32 桌面工具("C 盘瘦身助手"),提供 5 个功能页:垃圾清理、大文件/去重、应用迁移(复制到目标盘 + 原位 Junction)、文件夹分析、操作历史。C++17 / x64,零第三方依赖,以管理员身份运行。

## 2. Architecture Context

```mermaid
flowchart LR
    User(["用户"])
    MiniSys["MiniSys.exe<br/>单进程 · requireAdministrator"]
    NTFS["本地卷 (NTFS 等)"]
    Reg["注册表 Uninstall 键<br/>(HKLM×2 + HKCU)"]
    Shell["Shell API<br/>回收站 · 文件夹选择 · SHFileOperation"]
    RM["Restart Manager"]
    AppData["%LOCALAPPDATA%\MiniSys<br/>日志 · 操作历史"]

    User -->|"确认弹窗 · 参数与勾选"| MiniSys
    MiniSys -->|"枚举 · 复制 · 删除 · Junction"| NTFS
    MiniSys -->|"读已安装应用"| Reg
    MiniSys -->|"查询/清空回收站 · 目录复制删除"| Shell
    MiniSys -->|"文件占用检查"| RM
    MiniSys -->|"追加 / 全量重写"| AppData
```

纯本地工具,无网络与第三方服务交互。所有破坏性操作(删除/迁移/清空回收站)均经用户弹窗确认后执行。

## 3. Logical Architecture

```mermaid
flowchart TB
    subgraph ui ["src/ — 入口与 UI"]
        MainWindow["MainWindow<br/>(5 Tab · Win32 原生控件 · 915 行)"]
    end
    subgraph core ["src/core/ — 扫描与操作业务"]
        JunkScanner
        LargeFileScanner
        AppScanner
        FolderTreeScanner
        MoveJunctionOp
        DeleteOps["DeleteOp · EmptyRecycleOp"]
        OperationLog
    end
    subgraph platform ["src/platform/ — Windows 机制封装"]
        Junction["Junction<br/>(reparse point)"]
        Hash["Hash<br/>(SHA-256)"]
        Privilege
    end
    subgraph util ["src/util/ — 基础设施"]
        FastWalk["FastWalk<br/>(多线程遍历)"]
        PathUtils
        Logger
        StringUtils
    end

    MainWindow --> JunkScanner
    MainWindow --> LargeFileScanner
    MainWindow --> AppScanner
    MainWindow --> FolderTreeScanner
    MainWindow --> MoveJunctionOp
    MainWindow --> DeleteOps
    MainWindow --> OperationLog

    LargeFileScanner --> FastWalk
    LargeFileScanner --> Hash
    JunkScanner --> PathUtils
    AppScanner --> PathUtils
    FolderTreeScanner --> PathUtils
    MoveJunctionOp --> PathUtils
    MoveJunctionOp --> Junction
    MoveJunctionOp --> OperationLog
    DeleteOps --> PathUtils
    DeleteOps --> OperationLog
```

`Scanner` / `Operation` 是两个纯虚接口,分别由 4 个扫描器与 3 个操作实现,契约见第 8 节。图中省略次要依赖:platform/util 层内部互调(均向下依赖 PathUtils / StringUtils),以及全模块对 Logger 的写日志依赖。

## 4. Component Responsibilities

| Component | 负责 | 不负责 |
|---|---|---|
| `MainWindow` | Tab/控件布局与显隐、扫描配置读取、扫描线程派发与结果收集、勾选确认、按 Tab 构造 Operation 执行、历史渲染与撤销入口 | 扫描算法、文件操作细节、历史持久化格式 |
| `JunkScanner` | 12 条静态规则(用户/系统 Temp、WU 下载缓存、CBS/DISM 日志、Minidump、Edge/Chrome 各 3 项)+ Firefox 多 Profile 动态发现 + 回收站 + 3 个 info-only 系统文件,并行尺寸计算 | 删除执行、规则外垃圾发现 |
| `LargeFileScanner` | 阈值/扩展名/磁盘过滤、top-N(partial_sort,默认 200)、三级去重 | 目录树分析、规则类垃圾 |
| `AppScanner` | 3 个 Uninstall hive 枚举、按 InstallLocation 去重、仅保留“扫描盘”(v2.25 可选,默认系统盘)上 ≥50MB 的应用 | 迁移执行、UWP/Store 应用(isUWP 字段从未赋值) |
| `FolderTreeScanner` | 固定盘顶层目录枚举与递归尺寸(串行) | 结果展示(TreeView 属 MainWindow)、删除 |
| `DeleteOp` | 回收站删除(SHFileOperationW + FOF_ALLOWUNDO)、写历史 | 自动恢复(v1 未实现,提示手动) |
| `EmptyRecycleOp` | 清空全系统回收站(不可逆)、写历史 | — |
| `MoveJunctionOp` | 四步预检、复制 + 永久删源 + 建 reparse、失败回滚、撤销 | 目标盘选择(UI 层)、"应用可安全迁移"的语义判断 |
| `OperationLog` | history.tsv 追加/全量重写/加载、ID 生成、枚举序列化(单例) | 撤销逻辑本身 |
| `FastWalk` | 2–8 线程目录遍历、reparse 剪枝、前缀排除、取消传播 | 结果聚合与过滤(onFile 由调用方处理) |
| `PathUtils` | 磁盘空间/驱动器枚举/系统盘判断、回收站查询清空、DirectorySize、长路径前缀 | 遍历调度与并发(FastWalk 的职责) |
| `Junction` | reparse point 创建/删除/读取(手写 REPARSE_DATA_BUFFER) | 目录数据的复制/删除 |
| `Hash` | BCrypt 流式 SHA-256(全量/头部) | 去重分组策略 |
| `Privilege` | 提权判断、令牌权限启用 | UAC 声明(app.manifest) |
| `Logger` | 文件 + OutputDebugString 双写、逐条 flush、线程安全 | 日志轮转 |

## 5. Dependency Architecture

```mermaid
flowchart TB
    subgraph app ["应用代码(零第三方库)"]
        s1["src/ (main.cpp · MainWindow)"]
        s2["src/core/"]
        s3["src/platform/"]
        s4["src/util/"]
    end
    subgraph os ["Windows 系统库(vcxproj 链接)"]
        Kernel["kernel32<br/>FindFirstFileExW · CreateFileW · DeviceIoControl"]
        ShellLib["shell32 / shlobj / shlwapi<br/>SHFileOperationW · 回收站 · 目录选择"]
        Advapi["advapi32<br/>注册表 · 令牌权限"]
        Rstrtmgr["rstrtmgr<br/>RmGetList"]
        BcryptLib["bcrypt<br/>SHA-256"]
        Gui["user32 · gdi32 · comctl32<br/>窗口 · ListView · TreeView"]
    end

    s1 --> s2
    s2 --> s3
    s2 --> s4
    s3 --> s4
    s1 --> Gui
    s1 --> ShellLib
    s2 --> ShellLib
    s2 --> Rstrtmgr
    s2 --> Advapi
    s3 --> Kernel
    s3 --> Advapi
    s3 --> BcryptLib
    s4 --> Kernel
    s4 --> ShellLib
```

依赖方向严格向下(ui → core → platform/util,platform → util),无环。链接库清单(MiniSys.vcxproj):comctl32, shell32, shlwapi, advapi32, ole32, uuid, bcrypt, rstrtmgr, user32, gdi32。

## 6. Runtime / Deployment Architecture

```mermaid
flowchart TB
    subgraph proc ["MiniSys.exe — 单进程(Win32 STA · 管理员)"]
        UIThread["UI 线程<br/>消息泵 · OnExecute/OnUndo/右键删除同步执行"]
        ScanThread["scanThread_ · 每次扫描 1 条"]
        subgraph pool ["FastWalk 线程池(2–8)"]
            Workers["Worker"]
        end
        TempPool["JunkScanner 尺寸池 / ParallelHash 池<br/>(2–8,短生命周期)"]
    end
    NTFS["NTFS 卷"]

    UIThread -->|"StartScannerAsync"| ScanThread
    ScanThread -->|"FastWalk"| pool
    ScanThread -->|"DirectorySize / Hash 并行"| TempPool
    ScanThread -.->|"PostMessage<br/>WM_APP_SCAN_PROGRESS / WM_APP_SCAN_DONE"| UIThread
    Workers -->|"并发枚举"| NTFS
```

扫描线程不触碰任何控件,只 PostMessage;结果经 `scanBuffer_` 缓冲,`WM_APP_SCAN_DONE` 处理器 join 线程后搬入 `tabResults_`。执行(复制/删除/建 Junction)全部发生在 UI 线程,期间界面无响应(R-001)。

## 7. Key Sequences

### 7.1 扫描链路(以 LargeFileScanner 为例)

```mermaid
sequenceDiagram
    participant UI as MainWindow (UI 线程)
    participant T as scanThread_
    participant S as Scanner 实现
    participant F as FastWalk 线程池

    UI->>T: StartScannerAsync(scanner)
    Note over UI: 禁用扫描按钮 · Marquee 进度条
    T->>S: Scan(scanBuffer_, progress, cancelScan_)
    S->>F: FastWalk(roots, excludesLower, onFile, cancel)
    F-->>S: onFile(FastFileInfo) 并发回调
    Note over S: onFile 持 entriesMu 写入结果集
    S-->>T: progress(cur, total, msg)
    T-->>UI: PostMessage WM_APP_SCAN_PROGRESS
    UI->>UI: UpdateStatusBar()
    T-->>UI: PostMessage WM_APP_SCAN_DONE
    UI->>T: join
    UI->>UI: tabResults_[tab] = scanBuffer_ · RefreshListView()
```

JunkScanner 不走 FastWalk,直接并行调用 `DirectorySize`;AppScanner 只读注册表。取消仅由程序退出触发,UI 无取消按钮(R-003)。

### 7.2 应用迁移执行(MoveJunctionOp::Execute)

```mermaid
sequenceDiagram
    participant UI as MainWindow (UI 线程)
    participant M as MoveJunctionOp
    participant RM as Restart Manager
    participant SH as SHFileOperationW
    participant J as Junction
    participant L as OperationLog

    UI->>M: Execute(errOut) — 每个勾选项同步执行
    M->>M: PreflightCheck()
    Note over M,RM: 保护路径 · 目标不存在 · 目标盘空闲 ≥ 源×1.1<br/>源非 reparse · 无进程占用
    M->>RM: RmGetList(source)
    RM-->>M: 占用进程列表(空 = 通过)
    M->>SH: FO_COPY source → target
    M->>SH: FO_DELETE source(永久)
    M->>J: CreateDirectoryJunction(source, target)
    alt reparse 创建失败
        M->>SH: 回滚 — FO_COPY target → source · FO_DELETE target
    end
    M->>L: Append(rec) — Success / Failed / Interrupted
    M-->>UI: bool + errOut
```

撤销链路(History 页):`Undo` 反向执行 — 删 Junction → 拷回 → 删 target → `UpdateStatus(Reverted)`;仅 `MoveAndJunction` 类型可自动撤销。

## 8. Interface / Contract

| Interface | 定义位置 | 语义 | 关键约定 | Sync/Async |
|---|---|---|---|---|
| `Scanner::Scan(out, progress, cancel)` | core/Scanner.h | UI → 扫描器 | 同步填充 out;progress 可为空;cancel 在目录边界生效 | 调用方提供工作线程 |
| `FastWalk(roots, excludesLower, onFile, cancel, numThreads, onProgress)` | util/FastWalk.h | Scanner → 遍历层 | onFile 并发回调,调用方自行加锁;numThreads ≤ 0 自动(2–8);永不穿越 reparse;排除为小写前缀匹配 | 阻塞至完成 |
| `Operation::Execute / Undo(errOut)` | core/Operation.h | UI → 操作 | bool + 错误文本;实例自持 OpRecord 并写日志 | 同步 |
| `MoveJunctionOp::PreflightCheck()` | core/MoveJunctionOp.h | 执行前 | 无副作用;返回空串 = 通过,否则为拒绝原因 | 同步 |
| `OperationLog::Append / UpdateStatus / LoadAll` | core/OperationLog.h | 全模块 → 持久化 | 单例 + mutex;UpdateStatus 全文件重写 | 同步 |
| `CreateDirectoryJunction / CreateDirectorySymlink / RemoveDirectoryReparsePoint / ReadReparseTarget` | platform/Junction.h | 操作层 → NTFS | linkPath 不得已存在;错误文本含 Win32 错误号 | 同步 |
| `Sha256OfFile / Sha256OfFileHead` | platform/Hash.h | Scanner → 哈希 | BCrypt 流式;失败返回空串 | 同步 |
| `WM_APP_SCAN_PROGRESS / WM_APP_SCAN_DONE` | res/resource.h | 扫描线程 → UI 线程 | 消息不带参数,进度文本经 `progressMu_` 保护的成员传递;DONE 处理器负责 join | 异步 PostMessage |

## 9. State / Lifecycle(OpRecord 状态机)

```mermaid
stateDiagram-v2
    [*] --> Pending: 构造 · NewId
    Pending --> Success: 预检通过 · 复制/删除/Junction 全部成功
    Pending --> Failed: 预检拒绝 · 复制失败 · 或回滚成功
    Pending --> Interrupted: 源删除失败或回滚失败 · 需人工恢复
    Success --> Reverted: Undo · 仅 MoveAndJunction
    Failed --> [*]
    Interrupted --> [*]
    Reverted --> [*]
```

`Pending` 只存在于内存,落盘记录均为终态。`EmptyRecycleOp` 恒 `isReversible=false`;`DeleteOp` 成功后 Undo 在 v1 返回"请手动从回收站恢复"(R-002),实际能到达 `Reverted` 的只有 `MoveAndJunction`。

## 10. Data Model

### ScanItem(扫描结果统一载体,core/Scanner.h)

| 字段 | 语义 |
|---|---|
| `category` / `title` / `path` | 分组类别(如 "Browser Cache"、盘符)/ 显示名 / 主路径 |
| `sizeBytes` / `createTime` | 字节数 / FILETIME(100ns,1601 纪元) |
| `detail` | 附加信息(路径、SHA-256 前缀、项数) |
| `recommended` / `dangerous` | UI 预勾选 / 额外危险确认 |
| `groupKey` | 去重分组键(`DUP-<hash前12>`) |
| `hints` | 参考标签(v2.30;各标签以 ` · ` 连接,目前只有软件清单的行有值,可作筛选词) |

### OpRecord(操作记录,core/Operation.h)

| 字段 | 语义 |
|---|---|
| `type` | DELETE / EMPTY_RECYCLE / MOVE_JUNCTION / MOVE_FILE(MOVE_FILE 无实现) |
| `status` | PENDING / SUCCESS / FAILED / REVERTED / INTERRUPTED |
| `id` / `timestamp` | `yyyymmdd-hhmmss-计数器` / 本地时间串 |
| `source` / `target` | 主路径 / 迁移目标(删除类为空) |
| `sizeBytes` / `note` | 大小 / 错误与上下文 |
| `isReversible` | EmptyRecycle=false,其余 true |

### 持久化(%LOCALAPPDATA%\MiniSys\)

```
MiniSys\
├─ logs\minisys.log        # 追加写 · 逐条 flush · 无轮转
└─ history\history.tsv     # 9 列 · tab 分隔 · %XX 转义(%→%25, tab→%09, CR→%0D, LF→%0A)
```

history.tsv 列序:id, timestamp, type, status, sizeBytes, isReversible(0/1), source, target, note。加载时按行序反转为最新在前。

## 11. Non-Functional Requirements

| Category | Requirement / 现状 |
|---|---|
| 遍历性能 | FastWalk 2–8 线程,FindFirstFileExW(FindExInfoBasic + FIND_FIRST_EX_LARGE_FETCH);JunkScanner 规则级并行 DirectorySize;LargeFileScanner partial_sort 取 topN |
| 去重 IO | 三级过滤:同 size → 头 64KB SHA-256 → 全量 SHA-256(2–8 线程并行) |
| 可靠性 | 删除默认入回收站(FOF_ALLOWUNDO);迁移失败自动回滚;Interrupted 记录人工恢复指引 |
| 安全 | 保护路径黑名单(Windows、WindowsApps、ProgramData\Microsoft、$Recycle.Bin、SVI);遍历永不穿越 reparse;迁移目标必须与应用所在盘不同(MoveJunctionOp 预检拦截同盘);dangerous 项二次确认;RmGetList 占用预检 |
| 权限 | requireAdministrator;启动启用 SE_BACKUP / SE_RESTORE / SE_CREATE_SYMBOLIC_LINK(失败不阻断) |
| 兼容性 | Windows 10/11 x64(manifest supportedOS);C++17(/stdcpp17 · ConformanceMode);长路径(longPathAware + `\\?\` 前缀);PerMonitorV2 DPI |
| 资源 | 历史文件全量重写;日志无轮转;单 exe、无运行时依赖 |
| 界面自检 | `MiniSys.exe -selftest`(`tools/smoke.ps1`):逐页、默认与最小窗口各走一遍,`ui/UiAudit` 检查出界/重叠/被遮挡/文字截断(含最坏情况文案)/标签底色,报告写 `%TEMP%\minisys-selftest.txt`,退出码 0 或 5。不碰 settings.json、不建索引、不受单实例限制。**只证明没坏,不判断好不好看** |
| 版本库保护 | 大文件页:`.git/.hg/.svn` 内部文件不进重复组、标 dangerous、风险列显示“仓库数据”(`LargeFileScanner::Classify`);执行时 `PlanBuilder::IsGuarded` 命中的行需要**第二次**专门确认(默认取消)。注意:v2.25 及之前 `ScanItem::dangerous` 只写不读,并无二次确认 |
| 多盘保护 | `$Recycle.Bin`、`System Volume Information`、`pagefile/swapfile/hiberfil`、`Config.Msi`、`Recovery` 对**每个固定盘**生效;次级 Windows(存在 `\Windows\System32`)同样保护。其它盘的 `Program Files` 等**刻意不保护**(游戏库等由用户自行清理),见 `MultiDriveTests` |

## 12. Key Decisions(ADR)

| ID | Decision | Status | Alternatives | Reason | Impact |
|---|---|---|---|---|---|
| ADR-001 | 应用迁移 = 复制 + 永久删源 + 原位 Junction | Accepted | 跨卷原子 Move | NTFS 跨卷无原子 move;Junction 对应用透明 | 目标盘需 ≥ 源×1.1 空间;存在中间态(靠回滚 + Interrupted 兜底) |
| ADR-002 | 默认 Junction,高级模式可选 Symlink | Accepted | 仅 Symlink | Junction 无需特权;Symlink 需管理员/开发者模式 | UI 增加高级复选框 |
| ADR-003 | 删除默认走回收站(SHFileOperationW + FOF_ALLOWUNDO);清空回收站为唯一不可逆操作 | Accepted | 永久删除 | 需求要求可恢复 | 自动撤销 v1 未实现(R-002) |
| ADR-004 | 扫描独立线程 + PostMessage 回 UI | Accepted | UI 线程直接扫 | 避免冻结界面 | DONE 消息处理器需处理 join 时序 |
| ADR-005 | 遍历(FastWalk / DirectorySize)永不穿越 reparse point | Accepted | 跟随链接 | 防环、防跨卷、防重复计数 | 迁移后的目录不会被二次计数 |
| ADR-006 | 零第三方依赖,纯 Win32 + C++17 STL | Accepted | Qt / WinUI 等 | 单 exe、构建链极简(build.bat + MSBuild) | UI 全手写(915 行);持久化自研 TSV |
| ADR-007 | 操作历史 TSV + %XX 转义,单例 OperationLog | Accepted | SQLite / JSON | 轻量、可 diff、无解析依赖 | UpdateStatus 全文件重写且非原子(R-004) |
| ADR-008 | Junction 经 DeviceIoControl 手写 REPARSE_DATA_BUFFER | Accepted | mklink 子进程 | ntifs.h 属 WDK;子进程不可控 | 需自处理 `\??\` 前缀与字节布局 |
| ADR-009 | 去重三级过滤 size → head 64KB → 全量 SHA-256 | Accepted | 直接全量哈希 | 大幅减少 IO | 无误报(全量哈希兜底) |
| ADR-010 | requireAdministrator 清单 | Accepted | asInvoker + 按需提权 | 简化权限模型(始终 elevated) | 每次启动 UAC;不符最小权限原则 |

## 13. Risks / Open Issues

| ID | Issue / Risk | Impact | Status |
|---|---|---|---|
| R-001 | OnExecute / OnUndo / 右键删除在 UI 线程同步执行,批量迁移大应用期间界面无响应 | High | Open |
| R-002 | 删除类自动撤销未实现(v1 代码注释明示),依赖用户手动开回收站恢复 | Medium | Open |
| R-003 | 扫描无取消入口:cancelScan_ 仅在程序退出时置位 | Medium | Open |
| R-004 | OperationLog::UpdateStatus 全文件重写、非原子(无 temp+rename),崩溃可损坏历史 | Medium | Open |
| R-005 | MoveJunctionOp 中断态(Interrupted)后无恢复 UI,仅 note 文本提示人工处置 | High | Open |
| R-006 | 默认扫描根重复:DefaultRoots = {%UserProfile%, C:\} 且 Users 不在排除表 → 用户目录下每个大文件被枚举两次,top-N 出现重复行;去重阶段把同一文件判为"重复对",[DELETE] 行实际指向唯一副本 | High | Open |
| R-007 | LargeFileScanner::onFile 持全局 entriesMu,遍历并行度受限 | Medium | Open |
| R-008 | build.bat 第 9 行 `if "%PLATFORM%"=""` 缺 `=`,cmd 语法错误导致脚本直接中止(实测复现)——脚本当前完全无法完成构建 | Medium | Open |
| R-009 | 死代码/预留:WM_APP_OP_DONE、IDC_BTN_REFRESH、IDC_BTN_DEDUP、IDI_APPICON、OpType::MoveFilePath、AppInfo::isUWP | Low | Open |
| R-010 | 日志无轮转,长期追加增长 | Low | Open |
| R-011 | main.cpp SetProcessDPIAware 与 manifest PerMonitorV2 声明冗余 | Low | Open |

## 14. 待确认项

- [ ] R-006 根重复问题的实际表现(代码逻辑推演,未实际运行验证;用户在磁盘过滤框输入 C;D 后不会触发)
- [ ] AppScanner 是否会列出 Store/UWP 应用(枚举源仅传统 Uninstall 键,推测不会,未实测)
- [ ] 需求 3"按不同的操作类型分别批量执行"是否即"按 Tab 分别批量执行"(推断,无需求映射文档)
- [ ] 支持的最低 Windows 版本未实测(manifest 声明 Win10+)

## 15. v2.29 增量:软件清单与迁移核对

设计和取舍见 `docs/DESIGN-v2.29-software-inventory.md`;接口契约见 `docs/AI-INTERFACE.md` §6。本节只记它在本图里的位置。

| 模块 | 负责 | 不负责 |
|---|---|---|
| `SoftwareInventory`(core) | 读 3 个 Uninstall 根 + 当前用户 MSIX 包;身份键 `matchKey`;分类规则与用户覆盖;快照 JSON 读写 | 任何写注册表、删文件的操作 |
| `AppxPackages`(platform) | 唯一使用 C++/WinRT 的编译单元(单独按 C++20 编译) | 其余平台封装 |
| `SoftwareScanner`(core) | 把清单条目转成 `ScanItem`:风险级别 `InfoOnly`、策略 `InfoOnly` | 可执行性(由构造保证:这些行永远不可删) |
| `SoftwareCompare`(core) | 两份快照逐项核对,六种状态;纯函数,无 I/O | 读取、扫描 |
| `ReportHtml`(core) | 内嵌模板(3 个 `.inc` 拼接,绕过 MSVC 单个字符串 16 KB 上限)+ JSON 载荷 → 自包含 HTML | 外部资源、网络 |
| `SoftwarePresenter` / `Dashboard`(ui) | 软件清单页的筛选、排序、归类、看板 | **不继承 `ListTabPresenter`**——`MainWindow` 的勾选 / 执行 / 预览路径对本页全部是空操作 |

三点与上面各节的出入:

- **`TabId` 的数值与标签栏顺序不再是同一个数。** `Software = 6` 排在「应用迁移」之后,靠 `DisplayIndexOf` /
  `TabFromDisplayIndex` 换算;所有 `TabCtrl_*` 用显示序号,所有持久化用 `TabId` 值。
- **`Scanner` 多了第 5 个实现,但 `ListTabPresenter` 没有。** `SoftwarePresenter` 直接继承 `TabPresenter`。
- **持久化多三个文件**:`%LOCALAPPDATA%\MiniSys\software-categories.json`(用户右键「归类为」的覆盖,
  键是 `matchKey`)、结果缓存 `cache\results-6.json`(按 `TabId` 数值命名)、镜像 `ai\results-software.jsonl`
  (只读清单,`delete` 不接受其中的路径)。

## 16. v2.30 增量:软件卸载与参考信息

设计和取舍见 `docs/DESIGN-v2.30-software-uninstall.md`;接口契约见 `docs/AI-INTERFACE.md` §6。本节只记它在本图里的位置。

| 模块 | 负责 | 不负责 |
|---|---|---|
| `SoftwareUninstall`(core) | 解析登记的卸载命令(`ResolveExecutable`);建计划(`BuildPlan` / `MakeTarget`);判定(`Judge`);串行执行(`Run`),Job 对象跟踪卸载程序的进程树 | 删除文件、写注册表;决定该不该卸载(只给建议) |
| `SoftwareSignals`(core) | 进程 / 服务 / 自启与条目的归属(最长的安装目录前缀胜出);已装天数;带时限的应用数据测量;`Finalize` 生成「参考」标签 | 采集本身(platform 层)、任何写操作 |
| `SystemSignals`(platform) | 一次采集:进程(含包系列名与工作集)、服务与驱动、四个 `Run` / `RunOnce` 键 | 归属判断、缓存 |
| `AppxPackages`(platform) | v2.30 多 `RemoveAppxPackage` / `IsAppxPackageInstalled`;进程存续期间保留一个多线程单元 | 其它形式的包管理 |
| `UninstallDialog`(ui) | 确认 / 运行 / 结果三个阶段;默认勾选规则;200 毫秒定时读取 `RunState` | 执行本身(在 `SessionService` 的工作线程上) |
| `SessionService`(core) | 第 8 种任务 `Uninstalling`:同一个工作线程,完成后投递 `WM_APP_UNINSTALL_DONE` | 并发执行(Windows Installer 不允许两个安装同时进行) |

三点与上面各节的出入:

- **「软件清单」页仍然没有删除路径,但有了卸载命令。** `SoftwarePresenter` 不继承 `ListTabPresenter`,
  `delete` 与 `OnExecute` 的拒绝不变;卸载是独立的 `IDC_BTN_SW_UNINSTALL` / `IDM_SW_UNINSTALL`,只启动外部程序。
- **`Plan` 必须由 `MakeTarget` 生成。** 默认构造的 `Plan` 看起来"推荐且可卸载":主窗口曾用它组装目标,
  对话框里 164 项全部勾选(evolve-log Round 8 的 U5)。对话框自己也会按真实机器重建一遍计划。
- **调用过部署接口(C++/WinRT)之后,进程里必须一直有多线程单元。** 每次调用所在的线程
  `uninit_apartment` 会回收进程唯一的多线程单元,留在里面的线程池工作项随后在它自己的线程上
  快速失败,且异常到不了向量化异常处理器;`EnsureApartmentKeeper` 用一个常驻线程保住它(R-206)。

## 17. v2.31 增量:安装日期参考值与运行时包与扩展

设计和取舍见 `docs/DESIGN-v2.31-install-dates-and-components.md`;接口契约见 `docs/AI-INTERFACE.md` §6。本节只记它在本图里的位置。

| 模块 | 负责 | 不负责 |
|---|---|---|
| `SoftwareComponents`(core) | 读运行时安装的包与扩展:VS Code 扩展清单、各 Node 包管理器的全局目录、各 Python 的 site-packages 与 uv 工具、Chrome / Edge 的扩展;解析函数都是纯函数(JSON 进,条目出),`Collect()` 是唯一知道目录位置的函数 | 体积实测、卸载、任何写操作 |
| `SoftwareInventory`(core) | 日期回退链(每项的 `installDateSource`);把组件并入清单并单独计数;并行读各管理器的清单文件 | 各管理器的文件格式(在 `SoftwareComponents` 里) |
| `SoftwareSignals`(core) | `MeasureComponents`:带总时限的体积实测(单项 2 秒、合计 8 秒);Python 包不实测,体积来自 `RECORD` | — |
| `util/Parallel.h`(util) | `ParallelFor(count, work)`:最多 4 个线程的并行循环,取代各模块自己写的线程池 | 取消、优先级 |
| `SoftwareUninstall`(core) | 两种组件卸载方式(npm 包、VS Code 扩展),`npm.cmd` / `code.cmd` 按固定位置和 `PATH` 查找;其余组件给出命令并阻断;组件以目录是否消失为准(`verifyPath`) | 决定该不该卸载 |
| `MainWindow`(ui) | 右键「卸载…」在缓存清单上的续接:`swPendingUninstall_` → `OnScan` → `OnScanDone` → `ContinueUninstallAfterScan` | — |
| `UninstallDialog`(ui) | 进度条:每项一段,正在卸载的一项按时间推进;填表期间不响应勾选变化(`filling`) | 卸载程序的真实进度(它不报告) |

四点与上面各节的出入:

- **清单不再只有注册表和商店应用。** `summary.total` 包含组件,程序数是 `total − components`;
  `totalBytes` 只算程序与商店应用。`compare` 也核对组件。
- **日期是一条回退链。** 登记的 `InstallDate`、应用包的 `InstalledDate` 准确;缺日期时取安装目录的
  创建日与注册表项最后写入的日中较早的一个,带「≈」。所有显示位置(列表、详情、报表、会话缓存)
  都按 `installDateSource` 决定带不带「≈」,没有哪一处自己判断。
- **通知处理器要防"填表"。** 对话框填充几百行时,每一行都会收到 `LVN_ITEMCHANGED`;处理器若在
  其中做全表汇总,复杂度是行数的平方(428 行时 20 秒以上不响应,evolve-log Round 9 的 U17)。
  填表期间置 `filling`,处理器直接返回。
- **报表是脚本,不是文本。** 报表页的渲染逻辑在 `report_*.inc` 里,文本检查看不出死循环;
  `ReportHtmlTests` 把生成的脚本放到 Node 里对着一个最小的 DOM 运行,30 秒超时。
