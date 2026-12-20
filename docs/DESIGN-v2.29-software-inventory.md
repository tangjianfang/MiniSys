# RFC: v2.29 软件清单与换机迁移核对

> 类型：rfc ｜ 模式：Mixed ｜ 状态：Accepted ｜ 代码基线：`b1cf907` ｜ 最后核对：2026-12-20 ｜ 范围：`MiniSys/src`, `skills/` ｜ lang: zh

> 实施说明：本文已按 v2.29 build 161（2026-12-20）实现，下文按最终实现同步过一遍。与最初草案的差别集中在
> 「身份键」「界面」「兼容性」三节和风险表新增的 R-106～R-108；实施中由测试和真机实跑抓到的缺陷记在
> `docs/evolve-log.md` Round 7。

## 摘要

本机 3 个注册表根里有 484 条带名称的安装记录，其中 356 条是 `SystemComponent=1` 的隐藏组件。
方案新增只读的「软件清单」页：枚举用户可见的安装项，自动分类，看板展示，并导出快照 JSON。
换机时两份快照经 `compare` 逐项核对，产出缺失 / 版本不同 / 新增清单。

**TL;DR**

- 数据源是注册表 Uninstall 键加 `PackageManager.FindPackagesForUser("")`，后者不需要管理员权限。
- 清单页只读：没有复选框和执行按钮，条目不进入删除路径全集。
- 身份键是去掉版本号的规范化名称，两台电脑按它一对一匹配。
- 报表是自包含 HTML，模板内嵌在 exe 里，新电脑只需拷一个 `MiniSys.exe`（它动态链接 VC++ 运行库，全新系统要先装，见 R-106）。
- 原型见 `docs/prototype/v2.29-software-inventory.html`，可直接点击操作。

## 动机

用户要换一台新电脑，需要确认旧电脑上的软件在新电脑上都装齐了。
现有的「应用迁移」页不能当清单用：它为“迁移到其他盘”服务，会丢弃大量条目。

| 证据 | 事实 | 对清单的影响 |
|---|---|---|
| `MiniSys/src/core/AppScanner.cpp:84` | 没有 `InstallLocation` 就跳过 | 本机 484 条里 400 条没有安装位置，会被丢弃 |
| `MiniSys/src/core/AppScanner.cpp:139` | 小于 50 MB 的条目不显示 | 小工具全都不见 |
| 本机注册表实测 | 484 条中 356 条 `SystemComponent=1` | 与系统“已安装的应用”一致，默认应隐藏 |
| winget 官方文档 | `winget export` 只能导出能匹配到软件源的应用 | 需要一份不依赖软件源的独立核对 |

官方的 `winget export` / `winget import` 负责“批量装回去”，本方案负责“核对有没有装齐”，两者互补。

## 目标 / 非目标

| Goals | Non-Goals |
|---|---|
| 枚举已安装软件：注册表 + 商店应用，带版本、发布者、体积、安装日期 | 不做卸载、不改注册表，全程只读 |
| 自动分类，允许用户改分类并记住 | 不做 AI 分类，规则表可读可改 |
| 看板：指标 + 分类分布，点击分类可筛选 | 不画饼图、不做动画 |
| 导出快照 JSON 与单机分析报表 HTML | 不收集用户数据目录、密钥、许可证 |
| 两份快照逐项核对，生成迁移核对报告 | 不自动安装缺失软件（交给 `winget import`） |
| CLI 全部可达，并同步到 skill | 不收集开发环境（全局包、扩展），列入后续演进 |

## 设计方案

图例：颜色只表示归属边界（蓝 = Windows 系统，黄 = MiniSys 进程，灰 = 磁盘文件）。
实线是主路径，虚线是失败路径，带 🆕 的是本方案新增的节点。

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#6b7280","primaryTextColor":"#111827","lineColor":"#6e7781","tertiaryColor":"#ffffff","edgeLabelBackground":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"flowchart":{"nodeSpacing":40,"wrappingWidth":360}}}%%
flowchart TB
    accTitle: 软件清单的数据从哪里来、到哪里去
    accDescr: 四个只读数据源汇成一份清单，清单落成快照和报表，两份快照做核对。
    %% level: L0
    U["<b>User / caller</b>"] -->|"scan / inventory"| M["<b>MiniSys</b>"]
    R[("<b>注册表</b><br/><span style='color:#6b7280;font-size:12px'>Uninstall 键</span>")] -->|"读取"| M
    P["<b>PackageManager</b><br/><span style='color:#6b7280;font-size:12px'>FindPackagesForUser</span>"] -->|"枚举"| M
    M -->|"归一化 + 分类"| L["<b>软件清单</b>"]
    L -->|"写出"| F[("<b>快照 JSON / 报表 HTML</b>")]
    F -->|"两份快照"| C["<b>compare 核对 🆕</b>"]
    C -->|"写出"| H[("<b>迁移核对报告 HTML</b>")]
    classDef main fill:#faeccc,stroke:#c68900,color:#654600
    classDef outside fill:#f3f4f6,stroke:#7f7f7f,color:#505050
    classDef renderer fill:#c2dded,stroke:#0072b2,color:#00446b
    class U renderer
    class R,P renderer
    class M,L main
    class F,H outside
    class C main
```

主路径：读取 → 归一化 → 写出 → 核对。`FindPackagesForUser` 只枚举当前用户的包，不需要管理员权限。

模块图回答“新增代码放在哪一层”。黄 = MiniSys 进程，灰 = 注册表；虚线框 `FB` 是失败汇合点，🆕 是新增。

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#6b7280","primaryTextColor":"#111827","lineColor":"#6e7781","tertiaryColor":"#ffffff","edgeLabelBackground":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"flowchart":{"nodeSpacing":40,"wrappingWidth":360}}}%%
flowchart TB
    accTitle: v2.29 新增模块及其调用关系
    accDescr: 枚举、分类、对比、报表各自独立成模块，界面与命令行共用同一套核心。
    %% level: L1
    MW["<b>MainWindow</b><br/><span style='color:#6b7280;font-size:12px'>SoftwarePresenter 🆕</span>"] -->|"<b>①</b> BuildScanner"| SC["<b>SoftwareScanner 🆕</b><br/><span style='color:#6b7280;font-size:12px'>core</span>"]
    CLI["<b>cli::Parse</b><br/><span style='color:#6b7280;font-size:12px'>core/Cli.cpp</span>"] -->|"<b>②</b> inventory / compare"| INV["<b>SoftwareInventory 🆕</b><br/><span style='color:#6b7280;font-size:12px'>core</span>"]
    SC -->|"<b>③</b> Scan"| INV
    INV -->|"<b>④</b> 读 Uninstall 键"| REG[("<b>注册表</b>")]
    INV -->|"<b>⑤</b> 枚举当前用户的包"| AX["<b>AppxPackages 🆕</b><br/><span style='color:#6b7280;font-size:12px'>platform</span>"]
    INV -->|"<b>⑥</b> 条目 + 汇总"| SUM["<b>快照 JSON</b><br/><span style='color:#6b7280;font-size:12px'>ToJson / FromJson</span>"]
    SUM -->|"<b>⑦</b> 两份快照"| CMP["<b>SoftwareCompare 🆕</b><br/><span style='color:#6b7280;font-size:12px'>core</span>"]
    CMP -->|"<b>⑧</b> 核对结果"| RH["<b>ReportHtml 🆕</b><br/><span style='color:#6b7280;font-size:12px'>core + report_template.inc</span>"]
    RH -.->|"<b>⑨</b> 写文件失败：返回 false"| FB["<b>错误文本回到界面 / 退出码 1</b>"]
    classDef main fill:#faeccc,stroke:#c68900,color:#654600
    classDef outside fill:#f3f4f6,stroke:#7f7f7f,color:#505050
    classDef fallback stroke-dasharray:5 4,color:#4b5563
    class MW,CLI,SC,SUM,INV,AX,CMP,RH main
    class REG outside
    class FB fallback
    %% fix-style: generated below, do not edit
    classDef faded color:#4b5563,stroke-dasharray:4 3
    class FB faded
    linkStyle 8 stroke:#8b949e,color:#4b5563
```

①-⑧ 依次执行；⑨ 只在磁盘不可写时走到 `FB`。`AppxPackages` 是唯一依赖 C++/WinRT 的编译单元。

### 数据来源与取舍

| 来源 | 接口 | 默认收录 | 隐藏条件（`--all` 才收录） |
|---|---|---|---|
| 注册表 64 位 | `HKLM\SOFTWARE\...\Uninstall`，64 位视图 | 有 `DisplayName` | `SystemComponent=1` 或有 `ParentKeyName` |
| 注册表 32 位 | `HKLM\SOFTWARE\WOW6432Node\...\Uninstall` | 同上 | 同上 |
| 当前用户 | `HKCU\SOFTWARE\...\Uninstall` | 同上 | 同上 |
| 商店应用 | `PackageManager.FindPackagesForUser("")` | 有应用入口的包 | 框架包、资源包、无应用入口 |

本机实测：可见条目 130 条，商店应用 156 个包里 107 个非框架包，其中 37 个有显示名。
MSIX 包的枚举放在独立的多线程单元（MTA）线程上，全程约 0.9 秒。

### 条目模型

| 字段 | 含义 | 来源 |
|---|---|---|
| `matchKey` | 跨电脑的身份键 | 规范化显示名称 |
| `alias` | 第二身份键 | 商店应用的包标识名 |
| `name` / `version` / `publisher` | 显示名、版本、发布者 | `DisplayName` 等注册表值 |
| `category` / `categoryLabel` | 分类编号与中文名 | 规则表，或用户覆盖 |
| `sources` | 来源集合 | 注册表根、商店应用；同一软件多处登记时合并 |
| `sizeBytes` / `sizeSource` | 体积及其口径 | `EstimatedSize` 优先，缺失时实测安装目录 |
| `installDate` | `yyyy-MM-dd`，无法解析则留空 | `InstallDate`，容错解析 |
| `isInbox` / `isUpdate` / `isHidden` | 三个标记 | 系统签名或预装名单、`ReleaseType`、隐藏组件 |

`InstallDate` 的实测格式并不统一（出现过 `Wed Aug 19 01:38:03 2026` 和非法的月份 54），所以只接受合法的 8 位数字，并且要过日历校验（`20240230` 也留空）。

同一产品的同一版本只留一行。版本按数值比较是否相同，不按字符串：商店应用常在注册表和包里各登记一次，
版本写法不同（本机实测「照片」是 `26.218.1108.0006` 与 `26.218.1108.6`），合并后来源记为 `ArpUser,Appx`。

### 身份键：名称规范化

`NormalizeMatchKey` 把显示名变成稳定的小写键，只做五类删除。

| 操作 | 例子 | 结果 |
|---|---|---|
| 删版本号片段 | `Python 3.12.10 (64-bit)` | `python (64-bit)` |
| 删 `version` / `版本` / `build` 词及其后的数字 | `Ollama version 0.40.22`、`ActiveTcl 8.6.14 Build 0000 (64-bit)` | `ollama`、`activetcl (64-bit)` |
| 删 `update` 及其后的数字 | `Java 8 Update 391` | `java 8` |
| 删 `(user)` / `(current user)` | `Microsoft Visual Studio Code (User)` | `microsoft visual studio code` |
| 删开头的 `microsoft` | `Microsoft Edge` | `edge` |

年份保留（`Visual Studio Community 2022` 与 `2026` 是两个产品），架构词保留（`x64` 与 `x86` 是两个运行库），
`update` 前面的主版本号保留（`Java 8` 与 `Java 7` 是两个产品）。键为空时退回完整小写名称。

### 分类

分类规则是有序表，先匹配者胜出；匹配按词边界进行，所以 `git` 不会命中 `Logitech`。
少数厂商把系列名粘在产品名里（`EdrawMax`、`MarkdownPad`、`AntiCheatExpert`），这些规则用子串匹配。

| 编号 | 名称 | 主要判据（举例） |
|---|---|---|
| `dev` | 开发工具 | `visual studio`、`python`、`git`、`sdk`、`unity` |
| `runtime` | 运行库与更新 | `redistributable`、`runtime`、`targeting pack`、更新补丁 |
| `driver` | 驱动与外设 | 发布者 NVIDIA / Intel / Razer，名称含 `driver` / `驱动` |
| `browser` / `im` / `media` | 浏览器 / 通讯 / 影音 | `chrome`、`edge`；`wechat`、`qq`；`vlc`、`blender` |
| `game` / `ai` / `net` / `cloud` | 游戏 / AI 工具 / 网络 / 网盘 | `steam`；`copilot`、`ollama`；`vpn`、`加速`；`onedrive` |
| `office` / `sysutil` / `security` | 办公 / 系统工具 / 安全 | `office`、`pdf`；`7-zip`、`everything`；`antivirus` |
| `inbox` / `other` | Windows 自带 / 未分类 | 预装名单；规则都没命中 |

用户改过的分类写入 `%LOCALAPPDATA%\MiniSys\software-categories.json`，键是 `matchKey`，重扫后仍然生效。
自定义分类的编号是 `u_<名称>`。

### 迁移核对算法

两份快照先按 `matchKey`（其次 `alias`）分组，同一台电脑上重复登记的同名同版本只算一次。
隐藏组件不参与；`isInbox` 与 `isUpdate` 的条目默认标为 `SKIPPED`，可用参数纳入。

| 状态 | 条件 | 报告里的含义 |
|---|---|---|
| `MISSING` | 只有旧机有 | 需要在新机安装；旧机上被 MiniSys 迁移过的，注明数据实际在哪 |
| `PARTIAL` | 旧机的多个版本，新机缺一部分 | 列出缺少的版本 |
| `VERSION` | 两边各一个版本且不同 | 注明新机更新、更旧、写法不同，或有一边没登记版本号 |
| `MATCHED` | 版本相同（按数值，`12.0` 等于 `12.0.0`），或新机只多不少 | 无需处理；多出的版本写在说明里 |
| `EXTRA` | 只有新机有 | 仅供参考 |
| `SKIPPED` | 任一边是系统自带应用或更新补丁 | 不计入缺失 |

需要动手的行排在最前（缺失 → 部分缺失 → 版本不同 → 新增 → 一致），同类内按分类、名称排序。

`compare` 的退出码：`0` 没有缺失，`2` 存在 `MISSING` 或 `PARTIAL`，`1` 用法或文件错误。

### 界面

「软件清单」页插在「应用迁移」之后，结构见原型图 `docs/prototype/v2.29-software-inventory.html`。

| 区域 | 内容 | 交互 |
|---|---|---|
| 按钮行 | 扫描、导出清单 JSON、导出报表 HTML、迁移对比 | 「执行」「打开所在位置」在本页隐藏 |
| 看板 | 4 个指标 + 前 7 个分类的条形图（其余归为「…还有 N 个分类」并给合计） | 点条形或「未分类」即按分类筛选，再点一次取消 |
| 筛选行 | 文本筛选框（与「文件搜索」页共用一个输入框，切页时各自记住内容）、分类下拉 | 输入即筛，Enter 立即应用 |
| 列表 | 分类、名称、版本、发布者、大小、安装日期、来源 | 点列标题排序，再点反向；没登记版本 / 日期 / 大小的行始终排在末尾；无复选框 |
| 右键菜单 | 打开安装目录、说明、归类为 ▸、自定义分类 | 归类立即生效并落盘 |

两个实现上的约束：

- 列表来自上次会话的缓存时（刚打开软件、还没扫描），导出按钮会提示先扫描。导出写的是扫描器
  自己的快照，缓存行里没有主机名、生成时间和逐项标记。
- 看板随文本筛选变化，不随分类筛选变化：它就是用来切换分类筛选的。

`SoftwarePresenter` 故意不继承 `ListTabPresenter`。`MainWindow` 里所有勾选、执行、预览路径都
`dynamic_cast` 到 `ListTabPresenter`，在这个页面上一律是空操作。

## 关键流程

### 换机核对：新电脑上一条命令完成

场景：旧电脑的快照已拷到新电脑，在新电脑上执行 `compare`。

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#d1d5db","primaryTextColor":"#111827","lineColor":"#6e7781","actorBkg":"#ffffff","actorBorder":"#6b7280","actorLineColor":"#9ca3af","noteBkgColor":"#ffffff","noteBorderColor":"#9ca3af","noteTextColor":"#374151","signalColor":"#6e7781","sequenceNumberColor":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"sequence":{"width":130,"height":65,"actorMargin":40,"mirrorActors":false,"messageFontSize":14}}}%%
sequenceDiagram
    accTitle: compare 命令如何从两份快照得到核对报告
    accDescr: 读旧快照、扫本机、核对、渲染、写文件，最后按缺失数给出退出码。
    %% level: L1
    autonumber
    box rgb(253,246,232) · MiniSys.exe
        participant CLI as main.cpp<br/>CmdCompare
        participant INV as SoftwareInventory
        participant CMP as SoftwareCompare
        participant RH as ReportHtml
    end
    box rgb(250,250,251) · 磁盘
        participant FS as 快照与报告文件
    end
    CLI->>FS: LoadSnapshot<br/>(old.json)
    FS-->>CLI: ✅ Snapshot old
    CLI->>INV: Scan<br/>(本机)
    INV-->>CLI: ✅ Snapshot new
    CLI->>CMP: Compare<br/>(old, new, options)
    CMP-->>CLI: ✅ Diff + missing count
    CLI->>RH: ComparePage<br/>(diff)
    RH-->>CLI: ✅ HTML text
    CLI->>FS: WriteFile<br/>(report.html)
    alt missing count > 0
        CLI-->>CLI: exit code 2
    else missing count == 0
        CLI-->>CLI: exit code 0
    end
```

①-③ 读旧快照并扫描本机；④-⑦ 核对、渲染、写文件；最后按缺失数决定退出码。

### 清单页只读由四层保证

1. 条目的风险级别是仅提示（`InfoOnly`），执行按钮不计入这类条目。
2. `MainWindow::OnExecute` 对本页直接返回提示，列表也不绘制复选框。
3. `AiDelete::LoadUniverse` 的路径全集是显式列表（`MiniSys/src/core/AiDelete.cpp:105`），软件清单不在其中。
4. `AiDelete::Evaluate` 对任何 `InfoOnly` 行按 `SKIPPED_PROTECTED` 拒绝，不管它来自哪个缓存文件。

## 备选方案

| Alternative | Why not chosen |
|---|---|
| WMI `Win32_Product` 枚举 | 只含 MSI 产品；查询会触发 Windows Installer 一致性检查 |
| 调 `winget list` / `winget export` | 依赖应用安装程序，启动慢，未安装时不可用 |
| 复用 `AppScanner` 并放宽过滤 | 它与迁移语义绑定，改过滤会影响迁移页 |
| 用 `FindPackages()` 枚举所有用户的包 | 官方文档写明需要管理员权限，而 exe 现在是 asInvoker |
| 在界面线程直接导出 | 扫描加写文件会卡住窗口约 1–2 秒 |
| 报表模板放成外部文件 | 破坏“单 exe 可携带”，新电脑要多拷一个文件 |

## 兼容性与迁移

| 既有行为 | 影响 | 处理 |
|---|---|---|
| `TabId` 的数值 | 不变 | 新页取值 6；显示顺序单独定义，不随数值 |
| `settings.lastTab`、结果缓存文件名 | 不变 | 旧设置与旧缓存原样可用 |
| `scan`（默认全部页） | 多扫一页 | 增加约 1–2 秒，结果镜像为 `results-software.jsonl` |
| `AiDelete` 的路径全集 | 不变 | 显式列表里没有软件清单，补一条单元测试锁住 |
| 空闲维护的失效行清理 | 跳过软件清单页 | 注册表路径不是文件路径，不能按索引判定存在 |
| 编译 | 多一个 C++20 编译单元 | 只对 `AppxPackages.cpp` 设置 `stdcpp20`，其余仍是 C++17 |
| CLI 用法错误的退出码 | 由 0 变为 1 | 帮助文字一直写着「1 用法/文件错误」，之前打错参数也返回 0；现在只有显式 `help` 返回 0 |
| `--out` / `--html` / `--json` | 只对 `inventory` / `compare` 生效 | 旧命令里它们仍是未知旗标，照旧忽略（`delete --json req.json` 含义不变） |
| 说明卡片高度 | 按实际行距计算 | 原公式每行少算 2 px，5 行的说明最后一行被裁掉一半；软件清单是第一个 5 行的页面 |
| 「设置」对话框的直达按钮 | 每个标签页一个，共 7 个 | 标签名独占一行，不再横向溢出 |

回滚：本方案不写注册表、不删文件；撤销提交即可，用户数据只多一个可选的分类覆盖文件。

## 风险 / 未决问题

| ID | Issue / Risk | Impact | Status | Owner |
|---|---|---|---|---|
| R-101 | 两台电脑显示语言不同时，商店应用的本地化显示名对不上 | Medium | Open：按包标识名作第二身份键，仍不一致时人工核对 | 开发 |
| R-102 | 分类规则基于关键词，冷门软件会落到未分类 | Low | Open：看板的“未分类”指标提示用户右键归类 | 开发 |
| R-103 | `EstimatedSize` 由安装器自报，可能偏差 | Low | Open：报表用 `≈` 标注估算值 | 开发 |
| R-104 | C++/WinRT 在 C++17 模式下依赖已弃用的 `<experimental/coroutine>` | Medium | Open：该文件单独用 C++20 编译，已实测通过 | 开发 |
| R-105 | 快照含主机名与用户名 | Low | Open：文件只落在用户指定位置，不自动上传 | 用户 |
| R-106 | `MiniSys.exe` 动态链接 VC++ 运行库，全新电脑可能没有 `VCRUNTIME140.dll` | Medium | Open：文档与 skill 写明先装微软 VC++ 运行库；是否改为静态链接见待确认项 | 用户 |
| R-107 | 分类下拉、右键菜单、文件保存对话框是弹出式交互 | Low | Open：只做了代码审查，没有做自动化探测（探测会在用户桌面上弹出菜单、抢占鼠标） | 开发 |
| R-108 | 带版本号的显示名没有统一规律，规则表覆盖不到的写法会把一个产品拆成两个 | Low | Open：本机 164 条实测无拆分；对比报告里表现为「缺失 + 新增」成对出现，容易认出来 | 开发 |

## 上线与测试

| 阶段 | 内容 | 验证 |
|---|---|---|
| 1 | 核心模块：枚举、规范化、分类、快照 | 单元测试：规则表、规范化样例、快照往返、相对路径 |
| 2 | 核对引擎与报表 | 单元测试：六种状态、版本比较、HTML 转义 |
| 3 | CLI 与界面 | CLI 解析测试、无头界面测试、`-selftest` 布局自检 |
| 4 | 本机实跑 | `inventory`、`compare` 各跑一次，截图核对 |

实际结果（v2.29 build 161）：测试从 167 个增加到 236 个，233 通过、3 跳过（2 个需要第二块物理盘，
1 个真机扫描默认跳过，设 `MINISYS_TESTS_REAL_SCAN=1` 才跑，约 10 秒）。`-selftest` 退出码 0。
真机上 `inventory` 读到 164 项 / 70.41 GB，用时约 5.5 秒；自己和自己对比是 129 项一致、30 项不参与核对。

写测试时抓到并修掉的缺陷（都在本轮提交里）：

| 缺陷 | 后果 | 怎么发现的 |
|---|---|---|
| `update` 不算版本词 | 「Java 8 Update 391」与「411」被当成两个产品，报告为缺失 + 新增 | 规范化测试 |
| 「写法不同」的分支永远走不到（先判了 `> 0`，而“无法排序”的返回值是 2） | 无法比较的版本被报成「新机版本更旧」 | 对比测试 |
| 同一产品的同一版本按字符串判等 | 商店应用在注册表和包里各一行 | 真机实跑 |
| `--out` 给相对路径时写不出清单 | `inventory --out 清单.json` 退出码 1 | 真机实跑 |
| 快照读回后版本号多一个 `MiniSys ` 前缀 | 存过一次的快照再存会变成 `MiniSys MiniSys v2.29` | 往返测试 |
| 降序排序时没登记的值排在最前 | 版本列降序时「—」在第一行 | 无头界面测试 |

## 评审清单

- [x] Every new edge in the diagrams points to a requirement or a decision
- [x] Failure paths converge on a named fallback
- [x] Backward compatibility and rollback are stated
- [x] Every open issue has an owner
- [x] 清单页没有任何删除入口，且不进入路径全集
- [x] 两份快照的核对结果可被脚本读取（退出码 + JSON）

## 待确认项

- [ ] 新电脑的显示语言是否与旧电脑一致？（不一致时商店应用按包标识名再匹配一次）
- [ ] 是否需要在核对报告里直接给出 `winget install` 命令？（需要本机 winget 匹配，暂未做）
- [ ] 是否把 `MiniSys.exe` 改为静态链接运行库（`/MT`）？改了之后新电脑不用先装 VC++ 运行库；代价是两个工程
      的 CRT 设置要一起改、exe 变大一些，而且不再随系统自动更新运行库。微软文档的建议是用运行库包集中部署。

## 术语表

| 术语 | 全称 | 说明 |
|---|---|---|
| AI | Artificial Intelligence | 人工智能；本方案指 `copilot`、`ollama` 一类工具的分类 |
| MSI | Microsoft Installer | Windows 安装包技术，产品登记在 Uninstall 键下 |
| MSIX | Windows 应用包格式 | 商店应用与多数 Windows 自带应用使用的包格式 |
| WMI | Windows Management Instrumentation | Windows 的管理数据接口，`Win32_Product` 属于它 |
| NVIDIA | NVIDIA Corporation | 显卡厂商；本方案用发布者名识别驱动类软件 |
| MTA | Multithreaded Apartment | 多线程单元；等待异步操作时不会阻塞调用线程 |
| VC | Visual C++ | 微软的 C++ 开发工具；「VC++ 运行库」指它附带的 Visual C++ Redistributable（`VCRUNTIME140.dll` 等） |
| CRT | C Run-Time | C / C++ 运行库；`/MT` 是把它静态链接进 exe 的编译选项 |
| MSVC | Microsoft C/C++ Compiler | Visual Studio 自带的 C++ 编译器，本工程用它构建 |

## 附录 A：官方依据

| 主题 | 出处 |
|---|---|
| Uninstall 键的各值含义 | [Windows Installer Properties for the Uninstall Registry Key](https://learn.microsoft.com/en-us/windows/win32/msi/uninstall-registry-key) |
| `SystemComponent=1` 使条目不出现在“程序和功能” | [Windows Installer 文档：`ARPSYSTEMCOMPONENT` 属性](https://learn.microsoft.com/en-us/windows/win32/msi/arpsystemcomponent) |
| `FindPackages()` 需要管理员权限 | [PackageManager.FindPackages Method](https://learn.microsoft.com/en-us/uwp/api/windows.management.deployment.packagemanager.findpackages) |
| `FindPackagesForUser("")` 取当前用户的包 | [PackageManager.FindPackagesForUser Method](https://learn.microsoft.com/en-us/uwp/api/windows.management.deployment.packagemanager.findpackagesforuser) |
| `winget export` 只导出能匹配软件源的应用 | [winget export](https://learn.microsoft.com/en-us/windows/package-manager/winget/export) |
| `winget import` 批量安装 | [winget import](https://learn.microsoft.com/en-us/windows/package-manager/winget/import) |
| 换机迁移的官方做法 | [Move your files to a new Windows PC](https://support.microsoft.com/en-us/windows/experience/backup-recovery/move-your-files-to-a-new-windows-pc-using-an-external-storage-device) |
| 用 MSVC 构建的程序部署时，目标机器要装同版本或更新的 VC++ 运行库 | [Latest supported Visual C++ Redistributable downloads](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist)（x64 永久链接 `https://aka.ms/vc14/vc_redist.x64.exe`） |
| 微软推荐用运行库包集中部署，而不是把 DLL 放进程序目录 | [Redistribute Visual C++ Files](https://learn.microsoft.com/en-us/cpp/windows/redistributing-visual-cpp-files) |

## 附录 B：快照 JSON 结构

```json
{
  "schema": "minisys-software-inventory/1",
  "tool": "MiniSys v2.29 build 143",
  "generatedAt": "2026-12-20 14:05:12",
  "machine": { "host": "DESKTOP-OLD7", "osCaption": "Windows 11 Pro", "osVersion": "10.0.26100",
               "model": "Lenovo 20YQ001BCD", "cpu": "11th Gen Intel Core i7-11800H",
               "ramBytes": 34359738368, "drives": [ { "root": "C:\\", "totalBytes": 1, "freeBytes": 1 } ] },
  "categories": { "dev": "开发工具" },
  "summary": { "total": 130, "totalBytes": 1, "arp": 112, "appx": 18, "uncategorized": 6, "byCategory": [] },
  "entries": [ { "matchKey": "git", "alias": "", "name": "Git", "version": "2.52.0",
                 "publisher": "The Git Development Community", "category": "dev",
                 "sources": ["Arp64"], "installLocation": "C:\\Program Files\\Git",
                 "sizeBytes": 362, "sizeSource": "Estimated", "installDate": "2025-12-04",
                 "isInbox": false, "isUpdate": false, "isHidden": false, "reparseTarget": "", "urlInfo": "" } ]
}
```

`sizeSource` 取 `Estimated`、`Measured` 或 `Unknown`；`sources` 取 `Arp64`、`Arp32`、`ArpUser`、`Appx`。
