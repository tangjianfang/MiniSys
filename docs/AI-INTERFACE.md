# MiniSys AI 接口契约（v2.29）

> 定位：MiniSys 作为**全盘扫描中间件**——负责扫描、缓存和安全执行；
> 「哪些路径可删、风险多大」的**评估决策交给 AI**。工具保留不可协商的
> 安全闸（详见 §4）。
>
> v2.29 起多了两个**只读**命令：`inventory`（已安装软件清单）与
> `compare`（换机迁移逐项核对），见 §2、§6。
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
| `results-software.jsonl` | **v2.29 已安装软件清单——只读；`delete` 不接受其中的路径** |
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
- v2.29 `results-software.jsonl` 每行多四列：`matchKey`（跨机器的稳定标识，
  名称去掉版本号/范围标记/前导 Microsoft 后小写）、`version`、`publisher`、
  `sources`（`Arp64`/`Arp32`/`ArpUser`/`Appx` 的逗号组合）。这些行
  `risk=info`、`strategy=info`，`path` 是**安装目录**（没登记目录的行是
  `software:<来源>/<matchKey>@<版本>` 这种伪路径）——不是可删除的东西。

### 缓存何时更新

GUI 中每次扫描/搜索完成、执行删除后、失效行清理后自动重写；GUI 启动
时会把上次会话的缓存结果原样导出（`_meta.restoredFromSessionCache=true`）。
无头模式 `scan` 也会刷新全部五个扫描页（含软件清单）。

## 2. 命令行（v2.27 完整 CLI；v2.29 增 inventory / compare）

```
MiniSys.exe scan   [--tab junk|largefiles|apps|foldertree|software|all]   # 默认 all
MiniSys.exe search <查询词> [--path]                              # --path=匹配完整路径
MiniSys.exe delete <request-file> [--dry-run]
MiniSys.exe inventory [--out 清单.json] [--html 报表.html]
                      [--all] [--no-appx] [--open]
MiniSys.exe compare <旧机清单.json> [新机清单.json]
                      [--html 报表.html] [--json 结果.json]
                      [--include-inbox] [--include-updates] [--open]
MiniSys.exe status
MiniSys.exe help
```

- `scan`：无 UI 顺序（或单页）扫描并刷新 AI 缓存；进度打到父终端与日志。
- `search`：经文件索引搜索（首次自动建索引）；支持 `folder:` / `file:` /
  `ext:cpp;h` 过滤词与 `* ?` 通配符；命中写入 `results-search.jsonl`。
- `inventory` / `compare`：只读——读注册表与包列表、写报表文件，别的不碰
  （详见 §6）。选项支持 `--opt value` 和 `--opt=value`；这两个命令里的
  未知 `--选项` 一律按用法错误处理（打印 help，退出码 1），不静默忽略。
- 用法错误（`--tab` 写错、`compare` 没给清单……）一律打印 help 并以
  **退出码 1** 结束；只有明确请求的 `help` / `--help` 才返回 0（v2.29 起
  —之前用法错误也返回 0，脚本会把「打错了」当成「扫描成功」）。
- `status`：打印范围、各页缓存行数/时间、磁盘剩余。
- `help`：完整用法。
- 兼容别名：`-ai-scan` = `scan`；`-ai-delete <file>` = `delete <file>`。
- GUI 打开时 scan/search/delete 拒绝执行——加 `-takeover` 先自动关闭旧实例。
  `inventory` / `compare` 不写共享缓存，不受此限。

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
7. **只读清单不是删除候选**（v2.29）：`results-software.jsonl` 根本不进入
   缓存成员范围；任何 `risk=info` / `strategy=info` 的行即使被写进请求，
   也按 `SKIPPED_PROTECTED` 拒绝（reason：`只读条目（清单 / 分析行），不可删除`）。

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

## 6. 软件清单与迁移核对（v2.29 只读；v2.30 加参考信息字段；v2.31 加日期来源与运行时包与扩展）

设计文档：`docs/DESIGN-v2.29-software-inventory.md`、`docs/DESIGN-v2.30-software-uninstall.md`、
`docs/DESIGN-v2.31-install-dates-and-components.md`。

### `inventory` —— 本机已安装软件

数据来源都是系统现成的登记信息：三个注册表 Uninstall 根（HKLM 64 位视图、
WOW6432Node、HKCU）+ `PackageManager.FindPackagesForUser("")`（当前用户的
MSIX 包）。默认只列「设置 → 已安装的应用」会显示的东西；`--all` 才含
`SystemComponent=1` 的隐藏组件，`--no-appx` 跳过商店应用。v2.31 起还读运行时
安装的包与扩展（VS Code 扩展、全局包、Python 包、浏览器扩展），`--no-components`
跳过它们。

| 输出 | 默认位置 | 内容 |
|---|---|---|
| 清单 JSON | 桌面 `MiniSys-清单-<主机名>-<时间>.json` | `schema: minisys-software-inventory/1`；`machine`（主机/系统/CPU/内存/各盘容量）、`summary`、`entries[]`（`matchKey`/`name`/`version`/`publisher`/`category`/`sources`/`installLocation`/`installDate`/`installDateSource`/`sizeBytes`/`sizeSource`/`isInbox`/`isUpdate`…） |
| 分析报表 HTML | 桌面 `MiniSys-分析报表-<主机名>-<时间>.html` | 自包含单文件（数据内嵌、无外链），新电脑上直接双击可看 |

- `sizeSource`：`Estimated`（注册表 `EstimatedSize`；v2.31 起 Python 包为安装记录
  `RECORD` 的合计，不含 `.pyc`）/ `Measured`（实测安装目录）/ `Unknown`。体积合计里 ≈ 为估算。
- `installDate` 没有登记时，v2.31 起给一个参考日期并在界面上带「≈」；来源见
  `installDateSource`（下文「v2.31 新增字段」）。
- 清单 JSON 就是带到新电脑做对比的文件。用户在「软件清单」页右键
  「归类为」写入的 `%LOCALAPPDATA%\MiniSys\software-categories.json`
  会随每次扫描生效。
- 退出码：`0` 成功；`1` 一条软件都没读到，或文件写不出去。

### `compare` —— 新旧电脑逐项核对

```
# 在新电脑上（把旧机的清单 JSON 拷过来）
MiniSys.exe compare MiniSys-清单-OLD-PC-20261218-090000.json
MiniSys.exe compare old.json new.json --json 结果.json     # 两边都用文件也行
```

省略新机清单 = 当场扫描本机。报表默认写到桌面
`MiniSys-迁移核对-<旧主机名>-to-<新主机名>-<时间>.html`。`--json` 另存
机器可读结果（`schema: minisys-software-compare/1`：`old`/`new` 头信息、
`summary`、`rows[]`）。

> **新电脑上的前提**：`MiniSys.exe` 免安装、可直接拷贝，但它动态链接
> Visual C++ 运行库（`VCRUNTIME140.dll` / `MSVCP140.dll`）。全新系统若
> 报「找不到 VCRUNTIME140.dll」，先装微软 VC++ v14 运行库（x64）——
> 官方永久链接 <https://aka.ms/vc14/vc_redist.x64.exe>（说明页：
> <https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist>；
> winget 里对应 Microsoft 发布的 `Microsoft.VCRedist.2015+.x64`）。
> 微软文档原话：「a Microsoft Visual C++ Redistributable package at least
> as recent as the build tools used to build your app must be installed on
> the target system along with the app」。

每一行一个产品，`status` 六选一：

| status | 含义 | 要不要动手 |
|---|---|---|
| `MISSING` | 旧机有、新机没有 | **要装** |
| `PARTIAL` | 新机少了其中某个版本 | **按 note 补装** |
| `VERSION` | 版本不同；`note` 写明「更新 / 更旧 / 写法不同 / 没登记版本号」 | `noteWarn=true` 的看一眼 |
| `EXTRA` | 新机多出来的 | 一般是新机预装，无需处理 |
| `MATCHED` | 一致 | — |
| `SKIPPED` | 系统自带应用 / 更新补丁，不是用户的活 | — |

- 身份按 `matchKey` 归并：同一产品的多个版本是一行（「Python 3.12.10、
  3.13.7」），「Java 8 Update 391」与「…411」是一个产品。
- 旧机上被 MiniSys「应用迁移」搬过的（安装目录是 Junction），`MISSING`
  行的 note 会写明实际位置，提醒数据要单独迁。
- 退出码：`0` 没有缺失；`1` 用法/文件错误；**`2` 有 `MISSING` 或
  `PARTIAL`——脚本可以据此判断还有待办**。

AI 侧的典型用法：读 `--json` 结果，把 `MISSING` / `PARTIAL` 行整理成安装
清单（可配合 `winget export` / `winget import` 做批量安装，两者互补：
winget 认的是它自己的包源，MiniSys 核对的是注册表里实际登记了什么）。

### v2.30 新增字段：卸载方式与参考信息

设计文档：`docs/DESIGN-v2.30-software-uninstall.md`。清单 JSON 的每一项多三个
**可选**字段（结构版本不变，旧清单没有它们，读入时取缺省值）：

| 字段 | 取值 | AI 侧怎么用 |
|---|---|---|
| `uninstall.method` | `msi` / `inno` / `quiet` / `vendor` / `store` / `none` | 判断能否静默卸载：`vendor` 只能交互，`none` 没有登记卸载命令 |
| `hints[]` | `可静默`、`仅交互`、`不可卸载`、`建议保留（运行库 / 驱动 / 安全软件 / 系统自带 / 更新）`、`运行中 N`、`服务 N`、`服务/驱动 N`、`开机自启`、`需管理员`、`已装 N 天`、`应用数据 <大小>` | 给卸载建议前先看这一列；带「建议保留」或「不可卸载」的不要建议卸载 |
| `installedDays` | 整数；`-1` 表示未知 | 「哪些软件装了很久没打开」这类问题的第一手数据 |

- 分析报表多两列：「卸载方式」是中文名称（`Windows Installer` / `Inno Setup` /
  `厂商静默命令` / `厂商卸载程序` / `商店应用`），「参考」是 `hints` 的全量。
- 镜像 `ai\results-software.jsonl` 每行多一个 `hints` 字符串（各标签以 ` · ` 连接）。
- 参考信息的口径：进程和服务的归属按「映像 / 服务程序位于登记的安装目录之下」判断，
  安装目录没有登记的软件看不出「运行中」；应用数据只量商店应用的
  `%LOCALAPPDATA%\Packages\<包系列名>`。
- **命令行没有 `uninstall`，`delete` 对软件清单仍然拒绝。** 卸载只在 MiniSys 界面的
  「软件清单」页进行（「卸载…」按钮或右键「卸载…」），因为需要逐项确认。用户要卸载软件时：
  用 `inventory` 的参考信息给出建议和风险提示，请用户在界面上操作（或给出系统
  `ms-settings:appsfeatures` 的入口）。**不要替用户执行厂商的卸载命令或 `msiexec /x`。**

### v2.31 新增字段：日期来源与运行时包与扩展

设计文档：`docs/DESIGN-v2.31-install-dates-and-components.md`。结构版本不变
（`minisys-software-inventory/1`），新增的都是可选字段，旧清单读入时取缺省值。

**日期的来源。** `InstallDate` 是厂商登记时自己写的，不写就没有。没有时 MiniSys 取
安装目录的创建日与注册表项最后写入的日中较早的一个——只是参考值。

| 字段 | 取值 | AI 侧怎么用 |
|---|---|---|
| `installDateSource` | `registered`（注册表登记的安装日期）/ `package`（应用包或包管理器自己的安装时间）/ `folder`（安装目录的创建时间）/ `registryKey`（注册表项最后写入的时间）/ `none` | 前两个准确；`folder`、`registryKey` 是参考值，界面上带「≈」，**不要当成确切的安装时间**。Windows Installer 产品的 `registered` 是最后一次修补的时间 |
| `keyWriteDate` | 可选，`yyyy-MM-dd` | 注册表项最后写入的日期：安装，或最近一次更新 / 修复 |
| `description` | 可选，包管理器登记的说明 | 第一行是 id 与摘要 |
| `componentId` | 可选 | 运行时组件在它的管理器那里的 id（npm 包名、扩展 id、发行名） |

v2.30 及以前导出的清单没有 `installDateSource`：其中有日期的项读作 `registered`。

**运行时安装的包与扩展。** 没有安装程序、没有 Uninstall 键的东西，读的是各自管理器的
登记文件，`sources` 多 8 个取值：

| `sources` 取值 | 是什么 | 读哪里 |
|---|---|---|
| `VscodeExt` | VS Code 扩展 | `%USERPROFILE%\.vscode\extensions\extensions.json` |
| `NpmGlobal` / `PnpmGlobal` / `YarnGlobal` / `BunGlobal` | 各 Node 包管理器的全局包 | 各自的全局 `node_modules` |
| `PythonPkg` / `UvTool` | Python 包、uv 工具 | 各 Python 的 site-packages、用户 site、uv 的工具目录 |
| `BrowserExt` | Chrome / Edge 里用户装的扩展 | 各浏览器的用户配置 |

- 一项是不是这类东西：`sources` 含上面任一取值（分类 id 是 `vscodeext`、`nodepkg`、`pypkg`、
  `browserext` 四个之一）。
- `summary.total` **包含**它们，所以它不再等于程序数：程序数 = `total − components`。
  `totalBytes` 仍然只是程序与商店应用的，组件的体积在 `componentBytes`。
- 命令行汇总行相应改了写法：
  `[inventory] 共 N 项 / X（程序 P，包与扩展 C；注册表 …，商店应用 …，未分类 …），用时 … ms`。
  **要数软件，读「程序 P」。**
- Python 包的 `sizeBytes` 来自 `RECORD`（`Estimated`）；其余组件是磁盘实测，整页测量有总时限，
  没来得及量的项为 `Unknown`。
- **`compare` 也核对它们**：旧电脑清单里的扩展和包，新电脑没有时列为 `MISSING`。它们没有安装
  程序，AI 侧给出各自管理器的命令（`npm i -g`、`code --install-extension`、`pip install`…），
  不是 `winget`。不想核对时用 `inventory --no-components` 导出旧机清单。
- `uninstall.method` 多两种：`npm`（`npm uninstall -g <包名>`）、`vscode`
  （`code --uninstall-extension <扩展 id>`）。pip / uv / pnpm / yarn / bun / 浏览器扩展是 `none`，
  `hints` 带「不可卸载」。
- 镜像 `ai\results-software.jsonl` 里同样有这些行（`category` 是上面四个分类之一），`detail`
  里有带来源的安装日期和「说明」；会话缓存 `cache\results-6.json` 每行多一个可选的 `dateApprox`。
- 界面上 MiniSys 只执行这两类组件的卸载；**命令行仍然没有 `uninstall`**，AI 侧也不要替用户执行
  `pip uninstall`——MiniSys 不核对包之间的依赖，卸掉一个可能弄坏依赖它的包，这个判断留给用户。
