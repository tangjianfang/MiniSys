# MiniSys skills

## minisys-cleanup — 磁盘清理（AI 清理代理）

驱动 MiniSys CLI（`scan/search/delete/status`）完成"扫描 → 评估 → 审核报表 →
用户勾选 → 受控删除"的完整清理回路。含安全审计（AUDIT-*.md）与 5 个实测脚本：
deep_dir_audit / build_tree_audit / report_html / cache_sizes / safe_delete。

**两个位置，一份源码**：
- 本仓库 `skills/minisys-cleanup/` —— 源码与版本化备份（改这里 → 提交推送）。
- `~/.agents/skills/minisys-cleanup/`（Windows: `%USERPROFILE%\.agents\skills\`）
  —— 本机生效副本（ZCode 用户级 skill，任意会话可触发）。

修改后同步（PowerShell，仓库根目录）：
```powershell
Copy-Item -Recurse -Force skills\minisys-cleanup\* "$env:USERPROFILE\.agents\skills\minisys-cleanup\"
```
