# MiniSys AI 接口契约（v2.26）

> 定位：MiniSys 作为**全盘扫描中间件**——负责扫描、缓存和安全执行；
> 「哪些路径可删、风险多大」的**评估决策交给 AI**。工具保留不可协商的
> 安全闸（详见 §4）。
>
> 面向对象：读取缓存文件并生成删除请求的外部 AI / 自动化脚本。

## 1. 缓存位置与格式

目录：`%LOCALAPPDATA%\MiniSys\ai\`（即 `C:\Users\<用户>\AppData\Local\MiniSys\ai\`）

| 文件 | 内容 |
|---|---|
| `results-junk.jsonl` | 垃圾清理扫描（规则缓存 + 开发构建缓存 + 回收站伪条目） |
| `results-largefiles.jsonl` | 大文件 / 重复文件 |
| `results-search.jsonl` | 最近一次文件搜索的结果 |
| `results-foldertree.jsonl` | 文件夹分析（多级目录大小） |
| `results-apps.jsonl` | 可迁移应用清单 |
| `ai-delete-report.jsonl` | 最近一次 `-ai-delete` 的逐项裁决 |
| `README.txt` | 指向本文件 |

全部为 **UTF-8 文本、JSONL**（每行一个 JSON 对象），第一行是 `_meta`
头（工具版本、tab 名、生成时间、扫描范围、行数）。

数据行字段（`sizeBytes`/`lastWriteFiletime` 为权威数值，`size`/`mtime`
是给人看的人类格式）：

```json
{"path":"C:\\Users\\x\\AppData\\Local\\Temp\\setup123",
 "sizeBytes":4831838208,"size":"4.50 GB",
 "category":"System Temp","title":"用户临时文件夹 — setup123",
 "risk":"safe","recommended":true,
 "ruleId":"user-temp","strategy":"quarantine",
 "lastWriteFiletime":133662720000000000,"mtime":"2026-08-01 12:00",
 "detail":"C:\\...\\setup123\n(仅列出 1 天未使用的项目)"}
```

- `risk`：`safe`（可再生缓存）/ `cautious`（重建有代价）/ `advanced`
  （系统组件，仅系统命令处理）/ `info`（仅提示，不可执行）。
- `groupKey`：非空表示同哈希重复文件组——**整组请求时工具会自动保留
  最新一份**（见 §4 F1）。
- `strategy=delegate` 的行不能直接删除（走系统命令）；`info` 行不可执行。

### 缓存何时更新

GUI 中每次扫描/搜索完成、执行删除后、失效行清理后自动重写；GUI 启动
时会把上次会话的缓存结果原样导出（`_meta.restoredFromSessionCache=true`）。
无头模式 `-ai-scan` 也会刷新全部四个扫描页。

## 2. 命令行（v2.27 完整 CLI）

```
MiniSys.exe scan   [--tab junk|largefiles|apps|foldertree|all]   # 默认 all
MiniSys.exe search <查询词> [--path]                              # --path=匹配完整路径
MiniSys.exe delete <request-file> [--dry-run]
MiniSys.exe status
MiniSys.exe help
```

- `scan`：无 UI 顺序（或单页）扫描并刷新 AI 缓存；进度打到父终端与日志。
- `search`：经文件索引搜索（首次自动建索引）；支持 `folder:` / `file:` /
  `ext:cpp;h` 过滤词与 `* ?` 通配符；命中写入 `results-search.jsonl`。
- `status`：打印范围、各页缓存行数/时间、磁盘剩余。
- `help`：完整用法。
- 兼容别名：`-ai-scan` = `scan`；`-ai-delete <file>` = `delete <file>`。
- GUI 打开时 scan/search 拒绝执行——加 `-takeover` 先自动关闭旧实例。

## 3. 清理请求（delete）

```
MiniSys.exe delete <request-file> [--dry-run]
```

`request-file` 是 UTF-8 文本，两种行格式可混用（`#` 开头为注释）：

```
# 裸路径，一行一个
C:\Users\x\AppData\Local\Temp\setup123
# 或 JSON 行（sizeBytes/lastWriteFiletime 可选，填了会作为额外核对）
{"path":"D:\\projects\\a\\bin","sizeBytes":123456}
```

先 `-dry-run` 演练看逐项裁决，再去掉该参数真正执行。裁决写在
`ai\ai-delete-report.jsonl`：`_meta` 头行 + 每请求一行
`{"path":...,"status":...,"reason":...,"sizeBytes":...}`。

`status` 取值：

| status | 含义 |
|---|---|
| `DELETED` | 已永久删除（不进回收站） |
| `SKIPPED_NOT_IN_CACHE` | 路径不在任何缓存文件里——**只允许清理缓存里出现过的路径** |
| `SKIPPED_PROTECTED` | 受保护系统位置（Windows、Program Files、盘根系统文件等） |
| `SKIPPED_MISSING` | 已不在磁盘上 |
| `SKIPPED_REPARSE` | Junction/符号链接，一律不碰 |
| `SKIPPED_CHANGED` | 扫描后大小/修改时间变了（内容与 AI 看到的快照不同）→ 重新 `-ai-scan` |
| `SKIPPED_DUP_GROUP` | 重复组整组请求，最新一份被自动保留 |
| `FAILED` | 删除尝试失败（占用等），原因见 `reason` |
| `PENDING_DELETE` | 仅出现在 dry-run（可通过、待执行） |

退出码：`0` 全部完成（含合法跳过）；`1` 请求文件不可读；`2` 有 `FAILED`；
`3` GUI 正在运行；`4` 缓存为空（先 `-ai-scan`）。

## 4. 安全闸（不可协商）

AI 的评估结论**不会**绕过以下任何一条；每条都是工具内置的：

1. **缓存成员资格**：只处理出现在 `results-*.jsonl` 中的路径（防幻觉路径）。
2. **保护路径表**：canonical 化后匹配 Windows/Program Files×2/ProgramData/
   盘根系统文件（pagefile/hiberfil/bootmgr/Boot…）/`$Recycle.Bin`/SVI/
   Users 根/UNC/各盘 `MiniSys.Quarantine` 等，命中即拒。
3. **reparse 一律拒绝**：junction/符号链接本身不删、目标更不会被穿透。
4. **TOCTOU 复验**：路径必须仍在磁盘上，且大小（文件）与修改时间与扫描
   快照一致；不一致 = 跳过 + 提示重扫。**不可逆删除没有 Safe 级豁免**。
5. **重复组保护（F1）**：同哈希组整组请求时自动保留最新一份。
6. **执行与审计**：实际删除走 GUI 同款 `PermanentDeleteOp`（`\\?\` 枚举
   删除、只读属性清除、毒文件名免疫、不跟随 junction），每条写入操作
   历史（HMAC 签名）。

## 5. 建议工作流（AI 侧）

```
1) MiniSys.exe status                       # 看范围与缓存现状
2) MiniSys.exe scan                         # 刷新全部（或 --tab 单页）
   （可选）MiniSys.exe search "ext:pdb"    # 定向搜索也进缓存
3) 读 %LOCALAPPDATA%\MiniSys\ai\results-*.jsonl
4) 自行评估：优先 risk=safe/recommended、可再生的缓存；对
   groupKey 分组保留最新一份；对 cautious 自行权衡
5) 写 request.txt（只写缓存里存在的路径）
6) MiniSys.exe delete request.txt --dry-run
7) 读 ai-delete-report.jsonl，确认无 SKIPPED_CHANGED/FAILED
8) MiniSys.exe delete request.txt           # 真正执行
9) （可选）MiniSys.exe status / scan 验证空间已释放
```

约束：GUI 打开时 scan/search/delete 都会拒绝（退出码 3）——缓存与
history.jsonl 不并发写；scan/search 可加 `-takeover` 自动接管。
