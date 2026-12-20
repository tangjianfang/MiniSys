#include <gtest/gtest.h>

#include "core/Cli.h"
#include "core/TabId.h"
#include "util/StringUtils.h"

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
        auto c = cli::Parse({ h });
        EXPECT_EQ(c.action, Action::Help) << h;
        EXPECT_TRUE(c.explicitHelp) << h;      // exits 0
    }
    EXPECT_NE(cli::Usage().find(L"delete"), std::wstring::npos);
    EXPECT_NE(cli::Usage().find(L"results-search.jsonl"), std::wstring::npos);
}

TEST(CliTests, UsageErrorsAreHelpButNotExitZero) {
    // v2.29: Help reached through a mistake must not read as success.
    for (std::vector<std::wstring> args : { std::vector<std::wstring>{ L"scan", L"--tab", L"bogus" },
                                            std::vector<std::wstring>{ L"scan", L"--tab" },
                                            std::vector<std::wstring>{ L"search" },
                                            std::vector<std::wstring>{ L"delete" },
                                            std::vector<std::wstring>{ L"compare" },
                                            std::vector<std::wstring>{ L"inventory", L"--out" } }) {
        auto c = cli::Parse(args);
        EXPECT_EQ(c.action, Action::Help) << WideToUtf8(args[0]);
        EXPECT_FALSE(c.explicitHelp);
    }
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
    EXPECT_TRUE(cli::TryTabFromName(L"software", t));      // v2.29
    EXPECT_EQ(t, static_cast<int>(TabId::Software));
    EXPECT_EQ(cli::Parse({ L"scan", L"--tab", L"software" }).action, Action::Scan);
    EXPECT_FALSE(cli::TryTabFromName(L"all", t));
    EXPECT_FALSE(cli::TryTabFromName(L"history", t)) << "not a scan tab";
    EXPECT_FALSE(cli::TryTabFromName(L"nope", t));
}

// ---- v2.29: inventory / compare (read-only) ------------------------------------------

TEST(CliTests, InventoryParsing) {
    auto c = cli::Parse({ L"inventory" });
    EXPECT_EQ(c.action, Action::Inventory);
    EXPECT_TRUE(c.outJson.empty());      // default files on the Desktop
    EXPECT_TRUE(c.outHtml.empty());
    EXPECT_FALSE(c.includeHidden);
    EXPECT_FALSE(c.noAppx);
    EXPECT_FALSE(c.openReport);

    c = cli::Parse({ L"inventory", L"--out", L"a.json", L"--html=b.html", L"--all",
                     L"--no-appx", L"--open" });
    EXPECT_EQ(c.action, Action::Inventory);
    EXPECT_EQ(c.outJson, L"a.json");
    EXPECT_EQ(c.outHtml, L"b.html");
    EXPECT_TRUE(c.includeHidden);
    EXPECT_TRUE(c.noAppx);
    EXPECT_TRUE(c.openReport);
    EXPECT_TRUE(cli::Parse({ L"inventory", L"--include-hidden" }).includeHidden);

    // A usage error prints help instead of doing something else.
    EXPECT_EQ(cli::Parse({ L"inventory", L"--out" }).action, Action::Help);          // no value
    EXPECT_EQ(cli::Parse({ L"inventory", L"--out=" }).action, Action::Help);         // empty value
    EXPECT_EQ(cli::Parse({ L"inventory", L"--out", L"--open" }).action, Action::Help);
    EXPECT_EQ(cli::Parse({ L"inventory", L"--htmll", L"x.html" }).action, Action::Help);   // typo
    EXPECT_EQ(cli::Parse({ L"inventory", L"out.json" }).action, Action::Help);       // --out names it
}

TEST(CliTests, CompareParsing) {
    auto c = cli::Parse({ L"compare", L"old.json" });
    EXPECT_EQ(c.action, Action::Compare);
    EXPECT_EQ(c.oldFile, L"old.json");
    EXPECT_TRUE(c.newFile.empty());      // "" = scan this PC now
    EXPECT_FALSE(c.includeInbox);
    EXPECT_FALSE(c.includeUpdates);

    c = cli::Parse({ L"compare", L"old.json", L"new.json", L"--html", L"r.html",
                     L"--json=r.json", L"--include-inbox", L"--include-updates" });
    EXPECT_EQ(c.action, Action::Compare);
    EXPECT_EQ(c.oldFile, L"old.json");
    EXPECT_EQ(c.newFile, L"new.json");
    EXPECT_EQ(c.outHtml, L"r.html");
    EXPECT_EQ(c.outJson, L"r.json");
    EXPECT_TRUE(c.includeInbox);
    EXPECT_TRUE(c.includeUpdates);

    // Options and operands in any order.
    c = cli::Parse({ L"compare", L"--html=r.html", L"C:\\old pc\\清单.json", L"--open" });
    EXPECT_EQ(c.action, Action::Compare);
    EXPECT_EQ(c.oldFile, L"C:\\old pc\\清单.json");
    EXPECT_EQ(c.outHtml, L"r.html");
    EXPECT_TRUE(c.openReport);

    EXPECT_EQ(cli::Parse({ L"compare" }).action, Action::Help);       // nothing to compare with
    EXPECT_EQ(cli::Parse({ L"compare", L"--html", L"r.html" }).action, Action::Help);
    EXPECT_EQ(cli::Parse({ L"compare", L"a.json", L"b.json", L"c.json" }).action, Action::Help);
    EXPECT_EQ(cli::Parse({ L"compare", L"--json" }).action, Action::Help);
    EXPECT_EQ(cli::Parse({ L"compare", L"old.json", L"--incluede-inbox" }).action, Action::Help);
}

TEST(CliTests, NewCommandsAreCaseInsensitiveAndDocumented) {
    EXPECT_EQ(cli::Parse({ L"Inventory", L"--ALL" }).action, Action::Inventory);
    EXPECT_EQ(cli::Parse({ L"COMPARE", L"old.json" }).action, Action::Compare);

    const std::wstring usage = cli::Usage();
    for (const wchar_t* word : { L"inventory", L"compare", L"--out", L"--html", L"--json",
                                 L"results-software.jsonl", L"软件清单" }) {
        EXPECT_NE(usage.find(word), std::wstring::npos) << word;
    }
}

TEST(CliTests, OlderCommandsParseExactlyAsBefore) {
    // --out / --html / --json belong to inventory / compare. Anywhere else
    // they are what they always were: unknown flags, ignored (v2.27 rule).
    auto d = cli::Parse({ L"delete", L"--json", L"req.json" });
    EXPECT_EQ(d.action, Action::Delete);
    EXPECT_EQ(d.deleteFile, L"req.json");
    EXPECT_TRUE(d.outJson.empty());
    auto s = cli::Parse({ L"scan", L"--out" });
    EXPECT_EQ(s.action, Action::Scan);
    EXPECT_EQ(s.tab, L"all");
    auto q = cli::Parse({ L"search", L"--html=r.html", L"ext:pdb" });
    EXPECT_EQ(q.action, Action::Search);
    EXPECT_EQ(q.query, L"ext:pdb");
}

} // namespace
} // namespace minisys
