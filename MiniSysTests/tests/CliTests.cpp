#include <gtest/gtest.h>

#include "core/Cli.h"
#include "core/TabId.h"

namespace minisys {
namespace {

using cli::Action;

TEST(CliTests, NoArgsLaunchGui) {
    auto c = cli::Parse({});
    EXPECT_EQ(c.action, Action::Gui);
}

TEST(CliTests, ScanDefaultsToAllTabs) {
    auto c = cli::Parse({ L"scan" });
    EXPECT_EQ(c.action, Action::Scan);
    EXPECT_EQ(c.tab, L"all");
}

TEST(CliTests, ScanSingleTab) {
    for (const wchar_t* name : { L"junk", L"JUNK", L"largefiles", L"apps",
                                 L"foldertree" }) {
        auto c = cli::Parse({ L"scan", L"--tab", name });
        EXPECT_EQ(c.action, Action::Scan) << name;
        EXPECT_EQ(c.tab, name);
    }
    // Unknown tab → Help, never a silent full scan.
    auto bad = cli::Parse({ L"scan", L"--tab", L"bogus" });
    EXPECT_EQ(bad.action, Action::Help);
    // Missing value → Help.
    EXPECT_EQ(cli::Parse({ L"scan", L"--tab" }).action, Action::Help);
}

TEST(CliTests, SearchQueryForms) {
    auto c = cli::Parse({ L"search", L"ext:pdb", L"readme" });
    EXPECT_EQ(c.action, Action::Search);
    EXPECT_EQ(c.query, L"ext:pdb");           // first bare operand wins
    auto q = cli::Parse({ L"search", L"--query", L"多词 查询", L"--path" });
    EXPECT_EQ(q.query, L"多词 查询");
    EXPECT_TRUE(q.matchPath);
    // No query → Help (nothing to run).
    EXPECT_EQ(cli::Parse({ L"search" }).action, Action::Help);
    EXPECT_EQ(cli::Parse({ L"search", L"--path" }).action, Action::Help);
}

TEST(CliTests, DeleteForms) {
    auto c = cli::Parse({ L"delete", L"req.txt", L"--dry-run" });
    EXPECT_EQ(c.action, Action::Delete);
    EXPECT_EQ(c.deleteFile, L"req.txt");
    EXPECT_TRUE(c.dryRun);
    auto flipped = cli::Parse({ L"--dry-run", L"delete", L"req.txt" });
    EXPECT_EQ(flipped.deleteFile, L"req.txt");
    EXPECT_TRUE(flipped.dryRun);
    EXPECT_EQ(cli::Parse({ L"delete" }).action, Action::Help);
}

TEST(CliTests, LegacyFlagsAreAliases) {
    EXPECT_EQ(cli::Parse({ L"-ai-scan" }).action, Action::Scan);
    auto d = cli::Parse({ L"-ai-delete", L"req.txt", L"-dry-run" });
    EXPECT_EQ(d.action, Action::Delete);
    EXPECT_EQ(d.deleteFile, L"req.txt");
    EXPECT_TRUE(d.dryRun);
}

TEST(CliTests, StatusAndHelp) {
    EXPECT_EQ(cli::Parse({ L"status" }).action, Action::Status);
    for (const wchar_t* h : { L"help", L"--help", L"-h", L"/?" }) {
        EXPECT_EQ(cli::Parse({ h }).action, Action::Help) << h;
    }
    EXPECT_NE(cli::Usage().find(L"delete"), std::wstring::npos);
    EXPECT_NE(cli::Usage().find(L"results-search.jsonl"), std::wstring::npos);
}

TEST(CliTests, TakeoverIsAnOptionNotACommand) {
    auto c = cli::Parse({ L"-takeover" });
    EXPECT_EQ(c.action, Action::Gui);
    EXPECT_TRUE(c.takeover);
    auto s = cli::Parse({ L"scan", L"-takeover" });
    EXPECT_EQ(s.action, Action::Scan);
    EXPECT_TRUE(s.takeover);
}

TEST(CliTests, UnknownFlagsIgnoredForwardCompatible) {
    auto c = cli::Parse({ L"scan", L"--future-flag", L"x" });
    EXPECT_EQ(c.action, Action::Scan);
    // "--future-flag x" consumed as flag+value? It is unknown → NOT consumed;
    // "x" then lands as a bare operand, which scan ignores.
    EXPECT_EQ(c.tab, L"all");
}

TEST(CliTests, TabNameMapping) {
    int t = -1;
    EXPECT_TRUE(cli::TryTabFromName(L"junk", t));
    EXPECT_EQ(t, static_cast<int>(TabId::Junk));
    EXPECT_TRUE(cli::TryTabFromName(L"FolderTree", t));
    EXPECT_EQ(t, static_cast<int>(TabId::FolderTree));
    EXPECT_FALSE(cli::TryTabFromName(L"all", t));
    EXPECT_FALSE(cli::TryTabFromName(L"nope", t));
}

} // namespace
} // namespace minisys
