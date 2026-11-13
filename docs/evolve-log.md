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
