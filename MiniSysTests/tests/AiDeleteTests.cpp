#include <gtest/gtest.h>

#include "core/AiCache.h"
#include "core/AiDelete.h"
#include "core/GuardRails.h"
#include "core/OperationLog.h"
#include "platform/Junction.h"
#include "util/Json.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace minisys {
namespace {

// The execute pass runs PermanentDeleteOp (→ real history.jsonl unless
// redirected) and the GUI-running gate is a live check; redirect everything
// per test.
class AiDeleteTests : public ::testing::Test {
protected:
    void SetUp() override {
        base_ = fs::temp_directory_path() /
            (L"minisys-aidel-" + std::to_wstring(::GetTickCount()));
        fs::create_directories(base_);
        AiCache::SetDirForTesting(base_);
        OperationLog::SetHistoryPathForTesting(base_ / L"history.jsonl");
    }
    void TearDown() override {
        AiCache::SetDirForTesting({});
        std::error_code ec;
        fs::remove_all(base_, ec);
    }
    fs::path base_;

    fs::path Touch(const fs::path& p, const char* content = "x") {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << content;
        return p;
    }

    uint64_t MtimeOf(const fs::path& p) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(LongPath(p).c_str(), GetFileExInfoStandard,
                                  &fad)) return 0;
        return (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
               static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    }

    unsigned long long SizeOf(const fs::path& p) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(LongPath(p).c_str(), GetFileExInfoStandard,
                                  &fad)) return 0;
        return (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) |
               static_cast<unsigned long long>(fad.nFileSizeLow);
    }

    // Universe row matching the on-disk facts (the normal -ai-scan shape).
    ScanItem UniverseRow(const fs::path& p) {
        ScanItem it;
        it.path = p;
        it.sizeBytes = SizeOf(p);
        it.lastWriteFiletime = MtimeOf(p);
        it.riskLevel = RiskLevel::Safe;
        it.strategy = CleanStrategy::Quarantine;
        return it;
    }

    fs::path WriteText(const std::wstring& name, const std::string& utf8) {
        auto p = base_ / name;
        std::ofstream(p, std::ios::binary | std::ios::trunc) << utf8;
        return p;
    }
};

TEST_F(AiDeleteTests, ParseRequestFileAcceptsBareAndJsonLines) {
    auto req = WriteText(L"req.txt",
        "# comment\r\n"
        "C:\\a\\b\r\n"
        "\"C:\\quoted path\"\r\n"
        "{\"path\":\"D:\\\\x\",\"sizeBytes\":5}\r\n"
        "\r\n"
        "not a path \x01?\r\n");   // parsed as a path; gates decide later
    size_t skipped = 99;
    auto reqs = AiDelete::ParseRequestFile(req, skipped);
    ASSERT_EQ(reqs.size(), 4u);
    EXPECT_EQ(reqs[0].path.wstring(), L"C:\\a\\b");
    EXPECT_EQ(reqs[1].path.wstring(), L"C:\\quoted path");
    EXPECT_EQ(reqs[2].path.wstring(), L"D:\\x");
    EXPECT_EQ(reqs[2].sizeBytes, 5u);
    EXPECT_EQ(skipped, 0u);
}

TEST_F(AiDeleteTests, EvaluateGates) {
    auto ok = Touch(base_ / L"ok.txt", "del-me");
    auto stale = Touch(base_ / L"stale.txt", "changed!");
    auto gone = base_ / L"gone.txt";   // in universe, not on disk

    std::vector<ScanItem> universe{
        UniverseRow(ok),
        UniverseRow(stale),
        UniverseRow(gone),
        [] {   // protected path that exists on disk
            ScanItem it;
            it.path = L"C:\\Windows\\System32\\cmd.exe";
            it.sizeBytes = 300000;
            it.riskLevel = RiskLevel::Cautious;
            it.strategy = CleanStrategy::Quarantine;
            return it;
        }(),
    };
    universe[1].lastWriteFiletime += 100;   // simulate scan-time mismatch

    std::vector<AiDelete::Request> reqs;
    auto add = [&](const fs::path& p) {
        AiDelete::Request r;
        r.path = p;
        reqs.push_back(r);
    };
    add(ok);
    add(stale);
    add(gone);
    add(L"C:\\Windows\\System32\\cmd.exe");
    add(L"C:\\hallucinated\\path");

    auto plan = AiDelete::Evaluate(reqs, universe);
    ASSERT_EQ(plan.decisions.size(), 5u);
    EXPECT_EQ(plan.decisions[0].status, AiDelete::Status::Delete);
    EXPECT_EQ(plan.decisions[1].status, AiDelete::Status::SkippedChanged);
    EXPECT_EQ(plan.decisions[2].status, AiDelete::Status::SkippedMissing);
    EXPECT_EQ(plan.decisions[3].status, AiDelete::Status::SkippedProtected);
    EXPECT_EQ(plan.decisions[4].status, AiDelete::Status::SkippedNotInCache);
    EXPECT_EQ(plan.deleteCount, 1u);
}

// v2.29: the 软件清单 tab's `path` is an install directory. Two of the three
// layers that keep it out of a delete live in this module (the third is the
// GUI's exec path) — both are pinned here.
TEST_F(AiDeleteTests, SoftwareInventoryIsNeverADeleteCandidate) {
    const fs::path dir = Touch(base_ / L"Git" / L"git.exe", "bin").parent_path();

    // 1) A display-only row is refused wherever it came from.
    std::vector<ScanItem> universe{UniverseRow(dir)};
    universe[0].strategy = CleanStrategy::InfoOnly;
    universe[0].riskLevel = RiskLevel::InfoOnly;
    std::vector<AiDelete::Request> reqs;
    AiDelete::Request r;
    r.path = dir;
    reqs.push_back(r);
    auto plan = AiDelete::Evaluate(reqs, universe);
    ASSERT_EQ(plan.decisions.size(), 1u);
    EXPECT_EQ(plan.decisions[0].status, AiDelete::Status::SkippedProtected);
    EXPECT_NE(plan.decisions[0].reason.find(L"只读"), std::wstring::npos);
    EXPECT_EQ(plan.deleteCount, 0u);

    // 2) results-software.jsonl is not part of the universe at all, while the
    //    same path in a deletable tab's file is.
    std::vector<ScanItem> sw{UniverseRow(dir)};
    sw[0].uid = L"git";
    ASSERT_TRUE(AiCache::ExportTab(TabId::Software, sw, 1, false));
    auto loaded = AiDelete::LoadUniverse();
    bool present = false;
    for (const auto& it : loaded) present = present || IEquals(it.path.wstring(), dir.wstring());
    EXPECT_FALSE(present);

    std::vector<ScanItem> search{UniverseRow(dir)};
    ASSERT_TRUE(AiCache::ExportTab(TabId::Search, search, 1, false));
    loaded = AiDelete::LoadUniverse();
    present = false;
    for (const auto& it : loaded) present = present || IEquals(it.path.wstring(), dir.wstring());
    EXPECT_TRUE(present);
    EXPECT_TRUE(fs::exists(dir));
}

TEST_F(AiDeleteTests, DuplicateGroupKeepsNewestWhenFullyRequested) {
    auto old1 = Touch(base_ / L"old1.bin", "dup");
    auto old2 = Touch(base_ / L"old2.bin", "dup");
    auto newest = Touch(base_ / L"newest.bin", "dup");

    std::vector<ScanItem> universe{
        UniverseRow(old1),
        UniverseRow(old2),
        UniverseRow(newest),
    };
    universe[0].groupKey = L"DUP-X";
    universe[1].groupKey = L"DUP-X";
    universe[2].groupKey = L"DUP-X";
    // newest.bin has the largest mtime? Not guaranteed by Touch order —
    // force it deterministically.
    HANDLE h = CreateFileW(LongPath(newest).c_str(), FILE_WRITE_ATTRIBUTES, 0,
                           nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        SYSTEMTIME st{}; GetLocalTime(&st);
        FILETIME ft{}; SystemTimeToFileTime(&st, &ft);
        SetFileTime(h, nullptr, nullptr, &ft);
        CloseHandle(h);
        universe[2].lastWriteFiletime = MtimeOf(newest);
    }

    std::vector<AiDelete::Request> reqs;
    for (auto& p : { old1, old2, newest }) {
        AiDelete::Request r;
        r.path = p;
        reqs.push_back(r);
    }
    auto plan = AiDelete::Evaluate(reqs, universe);
    EXPECT_EQ(plan.decisions[0].status, AiDelete::Status::Delete);
    EXPECT_EQ(plan.decisions[1].status, AiDelete::Status::Delete);
    EXPECT_EQ(plan.decisions[2].status, AiDelete::Status::SkippedDupGroup);
    EXPECT_EQ(plan.deleteCount, 2u);
}

TEST_F(AiDeleteTests, JunctionRefused) {
    auto victim = base_ / L"victim";
    fs::create_directories(victim);
    auto keep = Touch(victim / L"keep.txt", "v");
    auto link = base_ / L"link";
    std::wstring jerr;
    ASSERT_TRUE(CreateDirectoryJunction(link, victim, jerr)) << jerr;

    std::vector<ScanItem> universe{UniverseRow(link)};
    std::vector<AiDelete::Request> reqs;
    AiDelete::Request r;
    r.path = link;
    reqs.push_back(r);
    auto plan = AiDelete::Evaluate(reqs, universe);
    ASSERT_EQ(plan.decisions.size(), 1u);
    EXPECT_EQ(plan.decisions[0].status, AiDelete::Status::SkippedReparse);
    std::error_code ec;
    EXPECT_TRUE(fs::exists(keep, ec));
    std::wstring rerr;
    ASSERT_TRUE(RemoveDirectoryReparsePoint(link, rerr));
}

TEST_F(AiDeleteTests, RunDryRunThenExecute) {
    // Skip when a live GUI instance holds the single-instance mutex.
    HANDLE probe = CreateMutexW(nullptr, TRUE, L"Local\\MiniSys.SingleInstance");
    bool guiRunning = probe && GetLastError() == ERROR_ALREADY_EXISTS;
    if (probe) CloseHandle(probe);
    if (guiRunning) GTEST_SKIP() << "GUI instance running";

    auto del = Touch(base_ / L"cache.bin", "bye");
    auto stay = Touch(base_ / L"stay.bin", "stay");
    ASSERT_TRUE(AiCache::ExportTab(TabId::Junk,
        { UniverseRow(del), UniverseRow(stay) }, 1, false));

    auto req = WriteText(L"req.txt",
        std::string("# dry\n") +
        WideToUtf8(del.wstring()));

    std::wstring summary;
    EXPECT_EQ(AiDelete::Run(req, /*dryRun=*/true, summary), 0);
    std::error_code ec;
    EXPECT_TRUE(fs::exists(del, ec));   // dry run deleted nothing

    EXPECT_EQ(AiDelete::Run(req, /*dryRun=*/false, summary), 0);
    EXPECT_FALSE(fs::exists(del, ec));
    EXPECT_TRUE(fs::exists(stay, ec));

    // Report exists and carries the verdict.
    std::ifstream rf(base_ / L"ai-delete-report.jsonl", std::ios::binary);
    ASSERT_TRUE(rf);
    std::string text((std::istreambuf_iterator<char>(rf)), {});
    EXPECT_NE(text.find("_meta"), std::string::npos);
    EXPECT_NE(text.find("DELETED"), std::string::npos);
}

} // namespace
} // namespace minisys
