# RFC: v2.31 安装日期的参考值与运行时安装的包和扩展

> 类型：rfc ｜ 模式：Mixed ｜ 状态：Accepted ｜ 代码基线：`e2e5eb1` ｜ 最后核对：2026-12-20 ｜ 范围：`MiniSys/src`, `skills/` ｜ lang: zh
>
> 实施说明：本文已按 v2.31 build 212（2026-12-20）实现，按最终实现回写。
> 实施中由测试、真机实跑和隐藏桌面探测抓到的缺陷，记在「上线与测试」一节和 `docs/evolve-log.md` Round 9。

## 摘要

v2.30 的「软件清单」有 63 项软件不显示安装日期，也不列 npm 全局包、VS Code 扩展和 Python 包。
v2.31 给缺日期的软件补上带来源标记的参考日期，并把运行时安装的包与扩展收进清单（本机 264 项，9.3 GB）。
右键「卸载…」在缓存清单上也能直接用，静默卸载有进度条。

评审请看三处取舍：参考日期一律带「≈」并注明来源、只有 npm 包和 VS Code 扩展由 MiniSys 代为卸载、Python 包的体积读安装记录而不扫磁盘。

**TL;DR**

- 安装日期有四个来源：注册表登记、软件包自己的安装时间、安装目录的创建时间、注册表项最后写入的时间；后两个带「≈」。
- 新增四类运行时组件：VS Code 扩展、Node 全局包、Python 包、浏览器扩展；它们单独计数，不算进「已安装软件」。
- 卸载组件只走包管理器的官方命令：`npm uninstall -g` 和 `code --uninstall-extension`；其余列出命令，由用户自己执行。
- 右键「卸载…」遇到上次会话的缓存清单时，先重新读取再自动打开所选行的确认；对话框显示整行进度条。
- 本机实测：164 项软件不再有缺日期的项；整个清单 428 项，扫描约 10 秒，与 v2.30 持平。

## 动机

用户问“为什么有些安装日期没有显示”，并提出希望看到运行时下载安装的软件、插件和 npm 包。

| 证据 | 事实 | 结论 |
|---|---|---|
| 本机 164 项软件（v2.30 扫描） | 63 项没有 `InstallDate`；Windows Installer 产品 23/23 有，Inno Setup 20/21 有，商店应用 37/37 有 | `InstallDate` 是可选值，多数厂商安装程序不写 |
| 同上 | 注册表项的写入时间 63/63 可读；与已登记的安装日期同一天的 63/66 | 写入时间可以作参考，但不等于安装日期 |
| 自更新的软件（抖音、微信、Clash Verge 等） | 安装目录创建于 2025 年 7 月，注册表项写于 2026 年 10–12 月 | 写入时间是最近一次更新；更早的那个才是首次安装 |
| 2025-10-06 这一天 | Steam、Goobies、两个 Visual C++ 运行库等 5 项的写入时间相同 | 系统升级会重写一批键，这一天的值只是下限 |
| VS Code 扩展目录 | `extensions.json` 40 条，其中 1 条是随应用附带的语言包 | 有自己的安装时间戳，位置固定 |
| npm 全局目录 | 14 个文件夹：10 个有效包，2 个安装中途的临时目录，1 个没有 `package.json` 的残留 | 读文件夹即可，不必调用 `npm ls`（本机实测 25 秒超时） |
| Python 3.13 与 3.12 的 site-packages | 213 个 `.dist-info`；44 个包的导入名与发行名不同（pillow、protobuf、nvidia-* 等） | 按发行名猜目录会漏；`RECORD` 才是每个包的文件清单 |
| v2.30 的卸载对话框 | 把 428 行全部作为目标时，界面线程 20 秒以上不响应 | 填表时每行都触发一次全表汇总，是平方级开销 |

## 目标 / 非目标

| Goals | Non-Goals |
|---|---|
| 每项软件都有日期可看，并标明它从哪里来 | 不猜日期；四个来源都读不到时留空 |
| 列出 VS Code 扩展、npm/pnpm/yarn/bun 全局包、Python 包、uv 工具、浏览器扩展 | 不列 cargo、Go、.NET 的全局工具；不列绿色软件 |
| 组件与程序分开计数、分开通用体积 | 不把组件算进「已安装软件」的项数和体积 |
| 卸载只走包管理器的官方命令，并且只对 npm 包和 VS Code 扩展执行 | 不自己删包的文件夹；pip、uv、pnpm、yarn、bun、浏览器扩展只给出命令 |
| 右键「卸载…」在任何状态下点一次就能到确认框 | 不提供命令行卸载 |
| 静默卸载时有看得见的进度 | 不伪造百分比：每项一段，段内只表示“在进行” |

## 设计方案

🆕 表示 v2.31 新增的部分，其余与 v2.30 一致。

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#6b7280","primaryTextColor":"#111827","lineColor":"#6e7781","tertiaryColor":"#ffffff","edgeLabelBackground":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"flowchart":{"nodeSpacing":40,"wrappingWidth":360}}}%%
flowchart TB
    accTitle: 软件清单的三个数据来源
    accDescr: The diagram answers the question in its title.
    %% level: L0
    U["<b>用户</b>"] -->|"扫描 / 卸载"| S["<b>MiniSys 软件清单</b>"]
    S -->|"读"| R[("<b>注册表 Uninstall 键</b>")]
    S -->|"读"| P[("<b>各包管理器的目录与安装记录</b>")]
    S -->|"写"| H[("<b>清单 JSON 与 HTML 报表</b>")]
    classDef renderer fill:#c2dded,stroke:#0072b2,color:#00446b
    classDef main fill:#faeccc,stroke:#c68900,color:#654600
    classDef outside fill:#f3f4f6,stroke:#7f7f7f,color:#505050
    class U renderer
    class S main
    class R,P,H outside
```

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#6b7280","primaryTextColor":"#111827","lineColor":"#6e7781","tertiaryColor":"#ffffff","edgeLabelBackground":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"flowchart":{"nodeSpacing":40,"wrappingWidth":360}}}%%
flowchart TB
    accTitle: 扫描与卸载的模块
    accDescr: The diagram answers the question in its title.
    %% level: L1
    A["<b>SoftwareInventory::Scan</b>"] -->|"登记信息"| B["<b>日期回退</b>"]
    A -->|"🆕 读取组件"| C["<b>SoftwareComponents::Collect</b>"]
    C -->|"条目"| D["<b>SoftwareSignals::MeasureComponents</b>"]
    A -->|"条目"| E["<b>SoftwareUninstall::BuildPlan</b>"]
    E -->|"🆕 组件的计划"| F["<b>🆕 ComponentPlan</b>"]
    G["<b>🆕 右键「卸载…」</b>"] -->|"缓存清单时先扫描"| A
    D -->|"体积"| H["<b>UninstallDialog</b>"]
    F -->|"计划"| H
    classDef main fill:#faeccc,stroke:#c68900,color:#654600
    classDef renderer fill:#c2dded,stroke:#0072b2,color:#00446b
    class A,B,E main
    class C,D,F,G,H renderer
```

### 安装日期：四个来源，后两个带「≈」

每一项多一个 `installDateSource` 字段，取值和含义如下。

| 取值 | 含义 | 准确性 |
|---|---|---|
| `registered` | Uninstall 键里的 `InstallDate` | Windows Installer 的定义是“最后一次接受服务的时间” |
| `package` | 商店应用的 `Package.InstalledDate`，或包管理器自己记下的安装时间戳 | 各自的安装时间 |
| `folder` | 安装目录的创建时间 | 首次安装的那一天；目录被重建时会偏晚 |
| `registryKey` | Uninstall 键最后写入的时间（`RegQueryInfoKeyW`） | 安装或最近一次更新 |

缺 `InstallDate` 时取「安装目录创建时间」和「注册表项写入时间」中较早者。理由见「动机」的第三行：自更新的软件重写自己的键，却保留最初安装的目录。

带「≈」的日期在列表、详情、报表里都加前缀，详情里注明来源。登记信息最后写入的日期另起一行显示；它与安装日期不同，就说明软件更新过。

### 运行时组件：四类，各自的官方位置

新增模块 `SoftwareComponents`（`MiniSys/src/core/SoftwareComponents.cpp`），只读。

| 类别 | 来源 | 位置 | 日期 |
|---|---|---|---|
| VS Code 扩展 | `VscodeExt` | `%USERPROFILE%\.vscode\extensions\extensions.json`（`VSCODE_EXTENSIONS` 可覆盖） | 每个扩展的 `installedTimestamp` |
| npm 全局包 | `NpmGlobal` | `{prefix}\node_modules`，`prefix` 取自 `~/.npmrc`，缺省 `%APPDATA%\npm` | 包目录的创建时间 |
| pnpm、yarn、bun 全局包 | `PnpmGlobal`、`YarnGlobal`、`BunGlobal` | 各自文档里的全局目录 | 同上 |
| Python 包 | `PythonPkg` | PEP 514 登记的各个 Python 的 `Lib\site-packages`，以及用户目录 | `.dist-info` 目录的创建时间 |
| uv 工具 | `UvTool` | `%APPDATA%\uv\tools\<名字>\uv-receipt.toml` | 工具目录的创建时间 |
| 浏览器扩展 | `BrowserExt` | Edge 与 Chrome 各个用户配置的 `Secure Preferences` | 浏览器记下的 `first_install_time` |

界面上的分类是「VS Code 扩展」「Node 全局包」「Python 包」「浏览器扩展」，排在「安全与防护」之后。uv 工具归入「Python 包」。

每个来源只取官方文档或官方源码里写明的规则：

- VS Code：`package.json` 里的 `%displayName%`、`%description%` 按 VS Code 源码 `extensionNls.ts` 的规则到 `package.nls.json` 里查；`isApplicationScoped` 的扩展（语言包）按隐藏组件处理。
- 浏览器：只收 `location` 为 1–4 的扩展，去掉 `was_installed_by_default` 和 `was_installed_by_oem` 的。Chromium 把 64 位整数写成字符串，读取时两种写法都认。
- 同一个包、同一个版本装在两个 Python 里，合并成一行，说明里写「同时装在：…」。

### 位置与体积：Python 包读安装记录

Python 包的位置和体积来自 `.dist-info\RECORD`：它列出包的每个文件、哈希和大小。

- 体积是 `RECORD` 里各文件大小的合计，标记为登记值（带「≈」），不含 `.pyc`。
- 位置取「占体积最大的一组文件」所在的目录；`nvidia/`、`PyQt5/` 这类多个包共享的目录，取到它们共同的那一层（如 `nvidia/cudnn/`）。
- 不扫磁盘：共享目录会把邻居算进来，逐包扫描又慢。

其余组件（扩展、Node 包、uv 工具、浏览器扩展）实测目录体积。单项限时 2 秒，全部限时 8 秒；超时的项不显示体积。

读取各包的清单文件时四个一组并行（`MiniSys/src/util/Parallel.h`）。本机首次运行时杀毒软件让 Python 这一段花了 10 秒，并行后热读 0.4 秒。

### 卸载：只有 npm 包和 VS Code 扩展由 MiniSys 执行

| 组件 | 做法 | 依据 |
|---|---|---|
| npm 全局包 | `cmd.exe /d /c "<npm.cmd>" uninstall -g "<名字>"`，无窗口运行 | `npm uninstall` 的官方说明 |
| VS Code 扩展 | `cmd.exe /d /c ""<code.cmd>" --uninstall-extension <id>"`，无窗口运行 | VS Code 命令行文档 |
| pip、uv、pnpm、yarn、bun | 不执行；在「不可卸载」里写出命令 | 其它包可能依赖它 |
| 浏览器扩展 | 不执行；提示到浏览器的扩展管理页移除 | 没有命令行入口 |

执行前先在 `PATH` 里找到 `npm.cmd` 或 `code.cmd`，找不到就阻断并说明原因；找不到的命令不能留给隐藏的窗口去报错。VS Code 的命令按「用户安装 → 系统安装 → `PATH`」的顺序找。

组件没有注册表项，它的登记信息就是磁盘上的目录。卸载后以目录是否消失为准；命令结束而目录仍在，按「未完成」或「失败」报告。

### 右键「卸载…」：缓存清单上也能用

启动时软件页显示的是上次会话留下的缓存，缓存里没有卸载命令。v2.30 这时只在状态栏提示“请先点扫描”。

v2.31 记下用户选的行，自动开始扫描，扫描完成后直接打开这些行的卸载确认（`ContinueUninstallAfterScan`）。找不到的行（已被卸载）跳过并提示；扫描进行中或已有任务时只提示，不打断。

### 进度条：每项一段

进度条占满对话框的宽度，取值范围是「项数 × 1000」。

- 已完成的项各占满一段。
- 正在卸载的项，它的那一段随时间推进：12 秒到 63%，24 秒到 86%，最多到 98%。卸载程序不报告进度，这样既看得出在动，也不会提前显示完成。
- 进度条上方一行写明「正在静默卸载 2 / 5：名称（不显示卸载界面，请稍候）　已用 8 秒」。
- 停止时变黄并显示「正在停止」；结束后变满，有失败或未完成时变红。

进度位置和文字是纯函数（`ProgressPosition`、`ProgressText`），有单元测试。

### 界面与报表

- 列表：「分类」列加宽到 108，「安装日期」列 104，参考日期带「≈」；鼠标停在行上看到的说明里写明安装日期及其来源，另有一行「说明」。
- 看板：第一格只数程序；第三格在有组件时显示「程序 / 商店 / 包与扩展」。
- 软件详情：安装日期带来源，体积注明「包的安装记录，不含 .pyc」，范围按来源写「npm 的全局目录」或「VS Code 的扩展目录」。
- 报表：日期单元格带「≈」并提示来源；名称下加一行说明；多一个 KPI「包与扩展体积」。
- 命令行：`inventory --no-components` 跳过组件；汇总行分开写程序数与组件数。

## 关键流程

### 在缓存清单上右键卸载一行

```mermaid
%%{init:{"theme":"base","themeVariables":{"fontSize":"14px","primaryColor":"#f3f4f6","primaryBorderColor":"#d1d5db","primaryTextColor":"#111827","lineColor":"#6e7781","actorBkg":"#ffffff","actorBorder":"#6b7280","actorLineColor":"#9ca3af","noteBkgColor":"#ffffff","noteBorderColor":"#9ca3af","noteTextColor":"#374151","signalColor":"#6e7781","sequenceNumberColor":"#ffffff","fontFamily":"Segoe UI, Noto Sans, Helvetica Neue, Arial, PingFang SC, Microsoft YaHei, Noto Sans CJK SC, Source Han Sans SC, sans-serif"},"sequence":{"width":130,"height":65,"actorMargin":40,"mirrorActors":false,"messageFontSize":14}}}%%
sequenceDiagram
    accTitle: 缓存清单上的右键卸载
    accDescr: The diagram answers the question in its title.
    %% level: L2
    autonumber
    participant U as 用户
    participant M as 主窗口
    participant S as 扫描
    participant D as 卸载对话框
    U->>M: 右键 → 卸载…
    M->>M: 清单没有命令，记下这一行
    M->>S: 开始扫描
    S-->>M: 扫描完成
    M->>M: 按身份键找回这一行
    M->>D: 打开确认（只有这一行）
    D-->>U: 确认或取消
```

| # | Participant | Action | Source |
|---|---|---|---|
| 1 | 用户 | 右键选「卸载…」 | `OnSoftwareUninstall` |
| 2 | 主窗口 | 清单是缓存，记下所选行 | `swPendingUninstall_` |
| 3 | 主窗口 | 开始扫描 | `OnScan` |
| 4 | 扫描 | 读完后通知主窗口 | `OnScanDone` |
| 5 | 主窗口 | 按身份键找回这一行 | `ContinueUninstallAfterScan` |
| 6 | 主窗口 | 打开只有这一行的确认 | `OpenUninstallDialog` |
| 7 | 卸载对话框 | 用户确认或取消 | `uninstall_dlg::Show` |

## 备选方案

| Alternative | Why not chosen |
|---|---|
| 缺日期时显示空白 | 用户看不到任何参考；本机有 63 项 |
| 用注册表项写入时间作安装日期，不加标记 | 它是最近一次更新；系统升级还会重写一批键 |
| 用卸载程序文件的创建时间 | 31/63 可读，且升级时随文件一起更新，比目录创建时间更不可靠 |
| 调用 `npm ls -g --json`、`pip list` | 本机 `npm ls -g` 25 秒超时；每个管理器一次进程，慢且依赖 `PATH` |
| Python 包按发行名猜导入目录 | 44 个包的导入名与发行名不同 |
| 逐个扫描 Python 包的目录体积 | `nvidia/`、`google/` 这类共享目录会把邻居算进来；冷读时每个包都可能超时 |
| MiniSys 执行 `pip uninstall` | 其它包可能依赖它，MiniSys 不核对包之间的依赖，不该替用户承担断链的风险 |
| 进度条用滚动块（marquee） | 看不出已完成几项；多项目时没有总体进度 |

## 兼容性与迁移

| 既有行为 | 影响 | 处理 |
|---|---|---|
| 快照 JSON | 每项多 `installDateSource`、`description`、`keyWriteDate`、`componentId`；来源多 8 个取值 | 结构版本不变（`minisys-software-inventory/1`）；旧快照里有日期而无来源的项按 `registered` 读 |
| `compare` 迁移核对 | 组件按身份键参与核对 | 新电脑缺少的扩展和包也会列出来；不想核对时用 `--no-components` 导出 |
| 报表 HTML | 多一列的标记、说明行和一个 KPI | 旧快照没有这些字段，显示为空 |
| 会话缓存 | 每行多一个可选的 `dateApprox` 字段 | 旧缓存没有该字段，读作否 |
| 扫描耗时 | 约 10 秒 → 约 10 秒 | 组件读取热读 0.4 秒、体积实测 0.8 秒；首次运行杀毒软件会让读取多花约 10 秒 |
| 窗口最小尺寸 | 信息卡保持三行 | 布局自检通过；四行时列表只剩 137 px |
| `inventory` 的默认输出 | 多出组件 | `--no-components` 回到 v2.30 的范围 |

回滚：撤销提交即可。v2.31 不新增用户数据文件。

## 风险 / 未决问题

| ID | Issue / Risk | Impact | Status | Owner |
|---|---|---|---|---|
| R-301 | 注册表项的写入时间在系统升级、修复安装后会被重写，日期只能当作下限 | Medium | Open：带「≈」并注明来源；详情里另列登记信息最后写入的日期 | 用户 |
| R-302 | 目录的创建时间在软件重建安装目录后会变晚 | Low | Open：与写入时间取较早者；带「≈」 | 用户 |
| R-303 | `RECORD` 的体积不含 `.pyc`，纯 Python 的包偏小 | Low | Open：详情里注明口径，带「≈」 | 开发 |
| R-304 | 浏览器扩展的位置和 `location` 的取值没有官方文档 | Medium | Open：按 Chromium 源码与本机实测；只收 1–4，宁缺勿错 | 开发 |
| R-305 | VS Code 正在运行时，扩展可能被标记为移除而目录稍后才消失 | Low | Mitigated：报告为「未完成」并提示重启 VS Code 后再扫描 | 开发 |
| R-306 | `npm.cmd` 与 `code.cmd` 靠固定的安装位置和 `PATH` 查找，自定义安装目录且不在 `PATH` 时找不到 | Low | Mitigated：阻断并写明原因，不留下失败的隐藏窗口 | 开发 |
| R-307 | 卸载对话框的进度段是按时间缓动的，不反映卸载程序的真实进度 | Low | Open：文字说明“不显示卸载界面，请稍候”，不写百分比 | 用户 |
| R-308 | bun 的自定义全局目录、yarn 2+ 的目录不读 | Low | Open：这两处没有稳定的登记位置，文档注明 | 开发 |

## 上线与测试

| 阶段 | 内容 | 验证 |
|---|---|---|
| 1 | 日期回退与来源标记 | 单元测试：来源的拼写与往返、旧快照按 `registered` 读 |
| 2 | 组件采集的各个解析函数 | 单元测试：VS Code 清单与消息键、Node 包、`.dist-info` 名称、`METADATA`、浏览器配置、uv 回执、`RECORD` |
| 3 | 组件的卸载计划 | 单元测试：npm 与 VS Code 的命令、其余的阻断原因、以目录为准的判定与运行 |
| 4 | 进度模型 | 单元测试：每项一段、不越过段尾、各状态下的文字 |
| 5 | 界面与报表 | 无头界面测试、`-selftest` 布局自检、Node 里运行报表脚本、无头浏览器截图 |
| 6 | 真机实跑 | `inventory` 导出并统计、隐藏桌面里走完卸载对话框 |

实际结果（v2.31 build 212）：测试从 270 个增加到 294 个，290 通过、4 跳过（两项需要非系统盘，两项需要 `MINISYS_TESTS_REAL_SCAN=1`）。
设了该变量时 292 通过、2 跳过。`-selftest` 退出码 0。

真机数据：164 项软件里没有缺日期的项（来源：登记 65、软件包 36、目录 19、注册表项 44）；组件 264 项（VS Code 39、npm 10、Python 214、浏览器 1）；整个清单 428 项约 10 秒。

隐藏桌面探测：428 行全部作为目标时对话框 0.78 秒出现、0.90 秒响应；六秒的一次性样例里进度条从 5% 推进到 39%，结束后满格；在缓存清单上点「卸载…」10 秒后自动出现只有所选一行的确认；一次性 npm 样例包经 `npm uninstall -g` 移除。

实施中抓到并修掉的缺陷：

| 缺陷 | 后果 | 怎么发现的 |
|---|---|---|
| 组件的卸载计划没有带上要核对的目录 | 命令刚启动就报“已卸载” | 单元测试 |
| VS Code 的命令少了一层 `Programs` | 用户安装的 VS Code 一律被阻断 | 单元测试 |
| Chromium 把 64 位时间写成字符串，只按数字读 | 浏览器扩展没有日期 | 真机清单核对 |
| Python 包按发行名猜目录 | 44 个包没有位置和体积 | 真机清单核对 |
| `package.json` 里的 `%displayName%` 原样显示 | 扩展名显示成占位符 | 真机清单核对 |
| 每个包限时 150 毫秒 | 冷读时连很小的包都没有体积（41/264） | 真机清单核对 |
| 对话框填表时逐行触发全表汇总 | 428 行时界面 20 秒以上不响应 | 隐藏桌面探测 |
| 进度条把百分比写进了项数的范围 | 第一项完成就显示满格 | 读代码 |
| 报表表格的标签循环复用了行计数器 | 报表页永远渲染不完（v2.30 引入） | 无头浏览器截图 |
| 信息卡加到四行 | 最小窗口下列表只剩 137 px | `-selftest` |

## 评审清单

- [x] Every new edge in the diagrams points to a requirement or a decision
- [x] Failure paths converge on a named fallback
- [x] Backward compatibility and rollback are stated
- [x] Every open issue has an owner
- [x] 参考日期一律带「≈」并注明来源；四个来源都读不到时留空
- [x] MiniSys 只对 npm 包和 VS Code 扩展执行卸载，走的是各自的官方命令
- [x] 没有对真实软件或真实包做过卸载试验；用的都是一次性的样例

## 待确认项

- [ ] 是否把 cargo、Go、.NET 的全局工具也收进来？（现在没有列）
- [ ] 是否在「不可卸载」里提供“复制命令”按钮，方便手动执行 pip、uv 的命令？（现在只能选中文字）
- [ ] 迁移核对是否默认包含组件？（现在包含；可用 `--no-components` 导出不含组件的清单）
- [ ] 进度条的段内推进速度是否合适？（现在 12 秒到 63%）

## 术语表

| 术语 | 全称 | 说明 |
|---|---|---|
| ARP | Add/Remove Programs | Windows 的“程序和功能”；Uninstall 注册表键所在的列表 |
| MSI | Microsoft Installer | Windows 安装包技术，产品登记在 Uninstall 键下 |
| MSIX | Windows 应用包格式 | 商店应用与多数 Windows 自带应用使用的包格式 |
| HKCU | HKEY_CURRENT_USER | 当前用户的注册表根 |
| HKLM | HKEY_LOCAL_MACHINE | 本机全部用户的注册表根 |
| PATH | Path environment variable | 可执行文件的搜索目录列表 |
| CSV | Comma-Separated Values | 逗号分隔的文本格式；`RECORD` 用它 |
| JSON | JavaScript Object Notation | 清单文件和报表数据用的文本格式 |
| KPI | Key Performance Indicator | 报表顶部的大数字卡片 |
| PEP | Python Enhancement Proposal | Python 的设计文档编号 |
| RECORD | RECORD file | Python 包的安装记录，列出每个文件、哈希和大小 |
| site-packages | site-packages directory | Python 安装第三方包的目录 |
| npm | Node Package Manager | Node.js 的包管理器 |
| VS | Visual Studio | 微软的开发工具系列；VS Code 是其中的代码编辑器 |
| VS Code | Visual Studio Code | 微软的代码编辑器 |
| `PATH` 查找 | — | 按 `PATH` 环境变量里的目录依次找可执行文件 |

## 附录 A：官方依据

| 主题 | 出处 |
|---|---|
| `InstallDate` 的含义：最后一次接受服务的时间；没有修补时是安装时间 | [Windows Installer Properties for the Uninstall Registry Key](https://learn.microsoft.com/en-us/windows/win32/msi/uninstall-registry-key) |
| 注册表项的最后写入时间 | [RegQueryInfoKeyW](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-regqueryinfokeyw) |
| 应用包的安装日期 | [Package.InstalledDate](https://learn.microsoft.com/en-us/uwp/api/windows.applicationmodel.package.installeddate) |
| VS Code 扩展的默认位置 | [Extension Marketplace](https://code.visualstudio.com/docs/configure/extensions/extension-marketplace) |
| `code --uninstall-extension` | [Visual Studio Code CLI](https://code.visualstudio.com/docs/configure/command-line) |
| VS Code 用户安装的位置：`%LOCALAPPDATA%\Programs\Microsoft VS Code`；安装程序把它加进 `PATH` | [Visual Studio Code on Windows](https://code.visualstudio.com/docs/setup/windows) |
| 清单里的 `%key%` 到 `package.nls.json` 里查 | [VS Code 源码 `extensionNls.ts`](https://github.com/microsoft/vscode/blob/main/src/vs/platform/extensionManagement/common/extensionNls.ts) |
| npm 的全局目录：`{prefix}\node_modules`，`prefix` 缺省为 `%APPDATA%\npm` | [npm folders](https://docs.npmjs.com/cli/v11/configuring-npm/folders) |
| `npm uninstall` 与 `-g` | [npm uninstall](https://docs.npmjs.com/cli/v11/commands/npm-uninstall) |
| pnpm 的全局目录 | [pnpm settings](https://pnpm.io/settings/other) |
| bun 的全局目录 | [bunfig.toml](https://bun.com/docs/runtime/bunfig) |
| `pip uninstall` | [pip uninstall](https://pip.pypa.io/en/stable/cli/pip_uninstall/) |
| 用户目录里的 site-packages（`site.USER_SITE`） | [site — Site-specific configuration](https://docs.python.org/3/library/site.html) |
| Python 在 Windows 注册表里的登记位置 | [PEP 514](https://peps.python.org/pep-0514/) |
| 项目名的规范化规则 | [PEP 503](https://peps.python.org/pep-0503/) |
| `RECORD` 的格式：每个文件一行，路径、哈希、大小；没有它不得卸载 | [Recording installed projects](https://packaging.python.org/en/latest/specifications/recording-installed-packages/) |
| Chromium 用户数据目录的位置 | [User Data Directory](https://chromium.googlesource.com/chromium/src/+/HEAD/docs/user_data_dir.md) |
| 进度条的消息：`PBM_SETRANGE32`、`PBM_SETPOS`、`PBM_SETSTATE` | [Progress Bar Control Reference](https://learn.microsoft.com/en-us/windows/win32/controls/progress-bar-control-reference) |
| `ms-settings:appsfeatures` 打开「已安装的应用」 | [Launch Windows Settings](https://learn.microsoft.com/en-us/windows/apps/develop/launch/launch-settings) |

Microsoft 没有文档说明 Edge 与 Chrome 扩展在用户数据目录里的结构和 `location` 的取值；这两处按 Chromium 源码和本机实测处理，见 R-304。

## 附录 B：新增的 JSON 字段

快照（`inventory --out`）的每一项多出这些可选字段；旧快照没有它们，读入时取缺省值。

```json
{
  "name": "typescript", "sources": ["NpmGlobal"], "category": "nodepkg",
  "installDate": "2026-04-15", "installDateSource": "folder",
  "description": "TypeScript is a language for application scale JavaScript\n命令行工具: tsc, tsserver",
  "componentId": "typescript", "sizeBytes": 70000000, "sizeSource": "Measured"
}
```

- `installDateSource` 取 `registered`、`package`、`folder`、`registryKey`、`none`。
- `sources` 多出 `VscodeExt`、`NpmGlobal`、`PnpmGlobal`、`YarnGlobal`、`BunGlobal`、`PythonPkg`、`UvTool`、`BrowserExt`。
- 程序的条目带 `keyWriteDate`（登记信息最后写入的日期）；VS Code 扩展和浏览器扩展带 `componentId`。
- `uninstall.method` 多出 `npm`、`vscode`。
- 汇总多出 `components`（项数）和 `componentBytes`（体积）。
