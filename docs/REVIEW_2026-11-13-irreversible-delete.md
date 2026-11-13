# Review：切换为「直接永久删除 + 清空回收站」的安全评估

> 日期：2026-11-13 · 对象：master@55f5541（v2.24）
> 需求：执行"推荐可删除"内容时**直接永久删除并清空回收站**，真正释放空间；不引入任何
> 缓存/隔离暂存机制；但删除前必须保证风险提示到位、且被评估为可删除的文件是安全的。
> 方法：通读执行链全量源码（SessionService / GuardRails / QuarantineOp / DeleteOp /
> JunkRules / JunkScanner / DevBuildCache / LargeFileScanner / Presenters / MainWindow），
> 以"**不可逆**"为前提重新审计每条推荐规则与每个执行入口；对照 r7 对抗评审结论核对
> v2.24 修复存活情况。未运行动态实验。

---

## 1. 现状：删除今天是怎么发生的

```
确认对话框（默认取消，列名分组）
   └─ PlanBuilder.Build（planHash 冻结快照）
        └─ SessionService.RunPlan（worker 线程）
             ├─ $RECYCLE.BIN 伪条目 ──► EmptyRecycleOp（SHEmptyRecycleBin 全盘，不可逆）
             ├─ Delegate 策略      ──► DelegateOp（DISM/powercfg/cleanmgr 白名单）
             ├─ Apps 页            ──► MoveJunctionOp（迁移，可撤销）
             └─ 其余全部           ──► QuarantineOp（同卷改名 → X:\MiniSys.Quarantine）
                                         ↑ 不释放空间；释放需再点「清空隔离区」
                                         （RunEmptyQuarantine：\\?\ 枚举永久删除）
```

要点：

- **隔离是当前默认执行策略**（DESIGN-v2 ADR-005）。用户感受到的"清理没效果"正是两级
  设计：执行=搬进 `X:\MiniSys.Quarantine`（同盘改名，字节数不变），只有手动
  「清空隔离区」才真正删除。
- `DeleteOp`（删进回收站）**在执行路径上已死**——`RunPlan` 从不构造它，仅作为 v1 历史
  记录的兼容类型存在（`SessionService.cpp:899` 起的 else 分支只建 `QuarantineOp`）。
- 回收站清空是垃圾页一个**独立行**（`$RECYCLE.BIN`，`recommended=false` + `dangerous`，
  `JunkScanner.cpp:386-401`），单独勾选、单独确认。
- 执行前安全链完整且 r7 的 P0/P1 修复全部存活：canonical 化保护路径表（含盘根系统
  文件 r7-B2、穿 junction 祖先解析 r7-B3）、reparse/云占位拒绝、TOCTOU size/mtime
  复验、planHash 整表过期拒绝、确认对话框默认取消 + 列出前 12 项名字。

结论：**架构上切换为"直接永久删除"是低风险改造**——所有安全闸都在 op 之前，替换的
只是最后一步"改名"变成"删除"。真正的审查重心是：**在不可逆前提下，"推荐=Safe"的
清单是否仍然成立**。见 §3。

---

## 2. 变更面（若按需求实施）

| # | 位置 | 变更 |
|---|---|---|
| 1 | `core/` 新增 `PermanentDeleteOp` | 复用 `RemoveAllLongPath`（`\\?\` 前缀枚举删除：不怕尾点/尾空格毒名、清只读位、**不跟随 junction**——r7 实证）。执行前复查：存在、非 reparse（r7-B5 同款）、非保护路径。`isReversible=false`，计入 `freedBytes` |
| 2 | `SessionService.cpp:899` | 非 Apps 页 `QuarantineOp op(...)` → `PermanentDeleteOp op(...)`；`rpt.quarantinedBytes` 语义并到 `freedBytes` |
| 3 | 回收站 | 按需求执行后调用一次 `EmptyRecycleBinAll()`（或保留现有 `$RECYCLE.BIN` 行的独立确认——**注意它清的是用户自己放入的文件**，文案必须明示） |
| 4 | UI 文案 | 31 处"隔离区"字符串：确认框分组行（`MainWindow.cpp:2154`）、OnPlanDone 提示（`:2283`）、`ShowItemInfo` 还原说明（`Presenters.cpp:843`）、About（`MainWindow.cpp:2340+`）、文件夹树右键菜单（`Presenters.cpp:924`） |
| 5 | 状态栏/命令面板 | 「清空隔离区」按钮与隔离区占用文本：**建议保留为 legacy 入口**（见 F10），占用归零后可隐藏 |
| 6 | 历史 | 新记录 `type=PermanentDelete, isReversible=false` → 现有 `HistoryRiskLabel`/`ClassifyUndo` 已正确显示"不可逆"；**旧 quarantine 记录的还原链（`QuarantineOp::UndoPaths`）必须保留** |
| 7 | 测试 | `PermanentDeleteOpTests`（毒名/只读/junction 子代/保护路径）；`SessionServiceTests`、`PresenterTests` 断言更新 |

---

## 3. 核心审查：推荐项在"不可逆"下是否 100% 安全

当前 `recommended=true`（预勾选）的来源有三：Safe 规则 15 条（含 6 条 dev 缓存）、
DevBuildCache 的 Safe 构建产物、**大文件页重复项的"其余副本"**。逐类结论：

### F1（P0）重复文件组没有"至少保留一份"闸 —— 不可逆下的整组丢失
`LargeFileScanner.cpp:252-273`：同 sha256 组按 mtime 排序，`gi==0` 标 `[保留]` 不预选，
其余预选。但执行层只有**路径去重**（`PlanBuilder.cpp:50`）与 GuardRails 路径闸——
`groupKey` 从未被消费。用户「全选/反选」（v2.22 加入）或手动勾满整组后，**同哈希的全部
副本会被一起删除**，该文件从此不存在。隔离期可还原；永久删除即真丢失。
**修复**：`OnExecute`/`RunPlan` 按 `groupKey` 分桶，若某桶全部被勾选 → 扣留 mtime 最新
的一项并明确提示（或拒绝整组执行）。

### F2（P0）`dev-maven` Safe+预选不成立 —— `.m2\repository` 含本地私有构件
Maven 仓库不只是下载缓存：`mvn install` 会把自己的模块装进去，**公司私服/本地-only
构件可能全世界只此一份**（源码项目删除后无处再取）。`dev-nuget`/`dev-gradle`/
`dev-cargo` 同理但更弱（离线机器会断构建）。这条规则今天标 `Safe + recommended=true`
（`JunkRules.cpp:65-70`）在可逆设计下勉强成立，在不可逆下**必须降级**：
`riskLevel=Cautious` + `recommended=false`，或确认框将其单列"需要重新下载/可能含
本地私有构件"。

### F3（P1）`%TEMP%`/`%SystemRoot%\Temp` 整目录 + `minAgeDays=0`
Subtree 模式把整个 Temp 目录作为一个条目：① 正在解压运行的安装器（NVIDIA/打印机驱动
的 `RarSFX*`）会被连锅端——删除瞬间未锁定的已解包文件即永久丢失；② 目录本身被删后
`GetTempPath` 返回的路径不存在，部分不主动 `CreateDirectory` 的程序在下次登录前会
莫名失败（行业惯例是 CCleaner 式"清内容、留目录"）。
**修复**：永久模式下这两条改为"删子项、保留根目录"，并复用 DevBuildCache 已有的
24h 热目录跳过逻辑（`DevBuildCache.cpp:187` 同款常量）。

### F4（P1）Safe 目录项跳过 mtime 复验 —— 扫描后新写入的内容会被一并删除
`GuardRails.cpp:501-506`：`riskLevel==Safe` 跳过 mtime 检查（当时因 temp 目录常态churn
误报而关掉）。可逆时代合理；**不可逆下应恢复**：目录 mtime 变了=扫描后有新文件落进去
→ 跳过该项并提示"内容已变化，请重扫"，而不是删除一批用户没看过的新内容。

### F5（P2）`bin/obj/x64/…` 构建产物：个别仓库提交预编译产物
安全名单（`DevBuildCache.cpp:25-31`）默认"可重建"，但极少数仓库把无源码的预编译
DLL 提交在 `bin/`、`x64/` 里。已有 24h 热跳过 + 需项目标记 + 确认框列名，风险可接受
（git 仓库可 checkout 找回），建议仅在文档/详情文案中明示，不加技术闸。

### 确认无问题的推荐项
缩略图缓存、D3DSCache、WER、字体缓存、三大浏览器 `Cache/Code Cache/GPUCache`
（浏览器运行中文件锁定→删除失败→按失败报告，不误删）、`npm-cache`/`pip cache`
（纯内容寻址缓存）、cargo registry（可重新拉取）——在不可逆下依然安全。

---

## 4. 残余风险与加固（实现时顺带）

- **F6 删除瞬间 TOCTOU**（P2）：Validate 与删除之间路径可被换成 junction。
  `PermanentDeleteOp` 必须像 `QuarantineOp::Execute:99` 一样临删复查 `IsReparsePoint`；
  最优解是"打开句柄（OPEN_REPARSE_POINT）→ `GetFileInformationByHandle` 复核 →
  `FILE_DISPOSITION_INFO` POSIX 语义按句柄删除"，把窗口收到零。`RemoveAllLongPath`
  不跟随 junction 子代（r7 removeall 实证），整目录删除无穿透风险。
- **F7 清空回收站的波及面**（P2）：`SHEmptyRecycleBinW(nullptr,…)` 清的是**全盘**，
  包括用户自己手动删除、本想找回的文件。建议保留为独立行/独立确认（现状），文案加
  "包括您手动删除放入回收站的文件"；不要悄悄挂进批量执行里。
- **F8 "不做缓存"的边界**（说明）：`results-*.json` 扫描结果缓存只是显示层（执行前有
  planHash + 逐项复验双重防陈旧），不缓存任何被删数据，建议保留；需求中的"不做缓存"
  应理解为"删除不做暂存"，与结果缓存无关。
- **F9 管理员区规则失效**（P2，现状即有）：v2.17 起 asInvoker 运行，
  `windows-temp`/`font-cache`/`wu-download`/`cbs-logs`/`do-cache`/`minidump` 多数会
  `拒绝访问` 失败——安全无虞，功效受限，报告里如实计数即可。
- **F10 存量隔离区**（P1，切换必做）：切换后各盘 `MiniSys.Quarantine` 里的旧文件与
  其历史还原链仍在。保留「清空隔离区」入口与 `QuarantineOp::UndoPaths`，直到占用
  归零；**不要**在升级时自动清空（那是用户数据）。

---

## 5. 对"百分之百安全"的诚实回答

绝对意义的 100% 不存在（任何分类器都有残余），但可以做到**构造性安全**，即"预选中的
每一项要么必然可再生成、要么哈希证明冗余，且每一次执行都经过：列名确认（默认取消）
→ planHash 快照 → 逐项保护路径/reparse/云占位/TOCTOU 复验 → 失败即跳过不中断"。
本 review 发现的 F1/F2/F3/F4 就是把清单从"隔离时代合格"补到"不可逆合格"的全部
缺口，修完后该声明可辩护。

## 6. 建议实施顺序

1. F1 重复组闸、F2 maven 等降级（独立于删除策略，先合入——对现行隔离模式也是修复）；
2. `PermanentDeleteOp` + `RunPlan` 切换 + F3/F4（永久模式专属校验）+ F6 复查；
3. UI 文案、F7 回收站行文案、F10 legacy 清空入口；
4. 测试与构建（`tools/incr_build.bat` + MiniSysTests）。
