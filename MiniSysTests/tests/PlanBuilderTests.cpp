#include <gtest/gtest.h>

#include "core/PlanBuilder.h"

namespace minisys {
namespace {

ScanItem MakeItem(const wchar_t* path, unsigned long long size,
                  uint64_t mtime, const wchar_t* title = L"t") {
    ScanItem it;
    it.path = path;
    it.sizeBytes = size;
    it.lastWriteFiletime = mtime;
    it.title = title;
    return it;
}

TEST(PlanBuilderTests, BuildDeduplicatesIdenticalPaths) {
    std::vector<ScanItem> items{MakeItem(L"C:\\a", 10, 1), MakeItem(L"C:\\b", 20, 2)};
    // Same path selected twice (R-006-style duplicate rows) → single plan item.
    auto plan = PlanBuilder::Build(TabId::Junk, items, {0, 1, 0});
    ASSERT_EQ(plan.items.size(), 2u);
    EXPECT_EQ(plan.items[0].path.wstring(), L"C:\\a");
    EXPECT_EQ(plan.items[1].path.wstring(), L"C:\\b");
    EXPECT_NE(plan.planHash, 0u);
}

TEST(PlanBuilderTests, PlanMatchesSameList) {
    std::vector<ScanItem> items{MakeItem(L"C:\\a", 10, 1), MakeItem(L"C:\\b", 20, 2)};
    auto plan = PlanBuilder::Build(TabId::Junk, items, {0, 1});
    EXPECT_TRUE(PlanBuilder::PlanMatches(plan, items));
}

TEST(PlanBuilderTests, PlanStaleAfterRescan) {
    std::vector<ScanItem> items{MakeItem(L"C:\\a", 10, 1), MakeItem(L"C:\\b", 20, 2)};
    auto plan = PlanBuilder::Build(TabId::Junk, items, {0, 1});
    // A rescan replaced the results — index 1 now points at a different item.
    std::vector<ScanItem> rescanned{MakeItem(L"C:\\a", 10, 1),
                                    MakeItem(L"C:\\OTHER", 99, 9)};
    EXPECT_FALSE(PlanBuilder::PlanMatches(plan, rescanned));

    // No rescan, same content → still matches.
    EXPECT_TRUE(PlanBuilder::PlanMatches(plan, items));
}

TEST(PlanBuilderTests, OutOfRangeIndicesIgnored) {
    std::vector<ScanItem> items{MakeItem(L"C:\\a", 10, 1)};
    auto plan = PlanBuilder::Build(TabId::Junk, items, {0, 5, 99});
    ASSERT_EQ(plan.items.size(), 1u);
    EXPECT_EQ(plan.items[0].itemIdx, 0u);
    EXPECT_EQ(plan.items[0].sizeAtScan, 10u);
    EXPECT_EQ(plan.items[0].lastWriteAtScan, 1u);
}

TEST(PlanBuilderTests, MigrationContextCarried) {
    std::vector<ScanItem> items{MakeItem(L"C:\\App", 10, 1)};
    auto plan = PlanBuilder::Build(TabId::Apps, items, {0}, L"D:\\Migrated", true);
    EXPECT_EQ(plan.migrateTargetRoot, L"D:\\Migrated");
    EXPECT_TRUE(plan.useSymlink);
    EXPECT_EQ(plan.tab, TabId::Apps);
}

// v2.25 (REVIEW-2026-11-13 F1): a sha256-identical duplicate group selected
// to the LAST copy would destroy the only remaining instance once deletion
// became permanent — the builder must hold the newest member back.
namespace {
ScanItem DupItem(const wchar_t* path, uint64_t mtime, const wchar_t* group) {
    ScanItem it = MakeItem(path, 10, mtime);
    it.groupKey = group;
    return it;
}
} // namespace

TEST(PlanBuilderTests, FullySelectedDupGroupKeepsNewest) {
    std::vector<ScanItem> items{
        DupItem(L"C:\\newest.bin", 100, L"DUP-X"),   // scanner's [保留] row
        DupItem(L"C:\\old1.bin",    10, L"DUP-X"),
        DupItem(L"C:\\old2.bin",    20, L"DUP-X"),
    };
    // User checked ALL THREE (全选/反选 reaches this state).
    auto plan = PlanBuilder::Build(TabId::LargeFiles, items, {0, 1, 2});
    ASSERT_EQ(plan.items.size(), 2u);
    EXPECT_EQ(plan.items[0].path.wstring(), L"C:\\old1.bin");
    EXPECT_EQ(plan.items[1].path.wstring(), L"C:\\old2.bin");

    auto held = PlanBuilder::HeldBackDupMembers(items, {0, 1, 2});
    ASSERT_EQ(held.size(), 1u);
    EXPECT_EQ(held[0], 0u);   // newest kept
}

TEST(PlanBuilderTests, PartiallySelectedDupGroupNotHeldBack) {
    std::vector<ScanItem> items{
        DupItem(L"C:\\newest.bin", 100, L"DUP-X"),
        DupItem(L"C:\\old1.bin",    10, L"DUP-X"),
    };
    // The keep row is unchecked — nothing to protect.
    auto plan = PlanBuilder::Build(TabId::LargeFiles, items, {1});
    ASSERT_EQ(plan.items.size(), 1u);
    EXPECT_TRUE(PlanBuilder::HeldBackDupMembers(items, {1}).empty());
}

TEST(PlanBuilderTests, GroupsKeptSeparate) {
    std::vector<ScanItem> items{
        DupItem(L"C:\\a1", 5, L"DUP-A"),
        DupItem(L"C:\\a2", 9, L"DUP-A"),   // newest of A — held
        DupItem(L"C:\\b1", 7, L"DUP-B"),   // newest of B — held
        DupItem(L"C:\\b2", 3, L"DUP-B"),
    };
    auto plan = PlanBuilder::Build(TabId::LargeFiles, items, {0, 1, 2, 3});
    ASSERT_EQ(plan.items.size(), 2u);
    EXPECT_EQ(plan.items[0].path.wstring(), L"C:\\a1");
    EXPECT_EQ(plan.items[1].path.wstring(), L"C:\\b2");
}

} // namespace
} // namespace minisys
