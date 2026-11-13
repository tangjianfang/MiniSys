#pragma once
#include <windows.h>

#include <string>
#include <vector>

namespace minisys {
namespace settings_dlg {

// v2.25 (user request): the 设置 menu — one place that shows and changes
// WHAT the app operates on (drive checkboxes generated from the fixed
// drives actually present, default all checked, plus optional extra
// folders/files) and offers direct access to every operation tab.
struct Result {
    bool ok = false;                 // 确定 pressed
    std::wstring drives;             // "C;D" — empty = all fixed drives
    std::vector<std::wstring> paths; // validated absolute paths
    size_t droppedPaths = 0;         // entries removed (not absolute/missing)
    int switchTab = -1;              // TabId to jump to, -1 = stay
};

// Modal. Owner is disabled while the dialog runs (same hand-rolled pump
// pattern as the legacy roots editor — see MainWindow.cpp history).
Result Show(HWND owner, HINSTANCE inst,
            const std::wstring& currentDrives,
            const std::vector<std::wstring>& currentPaths);

} // namespace settings_dlg
} // namespace minisys
