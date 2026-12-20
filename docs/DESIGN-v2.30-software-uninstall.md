# RFC: v2.30 软件卸载与参考信息

> 类型：rfc ｜ 模式：Mixed ｜ 状态：Accepted ｜ 代码基线：`8475430` ｜ 最后核对：2026-12-20 ｜ 范围：`MiniSys/src`, `skills/` ｜ lang: zh
>
> 实施说明：本文已按 v2.30 build 194（2026-12-20）实现，按最终实现回写。
> 实施中由测试、真机实跑和隐藏桌面探测抓到的缺陷，记在「上线与测试」一节和 `docs/evolve-log.md` Round 8。

## 摘要

v2.29 的「软件清单」只能列表和导出，164 项已安装软件要卸载得去系统设置。
v2.30 给这一页加上卸载：勾选后逐项调用软件自己的卸载程序，再核对它是否真的从清单里消失。
评审请看三处取舍：静默模式默认关闭、五类软件默认不勾选、不提供命令行卸载。

**TL;DR**

- MiniSys 只发起和核对，不删文件、不改注册表；走厂商卸载命令、`msiexec /x`、`RemovePackageAsync` 三条官方通道。
- 结果以登记信息为准，退出码只用来解释原因。
- 「参考」列给出卸载方式、能否静默、运行中的进程、服务与驱动、开机自启、已装天数。
- 静默卸载是可选项，并且一律禁止重启。
- 原型见 `docs/prototype/v2.30-software-uninstall.html`，可直接点击操作。

## 动机

用户要“把筛选之后的软件执行卸载”，并希望看到尽可能多的参考信息。
系统「已安装的应用」只列名称、体积和日期。

| 证据 | 事实 | 对卸载的影响 |
|---|---|---|
| 本机注册表实测（130 条可见安装记录） | 51 条登记了 `QuietUninstallString` | 约四成可以不打扰用户地卸载 |
| 同上 | 52 条的 `UninstallString` 不带引号且含空格 | 命令行要自己解析，不能原样交给 `CreateProcessW` |
| 同上 | 23 条是 Windows Installer 产品，20 条是 Inno Setup | 两类都有官方文档的静默参数 |
| 同上 | 2 条的卸载程序文件已不存在，1 条 `NoRemove=1` | 有些登记只能标记原因，不能执行 |
| v2.30 真机扫描（164 项） | 18 项正在运行，11 项有服务，6 项开机自启 | 系统的列表不显示这些，卸载前应该提醒 |

## 目标 / 非目标

| Goals | Non-Goals |
|---|---|
| 卸载选中的行，或筛选出的全部；逐项确认 | 不自己删文件、不改注册表；不做“强力卸载”和残留清理 |
| 只走官方通道：厂商卸载命令、`msiexec /x`、`RemovePackageAsync` | 不用 `winget`，不依赖联网的软件源 |
| 参考信息：卸载方式、能否静默、进程、服务与驱动、自启、已装天数 | 不读用户数据目录的内容，不收集密钥和许可证 |
| 静默卸载可选，且一律禁止重启 | 不自动重启 |
| 运行库、驱动、安全软件、更新、系统自带默认不勾选 | 不用 AI 判断该不该卸载 |
| 结果以登记信息是否消失为准 | 不提供命令行卸载，不写进 `delete` 的范围 |

## 设计方案

图例：颜色只表示归属边界（蓝 = MiniSys 以外的参与者，黄 = MiniSys 进程，灰 = 登记信息）。
实线是主路径，虚线是失败路径，带 🆕 的是本方案新增的节点。

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#6b7280","primaryTextColor":"#111827","lineColor":"#6e7781","tertiaryColor":"#ffffff","edgeLabelBackground":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"flowchart":{"nodeSpacing":40,"wrappingWidth":360}}}%%
flowchart TB
    accTitle: 一次卸载牵涉哪几方
    accDescr: MiniSys 只发起和核对；真正动手的是厂商卸载程序、Windows Installer 或 Windows 的包管理器，事实以登记信息为准。
    %% level: L0
    U["<b>用户</b>"] -->|"勾选并确认"| M["<b>MiniSys</b>"]
    M -->|"启动并等待"| X["<b>厂商卸载程序</b><br/><span style='color:#6b7280;font-size:12px'>或 Windows Installer</span>"]
    M -->|"移除应用包"| P["<b>Windows 包管理器</b>"]
    X -->|"移除文件与登记"| R[("<b>登记信息</b>")]
    P -->|"移除应用包"| R
    R -->|"读回：还在不在"| M
    classDef renderer fill:#c2dded,stroke:#0072b2,color:#00446b
    classDef main fill:#faeccc,stroke:#c68900,color:#654600
    classDef outside fill:#f3f4f6,stroke:#7f7f7f,color:#505050
    class U,X,P renderer
    class M main
    class R outside
```

主路径：勾选 → 启动 → 读回登记信息。MiniSys 不动手，动手的是厂商或 Windows 的卸载程序。

模块图回答“新增代码放在哪一层”。黄 = MiniSys 进程，灰 = 登记信息与外部程序；🆕 是新增，`FB` 是失败汇合点。

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#6b7280","primaryTextColor":"#111827","lineColor":"#6e7781","tertiaryColor":"#ffffff","edgeLabelBackground":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"flowchart":{"nodeSpacing":40,"wrappingWidth":360}}}%%
flowchart TB
    accTitle: v2.30 卸载功能的模块与调用顺序
    accDescr: 界面只收集目标和确认；建计划、执行、判定都在 core 层，platform 层负责启动进程与移除应用包。
    %% level: L1
    MW["<b>MainWindow</b><br/><span style='color:#6b7280;font-size:12px'>OnSoftwareUninstall 🆕</span>"] -->|"<b>①</b> MakeTarget"| PL["<b>SoftwareUninstall 🆕</b><br/><span style='color:#6b7280;font-size:12px'>core</span>"]
    MW -->|"<b>②</b> 目标 + 确认"| DL["<b>UninstallDialog 🆕</b><br/><span style='color:#6b7280;font-size:12px'>ui</span>"]
    DL -->|"<b>③</b> RunUninstallAsync"| SS["<b>SessionService</b><br/><span style='color:#6b7280;font-size:12px'>TaskKind::Uninstalling 🆕</span>"]
    SS -->|"<b>④</b> Run"| PL
    PL -->|"<b>⑤</b> LaunchReal"| EXT[("<b>msiexec.exe</b><br/><span style='color:#6b7280;font-size:12px'>厂商卸载程序</span>")]
    PL -->|"<b>⑥</b> RemoveAppxPackage"| AX["<b>AppxPackages</b><br/><span style='color:#6b7280;font-size:12px'>platform</span>"]
    PL -->|"<b>⑦</b> IsStillRegistered"| REG[("<b>登记信息</b>")]
    PL -.->|"<b>⑧</b> 失败：写明原因"| FB["<b>结果行</b><br/><span style='color:#6b7280;font-size:12px'>Cancelled / Failed / NotCompleted</span>"]
    SS -->|"<b>⑨</b> WM_APP_UNINSTALL_DONE"| MW
    INV["<b>SoftwareInventory</b><br/><span style='color:#6b7280;font-size:12px'>v2.29</span>"] -->|"<b>⑩</b> CollectSystemSnapshot"| SY["<b>SystemSignals 🆕</b><br/><span style='color:#6b7280;font-size:12px'>platform</span>"]
    INV -->|"<b>⑪</b> Attach"| SG["<b>SoftwareSignals 🆕</b><br/><span style='color:#6b7280;font-size:12px'>core</span>"]
    classDef main fill:#faeccc,stroke:#c68900,color:#654600
    classDef outside fill:#f3f4f6,stroke:#7f7f7f,color:#505050
    classDef fallback stroke-dasharray:5 4,color:#4b5563
    class MW,DL,SS,PL,AX,INV,SY,SG,FB main
    class EXT,REG outside
    class FB fallback
    %% fix-style: generated below, do not edit
    classDef faded color:#4b5563,stroke-dasharray:4 3
    class FB faded
    linkStyle 7 stroke:#8b949e,color:#4b5563
```

①-② 为每个条目建计划并交给确认对话框；③-④ 把勾选的目标派给工作线程；⑤-⑦ 是一项卸载的三步。
⑧ 是失败汇合点，⑨ 通知主窗口任务结束。⑩-⑪ 属于扫描：进程、服务、自启信息在这一步贴到条目上。

### 卸载方式：按登记信息选通道

按顺序判定，先命中者胜出。

| 方式 | 判定条件 | 实际执行 |
|---|---|---|
| 商店应用 | 来源含 `Appx` 且有包全名 | `PackageManager.RemovePackageAsync(包全名, RemovalOptions::None)` |
| Windows Installer | `WindowsInstaller=1` 且键名是产品代码 | `msiexec.exe /x {产品代码} [/quiet] /norestart /L*v "日志"` |
| Inno Setup | 键名以 `_is1` 结尾，或带有 `Inno Setup: Setup Version` 值 | 厂商登记的静默命令；没有则 `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART` |
| 厂商静默命令 | 登记了 `QuietUninstallString` | 静默时原样执行；Inno Setup 的补上 `/NORESTART` |
| 厂商卸载程序 | 只有 `UninstallString` | 只能交互：显示它自己的卸载界面 |

静默列只在勾选「静默卸载」时生效；不勾选时一律运行登记的 `UninstallString`。
本机分布：Windows Installer 23、Inno Setup 20、厂商静默命令 32、厂商卸载程序 52、商店应用 37。

### 不可卸载：显示原因，不给勾选框

| 情况 | 「参考」列显示的原因 |
|---|---|
| MiniSys 自己 | MiniSys 不能卸载自己 |
| `NoRemove=1` | 厂商标记为不可移除 |
| 卸载程序文件不存在 | 完整路径，并注明是残留的登记信息 |
| 没有登记卸载命令 | 请在系统「设置 → 应用 → 已安装的应用」里卸载 |

### 启动：先解析命令行，再决定要不要管理员

| 登记的写法 | 解析结果 |
|---|---|
| 带引号 | 引号内是程序，其余是参数 |
| 不带引号、含空格 | 最长的“确实是文件”的前缀是程序 |
| 只有程序名（如 `winget`） | 按 `PATH` 查找，并补上 `.exe` |

`CreateProcessW` 对不带引号的命令行取最短前缀（`MiniSys/src/core/SoftwareUninstall.cpp:311`）。
路径含空格时，前面的那段可能被执行成另一个同名程序，所以 MiniSys 先自己解析出完整路径。

| 情况 | 做法 |
|---|---|
| 当前用户登记（`HKCU`） | `CreateProcessW` 以挂起方式创建，加入 Job 对象后再恢复 |
| 本机全部用户（`HKLM`）且 MiniSys 未提权 | `ShellExecuteExW` 的 `runas`；用户拒绝管理员确认记为「已取消」 |
| 卸载程序的工作目录 | 它自己所在的目录 |

Job 对象只用来查询“还有没有进程在跑”，不设“句柄关闭即终止”：卸载程序必须比 MiniSys 活得久。

### 等待：以登记信息消失为准

| 看到什么 | 等多久 |
|---|---|
| 登记信息已消失 | 立即结束 |
| 卸载程序的进程树还在 | 最多再等 10 分钟（静默）或 60 分钟（交互） |
| 进程树已结束，登记信息仍在 | 再等 5 秒（登记的写入可能晚于进程退出） |
| 静默卸载程序 20 分钟没结束 | 不再等，提示到它自己的窗口里处理 |

### 判定：登记信息是事实，退出码只解释

| 看到什么 | 结果 |
|---|---|
| 登记信息已消失 | 已卸载；Windows Installer 的退出码是 3010 或 1641 时记为「需要重启完成」 |
| 登记仍在，退出码 1602 | 已取消 |
| 1618 | 失败：另一个安装正在进行 |
| 1619 或 1620 | 失败：安装包缓存丢失 |
| 1625 | 失败：被系统策略禁止 |
| 1603 | 失败：卸载出错，并给出日志路径 |
| 0 | 未完成：可能需要重启后再看 |
| Inno Setup 的卸载程序返回非零 | 未完成：官方只说“没有跑完”，不区分取消和出错 |
| 其它退出码 | 未完成：厂商的退出码没有文档，不猜 |

### 参考信息：系统列表里没有的那几项

| 信息 | 来源 | 提醒什么 |
|---|---|---|
| 卸载方式、能否静默 | 上文的判定 | 批量卸载会不会被弹窗打断 |
| 运行中（N 个进程） | 进程映像位于安装目录下，或属于该应用包 | 先保存，再卸载 |
| 服务 / 驱动（N 个） | 服务的可执行文件位于安装目录下 | 卸载会一并移除 |
| 开机自启 | 四个 `Run` / `RunOnce` 键的命令指向安装目录 | 自启项随卸载消失 |
| 已装 N 天 | `InstallDate`；商店应用取包的安装日期 | 装了多久 |
| 应用数据（仅商店应用） | `%LOCALAPPDATA%\Packages\<包系列名>` 的大小 | 卸载会一并删除，先备份 |
| 需管理员 | `HKLM` 登记且当前未提权 | 会出现管理员确认 |
| 卸载程序文件 | 文件是否存在、版本 | 残留的登记信息 |

安装位置嵌套时，最长的匹配胜出：`C:\Program Files\Microsoft VS Code` 下的进程不归 `C:\Program Files\Microsoft`。
盘符根（`D:`）作为安装位置时不匹配任何进程（`MiniSys/src/core/SoftwareSignals.cpp:45`）。
应用数据每个包最多量 300 毫秒，超时就不显示大小，而不是拖慢扫描（`MiniSys/src/core/SoftwareSignals.cpp:165`）。

### 界面

| 入口 | 行为 |
|---|---|
| 按钮行「卸载…」、右键「卸载…」 | 有选中行就卸选中行，否则卸载筛选出的全部 |
| 右键「软件详情…」、双击一行 | 分类、体积、卸载命令、卸载程序路径与版本、运行参考、登记信息 |
| 「参考」列 | 最重要的 3 个标签；全部标签可作筛选词 |
| 确认对话框 | 逐项列出；选中一行显示将执行的确切命令和注意事项 |
| 运行中 | 进度条与日志；「停止后续」只在两项之间生效 |
| 结束 | 已卸载、失败、未完成、已取消的个数和约释放的空间；关闭后自动重新扫描 |

### 四道保险

| 规则 | 保证方式 |
|---|---|
| MiniSys 不删任何东西 | 只启动外部程序；`delete` 对软件页仍然拒绝（`MiniSys/src/core/AiDelete.cpp:185`） |
| 回车不会开始卸载 | 卸载对话框没有默认按钮；详情对话框的默认按钮是「关闭」 |
| 缓存清单不能卸载 | 只认本次进程扫描得到的清单（`MiniSys/src/MainWindow.cpp:3083`） |
| 建议保留的默认不勾选 | 更新、运行库、驱动、安全软件、系统自带；不可卸载的没有勾选框 |

本机实测：164 项里 107 项默认勾选，52 项因“建议保留”不勾选，5 项不可卸载。

## 关键流程

### 卸载一项：启动、等待、以登记信息判定

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#d1d5db","primaryTextColor":"#111827","lineColor":"#6e7781","actorBkg":"#ffffff","actorBorder":"#6b7280","actorLineColor":"#9ca3af","noteBkgColor":"#ffffff","noteBorderColor":"#9ca3af","noteTextColor":"#374151","signalColor":"#6e7781","sequenceNumberColor":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"sequence":{"width":130,"height":65,"actorMargin":40,"mirrorActors":false,"messageFontSize":14}}}%%
sequenceDiagram
    accTitle: 一项软件的卸载如何启动、等待和判定
    accDescr: 工作线程启动卸载程序并等它结束；界面线程每 200 毫秒读取进度；判定看登记信息是否还在，退出码只用来解释。
    %% level: L1
    autonumber
    box rgb(253,246,232) · MiniSys.exe
        participant UI as 确认对话框<br/>界面线程
        participant W as Run<br/>工作线程
    end
    box rgb(250,250,251) · 进程之外
        participant X as 卸载程序
        participant R as 登记信息
    end
    UI->>W: 勾选的目标与静默选项
    W->>X: CreateProcessW，或 ShellExecuteEx 的 runas
    X-->>W: ✅ 退出码
    loop 每 500 毫秒，直到登记消失或超时
        W->>R: RegOpenKeyEx / FindPackageForUser
        R-->>W: ✅ 仍在，或已消失
    end
    W-->>UI: 结果与说明
    UI->>UI: 显示汇总；关闭时重新扫描
```

①-③ 派发并启动；④-⑤ 轮询登记信息；⑥-⑦ 回到界面并刷新列表。

| 步骤 | 动作 | 代码 |
|---|---|---|
| 1 | 对话框收集勾选项，交给工作线程 | `MiniSys/src/ui/UninstallDialog.cpp:214` |
| 2 | 启动卸载程序：Job 对象、提权、超时 | `MiniSys/src/core/SoftwareUninstall.cpp:149` |
| 3 | 轮询登记信息 | `MiniSys/src/core/SoftwareUninstall.cpp:238` |
| 4 | 判定结果 | `MiniSys/src/core/SoftwareUninstall.cpp:615` |
| 5 | 逐项执行并汇总 | `MiniSys/src/core/SoftwareUninstall.cpp:652` |

## 备选方案

| Alternative | Why not chosen |
|---|---|
| `winget uninstall --id` | 依赖应用安装程序；要联网匹配软件源，匹配不到的软件无法卸载 |
| WMI 的 `Win32_Product.Uninstall()` | 只含 Windows Installer 产品；查询会触发系统的一致性检查 |
| MiniSys 自己删安装目录和注册表项 | 绕过厂商的卸载逻辑，会留下服务、驱动和其它用户的数据 |
| 直接调 MSI 的 API（`MsiConfigureProductEx`） | 与 `msiexec /x` 等价，没有收益 |
| 默认静默 | 厂商登记的静默命令未经核实；默认让卸载程序自己的界面把关 |
| 以退出码为准 | 厂商的退出码多数没有文档；登记信息是否还在是唯一可靠的事实 |

## 兼容性与迁移

| 既有行为 | 影响 | 处理 |
|---|---|---|
| 快照 JSON | 每项多三个可选字段 | 结构版本不变（`minisys-software-inventory/1`）；旧快照读入时取缺省值 |
| `compare` 迁移核对 | 不变 | 身份键没有变 |
| 报表 HTML | 多「卸载方式」「参考」两列 | 旧快照没有这两个字段，显示为空 |
| 会话缓存 | 每行多一个可选的 `hints` 字段 | 旧缓存没有该字段，读作空 |
| 软件页的扫描耗时 | 5.5 秒 → 6.3–9.3 秒 | 多一次进程、服务、自启采集（约 0.6 秒）和应用数据测量 |
| `scan` 命令（默认全部页） | 同上 | 可用 `--tab` 指定其它页 |
| 窗口最小宽度 | 不变（1080） | 按钮行多一个「卸载…」，列表多一列 |

回滚：撤销提交即可。v2.30 不新增用户数据文件；Windows Installer 的卸载日志写在 `%LOCALAPPDATA%\MiniSys\logs`。

## 风险 / 未决问题

| ID | Issue / Risk | Impact | Status | Owner |
|---|---|---|---|---|
| R-201 | 厂商登记的 `QuietUninstallString` 未经核实，个别软件的静默卸载行为可能与预期不同 | Medium | Open：静默为可选项且默认关闭；确认框列出将执行的确切命令 | 用户 |
| R-202 | 提权启动的卸载程序不在 Job 对象里，无法跟踪它的进程树 | Low | Open：这一类退化为 5 秒宽限，可能报「未完成」；重新扫描后即消失 | 开发 |
| R-203 | 没有登记安装位置的软件看不出“运行中”和“有服务” | Low | Open：商店应用按包系列名匹配；其余显示「未在运行」 | 开发 |
| R-204 | 服务归属只认可执行文件在安装目录下的服务；由 `svchost.exe` 托管的服务和驱动仓库里的驱动不计 | Low | Open：宁缺勿错，详情里注明口径 | 开发 |
| R-205 | 应用数据大小只量 `%LOCALAPPDATA%\Packages`，不含公用数据目录和用户文档 | Low | Open：详情里给出实际测量的路径 | 用户 |
| R-206 | 进程的多线程单元被回收后，部署接口留在里面的工作项会让进程快速失败 | Medium | Mitigated：进程存续期间保留一个多线程单元（`MiniSys/src/platform/AppxPackages.cpp:41`） | 开发 |
| R-207 | MiniSys 自我保护按身份键等于 `minisys` 或以 `minisys ` 开头判定 | Low | Open：本机没有 MiniSys 的登记项；将来安装器的显示名要符合这个写法 | 开发 |

## 上线与测试

| 阶段 | 内容 | 验证 |
|---|---|---|
| 1 | 核心模块：卸载计划、启动、判定、运行 | 单元测试：命令行解析、各方式的计划、阻断、判定表、运行与停止 |
| 2 | 参考信息：进程、服务、自启、已装天数、应用数据 | 单元测试：归属规则、盘符根、时限 |
| 3 | 界面与报表 | 无头界面测试、`-selftest` 布局自检、被动截图 |
| 4 | 真机实跑 | `inventory` 导出、隐藏桌面里走一遍对话框 |

实际结果（v2.30 build 194）：测试从 236 个增加到 270 个，267 通过、3 跳过（原因同 v2.29）。
设 `MINISYS_TESTS_REAL_SCAN=1` 时 268 通过、2 跳过。`-selftest` 退出码 0。

**隐藏桌面探测**：用 `CreateDesktop` 建一个用户看不到的桌面，在上面启动 MiniSys，用窗口消息操作并用 `PrintWindow` 截图。
屏幕上不出现任何窗口，也不抢焦点。脚本不进仓库。

- 第一步：打开确认对话框，核对布局和勾选情况后取消。
- 第二步：登记一个一次性的自测样例，它自己的“卸载程序”就是删除这条登记。
- 端到端走完确认、运行、汇总、自动重扫；自测样例随后消失，没有残留。
- 另外：「软件详情」对话框默认展开全部信息，按内容自适应高度，标题栏的关闭按钮可用。

写测试、真机实跑和隐藏桌面探测抓到并修掉的缺陷：

| 缺陷 | 后果 | 怎么发现的 |
|---|---|---|
| 引号内的程序多取了一个字符 | 带引号的卸载命令全被判成“卸载程序不存在” | 单元测试 |
| 安装位置是盘符根时匹配到所有进程 | 不相关的软件显示「运行中」 | 单元测试 |
| 服务句柄用了 `CloseHandle`；读自启项时长度单位用错 | 自启项一条都读不到 | 调试器 |
| 服务枚举在缓冲区不够时只处理了剩余一页 | 丢掉约 400 个服务 | 对照系统里的服务数量 |
| 应用数据测量没有时限 | 冷缓存时整页扫描 12–26 秒 | 真机计时 |
| 进程唯一的多线程单元被回收 | 测试进程约 15% 的概率崩溃 | 反复重跑与最小化实验 |
| 主窗口用空的计划组装目标 | 对话框里 164 项全部勾选，“建议保留”“不可卸载”失效 | 隐藏桌面探测 |
| 对话框按窗口高度而不是客户区高度计算 | 底部按钮被裁掉 | 隐藏桌面探测 |
| 扫描进行中修改筛选词被丢弃 | 筛选框已清空，列表仍按旧词筛选 | 隐藏桌面探测 |
| Inno Setup 卸载程序的退出码 2 被当成“已取消” | 官方文档没有这个说法 | 核对官方文档 |
| 「软件详情」的详细信息默认折叠 | 打开后只看到分类和版本，卸载命令与运行参考要点一下才出现 | 隐藏桌面探测 |

## 评审清单

- [x] Every new edge in the diagrams points to a requirement or a decision
- [x] Failure paths converge on a named fallback
- [x] Backward compatibility and rollback are stated
- [x] Every open issue has an owner
- [x] MiniSys 没有任何自己删除或改注册表的路径；`delete` 仍拒绝软件页
- [x] 回车不会开始卸载；“建议保留”与不可卸载的条目默认不会被卸载
- [x] 退出码的含义逐条对照官方文档

## 待确认项

- [ ] 首次使用静默卸载时，是否要逐类弹一次说明？（现在只在确认框里列出确切命令）
- [ ] 卸载后是否顺手报告 `%LOCALAPPDATA%` 里留下的数据目录？（现在不做，那是厂商卸载程序的决定）
- [ ] 是否给命令行加 `uninstall` 子命令？（现在只有界面入口，命令行无法确认每一项）
- [ ] 是否改为由一个带管理员权限的辅助进程启动需要提权的卸载程序？（现在这一类无法跟踪进程树）

## 术语表

| 术语 | 全称 | 说明 |
|---|---|---|
| AI | Artificial Intelligence | 人工智能；本方案不用它判断该不该卸载 |
| MSI | Microsoft Installer | Windows 安装包技术，产品登记在 Uninstall 键下 |
| MSIX | Windows 应用包格式 | 商店应用与多数 Windows 自带应用使用的包格式 |
| WMI | Windows Management Instrumentation | Windows 的管理数据接口，`Win32_Product` 属于它 |
| MTA | Multithreaded Apartment | 多线程单元；等待异步操作时不会阻塞调用线程 |
| UAC | User Account Control | 用户账户控制；提权前 Windows 弹出的管理员确认 |
| IL | Integrity Level | 完整性级别；普通用户进程是中等，`RemovePackageAsync` 只要求中等 |
| HKCU | HKEY_CURRENT_USER | 当前用户的注册表根 |
| HKLM | HKEY_LOCAL_MACHINE | 本机全部用户的注册表根 |
| Job 对象 | Job Object | Windows 把一组进程作为一个整体管理的机制 |
| Inno Setup | Inno Setup | 免费的安装包制作工具，很多软件用它生成卸载程序 |

## 附录 A：官方依据

| 主题 | 出处 |
|---|---|
| Uninstall 键各值的含义（`UninstallString`、`QuietUninstallString`） | [Windows Installer Properties for the Uninstall Registry Key](https://learn.microsoft.com/en-us/windows/win32/msi/uninstall-registry-key) |
| `NoRemove=1` 使条目不可移除 | [`ARPNOREMOVE` 属性](https://learn.microsoft.com/en-us/windows/win32/msi/arpnoremove) |
| `msiexec` 的 `/x`、`/quiet`、`/norestart`、`/L*v` | [Standard Installer Command-Line Options](https://learn.microsoft.com/en-us/windows/win32/msi/standard-installer-command-line-options) |
| 退出码 0、1602、1603、1618、1619、1620、1625、1641、3010 | [MsiExec.exe Error Codes](https://learn.microsoft.com/en-us/windows/win32/msi/error-codes) |
| Inno Setup 卸载参数；`/VERYSILENT` 下不加 `/NORESTART` 会直接重启 | [Uninstaller Command-Line Parameters](https://jrsoftware.org/ishelp/topic_uninstcmdline.htm) |
| Inno Setup 卸载程序的退出码：非零即没有跑完 | [Uninstaller Exit Codes](https://jrsoftware.org/ishelp/topic_uninstexitcodes.htm) |
| 移除当前用户的应用包 | [PackageManager.RemovePackageAsync](https://learn.microsoft.com/en-us/uwp/api/windows.management.deployment.packagemanager.removepackageasync) |
| `RemovalOptions` 的取值；保留应用数据只对开发模式包有效 | [RemovalOptions 枚举](https://learn.microsoft.com/en-us/uwp/api/windows.management.deployment.removaloptions) |
| 应用包的安装日期 | [Package.InstalledDate](https://learn.microsoft.com/en-us/uwp/api/windows.applicationmodel.package.installeddate) |
| 进程所属的包系列名 | [GetPackageFamilyName](https://learn.microsoft.com/en-us/windows/win32/api/appmodel/nf-appmodel-getpackagefamilyname) |
| 四个 `Run` / `RunOnce` 键与 260 字符的上限 | [Run and RunOnce Registry Keys](https://learn.microsoft.com/en-us/windows/win32/setupapi/run-and-runonce-registry-keys) |
| `ms-settings:appsfeatures` 打开「已安装的应用」 | [Launch Windows Settings](https://learn.microsoft.com/en-us/windows/apps/develop/launch/launch-settings) |
| `CreateProcessW` 对不带引号命令行的解析 | [CreateProcessW](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessw) |
| `runas` 启动与 `SEE_MASK_NOCLOSEPROCESS` | [ShellExecuteExW](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shellexecuteexw) |
| Job 对象：子进程自动加入，可查询活动进程数 | [Job Objects](https://learn.microsoft.com/en-us/windows/win32/procthread/job-objects) |
| 枚举服务与驱动 | [EnumServicesStatusExW](https://learn.microsoft.com/en-us/windows/win32/api/winsvc/nf-winsvc-enumservicesstatusexw) |
| `winrt::init_apartment` 与多线程单元 | [winrt::init_apartment function](https://learn.microsoft.com/en-us/uwp/cpp-ref-winrt/winrt/init-apartment) |
| 详情对话框用的任务对话框 | [TaskDialogIndirect](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-taskdialogindirect) |

## 附录 B：新增的 JSON 字段

快照（`inventory --out`）的每一项多出三个可选字段；旧快照没有它们，读入时取缺省值。

```json
{
  "name": "Git", "uninstall": { "method": "msi" },
  "hints": ["可静默", "Windows Installer", "已装 398 天"],
  "installedDays": 398
}
```

`uninstall.method` 取 `msi`、`inno`、`quiet`、`vendor`、`store`、`none`。
报表数据里的 `uninstall` 是中文名称（如 `Windows Installer`），会话缓存每行多一个 `hints` 字符串。
