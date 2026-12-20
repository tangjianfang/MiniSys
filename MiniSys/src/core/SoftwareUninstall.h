#pragma once
#include "core/SoftwareInventory.h"
#include "platform/SystemSignals.h"

#include <windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace minisys {

// v2.30 (docs/DESIGN-v2.30-software-uninstall.md): uninstalling from the
// 软件清单 page. MiniSys never removes a file or writes the registry itself —
// it runs the vendor's own uninstall command (the one "设置 → 已安装的应用"
// runs), Windows Installer (msiexec /x), or PackageManager.RemovePackageAsync,
// then checks that the registration is really gone.
namespace SoftwareUninstall {

// None / Msi / InnoSetup / Quiet / Vendor / Store (declared with the entry).
using Method = UninstallMethod;

const wchar_t* MethodKey(Method m);      // spelling in JSON and the report
std::wstring MethodLabel(Method m);      // what the list and the dialogs show

struct Options {
    bool silent = false;   // the user ticked 静默卸载; applies only where Plan::canSilent
};

// Everything the confirmation dialog shows about one entry, and everything
// the runner needs to carry it out.
struct Plan {
    Method method = Method::None;
    bool silent = false;            // this plan is a quiet one
    bool canSilent = false;         // a documented quiet way exists
    std::wstring file;              // executable to launch
    std::wstring args;              // its arguments ("" or starting with a space)
    std::wstring command;           // the command line as shown to the user
    std::wstring logPath;           // msiexec /L*v log
    bool exeMissing = false;        // the uninstaller file is gone (a leftover registration)
    bool needsElevation = false;    // machine-wide MSI product and this process is not elevated
    bool exitCodesKnown = false;    // the exit code follows a documented table
    std::wstring registryKey;       // Uninstall subkey that must disappear
    std::wstring packageFullName;   // MSIX
    std::vector<std::wstring> warnings;
    std::wstring blockReason;       // non-empty → not offered
    bool recommended = true;        // default checkbox: false = 建议保留
};

// What BuildPlan may ask the machine. Tests inject their own.
struct Env {
    // Does `candidate` name an existing file? Gives its full path.
    std::function<bool(const std::wstring& candidate, std::wstring& fullPath)> resolve;
    std::function<bool()> elevated;
};
Env DefaultEnv();

// Splits a registered command line into executable and arguments. Returns
// false when no executable is found; `exe` then names what is missing.
bool ResolveExecutable(const std::wstring& command,
                       const std::function<bool(const std::wstring&, std::wstring&)>& resolve,
                       std::wstring& exe, std::wstring& args);

Plan BuildPlan(const SoftwareEntry& e, const Options& opt, const Env& env = DefaultEnv());

// The 参考 column: short tags, most important first.
std::vector<std::wstring> HintTags(const SoftwareEntry& e, const Plan& plan);
std::vector<std::wstring> HintTags(const SoftwareEntry& e, const Env& env = DefaultEnv());

// The 软件详情 dialog's text (multi-line, one fact per line).
std::wstring DetailText(const SoftwareEntry& e, const Env& env = DefaultEnv());

// ---- running ----------------------------------------------------------------------
enum class Outcome { Success, RebootRequired, Cancelled, Failed, NotCompleted };

struct Target {
    SoftwareEntry entry;
    Plan plan;
};

// An entry with its plan built against the real machine. The one way to make
// a Target for the confirmation dialog: a default Plan looks recommended and
// unblocked, so an unplanned entry would be ticked like any other.
Target MakeTarget(const SoftwareEntry& e, const Env& env = DefaultEnv());

struct LaunchSpec {
    std::wstring file;
    std::wstring args;
    std::wstring logPath;
    bool elevated = false;   // go through ShellExecuteEx "runas" (the UAC prompt)
    bool silent = false;     // a 20-minute timeout instead of an unlimited wait
};

struct LaunchResult {
    bool started = false;
    bool declined = false;   // the user said No to the UAC prompt
    DWORD exitCode = static_cast<DWORD>(-1);
    std::wstring error;
    // True while a process of the uninstaller's tree still runs (Inno Setup
    // and others copy themselves to TEMP and let the original exit at once).
    std::function<bool()> treeRunning;
};

struct Summary {
    size_t total = 0, success = 0, reboot = 0, cancelled = 0, failed = 0, notCompleted = 0;
    unsigned long long freedBytes = 0;   // registered size of what was removed
};

// The worker's progress, read by the dialog on its own thread.
class RunState {
public:
    struct Item {
        size_t index = 0;
        bool finished = false;      // false = "正在卸载…"
        Outcome outcome = Outcome::Failed;
        std::wstring text;
    };
    void Begin(size_t index);
    void Finish(size_t index, Outcome outcome, const std::wstring& text);
    void Note(const std::wstring& text);
    void Complete(const Summary& summary);
    // Hands over everything since the last call (and the summary, once complete).
    bool Take(std::vector<Item>& items, std::vector<std::wstring>& notes, bool& completed,
              Summary* summary = nullptr);
    void RequestCancel() { cancel_.store(true); }
    bool CancelRequested() const { return cancel_.load(); }

private:
    std::mutex mu_;
    std::vector<Item> items_;
    std::vector<std::wstring> notes_;
    bool completed_ = false;
    Summary summary_;              // valid once completed_ is true
    std::atomic<bool> cancel_{false};
};

struct Platform {
    std::function<bool(const LaunchSpec&, LaunchResult&)> launch;
    std::function<bool(const Target&)> registered;      // still registered?
    std::function<bool(const std::wstring& fullName, std::wstring& error)> removeStore;
};
Platform MakePlatform(HWND owner);

struct Verdict {
    Outcome outcome = Outcome::Failed;
    std::wstring text;
};

Verdict Judge(const Plan& plan, const LaunchResult& lr, bool stillRegistered);

// Uninstalls the targets one after another (Windows Installer refuses a
// second concurrent installation). `cancel` is honoured between items only —
// a running uninstaller is never killed. gapMs is the pause between items.
Summary Run(std::vector<Target> targets, RunState& run, const Platform& pf, DWORD gapMs = 1500);

} // namespace SoftwareUninstall
} // namespace minisys
