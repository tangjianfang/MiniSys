// v2.29: the 软件清单 page's headless logic — the filters, the sort, the
// category menu and 归类为, the summary strip's model — plus the two things
// that make the page read-only by construction (SoftwareScanner's rows are
// InfoOnly; SoftwarePresenter is not a ListTabPresenter, so every checkbox /
// execute path in MainWindow is a no-op here). Same style as PresenterTests:
// UiHandles all nullptr, the Win32 macros are no-ops against NULL.
#include <gtest/gtest.h>

#include "core/SessionService.h"
#include "core/SoftwareInventory.h"
#include "core/SoftwareScanner.h"
#include "ui/Dashboard.h"
#include "ui/Layout.h"
#include "ui/SoftwarePresenter.h"
#include "util/StringUtils.h"

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

namespace minisys {
namespace {

// A row as SoftwareScanner::ToItems would build it. `size` 0 = unknown.
ScanItem Row(const wchar_t* uid, const wchar_t* title, const wchar_t* version,
             const wchar_t* publisher, const wchar_t* category,
             const wchar_t* sources = L"Arp64", unsigned long long size = 0) {
    ScanItem it;
    it.uid = uid;
    it.title = title;
    it.version = version;
    it.publisher = publisher;
    it.sources = sources;
    it.category = category;
    // The pseudo-path a row without a registered location carries.
    std::wstring src(sources);
    const size_t comma = src.find(L',');
    if (comma != std::wstring::npos) src.resize(comma);
    it.path = L"software:" + ToLower(src) + L"/" + uid;
    it.sizeBytes = size;
    it.detail = SoftwareInventory::CategoryLabel(category) + L"\n发布者: " + publisher;
    it.riskLevel = RiskLevel::InfoOnly;
    it.strategy = CleanStrategy::InfoOnly;
    return it;
}

// Six products a real machine might have: two dev tools (one with two
// versions), a game, a media player, and one nobody classified.
std::vector<ScanItem> SampleRows() {
    return {
        Row(L"python (64-bit)", L"Python 3.12.10 (64-bit)", L"3.12.10",
            L"Python Software Foundation", L"dev", L"Arp64", 100),
        Row(L"python (64-bit)", L"Python 3.13.7 (64-bit)", L"3.13.7",
            L"Python Software Foundation", L"dev", L"Arp64", 200),
        Row(L"git", L"Git", L"2.45.1", L"The Git Development Community", L"dev", L"Arp64", 300),
        Row(L"steam", L"Steam", L"2024.11.15.0", L"Valve Corporation", L"game", L"ArpUser", 50),
        Row(L"vlc media player", L"VLC media player", L"3.0.20", L"VideoLAN", L"media",
            L"Arp32,ArpUser", 40),
        Row(L"bobs widget", L"Bobs Widget", L"1.0", L"Nobody", L"other", L"Appx", 0),
    };
}

std::vector<std::wstring> Titles(const SoftwarePresenter& p) {
    std::vector<std::wstring> out;
    for (const auto& it : p.Snapshot()) out.push_back(it.title);
    return out;
}

class SoftwarePageTests : public ::testing::Test {
protected:
    void SetUp() override {
        base_ = fs::temp_directory_path() /
                (L"minisys-swpage-" + std::to_wstring(::GetTickCount()));
        fs::create_directories(base_);
        // 归类 rewrites the session's rows and persists them: keep both the
        // cache and software-categories.json away from the real ones.
        SessionService::SetCacheDirForTesting(base_);
        SoftwareInventory::SetOverridesPathForTesting(
            base_ / L"software-categories.json");
    }
    void TearDown() override {
        SessionService::Instance().StoreResults(TabId::Software, {});
        SessionService::SetCacheDirForTesting({});
        SoftwareInventory::SetOverridesPathForTesting({});
        std::error_code ec;
        fs::remove_all(base_, ec);
    }
    fs::path base_;
};

// ---- read-only by construction ------------------------------------------------------

TEST_F(SoftwarePageTests, ThePresenterIsNotAListPresenter) {
    SoftwarePresenter p(UiHandles{});
    TabPresenter* base = &p;
    // MainWindow dynamic_casts to ListTabPresenter for every checkbox,
    // execute, preview and verify path: null here means all of them no-op.
    EXPECT_EQ(dynamic_cast<ListTabPresenter*>(base), nullptr);
    EXPECT_EQ(base->Tab(), TabId::Software);
}

TEST_F(SoftwarePageTests, ScannerRowsAreDisplayOnly) {
    SoftwareEntry e;
    e.matchKey = L"git";
    e.name = L"Git";
    e.version = L"2.45.1";
    e.publisher = L"The Git Development Community";
    e.category = L"dev";
    e.installDate = L"2024-03-15";
    e.sources = { SoftwareSource::Arp64, SoftwareSource::Appx };

    SoftwareEntry moved = e;
    moved.matchKey = L"big app";
    moved.name = L"Big App";
    moved.installDate.clear();                         // this one registered no date
    moved.installLocation = L"C:\\Program Files\\Big App";
    moved.reparseTarget = L"D:\\MigratedApps\\Big App";
    moved.sizeBytes = 4096;

    const std::vector<ScanItem> rows = SoftwareScanner::ToItems({ e, moved });
    ASSERT_EQ(rows.size(), 2u);
    for (const auto& it : rows) {
        EXPECT_EQ(it.riskLevel, RiskLevel::InfoOnly);
        EXPECT_EQ(it.strategy, CleanStrategy::InfoOnly);
        EXPECT_FALSE(it.recommended);
    }
    // The columns' data, and the JSON spellings the report uses.
    EXPECT_EQ(rows[0].uid, L"git");
    EXPECT_EQ(rows[0].title, L"Git");
    EXPECT_EQ(rows[0].version, L"2.45.1");
    EXPECT_EQ(rows[0].publisher, L"The Git Development Community");
    EXPECT_EQ(rows[0].category, L"dev");
    EXPECT_EQ(rows[0].sources, L"Arp64,Appx");
    EXPECT_EQ(rows[0].path.wstring(), L"software:arp64/git@2.45.1");   // no location registered
    EXPECT_NE(rows[0].createTime, 0u);                                   // 2024-03-15
    EXPECT_EQ(rows[0].detail.substr(0, rows[0].detail.find(L'\n')), L"开发工具");
    EXPECT_NE(rows[0].detail.find(L"安装日期: 2024-03-15"), std::wstring::npos);
    // The junction is explained, so 打开安装目录 can refuse politely.
    EXPECT_EQ(rows[1].path.wstring(), L"C:\\Program Files\\Big App");
    EXPECT_NE(rows[1].detail.find(L"Junction"), std::wstring::npos);
    EXPECT_NE(rows[1].detail.find(L"D:\\MigratedApps\\Big App"), std::wstring::npos);
    EXPECT_EQ(rows[1].sizeBytes, 4096u);
    EXPECT_EQ(rows[1].createTime, 0u);
}

// ---- filters ------------------------------------------------------------------------

TEST_F(SoftwarePageTests, RefreshListsWhatTheSessionHolds) {
    SessionService::Instance().StoreResults(TabId::Software, SampleRows());
    SoftwarePresenter p(UiHandles{});
    EXPECT_TRUE(p.AllRows().empty()) << "nothing before the first Refresh";
    p.Refresh();
    EXPECT_EQ(p.AllRows().size(), 6u);
    EXPECT_EQ(p.Snapshot().size(), 6u);
    EXPECT_EQ(p.Columns().size(), 8u);
    EXPECT_STREQ(p.Columns().front().first, L"分类");
    EXPECT_STREQ(p.Columns()[6].first, L"来源");
    EXPECT_STREQ(p.Columns().back().first, L"参考") << "v2.30: the eighth column";
    EXPECT_EQ(p.ItemAtRow(0)->uid, L"python (64-bit)");
    EXPECT_EQ(p.ItemAtRow(-1), nullptr);
    EXPECT_EQ(p.ItemAtRow(6), nullptr);
}

// v2.30: the 参考 tags are searchable, so "卸载筛选结果" can mean "everything
// that is running", "everything that uninstalls quietly", …
TEST_F(SoftwarePageTests, TextFilterMatchesTheReferenceTagsAndTheCategoryLabel) {
    auto rows = SampleRows();
    rows[2].hints = L"厂商卸载程序 · 仅交互 · 运行中 2 · 开机自启";
    rows[3].hints = L"Windows Installer · 可静默";
    SessionService::Instance().StoreResults(TabId::Software, rows);
    SoftwarePresenter p(UiHandles{});
    p.Refresh();
    p.SetTextFilter(L"运行中");
    ASSERT_EQ(p.Snapshot().size(), 1u);
    EXPECT_EQ(p.Snapshot()[0].uid, L"git");
    p.SetTextFilter(L"可静默");
    ASSERT_EQ(p.Snapshot().size(), 1u);
    EXPECT_EQ(p.Snapshot()[0].uid, L"steam");
    p.SetTextFilter(L"游戏");
    ASSERT_EQ(p.Snapshot().size(), 1u) << "the category label is searchable too";
    EXPECT_EQ(p.Snapshot()[0].uid, L"steam");
}

TEST_F(SoftwarePageTests, TextFilterMatchesNamePublisherVersionAndPath) {
    SessionService::Instance().StoreResults(TabId::Software, SampleRows());
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    p.SetTextFilter(L"PYTHON");
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Python 3.12.10 (64-bit)",
                                                     L"Python 3.13.7 (64-bit)" }));
    EXPECT_EQ(p.TextFilter(), L"PYTHON");
    p.SetTextFilter(L"valve");
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Steam" }));          // publisher
    p.SetTextFilter(L"3.13.7");
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Python 3.13.7 (64-bit)" }));   // version
    p.SetTextFilter(L"arp64/");
    EXPECT_EQ(p.Snapshot().size(), 3u) << "the pseudo-path carries the source";      // path
    p.SetTextFilter(L"nothing matches this");
    EXPECT_TRUE(p.Snapshot().empty());
    EXPECT_EQ(p.AllRows().size(), 6u) << "the page still holds everything";
    p.SetTextFilter(L"");
    EXPECT_EQ(p.Snapshot().size(), 6u);
}

TEST_F(SoftwarePageTests, CategoryFilterAndTextFilterCombine) {
    SessionService::Instance().StoreResults(TabId::Software, SampleRows());
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    p.SetCategoryFilter(L"dev");
    EXPECT_EQ(p.Snapshot().size(), 3u);
    EXPECT_EQ(p.CategoryFilter(), L"dev");
    p.SetTextFilter(L"git");
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Git" }));
    p.SetCategoryFilter(L"");     // "" = every category; the text filter stays
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Git" }));
    p.SetTextFilter(L"python");
    p.SetCategoryFilter(L"game");
    EXPECT_TRUE(p.Snapshot().empty());
    p.SetCategoryFilter(L"other");
    EXPECT_TRUE(p.Snapshot().empty()) << "both filters apply";
    p.SetCategoryFilter(L"dev");
    EXPECT_EQ(p.Snapshot().size(), 2u);
}

TEST_F(SoftwarePageTests, VersionColumnSortsByNumberAndClickAgainReverses) {
    std::vector<ScanItem> rows = {
        Row(L"one", L"One", L"1.9", L"", L"dev"),
        Row(L"two", L"Two", L"1.10", L"", L"dev"),
        Row(L"three", L"Three", L"1.2", L"", L"dev"),
        Row(L"four", L"Four", L"", L"", L"dev"),     // no version registered
    };
    SessionService::Instance().StoreResults(TabId::Software, rows);
    SoftwarePresenter p(UiHandles{});
    p.Refresh();
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"One", L"Two", L"Three", L"Four" }))
        << "the scan's own order until a header is clicked";

    p.OnColumnClick(2);
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Two", L"One", L"Three", L"Four" }))
        << "descending, numbers not text (1.10 > 1.9 > 1.2); no version last";
    p.OnColumnClick(2);
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Three", L"One", L"Two", L"Four" }))
        << "ascending — the empty version still last";

    p.OnColumnClick(1);            // name: first click is Z→A
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Two", L"Three", L"One", L"Four" }));
    p.OnColumnClick(1);
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Four", L"One", L"Three", L"Two" }));

    // A filter applied first is sorted after: what you see is what is sorted.
    p.SetTextFilter(L"three");
    p.OnColumnClick(0);            // category
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"Three" }));
}

TEST_F(SoftwarePageTests, SortingKeepsUnknownSizesAndDatesAtTheEnd) {
    std::vector<ScanItem> rows;
    ScanItem a = Row(L"a", L"A", L"1", L"", L"dev", L"Arp64", 30);
    a.createTime = 300;
    ScanItem b = Row(L"b", L"B", L"1", L"", L"dev", L"Arp64", 10);
    b.createTime = 100;
    ScanItem c = Row(L"c", L"C", L"1", L"", L"dev", L"Arp64", 0);     // size unknown
    c.createTime = 0;                                               // date unknown
    rows = { a, b, c };
    SessionService::Instance().StoreResults(TabId::Software, rows);
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    p.OnColumnClick(4);            // size, descending
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"A", L"B", L"C" }));
    p.OnColumnClick(4);            // ascending — the dash is still not on top
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"B", L"A", L"C" }));
    p.OnColumnClick(5);            // 安装日期, descending
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"A", L"B", L"C" }));
    p.OnColumnClick(5);
    EXPECT_EQ(Titles(p), (std::vector<std::wstring>{ L"B", L"A", L"C" }));
}

TEST_F(SoftwarePageTests, SupplyDispInfoIsBoundsChecked) {
    SessionService::Instance().StoreResults(TabId::Software, SampleRows());
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    NMLVDISPINFOW di{};
    wchar_t buf[128] = {};
    di.item.mask = LVIF_TEXT;
    di.item.pszText = buf;
    di.item.cchTextMax = 128;
    di.item.iItem = 0;
    di.item.iSubItem = 1;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"Python 3.12.10 (64-bit)");

    di.item.iSubItem = 2;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"3.12.10");
    di.item.iSubItem = 3;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"Python Software Foundation");
    di.item.iSubItem = 0;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"开发工具");     // the label, not the id
    di.item.iSubItem = 6;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"系统(64位)");
    di.item.iItem = 4;                  // two registry roots
    di.item.iSubItem = 6;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"系统(32位)+当前用户");
    di.item.iItem = 5;                  // no size registered → a dash, never "0 B"
    di.item.iSubItem = 4;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"—");
    di.item.iSubItem = 5;               // no date → a dash
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"—");
    di.item.iSubItem = 6;
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"商店应用");

    // v2.16d lesson: an out-of-range cell answers, it never reads past cells_.
    di.item.iSubItem = 1;
    di.item.iItem = 99;
    EXPECT_FALSE(p.SupplyDispInfo(&di));
    di.item.iItem = 0;
    di.item.iSubItem = 7;               // v2.30: 参考 — blank until a scan records tags
    ASSERT_TRUE(p.SupplyDispInfo(&di));
    EXPECT_STREQ(buf, L"");
    di.item.iSubItem = 8;
    EXPECT_FALSE(p.SupplyDispInfo(&di));
    di.item.iSubItem = -1;
    EXPECT_FALSE(p.SupplyDispInfo(&di));
}

// ---- 归类为 -------------------------------------------------------------------------

TEST_F(SoftwarePageTests, CategoryMenuListsBuiltInsThenTheUsersOwn) {
    std::vector<ScanItem> rows = SampleRows();
    rows[0].category = L"u_我的工具";
    rows[1].category = L"u_我的工具";      // the same one, on two rows
    rows[3].category = L"u_另一个";
    const auto menu = SoftwarePresenter::CategoryMenu(rows);
    const auto& builtin = SoftwareInventory::BuiltinCategories();
    ASSERT_EQ(menu.size(), builtin.size() + 2u);
    for (size_t i = 0; i < builtin.size(); ++i) {
        EXPECT_EQ(menu[i].first, builtin[i].first);
        EXPECT_EQ(menu[i].second, builtin[i].second);
    }
    EXPECT_EQ(menu[builtin.size()].first, L"u_我的工具");       // first seen first
    EXPECT_EQ(menu[builtin.size()].second, L"我的工具");
    EXPECT_EQ(menu[builtin.size() + 1].first, L"u_另一个");
}

TEST_F(SoftwarePageTests, CustomCategoryIdFromWhatTheUserTyped) {
    const auto CustomCategoryId = &SoftwarePresenter::CustomCategoryId;
    EXPECT_EQ(CustomCategoryId(L" 我的工具 "), L"u_我的工具");
    EXPECT_EQ(CustomCategoryId(L"Work Tools"), L"u_Work Tools");
    EXPECT_EQ(CustomCategoryId(L"a\"b\\c"), L"u_abc");     // nothing that breaks the JSON key
    EXPECT_EQ(CustomCategoryId(L""), L"");
    EXPECT_EQ(CustomCategoryId(L"   \t "), L"");
    EXPECT_EQ(CustomCategoryId(L"\""), L"");
    const std::wstring cjk24(24, L'字');
    EXPECT_EQ(CustomCategoryId(cjk24), L"u_" + cjk24);
    EXPECT_EQ(CustomCategoryId(cjk24 + L"字"), L"") << "25 is over the limit";
    // The id round-trips to the label the menu shows.
    EXPECT_EQ(SoftwareInventory::CategoryLabel(CustomCategoryId(L"我的工具")), L"我的工具");
}

TEST_F(SoftwarePageTests, AssignCategoryRewritesEveryRowOfTheProductAndPersists) {
    SessionService::Instance().StoreResults(TabId::Software, SampleRows());
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    // Both Python rows share the match key: one command, two rows.
    EXPECT_EQ(p.AssignCategory(L"python (64-bit)", L"media"), 2u);
    EXPECT_EQ(p.AllRows()[0].category, L"media");
    EXPECT_EQ(p.AllRows()[1].category, L"media");
    EXPECT_EQ(p.AllRows()[0].detail.substr(0, p.AllRows()[0].detail.find(L'\n')), L"影音与创作");
    EXPECT_EQ(p.AllRows()[2].category, L"dev") << "other products untouched";

    // The page re-renders with the filter in force.
    p.SetCategoryFilter(L"media");
    EXPECT_EQ(p.Snapshot().size(), 3u);
    p.SetCategoryFilter(L"dev");
    EXPECT_EQ(p.Snapshot().size(), 1u);

    // The session holds the new rows — a later Refresh does not undo them …
    p.Refresh();
    EXPECT_EQ(p.AllRows()[0].category, L"media");
    // … and the next scan applies them (software-categories.json).
    const auto ov = SoftwareInventory::LoadCategoryOverrides();
    ASSERT_EQ(ov.count(L"python (64-bit)"), 1u);
    EXPECT_EQ(ov.at(L"python (64-bit)"), L"media");

    // A user-defined category works the same way and is labelled by its name.
    EXPECT_EQ(p.AssignCategory(L"bobs widget", L"u_我的工具"), 1u);
    EXPECT_EQ(p.AllRows()[5].category, L"u_我的工具");
    EXPECT_EQ(p.AllRows()[5].detail.substr(0, p.AllRows()[5].detail.find(L'\n')), L"我的工具");

    // Nonsense arguments change nothing.
    EXPECT_EQ(p.AssignCategory(L"", L"dev"), 0u);
    EXPECT_EQ(p.AssignCategory(L"git", L""), 0u);
    EXPECT_EQ(p.AllRows()[2].category, L"dev");
}

// ---- the summary strip --------------------------------------------------------------

TEST_F(SoftwarePageTests, DashboardFollowsTheTextFilterNotTheCategoryFilter) {
    SessionService::Instance().StoreResults(TabId::Software, SampleRows());
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    dashboard::Model m = p.Dashboard();
    ASSERT_EQ(m.tiles.size(), 4u);
    EXPECT_EQ(m.tiles[0].value, L"6");
    EXPECT_EQ(m.tiles[3].value, L"1");      // 未分类
    EXPECT_EQ(m.tiles[3].category, L"other");
    EXPECT_EQ(m.bars[0].id, L"dev");
    EXPECT_EQ(m.bars[0].count, 3u);

    // Narrowing the list to one category leaves the overview whole: the
    // strip is what you click to change that filter.
    p.SetCategoryFilter(L"game");
    m = p.Dashboard();
    EXPECT_EQ(m.tiles[0].value, L"6");
    EXPECT_EQ(m.activeCategory, L"game");
    EXPECT_EQ(m.bars.size(), 4u);      // dev, game, media, other — all still there

    // Typing in the filter box narrows the overview with the list.
    p.SetCategoryFilter(L"");
    p.SetTextFilter(L"python");
    m = p.Dashboard();
    EXPECT_EQ(m.tiles[0].value, L"2");
    ASSERT_EQ(m.bars.size(), 1u);
    EXPECT_EQ(m.bars[0].id, L"dev");
    EXPECT_EQ(m.tiles[3].value, L"0");

    // Nothing passes the filter: said so — not "点「扫描」", the rows exist.
    p.SetTextFilter(L"zzz");
    m = p.Dashboard();
    EXPECT_TRUE(m.tiles.empty());
    EXPECT_NE(m.placeholder.find(L"筛选"), std::wstring::npos) << WideToUtf8(m.placeholder);
}

// ---- v2.31: a fallback date, and packages that are not programs ----------------------

std::wstring Cell(SoftwarePresenter& p, int row, int col) {
    NMLVDISPINFOW di{};
    wchar_t buf[128] = {};
    di.item.mask = LVIF_TEXT;
    di.item.pszText = buf;
    di.item.cchTextMax = 128;
    di.item.iItem = row;
    di.item.iSubItem = col;
    return p.SupplyDispInfo(&di) ? std::wstring(buf) : std::wstring(L"<no cell>");
}

TEST_F(SoftwarePageTests, AFallbackDateIsMarkedAndARegisteredOneIsNot) {
    std::vector<ScanItem> rows = SampleRows();
    SYSTEMTIME st{};
    st.wYear = 2026;
    st.wMonth = 1;
    st.wDay = 15;
    FILETIME ft{};
    ASSERT_TRUE(SystemTimeToFileTime(&st, &ft));
    ULARGE_INTEGER ul{};
    ul.LowPart = ft.dwLowDateTime;
    ul.HighPart = ft.dwHighDateTime;
    rows[2].createTime = ul.QuadPart;
    rows[2].dateApprox = true;      // the install folder was created that day
    rows[3].createTime = ul.QuadPart;
    SessionService::Instance().StoreResults(TabId::Software, rows);
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    EXPECT_EQ(Cell(p, 2, 5), L"≈ 2026-01-15");
    EXPECT_EQ(Cell(p, 3, 5), L"2026-01-15") << "InstallDate as registered: no mark";
    EXPECT_EQ(Cell(p, 4, 5), L"—");
}

TEST_F(SoftwarePageTests, PackagesAndExtensionsAreListedButNotCountedAsPrograms) {
    std::vector<ScanItem> rows = SampleRows();
    rows.push_back(Row(L"typescript", L"typescript", L"5.9.2", L"Microsoft",
                       SoftwareInventory::kCatNodePkg, L"NpmGlobal", 70000000));
    rows.push_back(Row(L"numpy", L"numpy", L"2.4.0", L"", SoftwareInventory::kCatPyPkg, L"PythonPkg",
                       30000000));
    SessionService::Instance().StoreResults(TabId::Software, rows);
    SoftwarePresenter p(UiHandles{});
    p.Refresh();

    ASSERT_EQ(p.AllRows().size(), 8u);
    EXPECT_EQ(Cell(p, 6, 0), L"Node 全局包");
    EXPECT_EQ(Cell(p, 6, 6), L"npm 全局");
    EXPECT_EQ(Cell(p, 7, 0), L"Python 包");
    EXPECT_EQ(Cell(p, 7, 6), L"Python 包");

    const dashboard::Model m = p.Dashboard();
    ASSERT_EQ(m.tiles.size(), 4u);
    EXPECT_EQ(m.tiles[0].value, L"6") << "six programs; the packages are not programs";
    EXPECT_EQ(m.tiles[1].value, FormatSize(690)) << "their size stays out of the programs'";
    EXPECT_EQ(m.tiles[2].value, L"5 / 1 / 2") << "程序 / 商店 / 包与扩展";

    // The bars do show them: that is where the packages are seen.
    const auto pkg = std::find_if(m.bars.begin(), m.bars.end(),
                                  [](const dashboard::Bar& b) { return b.id == SoftwareInventory::kCatPyPkg; });
    ASSERT_NE(pkg, m.bars.end());
    EXPECT_EQ(pkg->count, 1u);
    EXPECT_EQ(pkg->bytes, 30000000u);

    // The category filter narrows to a package category like to any other.
    p.SetCategoryFilter(SoftwareInventory::kCatNodePkg);
    ASSERT_EQ(p.Snapshot().size(), 1u);
    EXPECT_EQ(p.Snapshot()[0].uid, L"typescript");

    // Typing a package manager's name finds its packages.
    p.SetCategoryFilter(L"");
    p.SetTextFilter(L"npm");
    ASSERT_EQ(p.Snapshot().size(), 1u);
    EXPECT_EQ(p.Snapshot()[0].uid, L"typescript");
}

} // namespace

// ---- dashboard::Build / HitTest (pure) ----------------------------------------------

namespace {

ScanItem DRow(const wchar_t* category, const wchar_t* sources = L"Arp64",
              unsigned long long bytes = 0) {
    ScanItem it;
    it.category = category;
    it.title = L"app";
    it.sources = sources;
    it.sizeBytes = bytes;
    return it;
}

TEST(DashboardTests, NoRowsShowsThePlaceholder) {
    const dashboard::Model m = dashboard::Build({}, L"");
    EXPECT_FALSE(m.placeholder.empty());
    EXPECT_NE(m.placeholder.find(L"扫描"), std::wstring::npos)
        << WideToUtf8(m.placeholder) << " — never scanned";
    EXPECT_TRUE(m.tiles.empty());
    EXPECT_TRUE(m.bars.empty());
    std::wstring cat = L"untouched";
    EXPECT_FALSE(dashboard::HitTest(m, POINT{ 5, 5 }, nullptr, cat));
    EXPECT_EQ(cat, L"untouched");
}

TEST(DashboardTests, TilesCountRowsBytesAndSources) {
    const dashboard::Model m = dashboard::Build(
        { DRow(L"dev", L"Arp64", 100), DRow(L"dev", L"Arp64", 200), DRow(L"dev", L"Arp32", 300),
          DRow(L"game", L"ArpUser", 50), DRow(L"game", L"Arp64", 50),
          DRow(L"other", L"Appx", 0) }, L"dev");
    EXPECT_TRUE(m.placeholder.empty());
    ASSERT_EQ(m.tiles.size(), 4u);
    EXPECT_EQ(m.tiles[0].value, L"6");
    EXPECT_EQ(m.tiles[1].value, FormatSize(700));
    EXPECT_EQ(m.tiles[2].value, L"5 / 1");      // 传统程序 / 商店应用
    EXPECT_EQ(m.tiles[3].value, L"1");
    EXPECT_EQ(m.tiles[3].category, L"other");
    EXPECT_EQ(m.activeCategory, L"dev");
}

TEST(DashboardTests, ComponentsAreInTheBarsNotInTheProgramCount) {
    const dashboard::Model m = dashboard::Build(
        { DRow(L"dev", L"Arp64", 100), DRow(SoftwareInventory::kCatPyPkg, L"PythonPkg", 900),
          DRow(SoftwareInventory::kCatPyPkg, L"PythonPkg", 900),
          DRow(SoftwareInventory::kCatVscodeExt, L"VscodeExt", 50) }, L"");
    ASSERT_EQ(m.tiles.size(), 4u);
    EXPECT_EQ(m.tiles[0].value, L"1") << "one program";
    EXPECT_EQ(m.tiles[1].value, FormatSize(100));
    EXPECT_EQ(m.tiles[2].value, L"1 / 0 / 3") << "程序 / 商店 / 包与扩展";
    ASSERT_EQ(m.bars.size(), 3u);
    EXPECT_EQ(m.bars[0].id, SoftwareInventory::kCatPyPkg) << "largest category first, packages included";
    EXPECT_EQ(m.bars[0].count, 2u);
    EXPECT_EQ(m.bars[0].bytes, 1800u);
}

TEST(DashboardTests, BarsAreTheLargestCategoriesFirst) {
    const dashboard::Model m = dashboard::Build(
        { DRow(L"dev", L"Arp64", 100), DRow(L"game", L"Arp64", 50), DRow(L"game", L"Arp64", 50),
          DRow(L"other") }, L"");
    ASSERT_EQ(m.bars.size(), 3u);
    EXPECT_EQ(m.bars[0].id, L"game");
    EXPECT_EQ(m.bars[0].count, 2u);
    EXPECT_EQ(m.bars[0].bytes, 100u);
    EXPECT_EQ(m.bars[1].id, L"dev");        // 1 row each: the category table's order
    EXPECT_EQ(m.bars[1].label, L"开发工具");
    EXPECT_EQ(m.bars[2].id, L"other");
    EXPECT_EQ(m.barMaxBytes, 100u);
    EXPECT_EQ(m.moreCategories, 0u);
}

TEST(DashboardTests, EqualCountsKeepTheCategoryTablesOrder) {
    const dashboard::Model m = dashboard::Build(
        { DRow(L"game"), DRow(L"game"), DRow(L"browser"), DRow(L"browser"), DRow(L"dev"),
          DRow(L"dev") }, L"");
    ASSERT_EQ(m.bars.size(), 3u);
    // 开发工具 and 浏览器 both have 2: the built-in table lists dev first.
    EXPECT_EQ(m.bars[0].id, L"dev");
    EXPECT_EQ(m.bars[1].id, L"browser");
    EXPECT_EQ(m.bars[2].id, L"game");
}

TEST(DashboardTests, AUserCategoryIsABarToo) {
    const dashboard::Model m = dashboard::Build(
        { DRow(L"u_我的工具"), DRow(L"u_我的工具"), DRow(L"u_我的工具"), DRow(L"dev") }, L"");
    ASSERT_EQ(m.bars.size(), 2u);
    EXPECT_EQ(m.bars[0].id, L"u_我的工具");
    EXPECT_EQ(m.bars[0].label, L"我的工具");
    EXPECT_EQ(m.bars[0].count, 3u);
}

TEST(DashboardTests, SmallCategoriesFoldAfterSevenWithTheirTotals) {
    std::vector<ScanItem> rows;
    const auto& cats = SoftwareInventory::BuiltinCategories();
    ASSERT_GE(cats.size(), 9u);
    for (size_t i = 0; i < 9; ++i) {              // 9, 8, 7 … 1 rows
        for (size_t k = 0; k < 9 - i; ++k) rows.push_back(DRow(cats[i].first.c_str(), L"Arp64", 10));
    }
    const dashboard::Model m = dashboard::Build(rows, L"");
    ASSERT_EQ(m.bars.size(), dashboard::kMaxBars);
    EXPECT_EQ(m.bars[0].id, cats[0].first);
    EXPECT_EQ(m.bars[0].count, 9u);
    EXPECT_EQ(m.moreCategories, 2u);
    EXPECT_EQ(m.moreItems, 3u);                    // 2 + 1 rows
    EXPECT_EQ(m.moreBytes, 30u);
    size_t shown = 0;
    for (const auto& b : m.bars) shown += b.count;
    EXPECT_EQ(shown + m.moreItems, rows.size());
}

TEST(DashboardTests, HitTestFindsTheTiles) {
    const dashboard::Model m = dashboard::Build({ DRow(L"dev"), DRow(L"other") }, L"");
    auto s = [](int v) { return UiScale(nullptr, v); };
    // Tiles are laid out from the control's top-left with an 8px inset, two
    // per row (164 wide, 50 tall, 6 apart).
    std::wstring cat = L"untouched";
    EXPECT_TRUE(dashboard::HitTest(m, POINT{ s(8) + s(20), s(8) + s(20) }, nullptr, cat));
    EXPECT_EQ(cat, L"") << "the first tile is no filter";
    EXPECT_TRUE(dashboard::HitTest(
        m, POINT{ s(8) + s(164) + s(6) + s(20), s(8) + s(50) + s(6) + s(20) }, nullptr, cat));
    EXPECT_EQ(cat, L"other") << "the 未分类 tile narrows to 未分类";
    EXPECT_TRUE(dashboard::HitTest(m, POINT{ s(8) + s(20), s(8) + s(50) + s(6) + s(20) }, nullptr,
                                   cat));
    EXPECT_EQ(cat, L"") << "the 传统程序 / 商店应用 tile";
    EXPECT_FALSE(dashboard::HitTest(m, POINT{ 5000, 5000 }, nullptr, cat));
}

} // namespace
} // namespace minisys
