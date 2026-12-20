// v2.29: the 软件清单 core — identity, install dates, version order, the
// category rules with the user's overrides, and the snapshot file that is
// carried to the new PC. Everything here is pure or writes under %TEMP%;
// the one test that reads this machine's registry is opt-in (it measures
// install directories, which takes seconds).
#include <gtest/gtest.h>

#include "core/SoftwareInventory.h"
#include "util/Json.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

namespace minisys {
namespace {

class SoftwareInventoryTests : public ::testing::Test {
protected:
    void SetUp() override {
        base_ = fs::temp_directory_path() /
                (L"minisys-inventory-" + std::to_wstring(::GetTickCount()));
        fs::create_directories(base_);
        SoftwareInventory::SetOverridesPathForTesting(
            base_ / L"software-categories.json");
    }
    void TearDown() override {
        SoftwareInventory::SetOverridesPathForTesting({});
        std::error_code ec;
        fs::remove_all(base_, ec);
    }
    fs::path base_;
};

// ---- identity ----------------------------------------------------------------------

TEST_F(SoftwareInventoryTests, MatchKeyDropsVersionScopeAndVendor) {
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Git version 2.45.1"), L"git");
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"  GIT "), L"git");
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"ActiveTcl 8.6.14 Build 0000 (64-bit)"),
              L"activetcl (64-bit)");
    // The vendor is dropped only in front of a product name …
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Microsoft Visual Studio Community 2022"),
              L"visual studio community 2022");
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Microsoft Edge"), L"edge");
    // … but a year or an architecture word tells products apart.
    EXPECT_NE(SoftwareInventory::NormalizeMatchKey(L"Microsoft Visual Studio Community 2022"),
              SoftwareInventory::NormalizeMatchKey(L"Microsoft Visual Studio Community 2026"));
    EXPECT_NE(SoftwareInventory::NormalizeMatchKey(L"Python 3.12.10 (64-bit)"),
              SoftwareInventory::NormalizeMatchKey(L"Python 3.12.10 (x86)"));
    // Only the parenthesised form is a scope marker.
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Microsoft Visual Studio Code (User)"),
              SoftwareInventory::NormalizeMatchKey(L"Microsoft Visual Studio Code"));
    EXPECT_NE(SoftwareInventory::NormalizeMatchKey(L"Current User Manager"),
              SoftwareInventory::NormalizeMatchKey(L"Manager"));
}

TEST_F(SoftwareInventoryTests, MatchKeyIsStableAcrossVersions) {
    // The whole point: the same product, registered under two versions on two
    // PCs, is one key.
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Java 8 Update 391"), L"java 8");
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Java 8 Update 391"),
              SoftwareInventory::NormalizeMatchKey(L"Java 8 Update 411"));
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Java 8 Update 411 (64-bit)"),
              L"java 8 (64-bit)");
    // … while another major version is another product.
    EXPECT_NE(SoftwareInventory::NormalizeMatchKey(L"Java 8 Update 391"),
              SoftwareInventory::NormalizeMatchKey(L"Java 7 Update 80"));
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"Python 3.12.10 (64-bit)"),
              SoftwareInventory::NormalizeMatchKey(L"Python 3.13.7 (64-bit)"));
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(L"7-Zip 23.01 (x64)"),
              SoftwareInventory::NormalizeMatchKey(L"7-Zip 24.09 (x64)"));
    // Real names from the machine this was built on.
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(
                  L"Microsoft .NET SDK 10.0.302 (x64) from Visual Studio"),
              SoftwareInventory::NormalizeMatchKey(
                  L"Microsoft .NET SDK 9.0.309 (x64) from Visual Studio"));
    EXPECT_EQ(SoftwareInventory::NormalizeMatchKey(
                  L"Magicsplat 2.0.6 Tcl/Tk 9.0.3 for Windows (64-bit)"),
              L"magicsplat tcl/tk for windows (64-bit)");
}

TEST_F(SoftwareInventoryTests, MatchKeyNeverEmptyForARealName) {
    for (const wchar_t* name : { L"2024", L"Microsoft", L"3.12", L"版本 2" }) {
        EXPECT_FALSE(SoftwareInventory::NormalizeMatchKey(name).empty()) << name;
    }
}

// ---- dates --------------------------------------------------------------------------

TEST_F(SoftwareInventoryTests, InstallDateAcceptsOnlyRealDates) {
    // The registry's documented form is yyyyMMdd.
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"20240315"), L"2024-03-15");
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L" 20200901 "), L"2020-09-01");
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"20240229"), L"2024-02-29");   // leap year
    // Real machines carry all of these.
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"Wed Aug 19 01:38:03 2026"), L"");
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"20245419"), L"");     // month 54
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"20240230"), L"");     // no February 30
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"20230229"), L"");     // 2023 is not a leap year
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"20240431"), L"");
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"20240300"), L"");
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"19750101"), L"");     // before the PC era
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L""), L"");
    EXPECT_EQ(SoftwareInventory::ParseInstallDate(L"2024-03-15"), L"");   // not 8 digits
}

// ---- versions -----------------------------------------------------------------------

TEST_F(SoftwareInventoryTests, CompareVersionsReadsNumbersNotText) {
    using SoftwareInventory::CompareVersions;
    EXPECT_GT(CompareVersions(L"1.2.10", L"1.2.9"), 0);
    EXPECT_LT(CompareVersions(L"1.9", L"1.10"), 0);
    EXPECT_EQ(CompareVersions(L"1.0", L"1.0.0"), 0);      // a trailing 0 is no difference
    EXPECT_EQ(CompareVersions(L"12", L"12.0.0.0"), 0);
    EXPECT_EQ(CompareVersions(L"3.0.20", L"3.0.20"), 0);
    EXPECT_LT(CompareVersions(L"2.45.1", L"2.47.0"), 0);
    EXPECT_LT(CompareVersions(L"1.2a", L"1.2b"), 0);
    // A letter suffix is a later build: "2.0" < "2.0b", "1.2" < "1.10a".
    EXPECT_LT(CompareVersions(L"2.0", L"2.0b"), 0);
    EXPECT_LT(CompareVersions(L"1.2", L"1.10a"), 0);
    // A number against a letter at the same position: 2 says "decide yourself".
    EXPECT_EQ(CompareVersions(L"1.0", L"v1.1"), 2);
    EXPECT_EQ(CompareVersions(L"abc", L"12"), 2);
}

TEST_F(SoftwareInventoryTests, VersionLessIsATotalOrder) {
    using SoftwareInventory::VersionLess;
    // The trap that made VersionLess necessary: CompareVersions is not a
    // strict weak ordering ("1.10" < "1.10a" < "1.9" but "1.10" > "1.9"), so
    // std::sort with it is undefined behaviour.
    const std::vector<std::wstring> v = {
        L"", L"1", L"1.0", L"1.0.0", L"1.2", L"1.9", L"1.10", L"1.10a", L"1.10.1",
        L"1-0-2", L"2", L"2.0b", L"3.0.9", L"3.0.20", L"12b4", L"abc",
    };
    for (const auto& a : v) {
        EXPECT_FALSE(VersionLess(a, a)) << "reflexive: " << WideToUtf8(a);
        for (const auto& b : v) {
            // Exactly one of a<b, b<a holds unless the strings are equal …
            if (a != b) {
                EXPECT_NE(VersionLess(a, b), VersionLess(b, a))
                    << WideToUtf8(a) << " / " << WideToUtf8(b);
            } else {
                EXPECT_FALSE(VersionLess(a, b));
            }
            // … and wherever CompareVersions decides (-1 / 1 — 2 is "undecided"),
            // it decides the same. ("" is excluded: VersionLess displays it
            // last, CompareVersions orders it first.)
            const int c = SoftwareInventory::CompareVersions(a, b);
            if (!a.empty() && !b.empty() && c == -1) {
                EXPECT_TRUE(VersionLess(a, b))
                    << WideToUtf8(a) << " < " << WideToUtf8(b);
            } else if (!a.empty() && !b.empty() && c == 1) {
                EXPECT_TRUE(VersionLess(b, a))
                    << WideToUtf8(b) << " < " << WideToUtf8(a);
            }
            for (const auto& c2 : v) {   // transitive
                if (VersionLess(a, b) && VersionLess(b, c2)) {
                    EXPECT_TRUE(VersionLess(a, c2))
                        << WideToUtf8(a) << " < " << WideToUtf8(b) << " < " << WideToUtf8(c2);
                }
            }
        }
        // "" is a version nobody registered: it sorts last in the display.
        if (!a.empty()) EXPECT_TRUE(VersionLess(a, L""));
    }
    EXPECT_TRUE(VersionLess(L"1.9", L"1.10"));
    EXPECT_TRUE(VersionLess(L"1.10", L"1.10.1"));
    EXPECT_TRUE(VersionLess(L"3.0.9", L"3.0.20"));
    EXPECT_TRUE(VersionLess(L"1", L"1.0"));
    EXPECT_TRUE(VersionLess(L"1.0", L"1.0.0"));
    // Sorting with it is therefore safe and gives numeric order.
    std::vector<std::wstring> s = { L"1.10", L"1.9", L"", L"1.2", L"1.10.1" };
    std::sort(s.begin(), s.end(), VersionLess);
    const std::vector<std::wstring> want = { L"1.2", L"1.9", L"1.10", L"1.10.1", L"" };
    EXPECT_EQ(s, want);
}

// ---- categories ---------------------------------------------------------------------

TEST_F(SoftwareInventoryTests, ClassifyFollowsTheKeywordRules) {
    using SoftwareInventory::Classify;
    EXPECT_EQ(Classify(L"Git", L""), L"dev");
    EXPECT_EQ(Classify(L"Git version 2.45.1", L"The Git Development Community"), L"dev");
    EXPECT_EQ(Classify(L"Microsoft Visual Studio Code (User)", L"Microsoft Corporation"),
              L"dev");
    EXPECT_EQ(Classify(L"Microsoft Visual C++ 2015-2019 Redistributable (x64)",
                       L"Microsoft Corporation"), L"runtime");
    EXPECT_EQ(Classify(L"Microsoft Edge", L"Microsoft Corporation"), L"browser");
    EXPECT_EQ(Classify(L"Google Chrome", L"Google LLC"), L"browser");
    EXPECT_EQ(Classify(L"Steam", L"Valve Corporation"), L"game");
    EXPECT_EQ(Classify(L"微信", L"Tencent"), L"im");
    EXPECT_EQ(Classify(L"7-Zip 23.01 (x64)", L"Igor Pavlov"), L"sysutil");
    EXPECT_EQ(Classify(L"_totally unknown product", L"Nobody"), L"other");
}

TEST_F(SoftwareInventoryTests, ClassifyMatchesWholeWords) {
    using SoftwareInventory::Classify;
    // "git" is a word in "Git" but not in "Logitech".
    EXPECT_NE(Classify(L"Logitech Options", L""), L"dev");
    EXPECT_NE(Classify(L"Knowledge Base", L"Nobody"), L"browser");
}

TEST_F(SoftwareInventoryTests, ClassifyHonoursTheRuleOrder) {
    using SoftwareInventory::Classify;
    // Specific families win over the broad bucket they would fall into.
    EXPECT_EQ(Classify(L"Windows Driver Kit", L"Microsoft Corporation"), L"dev");
    EXPECT_EQ(Classify(L"微信输入法", L"Tencent"), L"sysutil");   // an input method, not 微信
    EXPECT_EQ(Classify(L"Java 8 Update 391", L"Oracle Corporation"), L"runtime");
}

TEST_F(SoftwareInventoryTests, ClassifyUsesGluedSubstringsAndThePublisher) {
    using SoftwareInventory::Classify;
    EXPECT_EQ(Classify(L"MarkdownPad 2", L""), L"office");
    EXPECT_EQ(Classify(L"AntiCheatExpert", L"Tencent"), L"game");
    EXPECT_EQ(Classify(L"CnCNet", L""), L"game");
    // A name with no keyword at all: the vendor decides.
    EXPECT_EQ(Classify(L"Bobs Widget", L"Intel Corporation"), L"driver");
    EXPECT_EQ(Classify(L"Bobs Widget", L"Nobody"), L"other");
    EXPECT_EQ(Classify(L"Bobs Widget", L"Python Software Foundation"), L"dev");
}

TEST_F(SoftwareInventoryTests, EveryBuiltInCategoryLabelsItself) {
    const auto& cats = SoftwareInventory::BuiltinCategories();
    ASSERT_GE(cats.size(), 10u);
    std::set<std::wstring> ids;
    for (const auto& c : cats) {
        EXPECT_EQ(SoftwareInventory::CategoryLabel(c.first), c.second);
        EXPECT_TRUE(ids.insert(c.first).second) << "duplicate id";
    }
    EXPECT_EQ(ids.count(L"other"), 1u);
    EXPECT_EQ(SoftwareInventory::CategoryLabel(L"u_我的工具"), L"我的工具");
    EXPECT_EQ(SoftwareInventory::CategoryLabel(L"nothing-known"), L"nothing-known");
}

TEST_F(SoftwareInventoryTests, OverridesRoundTripThroughTheJsonFile) {
    EXPECT_TRUE(SoftwareInventory::SaveCategoryOverride(L"git", L"u_命令行"));
    EXPECT_TRUE(SoftwareInventory::SaveCategoryOverride(L"python (64-bit)", L"media"));
    auto ov = SoftwareInventory::LoadCategoryOverrides();
    ASSERT_EQ(ov.size(), 2u);
    EXPECT_EQ(ov[L"git"], L"u_命令行");
    EXPECT_EQ(ov[L"python (64-bit)"], L"media");

    // Re-saving one key keeps the others.
    EXPECT_TRUE(SoftwareInventory::SaveCategoryOverride(L"git", L"sysutil"));
    ov = SoftwareInventory::LoadCategoryOverrides();
    ASSERT_EQ(ov.size(), 2u);
    EXPECT_EQ(ov[L"git"], L"sysutil");
    EXPECT_EQ(ov[L"python (64-bit)"], L"media");

    EXPECT_FALSE(SoftwareInventory::SaveCategoryOverride(L"", L"dev"));
    EXPECT_FALSE(SoftwareInventory::SaveCategoryOverride(L"x", L""));

    // A damaged file is ignored — a lost classification is better than a
    // page that will not open.
    {
        std::ofstream bad(base_ / L"software-categories.json", std::ios::binary);
        bad << "{ this is not json";
    }
    EXPECT_TRUE(SoftwareInventory::LoadCategoryOverrides().empty());
}

// ---- inbox packages -----------------------------------------------------------------

TEST_F(SoftwareInventoryTests, InboxPackagePrefixes) {
    using SoftwareInventory::IsInboxPackage;
    EXPECT_TRUE(IsInboxPackage(L"Microsoft.WindowsCalculator"));
    EXPECT_TRUE(IsInboxPackage(L"microsoft.windowsphotos_8wekyb3d8bbwe"));
    EXPECT_TRUE(IsInboxPackage(L"MICROSOFT.ZUNEMUSIC_8wekyb3d8bbwe"));
    EXPECT_TRUE(IsInboxPackage(L"Microsoft.WindowsTerminal_8wekyb3d8bbwe"));
    // Things the user installed from the Store are not "preinstalled".
    EXPECT_FALSE(IsInboxPackage(L"OpenAI.Codex_2p2nqsd0c76g0"));
    EXPECT_FALSE(IsInboxPackage(L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0"));
    EXPECT_FALSE(IsInboxPackage(L""));
}

// ---- the file that travels to the new PC --------------------------------------------

SoftwareEntry MakeEntry(const wchar_t* name, const wchar_t* version, const wchar_t* category) {
    SoftwareEntry e;
    e.matchKey = SoftwareInventory::NormalizeMatchKey(name);
    e.name = name;
    e.version = version;
    e.category = category;
    e.publisher = L"The Vendor, Inc.";
    e.sources = { SoftwareSource::Arp64 };
    return e;
}

InventorySnapshot MakeSnapshot() {
    InventorySnapshot s;
    s.machine.host = L"OLD-PC";
    s.machine.user = L"tjf";
    s.machine.osCaption = L"Windows 11 Pro";
    s.machine.osVersion = L"10.0.26100";
    s.machine.model = L"21CBCTO1WW";
    s.machine.cpu = L"Intel64 Family 6 Model 170";
    s.machine.ramBytes = 34359738368ull;
    s.machine.drives.push_back(DriveInfo{ L"C:\\", L"Windows", L"NTFS",
                                          512110190592ull, 123480307712ull });
    s.toolVersion = L"v2.29 build 160";
    s.generatedAt = L"2026-12-20 14:05:00";

    SoftwareEntry a = MakeEntry(L"Git", L"2.45.1", L"dev");
    a.installLocation = L"C:\\Program Files\\Git";
    a.installDate = L"2024-03-15";
    a.urlInfo = L"https://git-scm.com/";
    a.sizeBytes = 123456;
    a.sizeSource = SizeSource::Estimated;

    SoftwareEntry b = MakeEntry(L"Photos", L"2024.11070.11002.0", L"inbox");
    b.alias = L"microsoft.windowsphotos_8wekyb3d8bbwe";
    b.publisher = L"Microsoft Corporation";
    b.sources = { SoftwareSource::Appx };
    b.isInbox = true;
    b.installLocation =
        L"C:\\Program Files\\WindowsApps\\Microsoft.WindowsPhotos_8wekyb3d8bbwe";

    // An app moved with MiniSys 迁移: the location is a junction.
    SoftwareEntry c = MakeEntry(L"Big App", L"5.0", L"media");
    c.installLocation = L"C:\\Program Files\\Big App";
    c.reparseTarget = L"D:\\MigratedApps\\Big App";
    c.sizeBytes = 9876543210ull;
    c.sizeSource = SizeSource::Measured;
    c.isUpdate = true;

    SoftwareEntry d = MakeEntry(L"Bobs Widget", L"", L"u_我的工具");
    d.categoryFromUser = true;
    d.sources = { SoftwareSource::Arp32, SoftwareSource::ArpUser };

    s.entries = { a, b, c, d };
    s.categories = { { L"dev", L"开发工具" }, { L"inbox", L"Windows 自带" },
                     { L"media", L"影音与创作" }, { L"u_我的工具", L"我的工具" } };
    s.arpCount = 3;
    s.appxCount = 1;
    s.uncategorized = 0;
    s.totalBytes = a.sizeBytes + c.sizeBytes;
    s.byCategory = { CategoryCount{ L"media", L"影音与创作", 1, c.sizeBytes },
                     CategoryCount{ L"dev", L"开发工具", 1, a.sizeBytes } };
    s.topPublishers = { CategoryCount{ L"The Vendor, Inc.", L"The Vendor, Inc.", 2,
                                       a.sizeBytes + c.sizeBytes } };
    return s;
}

TEST_F(SoftwareInventoryTests, SnapshotJsonRoundTrip) {
    const InventorySnapshot s = MakeSnapshot();
    InventorySnapshot back;
    std::wstring err;
    ASSERT_TRUE(SoftwareInventory::SnapshotFromJson(SoftwareInventory::SnapshotToJson(s),
                                                    back, err))
        << WideToUtf8(err);

    EXPECT_EQ(back.toolVersion, L"v2.29 build 160");
    EXPECT_EQ(back.generatedAt, L"2026-12-20 14:05:00");
    EXPECT_EQ(back.machine.host, L"OLD-PC");
    EXPECT_EQ(back.machine.user, L"tjf");
    EXPECT_EQ(back.machine.osCaption, L"Windows 11 Pro");
    EXPECT_EQ(back.machine.ramBytes, 34359738368ull);
    ASSERT_EQ(back.machine.drives.size(), 1u);
    EXPECT_EQ(back.machine.drives[0].root, L"C:\\");
    EXPECT_EQ(back.machine.drives[0].freeBytes, 123480307712ull);
    EXPECT_EQ(back.arpCount, 3u);
    EXPECT_EQ(back.appxCount, 1u);
    EXPECT_EQ(back.totalBytes, s.totalBytes);
    EXPECT_EQ(back.categories.size(), 4u);
    // The summary tables are rebuilt from the entries on load, so a file with
    // a stale summary cannot mislead: every category, each with its true count.
    ASSERT_EQ(back.byCategory.size(), 4u);
    size_t counted = 0;
    for (const auto& c : back.byCategory) {
        EXPECT_EQ(c.count, 1u) << WideToUtf8(c.label);
        EXPECT_EQ(c.label, SoftwareInventory::CategoryLabel(c.id));
        counted += c.count;
    }
    EXPECT_EQ(counted, back.entries.size());
    ASSERT_EQ(back.topPublishers.size(), 2u);

    ASSERT_EQ(back.entries.size(), s.entries.size());
    for (size_t i = 0; i < s.entries.size(); ++i) {
        const SoftwareEntry& want = s.entries[i];
        const SoftwareEntry& got = back.entries[i];
        EXPECT_EQ(got.matchKey, want.matchKey) << "row " << i;
        EXPECT_EQ(got.alias, want.alias);
        EXPECT_EQ(got.name, want.name);
        EXPECT_EQ(got.version, want.version);
        EXPECT_EQ(got.publisher, want.publisher);
        EXPECT_EQ(got.category, want.category);
        EXPECT_EQ(got.categoryFromUser, want.categoryFromUser);
        EXPECT_EQ(got.sources, want.sources);
        EXPECT_EQ(got.installLocation, want.installLocation);
        EXPECT_EQ(got.reparseTarget, want.reparseTarget);
        EXPECT_EQ(got.sizeBytes, want.sizeBytes);
        EXPECT_EQ(got.sizeSource, want.sizeSource);
        EXPECT_EQ(got.installDate, want.installDate);
        EXPECT_EQ(got.urlInfo, want.urlInfo);
        EXPECT_EQ(got.isInbox, want.isInbox);
        EXPECT_EQ(got.isUpdate, want.isUpdate);
        EXPECT_EQ(got.isHidden, want.isHidden);
    }
}

TEST_F(SoftwareInventoryTests, SnapshotFileRoundTripAndRejectsOtherFiles) {
    const InventorySnapshot s = MakeSnapshot();
    const fs::path file = base_ / L"old-pc.json";
    std::wstring err = L"untouched";
    ASSERT_TRUE(SoftwareInventory::SaveSnapshot(s, file, err)) << WideToUtf8(err);

    InventorySnapshot back;
    ASSERT_TRUE(SoftwareInventory::LoadSnapshot(file, back, err)) << WideToUtf8(err);
    ASSERT_EQ(back.entries.size(), 4u);
    EXPECT_EQ(back.machine.host, L"OLD-PC");
    EXPECT_EQ(back.entries[2].reparseTarget, L"D:\\MigratedApps\\Big App");
    EXPECT_EQ(back.entries[3].sources.size(), 2u);

    // A file that is JSON but not a snapshot, a file that is not JSON, and
    // no file at all: refused in words, never a half-filled result.
    InventorySnapshot junk;
    const fs::path other = base_ / L"other.json";
    {
        std::ofstream f(other, std::ios::binary);
        f << "{\"schema\":\"something-else/1\"}";
    }
    EXPECT_FALSE(SoftwareInventory::LoadSnapshot(other, junk, err));
    EXPECT_NE(err.find(L"不是 MiniSys 软件清单文件"), std::wstring::npos) << WideToUtf8(err);
    EXPECT_TRUE(junk.entries.empty());

    const fs::path broken = base_ / L"broken.json";
    {
        std::ofstream f(broken, std::ios::binary);
        f << "{\"schema\":\"minisys-software-inventory/1\",\"entries\":[";
    }
    EXPECT_FALSE(SoftwareInventory::LoadSnapshot(broken, junk, err));
    EXPECT_FALSE(err.empty());

    err.clear();
    EXPECT_FALSE(SoftwareInventory::LoadSnapshot(base_ / L"missing.json", junk, err));
    EXPECT_FALSE(err.empty());
}

TEST_F(SoftwareInventoryTests, SnapshotFileAcceptsARelativePath) {
    // `inventory --out 清单.json` on the command line is a bare name. The
    // first live run of v2.29 could not write it: create_directories("")
    // throws. (Written next to the test exe; removed again below.)
    const InventorySnapshot s = MakeSnapshot();
    const fs::path rel = L"minisys-relative-snapshot-test.json";
    std::error_code ec;
    fs::remove(rel, ec);
    std::wstring err;
    ASSERT_TRUE(SoftwareInventory::SaveSnapshot(s, rel, err)) << WideToUtf8(err);
    InventorySnapshot back;
    ASSERT_TRUE(SoftwareInventory::LoadSnapshot(rel, back, err)) << WideToUtf8(err);
    EXPECT_EQ(back.entries.size(), 4u);
    EXPECT_FALSE(fs::exists(fs::path(rel.wstring() + L".tmp"), ec));
    fs::remove(rel, ec);

    // A directory that cannot be made: refused with the full path in words.
    const fs::path blocker = base_ / L"not-a-dir";
    { std::ofstream f(blocker, std::ios::binary); f << "x"; }
    EXPECT_FALSE(SoftwareInventory::SaveSnapshot(s, blocker / L"out.json", err));
    EXPECT_NE(err.find(L"无法写入"), std::wstring::npos) << WideToUtf8(err);
    EXPECT_NE(err.find(blocker.filename().wstring()), std::wstring::npos);
}

TEST_F(SoftwareInventoryTests, JsonSpellingsArePinnedForTheReportTemplate) {
    // report_template.inc keys on exactly these strings.
    EXPECT_STREQ(SoftwareInventory::SourceKey(SoftwareSource::Arp64), L"Arp64");
    EXPECT_STREQ(SoftwareInventory::SourceKey(SoftwareSource::Arp32), L"Arp32");
    EXPECT_STREQ(SoftwareInventory::SourceKey(SoftwareSource::ArpUser), L"ArpUser");
    EXPECT_STREQ(SoftwareInventory::SourceKey(SoftwareSource::Appx), L"Appx");
    EXPECT_STREQ(SoftwareInventory::SizeKey(SizeSource::Unknown), L"Unknown");
    EXPECT_STREQ(SoftwareInventory::SizeKey(SizeSource::Estimated), L"Estimated");
    EXPECT_STREQ(SoftwareInventory::SizeKey(SizeSource::Measured), L"Measured");

    const std::wstring ts = SoftwareInventory::TimestampNow();
    ASSERT_EQ(ts.size(), 19u);
    EXPECT_EQ(ts[4], L'-');
    EXPECT_EQ(ts[7], L'-');
    EXPECT_EQ(ts[10], L' ');
    EXPECT_EQ(ts[13], L':');
    EXPECT_EQ(ts[16], L':');
}

TEST_F(SoftwareInventoryTests, InventoryPageJsonCarriesWhatThePageRenders) {
    Json j = SoftwareInventory::InventoryPageJson(MakeSnapshot());
    ASSERT_TRUE(j.IsObject());
    EXPECT_EQ(j.Get(L"kind").AsString(), L"inventory");
    EXPECT_EQ(j.Get(L"machine").Get(L"host").AsString(), L"OLD-PC");
    EXPECT_EQ(j.Get(L"summary").Get(L"total").AsNumber(), 4.0);
    EXPECT_EQ(j.Get(L"summary").Get(L"appx").AsNumber(), 1.0);
    ASSERT_EQ(j.Get(L"entries").Size(), 4u);
    const auto& items = j.Get(L"entries").Items();
    EXPECT_TRUE(items[1].Get(L"isInbox").AsBool(false));
    EXPECT_EQ(items[1].Get(L"sources").Items()[0].AsString(), L"Appx");
    EXPECT_TRUE(items[2].Get(L"isJunction").AsBool(false));
    EXPECT_EQ(items[2].Get(L"reparseTarget").AsString(), L"D:\\MigratedApps\\Big App");
    EXPECT_EQ(items[2].Get(L"sizeSource").AsString(), L"Measured");
    EXPECT_EQ(items[3].Get(L"categoryLabel").AsString(), L"我的工具");
}

// ---- report file names --------------------------------------------------------------

TEST_F(SoftwareInventoryTests, FileSafeNameAndDefaultReportPath) {
    using SoftwareInventory::DefaultReportPath;
    using SoftwareInventory::FileSafeName;
    EXPECT_EQ(FileSafeName(L"DESKTOP-OLD7"), L"DESKTOP-OLD7");
    EXPECT_EQ(FileSafeName(L"a/b\\c:d*e?f\"g<h>i|j"), L"a_b_c_d_e_f_g_h_i_j");
    EXPECT_EQ(FileSafeName(L"我的 电脑"), L"我的 电脑");
    EXPECT_EQ(FileSafeName(L""), L"PC");

    const fs::path p = DefaultReportPath(L"清单-DESKTOP", L".html");
    EXPECT_EQ(p.extension().wstring(), L".html");
    EXPECT_EQ(p.filename().wstring().rfind(L"MiniSys-清单-DESKTOP-", 0), 0u);
    EXPECT_FALSE(p.parent_path().empty());
    EXPECT_FALSE(fs::exists(p));   // only a suggestion — nothing is written
}

// ---- the real machine (opt-in) ------------------------------------------------------

TEST_F(SoftwareInventoryTests, ScanStopsBeforeAnyWorkWhenCancelled) {
    InventoryConfig cfg;
    cfg.toolVersion = L"test";
    std::atomic<bool> cancel(true);
    const InventorySnapshot s = SoftwareInventory::Scan(cfg, cancel);
    EXPECT_TRUE(s.entries.empty());
    EXPECT_TRUE(s.byCategory.empty());
    EXPECT_EQ(s.toolVersion, L"test");
    EXPECT_FALSE(s.machine.host.empty());
    EXPECT_FALSE(s.generatedAt.empty());
}

// Reading the registry and the package list is read-only, but measuring
// install directories takes seconds — so this runs only on request:
//     set MINISYS_TESTS_REAL_SCAN=1
TEST_F(SoftwareInventoryTests, ScanReadsThisMachineAndAppliesOverrides) {
    if (GetEnvironmentVariableW(L"MINISYS_TESTS_REAL_SCAN", nullptr, 0) == 0) {
        GTEST_SKIP() << "set MINISYS_TESTS_REAL_SCAN=1 to scan the real machine";
    }
    InventoryConfig cfg;
    cfg.toolVersion = L"test";
    std::atomic<bool> cancel(false);
    int progresses = 0;
    const InventorySnapshot s = SoftwareInventory::Scan(
        cfg, cancel,
        [&progresses](unsigned long long, unsigned long long, const std::wstring&) {
            ++progresses;
        });
    ASSERT_GT(s.entries.size(), 0u) << "this machine registers no software?";
    size_t other = 0;
    std::map<std::wstring, std::vector<std::wstring>> versionsOf;
    for (const auto& e : s.entries) {
        EXPECT_FALSE(e.name.empty());
        EXPECT_FALSE(e.matchKey.empty()) << WideToUtf8(e.name);
        EXPECT_FALSE(e.category.empty()) << WideToUtf8(e.name);
        versionsOf[e.matchKey].push_back(e.version);
        if (e.category == L"other") ++other;
    }
    EXPECT_EQ(s.uncategorized, other);
    // One row per product VERSION: no two rows of one product carry the same
    // version as numbers (a Store app registers twice, spelled differently).
    for (const auto& kv : versionsOf) {
        const auto& v = kv.second;
        for (size_t i = 0; i < v.size(); ++i) {
            for (size_t k = i + 1; k < v.size(); ++k) {
                ASSERT_FALSE(v[i].empty() && v[k].empty()) << "two rows, no version";
                if (!v[i].empty() && !v[k].empty()) {
                    EXPECT_NE(SoftwareInventory::CompareVersions(v[i], v[k]), 0)
                        << WideToUtf8(kv.first) << ": " << WideToUtf8(v[i]) << " / " << WideToUtf8(v[k]);
                }
            }
        }
    }
    EXPECT_EQ(s.toolVersion, L"test");
    EXPECT_GT(progresses, 0);
    size_t sum = 0;
    for (const auto& c : s.byCategory) sum += c.count;
    EXPECT_EQ(sum, s.entries.size());

    // A user re-assignment survives the next scan and is flagged as the user's.
    const SoftwareEntry& first = s.entries.front();
    ASSERT_TRUE(SoftwareInventory::SaveCategoryOverride(first.matchKey, L"u_测试分类"));
    const InventorySnapshot again = SoftwareInventory::Scan(cfg, cancel);
    bool saw = false;
    for (const auto& e : again.entries) {
        if (e.matchKey != first.matchKey) continue;
        saw = true;
        EXPECT_EQ(e.category, L"u_测试分类");
        EXPECT_TRUE(e.categoryFromUser);
    }
    EXPECT_TRUE(saw);
    EXPECT_EQ(again.categories.count(L"u_测试分类"), 1u);
}

} // namespace
} // namespace minisys
