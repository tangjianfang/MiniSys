// v2.30: the uninstall core. Plans, commands, exit-code verdicts and the run
// loop are exercised through an injected Platform — nothing here launches a
// real uninstaller. The ONE test that starts a process uses a throw-away key
// under HKCU\Software\MiniSysTests and `reg.exe delete` as its "uninstaller":
// no installed program is touched.
#include <gtest/gtest.h>

#include "core/SoftwareInventory.h"
#include "core/SoftwareScanner.h"
#include "core/SoftwareSignals.h"
#include "core/SoftwareUninstall.h"
#include "platform/AppxPackages.h"
#include "util/Json.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <functional>
#include <map>
#include <vector>

namespace minisys {
namespace {

using SoftwareUninstall::LaunchResult;
using SoftwareUninstall::LaunchSpec;
using SoftwareUninstall::Method;
using SoftwareUninstall::Options;
using SoftwareUninstall::Outcome;
using SoftwareUninstall::Plan;
using SoftwareUninstall::RunState;
using SoftwareUninstall::Target;

const wchar_t* const kGuid = L"{00000000-0000-0000-0000-000000000001}";
const wchar_t* const kKey =
    L"HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{00000000-0000-0000-0000-000000000001}";

SoftwareEntry Make(const wchar_t* name) {
    SoftwareEntry e;
    e.name = name;
    e.matchKey = SoftwareInventory::NormalizeMatchKey(name);
    e.category = L"dev";
    e.sources = { SoftwareSource::Arp64 };
    e.uninstall.keyPath = kKey;
    return e;
}

// A disk that only knows what the test put on it.
struct FakeDisk {
    std::map<std::wstring, std::wstring> files;   // lowercased candidate → full path ("" = itself)
    bool elevated = false;

    void add(const wchar_t* path, const wchar_t* full = L"") { files[ToLower(path)] = full; }
    SoftwareUninstall::Env env() const {
        SoftwareUninstall::Env e;
        e.resolve = [this](const std::wstring& candidate, std::wstring& full) {
            const auto it = files.find(ToLower(candidate));
            if (it == files.end()) return false;
            full = it->second.empty() ? candidate : it->second;
            return true;
        };
        e.elevated = [this] { return elevated; };
        return e;
    }
};

// Records what the runner asked for and answers from its switches.
struct FakePlatform {
    int launches = 0, removals = 0;
    bool startOk = true, declined = false, removeOk = true;
    DWORD exit = 0;
    std::wstring storeError = L"Windows 报告卸载失败：找不到程序包 (0x80073CF1)";
    std::map<std::wstring, bool> registeredAfter;   // match key → still registered
    std::vector<std::wstring> launched;
    std::function<void()> onLaunch;

    SoftwareUninstall::Platform get() {
        SoftwareUninstall::Platform pf;
        pf.launch = [this](const LaunchSpec& spec, LaunchResult& out) {
            ++launches;
            launched.push_back(spec.file + spec.args);
            if (onLaunch) onLaunch();
            out.started = startOk;
            out.declined = declined;
            out.exitCode = exit;
            if (!startOk) out.error = L"无法启动卸载程序：系统找不到指定的文件 (2)";
            return startOk;
        };
        pf.registered = [this](const Target& t) {
            const auto it = registeredAfter.find(t.entry.matchKey);
            return it != registeredAfter.end() ? it->second : false;
        };
        pf.removeStore = [this](const std::wstring&, std::wstring& error) {
            ++removals;
            if (!removeOk) error = storeError;
            return removeOk;
        };
        return pf;
    }
};

Target Planned(SoftwareEntry e, const FakeDisk& disk, const Options& opt = Options{}) {
    return Target{ e, SoftwareUninstall::BuildPlan(e, opt, disk.env()) };
}

// ---- resolving the registered command -----------------------------------------------

TEST(SoftwareUninstall, ResolvesAQuotedCommand) {
    FakeDisk d;
    d.add(L"C:\\Program Files\\X\\unins000.exe");
    std::wstring exe, args;
    EXPECT_TRUE(SoftwareUninstall::ResolveExecutable(
        L"  \"C:\\Program Files\\X\\unins000.exe\" /SILENT  ", d.env().resolve, exe, args));
    EXPECT_EQ(exe, L"C:\\Program Files\\X\\unins000.exe");
    EXPECT_EQ(args, L"/SILENT");
}

// 52 of this machine's 130 visible entries are written without quotes. The
// program is the longest prefix that is a file — never "C:\Program.exe",
// which is what CreateProcessW's shortest-first parsing would run.
TEST(SoftwareUninstall, UnquotedSpacesTakeTheLongestProgramNotTheHijack) {
    FakeDisk d;
    d.add(L"C:\\Program.exe");
    d.add(L"C:\\Program Files\\X\\Uninstall X.exe");
    std::wstring exe, args;
    ASSERT_TRUE(SoftwareUninstall::ResolveExecutable(
        L"C:\\Program Files\\X\\Uninstall X.exe /allusers", d.env().resolve, exe, args));
    EXPECT_EQ(exe, L"C:\\Program Files\\X\\Uninstall X.exe");
    EXPECT_EQ(args, L"/allusers");
    // A quote left on the far end ("…X.exe" /allusers) does not hide the file.
    ASSERT_TRUE(SoftwareUninstall::ResolveExecutable(
        L"C:\\Program Files\\X\\Uninstall X.exe\" /allusers", d.env().resolve, exe, args));
    EXPECT_EQ(exe, L"C:\\Program Files\\X\\Uninstall X.exe");
    // Without the real file the hijack is NOT taken either: a path candidate
    // never gains an implicit ".exe", so the entry is reported missing.
    d.files.erase(ToLower(std::wstring(L"C:\\Program Files\\X\\Uninstall X.exe")));
    EXPECT_FALSE(SoftwareUninstall::ResolveExecutable(
        L"C:\\Program Files\\X\\Uninstall X.exe /allusers", d.env().resolve, exe, args));
    EXPECT_EQ(exe, L"C:\\Program");
}

TEST(SoftwareUninstall, AnArgumentThatIsAFileIsNotMistakenForTheProgram) {
    FakeDisk d;
    d.add(L"C:\\X\\un.exe");
    d.add(L"C:\\data\\a.txt");
    std::wstring exe, args;
    ASSERT_TRUE(SoftwareUninstall::ResolveExecutable(
        L"C:\\X\\un.exe C:\\data\\a.txt -q", d.env().resolve, exe, args));
    EXPECT_EQ(exe, L"C:\\X\\un.exe");
    EXPECT_EQ(args, L"C:\\data\\a.txt -q");
}

TEST(SoftwareUninstall, ABareNameIsLookedUpOnThePath) {
    FakeDisk d;
    d.add(L"winget.exe", L"C:\\Users\\u\\AppData\\Local\\Microsoft\\WindowsApps\\winget.exe");
    std::wstring exe, args;
    ASSERT_TRUE(SoftwareUninstall::ResolveExecutable(L"winget uninstall --id X", d.env().resolve, exe, args));
    EXPECT_EQ(exe, L"C:\\Users\\u\\AppData\\Local\\Microsoft\\WindowsApps\\winget.exe");
    EXPECT_EQ(args, L"uninstall --id X");
}

TEST(SoftwareUninstall, AMissingProgramIsReportedNotFound) {
    FakeDisk d;
    std::wstring exe, args;
    EXPECT_FALSE(SoftwareUninstall::ResolveExecutable(L"C:\\Gone\\un.exe -x", d.env().resolve, exe, args));
    EXPECT_EQ(exe, L"C:\\Gone\\un.exe");
    EXPECT_EQ(args, L"-x");
    EXPECT_FALSE(SoftwareUninstall::ResolveExecutable(L"   ", d.env().resolve, exe, args));
    EXPECT_TRUE(exe.empty());
}

// ---- plans --------------------------------------------------------------------------

TEST(SoftwareUninstall, MsiAlwaysForbidsRestartAndElevatesOnlyMachineWide) {
    FakeDisk d;
    SoftwareEntry e = Make(L"Example App");
    e.uninstall.windowsInstaller = true;
    e.uninstall.productCode = kGuid;
    const Plan p = SoftwareUninstall::BuildPlan(e, Options{}, d.env());
    EXPECT_EQ(p.method, Method::Msi);
    EXPECT_TRUE(p.canSilent);
    EXPECT_FALSE(p.silent);
    EXPECT_TRUE(p.needsElevation);
    EXPECT_TRUE(p.exitCodesKnown);
    EXPECT_NE(p.command.find(L"/x " + std::wstring(kGuid) + L" /norestart"), std::wstring::npos);
    EXPECT_EQ(p.command.find(L"/quiet"), std::wstring::npos) << "quiet only on request";
    EXPECT_NE(p.command.find(L"/L*v \""), std::wstring::npos) << "always a log";
    EXPECT_EQ(p.registryKey, kKey);
    EXPECT_TRUE(p.recommended);

    const Plan q = SoftwareUninstall::BuildPlan(e, Options{ true }, d.env());
    EXPECT_TRUE(q.silent);
    EXPECT_NE(q.command.find(L"/quiet /norestart"), std::wstring::npos);

    e.uninstall.userScope = true;
    EXPECT_FALSE(SoftwareUninstall::BuildPlan(e, Options{}, d.env()).needsElevation);
    e.uninstall.userScope = false;
    d.elevated = true;
    EXPECT_FALSE(SoftwareUninstall::BuildPlan(e, Options{}, d.env()).needsElevation);
}

TEST(SoftwareUninstall, InnoSetupWithoutAVendorCommandUsesTheDocumentedSwitches) {
    FakeDisk d;
    d.add(L"C:\\Program Files\\X\\unins000.exe");
    SoftwareEntry e = Make(L"Inno App");
    e.uninstall.innoSetup = true;
    e.uninstall.uninstallString = L"\"C:\\Program Files\\X\\unins000.exe\"";
    const Plan loud = SoftwareUninstall::BuildPlan(e, Options{}, d.env());
    EXPECT_EQ(loud.method, Method::InnoSetup);
    EXPECT_EQ(loud.command, e.uninstall.uninstallString) << "interactive: the vendor's string verbatim";
    const Plan quiet = SoftwareUninstall::BuildPlan(e, Options{ true }, d.env());
    EXPECT_TRUE(quiet.silent);
    EXPECT_TRUE(quiet.exitCodesKnown);
    EXPECT_EQ(quiet.file, L"C:\\Program Files\\X\\unins000.exe");
    EXPECT_EQ(quiet.args, L" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART");
    EXPECT_EQ(quiet.command, L"\"C:\\Program Files\\X\\unins000.exe\" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART");
}

// /VERYSILENT without /NORESTART reboots without asking (Inno Setup help).
TEST(SoftwareUninstall, AVendorQuietCommandIsCompletedWithNoRestart) {
    FakeDisk d;
    d.add(L"C:\\Program Files\\X\\unins000.exe");
    SoftwareEntry e = Make(L"Inno App");
    e.uninstall.innoSetup = true;
    e.uninstall.uninstallString = L"\"C:\\Program Files\\X\\unins000.exe\"";
    e.uninstall.quietString = L"\"C:\\Program Files\\X\\unins000.exe\" /SILENT";
    const Plan p = SoftwareUninstall::BuildPlan(e, Options{ true }, d.env());
    EXPECT_EQ(p.command, L"\"C:\\Program Files\\X\\unins000.exe\" /SILENT /NORESTART");
    e.uninstall.quietString = L"\"C:\\Program Files\\X\\unins000.exe\" /SILENT /norestart";
    EXPECT_EQ(SoftwareUninstall::BuildPlan(e, Options{ true }, d.env()).command, e.uninstall.quietString);
    // Interactive runs never touch the vendor's strings.
    EXPECT_EQ(SoftwareUninstall::BuildPlan(e, Options{}, d.env()).command, e.uninstall.uninstallString);
}

// A registered QuietUninstallString of some other installer is used as is.
TEST(SoftwareUninstall, AVendorQuietCommandMakesAnyUninstallerQuietCapable) {
    FakeDisk d;
    d.add(L"C:\\Program Files\\Y\\Uninstall.exe");
    SoftwareEntry e = Make(L"Nsis App");
    e.uninstall.uninstallString = L"\"C:\\Program Files\\Y\\Uninstall.exe\"";
    e.uninstall.quietString = L"\"C:\\Program Files\\Y\\Uninstall.exe\" /S";
    const Plan p = SoftwareUninstall::BuildPlan(e, Options{}, d.env());
    EXPECT_EQ(p.method, Method::Quiet);
    EXPECT_TRUE(p.canSilent);
    EXPECT_EQ(p.command, e.uninstall.uninstallString);
    const Plan q = SoftwareUninstall::BuildPlan(e, Options{ true }, d.env());
    EXPECT_EQ(q.command, e.uninstall.quietString);
}

TEST(SoftwareUninstall, AVendorUninstallerIsInteractiveOnly) {
    FakeDisk d;
    d.add(L"C:\\Program Files\\Y\\Uninstall.exe");
    SoftwareEntry e = Make(L"Plain App");
    e.uninstall.uninstallString = L"\"C:\\Program Files\\Y\\Uninstall.exe\"";
    const Plan p = SoftwareUninstall::BuildPlan(e, Options{ true }, d.env());
    EXPECT_EQ(p.method, Method::Vendor);
    EXPECT_FALSE(p.canSilent);
    EXPECT_FALSE(p.silent) << "the option does not apply here";
    EXPECT_EQ(p.args, L"");
    bool noted = false;
    for (const auto& w : p.warnings) noted = noted || w.find(L"没有静默卸载方式") != std::wstring::npos;
    EXPECT_TRUE(noted);
    EXPECT_EQ(SoftwareUninstall::BuildPlan(e, Options{}, d.env()).warnings.size(), 0u);
}

TEST(SoftwareUninstall, APackageIsTheAuthorityOverItsRegistryMirror) {
    FakeDisk d;
    d.add(L"C:\\Program Files\\Y\\Uninstall.exe");
    SoftwareEntry e = Make(L"Store App");
    e.sources = { SoftwareSource::Arp64, SoftwareSource::Appx };
    e.uninstall.uninstallString = L"\"C:\\Program Files\\Y\\Uninstall.exe\"";
    e.uninstall.packageFullName = L"StoreApp_1.2.3.0_x64__8wekyb3d8bbwe";
    e.signals.appDataKnown = true;
    e.signals.appDataBytes = 10 * 1024 * 1024;
    const Plan p = SoftwareUninstall::BuildPlan(e, Options{}, d.env());
    EXPECT_EQ(p.method, Method::Store);
    EXPECT_EQ(p.packageFullName, L"StoreApp_1.2.3.0_x64__8wekyb3d8bbwe");
    EXPECT_TRUE(p.command.empty()) << "no process: PackageManager removes it";
    EXPECT_TRUE(p.canSilent);
    bool data = false;
    for (const auto& w : p.warnings) data = data || w.find(L"应用数据 10.00 MB") != std::wstring::npos;
    EXPECT_TRUE(data) << "the app data goes with the package — say so";
}

// ---- what is never offered -----------------------------------------------------------

TEST(SoftwareUninstall, SomeEntriesAreBlockedWithAReason) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");

    SoftwareEntry self = Make(L"MiniSys");
    self.matchKey = L"minisys";
    self.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    Plan p = SoftwareUninstall::BuildPlan(self, Options{}, d.env());
    EXPECT_EQ(p.method, Method::None);
    EXPECT_EQ(p.blockReason, L"MiniSys 不能卸载自己");
    // A product name the normalizer keeps after "MiniSys" (no installer does
    // this today; one that does must not open the way to uninstall MiniSys).
    self.matchKey = L"minisys 磁盘瘦身助手";
    p = SoftwareUninstall::BuildPlan(self, Options{}, d.env());
    EXPECT_EQ(p.blockReason, L"MiniSys 不能卸载自己");
    // ...but a product that merely contains the word is not MiniSys.
    self.matchKey = L"minisysplorer";
    p = SoftwareUninstall::BuildPlan(self, Options{}, d.env());
    EXPECT_TRUE(p.blockReason.empty());

    SoftwareEntry locked = Make(L"Locked App");
    locked.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    locked.uninstall.noRemove = true;
    p = SoftwareUninstall::BuildPlan(locked, Options{}, d.env());
    EXPECT_NE(p.blockReason.find(L"NoRemove=1"), std::wstring::npos);
    EXPECT_FALSE(p.recommended);

    SoftwareEntry bare = Make(L"Bare App");
    p = SoftwareUninstall::BuildPlan(bare, Options{}, d.env());
    EXPECT_EQ(p.method, Method::None);
    EXPECT_NE(p.blockReason.find(L"没有登记卸载命令"), std::wstring::npos);

    // Two WeGame titles on this machine: the registration stayed, the
    // uninstaller under the (deleted) game folder is gone.
    SoftwareEntry leftover = Make(L"Leftover Game");
    leftover.uninstall.uninstallString = L"C:\\WeGameApps\\rail_apps\\X\\卸载.exe";
    p = SoftwareUninstall::BuildPlan(leftover, Options{}, d.env());
    EXPECT_TRUE(p.exeMissing);
    EXPECT_EQ(p.file, L"C:\\WeGameApps\\rail_apps\\X\\卸载.exe");
    EXPECT_NE(p.blockReason.find(L"卸载程序文件不存在"), std::wstring::npos);
    EXPECT_FALSE(p.recommended);
}

// The dialog ticks `plan.recommended` and drops the checkbox on
// `plan.blockReason`. A target made any other way carries an empty plan, which
// reads "recommended" for every entry (seen on a real machine: 164 of 164
// ticked, the runtimes and a NoRemove entry included).
TEST(SoftwareUninstall, MakeTargetCarriesThePlanTheDialogReads) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    SoftwareEntry runtime = Make(L"Visual C++ Redistributable");
    runtime.category = L"runtime";
    runtime.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    const Target t = MakeTarget(runtime, d.env());
    EXPECT_EQ(t.entry.name, runtime.name);
    EXPECT_FALSE(t.plan.recommended);
    ASSERT_EQ(t.plan.warnings.size(), 1u);
    EXPECT_NE(t.plan.warnings[0].find(L"运行库"), std::wstring::npos);

    SoftwareEntry locked = Make(L"Locked App");
    locked.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    locked.uninstall.noRemove = true;
    EXPECT_FALSE(MakeTarget(locked, d.env()).plan.blockReason.empty());

    SoftwareEntry app = Make(L"Plain App");
    app.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    const Plan plain = MakeTarget(app, d.env()).plan;
    EXPECT_TRUE(plain.recommended);
    EXPECT_TRUE(plain.blockReason.empty());
    EXPECT_EQ(plain.method, Method::Vendor);
}

TEST(SoftwareUninstall, RuntimesDriversSecurityAndUpdatesAreBetterKept) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    auto check = [&](const wchar_t* category, bool update, bool inbox, bool keep) {
        SoftwareEntry e = Make(L"Some App");
        e.category = category;
        e.isUpdate = update;
        e.isInbox = inbox;
        e.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
        const Plan p = SoftwareUninstall::BuildPlan(e, Options{}, d.env());
        EXPECT_EQ(p.recommended, !keep) << category;
        EXPECT_EQ(p.warnings.size(), keep ? 1u : 0u) << category;
    };
    check(L"runtime", false, false, true);
    check(L"driver", false, false, true);
    check(L"security", false, false, true);
    check(L"other", true, false, true);     // an update outside the rules
    check(L"inbox", false, true, true);
    check(L"dev", false, false, false);
    check(L"game", false, false, false);
}

TEST(SoftwareUninstall, ThePlanWarnsAboutWhatIsRunningAndRegistered) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    SoftwareEntry e = Make(L"Busy App");
    e.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    e.signals.processes = { L"a.exe", L"a.exe", L"helper.exe" };
    e.signals.services = { L"Busy Service" };
    e.signals.autostart = { L"Busy Updater" };
    const Plan p = SoftwareUninstall::BuildPlan(e, Options{}, d.env());
    bool running = false, service = false, autostart = false;
    for (const auto& w : p.warnings) {
        running = running || w.find(L"3 个进程") != std::wstring::npos;
        service = service || w.find(L"1 个服务") != std::wstring::npos;
        autostart = autostart || w.find(L"Busy Updater") != std::wstring::npos;
    }
    EXPECT_TRUE(running);
    EXPECT_TRUE(service);
    EXPECT_TRUE(autostart);
    EXPECT_TRUE(p.recommended) << "running is a warning, not a veto";
}

// ---- the 参考 column ------------------------------------------------------------------

TEST(SoftwareUninstall, HintTagsLeadWithWhatMatters) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    SoftwareEntry e = Make(L"Busy App");
    e.category = L"driver";
    e.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    e.signals.processes = { L"a.exe" };
    e.signals.services = { L"Driver A", L"Svc B" };
    e.signals.hasDriver = true;
    e.signals.autostart = { L"Upd" };
    e.installedDays = 412;
    const std::vector<std::wstring> h =
        SoftwareUninstall::HintTags(e, SoftwareUninstall::BuildPlan(e, Options{}, d.env()));
    const std::vector<std::wstring> want = {
        L"建议保留（驱动）", L"运行中 1", L"服务/驱动 2", L"开机自启", L"仅交互",
        L"厂商卸载程序", L"已装 412 天",
    };
    EXPECT_EQ(h, want);

    e.category = L"dev";
    e.signals = RuntimeSignals{};
    e.installedDays = -1;
    e.uninstall.windowsInstaller = true;
    e.uninstall.productCode = kGuid;
    const std::vector<std::wstring> m =
        SoftwareUninstall::HintTags(e, SoftwareUninstall::BuildPlan(e, Options{}, d.env()));
    ASSERT_EQ(m.size(), 3u);
    EXPECT_EQ(m[0], L"需管理员");
    EXPECT_EQ(m[2], L"Windows Installer");

    e.uninstall.noRemove = true;
    const std::vector<std::wstring> b =
        SoftwareUninstall::HintTags(e, SoftwareUninstall::BuildPlan(e, Options{}, d.env()));
    ASSERT_FALSE(b.empty());
    EXPECT_EQ(b[0], L"不可卸载");
}

TEST(SoftwareUninstall, DetailTextNamesTheCommandAndTheKey) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    SoftwareEntry e = Make(L"Plain App");
    e.version = L"1.2";
    e.installLocation = L"C:\\A";
    e.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    const std::wstring t = SoftwareUninstall::DetailText(e, d.env());
    EXPECT_NE(t.find(L"卸载命令: \"C:\\A\\un.exe\""), std::wstring::npos) << t;
    EXPECT_NE(t.find(kKey), std::wstring::npos) << t;
    EXPECT_NE(t.find(L"本机全部用户"), std::wstring::npos) << t;   // registered under HKLM
    EXPECT_NE(t.find(L"未在运行"), std::wstring::npos) << t;
    SoftwareEntry gone = Make(L"Leftover Game");
    gone.uninstall.uninstallString = L"C:\\Gone\\un.exe";
    EXPECT_NE(SoftwareUninstall::DetailText(gone, d.env()).find(L"卸载程序文件不存在"), std::wstring::npos);
}

// ---- verdicts ------------------------------------------------------------------------

TEST(SoftwareUninstall, TheRegistrationIsTheFactAndTheExitCodeExplains) {
    Plan msi;
    msi.method = Method::Msi;
    msi.exitCodesKnown = true;
    msi.logPath = L"C:\\Logs\\uninstall.log";
    LaunchResult lr;
    lr.started = true;
    lr.exitCode = 0;
    EXPECT_EQ(SoftwareUninstall::Judge(msi, lr, false).outcome, Outcome::Success);
    EXPECT_EQ(SoftwareUninstall::Judge(msi, lr, true).outcome, Outcome::NotCompleted);
    lr.exitCode = 3010;
    EXPECT_EQ(SoftwareUninstall::Judge(msi, lr, false).outcome, Outcome::RebootRequired);
    EXPECT_NE(SoftwareUninstall::Judge(msi, lr, false).text.find(L"3010"), std::wstring::npos);
    lr.exitCode = 1641;
    EXPECT_EQ(SoftwareUninstall::Judge(msi, lr, false).outcome, Outcome::RebootRequired);
    lr.exitCode = 1602;
    EXPECT_EQ(SoftwareUninstall::Judge(msi, lr, true).outcome, Outcome::Cancelled);
    lr.exitCode = 1618;
    EXPECT_EQ(SoftwareUninstall::Judge(msi, lr, true).outcome, Outcome::Failed);
    lr.exitCode = 1603;
    EXPECT_NE(SoftwareUninstall::Judge(msi, lr, true).text.find(msi.logPath), std::wstring::npos);
    lr.exitCode = 1625;
    EXPECT_EQ(SoftwareUninstall::Judge(msi, lr, true).outcome, Outcome::Failed);

    Plan inno;
    inno.method = Method::InnoSetup;
    inno.exitCodesKnown = true;
    lr.exitCode = 2;
    EXPECT_EQ(SoftwareUninstall::Judge(inno, lr, true).outcome, Outcome::NotCompleted)
        << "Inno's uninstaller codes are not itemised: non-zero only says \"not run to completion\"";
    lr.exitCode = 0;
    EXPECT_EQ(SoftwareUninstall::Judge(inno, lr, true).outcome, Outcome::NotCompleted);

    Plan vendor;
    vendor.method = Method::Vendor;
    lr.exitCode = 5;
    EXPECT_EQ(SoftwareUninstall::Judge(vendor, lr, true).outcome, Outcome::NotCompleted)
        << "a vendor's exit codes are not documented: say so, do not guess";

    LaunchResult no;
    no.declined = true;
    no.error = L"已取消管理员确认";
    EXPECT_EQ(SoftwareUninstall::Judge(vendor, no, true).outcome, Outcome::Cancelled);
    no.declined = false;
    EXPECT_EQ(SoftwareUninstall::Judge(vendor, no, true).outcome, Outcome::Failed);
}

// ---- the run loop --------------------------------------------------------------------

TEST(SoftwareUninstall, RunReportsEveryTargetAndSumsUp) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    d.add(L"C:\\B\\un.exe");
    SoftwareEntry gone = Make(L"Gone App");
    gone.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    gone.sizeBytes = 100;
    SoftwareEntry stuck = Make(L"Stuck App");
    stuck.uninstall.uninstallString = L"\"C:\\B\\un.exe\"";
    FakePlatform fp;
    fp.registeredAfter[L"gone app"] = false;
    fp.registeredAfter[L"stuck app"] = true;
    RunState run;
    std::vector<Target> targets;
    targets.push_back(Planned(gone, d));
    targets.push_back(Planned(stuck, d));
    const SoftwareUninstall::Summary s = SoftwareUninstall::Run(std::move(targets), run, fp.get(), 0);
    EXPECT_EQ(s.total, 2u);
    EXPECT_EQ(s.success, 1u);
    EXPECT_EQ(s.notCompleted, 1u);
    EXPECT_EQ(s.freedBytes, 100u) << "only what is really gone counts";
    EXPECT_EQ(fp.launches, 2);

    std::vector<RunState::Item> items;
    std::vector<std::wstring> notes;
    bool completed = false;
    SoftwareUninstall::Summary taken;
    EXPECT_TRUE(run.Take(items, notes, completed, &taken));
    ASSERT_EQ(items.size(), 4u) << "begin + finish for each target";
    EXPECT_FALSE(items[0].finished);
    EXPECT_TRUE(items[1].finished);
    EXPECT_EQ(items[1].outcome, Outcome::Success);
    EXPECT_EQ(items[3].outcome, Outcome::NotCompleted);
    EXPECT_TRUE(completed);
    EXPECT_EQ(taken.success, 1u);
    EXPECT_EQ(taken.freedBytes, 100u);
    EXPECT_TRUE(run.Take(items, notes, completed, &taken));
    EXPECT_TRUE(items.empty());
    EXPECT_TRUE(notes.empty());
}

TEST(SoftwareUninstall, StopTakesEffectBetweenItemsAndNeverKillsARunner) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    FakePlatform fp;
    RunState run;
    fp.onLaunch = [&run] { run.RequestCancel(); };
    std::vector<Target> targets;
    for (int i = 0; i < 3; ++i) {
        SoftwareEntry e = Make(L"App");
        e.matchKey = L"app " + std::to_wstring(i);
        e.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
        targets.push_back(Planned(e, d));
    }
    const SoftwareUninstall::Summary s = SoftwareUninstall::Run(std::move(targets), run, fp.get(), 0);
    EXPECT_EQ(fp.launches, 1) << "the first ran to the end; the rest were never started";
    EXPECT_EQ(s.success, 1u);
    EXPECT_EQ(s.cancelled, 2u);
    EXPECT_TRUE(run.CancelRequested());
}

TEST(SoftwareUninstall, StoreEntriesUseThePackageManagerNotAProcess) {
    SoftwareEntry e = Make(L"Store App");
    e.sources = { SoftwareSource::Appx };
    e.uninstall.packageFullName = L"StoreApp_1.0.0.0_x64__8wekyb3d8bbwe";
    Target t{ e, Plan{} };
    t.plan.method = Method::Store;
    t.plan.packageFullName = e.uninstall.packageFullName;
    FakePlatform fp;
    RunState run;
    std::vector<Target> one{ t };
    EXPECT_EQ(SoftwareUninstall::Run(std::move(one), run, fp.get(), 0).success, 1u);
    EXPECT_EQ(fp.removals, 1);
    EXPECT_EQ(fp.launches, 0);

    FakePlatform bad;
    bad.removeOk = false;
    std::vector<Target> two{ t };
    const SoftwareUninstall::Summary s = SoftwareUninstall::Run(std::move(two), run, bad.get(), 0);
    EXPECT_EQ(s.failed, 1u);
    EXPECT_EQ(s.freedBytes, 0u);
}

TEST(SoftwareUninstall, ARefusedUacPromptIsACancelAndAFailedStartIsAFailure) {
    FakeDisk d;
    d.add(L"C:\\A\\un.exe");
    SoftwareEntry e = Make(L"Plain App");
    e.uninstall.uninstallString = L"\"C:\\A\\un.exe\"";
    FakePlatform refused;
    refused.startOk = false;
    refused.declined = true;
    RunState run;
    std::vector<Target> a{ Planned(e, d) };
    EXPECT_EQ(SoftwareUninstall::Run(std::move(a), run, refused.get(), 0).cancelled, 1u);
    EXPECT_EQ(refused.launched.size(), 1u) << "the attempt was made";

    FakePlatform broken;
    broken.startOk = false;
    std::vector<Target> b{ Planned(e, d) };
    EXPECT_EQ(SoftwareUninstall::Run(std::move(b), run, broken.get(), 0).failed, 1u);

    // A blocked target handed to Run anyway is reported, never launched.
    Target blocked = Planned(e, d);
    blocked.plan.blockReason = L"卸载程序文件不存在：X";
    FakePlatform never;
    std::vector<Target> c{ blocked };
    EXPECT_EQ(SoftwareUninstall::Run(std::move(c), run, never.get(), 0).failed, 1u);
    EXPECT_EQ(never.launches, 0);
}

TEST(SoftwareUninstall, RemovingAPackageThatDoesNotExistFailsCleanly) {
    // PackageManager for a name nothing registered: the error path, no effect.
    std::wstring error;
    EXPECT_FALSE(RemoveAppxPackage(L"MiniSys.NoSuchPackage_0.0.0.0_neutral__aaaaaaaaaaaa", error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(IsAppxPackageInstalled(L"MiniSys.NoSuchPackage_0.0.0.0_neutral__aaaaaaaaaaaa"));
}

// ---- the one real launch: a throw-away registry key ----------------------------------

class UninstallRealKeyTest : public ::testing::Test {
protected:
    static void RemoveTestRoot() {
        HKEY software = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software", 0, KEY_ALL_ACCESS, &software) == ERROR_SUCCESS) {
            RegDeleteTreeW(software, L"MiniSysTests");
            RegDeleteKeyExW(software, L"MiniSysTests", 0, 0);
            RegCloseKey(software);
        }
    }
    void SetUp() override { RemoveTestRoot(); }
    void TearDown() override { RemoveTestRoot(); }
};

TEST_F(UninstallRealKeyTest, TheRunnerLaunchesWaitsAndChecksTheRegistration) {
    const std::wstring sub =
        L"Software\\MiniSysTests\\Uninstall\\{11111111-2222-3333-4444-555555555555}";
    HKEY key = nullptr;
    ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, sub.c_str(), 0, nullptr, 0,
                              KEY_SET_VALUE | KEY_READ, nullptr, &key, nullptr), ERROR_SUCCESS);
    const wchar_t* name = L"Zz Uninstall Probe";
    RegSetValueExW(key, L"DisplayName", 0, REG_SZ, reinterpret_cast<const BYTE*>(name),
                   static_cast<DWORD>((wcslen(name) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);

    // reg.exe deleting that key stands in for the vendor's uninstaller.
    wchar_t sys[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring reg = std::wstring(sys, n) + L"\\reg.exe";
    SoftwareEntry e = Make(name);
    e.uninstall.keyPath = L"HKCU\\" + sub;
    e.uninstall.userScope = true;
    e.uninstall.uninstallString = L"\"" + reg + L"\" delete \"HKCU\\" + sub + L"\" /f";

    RunState run;
    // The real disk this time: reg.exe is where GetSystemDirectory says.
    const SoftwareUninstall::Summary s = SoftwareUninstall::Run(
        { Target{ e, SoftwareUninstall::BuildPlan(e, Options{}) } }, run,
        SoftwareUninstall::MakePlatform(nullptr), 0);
    EXPECT_EQ(s.success, 1u) << "launched, waited, and the key is gone";
    HKEY gone = nullptr;
    EXPECT_EQ(RegOpenKeyExW(HKEY_CURRENT_USER, sub.c_str(), 0, KEY_READ, &gone), ERROR_FILE_NOT_FOUND);
    if (gone) RegCloseKey(gone);

    std::vector<RunState::Item> items;
    std::vector<std::wstring> notes;
    bool completed = false;
    run.Take(items, notes, completed);
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[1].outcome, Outcome::Success);
}

// ---- JSON -----------------------------------------------------------------------------

TEST(SoftwareUninstall, SnapshotAndPageJsonCarryTheReferenceTags) {
    InventorySnapshot s;
    SoftwareEntry e = Make(L"Example App");
    e.hints = { L"可静默", L"Windows Installer" };
    e.installedDays = 412;
    e.uninstallMethod = Method::Msi;
    e.uninstall.helpLink = L"https://example.test/help";
    s.entries.push_back(e);

    InventorySnapshot back;
    std::wstring err;
    ASSERT_TRUE(SoftwareInventory::SnapshotFromJson(SoftwareInventory::SnapshotToJson(s), back, err)) << err;
    ASSERT_EQ(back.entries.size(), 1u);
    EXPECT_EQ(back.entries[0].hints, e.hints);
    EXPECT_EQ(back.entries[0].installedDays, 412);

    const Json page = SoftwareInventory::InventoryPageJson(s);
    const auto rows = page.Get(L"entries").Items();
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].Get(L"uninstall").AsString(), L"Windows Installer");
    EXPECT_EQ(rows[0].Get(L"hints").Size(), 2u);
    EXPECT_EQ(rows[0].Get(L"helpLink").AsString(), L"https://example.test/help");
    EXPECT_STREQ(SoftwareUninstall::MethodKey(Method::Msi), L"msi");
    EXPECT_STREQ(SoftwareUninstall::MethodKey(Method::Store), L"store");
    EXPECT_EQ(SoftwareUninstall::MethodLabel(Method::None), std::wstring(L"—"));
}

// Rows carry the tags for the list, the JSONL mirror and the session cache.
TEST(SoftwareUninstall, ScanRowsJoinTheTagsWithADot) {
    SoftwareEntry e = Make(L"Example App");
    e.hints = { L"可静默", L"Windows Installer", L"运行中 2" };
    const std::vector<ScanItem> rows = SoftwareScanner::ToItems({ e });
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].hints, L"可静默 · Windows Installer · 运行中 2");
    EXPECT_NE(rows[0].detail.find(L"参考: 可静默 · Windows Installer · 运行中 2"), std::wstring::npos);
    // Before any scan in this process the lookup finds nothing (FindEntry
    // reads the last snapshot, which a restored session cache cannot supply).
    ScanItem orphan = rows[0];
    orphan.version = L"0.0.0-no-such-version";
    SoftwareEntry found;
    EXPECT_FALSE(SoftwareScanner::FindEntry(orphan, found));
}

// v2.31: the bar and the line the confirmation shows while the run goes on.
TEST(SoftwareUninstall, TheProgressBarGivesEveryItemASegmentAndNeverOvershootsIt) {
    using SoftwareUninstall::kProgressSegment;
    const size_t none = static_cast<size_t>(-1);
    const std::vector<int> three = { 0, 0, 0 };
    EXPECT_EQ(SoftwareUninstall::ProgressPosition(three, 0, 0), 0);
    // The running item's segment fills with time, but never past itself…
    EXPECT_NEAR(SoftwareUninstall::ProgressPosition(three, 0, 12000), 632, 3) << "63 % after 12 s";
    EXPECT_LT(SoftwareUninstall::ProgressPosition(three, 0, 600000), kProgressSegment);
    // …until it is really finished.
    EXPECT_EQ(SoftwareUninstall::ProgressPosition({ 1, 0, 0 }, 1, 0), kProgressSegment);
    // Nothing running (the pause between two items): the finished items only.
    EXPECT_EQ(SoftwareUninstall::ProgressPosition({ 1, 1, 0 }, none, 9999), 2 * kProgressSegment);
    // A single item has a bar of its own: not full after "100 % of one".
    EXPECT_LT(SoftwareUninstall::ProgressPosition({ 0 }, 0, 30000), kProgressSegment);
    EXPECT_EQ(SoftwareUninstall::ProgressPosition({ 1 }, none, 0), kProgressSegment);

    std::wstring text = SoftwareUninstall::ProgressText(three, 0, 1000, true, false, L"Git 2.45.1", 0);
    EXPECT_NE(text.find(L"正在静默卸载 1 / 3：Git 2.45.1"), std::wstring::npos) << WideToUtf8(text);
    EXPECT_EQ(text.find(L"已用"), std::wstring::npos) << "nothing counts from the first second";
    text = SoftwareUninstall::ProgressText(three, 1, 75000, false, false, L"Steam", 3);
    EXPECT_NE(text.find(L"正在卸载 2 / 3：Steam"), std::wstring::npos) << WideToUtf8(text);
    EXPECT_NE(text.find(L"已用 1 分 15 秒"), std::wstring::npos) << WideToUtf8(text);
    EXPECT_EQ(text.front(), L'◒') << "the spinner turns with the tick";
    text = SoftwareUninstall::ProgressText({ 1, 0, 0 }, none, 10, false, false, L"", 0);
    EXPECT_NE(text.find(L"已完成 1 / 3 项，准备下一项"), std::wstring::npos) << WideToUtf8(text);
    text = SoftwareUninstall::ProgressText({ 1, 0, 0 }, none, 10, false, true, L"", 0);
    EXPECT_NE(text.find(L"正在停止"), std::wstring::npos) << WideToUtf8(text);
    EXPECT_TRUE(SoftwareUninstall::ProgressText({}, none, 0, false, false, L"", 0).empty());
}

} // namespace
} // namespace minisys
