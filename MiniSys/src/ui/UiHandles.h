#pragma once
#include <windows.h>

namespace minisys {

// Snapshot of the main window's control handles. MainWindow builds it during
// OnCreate and hands copies to the presenters, which use it for rendering.
// Plain values only — the controls remain owned by MainWindow.
struct UiHandles {
    HWND main = nullptr;         // main window
    HWND tab = nullptr;          // tab control
    HWND list = nullptr;         // ListView (all tabs except FolderTree)
    HWND tree = nullptr;         // TreeView (FolderTree tab)
    HWND status = nullptr;       // status bar
    HWND progress = nullptr;     // progress bar (marquee while scanning)
    HWND scan = nullptr;         // "扫描" button
    HWND exec = nullptr;         // "执行选中操作" button
    HWND undo = nullptr;         // "撤销选中(历史)" button
    HWND emptyQ = nullptr;       // "清空隔离区" button (History)
    HWND open = nullptr;         // "打开所在位置" button
    HWND targetBtn = nullptr;    // "选择迁移目标盘…" (Apps)
    HWND advancedChk = nullptr;  // symlink checkbox (Apps)
    HWND info = nullptr;         // info label
    HWND lblMinSize = nullptr;   // LargeFiles settings labels
    HWND lblMinSizeUnit = nullptr;
    HWND lblFileType = nullptr;
    HWND editMinSize = nullptr;  // LargeFiles settings edits
    HWND editFileType = nullptr;
    // v2.25: the drive-scope edit is gone — the global 设置 dialog owns
    // drive selection now (core/Scope.h).
    HWND btnDrives = nullptr;    // v2.25: "扫描盘 ▾" picker (大文件/应用迁移/文件夹分析)
    HWND editSearch = nullptr;   // v2.3: instant search box
    HWND chkMatchPath = nullptr; // v2.3: match full path toggle
    HWND lblSearch = nullptr;    // v2.3: "搜索:" label
    HWND btnQuickFilter = nullptr; // v2.6: quick-filter preset menu button
    HWND about = nullptr;        // 关于 button (always visible, right-aligned)
    HWND settings = nullptr;     // v2.25: 设置 button (next to 关于)
    // v2.29: 软件清单 page (read-only inventory). The filter row reuses
    // editSearch / lblSearch; the page's filter text and the search tab's
    // query are swapped in and out by MainWindow::OnTabChanged.
    HWND dash = nullptr;         // owner-drawn summary strip (ui/Dashboard.h)
    HWND swExportJson = nullptr; // "导出清单 JSON…"
    HWND swExportHtml = nullptr; // "导出报表 HTML…"
    HWND swCompare = nullptr;    // "迁移对比…"
    HWND swCategory = nullptr;   // "分类 ▾" picker
    HWND swUninstall = nullptr;  // v2.30: "卸载…" (selected rows, else the filtered view)
};

} // namespace minisys
