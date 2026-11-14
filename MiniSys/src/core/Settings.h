#pragma once
#include <string>
#include <vector>

namespace minisys {

// REVIEW P2 (08-F11/F9): persisted user settings — everything used to reset
// on every launch (migration target, symlink mode, large-file filters) and
// the exclusion list ("永不清理此文件夹") had nowhere to live.
struct Settings {
    std::wstring migrateTargetRoot;
    bool useSymlink = false;
    int largeFilesMinMB = 100;
    std::wstring largeFilesExtFilter;   // ".mp4;.mkv"
    // v2.25: global "扫描盘" selection ("C;D"), shared by 大文件 / 应用迁移 /
    // 文件夹分析. Empty = each tab's own default (all fixed drives, except
    // 应用迁移 = system drive). Replaces the v2.24 largeFilesDrives edit box;
    // Load() still reads that legacy key when scanDrives is absent.
    std::wstring scanDrives;
    std::vector<std::wstring> exclusions;   // user-protected paths
    // v2.9 session-restore: the search box / match-path toggle / active tab
    // come back exactly as left, so nothing has to be retyped or re-run.
    std::wstring lastSearchQuery;       // "ext:pdb readme" …
    bool searchMatchPath = false;
    int lastTab = 0;                    // TabId value
    // v2.11 (磁盘瘦身助手): extra roots for the dev-build-cache scan, in
    // addition to the auto-detected conventional ones on every fixed drive.
    std::wstring devCacheRoots;         // "D:\\projects;E:\\code"
    // v2.25 (设置菜单): the GLOBAL scan scope — which fixed drives the
    // operations run on (empty = all), plus optional extra folders/files.
    // Applies to 文件搜索(索引)/大文件/文件夹分析/开发缓存; see core/Scope.h.
    std::wstring scopeDrives;           // "C;D" — empty = all fixed drives
    std::vector<std::wstring> scopePaths;   // extra absolute folders/files

    static Settings Load();                    // %LOCALAPPDATA%\MiniSys\settings.json
    void Save() const;                         // atomic (temp + rename)
    static std::wstring SettingsPath();
};

} // namespace minisys
