// v2.30: matching the system snapshot onto the inventory (processes, services,
// autostart), the install-day count, and Finalize's tags. Pure: the snapshot
// is made up here, nothing on this machine is read.
#include <gtest/gtest.h>

#include "core/SoftwareSignals.h"
#include "core/SoftwareUninstall.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace minisys {
namespace {

SoftwareEntry EntryAt(const wchar_t* name, const wchar_t* location) {
    SoftwareEntry e;
    e.name = name;
    e.matchKey = name;
    e.category = L"dev";
    e.installLocation = location;
    e.sources = { SoftwareSource::Arp64 };
    e.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    return e;
}

ProcessInfo Proc(DWORD pid, const wchar_t* image, unsigned long long memory) {
    ProcessInfo p;
    p.pid = pid;
    p.image = image;
    p.name = image;
    const wchar_t* slash = wcsrchr(image, L'\\');
    if (slash) p.name = slash + 1;
    p.workingSetBytes = memory;
    return p;
}

ServiceInfo Svc(const wchar_t* name, const wchar_t* binary, bool driver) {
    ServiceInfo s;
    s.name = name;
    s.displayName = name;
    s.binaryPath = binary;
    s.driver = driver;
    s.running = true;
    return s;
}

std::wstring Today() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t buf[16] = {};
    swprintf_s(buf, L"%04u-%02u-%02u", static_cast<unsigned>(now.wYear),
               static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay));
    return buf;
}

TEST(SoftwareSignals, ProcessesServicesAndAutostartLandOnTheOwningEntry) {
    std::vector<SoftwareEntry> e{
        EntryAt(L"a", L"C:\\Program Files\\A\\"),      // a trailing backslash, as the registry stores it
        EntryAt(L"b", L"c:\\program files\\b"),        // another case
        EntryAt(L"c", L""),                            // no location: only its package family can identify it
    };
    e[2].uninstall.packageFamilyName = L"Pkg_ABC";

    SystemSnapshot sys;
    sys.processes = {
        Proc(1, L"C:\\Program Files\\A\\a.exe", 100),
        Proc(2, L"c:\\PROGRAM FILES\\A\\sub\\helper.exe", 50),   // case, subdirectory
        Proc(3, L"C:\\Program Files\\AB\\ab.exe", 999),          // a sibling with a longer name
        Proc(4, L"C:\\Program Files\\B\\b.exe", 10),
        Proc(5, L"C:\\Windows\\notepad.exe", 5),
        Proc(6, L"", 7),
    };
    sys.processes[5].packageFamily = L"pkg_abc";
    sys.processes[5].name = L"notepad.exe";   // the toolhelp snapshot always knows the name
    sys.services = {
        Svc(L"s1", L"C:\\Program Files\\B\\svc.exe", false),
        Svc(L"drv", L"C:\\Program Files\\A\\drv.sys", true),
        Svc(L"other", L"C:\\Windows\\System32\\svchost.exe -k netsvcs", false),
    };
    sys.autostart = {
        { L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"A Updater",
          L"\"C:\\Program Files\\A\\upd.exe\" /min" },
        { L"HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Unrelated", L"notepad.exe" },
        { L"HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", L"A Once", L"rundll32 C:\\Program Files\\A\\x.dll,Foo" },
    };

    SoftwareSignals::Attach(e, sys);
    // A: both processes (a.exe, helper.exe), the driver, both autostart entries.
    ASSERT_EQ(e[0].signals.processes.size(), 2u);
    EXPECT_EQ(e[0].signals.processes[0], L"a.exe");
    EXPECT_EQ(e[0].signals.processes[1], L"helper.exe");
    EXPECT_EQ(e[0].signals.processMemoryBytes, 150u);
    ASSERT_EQ(e[0].signals.services.size(), 1u);
    EXPECT_EQ(e[0].signals.services[0], L"drv");
    EXPECT_TRUE(e[0].signals.hasDriver);
    ASSERT_EQ(e[0].signals.autostart.size(), 2u);
    // B: its process and its service, nothing of A's.
    ASSERT_EQ(e[1].signals.processes.size(), 1u);
    EXPECT_EQ(e[1].signals.processes[0], L"b.exe");
    ASSERT_EQ(e[1].signals.services.size(), 1u);
    EXPECT_FALSE(e[1].signals.hasDriver);
    EXPECT_TRUE(e[1].signals.autostart.empty());
    // C: matched by package family although it has no install location.
    ASSERT_EQ(e[2].signals.processes.size(), 1u);
    EXPECT_EQ(e[2].signals.processes[0], L"notepad.exe") << "the name the toolhelp snapshot gave it";
    EXPECT_TRUE(e[2].signals.services.empty());
}

TEST(SoftwareSignals, NestedInstallLocationsGoToTheLongestMatch) {
    std::vector<SoftwareEntry> e{
        EntryAt(L"microsoft", L"C:\\Program Files\\Microsoft"),
        EntryAt(L"vs code", L"C:\\Program Files\\Microsoft VS Code"),
    };
    SystemSnapshot sys;
    sys.processes = { Proc(1, L"C:\\Program Files\\Microsoft VS Code\\Code.exe", 1),
                      Proc(2, L"C:\\Program Files\\Microsoft\\Edge\\msedge.exe", 1) };
    SoftwareSignals::Attach(e, sys);
    EXPECT_EQ(e[1].signals.processes, std::vector<std::wstring>{ L"Code.exe" });
    EXPECT_EQ(e[0].signals.processes, std::vector<std::wstring>{ L"msedge.exe" });
}

// A drive root as the install location would make every process on that disk
// "belong" to the entry.
TEST(SoftwareSignals, ADriveRootLocationMatchesNothing) {
    std::vector<SoftwareEntry> e{ EntryAt(L"root", L"D:\\"), EntryAt(L"quoted", L"\"C:\\X\"") };
    SystemSnapshot sys;
    sys.processes = { Proc(1, L"D:\\Games\\g\\g.exe", 1), Proc(2, L"C:\\X\\x.exe", 1) };
    sys.autostart = { { L"k", L"Game", L"D:\\Games\\g\\g.exe" } };
    SoftwareSignals::Attach(e, sys);
    EXPECT_TRUE(e[0].signals.processes.empty());
    EXPECT_TRUE(e[0].signals.autostart.empty());
    // Quotes around the location are tolerated.
    ASSERT_EQ(e[1].signals.processes.size(), 1u);
}

TEST(SoftwareSignals, InstallDaysCountWholeDays) {
    EXPECT_EQ(SoftwareSignals::DaysSince(Today()), 0);
    EXPECT_EQ(SoftwareSignals::DaysSince(L""), -1);
    EXPECT_EQ(SoftwareSignals::DaysSince(L"2026-13-40"), -1) << "month 54 and friends are not dates";
    EXPECT_EQ(SoftwareSignals::DaysSince(L"20260101"), -1);
    const int d = SoftwareSignals::DaysSince(L"2020-01-01");
    EXPECT_GT(d, 2000);
}

TEST(SoftwareSignals, FinalizeStoresTheMethodAndTheTags) {
    std::vector<SoftwareEntry> e(2);
    e[0].name = L"Runtime Thing";
    e[0].matchKey = L"runtime thing";
    e[0].category = L"runtime";
    e[0].installDate = Today();
    e[0].uninstall.keyPath =
        L"HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{00000000-0000-0000-0000-000000000002}";
    e[0].uninstall.windowsInstaller = true;
    e[0].uninstall.productCode = L"{00000000-0000-0000-0000-000000000002}";
    e[1] = EntryAt(L"gone", L"");
    e[1].uninstall.uninstallString = L"C:\\No\\Such\\uninstall.exe";

    SoftwareSignals::Finalize(e);
    EXPECT_EQ(e[0].installedDays, 0);
    EXPECT_EQ(e[0].uninstallMethod, SoftwareUninstall::Method::Msi);
    EXPECT_FALSE(e[0].hints.empty());
    EXPECT_EQ(e[0].hints[0], L"建议保留（运行库）");
    EXPECT_EQ(e[1].uninstallMethod, SoftwareUninstall::Method::Vendor);
    EXPECT_EQ(e[1].hints[0], L"不可卸载");
    EXPECT_EQ(e[1].installedDays, -1);
}

// A directory tree size with a time limit: the scan must not wait for a
// package that holds tens of thousands of small files.
TEST(SoftwareSignals, AppDataSizeStopsAtTheDeadline) {
    const fs::path root = fs::temp_directory_path() /
        (L"minisys-sigsize-" + std::to_wstring(::GetTickCount()));
    fs::create_directories(root / L"sub");
    for (int i = 0; i < 150; ++i) {
        std::ofstream(root / (L"f" + std::to_wstring(i))) << "12345";   // 5 bytes each
    }
    std::ofstream(root / L"sub" / L"g") << "1234567";                     // 7 bytes
    bool complete = false;
    const unsigned long long size =
        SoftwareSignals::SizeWithDeadline(root, GetTickCount64() + 5000, complete);
    EXPECT_TRUE(complete);
    EXPECT_EQ(size, 150u * 5 + 7);
    // A deadline that has already passed: the walk stops at its first check.
    EXPECT_FALSE(SoftwareSignals::SizeWithDeadline(root, 0, complete));
    EXPECT_FALSE(complete);
    // Nothing to walk is not a timeout.
    EXPECT_EQ(SoftwareSignals::SizeWithDeadline(root / L"missing", 0, complete), 0u);
    EXPECT_TRUE(complete);
    std::error_code ec;
    fs::remove_all(root, ec);
}

// The real collectors: read-only, best effort, must not throw.
TEST(SoftwareSignals, TheSystemSnapshotCollectsWithoutErrors) {
    const SystemSnapshot sys = CollectSystemSnapshot();
    EXPECT_GT(sys.processes.size(), 5u);
    EXPECT_GT(sys.services.size(), 5u);
    for (const auto& p : sys.processes) EXPECT_FALSE(p.name.empty()) << p.pid;
    EXPECT_NO_FATAL_FAILURE(IsProcessElevated());
    EXPECT_FALSE(LocalAppDataPath().empty());
}

} // namespace
} // namespace minisys
