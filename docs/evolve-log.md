# MiniSys 自迭代演进日志(/evolve 语义,主审直跑)

## Round 1 — 2026-10-07(v2.13b)

**触发**:用户目标"全视觉自动 review 所有功能,并自动修复所有功能"。

**约束适配**:应用未运行(无活跃窗口,且约定不代启提权实例);子代理配额
未重置(10-08 00:33)→ 本轮为**代码侧全功能系统评审 + 修复**,视觉部分
交付可复用工具(见下),待应用运行时补一轮纯视觉评审。

### 评审方法

全功能清单逐项走查(v2.0 安全链 → v2.13a 并行遍历):垃圾清理(规则/
回收站/开发缓存/增量发现)、文件搜索(多卷索引/过滤词/快速筛选/会话恢复/
空闲维护)、大文件/去重、应用迁移、文件夹分析(下钻)、操作历史(批量撤销/
清空隔离区)、执行链(GuardRails/TOCTOU/委派白名单)、命令面板、设置持久化、
空闲倒计时、WM_ACTIVATE 校验、结果缓存与删除传播、进度系统(任务代数)。

### 发现并修复(3 项,全部本轮落地)

| # | 缺陷 | 后果 | 修复 |
|---|---|---|---|
| V1 | 命令面板"确定/取消"按钮无响应(WndProc 未处理 IDOK/IDCANCEL 的 BN_CLICKED;编辑框控件号恰为 1=IDOK,需按通知码区分) | 点按钮无效,只能 Enter/Esc | CommandPalette.cpp 补 WM_COMMAND 分支 |
| V2 | 空闲维护重遍历的进度文字不上屏(RefreshWalk 回调只 SetProgress 未 Post) | 多分钟重扫期间状态栏不刷新 | 回调补 Post(WM_APP_SCAN_PROGRESS) |
| V3 | 重遍历被取消后 valid_ 仍为 true 但 nodes_ 已清空 → 空索引服务搜索且不自愈 | 搜索永久空结果 | 取消路径显式失效(valid_=false),下次进搜索页从磁盘缓存秒级重建 |

### 评审确认无问题(抽样记录)

- WalkBuild 并行队列的正确性(appendMu/frn 分配/终局条件)
- 会话恢复 + walk 缓存组合:重启秒开、自动保鲜
- 多卷搜索合并预算、ValidVolumes 快照线程安全
- ApplyDeadPaths 非活动页静默清剪 + VERIFY_DONE 按发起页应用
- RootsDlg 模态(Enter/Esc/浏览追加/无效行丢弃)

### 视觉评审工具(交付)

`tools/screenshot.ps1` — 被动 PrintWindow 截取运行中的 MiniSys 窗口
(PW_RENDERFULLCONTENT,不抢焦点、不注入输入)。用法与轮询模式见脚本头。
视觉评审轮:应用打开 → `-Loop 15` 轮询 → 截图逐张多模态评审 → 发现项
按本轮流程修复。

---

## Round 2 — 2026-10-07 晚(v2.13c):真正的视觉评审轮

**执行**:应用新增 `-tour` 自动巡页(每 4 秒自切六页——不向提权窗口注入
输入,绕开 UIPI 限制)→ Start-Process -Verb RunAs 提权启动(用户点 UAC)
→ `screenshot.ps1` 屏幕裁剪采集(实测:PrintWindow 对提权窗口返回黑帧;
FindWindowW 需 CharSet.Unicode,主窗口句柄以进程 MainWindowHandle 为准)
→ 逐页多模态评审。

### 发现并修复(3 项,提交 5e35f37)

| # | 发现 | 修复 |
|---|---|---|
| V-R1 | **"修改时间"列从未显示**(v2.10 的第 6 列只 SET 不 INSERT,ListView 创建时仅 5 列)——两轮截图均 5 列证实 | SetListColumns 补 INSERT/DELETE 逻辑 |
| V-R5 | **测试污染真实用户数据**:SessionService 扫描测试把条目写进用户 `%LOCALAPPDATA%` 的 results-*.json,会话恢复显示幽灵行("j/123B") | gtest main 全局重定向缓存目录 |
| V-R6 | 状态栏 pane2 跨页残留("匹配 0 项(索引共…)"出现在垃圾/大文件/文件夹页) | 切页时重置进度文案为"就绪" |

### 活体确认(重大)

并行 walk 索引建成:**2,831,802 项**(状态栏实测)——多卷搜索有真数据了。

### 观察项(未修,下轮复核)

- V-R8 标签页选中态高亮是否足够可辨(截图判读存疑)
- V-R10 "扫描"按钮图标+文字贴左、右侧留白(布局观感)
- V-R11 复选框全空 vs 执行按钮"23 项·3.80GB"——疑为视觉模型识别不出
  LVS 勾选态(重复文件预选副本),待人工确认
- V-R9 空态列表区无占位提示

### 局限

- 用户正在使用机器(HackRFTool 置顶遮挡)→ 文件搜索页截图未采到,
  下轮补;屏幕裁剪法依赖窗口未被完全遮挡


## 2026-10-29 r7 全量评审 + v2.24 实施（build 118）

- 7 路子代理并行评审（01 跳过：无新 dump），主审逐条复核后当轮实施全部 P0 + 主要 P1。
- 用户投诉「清空隔离区后列表未清空」根因链四路证实：尾点名 `tdot.`（10-06 评审代理遗留）→ `fs::remove_all` 连坐失败 → 零标记 → 标签/预检/用量三处撒谎。v2.24：`RemoveAllLongPath`（\?\ 逐项）+ 磁盘实况对账 + 单一 IsReleased 事实源 + 灰显 + 审计行。
- 同类低级错误一并修复：Ctrl+K 加速表计数（v2.22 回归）、folder:debug 四个内置预设恒 0 命中（v2.6 起）、重建索引永不落盘（force 分支绕过落盘）、测试套件 49 行幽灵记录写入真实历史。
- UI 层测试零的突破：Presenters 无头直测（NULL HWND），99 → 115 用例，Debug+Release 全绿。
- 用户数据清理（已备份）：49+1 行测试记录、tdot.、隔离区根归零。
- 详见 docs/REVIEW_2026-10-29-r7.md。

## Round 3 — 2026-11-13(v2.25):切换永久删除 + 设置菜单

**触发**:用户 review 请求(docs/REVIEW_2026-11-13-irreversible-delete.md)——
执行推荐可删内容时直接永久删除并清空回收站,不做任何暂存;但删除前必须
保证风险提示与"评估可删=安全"成立。随后追加:做一个系统级设置菜单,
所有操作可从中选择范围(按检测到的磁盘勾选,默认全盘)。

### 安全缺口修复(先于策略切换合入,对旧隔离模式同样是修复)

| # | 缺口 | 修复 |
|---|---|---|
| F1 | 重复文件组可被整组勾选删除(全选/反选可达),同哈希唯一副本消失 | PlanBuilder::HeldBackDupMembers:整组选中时自动扣留最新一份;确认框显示"重复文件保护"行 |
| F2 | Maven/NuGet/Gradle/Cargo 仓库 Safe+预选,但含 mvn install 本地私有构件 | 降为 Cautious + 不预选(内置表与 rules.json 同步);npm/pip 保持 Safe |
| F3 | %TEMP%/%SystemRoot%\Temp 整目录项 + age=0:误删正在解压的安装器;目录本体消失 | 改 Children + minAgeDays=1(只列 ≥1 天的子项,根目录永不出现在清单) |
| F4 | Safe 项跳过 mtime 复验(05-T-B5),目录内容扫描后变更也照删 | GuardRails::Validate 增加 irreversible 参数,永久删除路径恢复 mtime 检查,变化即跳过并提示重扫 |

### 永久删除切换(REVIEW §2)

- 新增 PermanentDeleteOp(\\?\ 前缀枚举删除,复用 RemoveAllLongPath:毒名/只读/
  长路径/不跟随 junction 均已实证);执行前复查存在/reparse/保护路径(r7-B5 同款)
- RunPlan 非 Apps 页从 QuarantineOp → PermanentDeleteOp,freedBytes 直接记账
- 旧隔离兼容:QUARANTINE 记录仍可撤销,「清空隔离区」保留为 legacy 入口(F10)
- 回收站保持独立行/独立确认,文案明示"含您手动删除放入的文件"(F7)
- OpType::PermanentDelete 进历史标签(不可逆),撤销预检归入 notReversible

### 设置菜单(v2.25 用户需求)

- core/Scope:全局扫描范围(默认全部固定磁盘);Settings 增加 scopeDrives/
  scopePaths(旧 devCacheRoots/largeFilesDrives 自动迁移合并)
- ui/SettingsDialog:按检测到的固定磁盘生成勾选框(默认全选)+ 额外文件夹/
  文件列表 + 六个操作直达按钮;设置按钮位于"关于"左侧,命令面板同步入口
- 接线:文件搜索索引/大文件/文件夹分析/开发缓存/搜索命中过滤全部走 Scope;
  大文件页磁盘编辑框移除;范围外磁盘的既有索引启动/改范围时失效
- 测试:PermanentDeleteOpTests(7)/ScopeTests(4)/PlanBuilder 重复组(3)/
  GuardRails irreversible(1)/JunkRules 降级断言(1);测试 main 增加
  OperationLog 默认重定向(r7 测试草案 #9)。131 项全部通过。

## Round 4 — 2026-11-13 晚(v2.26):AI 中间件接口

**触发**:用户需求——所有扫描/搜索/分析结果落成文本缓存供 AI 读取评估;
AI 依据缓存路径直接清理;工具定位为全盘扫描替代品/中间件,删除评估与风险交给 AI。

### 交付

- core/AiCache:每个结果页镜像为 %LOCALAPPDATA%\MiniSysi
esults-<tab>.jsonl
  (UTF-8 JSONL,首行 _meta 头;行含 path/sizeBytes/risk/recommended/ruleId/
  groupKey/lastWriteFiletime 等;mtime 与 scannedAtFiletime 以字符串存 u64,
  规避 Json double 对 1.3e17 级 FILETIME 的精度截断)。发布点:扫描完成/搜索
  完成/会话恢复/执行后/失效行清理后。
- core/AiDelete + 无头 CLI:
  - MiniSys.exe -ai-scan:无 UI 跑完四页扫描后退出(GUI 运行时拒绝,退出码 3);
  - MiniSys.exe -ai-delete <request> [-dry-run]:裸路径或 JSON 行请求;
    每条路径过完整安全闸(缓存成员资格/保护路径/reparse/大小+mtime 复验/
    重复组整组保留最新),幸存者走 PermanentDeleteOp 永久删除并审计;
    逐项裁决写 aii-delete-report.jsonl。
- docs/AI-INTERFACE.md:AI 侧契约(格式/退出码/安全闸/建议工作流)。
- 测试:AiCacheTests(5)/AiDeleteTests(5),共 141 项全部通过。修复过程中
  消灭一个自伤 bug:PublishAi 曾在 resultsMu_ 已持锁区域内再次加锁(std::mutex
  同线程双重加锁 UB,CacheTrust 测试当场翻车),改为锁外发布。

### 设计立场

评估决策归 AI,安全闸不可协商——工具永远只删"缓存里出现过、磁盘未变、
不在保护名单、非链接"的路径;重复组无论谁来请求都保留最新一份。

## Round 5 — 2026-11-13 深夜(v2.27):完整命令行 CLI

**触发**:用户"增加cli命令行执行"。v2.26 只有 -ai-scan/-ai-delete 两个旗标;
本轮把无头入口扩展成完整命令面,GUI 能做的(扫描/搜索/删除/查看)全部 CLI 可达。

### 交付

- core/Cli:纯解析模块(命令词 scan/search/delete/status/help + --tab/--path/
  --dry-run/--query/-takeover 选项;旧旗标作别名;错误用法映射到 Help 而不是
  静默全盘扫描),9 组单元测试。
- main.cpp 分发器重构:scan 支持 --tab 单页;search 走卷索引(缺失时先构建,
  Scope 范围感知,命中写 results-search.jsonl);status 汇总范围/各页缓存行数
  与时间/磁盘剩余(AiCache::StatusText);scan/search 支持 -takeover 自动接管。
- docs/AI-INTERFACE.md §2/§5 改写为命令行参考与新工作流。
- 实测:status/scan --tab junk/search "ext:pdb" 全链路通过。

## Round 6 — 2026-11-14 下午(v2.28):双线合并(远端 497dd06 × 本地 v2.27a)

**背景**:发现远端 master 存在另一条 10-30 推送的开发线(扫描盘选择器/·git 保护/
双重确认/布局自检,-hidden 1462 行),与本地 v2.25-v2.27a(永久删除/AI 中间件/CLI/
设置菜单)在同批文件分叉。先把本地 4 提交推到备份分支 ai-middleware-v2.27,再合并。

### 合并要点(10 文件冲突,全部语义解决)

- **扫描盘统一**:远端"扫描盘 ▾"弹窗选择器(TabPresenter::ScanDrives 内存态 +
  settings.scanDrives)与本地"设置"对话框(scopeDrives+额外路径)双 UI 共存;
  SaveSettings 两键同写,读取统一走 Scope(scopeDrives→scanDrives→legacy),
  OnSettings 先同步内存态再保存,两个入口永不分叉。
- **OnExecute 双保护叠加**:F1 重复组扣留(v2.25)+ DropSameDrive 同盘迁移排除(v2.26)
  + IsGuarded 仓库数据二次确认(v2.26)+ 永久删除恒警示(v2.25)。
- **main.cpp**:-selftest 自检(独立互斥体)并入 CLI 分发器之后。
- **文案融合**:大文件/文件夹分析描述同时含范围指引与 .git 保护提示。
- 版本统一 v2.28;largeFilesDrives 键收编(scanDrives 内部兼容旧键)。

### 验证

- 构建 Release x64 通过;**167 项测试 165 通过 + 2 跳过**(跳过=需第二块物理盘)。
- `-selftest` 布局自检 exit 0;CLI status 正常(v2.28 build 141)。
- 提交合并至 master 并推送;备份分支 ai-middleware-v2.27 保留。

---

## Round 7 — 2026-12-20(v2.29):软件清单看板 + 换电脑迁移核对

**触发**:用户"①扫描系统已安装软件并显示一个看板,记录详细分析结果,可以分类;
②打算换一台新电脑,要导出报表逐项核对新旧电脑的差异。设计、原型图、开发全部做,
并同步到 skill"。

### 交付

- **设计与原型**:`docs/DESIGN-v2.29-software-inventory.md`(RFC,官方依据见附录 A,
  tech-doc 校检 0 错误)及其 HTML;`docs/prototype/` 下的清单页可点击原型、迁移核对
  报表样例、单机分析报表样例。
- **core**:`SoftwareInventory`(3 个 Uninstall 注册表根 + `PackageManager.FindPackagesForUser("")`;
  身份键 `matchKey`;关键词规则分类 + 用户覆盖文件;快照 JSON 读写)、`SoftwareCompare`
  (缺失 / 部分缺失 / 版本不同 / 新增 / 一致 / 不参与核对)、`ReportHtml`(自包含 HTML;
  模板分 3 个 `.inc` 拼接,绕过 MSVC 单个字符串 16 KB 上限)、`SoftwareScanner`;
  `platform/AppxPackages`(唯一用 C++/WinRT 的编译单元,单独按 C++20 编译)。
- **界面**:第 7 个标签页「软件清单」,排在「应用迁移」之后——4 个指标 + 分类条形图的
  看板、文本筛选与分类筛选、右键「归类为」、导出清单 / 报表 / 迁移对比三个按钮。
  页面只读靠构造保证:`SoftwarePresenter` 不继承 `ListTabPresenter`,行是 `InfoOnly`,
  `OnExecute` 与 `AiDelete` 都拒绝。`TabId` 的数值与标签栏顺序从此分开。
- **CLI**:`inventory` 与 `compare`;`scan` 默认多扫一页并镜像 `results-software.jsonl`;
  `status` 多一行软件清单。`docs/AI-INTERFACE.md` 新增 §6。
- **skill**:`minisys-cleanup` 新增「软件盘点与换电脑核对」一节和触发词,已同步到用户级副本。

### 发现并修复

写测试和真机实跑抓到的缺陷(都不在既有功能里):

| # | 缺陷 | 后果 | 怎么发现的 |
|---|---|---|---|
| T1 | `update` 不算版本词 | 「Java 8 Update 391」与「411」是两个产品,报告成缺失 + 新增 | 规范化测试 |
| T2 | 「写法不同」分支永远走不到(先判 `> 0`,而"无法排序"的返回值是 2) | 无法比较的版本被报成「新机版本更旧」 | 对比测试 |
| T3 | 同一产品的同一版本按字符串判等 | 商店应用在注册表和包里各登记一次,清单里出现两行 | 真机实跑 |
| T4 | `--out` 给相对路径时 `create_directories("")` 抛异常 | `inventory --out 清单.json` 写不出文件 | 真机实跑 |
| T5 | 快照读回后 `toolVersion` 多一个 `MiniSys ` 前缀 | 存过一次的快照再存会变成 `MiniSys MiniSys v2.29` | 往返测试 |
| T6 | 降序排序时没登记的值排到最前 | 版本列降序时「—」在第一行 | 无头界面测试 |
| T7 | 用法错误也返回 0 | 打错 `--tab` 的 `scan` 被脚本当成成功 | 写文档时对照帮助文字 |

截图核对时修的界面问题:

| # | 发现 | 修复 |
|---|---|---|
| U1 | 说明卡片最后一行被裁掉一半(既有公式每行少算 2 px,软件清单是第一个 5 行说明的页面) | `Layout.cpp` 按实测文字高度加行距计算 |
| U2 | 看板分类条行距过密、指标块标签「体积合计（估算 + 实测）」被截断 | 行高 13→14,指标块 150→164 宽 |
| U3 | 筛选框按回车没有反应 | 软件清单页上回车立即应用筛选 |
| U4 | 列表是上次会话的缓存时点导出,只说「先扫描」 | 说清原因:缓存缺少导出需要的完整信息 |

### 验证

- 构建 Release x64 通过(v2.29 build 161),新代码无警告。
- 测试 167 → 236:**233 通过 + 3 跳过**(2 个需第二块物理盘;1 个真机扫描默认跳过,
  设 `MINISYS_TESTS_REAL_SCAN=1` 才跑,开启后 234 通过)。新增 5 个测试文件,扩展 3 个。
- `-selftest` 7 页 × 默认 / 最小窗口 PASS;PrintWindow 截图核对软件清单页的缓存态与扫描态。
- 真机:`inventory` 164 项 / 70.41 GB,约 5.5 秒;自己和自己比 129 一致、30 不参与核对,
  退出码 0;模拟新机 7 缺失、1 版本不同、1 新增,退出码 2。
- 浏览器打开真实数据生成的两份报表核对排版。

### 已知未做

- 分类下拉、右键菜单、文件保存对话框只做了代码审查和纯逻辑单测,没有自动化探测:
  探测会在正在使用的桌面上弹出菜单、抢占鼠标。
- `MiniSys.exe` 仍动态链接 VC++ 运行库,全新电脑要先装(微软官方永久链接
  `https://aka.ms/vc14/vc_redist.x64.exe`)。是否改为静态链接待用户决定。
- 既有问题(非本轮引入):空闲自动扫描「文件夹分析」进行时关窗口,进程会停在
  `Shutdown()` 里等扫描结束,期间重新启动会撞上单实例锁。

## Round 8 — 2026-12-20(v2.30):软件卸载 + 参考信息

**触发**:用户"软件:可以增加执行卸载的功能吗?比如:将筛选之后的软件执行卸载。
当然尽可能提供更多的有参考价值的信息"。

### 交付

- **设计与原型**:`docs/DESIGN-v2.30-software-uninstall.md`(RFC,官方依据见附录 A,
  tech-doc 校检 0 错误 0 警告)及其 HTML;`docs/prototype/v2.30-software-uninstall.html`
  可点击原型(确认对话框、运行 / 结果、软件详情)。
- **立场**:MiniSys 不删文件、不改注册表。卸载只走三条官方通道——厂商登记的
  `UninstallString`、`msiexec /x`、`PackageManager.RemovePackageAsync`;结果以登记信息
  是否消失为准,退出码只用来解释原因。`delete` 对软件页仍然拒绝。
- **core**:`SoftwareUninstall`(命令行解析 `ResolveExecutable`、建计划 `BuildPlan` /
  `MakeTarget`、判定 `Judge`、串行执行 `Run`;Job 对象跟踪卸载程序的进程树,先挂起创建再入 job)、
  `SoftwareSignals`(进程 / 服务 / 自启归属、已装天数、带时限的应用数据测量、`Finalize` 生成标签)。
  `SoftwareInventory` 多读 `QuietUninstallString`、`NoRemove`、`WindowsInstaller`、包全名与系列名。
- **platform**:`SystemSignals`(进程 + 包系列名 + 工作集、服务与驱动、四个 Run / RunOnce 键);
  `AppxPackages` 多 `RemoveAppxPackage` / `IsAppxPackageInstalled`,以及进程存续期间保留的
  多线程单元(`EnsureApartmentKeeper`)。
- **界面**:「卸载…」按钮与右键项、「软件详情…」、列表第 8 列「参考」(可作筛选词)、
  确认对话框 `UninstallDialog`(三个阶段:确认 / 运行 / 结果;默认勾选规则;静默可选;无默认按钮)。
  `SessionService` 多一种任务 `Uninstalling`,完成后投递 `WM_APP_UNINSTALL_DONE`;关闭对话框后自动重扫。
- **数据**:快照与报表每项多 `uninstall.method`、`hints[]`、`installedDays`(都是可选字段,
  结构版本不变);会话缓存与 `results-software.jsonl` 每行多 `hints`。
- **文档**:`docs/AI-INTERFACE.md` §6、`docs/ARCHITECTURE.md` §16、skill `minisys-cleanup` 已同步。

### 发现并修复

单元测试、真机实跑和隐藏桌面探测抓到的缺陷(都不在既有功能里,U8 除外):

| # | 缺陷 | 后果 | 怎么发现的 |
|---|---|---|---|
| T8 | `ResolveExecutable` 对带引号的命令多取一个字符 | 带引号的卸载命令全被判成"卸载程序不存在" | 单元测试 |
| T9 | 安装位置是盘符根时被当成所有路径的前缀 | 不相关的软件显示「运行中」 | 单元测试 |
| T10 | 服务句柄用了 `CloseHandle`;`RegEnumValueW` 的长度单位用错 | 自启项一条都读不到 | 调试器 |
| T11 | 服务枚举在 `ERROR_MORE_DATA` 后只处理了剩余一页 | 丢掉约 400 个服务 | 对照系统里的服务数量 |
| T12 | 应用数据测量没有时限 | 冷缓存时整页扫描 12–26 秒 | 真机计时 |
| T13 | 进程唯一的多线程单元被回收,部署接口留在里面的工作项快速失败 | 测试进程约 15% 的概率崩溃,调试器下不复现 | 反复重跑 + 最小化实验 |
| U5 | 主窗口用默认构造的 `Plan` 组装卸载目标 | 对话框里 164 项全部勾选,"建议保留""不可卸载"失效 | 隐藏桌面探测 |
| U6 | 对话框按窗口高度而不是客户区高度算尺寸 | 底部按钮被裁掉 | 隐藏桌面探测(截图) |
| U7 | 详情框是固定高度的静态文本 | 长命令折行后压住下一行 | 隐藏桌面探测(截图) |
| U8 | 扫描进行中修改筛选词被防抖定时器丢掉(v2.29 起的既有行为) | 筛选框已清空,列表仍按旧词筛选 | 隐藏桌面探测 |
| U9 | Inno Setup 卸载程序的退出码 2 被当成"已取消" | 官方文档只说非零即没跑完,这个分类没有依据 | 核对官方文档 |
| U10 | 「软件详情」用了任务对话框的展开信息,却没设"默认展开";按钮是「取消」时 ✕ 才可用 | 打开后只看到分类和版本,卸载命令、运行参考要点一下才出现;换成「关闭」后 ✕ 和 Esc 失效 | 隐藏桌面探测(截图) |

### 验证

- 构建 Release x64 通过(v2.30 build 194),零警告。
- 测试 236 → 270:**267 通过 + 3 跳过**;开 `MINISYS_TESTS_REAL_SCAN=1` 后 **268 通过 + 2 跳过**。
  新增 2 个测试文件(`SoftwareUninstallTests` 20 项、`SoftwareSignalsTests` 7 项),扩展 `SoftwarePresenterTests`。
- `tools/smoke.ps1`(selftest 7 页 × 默认 / 最小窗口)PASS,退出码 0。
- 被动截图:软件清单页的「参考」列与「卸载…」按钮。
- **隐藏桌面探测**(`CreateDesktop` + 窗口消息 + `PrintWindow`;用户屏幕上不出现任何窗口、不抢焦点):
  确认对话框的布局与勾选情况(164 项里 107 项勾选、52 项建议保留、5 项不可卸载);「软件详情」对话框
  默认展开全部信息(586×629,按内容自适应),✕ 可用;
  再登记一个一次性自测样例(它的"卸载程序"是 `reg delete` 删掉自己这条登记),端到端走完
  确认 → 运行 → 「✓ 已卸载(登记信息已消失)」→ 自动重扫,样例随之消失。没有碰任何真实软件。

### 已知未做

- 厂商卸载程序、Windows Installer、商店应用这三类**真实**卸载没有在真机上执行过(不能拿用户的软件做试验);
  它们的启动、等待、判定只有无头逻辑测试,加上一次 `reg.exe` 的端到端。
- 提权路径(管理员确认)没有实测;用户拒绝只覆盖了无头测试。
- 分类下拉、右键菜单、文件保存对话框仍只做了代码审查(会在桌面上弹出);「软件详情」和卸载对话框
  已在隐藏桌面里看过。
- 命令行没有 `uninstall` 子命令(有意:命令行无法逐项确认)。

## Round 9 — 2026-12-20(v2.31):安装日期的参考值 + 运行时安装的包与扩展

**触发**:用户"为什么有些安装日期没有显示?如果没有,可以提供其它的日期参考。另外还有一些
是运行时下载安装的软件、插件、npm 包等等";随后"右键,点击卸载的功能要实现,静默卸载最好
提示一个进度条"。

### 交付

- **设计**:`docs/DESIGN-v2.31-install-dates-and-components.md`(RFC,官方依据见附录 A,
  tech-doc 校检 0 错误 0 警告)及其 HTML。界面改动不大,没有另做可点击原型,直接在隐藏桌面里看真实窗口。
- **为什么缺日期**:`InstallDate` 是厂商登记时自己写的,不写就没有;Windows Installer 的产品
  打过补丁后写的是"最后一次接受服务"的日期。本机 164 项软件里 63 项缺。
- **日期**:每项多一个来源 `InstallDateSource`。登记的 `InstallDate`、应用包的 `InstalledDate`、
  包管理器自己的安装时间是准确的;安装目录的创建日、注册表项最后写入的日只作参考(取较早的,
  一律带「≈」并注明来源)。四处都读不到才留空。
- **运行时安装的包与扩展**:`SoftwareComponents`(core 新模块)读 VS Code 扩展、npm / pnpm / yarn / bun
  的全局包、各 Python 的 site-packages 与 uv 工具、Chrome 与 Edge 的扩展(来源多 8 个取值,归 4 个分类)。
  日期、版本、说明读各自的登记文件;Python 包的位置和体积取自安装记录 `RECORD`。组件单独计数,
  不算进「已安装软件」。
- **组件的卸载**:`SoftwareUninstall` 多两种方式——npm 包(`npm uninstall -g`)与 VS Code 扩展
  (`code --uninstall-extension`);pip、uv、pnpm、yarn、bun、浏览器扩展只给出官方命令,不执行。
  组件没有注册表项,以目录是否消失为准。
- **界面**:右键「卸载…」在缓存清单上也能用(自动重新读取,读完后打开所选行的确认);卸载对话框
  多一条进度条(每项一段,正在卸载的一项随时间推进,停止时变黄,失败变红);列表、详情、报表里的
  参考日期带「≈」;看板第三格显示「程序 / 商店 / 包与扩展」。
- **数据**:清单 JSON 每项多 `installDateSource`、`description`、`keyWriteDate`、`componentId`,
  汇总多 `components`、`componentBytes`(结构版本不变,旧清单按缺省值读);`uninstall.method` 多 `npm` / `vscode`。
- **命令行与报表**:`inventory --no-components` 回到 v2.30 的范围,汇总行分开写程序数与组件数;
  报表多一个 KPI「包与扩展体积」,名称下一行说明。
- **文档**:`docs/AI-INTERFACE.md` §6、`docs/ARCHITECTURE.md` §17、skill `minisys-cleanup` 已同步。

### 发现并修复

单元测试、真机核对、隐藏桌面探测和用户反馈抓到的缺陷(标「既有」的是 v2.30 留下的):

| # | 缺陷 | 后果 | 怎么发现的 |
|---|---|---|---|
| T14 | 组件的卸载计划没有带上要核对的目录 | 命令刚启动就判「已卸载」 | 单元测试 |
| T15 | VS Code 命令的查找少了一层 `Programs` | 用户自己安装的 VS Code 一律被阻断 | 单元测试 |
| U11 | 浏览器配置里的 64 位时间是字符串,只按数字读 | 浏览器扩展没有安装日期 | 真机清单核对 |
| U12 | Python 包按发行名推算导入目录 | 44 个包没有安装位置和体积 | 真机清单核对 |
| U13 | `package.json` 里的 `%displayName%` 原样显示 | 扩展名显示成占位符 | 真机清单核对 |
| U14 | 每个包的体积测量限时 150 毫秒 | 冷缓存时 41 / 264 项没有体积 | 真机清单核对 |
| U15 | Python 的 `METADATA` / `RECORD` 逐个读 | 首次运行整页多等约 10 秒 | 日志计时 |
| U16 | 右键「卸载…」在缓存清单上只提示"请先点扫描"(既有) | 功能在,但启动后第一次点不动 | 用户反馈 |
| U17 | 卸载对话框填表时每一行的勾选变化都触发全表汇总(既有) | 428 行时对话框 20 秒以上不响应 | 隐藏桌面探测 |
| U18 | 进度条把百分比写进了按项数划分的范围 | 第一项完成就显示满格 | 读代码 |
| U19 | 报表表格的标签循环复用了行计数器(既有) | 报表页永远渲染不完,而所有文本检查都通过 | 无头浏览器截图 |
| U20 | 信息卡多了一行 | 最小窗口下列表只剩 137 px | `-selftest` |

### 验证

- 构建 Release x64 通过(v2.31 build 212),零警告。
- 测试 270 → 294:**290 通过 + 4 跳过**(两项需要非系统盘,两项需要 `MINISYS_TESTS_REAL_SCAN=1`);
  开 `MINISYS_TESTS_REAL_SCAN=1` 后 **292 通过 + 2 跳过**。新增测试文件 `SoftwareComponentsTests` 18 项。
- **报表第一次被当作程序来测**:生成的 HTML 里的脚本在 Node 里对着一个最小的 DOM 运行
  (30 秒超时——死循环不会抛异常);把标签循环改回旧写法,该测试在 31 秒处失败。
- **隐藏桌面探测**(`CreateDesktop` + 窗口消息 + `PrintWindow`;用户屏幕上不出现任何窗口、不抢焦点):
  428 行全部作为目标时对话框 0.78 秒出现、0.90 秒响应(U17 修复前 20 秒以上);
  一个 6 秒的一次性样例里进度条从 50 推进到 389(每项 1000),结束后满格;
  在缓存清单上点「卸载…」,10 秒后自动出现只含所选一行的确认;
  一个一次性 npm 样例包经 `npm uninstall -g` 移除,真实包未动。
- `-selftest`(隐藏桌面里跑)PASS。
- 真机清单:428 项 = 164 项软件 + 264 个组件(VS Code 39、npm 10、Python 214、浏览器 1),
  没有一项缺日期(登记 65、软件包 36、安装目录 19、注册表项 44),整页约 10 秒。

### 已知未做

- VS Code 扩展的**真实**卸载没有在真机上执行(端到端只对一次性 npm 样例包做过);
  浏览器扩展、pip、uv、pnpm、yarn、bun 只给出命令。
- 右键菜单本身(`TrackPopupMenu`)没有在隐藏桌面里弹出,探测发的是菜单项对应的命令。
- 进度条的一段之内是按时间缓动的,不是卸载程序的真实进度。
- cargo、Go、.NET 的全局工具,bun 的自定义目录,yarn 2+ 的目录没有收。
- 迁移核对默认包含组件(新电脑缺的扩展和包也会列为缺失),是否默认包含待用户决定。
- 无头 Edge 截不出报表页(空白),截图改用 Chrome;`node.exe` 不在 `PATH` 时两个报表脚本测试跳过。
