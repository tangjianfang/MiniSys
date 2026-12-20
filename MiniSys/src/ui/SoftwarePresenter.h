#pragma once
#include "core/TabId.h"
#include "ui/Dashboard.h"
#include "ui/Presenters.h"

#include <windows.h>
#include <commctrl.h>

#include <utility>
#include <vector>

namespace minisys {

// v2.29: the 软件清单 page. Rows stay READ-ONLY for the delete pipeline — it
// deliberately does NOT derive from ListTabPresenter, so every checkbox /
// execute / preview path in MainWindow (which dynamic_casts to
// ListTabPresenter) is a no-op here, on top of the rows being
// RiskLevel::InfoOnly (docs/DESIGN-v2.29 §只读).
// v2.30: uninstalling goes its own way — MainWindow::OnSoftwareUninstall →
// uninstall_dlg → SoftwareUninstall::Run, never through OnExecute / AiDelete.
class SoftwarePresenter : public TabPresenter {
public:
    explicit SoftwarePresenter(UiHandles ui);

    std::unique_ptr<Scanner> BuildScanner() override;
    void Refresh() override;
    void OnScanDone() override;
    void OnColumnClick(int col) override;
    void OnItemActivated(int row) override;
    bool SupplyDispInfo(NMLVDISPINFOW* di) override;

    // Filters (UI thread); either one re-renders the list.
    void SetTextFilter(const std::wstring& text);
    void SetCategoryFilter(const std::wstring& categoryId);   // "" = all
    const std::wstring& TextFilter() const { return textFilter_; }
    const std::wstring& CategoryFilter() const { return category_; }

    // Rows currently listed (after both filters, in display order).
    const std::vector<ScanItem>& Snapshot() const { return view_; }
    // Everything the page holds, before any filter.
    const std::vector<ScanItem>& AllRows() const { return all_; }
    const ScanItem* ItemAtRow(int row) const;

    // The summary strip over the rows that pass the TEXT filter — the
    // category filter narrows the list, not the overview.
    dashboard::Model Dashboard() const;

    // (id, label) of every category a row can be put in: the built-in table,
    // then the user's own ones ("u_…") found in `rows`.
    static std::vector<std::pair<std::wstring, std::wstring>> CategoryMenu(
        const std::vector<ScanItem>& rows);

    // 右键「归类为」: persists the override (software-categories.json) and
    // rewrites every row with the same match key in place — no rescan needed.
    // Returns how many rows changed (0 = nothing saved).
    size_t AssignCategory(const std::wstring& matchKey, const std::wstring& categoryId);

    // "u_<label>" for a user-typed category name; "" when the name is unusable.
    static std::wstring CustomCategoryId(const std::wstring& label);

    // The page's columns: 分类 / 名称 / 版本 / 发布者 / 大小 / 安装日期 / 来源 / 参考.
    static const std::vector<std::pair<const wchar_t*, int>>& Columns();

private:
    void ApplyFilters();      // all_ → view_ (both filters, then the sort)
    void Render();
    std::wstring CellText(const ScanItem& it, int col) const;

    UiHandles ui_;
    std::vector<ScanItem> all_;         // everything the service holds for this tab
    std::vector<ScanItem> view_;        // after both filters, in display order
    std::vector<std::wstring> cells_;   // pre-rendered texts, Columns().size() per row
    std::wstring textFilter_;
    std::wstring category_;
    int sortCol_ = -1;                  // -1 = the scan's own order
    bool sortAsc_ = false;
};

} // namespace minisys
