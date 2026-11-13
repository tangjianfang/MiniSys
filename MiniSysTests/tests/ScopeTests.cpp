#include <gtest/gtest.h>

#include "core/Scope.h"
#include "util/PathUtils.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace minisys {
namespace {

class ScopeTests : public ::testing::Test {
protected:
    void TearDown() override {
        // Restore the default (read real settings.json).
        Scope::SetForTesting(L"", {});
    }
};

TEST_F(ScopeTests, EmptySelectionMeansAllFixedDrives) {
    Scope::SetForTesting(L"", {});
    auto drives = Scope::Drives();
    ASSERT_FALSE(drives.empty());
    EXPECT_EQ(drives.size(), EnumerateDrives().size());
    EXPECT_EQ(Scope::Describe(), L"全部固定磁盘");
}

TEST_F(ScopeTests, SelectionNarrowsDrives) {
    // Only assert when the machine actually has a C: fixed drive (the
    // dev/test machines do; a CI without it would be meaningless here).
    bool hasC = false;
    for (const auto& d : EnumerateDrives()) {
        if (d.size() >= 2 && (d[0] == L'C' || d[0] == L'c')) hasC = true;
    }
    if (!hasC) GTEST_SKIP();

    Scope::SetForTesting(L"c;Z", {});   // lowercase + nonexistent letter
    auto drives = Scope::Drives();
    ASSERT_EQ(drives.size(), 1u);
    EXPECT_EQ(drives[0], L"C:\\");
    EXPECT_TRUE(Scope::DriveSelected(L'c'));
    EXPECT_TRUE(Scope::DriveSelected(L'C'));
    // A letter NOT in the selection is out of scope — regardless of whether
    // the machine has such a drive (Z in the selection is inert; there is
    // no Z drive).
    EXPECT_FALSE(Scope::DriveSelected(L'E'));
    // On a single-fixed-drive machine narrowing to C: IS the full set.
    if (EnumerateDrives().size() > 1) {
        EXPECT_NE(Scope::Describe(), L"全部固定磁盘");
    } else {
        EXPECT_EQ(Scope::Describe(), L"全部固定磁盘");
    }
}

TEST_F(ScopeTests, DegenerateSelectionFallsBackToAll) {
    Scope::SetForTesting(L"Z", {});   // no such fixed drive
    EXPECT_EQ(Scope::Drives().size(), EnumerateDrives().size());
}

TEST_F(ScopeTests, ExtraPathsFilteredToExisting) {
    auto base = fs::temp_directory_path() /
        (L"minisys-scope-" + std::to_wstring(::GetTickCount64()));
    fs::create_directories(base / L"dir");
    { std::ofstream(base / L"file.txt"); }

    Scope::SetForTesting(L"", { (base / L"dir").wstring(),
                                (base / L"file.txt").wstring(),
                                (base / L"missing").wstring(),
                                L"relative\\path" });
    auto extras = Scope::ExtraPaths();
    ASSERT_EQ(extras.size(), 2u);   // existing dir + file only
    fs::remove_all(base);
}

} // namespace
} // namespace minisys
