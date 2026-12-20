---
name: minisys-cleanup
description: 用 MiniSys CLI 做磁盘清理与软件盘点。清理：扫描 → AI 评估 → 受控永久删除；盘点：已安装软件清单、分类、报表，以及换电脑时新旧电脑软件逐项核对；v2.31 起也列出运行时安装的包与扩展（npm 等全局包、pip 包、VS Code 扩展、浏览器扩展），安装日期带来源。当用户要求清理磁盘、清理 C 盘、释放空间、删除垃圾/临时/缓存文件、清理开发缓存（npm/pip/Maven 等）、找大文件或重复文件；或要列出/导出本机装了哪些软件、出软件清单或分类报表、换电脑、迁移到新电脑、核对新旧电脑软件差异、问"新电脑上软件装齐了没"、看装了哪些全局 npm 包 / pip 包 / VS Code 或浏览器扩展；或要卸载软件、批量卸载、清理不用的软件、全局包或扩展、问某个软件能不能卸 / 卸载要注意什么（用 inventory 的参考信息给建议并指出风险；卸载本身在 MiniSys 界面里逐项确认，CLI 不执行卸载）；或提到 MiniSys、磁盘又满了时使用——即使用户没有明说"清理"或"清单"二字。
---

# MiniSys 磁盘清理与软件盘点（CLI 中间件）

本机装有 MiniSys（磁盘清理中间件）。你的职责是**评估哪些可删**；
**执行与安全闸归 CLI**——所有删除不可逆，且只删除"扫描缓存中出现过、
磁盘上未变化、不在系统保护名单"的路径。绝不要用 rm/del/PowerShell 绕过
CLI 直接删文件：CLI 路径有逐项复验、重复文件保护、审计日志，绕过等于
放弃全部防线。

可执行文件（canonical）：`C:\tjf\github\MiniSys\build\Latest\MiniSys.exe`
（下文简称 `minisys`；若不存在，向用户说明需先构建仓库）。CLI 输出为
UTF-8，建议重定向到文件再读。完整契约：仓库 `docs/AI-INTERFACE.md`。

本 skill 有三件事：**清理**（会删文件，走下面的七步回路）、**软件盘点 /
换电脑核对**（只读，见「软件盘点与换电脑核对」一节）和**卸载建议**（只读：
用清单里的参考信息给建议、指出风险；卸载本身在 MiniSys 界面里逐项确认）。
先分清用户要哪一件。

## 标准回路（每次清理都走完整七步）

```powershell
# 1) 现状
minisys status
# 2) 刷新缓存（全部五页，含软件清单；或 --tab junk|largefiles|apps|foldertree|software 单页）
minisys scan
#    定向查找也可进缓存（支持 folder:/file:/ext: 过滤词与通配符）：
minisys search "ext:iso" --path
```

3) **评估**：读 `%LOCALAPPDATA%\MiniSys\ai\results-*.jsonl`（每行一个
JSON：`path`/`sizeBytes`/`risk`/`recommended`/`ruleId`/`groupKey`）。
   - 优先选 `risk=safe` 且 `recommended=true` 的可再生缓存；
   - `risk=cautious`（含 Maven/NuGet/Gradle/Cargo 仓库——可能含本地私有
     构件）必须单独列表让用户逐类确认；
   - `risk=info` 或 `strategy=delegate` 一律不进请求（系统组件走系统命令，
     由用户在 GUI 决定）。`results-software.jsonl`（软件清单）整份都是
     `risk=info`：它的 `path` 是软件的安装目录，不是可删的东西，CLI 也会
     拒绝；
   - `groupKey` 非空的是同哈希重复组：即使整组可删，也**保留 mtime 最新的
     一份不写进请求**（工具也会强制保留，主动遵守省得裁决被扣）。

4) **写请求文件**（UTF-8 文本，一行一个路径，只写缓存里存在的路径，
   `#` 注释）：

```
# C:\Users\x\AppData\Local\Temp\setup123
```

5) **演练**（绝不跳过）：

```powershell
minisys delete C:\path\to\request.txt --dry-run
```

6) **核对报告** `%LOCALAPPDATA%\MiniSys\ai\ai-delete-report.jsonl`：
   - `SKIPPED_CHANGED` → 文件在扫描后被改过，重新 `scan` 再评，不要硬塞；
   - `SKIPPED_NOT_IN_CACHE` / `SKIPPED_PROTECTED` → 正常防线，向用户说明；
   - `FAILED` → 多为文件占用，告知用户关闭相关程序后重试；
   - 有非预期裁决时回到第 3 步，不要带着疑问执行。

7) **输出审核报表，等用户选择后执行**（2026-11-14 修订——**不再直接删除**）：
   **所有类别（包括 risk=safe）一律先生成编号报表让用户勾选**，用户明确
   列出要删的编号后才写 request 文件 → dry-run → 核对报告 → 执行 → status。
   原因：不是所有 AI 智能体都有同等安全机制，"工具侧安全闸 + 用户人工
   确认"双保险缺一不可。

   报表格式（2026-11-14 起 = **HTML**，写到桌面 `%USERPROFILE%\Desktop\*.html`
   并在对话中给摘要）：
   - 生成：`python -I scripts/report_html.py --title "..." --out "桌面\xxx.html"
     --audit <audit.tsv>`（支持 deep_dir_audit / build_tree_audit 的原生 TSV，
     自动按 type 分组；自定义分组把首列改成组标签即可）
   - 每行：**勾选框 + 大小 + 文件数 + 最后修改 + 风险评估 + `file:///` 链接
     （点击直接在资源管理器打开对应文件夹/文件）**
   - 风险模型（🟢低/🟡中/🔴高，report_html.py `risk_for`）：.vs/ipch/obj=
     低（自动重建）；coverage=中（需重跑测试）；vcpkg buildtrees 大于
     100MB=中（重编第三方库）；Release 配置近 30 天且大于 50MB=中（可能
     含交付二进制）；大于 500MB=中（重建耗时）；14 天内活跃=高（打断开发）。
     风险只做参考，删除与否以用户勾选为准。
   - 分组「全选/全不选」、已选项数与体积实时合计、**「导出删除请求文件」
     按钮**——用户勾选后导出 request .txt，交给 AI 走 dry-run + 执行
   - [SYS] 系统保护区灰色不可选；npm 依赖路径已被 audit 脚本排除
   - 无 HTML 环境时退化为 Markdown 编号表；用户没点名的项绝不动

```powershell
minisys delete C:\path\to\request.txt --dry-run
minisys delete C:\path\to\request.txt
minisys status
```

## 默认全盘流程（2026-11-14 修订版）

用户说"清理/扫描/深挖垃圾"时：
`status → scan（全部页）→ 评估 → 生成编号审核报表 → 停下等用户选择 →
按选择 dry-run + 执行 → status 复核 → 表格汇报`。
**任何情况下都不跳过用户确认直接删除——包括 safe 级、包括用户说过
"直接删"的历史授权（以本条最新修订为准）。**

## 缓存外路径的删除通道（2026-11-14 审计修订，唯一合法方式）

构建树等路径不在 MiniSys CLI 扫描缓存里，CLI 会拒删（NOT_IN_CACHE）。
**禁止再用裸 python/rmtree/PowerShell 直接删**（无复验无审计无产物闸，
  npm debug 包误删事故即发生于此）。一律走：
```
python -I scripts/safe_delete.py --audit <audit.tsv> --request <req.txt>   # dry-run
python -I scripts/safe_delete.py --audit <audit.tsv> --request <req.txt> --execute
```
它强制：①路径必须出自指定 audit 清单（防幻觉）②目录含产物→拒绝
③npm/系统保护区→拒绝 ④只读属性自动清、锁定项记 FAILED 不硬杀
⑤逐项裁决写 `%LOCALAPPDATA%\MiniSys\ai\manual-deletes.jsonl` 审计日志。
HTML 报表导出的 request 同样适用此通道。

## MiniSys 缓存之外的清理（同样只删可再生内容）

- **构建产物 debug/build/target/out 目录**：用本 skill 自带脚本
  `scripts/deep_dir_audit.py`（单遍全盘走查，输出 体积/文件数/最后活动时间/
  [SYS]/[MIXED-含产物] 标记 的审核清单）分级：>90 天未动为候选，30 天内
  默认保留（在调试）。**[MIXED-含产物] 行（目录里有 exe/dll/lib）在报表中
  禁选——整目录删会连带产物；这类目录改用 build_tree_audit 区分中间产物
  与产物后逐文件处理。**
  **铁律：node_modules / .pnpm / npm-cache / yarn 缓存路径下名为 debug 的
  目录 = npm 的 debug 日志库（依赖本体，42KB 级 .js），不是构建目录——
  脚本已自动排除；任何人工审核也必须排除（2026-11-13 曾因此误删 85 个并
  花同样精力修复）。工具自带目录（Ghidra\Debug 等）同理保留。**
- **VS/CMake 构建树**：`scripts/build_tree_audit.py` v4（识别 ①含
  CMakeCache.txt 的 CMake 树 ②x64/x86/Win32 等平台目录且父有
  .sln/.vcxproj ③.vs/ipch/obj）。**白名单制（2026-11-14 审计修订）**：
  只有白名单内的中间产物可删——纯中间目录（CMakeFiles/.vs/ipch/obj/*.dir
  且扫描确认零产物）+ 中间文件扩展名（.obj/.o/.pch/.ipch/.ilk/.idb/
  .iobj/.ipdb/.res/.tlog/.ninja 等）+ CMakeCache.txt；**其余一切默认保留**
  （未知扩展名、随 exe 发布的字体/配置/资源、.pdb/.exp/.map 等符号——
  历史版本曾把"非产物扩展名"当中间产物，assets 字体进过可删清单，已修）。
  产物(.exe/.dll/.lib/...)单列 product 行永不入清单。
  **已知缺口**：工程标记在祖辈目录的 MSBuild 形态（`工程\x64\Release` 而
  .sln 在上一级）会漏检——审核时对用户点名的路径单独核查。
- **缓存体积速查**：`scripts/cache_sizes.py`（只读，列出全部已知缓存位置
  的大小，含"勿删"项供对照）。
- **包管理器缓存用官方命令**：`npm cache clean --force`、
  `yarn cache clean`、`dotnet nuget locals all --clear`、`pip cache purge`、
  `pnpm store prune`。
- **VS Code 缓存**（`%APPDATA%\Code` 下 Cache/CachedData/CachedExtensionVSIXs/
  Crashpad/GPUCache，以及扩展目录孤儿）：官方口径可再生，可删；扩展本体
  用 `code --uninstall-extension`，注册表没有的孤儿目录才直接删。
- **NVIDIA DXCache/GLCache、CrashDumps、Chrome 各 Profile 的
  Cache/Code Cache/GPUCache/Service Worker**：可再生，可删。
- **禁止**：VS 安装包缓存（`ProgramData\Microsoft\VisualStudio\Packages`）、
  `C:\Windows\Installer`、注册表、`~/.cargo` 本体——官方明确不可删。

## 软件盘点与换电脑核对（v2.29 只读；v2.30 加卸载参考信息；v2.31 加包与扩展、日期来源）

两个命令：`inventory`（本机装了什么）和 `compare`（新旧电脑差什么）。
它们只读注册表、软件包列表和各包管理器的登记文件、写报表文件，不删任何东西、
不写共享缓存，所以 GUI 开着也能跑。报表是自包含的单个 HTML，拷到没装 MiniSys
的电脑上也能直接打开。v2.30 起 `inventory` 每一项还带卸载方式和参考信息，用法见 C。

### A. 用户要看本机装了哪些软件 / 要一份清单或报表

```powershell
minisys inventory                      # 清单 JSON + 分析报表 HTML，默认写到桌面
minisys inventory --out 清单.json --html 报表.html --open   # 指定路径并打开报表
minisys inventory --all                # 连隐藏组件（SystemComponent）一起列
minisys inventory --no-components      # 只要程序和商店应用，不要包与扩展
```

- 读输出的「共 N 项 / 体积（程序 P，包与扩展 C；注册表 x，商店应用 y，未分类 z）」
  一行给摘要。**数软件用「程序 P」**：「共 N 项」把包与扩展也算进去了。要分类明细
  就读 JSON 的 `summary.byCategory` 和 `entries[]`。
- **「包与扩展」是运行时安装的东西**（v2.31）：VS Code 扩展、npm / pnpm / yarn / bun
  的全局包、Python 包、Chrome / Edge 的扩展。它们没有安装程序，是读各自管理器的
  登记文件得来的。判断一项是不是：`sources` 里有 `VscodeExt`、`NpmGlobal`、
  `PnpmGlobal`、`YarnGlobal`、`BunGlobal`、`PythonPkg`、`UvTool`、`BrowserExt` 之一，
  或 `category` 是 `vscodeext` / `nodepkg` / `pypkg` / `browserext`。Python 包很多是
  别的包带进来的依赖，不要当成"用户装的软件"逐个汇报——按分类给个数，用户问起再列。
- **安装日期带「≈」的是参考值**：厂商没登记 `InstallDate` 时，取安装目录的创建时间
  或注册表项最后写入的时间（后者可能是最近一次更新的日期）。`installDateSource`
  写明来源：`registered` / `package` 准确，`folder` / `registryKey` 是参考，`none`
  表示没有日期。回答"什么时候装的"要带上这个限定。
- 未分类的条目（`category = "other"`）在对话里列出来，告诉用户可以在
  MiniSys 界面「软件清单」页右键「归类为」，分类会记在
  `%LOCALAPPDATA%\MiniSys\software-categories.json`，以后每次扫描都生效。
- 体积带「估算」口径：注册表 `EstimatedSize` 是安装器自报的，Python 包是安装记录
  `RECORD` 的合计（不含 `.pyc`），报表里用 `≈` 标出。

### B. 用户要换电脑 / 核对新旧电脑的软件

```powershell
# ① 旧电脑上（或现在这台）：出清单——这个 JSON 就是要带走的文件
minisys inventory
#    → 桌面 MiniSys-清单-<主机名>-<时间>.json（连同 MiniSys.exe 一起拷走）

# ② 新电脑上：拿旧清单和本机比
minisys compare "MiniSys-清单-OLD-PC-20261218-090000.json"
#    → 桌面 MiniSys-迁移核对-<旧主机名>-to-<新主机名>-<时间>.html
#    → 控制台同时列出缺失项；退出码 2 表示还有缺失（这是结果，不是出错）

# ③ 装完软件后再跑一次 ②，缺失应归零（退出码 0）
```

两边都是文件也行：`minisys compare 旧.json 新.json`；要机器可读就加
`--json 结果.json`；`--include-inbox` / `--include-updates` 把系统自带应用
和更新补丁也纳入核对（默认跳过，它们不是用户的活）。

新电脑的前提：`MiniSys.exe` 免安装，但它动态链接 VC++ 运行库。全新系统
报「找不到 VCRUNTIME140.dll」时，先装微软 VC++ 运行库（x64）——官方永久
链接 `https://aka.ms/vc14/vc_redist.x64.exe`。不要去第三方下载站找 DLL。

`compare` 的结果怎么读、怎么汇报（报表已由 CLI 生成，不必再用
`report_html.py` 重做）：

| status | 含义 | 汇报时的处理 |
|---|---|---|
| `MISSING` | 旧机有、新机没有 | **要装**。逐项列出：名称、分类、旧机版本 |
| `PARTIAL` | 新机少了其中某个版本 | **按 note 补装** |
| `VERSION` | 版本不同；`noteWarn=true` 的要看一眼（新机更旧 / 写法不同 / 没登记版本号） | 列 `noteWarn=true` 的，其余给个数 |
| `EXTRA` | 新机多出来的 | 一般是新机预装，给个数即可 |
| `MATCHED` / `SKIPPED` | 一致 / 不参与核对 | 给个数 |

- 行数多时对话里只列 `MISSING` + `PARTIAL`（最多 30 行），其余给汇总表
  （一致 / 版本不同 / 部分缺失 / 缺失 / 新增 / 不参与核对 各多少项），并
  给报表路径——用户要能离开对话慢慢核对。
- note 里写「Junction，实际在 …」的缺失项要单独提醒：软件重装后数据不会
  自己回来，旧机的那个目录要单独拷。
- 用户想批量装回去时，可以按缺失清单给出 `winget install` 建议逐项确认；
  `winget export` / `winget import` 是互补手段（它只认自己的软件源，
  MiniSys 核对的是注册表里实际登记了什么）。**装软件属于改动系统的操作，
  先列出要装的清单，等用户确认，不要自行执行安装命令。**
- 有一对「缺失 + 新增」名称几乎一样时，多半是同一软件两台电脑的登记名
  写法不同，按同一个软件处理并在汇报里说明。
- 旧机清单里的包与扩展也参与核对（v2.31）：新机没有的列为 `MISSING`。汇报时按
  `category` 把它们和程序分成两组——程序给 `winget` 建议，包与扩展给各自管理器的
  命令（`npm i -g <包>`、`code --install-extension <id>`、`pip install <包>`），它们
  通常要用装它们的那个工具装回。用户只想核对软件时，让旧机用
  `inventory --no-components` 重新导出。

### C. 用户要卸载软件 / 问某个软件能不能卸（v2.30；v2.31 加包与扩展）

**CLI 没有 `uninstall`，`delete` 也不接受软件清单。** 卸载只能在 MiniSys 界面的
「软件清单」页做（「卸载…」按钮或右键「卸载…」），因为每一项都要用户确认。
不要替用户运行厂商的卸载命令、`msiexec /x` 或 `winget uninstall`：卸载会动文件、
服务和注册表，少了逐项确认这一步就没有回头路。

你能做的是把建议给准：

```powershell
minisys inventory --out 清单.json --html 报表.html   # 指定路径；不给就默认写到桌面
```

读 `entries[]` 每一项的三个字段：

| 字段 | 怎么读 |
|---|---|
| `uninstall.method` | `msi`（Windows Installer）、`inno`（Inno Setup）、`quiet`（厂商登记了静默命令）可以静默卸载；`store` 是商店应用，卸载会连带删除它的应用数据；`vendor` 只能显示它自己的卸载界面；`npm`（npm 全局包）和 `vscode`（VS Code 扩展）由 MiniSys 在界面里执行 `npm uninstall -g` / `code --uninstall-extension`，没有界面；`none` 是没有登记卸载命令（去系统设置），或是 MiniSys 不代为卸载的包——pip、uv、pnpm、yarn、bun 的包和浏览器扩展，命令在界面「软件详情」的「不可卸载」一行里 |
| `hints[]` | 先看有没有「建议保留（运行库 / 驱动 / 安全软件 / 系统自带 / 更新）」或「不可卸载」——有的不要建议卸载；「运行中 N」「服务 N」「服务/驱动 N」「开机自启」「需管理员」是卸载前要提醒的事 |
| `installedDays` | 装了多少天；`-1` 表示未知 |

汇报时分三组：**建议保留**（附原因）、**可以卸**（附提醒：正在运行 / 有服务 /
需管理员 / 应用数据会被删）、**不可卸载**（附原因）。然后告诉用户怎么操作：
在「软件清单」页筛选出要卸的软件，点「卸载…」；对话框会列出每一项将执行的确切命令，
「建议保留」的默认不勾选，确认后逐项调用软件自己的卸载程序。卸载完成后页面自动
重新扫描，再跑一次 `inventory` 就能核对结果。

- 刚打开 MiniSys、页面还是上次留下的清单时，右键「卸载…」也能用：它自动重新读取，
  读完后直接弹出所选行的确认。
- 勾选「静默卸载」后对话框有一条进度条（每项一段）。它按时间推进，不是卸载程序的
  真实进度——卸载程序不报告进度。
- **不要替用户执行 `pip uninstall`**：MiniSys 不核对包之间的依赖，卸掉一个可能弄坏
  依赖它的包。用户要清理 Python 包时，先说明这一点，把命令（界面「软件详情」里有）
  交给用户自己执行。

## 退出码与常见情况

| 码 | 含义 | 处理 |
|---|---|---|
| 1 | 用法或文件错误（v2.29 起打错参数、`compare` 没给清单也算，不再返回 0） | 读 help 输出，修正参数；**不要当成成功**。只有明确执行 `help` 才返回 0 |
| 2 | `delete`：有 FAILED；`compare`：有缺失或部分缺失 | delete 读报告逐项解释，别整体重试；compare 是正常结果，按报表列出待装软件 |
| 3 | GUI 实例正在运行（scan / search / delete） | 让用户关掉，或 scan/search 加 `-takeover` 自动接管；`inventory` / `compare` 不受影响 |
| 4 | 缓存为空 | 先 `minisys scan` |

## 汇报与报表纪律

- 评估/审核结果**必须落成文件**（桌面 `*.html` 报表；无 HTML 环境退化
  为 `*.md`）并在对话中给摘要——用户要能离开对话慢慢看。
  `inventory` / `compare` 的报表由 CLI 直接写到桌面，给路径即可。
- 灰色禁选行 = 系统保护区 / 产物 / 含产物整目录；这些行连"用户点名"
  也应先解释风险再由用户坚持。
- 报表编号在用户确认前保持稳定（不要中途重新排序换号）。
- 执行后逐项汇报裁决（DELETED/SKIPPED_*），失败项解释原因，不重试被锁
  文件、不硬杀进程。

## 汇报格式

执行后用表格汇报：路径 | 大小 | risk | 裁决（DELETED/SKIPPED_*），末行给
总量（"共释放 X，跳过 Y"）。评估阶段给分类汇总（"安全缓存 A GB /
需确认 B GB"），不要贴上千行原始 JSON。软件盘点和迁移核对用「状态 |
数量」汇总表加缺失清单，不要贴整个 JSON。
