#include "ui/SoftwarePresenter.h"

#include "core/SessionService.h"
#include "core/SoftwareInventory.h"
#include "core/SoftwareScanner.h"
#include "res/resource.h"
#include "res/version.h"
#include "ui/Layout.h"
#include "util/StringUtils.h"

#include <algorithm>

namespace minisys {

namespace {

// Same rule as the report's SOURCE_LABEL (report_template.inc).
std::wstring SourceLabel(const std::wstring& sources) {
    static const std::pair<const wchar_t*, const wchar_t*> kMap[] = {
        { L"Arp64", L"系统(64位)" }, { L"Arp32", L"系统(32位)" },
        { L"ArpUser", L"当前用户" }, { L"Appx", L"商店应用" },
        // v2.31: packages and extensions installed at run time
        { L"VscodeExt", L"VS Code 扩展" }, { L"NpmGlobal", L"npm 全局" },
        { L"PnpmGlobal", L"pnpm 全局" }, { L"YarnGlobal", L"yarn 全局" },
        { L"BunGlobal", L"bun 全局" }, { L"PythonPkg", L"Python 包" },
        { L"UvTool", L"uv 工具" }, { L"BrowserExt", L"浏览器扩展" },
    };
    const std::wstring list = L"," + sources + L",";
    std::wstring out;
    for (const auto& m : kMap) {
        if (list.find(std::wstring(L",") + m.first + L",") == std::wstring::npos) continue;
        if (!out.empty()) out += L"+";
        out += m.second;
    }
    return out;
}

// The 安装日期 column: the scan stores the date as a FILETIME at local
// midnight; "" when the registry registered none.
std::wstring DateText(uint64_t filetime) {
    if (filetime == 0) return {};
    ULARGE_INTEGER ul{};
    ul.QuadPart = filetime;
    FILETIME ft{};
    ft.dwLowDateTime = ul.LowPart;
    ft.dwHighDateTime = ul.HighPart;
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&ft, &st)) return {};
    return FormatW(L"%04u-%02u-%02u", static_cast<unsigned>(st.wYear),
                   static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay));
}

} // namespace

SoftwarePresenter::SoftwarePresenter(UiHandles ui)
    : TabPresenter(TabId::Software), ui_(ui) {}

const std::vector<std::pair<const wchar_t*, int>>& SoftwarePresenter::Columns() {
    // v2.30: 参考 added (the first three hint tags); the older columns gave
    // up a little width so the eight still fit a default-sized window.
    // v2.31: 安装日期 grew by the "≈" of a fallback date, 分类 by the longer
    // names of the package categories ("Node 全局包").
    static const std::vector<std::pair<const wchar_t*, int>> kCols = {
        { L"分类", 108 }, { L"名称", 216 }, { L"版本", 104 }, { L"发布者", 144 },
        { L"大小", 84 },   { L"安装日期", 104 }, { L"来源", 96 }, { L"参考", 204 },
    };
    return kCols;
}

// The filter matches the 参考 tags too: typing 运行中 or 可静默 narrows the
// list to what the last scan found running / quiet-uninstallable.
std::wstring SearchHaystack(const ScanItem& it) {
    return ToLower(it.title + L" " + it.publisher + L" " + it.version + L" " +
                   it.path.wstring() + L" " + it.hints + L" " +
                   SoftwareInventory::CategoryLabel(it.category));
}

// The 参考 column: the scan stores every tag joined by " · "; the column has
// room for the first three (the most important ones, in scan order). The
// rest are in 软件详情 and the report.
std::wstring HintsCell(const std::wstring& hints) {
    std::wstring out;
    size_t shown = 0;
    for (size_t at = 0; at < hints.size() && shown < 3;) {
        const size_t next = hints.find(L" · ", at);
        if (!out.empty()) out += L" · ";
        out += hints.substr(at, next == std::wstring::npos ? std::wstring::npos : next - at);
        ++shown;
        if (next == std::wstring::npos) break;
        at = next + 3;
    }
    return out;
}

std::unique_ptr<Scanner> SoftwarePresenter::BuildScanner() {
    InventoryConfig cfg;
    cfg.toolVersion = MINISYS_VERSION_TITLE;
    return std::make_unique<SoftwareScanner>(std::move(cfg));
}

const ScanItem* SoftwarePresenter::ItemAtRow(int row) const {
    if (row < 0 || static_cast<size_t>(row) >= view_.size()) return nullptr;
    return &view_[static_cast<size_t>(row)];
}

void SoftwarePresenter::Refresh() {
    all_ = SessionService::Instance().Results(TabId::Software);
    ApplyFilters();
    Render();
}

void SoftwarePresenter::OnScanDone() {
    Refresh();
}

void SoftwarePresenter::SetTextFilter(const std::wstring& text) {
    if (textFilter_ == text) return;
    textFilter_ = text;
    ApplyFilters();
    Render();
}

void SoftwarePresenter::SetCategoryFilter(const std::wstring& categoryId) {
    if (category_ == categoryId) return;
    category_ = categoryId;
    ApplyFilters();
    Render();
}

void SoftwarePresenter::ApplyFilters() {
    view_.clear();
    const std::wstring q = ToLower(textFilter_);
    for (const auto& it : all_) {
        if (!category_.empty() && it.category != category_) continue;
        if (!q.empty()) {
            if (SearchHaystack(it).find(q) == std::wstring::npos) continue;
        }
        view_.push_back(it);
    }

    if (sortCol_ < 0) return;   // the scan's own order: category, then name
    const bool asc = sortAsc_;
    auto less = [asc](const auto& a, const auto& b) { return asc ? a < b : b < a; };
    // A value nobody registered (no version, no date, no size) stays at the
    // end whichever way the column is sorted — a dash on top of a descending
    // list reads as "the largest".
    auto knownFirst = [](bool aKnown, bool bKnown) { return aKnown && !bKnown; };
    switch (sortCol_) {
        case 0:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                return less(ToLower(SoftwareInventory::CategoryLabel(a.category)),
                            ToLower(SoftwareInventory::CategoryLabel(b.category)));
            });
            break;
        case 1:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                return less(ToLower(a.title), ToLower(b.title));
            });
            break;
        case 2:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                if (a.version.empty() || b.version.empty()) {
                    return knownFirst(!a.version.empty(), !b.version.empty());
                }
                return asc ? SoftwareInventory::VersionLess(a.version, b.version)
                           : SoftwareInventory::VersionLess(b.version, a.version);
            });
            break;
        case 3:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                return less(ToLower(a.publisher), ToLower(b.publisher));
            });
            break;
        case 4:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                if (!a.sizeBytes || !b.sizeBytes) {
                    return knownFirst(a.sizeBytes != 0, b.sizeBytes != 0);
                }
                return less(a.sizeBytes, b.sizeBytes);
            });
            break;
        case 5:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                if (!a.createTime || !b.createTime) {
                    return knownFirst(a.createTime != 0, b.createTime != 0);
                }
                return less(a.createTime, b.createTime);
            });
            break;
        case 6:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                return less(a.sources, b.sources);
            });
            break;
        case 7:
            std::stable_sort(view_.begin(), view_.end(), [&](const ScanItem& a, const ScanItem& b) {
                if (a.hints.empty() || b.hints.empty()) {
                    return knownFirst(!a.hints.empty(), !b.hints.empty());
                }
                return less(a.hints, b.hints);
            });
            break;
        default:
            break;
    }
}

std::wstring SoftwarePresenter::CellText(const ScanItem& it, int col) const {
    switch (col) {
        case 0:  return SoftwareInventory::CategoryLabel(it.category);
        case 1:  return it.title;
        case 2:  return it.version.empty() ? L"—" : it.version;
        case 3:  return it.publisher;
        case 4:  return it.sizeBytes ? FormatSize(it.sizeBytes) : std::wstring(L"—");
        case 5:  {
            // Same dash as an unknown version or size. A fallback date
            // (v2.31: the folder's creation or the key's last write) gets "≈".
            const std::wstring d = DateText(it.createTime);
            return d.empty() ? std::wstring(L"—") : (it.dateApprox ? L"≈ " : L"") + d;
        }
        case 7:  return HintsCell(it.hints);
        default: return SourceLabel(it.sources);
    }
}

void SoftwarePresenter::Render() {
    const auto& cols = Columns();
    const int n = static_cast<int>(cols.size());
    // Keep the widths the user dragged while the column set is unchanged.
    HWND hdr = ListView_GetHeader(ui_.list);
    const int oldCount = hdr ? Header_GetItemCount(hdr) : 0;
    std::vector<int> oldWidths;
    for (int i = 0; i < oldCount; ++i) {
        oldWidths.push_back(ListView_GetColumnWidth(ui_.list, i));
    }
    listui::SetListColumns(ui_.list, cols);
    if (oldCount == n) {
        for (int i = 0; i < n; ++i) {
            if (oldWidths[i] > 0) ListView_SetColumnWidth(ui_.list, i, oldWidths[i]);
        }
    }
    listui::UpdateHeaderSortArrows(ui_.list, sortCol_, sortAsc_);

    // v2.16d lesson: bounds-check every cells_ access (SupplyDispInfo does).
    cells_.assign(view_.size() * static_cast<size_t>(n), std::wstring());
    for (size_t r = 0; r < view_.size(); ++r) {
        for (int c = 0; c < n; ++c) {
            cells_[r * static_cast<size_t>(n) + static_cast<size_t>(c)] = CellText(view_[r], c);
        }
    }
    // LVM_SETITEMCOUNT keeps comctl's selection — clear rows selected on
    // another tab (the shared ListView).
    ListView_SetItemState(ui_.list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    SendMessageW(ui_.list, LVM_SETITEMCOUNT, static_cast<WPARAM>(view_.size()), 0);
    if (ui_.dash) InvalidateRect(ui_.dash, nullptr, TRUE);
}

bool SoftwarePresenter::SupplyDispInfo(NMLVDISPINFOW* di) {
    const int row = di->item.iItem;
    if (row < 0 || static_cast<size_t>(row) >= view_.size()) return false;
    if (di->item.mask & LVIF_TEXT) {
        const size_t n = Columns().size();
        const int col = di->item.iSubItem;
        if (col < 0 || static_cast<size_t>(col) >= n) return false;
        const size_t idx = static_cast<size_t>(row) * n + static_cast<size_t>(col);
        // Out of range: answer with an empty cell, never crash the callback.
        if (idx >= cells_.size()) {
            di->item.pszText[0] = L'\0';
            return true;
        }
        wcsncpy_s(di->item.pszText, di->item.cchTextMax, cells_[idx].c_str(), _TRUNCATE);
    }
    return true;
}

void SoftwarePresenter::OnColumnClick(int col) {
    // Same contract as the other list pages: click again to reverse.
    if (sortCol_ == col) sortAsc_ = !sortAsc_;
    else { sortCol_ = col; sortAsc_ = false; }
    ApplyFilters();
    Render();
}

void SoftwarePresenter::OnItemActivated(int row) {
    const ScanItem* it = ItemAtRow(row);
    if (!it || !ui_.main) return;
    // v2.30: 软件详情 belongs to MainWindow (it offers 卸载…, which needs the
    // dialog); the activated row is the selected one.
    PostMessageW(ui_.main, WM_COMMAND, MAKEWPARAM(IDM_SW_DETAIL, 0), 0);
}

dashboard::Model SoftwarePresenter::Dashboard() const {
    std::vector<ScanItem> base;
    const std::wstring q = ToLower(textFilter_);
    for (const auto& it : all_) {
        if (!q.empty() && SearchHaystack(it).find(q) == std::wstring::npos) continue;
        base.push_back(it);
    }
    return dashboard::Build(base, category_, !all_.empty() && base.empty());
}

std::vector<std::pair<std::wstring, std::wstring>> SoftwarePresenter::CategoryMenu(
    const std::vector<ScanItem>& rows) {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    for (const auto& c : SoftwareInventory::BuiltinCategories()) out.push_back(c);
    // The user's own categories, in first-seen order.
    for (const auto& it : rows) {
        if (it.category.rfind(L"u_", 0) != 0) continue;
        bool known = false;
        for (const auto& c : out) known = known || c.first == it.category;
        if (!known) out.emplace_back(it.category, SoftwareInventory::CategoryLabel(it.category));
    }
    return out;
}

std::wstring SoftwarePresenter::CustomCategoryId(const std::wstring& label) {
    // The id is "u_" + the label itself, so the name must not contain the
    // characters that would make the JSON key or the menu ambiguous.
    std::wstring name;
    for (wchar_t c : label) {
        if (c < 0x20 || wcschr(L"\"\\", c)) continue;
        name += c;
    }
    const size_t b = name.find_first_not_of(L" \t");
    if (b == std::wstring::npos) return {};
    const size_t e = name.find_last_not_of(L" \t");
    const std::wstring trimmed = name.substr(b, e - b + 1);
    if (trimmed.size() > 24) return {};
    return L"u_" + trimmed;
}

size_t SoftwarePresenter::AssignCategory(const std::wstring& matchKey,
                                         const std::wstring& categoryId) {
    if (matchKey.empty() || categoryId.empty()) return 0;
    if (!SoftwareInventory::SaveCategoryOverride(matchKey, categoryId)) return 0;
    const std::wstring label = SoftwareInventory::CategoryLabel(categoryId);
    size_t changed = 0;
    for (auto& it : all_) {
        if (!IEquals(it.uid, matchKey)) continue;
        it.category = categoryId;
        // detail's first line is the category label (SoftwareScanner::ToItems).
        const size_t nl = it.detail.find(L'\n');
        it.detail = label + (nl == std::wstring::npos ? L"" : it.detail.substr(nl));
        ++changed;
    }
    if (changed) {
        SessionService::Instance().StoreResults(TabId::Software, all_);
        SessionService::Instance().PersistResults(TabId::Software);
        ApplyFilters();
        Render();
    }
    return changed;
}

} // namespace minisys
