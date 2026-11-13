#include <gtest/gtest.h>

#include "core/GuardRails.h"
#include "core/OperationLog.h"
#include "core/PermanentDeleteOp.h"
#include "platform/Junction.h"
#include "util/PathUtils.h"

#include <windows.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace minisys {
namespace {

// Every test redirects OperationLog FIRST (r7-C6 lesson: an Execute without
// redirection writes the user's real history.jsonl).
class PermanentDeleteOpTests : public ::testing::Test {
protected:
    void SetUp() override {
        auto base = fs::temp_directory_path() /
            (L"minisys-pdel-" + std::to_wstring(::GetTickCount()));
        fs::create_directories(base);
        sandbox_ = base;
        OperationLog::SetHistoryPathForTesting(base / L"history.jsonl");
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(sandbox_, ec);
    }
    fs::path sandbox_;

    fs::path Touch(const fs::path& p, const char* content = "x") {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << content;
        return p;
    }
};

TEST_F(PermanentDeleteOpTests, DeletesTreeAndReportsIrreversible) {
    auto root = sandbox_ / L"cache";
    fs::create_directories(root / L"sub");
    Touch(root / L"a.txt", "aaa");
    Touch(root / L"sub" / L"b.txt", "bbb");

    PermanentDeleteOp op(root, 1234);
    std::wstring err;
    ASSERT_TRUE(op.Execute(err)) << err;
    std::error_code ec;
    EXPECT_FALSE(fs::exists(root, ec));
    EXPECT_EQ(op.Record().type, OpType::PermanentDelete);
    EXPECT_FALSE(op.Record().isReversible);
    EXPECT_EQ(op.Record().status, OpStatus::Success);
    EXPECT_EQ(op.Record().sizeBytes, 1234u);
    // Undo is structurally impossible.
    std::wstring undoErr;
    EXPECT_FALSE(op.Undo(undoErr));
}

TEST_F(PermanentDeleteOpTests, DeletesSingleFile) {
    auto f = Touch(sandbox_ / L"one.log", "data");
    PermanentDeleteOp op(f, 4);
    std::wstring err;
    ASSERT_TRUE(op.Execute(err)) << err;
    std::error_code ec;
    EXPECT_FALSE(fs::exists(f, ec));
}

TEST_F(PermanentDeleteOpTests, ClearsReadOnlyAttribute) {
    auto f = Touch(sandbox_ / L"ro.bin", "ro");
    SetFileAttributesW(LongPath(f).c_str(), FILE_ATTRIBUTE_READONLY);
    PermanentDeleteOp op(f, 2);
    std::wstring err;
    ASSERT_TRUE(op.Execute(err)) << err;
    std::error_code ec;
    EXPECT_FALSE(fs::exists(f, ec));
}

TEST_F(PermanentDeleteOpTests, SurvivesPoisonedLeafNames) {
    // r7-B1 shape: a trailing-dot name survives plain remove_all but must
    // die under the \\?\ enumeration delete.
    auto root = sandbox_ / L"poison";
    fs::create_directories(root);
    Touch(root / L"ok.txt");
    std::wstring poison = L"\\\\?\\" + (root / L"tdot.").wstring();
    HANDLE h = CreateFileW(poison.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);

    PermanentDeleteOp op(root, 1);
    std::wstring err;
    ASSERT_TRUE(op.Execute(err)) << err;
    std::error_code ec;
    EXPECT_FALSE(fs::exists(root, ec));
}

TEST_F(PermanentDeleteOpTests, MissingPathFails) {
    PermanentDeleteOp op(sandbox_ / L"nope", 0);
    std::wstring err;
    EXPECT_FALSE(op.Execute(err));
    EXPECT_EQ(op.Record().status, OpStatus::Failed);
}

TEST_F(PermanentDeleteOpTests, JunctionSourceRefusedAndTargetIntact) {
    // r7-B5 shape: the SOURCE swapped to a junction — delete refuses, and
    // the junction target is never touched either way.
    auto victim = sandbox_ / L"victim";
    fs::create_directories(victim);
    auto keep = Touch(victim / L"keep.txt", "important");
    auto link = sandbox_ / L"link";
    std::wstring jerr;
    ASSERT_TRUE(CreateDirectoryJunction(link, victim, jerr)) << jerr;

    PermanentDeleteOp op(link, 10);
    std::wstring err;
    EXPECT_FALSE(op.Execute(err));
    std::error_code ec;
    EXPECT_TRUE(fs::exists(keep, ec));   // target content intact

    std::wstring rerr;
    ASSERT_TRUE(RemoveDirectoryReparsePoint(link, rerr)) << rerr;
}

TEST_F(PermanentDeleteOpTests, ProtectedSystemPathRefused) {
    // C:\Windows exists, is not a reparse point — the protection table is
    // the only thing standing; verify the standalone op honours it.
    if (!GuardRails::IsProtectedPath(L"C:\\Windows")) GTEST_SKIP();
    PermanentDeleteOp op(L"C:\\Windows", 0);
    std::wstring err;
    EXPECT_FALSE(op.Execute(err));
    std::error_code ec;
    EXPECT_TRUE(fs::exists(L"C:\\Windows", ec));
}

} // namespace
} // namespace minisys
