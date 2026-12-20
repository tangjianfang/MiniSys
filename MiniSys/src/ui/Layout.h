#pragma once
#include "ui/UiHandles.h"

namespace minisys {

// Positions all child controls for the current window size.
// showSettings = whether the LargeFiles settings row is visible;
// showSearch  = whether the instant-search row is visible (v2.3);
// showDrives  = whether the 扫描盘 picker is visible (v2.25: LargeFiles /
//               Apps / FolderTree — on the latter two it is the row's only
//               control, left-aligned);
// showSoftware = the 软件清单 page (v2.29): export buttons on the action row,
//               the filter row, and the summary strip above the list.
void LayoutWindow(const UiHandles& ui, int clientW, int clientH,
                  bool showSettings, bool showSearch = false,
                  bool showDrives = false, bool showSoftware = false);

// v2.29: height of the 软件清单 summary strip (logical px at 96 dpi): the
// bar block's 7 rows plus the "还有 N 个分类" line, 14px each, and the
// card's padding.
constexpr int kSoftwareDashHeight = 132;

// REVIEW-UI P2 (L-12): shared DPI scaling for callers outside this file
// (column widths in Presenters/Controls, status-bar parts in MainWindow).
// 96 DPI = identity.
int UiScale(HWND hwnd, int v);

} // namespace minisys
