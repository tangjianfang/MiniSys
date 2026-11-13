#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace minisys {

// v2.25 (user request): ONE global scan scope, configured in the 设置
// dialog and persisted in settings.json — which fixed disks to operate on
// (checkbox per detected drive, default ALL) plus optional extra folders /
// files. Applies to: 文件搜索 (index build), 大文件/去重, 文件夹分析 and
// the dev-build-cache discovery inside 垃圾清理. Rule-fixed locations
// (browser/system caches) are unaffected — they live wherever the user
// profile lives.
namespace Scope {

// Selected drive roots ("C:\", "D:\", …). Defaults to every fixed drive;
// a degenerate/unknown selection also falls back to all (we never scan
// nothing silently).
std::vector<std::wstring> Drives();

// True when `letter` (any case) is inside the current selection. Always
// true when no explicit selection exists (default: all).
bool DriveSelected(wchar_t letter);

// The user's extra folders/files from 设置, filtered to what still exists
// on disk. Absolute paths only.
std::vector<std::filesystem::path> ExtraPaths();

// Short human description for info lines: "全部固定磁盘" or "C: D:".
std::wstring Describe();

// Test seam: force the scope without touching settings.json. Empty drives
// string restores the default (all drives).
void SetForTesting(const std::wstring& drives,
                   const std::vector<std::wstring>& paths);

} // namespace Scope
} // namespace minisys
