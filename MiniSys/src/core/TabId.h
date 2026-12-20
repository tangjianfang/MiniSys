#pragma once

namespace minisys {

// Identifies a main-window tab. Lives in core/ so that SessionService and
// presenters share one definition (MainWindow no longer owns it).
// The VALUES are persisted (settings' lastTab) and name the result caches:
// append new tabs, never renumber.
enum class TabId : int {
    Junk = 0,
    Search = 1,        // v2.3: Everything-style instant file search
    LargeFiles = 2,
    Apps = 3,
    FolderTree = 4,
    History = 5,
    Software = 6,      // v2.29: 已安装软件清单（只读）
    Count
};

// v2.29: the order of the tab strip is no longer the enum order — 软件清单
// sits after 应用迁移 although its value comes last. Every TabCtrl index
// (SetCurSel / GetCurSel / TCN_SELCHANGE) is a DISPLAY index and goes through
// these two; TabId values are what gets stored.
constexpr TabId kTabDisplayOrder[] = {
    TabId::Junk, TabId::Search, TabId::LargeFiles, TabId::Apps,
    TabId::Software, TabId::FolderTree, TabId::History,
};
constexpr int kTabDisplayCount =
    static_cast<int>(sizeof(kTabDisplayOrder) / sizeof(kTabDisplayOrder[0]));
static_assert(kTabDisplayCount == static_cast<int>(TabId::Count), "one display slot per tab");

inline int DisplayIndexOf(TabId tab) {
    for (int i = 0; i < kTabDisplayCount; ++i) {
        if (kTabDisplayOrder[i] == tab) return i;
    }
    return -1;
}

inline TabId TabFromDisplayIndex(int i) {
    return (i >= 0 && i < kTabDisplayCount) ? kTabDisplayOrder[i] : TabId::Junk;
}

} // namespace minisys
