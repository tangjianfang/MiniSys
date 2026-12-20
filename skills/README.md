# MiniSys skills

## minisys-cleanup — 磁盘清理与软件盘点（AI 清理代理）

驱动 MiniSys CLI 完成三件事：

- **清理**（`scan/search/delete/status`）："扫描 → 评估 → 审核报表 → 用户勾选 →
  受控删除"的完整回路。
- **软件盘点与换电脑核对**（v2.29，`inventory/compare`，只读）：本机已安装软件
  清单与分类报表；换电脑时拿旧电脑的清单在新电脑上逐项核对缺失与版本差异。
- **卸载建议**（v2.30，只读）：清单每一项带卸载方式与参考信息（`uninstall.method`、
  `hints`、`installedDays`：能否静默、是否建议保留、是否在运行、有无服务/驱动/自启）。
  AI 据此给建议、指出风险；卸载本身在 MiniSys 界面「软件清单」页逐项确认，
  **CLI 没有 `uninstall`，`delete` 也不接受软件清单**。
- **包与扩展、日期来源**（v2.31，只读）：清单还列运行时安装的包与扩展（npm 等全局包、
  pip 包、VS Code 扩展、浏览器扩展）；安装日期带来源，「≈」是参考值。界面里可卸载
  npm 包与 VS Code 扩展，静默卸载有进度条。

含安全审计（AUDIT-*.md）与 5 个实测脚本：
deep_dir_audit / build_tree_audit / report_html / cache_sizes / safe_delete。

**两个位置，一份源码**：
- 本仓库 `skills/minisys-cleanup/` —— 源码与版本化备份（改这里 → 提交推送）。
- `~/.agents/skills/minisys-cleanup/`（Windows: `%USERPROFILE%\.agents\skills\`）
  —— 本机生效副本（ZCode 用户级 skill，任意会话可触发）。

修改后同步（PowerShell，仓库根目录）：
```powershell
Copy-Item -Recurse -Force skills\minisys-cleanup\* "$env:USERPROFILE\.agents\skills\minisys-cleanup\"
```
