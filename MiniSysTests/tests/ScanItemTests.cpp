#include <gtest/gtest.h>

#include "core/Scanner.h"
#include "core/TabId.h"

namespace minisys {
namespace {

TEST(ScanItemTests, DefaultsMatchV2Contract) {
    ScanItem it;
    EXPECT_EQ(it.sizeBytes, 0u);
    EXPECT_EQ(it.createTime, 0u);
    EXPECT_TRUE(it.recommended);
    EXPECT_FALSE(it.dangerous);
    // v2 fields (M0): neutral defaults.
    EXPECT_TRUE(it.ruleId.empty());
    EXPECT_EQ(it.lastWriteFiletime, 0u);
    EXPECT_EQ(it.riskLevel, RiskLevel::Cautious);
}

TEST(ScanItemTests, RiskLevelOrdering) {
    // Safe < Cautious < Advanced < InfoOnly — used for confirmation strictness.
    EXPECT_LT(RiskLevel::Safe, RiskLevel::Cautious);
    EXPECT_LT(RiskLevel::Cautious, RiskLevel::Advanced);
    EXPECT_LT(RiskLevel::Advanced, RiskLevel::InfoOnly);
}

// The values are persisted (settings' lastTab) and name the result caches:
// append, never renumber. v2.29 added Software = 6.
TEST(TabIdTests, ValuesAreStableAndAppendOnly) {
    EXPECT_EQ(static_cast<int>(TabId::Junk), 0);
    EXPECT_EQ(static_cast<int>(TabId::Search), 1);
    EXPECT_EQ(static_cast<int>(TabId::LargeFiles), 2);
    EXPECT_EQ(static_cast<int>(TabId::Apps), 3);
    EXPECT_EQ(static_cast<int>(TabId::FolderTree), 4);
    EXPECT_EQ(static_cast<int>(TabId::History), 5);
    EXPECT_EQ(static_cast<int>(TabId::Software), 6);
    EXPECT_EQ(static_cast<int>(TabId::Count), 7);
}

} // namespace
} // namespace minisys
