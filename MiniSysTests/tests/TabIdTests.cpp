// v2.29: 软件清单 was appended to TabId (values are persisted and name the
// result caches) but sits in the middle of the tab strip. The strip's index
// and the enum's value are therefore two different numbers, and every
// TabCtrl index has to go through the pair below.
#include <gtest/gtest.h>

#include "core/TabId.h"

namespace minisys {
namespace {

TEST(TabIdTests, DisplayOrderRoundTrips) {
    ASSERT_EQ(kTabDisplayCount, static_cast<int>(TabId::Count));
    bool seen[static_cast<int>(TabId::Count)] = {};
    for (int i = 0; i < kTabDisplayCount; ++i) {
        const TabId tab = TabFromDisplayIndex(i);
        EXPECT_EQ(DisplayIndexOf(tab), i) << "slot " << i;
        const int value = static_cast<int>(tab);
        EXPECT_GE(value, 0);
        EXPECT_LT(value, kTabDisplayCount);
        EXPECT_FALSE(seen[value]) << "every tab exactly once";
        seen[value] = true;
    }
}

TEST(TabIdTests, SoftwareSitsAfterAppsAndBeforeFolderAnalysis) {
    // The strip: 垃圾清理 文件搜索 大文件/去重 应用迁移 软件清单 文件夹分析 操作历史
    EXPECT_EQ(TabFromDisplayIndex(0), TabId::Junk);
    EXPECT_EQ(TabFromDisplayIndex(1), TabId::Search);
    EXPECT_EQ(TabFromDisplayIndex(2), TabId::LargeFiles);
    EXPECT_EQ(TabFromDisplayIndex(3), TabId::Apps);
    EXPECT_EQ(TabFromDisplayIndex(4), TabId::Software);
    EXPECT_EQ(TabFromDisplayIndex(5), TabId::FolderTree);
    EXPECT_EQ(TabFromDisplayIndex(6), TabId::History);
    EXPECT_EQ(DisplayIndexOf(TabId::Software), 4);
    // Value 6 is NOT slot 6 — the mix-up these helpers exist to prevent.
    EXPECT_NE(DisplayIndexOf(TabId::Software), static_cast<int>(TabId::Software));
    EXPECT_NE(TabFromDisplayIndex(static_cast<int>(TabId::Software)), TabId::Software);
}

TEST(TabIdTests, OutOfRangeSlotsFallBackToTheFirstTab) {
    EXPECT_EQ(TabFromDisplayIndex(-1), TabId::Junk);
    EXPECT_EQ(TabFromDisplayIndex(kTabDisplayCount), TabId::Junk);
    EXPECT_EQ(TabFromDisplayIndex(99), TabId::Junk);
}

} // namespace
} // namespace minisys
