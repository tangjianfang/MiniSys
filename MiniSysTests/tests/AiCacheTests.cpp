#include <gtest/gtest.h>

#include "core/AiCache.h"
#include "util/Json.h"

#include <windows.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace minisys {
namespace {

class AiCacheTests : public ::testing::Test {
protected:
    void SetUp() override {
        base_ = fs::temp_directory_path() /
            (L"minisys-aicache-" + std::to_wstring(::GetTickCount()));
        fs::create_directories(base_);
        AiCache::SetDirForTesting(base_);
    }
    void TearDown() override {
        AiCache::SetDirForTesting({});
        std::error_code ec;
        fs::remove_all(base_, ec);
    }
    fs::path base_;
};

ScanItem MakeRow(const wchar_t* path, unsigned long long size, uint64_t mtime,
                 const wchar_t* group = L"", const wchar_t* ruleId = L"user-temp") {
    ScanItem it;
    it.path = path;
    it.sizeBytes = size;
    it.lastWriteFiletime = mtime;
    it.category = L"System Temp";
    it.title = L"row";
    it.riskLevel = RiskLevel::Safe;
    it.recommended = true;
    it.ruleId = ruleId;
    it.groupKey = group;
    it.strategy = CleanStrategy::Quarantine;
    return it;
}

TEST_F(AiCacheTests, ExportLoadRoundTrip) {
    std::vector<ScanItem> rows{
        MakeRow(L"C:\\tmp\\a", 123, 456),
        MakeRow(L"C:\\tmp\\b", 999, 111, L"DUP-1", L""),
    };
    rows[1].riskLevel = RiskLevel::Cautious;
    rows[1].recommended = false;
    ASSERT_TRUE(AiCache::ExportTab(TabId::Junk, rows, 789, false));

    std::vector<ScanItem> back;
    uint64_t scanAt = 0;
    ASSERT_TRUE(AiCache::LoadTab(TabId::Junk, back, scanAt));
    ASSERT_EQ(back.size(), 2u);
    EXPECT_EQ(scanAt, 789u);
    EXPECT_EQ(back[0].path.wstring(), L"C:\\tmp\\a");
    EXPECT_EQ(back[0].sizeBytes, 123u);
    EXPECT_EQ(back[0].lastWriteFiletime, 456u);
    EXPECT_EQ(back[0].riskLevel, RiskLevel::Safe);
    EXPECT_EQ(back[0].strategy, CleanStrategy::Quarantine);
    EXPECT_EQ(back[0].ruleId, L"user-temp");
    EXPECT_EQ(back[1].riskLevel, RiskLevel::Cautious);
    EXPECT_EQ(back[1].groupKey, L"DUP-1");
}

TEST_F(AiCacheTests, FileIsUtf8JsonlTextWithMetaHeader) {
    std::vector<ScanItem> rows{MakeRow(L"C:\\tmp\\x", 5, 6)};
    ASSERT_TRUE(AiCache::ExportTab(TabId::LargeFiles, rows, 1, false));
    std::ifstream f(base_ / L"results-largefiles.jsonl", std::ios::binary);
    ASSERT_TRUE(f);
    std::string text((std::istreambuf_iterator<char>(f)), {});
    // Header line carries _meta; row line carries the path.
    EXPECT_NE(text.find("_meta"), std::string::npos);
    EXPECT_NE(text.find("\"tab\":\"largefiles\""), std::string::npos);
    EXPECT_NE(text.find("C:\\\\tmp\\\\x"), std::string::npos);  // JSON-escaped
    EXPECT_NE(text.find("\"risk\":\"safe\""), std::string::npos);
}

TEST_F(AiCacheTests, EmptyListWritesHeaderOnly) {
    ASSERT_TRUE(AiCache::ExportTab(TabId::FolderTree, {}, 0, false));
    std::vector<ScanItem> back;
    uint64_t scanAt = 0;
    ASSERT_TRUE(AiCache::LoadTab(TabId::FolderTree, back, scanAt));
    EXPECT_TRUE(back.empty());
}

TEST_F(AiCacheTests, MissingFileLoadsFalse) {
    std::vector<ScanItem> back;
    uint64_t scanAt = 0;
    EXPECT_FALSE(AiCache::LoadTab(TabId::Apps, back, scanAt));
    EXPECT_TRUE(back.empty());
}

TEST_F(AiCacheTests, HistoryTabIsNotExported) {
    EXPECT_TRUE(AiCache::TabStem(TabId::History).empty());
    EXPECT_FALSE(AiCache::ExportTab(TabId::History, {}, 0, false));
}

TEST_F(AiCacheTests, StatusTextReportsCountsAndMissingTabs) {
    std::vector<ScanItem> rows{MakeRow(L"C:\\tmp\\a", 123, 456)};
    ASSERT_TRUE(AiCache::ExportTab(TabId::Junk, rows, 789, false));
    auto text = AiCache::StatusText();
    EXPECT_NE(text.find(L"垃圾清理"), std::wstring::npos);
    EXPECT_NE(text.find(L"1 项"), std::wstring::npos);
    EXPECT_NE(text.find(L"大文件/去重"), std::wstring::npos);
    EXPECT_NE(text.find(L"无缓存"), std::wstring::npos);   // unscanned tab
    EXPECT_NE(text.find(L"扫描范围"), std::wstring::npos);
    EXPECT_NE(text.find(L"软件清单"), std::wstring::npos);   // v2.29
}

// v2.29: the 软件清单 is mirrored for the AI like every other tab, with the
// columns the page shows. It is an INVENTORY: its `path` is an install
// directory, so nothing may feed it back to `delete` (see AiDeleteTests).
TEST_F(AiCacheTests, SoftwareInventoryIsMirroredWithItsColumns) {
    EXPECT_EQ(AiCache::TabStem(TabId::Software), L"software");
    EXPECT_FALSE(AiCache::TabStem(TabId::Software).empty());

    std::vector<ScanItem> rows{MakeRow(L"C:\\Program Files\\Git", 300, 1)};
    rows[0].uid = L"git";
    rows[0].title = L"Git";
    rows[0].version = L"2.45.1";
    rows[0].publisher = L"The Git Development Community";
    rows[0].sources = L"Arp64,Appx";
    rows[0].category = L"dev";
    rows[0].riskLevel = RiskLevel::InfoOnly;
    rows[0].strategy = CleanStrategy::InfoOnly;
    ASSERT_TRUE(AiCache::ExportTab(TabId::Software, rows, 789, false));
    EXPECT_TRUE(fs::exists(base_ / L"results-software.jsonl"));

    std::vector<ScanItem> back;
    uint64_t scanAt = 0;
    ASSERT_TRUE(AiCache::LoadTab(TabId::Software, back, scanAt));
    ASSERT_EQ(back.size(), 1u);
    EXPECT_EQ(back[0].uid, L"git");
    EXPECT_EQ(back[0].version, L"2.45.1");
    EXPECT_EQ(back[0].publisher, L"The Git Development Community");
    EXPECT_EQ(back[0].sources, L"Arp64,Appx");
    EXPECT_EQ(back[0].riskLevel, RiskLevel::InfoOnly);
    EXPECT_EQ(scanAt, 789u);

    auto text = AiCache::StatusText();
    EXPECT_NE(text.find(L"软件清单"), std::wstring::npos);
    EXPECT_NE(text.find(L"1 项"), std::wstring::npos);
}

} // namespace
} // namespace minisys
