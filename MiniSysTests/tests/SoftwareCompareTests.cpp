// v2.29: the migration compare — one-to-one verification of the old PC's
// inventory against the new PC's (docs/DESIGN-v2.29 §迁移核对算法). Pure
// functions: both snapshots are built here, no file and no registry.
#include <gtest/gtest.h>

#include "core/ReportHtml.h"
#include "core/SoftwareCompare.h"
#include "core/SoftwareInventory.h"
#include "util/Json.h"
#include "util/StringUtils.h"

#include <string>

namespace minisys {
namespace {

SoftwareEntry E(const wchar_t* name, const wchar_t* version,
                const wchar_t* category = L"dev") {
    SoftwareEntry e;
    e.matchKey = SoftwareInventory::NormalizeMatchKey(name);
    e.name = name;
    e.version = version;
    e.category = category;
    e.publisher = L"Vendor, Inc.";
    e.sources = { SoftwareSource::Arp64 };
    return e;
}

InventorySnapshot Snap(const wchar_t* host, const wchar_t* generatedAt,
                       std::vector<SoftwareEntry> entries) {
    InventorySnapshot s;
    s.machine.host = host;
    s.machine.user = L"someone";
    s.machine.osCaption = L"Windows 11 Pro";
    s.generatedAt = generatedAt;
    s.toolVersion = L"v2.29 build 160";
    for (const auto& e : entries) {
        s.categories[e.category] = SoftwareInventory::CategoryLabel(e.category);
    }
    s.entries = std::move(entries);
    return s;
}

const CompareRow* Find(const CompareResult& r, const wchar_t* key) {
    for (const auto& row : r.rows) {
        if (row.matchKey == key) return &row;
    }
    return nullptr;
}

// A realistic pair of machines: six products in common (one older, one
// newer, one with a version missing), one left behind, one added.
InventorySnapshot OldPc() {
    return Snap(L"OLD-PC", L"2026-12-18 09:00:00", {
        E(L"Git", L"2.45.1"),
        E(L"Python 3.12.10 (64-bit)", L"3.12.10"),
        E(L"Steam", L"2024.11.15.0", L"game"),
        E(L"VLC media player", L"3.0.20", L"media"),
        E(L"Java 8 Update 391", L"8.0.3910.10", L"runtime"),
        E(L"Java 8 Update 411", L"8.0.4110.10", L"runtime"),
        [] {
            SoftwareEntry e = E(L"Old Only App", L"1.0", L"other");
            e.installLocation = L"C:\\Program Files\\Old Only App";
            e.sizeBytes = 4096;
            e.sizeSource = SizeSource::Estimated;
            return e;
        }(),
    });
}

InventorySnapshot NewPc() {
    return Snap(L"NEW-PC", L"2026-12-20 10:00:00", {
        E(L"Git version 2.47.0", L"2.47.0"),
        E(L"Python 3.12.10 (64-bit)", L"3.12.10"),
        E(L"Steam", L"2024.11.15.0", L"game"),
        E(L"VLC media player", L"3.0.18", L"media"),
        E(L"Java 8 Update 411", L"8.0.4110.10", L"runtime"),
        E(L"New Only App", L"2.0", L"other"),
    });
}

TEST(SoftwareCompareTests, TwoMachinesSideBySide) {
    const CompareResult r =
        SoftwareCompare::Compare(OldPc(), NewPc(), CompareOptions{}, true);

    EXPECT_EQ(r.oldHost, L"OLD-PC");
    EXPECT_EQ(r.newHost, L"NEW-PC");
    EXPECT_EQ(r.oldGeneratedAt, L"2026-12-18 09:00:00");
    EXPECT_TRUE(r.newIsLive);
    EXPECT_EQ(r.oldTotal, 6u);     // seven rows, but Java's two versions are one product
    EXPECT_EQ(r.newTotal, 6u);
    EXPECT_EQ(r.matched, 2u);
    EXPECT_EQ(r.version, 2u);
    EXPECT_EQ(r.partial, 1u);
    EXPECT_EQ(r.missing, 1u);
    EXPECT_EQ(r.extra, 1u);
    EXPECT_EQ(r.skipped, 0u);
    EXPECT_EQ(r.Actionable(), 2u);
    ASSERT_EQ(r.rows.size(), 7u);

    // Same product, same version.
    const CompareRow* python = Find(r, L"python (64-bit)");
    ASSERT_NE(python, nullptr);
    EXPECT_EQ(python->status, CompareStatus::Matched);
    EXPECT_TRUE(python->note.empty());
    EXPECT_FALSE(python->noteWarn);
    EXPECT_TRUE(python->hasOld && python->hasNew);
    EXPECT_EQ(python->categoryLabel, L"开发工具");

    // The new PC's version is newer: worth saying, nothing to do.
    const CompareRow* git = Find(r, L"git");
    ASSERT_NE(git, nullptr);
    EXPECT_EQ(git->status, CompareStatus::Version);
    EXPECT_FALSE(git->noteWarn);
    EXPECT_NE(git->note.find(L"新机版本更新（2.45.1 → 2.47.0）"), std::wstring::npos)
        << WideToUtf8(git->note);
    // The user knows the old PC's spelling.
    EXPECT_EQ(git->name, L"Git");

    // The new PC's version is older: a warning.
    const CompareRow* vlc = Find(r, L"vlc media player");
    ASSERT_NE(vlc, nullptr);
    EXPECT_EQ(vlc->status, CompareStatus::Version);
    EXPECT_TRUE(vlc->noteWarn);
    EXPECT_NE(vlc->note.find(L"新机版本更旧（3.0.20 → 3.0.18）"), std::wstring::npos)
        << WideToUtf8(vlc->note);

    // Two versions on the old PC, one on the new: what exactly is missing.
    const CompareRow* java = Find(r, L"java 8");
    ASSERT_NE(java, nullptr);
    EXPECT_EQ(java->status, CompareStatus::Partial);
    ASSERT_EQ(java->oldSide.versions.size(), 2u);
    ASSERT_EQ(java->newSide.versions.size(), 1u);
    EXPECT_EQ(java->newSide.versions[0], L"8.0.4110.10");
    EXPECT_NE(java->note.find(L"缺少版本 8.0.3910.10"), std::wstring::npos)
        << WideToUtf8(java->note);

    // Left behind — with the facts needed to reinstall it.
    const CompareRow* gone = Find(r, L"old only app");
    ASSERT_NE(gone, nullptr);
    EXPECT_EQ(gone->status, CompareStatus::Missing);
    EXPECT_TRUE(gone->hasOld);
    EXPECT_FALSE(gone->hasNew);
    EXPECT_EQ(gone->oldSide.location, L"C:\\Program Files\\Old Only App");
    EXPECT_EQ(gone->oldSide.sizeBytes, 4096u);
    EXPECT_TRUE(gone->newSide.versions.empty());

    // Arrived with the new PC.
    const CompareRow* added = Find(r, L"new only app");
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(added->status, CompareStatus::Extra);
    EXPECT_FALSE(added->hasOld);
    EXPECT_TRUE(added->hasNew);
    EXPECT_EQ(added->name, L"New Only App");
}

TEST(SoftwareCompareTests, ActionableRowsComeFirst) {
    const CompareResult r =
        SoftwareCompare::Compare(OldPc(), NewPc(), CompareOptions{}, false);
    // Missing, Partial, Version, Extra, Matched — then by category, then name.
    const std::vector<CompareStatus> want = {
        CompareStatus::Missing, CompareStatus::Partial, CompareStatus::Version,
        CompareStatus::Version, CompareStatus::Extra, CompareStatus::Matched,
        CompareStatus::Matched,
    };
    ASSERT_EQ(r.rows.size(), want.size());
    for (size_t i = 0; i < want.size(); ++i) {
        EXPECT_EQ(r.rows[i].status, want[i]) << "row " << i << " " << WideToUtf8(r.rows[i].name);
    }
    EXPECT_EQ(r.rows[2].name, L"Git");     // 开发工具 before 影音与创作
    EXPECT_EQ(r.rows[3].name, L"VLC media player");
}

TEST(SoftwareCompareTests, ByCategoryCountsTheWork) {
    const CompareResult r =
        SoftwareCompare::Compare(OldPc(), NewPc(), CompareOptions{}, false);
    ASSERT_EQ(r.byCategory.size(), 5u);   // dev, game, media, runtime, other
    // The category with the most to do leads.
    EXPECT_EQ(r.byCategory[0].id, L"other");
    EXPECT_EQ(r.byCategory[0].missing, 1u);
    EXPECT_EQ(r.byCategory[0].extra, 1u);
    EXPECT_EQ(r.byCategory[0].oldCount, 1u);
    EXPECT_EQ(r.byCategory[0].newCount, 1u);
    for (const auto& c : r.byCategory) {
        if (c.id == L"dev") {
            EXPECT_EQ(c.matched, 1u);
            EXPECT_EQ(c.version, 1u);
        } else if (c.id == L"runtime") {
            EXPECT_EQ(c.partial, 1u);
            EXPECT_EQ(c.oldCount, 1u);
        } else if (c.id == L"game") {
            EXPECT_EQ(c.matched, 1u);
            EXPECT_EQ(c.label, L"游戏与平台");
        }
    }
    // Every row is counted exactly once across the categories.
    size_t sum = 0;
    for (const auto& c : r.byCategory) sum += c.matched + c.version + c.partial + c.missing + c.extra;
    EXPECT_EQ(sum, r.rows.size());
}

TEST(SoftwareCompareTests, VersionEdgeCasesAreWordedNotCoded) {
    auto one = [](const wchar_t* a, const wchar_t* b) {
        InventorySnapshot o = Snap(L"O", L"t", { E(L"App", a) });
        InventorySnapshot n = Snap(L"N", L"t", { E(L"App", b) });
        const CompareResult r = SoftwareCompare::Compare(o, n, CompareOptions{}, false);
        return r.rows[0];
    };
    CompareRow row = one(L"12.0", L"12.0.0");
    EXPECT_EQ(row.status, CompareStatus::Matched);      // the same version, spelled shorter

    row = one(L"1.2", L"");
    EXPECT_EQ(row.status, CompareStatus::Version);
    EXPECT_TRUE(row.noteWarn);
    EXPECT_NE(row.note.find(L"没有登记版本号（旧机 1.2）"), std::wstring::npos)
        << WideToUtf8(row.note);

    row = one(L"", L"2.0");
    EXPECT_EQ(row.status, CompareStatus::Version);
    EXPECT_TRUE(row.noteWarn);
    EXPECT_NE(row.note.find(L"旧机没有登记版本号（新机 2.0）"), std::wstring::npos)
        << WideToUtf8(row.note);

    row = one(L"", L"");
    EXPECT_EQ(row.status, CompareStatus::Matched);      // neither registered one: nothing to say

    // A letter suffix is a later build — ordered, and said in words.
    row = one(L"1.2", L"1.2b");
    EXPECT_EQ(row.status, CompareStatus::Version);
    EXPECT_FALSE(row.noteWarn);
    EXPECT_NE(row.note.find(L"新机版本更新（1.2 → 1.2b）"), std::wstring::npos)
        << WideToUtf8(row.note);

    // A number against a letter cannot be ordered: left to the user.
    row = one(L"1.0", L"v1.1");
    EXPECT_EQ(row.status, CompareStatus::Version);
    EXPECT_TRUE(row.noteWarn);
    EXPECT_NE(row.note.find(L"版本号写法不同（1.0 → v1.1）"), std::wstring::npos)
        << WideToUtf8(row.note);
}

TEST(SoftwareCompareTests, JavaUpdatesAreOneProductWithDifferentVersions) {
    // The registry spells Oracle's JRE "Java 8 Update 391": a new PC with
    // Update 411 is "version differs", not "Java is missing" + "Java is extra".
    InventorySnapshot o = Snap(L"OLD", L"t", { E(L"Java 8 Update 391", L"8.0.3910.10", L"runtime") });
    InventorySnapshot n = Snap(L"NEW", L"t", { E(L"Java 8 Update 411", L"8.0.4110.10", L"runtime") });
    CompareResult r = SoftwareCompare::Compare(o, n, CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_EQ(r.rows[0].status, CompareStatus::Version);
    EXPECT_FALSE(r.rows[0].noteWarn);
    EXPECT_EQ(r.missing, 0u);
    EXPECT_EQ(r.extra, 0u);
    EXPECT_EQ(r.Actionable(), 0u);
    EXPECT_NE(r.rows[0].note.find(L"8.0.3910.10 → 8.0.4110.10"), std::wstring::npos)
        << WideToUtf8(r.rows[0].note);
}

TEST(SoftwareCompareTests, SeveralVersionsOfOneProductAreOneRow) {
    const InventorySnapshot one = Snap(L"O", L"t", { E(L"Python 3.12.10", L"3.12.10") });
    const InventorySnapshot two = Snap(L"N", L"t", { E(L"Python 3.12.10", L"3.12.10"),
                                                     E(L"Python 3.13.7", L"3.13.7") });

    // More versions on the new PC: fine, and said.
    CompareResult r = SoftwareCompare::Compare(one, two, CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_EQ(r.rows[0].status, CompareStatus::Matched);
    EXPECT_FALSE(r.rows[0].noteWarn);
    EXPECT_NE(r.rows[0].note.find(L"新机多出版本 3.13.7"), std::wstring::npos)
        << WideToUtf8(r.rows[0].note);
    ASSERT_EQ(r.rows[0].newSide.versions.size(), 2u);
    EXPECT_EQ(r.newTotal, 1u);

    // Fewer: the missing one is named.
    r = SoftwareCompare::Compare(two, one, CompareOptions{}, false);
    EXPECT_EQ(r.rows[0].status, CompareStatus::Partial);
    EXPECT_NE(r.rows[0].note.find(L"缺少版本 3.13.7"), std::wstring::npos)
        << WideToUtf8(r.rows[0].note);
    EXPECT_EQ(r.Actionable(), 1u);

    // The same two, registered in the other order: nothing to say.
    InventorySnapshot same = Snap(L"N", L"t", { E(L"Python 3.13.7", L"3.13.7"),
                                                E(L"Python 3.12.10", L"3.12.10") });
    r = SoftwareCompare::Compare(two, same, CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_EQ(r.rows[0].status, CompareStatus::Matched);
    EXPECT_TRUE(r.rows[0].note.empty());
    ASSERT_EQ(r.rows[0].oldSide.versions.size(), 2u);
    EXPECT_EQ(r.rows[0].oldSide.versions[0], L"3.12.10");   // in version order
    EXPECT_EQ(r.rows[0].oldSide.versions[1], L"3.13.7");
}

TEST(SoftwareCompareTests, AliasMergesDifferentlySpelledRegistrations) {
    // The ARP entry and the MSIX package of one product do not always share a
    // normalized name; the package identity (the alias) joins them.
    SoftwareEntry a = E(L"Old Spelling", L"1.0");
    a.matchKey = L"old spelling";
    a.alias = L"contoso.widget";
    SoftwareEntry b = E(L"Contoso Widget", L"1.0");
    b.matchKey = L"contoso widget";
    b.alias = L"contoso.widget";
    b.sources = { SoftwareSource::Appx };

    const CompareResult r = SoftwareCompare::Compare(Snap(L"O", L"t", { a }),
                                                     Snap(L"N", L"t", { b }),
                                                     CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_EQ(r.rows[0].status, CompareStatus::Matched);
    EXPECT_TRUE(r.rows[0].hasOld && r.rows[0].hasNew);
    EXPECT_EQ(r.rows[0].matchKey, L"old spelling");    // the old PC's key leads
    EXPECT_EQ(r.rows[0].name, L"Old Spelling");
    EXPECT_EQ(r.oldTotal, 1u);
    EXPECT_EQ(r.newTotal, 1u);
}

TEST(SoftwareCompareTests, InboxAppsAndUpdatesAreSkippedNotMissing) {
    SoftwareEntry photos = E(L"Photos", L"2024.11070.11002.0", L"inbox");
    photos.isInbox = true;
    SoftwareEntry patch = E(L"KB5034123", L"1.0", L"runtime");
    patch.isUpdate = true;
    SoftwareEntry normal = E(L"VLC media player", L"3.0.20", L"media");
    const InventorySnapshot o = Snap(L"O", L"t", { photos, patch, normal });
    const InventorySnapshot n = Snap(L"N", L"t", {});

    CompareResult r = SoftwareCompare::Compare(o, n, CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 3u);
    const CompareRow* p = Find(r, L"photos");
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->status, CompareStatus::Skipped);
    EXPECT_NE(p->note.find(L"系统自带应用"), std::wstring::npos) << WideToUtf8(p->note);
    const CompareRow* kb = Find(r, L"kb5034123");
    ASSERT_NE(kb, nullptr);
    EXPECT_EQ(kb->status, CompareStatus::Skipped);
    EXPECT_NE(kb->note.find(L"更新补丁"), std::wstring::npos) << WideToUtf8(kb->note);
    EXPECT_EQ(r.skipped, 2u);
    EXPECT_EQ(r.missing, 1u);      // only VLC is the user's job
    EXPECT_EQ(r.Actionable(), 1u);
    // Skipped rows are nobody's work: not in a category either.
    for (const auto& c : r.byCategory) EXPECT_NE(c.id, L"inbox");

    // Asked for explicitly, they are compared like everything else.
    CompareOptions opt;
    opt.includeInbox = true;
    r = SoftwareCompare::Compare(o, n, opt, false);
    EXPECT_EQ(Find(r, L"photos")->status, CompareStatus::Missing);
    EXPECT_EQ(Find(r, L"kb5034123")->status, CompareStatus::Skipped);
    opt.includeUpdates = true;
    r = SoftwareCompare::Compare(o, n, opt, false);
    EXPECT_EQ(Find(r, L"kb5034123")->status, CompareStatus::Missing);
    EXPECT_EQ(r.skipped, 0u);

    // A flag on EITHER side skips the product.
    SoftwareEntry nowInbox = normal;
    nowInbox.isInbox = true;
    r = SoftwareCompare::Compare(Snap(L"O", L"t", { normal }), Snap(L"N", L"t", { nowInbox }),
                                 CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_EQ(r.rows[0].status, CompareStatus::Skipped);
}

TEST(SoftwareCompareTests, HiddenComponentsNeverTakePart) {
    SoftwareEntry hidden = E(L"Shared Component", L"1.0");
    hidden.isHidden = true;
    SoftwareEntry shown = E(L"App", L"1.0");
    const CompareResult r = SoftwareCompare::Compare(Snap(L"O", L"t", { hidden, shown }),
                                                     Snap(L"N", L"t", { shown }),
                                                     CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_EQ(r.rows[0].name, L"App");
    EXPECT_EQ(r.oldTotal, 1u);
}

TEST(SoftwareCompareTests, AMigratedAppSaysItsDataLivesElsewhere) {
    SoftwareEntry app = E(L"Big App", L"5.0", L"media");
    app.installLocation = L"C:\\Program Files\\Big App";
    app.reparseTarget = L"D:\\MigratedApps\\Big App";
    const CompareResult r = SoftwareCompare::Compare(Snap(L"O", L"t", { app }),
                                                     Snap(L"N", L"t", {}),
                                                     CompareOptions{}, false);
    const CompareRow* row = Find(r, L"big app");
    ASSERT_NE(row, nullptr);
    EXPECT_EQ(row->status, CompareStatus::Missing);
    EXPECT_TRUE(row->noteWarn);
    EXPECT_NE(row->note.find(L"Junction"), std::wstring::npos) << WideToUtf8(row->note);
    EXPECT_NE(row->note.find(L"D:\\MigratedApps\\Big App"), std::wstring::npos)
        << WideToUtf8(row->note);
}

TEST(SoftwareCompareTests, SelfCompareIsAllMatched) {
    const InventorySnapshot s = OldPc();
    const CompareResult r = SoftwareCompare::Compare(s, s, CompareOptions{}, false);
    // Seven entries, six products — Java's two updates are one row.
    EXPECT_EQ(r.matched, 6u);
    EXPECT_EQ(r.rows.size(), 6u);
    EXPECT_EQ(r.version, 0u);
    EXPECT_EQ(r.partial, 0u);
    EXPECT_EQ(r.missing, 0u);
    EXPECT_EQ(r.extra, 0u);
    EXPECT_EQ(r.Actionable(), 0u);
    for (const auto& row : r.rows) EXPECT_TRUE(row.note.empty()) << WideToUtf8(row.name);
}

TEST(SoftwareCompareTests, OldPcCategoryLabelsWin) {
    // The user sorted the categories on the old PC; its spelling is the one
    // they will recognise.
    InventorySnapshot o = Snap(L"O", L"t", { E(L"Git", L"2.45.1") });
    o.categories[L"dev"] = L"我的开发工具";
    const CompareResult r = SoftwareCompare::Compare(o, Snap(L"N", L"t", {}),
                                                     CompareOptions{}, false);
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_EQ(r.rows[0].category, L"dev");
    EXPECT_EQ(r.rows[0].categoryLabel, L"我的开发工具");
    EXPECT_EQ(r.byCategory[0].label, L"我的开发工具");
}

TEST(SoftwareCompareTests, JsonPayloadIsWhatTheReportAndTheCliConsume) {
    const CompareResult r = SoftwareCompare::Compare(OldPc(), NewPc(), CompareOptions{}, true);
    const Json j = SoftwareCompare::ToJson(r, L"v2.29 build 160", L"2026-12-20 10:00:05");
    const std::wstring text = j.Dump();

    Json back;
    std::wstring err;
    ASSERT_TRUE(Json::Parse(text, back, err)) << WideToUtf8(err);
    EXPECT_EQ(back.Get(L"kind").AsString(), L"compare");
    EXPECT_EQ(back.Get(L"schema").AsString(), L"minisys-software-compare/1");
    EXPECT_EQ(back.Get(L"tool").AsString(), L"MiniSys v2.29 build 160");
    EXPECT_EQ(back.Get(L"generatedAt").AsString(), L"2026-12-20 10:00:05");
    EXPECT_EQ(back.Get(L"old").Get(L"host").AsString(), L"OLD-PC");
    EXPECT_FALSE(back.Get(L"old").Get(L"live").AsBool(true));
    EXPECT_EQ(back.Get(L"old").Get(L"total").AsNumber(), 6.0);
    EXPECT_EQ(back.Get(L"new").Get(L"host").AsString(), L"NEW-PC");
    EXPECT_TRUE(back.Get(L"new").Get(L"live").AsBool(false));
    EXPECT_EQ(back.Get(L"new").Get(L"machine").Get(L"osCaption").AsString(), L"Windows 11 Pro");

    const Json& sum = back.Get(L"summary");
    EXPECT_EQ(sum.Get(L"matched").AsNumber(-1), 2.0);
    EXPECT_EQ(sum.Get(L"version").AsNumber(-1), 2.0);
    EXPECT_EQ(sum.Get(L"partial").AsNumber(-1), 1.0);
    EXPECT_EQ(sum.Get(L"missing").AsNumber(-1), 1.0);
    EXPECT_EQ(sum.Get(L"extra").AsNumber(-1), 1.0);
    EXPECT_EQ(sum.Get(L"skipped").AsNumber(-1), 0.0);
    ASSERT_EQ(sum.Get(L"byCategory").Size(), 5u);
    EXPECT_EQ(sum.Get(L"byCategory").Items()[0].Get(L"id").AsString(), L"other");

    const auto& rows = back.Get(L"rows").Items();
    ASSERT_EQ(rows.size(), 7u);
    EXPECT_EQ(rows[0].Get(L"status").AsString(), L"MISSING");
    EXPECT_EQ(rows[0].Get(L"matchKey").AsString(), L"old only app");
    EXPECT_EQ(rows[0].Get(L"categoryLabel").AsString(), L"未分类");
    EXPECT_TRUE(rows[0].Get(L"old").IsObject());
    EXPECT_TRUE(rows[0].Get(L"new").IsNull());     // null, not {} — the PC lacks it
    EXPECT_EQ(rows[0].Get(L"old").Get(L"location").AsString(),
              L"C:\\Program Files\\Old Only App");
    EXPECT_EQ(rows[1].Get(L"status").AsString(), L"PARTIAL");
    EXPECT_EQ(rows[2].Get(L"status").AsString(), L"VERSION");
    EXPECT_FALSE(rows[2].Get(L"noteWarn").AsBool(true));
    EXPECT_TRUE(rows[3].Get(L"noteWarn").AsBool(false));
    EXPECT_EQ(rows[4].Get(L"status").AsString(), L"EXTRA");
    EXPECT_TRUE(rows[4].Get(L"old").IsNull());
    EXPECT_EQ(rows[5].Get(L"status").AsString(), L"MATCHED");
    // Status spellings are the template's contract.
    EXPECT_STREQ(SoftwareCompare::StatusKey(CompareStatus::Missing), L"MISSING");
    EXPECT_STREQ(SoftwareCompare::StatusKey(CompareStatus::Partial), L"PARTIAL");
    EXPECT_STREQ(SoftwareCompare::StatusKey(CompareStatus::Version), L"VERSION");
    EXPECT_STREQ(SoftwareCompare::StatusKey(CompareStatus::Matched), L"MATCHED");
    EXPECT_STREQ(SoftwareCompare::StatusKey(CompareStatus::Extra), L"EXTRA");
    EXPECT_STREQ(SoftwareCompare::StatusKey(CompareStatus::Skipped), L"SKIPPED");
}

TEST(SoftwareCompareTests, EmptySnapshotsCompareToNothing) {
    const CompareResult r = SoftwareCompare::Compare(Snap(L"O", L"t", {}),
                                                     Snap(L"N", L"t", {}),
                                                     CompareOptions{}, false);
    EXPECT_TRUE(r.rows.empty());
    EXPECT_TRUE(r.byCategory.empty());
    EXPECT_EQ(r.Actionable(), 0u);
    EXPECT_EQ(r.oldTotal, 0u);
    // … and the report still renders (it says so in words).
    const std::string html =
        ReportHtml::Render(SoftwareCompare::ToJson(r, L"t", L"2026-12-20 10:00:05"));
    EXPECT_GT(html.size(), 1000u);
}

} // namespace
} // namespace minisys
