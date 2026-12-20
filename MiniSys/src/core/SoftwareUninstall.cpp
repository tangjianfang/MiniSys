// v2.30: uninstall from the 软件清单 page. The reasoning here is pure
// (BuildPlan / Judge / Run with an injected Platform) so the tests cover it
// without touching a single installed program; MakePlatform() is the only
// path that launches anything. Official sources — msiexec command-line
// options and error codes, Inno Setup's uninstaller parameters, the Uninstall
// registry key, PackageManager.RemovePackageAsync — are listed in
// docs/DESIGN-v2.30-software-uninstall.md, appendix A.
#include "core/SoftwareUninstall.h"

#include "platform/AppxPackages.h"
#include "util/Logger.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace minisys {
namespace SoftwareUninstall {

namespace {

// ---- v2.31: runtime components ------------------------------------------------------
// Two of them are removed through the manager's own documented command; the
// rest only get that command spelled out, because MiniSys must not be the one
// to break a dependency chain a package manager does not check either.

std::wstring EnvOr(const wchar_t* name, const wchar_t* fallback) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return fallback;
    std::wstring v(n, L'\0');
    GetEnvironmentVariableW(name, v.data(), n);
    v.resize(n - 1);
    return v;
}

std::wstring ComSpecPath() {
    std::wstring cmd = EnvOr(L"ComSpec", L"");
    if (cmd.empty()) {
        wchar_t sys[MAX_PATH] = {};
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        cmd = (n > 0 && n < MAX_PATH ? std::wstring(sys, n) : std::wstring(L"C:\\Windows\\System32")) + L"\\cmd.exe";
    }
    return cmd;
}

// "code.cmd" (or "code-insiders.cmd") of the VS Code that owns the extension:
// a per-user setup (under %LOCALAPPDATA%\Programs), a system setup, then
// whatever the PATH holds.
std::wstring VscodeCommand(const SoftwareEntry& e, const Env& env) {
    const bool insiders = ToLower(e.installLocation).find(L"\\.vscode-insiders\\") != std::wstring::npos;
    const wchar_t* cmd = insiders ? L"code-insiders.cmd" : L"code.cmd";
    const wchar_t* folder = insiders ? L"Microsoft VS Code Insiders" : L"Microsoft VS Code";
    for (const wchar_t* name : { L"LOCALAPPDATA", L"ProgramFiles", L"ProgramFiles(x86)" }) {
        const std::wstring base = EnvOr(name, L"");
        if (base.empty()) continue;
        std::wstring full;
        const std::wstring tail = L"\\" + std::wstring(folder) + L"\\bin\\" + cmd;
        if (IEquals(name, L"LOCALAPPDATA") && env.resolve(base + L"\\Programs" + tail, full)) return full;
        if (env.resolve(base + tail, full)) return full;
    }
    std::wstring full;
    return env.onPath && env.onPath(cmd, full) ? full : std::wstring();
}

// The documented way to remove the component by hand; "" when there is none.
std::wstring ManualRemoveCommand(SoftwareSource src, const SoftwareEntry& e) {
    switch (src) {
        case SoftwareSource::PnpmGlobal: return L"pnpm remove -g " + e.name;
        case SoftwareSource::YarnGlobal: return L"yarn global remove " + e.name;
        case SoftwareSource::BunGlobal:  return L"bun remove -g " + e.name;
        case SoftwareSource::PythonPkg:  return L"python -m pip uninstall " + e.name;
        case SoftwareSource::UvTool:     return L"uv tool uninstall " + e.name;
        default:                         return {};
    }
}

Plan ComponentPlan(const SoftwareEntry& e, Plan p, const Env& env) {
    const SoftwareSource src = e.sources.empty() ? SoftwareSource::Arp64 : e.sources.front();
    // A component has no key: its folder on disk is the registration that
    // must disappear. (The tests caught a plan that left this empty — the run
    // then "succeeded" the moment the command started.)
    if (!e.uninstall.verifyPath.empty()) p.verifyPath = e.uninstall.verifyPath;
    else if (!e.installLocation.empty()) p.verifyPath = e.installLocation;
    if (src == SoftwareSource::NpmGlobal) {
        // "npm uninstall [<@scope>/]<pkg>", -g for the global folder. The
        // command is found here, not left to the hidden cmd.exe: "not
        // recognized" would only show as a folder that is still there.
        std::wstring npm;
        if (!env.onPath || !env.onPath(L"npm.cmd", npm)) {
            p.blockReason = L"找不到 npm 命令（npm.cmd 不在 PATH 里）——请确认 Node.js 已安装，或手动运行：npm uninstall -g " +
                            e.name;
            p.recommended = false;
            return p;
        }
        p.method = Method::Npm;
        p.canSilent = p.silent = true;
        p.file = ComSpecPath();
        p.args = L" /d /c \"\"" + npm + L"\" uninstall -g \"" + e.name + L"\"";
        p.command = L"npm uninstall -g " + e.name;
        return p;
    }
    if (src == SoftwareSource::VscodeExt) {
        const std::wstring code = VscodeCommand(e, env);
        if (code.empty() || e.uninstall.componentId.empty()) {
            p.blockReason = L"找不到 VS Code 的命令行工具（code.cmd）；请在 VS Code 的扩展面板里移除";
            p.recommended = false;
            return p;
        }
        // "code --uninstall-extension <extension-id>"; cmd /c needs the outer
        // pair of quotes because the command itself is a quoted path.
        p.method = Method::Vscode;
        p.canSilent = p.silent = true;
        p.file = ComSpecPath();
        p.args = L" /d /c \"\"" + code + L"\" --uninstall-extension " + e.uninstall.componentId + L"\"";
        p.command = L"code --uninstall-extension " + e.uninstall.componentId;
        return p;
    }
    // Listed, with the command to run by hand.
    p.canSilent = p.silent = false;
    const std::wstring manual = ManualRemoveCommand(src, e);
    if (manual.empty()) {
        p.blockReason = L"浏览器扩展请在浏览器的扩展管理页里移除（chrome://extensions 或 edge://extensions）";
    } else if (src == SoftwareSource::PythonPkg) {
        p.blockReason = L"其它包可能依赖它，MiniSys 不代为卸载；需要时用命令：" + manual;
    } else {
        p.blockReason = L"MiniSys 不代为执行，请自行在命令行里运行：" + manual;
    }
    p.recommended = false;
    return p;
}
std::wstring TrimFront(const std::wstring& s) {
    const size_t b = s.find_first_not_of(L" \t");
    return b == std::wstring::npos ? std::wstring() : s.substr(b);
}

std::wstring Trim(const std::wstring& s) {
    const size_t b = s.find_first_not_of(L" \t");
    if (b == std::wstring::npos) return {};
    const size_t e = s.find_last_not_of(L" \t");
    return s.substr(b, e - b + 1);
}

// A command-line token without the whitespace and quotes some installers
// leave on its ends ("…\Uninstall.exe" /allusers" is written unquoted).
std::wstring Clean(std::wstring s) {
    const size_t b = s.find_first_not_of(L" \t\"");
    if (b == std::wstring::npos) return {};
    s.erase(0, b);
    const size_t e = s.find_last_not_of(L" \t\"");
    if (e != std::wstring::npos) s.erase(e + 1);
    return s;
}

std::wstring Join(const std::vector<std::wstring>& v, size_t maxItems) {
    std::wstring out;
    for (size_t i = 0; i < v.size() && i < maxItems; ++i) {
        if (!out.empty()) out += L"、";
        out += v[i];
    }
    if (v.size() > maxItems) out += FormatW(L" 等 %zu 项", v.size());
    return out;
}

// Why an entry is better left alone: Windows offers no such advice, so the
// categories stand in. Unchecked by default in the confirmation dialog.
std::wstring KeepReason(const SoftwareEntry& e) {
    if (e.isUpdate) return L"Windows 更新 / 补丁：不建议卸载";
    if (e.category == L"runtime") return L"运行库：其他软件可能依赖它";
    if (e.category == L"driver") return L"驱动：卸载后对应设备可能无法工作";
    if (e.category == L"security") return L"安全软件：卸载会降低系统防护";
    if (e.isInbox) return L"Windows 自带应用";
    return {};
}

std::wstring KeepTag(const SoftwareEntry& e) {
    if (e.isUpdate) return L"建议保留（更新）";
    if (e.category == L"runtime") return L"建议保留（运行库）";
    if (e.category == L"driver") return L"建议保留（驱动）";
    if (e.category == L"security") return L"建议保留（安全软件）";
    return L"建议保留（系统自带）";
}

// v2.31: whose things an uninstall touches.
std::wstring ScopeText(const SoftwareEntry& e) {
    const auto has = [&](SoftwareSource s) {
        return std::find(e.sources.begin(), e.sources.end(), s) != e.sources.end();
    };
    if (has(SoftwareSource::NpmGlobal)) return L"仅当前用户（npm 的全局目录）";
    if (has(SoftwareSource::VscodeExt)) return L"仅当前用户（VS Code 的扩展目录）";
    if (SoftwareInventory::IsComponent(e)) return L"仅当前用户";
    return e.uninstall.userScope ? L"仅当前用户（不需要管理员）" : L"本机全部用户";
}

std::wstring StampNow() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    return FormatW(L"%04u%02u%02u-%02u%02u%02u", static_cast<unsigned>(now.wYear),
                   static_cast<unsigned>(now.wMonth), static_cast<unsigned>(now.wDay),
                   static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
                   static_cast<unsigned>(now.wSecond));
}

std::wstring SystemErrorText(DWORD err) {
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                   FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, err, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring text;
    if (n != 0 && buf) {
        text = buf;
        while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' ||
                                 text.back() == L'.' || text.back() == L' ')) {
            text.pop_back();
        }
    }
    if (buf) LocalFree(buf);
    return FormatW(L"%s (%lu)", text.empty() ? L"系统错误" : text.c_str(),
                   static_cast<unsigned long>(err));
}

bool ResolveOnDisk(const std::wstring& candidate, std::wstring& fullPath) {
    if (candidate.empty()) return false;
    if (candidate.find_first_of(L"\\/") != std::wstring::npos) {
        const DWORD attr = GetFileAttributesW(candidate.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
        fullPath = candidate;
        return true;
    }
    // A bare name ("winget"): the PATH lookup CreateProcessW performs.
    const std::wstring withExt = IEndsWith(candidate, L".exe") ? candidate : candidate + L".exe";
    wchar_t found[MAX_PATH] = {};
    const DWORD n = SearchPathW(nullptr, withExt.c_str(), nullptr, MAX_PATH, found, nullptr);
    if (n == 0 || n >= MAX_PATH) return false;
    fullPath = found;
    return true;
}

// The uninstaller's process tree. Children of a process in a job join it, so
// "anything left running" is one query — the temp copy an uninstaller makes
// of itself included.
class JobTree {
public:
    ~JobTree() { if (job_) CloseHandle(job_); }
    void Attach(HANDLE process) {
        if (!job_) job_ = CreateJobObjectW(nullptr, nullptr);
        // No JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: an uninstaller must outlive
        // MiniSys. A failure (an outer job that forbids nesting) only turns
        // tree tracking off.
        if (job_ && !AssignProcessToJobObject(job_, process)) {
            CloseHandle(job_);
            job_ = nullptr;
        }
    }
    bool Running() {
        if (!job_) return false;
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        return QueryInformationJobObject(job_, JobObjectBasicAccountingInformation,
                                         &info, sizeof(info), nullptr) != 0 && info.ActiveProcesses > 0;
    }
private:
    HANDLE job_ = nullptr;
};

bool LaunchReal(const LaunchSpec& spec, HWND owner, LaunchResult& out) {
    out = LaunchResult{};
    if (!spec.logPath.empty()) {
        // "The path to the log file location must already exist" (msiexec /L).
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(spec.logPath).parent_path(), ec);
    }
    std::wstring workDir;
    {
        std::error_code ec;
        workDir = std::filesystem::path(spec.file).parent_path().wstring();
        if (workDir.empty() || !std::filesystem::is_directory(workDir, ec)) workDir.clear();
    }

    std::shared_ptr<JobTree> tree;
    HANDLE proc = nullptr;
    if (!spec.elevated) {
        tree = std::make_shared<JobTree>();
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + spec.file + L"\"" + spec.args;
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                           CREATE_SUSPENDED | (spec.noConsole ? CREATE_NO_WINDOW : 0), nullptr,
                           workDir.empty() ? nullptr : workDir.c_str(), &si, &pi)) {
            // Assigned before the first instruction runs, so no child escapes.
            tree->Attach(pi.hProcess);
            ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            proc = pi.hProcess;
        } else {
            const DWORD err = GetLastError();
            if (err != ERROR_ELEVATION_REQUIRED) {
                out.error = L"无法启动卸载程序：" + SystemErrorText(err);
                return false;
            }
            // The uninstaller's manifest demands an administrator: the
            // "runas" prompt below is the only way to start it.
        }
    }
    if (!proc) {
        SHELLEXECUTEINFOW se{};
        se.cbSize = sizeof(se);
        se.hwnd = owner;
        se.lpVerb = L"runas";
        se.lpFile = spec.file.c_str();
        const std::wstring params = Trim(spec.args);
        se.lpParameters = params.empty() ? nullptr : params.c_str();
        se.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
        se.nShow = SW_SHOWNORMAL;
        se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        if (!ShellExecuteExW(&se)) {
            const DWORD err = GetLastError();
            out.declined = err == ERROR_CANCELLED;
            out.error = out.declined ? L"已取消管理员确认"
                                     : L"无法以管理员身份启动卸载程序：" + SystemErrorText(err);
            return false;
        }
        proc = se.hProcess;
    }
    out.started = true;
    const DWORD wait = WaitForSingleObject(proc, spec.silent ? 20 * 60 * 1000 : INFINITE);
    if (wait == WAIT_TIMEOUT) {
        out.error = L"卸载程序 20 分钟没有结束（它仍在运行，请到它自己的窗口里处理）";
    } else if (wait == WAIT_FAILED) {
        out.error = L"等待卸载程序时出错：" + SystemErrorText(GetLastError());
    } else {
        GetExitCodeProcess(proc, &out.exitCode);
    }
    // (an elevated launch is not in our job: nothing to track there)
    out.treeRunning = [tree] { return tree && tree->Running(); };
    CloseHandle(proc);
    return out.error.empty();
}
bool IsStillRegistered(const Target& t) {
    // v2.31: a runtime component has no key — its folder on disk is the registration.
    if (!t.plan.verifyPath.empty()) return DirExists(fs::path(t.plan.verifyPath));
    if (!t.plan.packageFullName.empty()) return IsAppxPackageInstalled(t.plan.packageFullName);
    const std::wstring& key = t.plan.registryKey;
    HKEY root = nullptr;
    if (key.rfind(L"HKLM\\", 0) == 0) root = HKEY_LOCAL_MACHINE;
    else if (key.rfind(L"HKCU\\", 0) == 0) root = HKEY_CURRENT_USER;
    else return false;   // nothing registered to wait for
    HKEY k = nullptr;
    const LSTATUS st = RegOpenKeyExW(root, key.c_str() + 5, 0, KEY_READ, &k);
    if (st == ERROR_SUCCESS) RegCloseKey(k);
    return st == ERROR_SUCCESS;
}

// Polls until the registration disappears. An uninstaller that handed its work
// to a child gets as long as that child runs; otherwise a short grace period
// (the registry write can trail the process exit).
bool WaitGone(const Target& t, const Platform& pf, const std::function<bool()>* tree, DWORD hardLimitMs) {
    const DWORD step = 500;
    DWORD waited = 0;
    for (;;) {
        if (!pf.registered(t)) return false;
        const bool busy = tree && *tree && (*tree)();
        if (waited >= (busy ? hardLimitMs : 5000)) return true;
        Sleep(step);
        waited += step;
    }
}

Verdict RunOne(const Target& t, const Platform& pf) {
    if (!t.plan.blockReason.empty()) return { Outcome::Failed, t.plan.blockReason };
    if (t.plan.method == Method::Store) {
        std::wstring err;
        if (!pf.removeStore(t.plan.packageFullName, err)) {
            return { Outcome::Failed, err.empty() ? L"Windows 未能移除该应用包" : err };
        }
        // No process tree to wait for: this is the grace period only.
        const bool still = WaitGone(t, pf, nullptr, 5000);
        return still ? Verdict{ Outcome::NotCompleted, L"Windows 报告成功，但应用仍在清单里——请重新扫描确认" }
                     : Verdict{ Outcome::Success, L"已卸载（商店应用，连同它的应用数据）" };
    }
    LaunchSpec spec;
    spec.file = t.plan.file;
    spec.args = t.plan.args;
    spec.logPath = t.plan.logPath;
    spec.elevated = t.plan.needsElevation;
    spec.silent = t.plan.silent;
    // A package manager's command has nothing to show: no console window.
    spec.noConsole = t.plan.method == Method::Npm || t.plan.method == Method::Vscode;
    LaunchResult lr;
    if (!pf.launch(spec, lr)) {
        return { lr.declined ? Outcome::Cancelled : Outcome::Failed, lr.error };
    }
    // The registration is the fact; the exit code only explains it.
    const std::function<bool()>* tree = lr.treeRunning ? &lr.treeRunning : nullptr;
    const bool still = WaitGone(t, pf, tree, t.plan.silent ? 10 * 60 * 1000 : 60 * 60 * 1000);
    return Judge(t.plan, lr, still);
}

} // namespace

const wchar_t* MethodKey(Method m) {
    switch (m) {
        case Method::Msi:       return L"msi";
        case Method::InnoSetup: return L"inno";
        case Method::Quiet:     return L"quiet";
        case Method::Vendor:    return L"vendor";
        case Method::Store:     return L"store";
        case Method::Npm:       return L"npm";       // v2.31
        case Method::Vscode:    return L"vscode";    // v2.31
        case Method::None:      break;
    }
    return L"none";
}

std::wstring MethodLabel(Method m) {
    switch (m) {
        case Method::Msi:       return L"Windows Installer";
        case Method::InnoSetup: return L"Inno Setup";
        case Method::Quiet:     return L"厂商静默命令";
        case Method::Vendor:    return L"厂商卸载程序";
        case Method::Store:     return L"商店应用";
        case Method::Npm:       return L"npm 全局包";
        case Method::Vscode:    return L"VS Code 扩展";
        case Method::None:      break;
    }
    return L"—";
}

// A command name on the PATH, the way CreateProcessW would find it.
bool ResolveOnPath(const std::wstring& name, std::wstring& fullPath) {
    if (name.empty()) return false;
    wchar_t found[MAX_PATH] = {};
    const DWORD n = SearchPathW(nullptr, name.c_str(), nullptr, MAX_PATH, found, nullptr);
    if (n == 0 || n >= MAX_PATH) return false;
    fullPath = found;
    return true;
}

Env DefaultEnv() {
    Env env;
    env.resolve = ResolveOnDisk;
    env.elevated = IsProcessElevated;
    env.onPath = ResolveOnPath;
    return env;
}

bool ResolveExecutable(const std::wstring& command,
                       const std::function<bool(const std::wstring&, std::wstring&)>& resolve,
                       std::wstring& exe, std::wstring& args) {
    exe.clear();
    args.clear();
    const std::wstring s = TrimFront(command);
    if (s.empty()) return false;
    const auto accept = [&](const std::wstring& raw, size_t restAt) {
        exe = raw;
        args = Trim(s.substr(restAt));
    };
    // A bare name gets the ".exe" CreateProcessW would append ("winget" →
    // "winget.exe"); a path is taken as written.
    const auto find = [&](const std::wstring& cand, std::wstring& full) {
        if (resolve(cand, full)) return true;
        if (cand.find_last_of(L"\\/:.") != std::wstring::npos) return false;
        return resolve(cand + L".exe", full);
    };
    if (s[0] == L'"') {
        const size_t q = s.find(L'"', 1);
        if (q != std::wstring::npos) {
            const std::wstring cand = s.substr(1, q - 1);
            std::wstring full;
            const bool found = find(cand, full);
            accept(found ? full : cand, q + 1);
            return found;
        }
    }
    // Unquoted with spaces (40 % of this machine's visible entries): the
    // LONGEST prefix that is a file is the program. CreateProcessW tries the
    // shortest first, so a planted "C:\Program.exe" would win there.
    std::wstring full;
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = s.size(); i-- > 1;) {
            if (s[i] != L' ' && s[i] != L'\t') continue;
            const std::wstring cand = Clean(s.substr(0, i));
            // An argument that happens to be a file must not pass for the
            // program: the first pass only takes names ending in ".exe".
            if (pass == 0 && !IEndsWith(cand, L".exe")) continue;
            if (find(cand, full)) {
                accept(full, i + 1);
                return true;
            }
        }
    }
    if (find(s, full)) {
        exe = full;
        return true;
    }
    // Not found: the first token names what is missing.
    const size_t sp = s.find_first_of(L" \t");
    accept(Clean(sp == std::wstring::npos ? s : s.substr(0, sp)), sp == std::wstring::npos ? s.size() : sp + 1);
    return false;
}

Plan BuildPlan(const SoftwareEntry& e, const Options& opt, const Env& env) {
    Plan p;
    const UninstallInfo& u = e.uninstall;
    p.registryKey = u.keyPath;
    p.packageFullName = u.packageFullName;

    // "minisys" today; an installer may name the product "MiniSys <something>".
    if (IEquals(e.matchKey, L"minisys") || _wcsnicmp(e.matchKey.c_str(), L"minisys ", 8) == 0) {
        p.blockReason = L"MiniSys 不能卸载自己";
        p.recommended = false;
        return p;
    }
    // v2.31: a package or extension has no registry key — its manager's command is the way.
    if (SoftwareInventory::IsComponent(e)) return ComponentPlan(e, p, env);
    // A package is the authority: its registry mirror disappears with it.
    const bool isStore = !u.packageFullName.empty() &&
        std::find(e.sources.begin(), e.sources.end(), SoftwareSource::Appx) != e.sources.end();
    if (isStore) {
        p.method = Method::Store;
    } else if (u.windowsInstaller && !u.productCode.empty()) {
        p.method = Method::Msi;
    } else if (!u.uninstallString.empty()) {
        p.method = u.innoSetup ? Method::InnoSetup
                               : (!u.quietString.empty() ? Method::Quiet : Method::Vendor);
    } else {
        p.blockReason = L"没有登记卸载命令：请在系统「设置 → 应用 → 已安装的应用」里卸载";
        p.recommended = false;
        return p;
    }
    p.canSilent = p.method != Method::Vendor;
    p.silent = opt.silent && p.canSilent;
    if (u.noRemove) {
        p.blockReason = L"厂商标记为不可移除（NoRemove=1）";
        p.recommended = false;
        return p;
    }

    if (p.method == Method::Msi) {
        wchar_t sys[MAX_PATH] = {};
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        p.file = (n > 0 && n < MAX_PATH ? std::wstring(sys, n) : std::wstring(L"C:\\Windows\\System32")) +
                 L"\\msiexec.exe";
        p.logPath = (LogsDir() / (L"uninstall-" + SoftwareInventory::FileSafeName(e.name) + L"-" +
                                  StampNow() + L".log")).wstring();
        // /norestart always: 3010 "reboot required" is reported, never performed.
        p.args = L" /x " + u.productCode + (p.silent ? L" /quiet" : L"") +
                 L" /norestart /L*v \"" + p.logPath + L"\"";
        // A machine-wide product needs the administrator; a per-user one does not.
        p.needsElevation = !u.userScope && !env.elevated();
        p.exitCodesKnown = true;
    } else if (p.method != Method::Store) {
        std::wstring exe, args;
        const bool found = ResolveExecutable(u.uninstallString, env.resolve, exe, args);
        p.file = exe;
        p.exeMissing = !found;
        p.command = u.uninstallString;
        if (!found) {
            p.blockReason = L"卸载程序文件不存在：" + exe + L"（残留的登记信息）";
            p.recommended = false;
        } else if (p.silent && p.method == Method::InnoSetup && u.quietString.empty()) {
            // Inno Setup's documented switches. /NORESTART is not optional:
            // under /VERYSILENT the uninstaller would reboot without asking.
            p.args = L" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART";
            p.command = L"\"" + p.file + L"\"" + p.args;
            p.exitCodesKnown = true;
        } else if (p.silent && !u.quietString.empty()) {
            // The vendor's own quiet command. For Inno Setup it is completed
            // with /NORESTART when the vendor left it out.
            std::wstring q = u.quietString;
            if (p.method == Method::InnoSetup && ToLower(q).find(L"/norestart") == std::wstring::npos) {
                q += L" /NORESTART";
            }
            ResolveExecutable(q, env.resolve, p.file, args);
            p.args = args.empty() ? std::wstring() : L" " + args;
            p.command = q;
        } else {
            p.args = args.empty() ? std::wstring() : L" " + args;
        }
    }
    if (p.command.empty() && p.method != Method::Store && p.method != Method::None) {
        p.command = L"\"" + p.file + L"\"" + p.args;
    }

    const std::wstring keep = KeepReason(e);
    if (!keep.empty()) {
        p.warnings.push_back(keep);
        p.recommended = false;
    }
    if (!e.signals.processes.empty()) {
        p.warnings.push_back(FormatW(L"正在运行（%zu 个进程）——卸载程序可能要求先关闭",
                                     e.signals.processes.size()));
    }
    if (!e.signals.services.empty()) {
        p.warnings.push_back(FormatW(L"注册了 %zu 个服务 / 驱动，由卸载程序一并移除",
                                     e.signals.services.size()));
    }
    if (!e.signals.autostart.empty()) {
        p.warnings.push_back(L"开机自启动：" + Join(e.signals.autostart, 4));
    }
    if (p.method == Method::Store && e.signals.appDataKnown) {
        p.warnings.push_back(L"应用数据 " + FormatSize(e.signals.appDataBytes) +
                             L" 会随卸载一起删除，需要保留的内容请先备份");
    }
    if (p.needsElevation) {
        p.warnings.push_back(L"需要管理员权限：会出现 Windows 的管理员确认（UAC）");
    }
    if (opt.silent && !p.canSilent) {
        p.warnings.push_back(L"没有静默卸载方式：这一项仍会显示它自己的卸载界面");
    }
    return p;
}

std::vector<std::wstring> HintTags(const SoftwareEntry& e, const Plan& p) {
    std::vector<std::wstring> h;
    if (!p.blockReason.empty()) h.push_back(L"不可卸载");
    if (!KeepReason(e).empty()) h.push_back(KeepTag(e));
    if (!e.signals.processes.empty()) h.push_back(L"运行中 " + std::to_wstring(e.signals.processes.size()));
    if (!e.signals.services.empty()) {
        h.push_back(std::wstring(e.signals.hasDriver ? L"服务/驱动 " : L"服务 ") +
                    std::to_wstring(e.signals.services.size()));
    }
    if (!e.signals.autostart.empty()) h.push_back(L"开机自启");
    if (p.needsElevation) h.push_back(L"需管理员");
    if (p.blockReason.empty()) h.push_back(p.canSilent ? L"可静默" : L"仅交互");
    if (p.method != Method::None) h.push_back(MethodLabel(p.method));
    if (p.method == Method::Store && e.signals.appDataKnown) {
        h.push_back(L"应用数据 " + FormatSize(e.signals.appDataBytes));
    }
    if (e.installedDays > 0) h.push_back(L"已装 " + std::to_wstring(e.installedDays) + L" 天");
    return h;
}

std::vector<std::wstring> HintTags(const SoftwareEntry& e, const Env& env) {
    return HintTags(e, BuildPlan(e, Options{}, env));
}

std::wstring DetailText(const SoftwareEntry& e, const Env& env) {
    const Plan p = BuildPlan(e, Options{}, env);
    const RuntimeSignals& s = e.signals;
    std::wstring t;
    auto line = [&t](const wchar_t* label, const std::wstring& value) {
        t += std::wstring(label) + L": " + value + L"\n";
    };
    line(L"分类", SoftwareInventory::CategoryLabel(e.category));
    if (!e.publisher.empty()) line(L"发布者", e.publisher);
    if (e.installedDays >= 0) {
        line(L"已安装", e.installedDays == 0 ? std::wstring(L"今天")
                                            : FormatW(L"%d 天", e.installedDays));
    }
    // v2.31: a date that is not the registered one says where it comes from.
    if (!e.installDate.empty()) {
        const bool approx = e.installDateSource == InstallDateSource::FolderCreated ||
                            e.installDateSource == InstallDateSource::RegistryKey;
        line(L"安装日期", (approx ? L"≈ " : L"") + e.installDate +
                             (approx ? L"（" + SoftwareInventory::DateSourceLabel(e.installDateSource) + L"）"
                                     : std::wstring()));
    }
    // v2.31: what the package manager says the component is. It may hold
    // several short lines (the id, the command-line tools it provides).
    if (!e.description.empty()) {
        bool first = true;
        size_t at = 0;
        for (;;) {
            const size_t eol = e.description.find(L'\n', at);
            const std::wstring part =
                e.description.substr(at, eol == std::wstring::npos ? std::wstring::npos : eol - at);
            if (first) {
                line(L"说明", part);
                first = false;
            } else if (!part.empty()) {
                t += L"      " + part + L"\n";
            }
            if (eol == std::wstring::npos) break;
            at = eol + 1;
        }
    }
    // A Python package's size is its RECORD's sum; a program's is the registry's figure.
    const wchar_t* how = e.sizeSource != SizeSource::Estimated ? L"（实测）"
                        : std::find(e.sources.begin(), e.sources.end(), SoftwareSource::PythonPkg) !=
                                  e.sources.end()
                            ? L"（包的安装记录，不含 .pyc）"
                            : L"（注册表估算）";
    line(L"体积", e.sizeBytes ? FormatSize(e.sizeBytes) + how : std::wstring(L"—"));
    line(L"安装位置", e.installLocation.empty() ? L"—（没有登记安装位置）" : e.installLocation);

    t += L"\n卸载方式: " + MethodLabel(p.method) + L"\n";
    if (!p.blockReason.empty()) {
        line(L"不可卸载", p.blockReason);
    } else {
        line(L"静默卸载", p.canSilent ? L"支持" : L"不支持（只能显示它自己的卸载界面）");
        if (!p.command.empty()) line(L"卸载命令", p.command);
        if (!e.uninstall.quietString.empty()) line(L"静默命令", e.uninstall.quietString + L"（厂商登记）");
        // (a component's "program" is cmd.exe running the manager's command)
        if (!p.file.empty() && !SoftwareInventory::IsComponent(e)) {
            const std::wstring ver = p.exeMissing ? std::wstring() : FileVersionText(p.file);
            line(L"卸载程序", p.file + (p.exeMissing ? L"（文件不存在）"
                                : ver.empty() ? L"（文件存在）" : L"（" + ver + L"）"));
        }
        line(L"范围", ScopeText(e));
    }

    t += L"\n运行参考\n";
    if (s.processes.empty()) {
        line(L"进程", L"未在运行");
    } else {
        line(L"进程", FormatW(L"%zu 个正在运行", s.processes.size()) +
                         (s.processMemoryBytes ? L"，内存 " + FormatSize(s.processMemoryBytes) : L"") +
                         L"：" + Join(s.processes, 8));
    }
    line(L"服务 / 驱动", s.services.empty() ? L"无（安装目录下没有服务）" : Join(s.services, 8));
    line(L"开机自启", s.autostart.empty() ? L"无" : Join(s.autostart, 8));
    if (p.method == Method::Store && s.appDataKnown) {
        line(L"应用数据", FormatSize(s.appDataBytes) + L"　" + s.appDataPath);
    }

    t += L"\n登记信息\n";
    if (!e.uninstall.keyPath.empty()) line(L"注册表项", e.uninstall.keyPath);
    // v2.31: the other date a registration carries — for an application that
    // updates itself in place this is the day of the latest update.
    if (!e.uninstall.keyWriteDate.empty() && e.uninstall.keyWriteDate != e.installDate) {
        line(L"登记信息最后写入", e.uninstall.keyWriteDate);
    }
    if (!e.uninstall.packageFullName.empty()) line(L"应用包", e.uninstall.packageFullName);
    if (!e.urlInfo.empty()) line(L"相关链接", e.urlInfo);
    if (!e.uninstall.helpLink.empty()) line(L"帮助链接", e.uninstall.helpLink);
    while (!t.empty() && t.back() == L'\n') t.pop_back();
    return t;
}

Target MakeTarget(const SoftwareEntry& e, const Env& env) {
    return Target{ e, BuildPlan(e, Options{}, env) };
}

// ---- RunState ------------------------------------------------------------------------

void RunState::Begin(size_t index) {
    std::lock_guard<std::mutex> g(mu_);
    Item it;
    it.index = index;
    items_.push_back(std::move(it));
}

void RunState::Finish(size_t index, Outcome outcome, const std::wstring& text) {
    std::lock_guard<std::mutex> g(mu_);
    Item it;
    it.index = index;
    it.finished = true;
    it.outcome = outcome;
    it.text = text;
    items_.push_back(std::move(it));
}

void RunState::Note(const std::wstring& text) {
    std::lock_guard<std::mutex> g(mu_);
    notes_.push_back(text);
}

void RunState::Complete(const Summary& summary) {
    std::lock_guard<std::mutex> g(mu_);
    summary_ = summary;
    completed_ = true;
}

bool RunState::Take(std::vector<Item>& items, std::vector<std::wstring>& notes, bool& completed,
                    Summary* summary) {
    std::lock_guard<std::mutex> g(mu_);
    items = std::move(items_);
    notes = std::move(notes_);
    items_.clear();
    notes_.clear();
    completed = completed_;
    if (summary) *summary = summary_;
    return completed_ || !items.empty() || !notes.empty();
}

Platform MakePlatform(HWND owner) {
    Platform pf;
    pf.launch = [owner](const LaunchSpec& spec, LaunchResult& out) {
        return LaunchReal(spec, owner, out);
    };
    pf.registered = [](const Target& t) { return IsStillRegistered(t); };
    pf.removeStore = [](const std::wstring& fullName, std::wstring& error) {
        return RemoveAppxPackage(fullName, error);
    };
    return pf;
}

Verdict Judge(const Plan& plan, const LaunchResult& lr, bool stillRegistered) {
    if (!lr.started) {
        return { lr.declined ? Outcome::Cancelled : Outcome::Failed, lr.error };
    }
    // Both are "success" in the msiexec table.
    const bool reboot = plan.exitCodesKnown && plan.method == Method::Msi &&
                        (lr.exitCode == 3010 || lr.exitCode == 1641);
    if (!stillRegistered) {
        if (reboot) {
            return { Outcome::RebootRequired, lr.exitCode == 1641
                ? L"已卸载，安装程序已发起重启 (1641)" : L"已卸载；需要重启才能完成 (3010)" };
        }
        // v2.31: a runtime component is gone when its folder is.
        return { Outcome::Success, plan.verifyPath.empty() ? L"已卸载（登记信息已消失）"
                                                           : L"已卸载（安装目录已消失）" };
    }
    const std::wstring code = std::to_wstring(lr.exitCode);
    if (plan.exitCodesKnown && plan.method == Method::Msi) {
        switch (lr.exitCode) {
            case 1602: return { Outcome::Cancelled, L"在卸载界面里取消了 (1602)" };
            case 1618: return { Outcome::Failed, L"另一个安装正在进行，稍后再试 (1618)" };
            case 1619:
            case 1620: return { Outcome::Failed, L"安装包缓存丢失，无法卸载 (" + code + L")" };
            case 1625: return { Outcome::Failed, L"被系统策略禁止卸载 (1625)" };
            case 1603: return { Outcome::Failed, L"卸载出错 (1603)——日志：" + plan.logPath };
            case 0:    return { Outcome::NotCompleted, L"安装程序已结束，但软件仍在清单里——可能需要重启后再看" };
            default:   return { Outcome::Failed, L"失败（退出码 " + code + L"）——日志：" + plan.logPath };
        }
    }
    // v2.31: a runtime component is removed by a command in a hidden window —
    // what went wrong has to be said here, nobody saw it happen.
    if (!plan.verifyPath.empty() && plan.method == Method::Npm && lr.exitCode != 0) {
        return { Outcome::Failed, L"npm 没有移除这个包（退出码 " + code + L"）——包仍在清单里" };
    }
    if (!plan.verifyPath.empty() && plan.method == Method::Vscode) {
        return { Outcome::NotCompleted,
                 L"VS Code 已处理，但扩展目录仍在——若 VS Code 正在运行，重启它后再扫描" };
    }
    if (plan.exitCodesKnown && plan.method == Method::InnoSetup && lr.exitCode != 0) {
        // "Any non-zero exit code indicates that the uninstaller was not run to
        // completion" — cancelled or a fatal error. Unlike Setup's, the
        // uninstaller's codes are not itemised, so none is read as "cancelled".
        return { Outcome::NotCompleted, L"卸载程序没有跑完（退出码 " + code +
                                            L"）——已取消或出错，软件仍在清单里" };
    }
    return { Outcome::NotCompleted, plan.verifyPath.empty()
                 ? L"卸载程序已结束（退出码 " + code + L"），软件仍在清单里——可能已取消，或卸载未完成"
                 : L"命令已结束（退出码 " + code + L"），但它仍在清单里——可能已取消，或卸载未完成" };
}

// ---- the run's progress (v2.31) ------------------------------------------------------

std::wstring ElapsedText(unsigned long long ms) {
    const unsigned long long s = ms / 1000;
    if (s < 60) return std::to_wstring(s) + L" 秒";
    return std::to_wstring(s / 60) + L" 分 " + std::to_wstring(s % 60) + L" 秒";
}

int ProgressPosition(const std::vector<int>& finished, size_t running, unsigned long long runningMs) {
    int pos = 0;
    for (int f : finished) pos += f * kProgressSegment;
    if (running >= finished.size()) return pos;
    // 12 seconds bring it to 63 % of the segment, 24 to 86 %; 98 % is the cap.
    const double t = static_cast<double>(runningMs) / 12000.0;
    const int fill = static_cast<int>((1.0 - std::exp(-t)) * kProgressSegment);
    return pos + std::min(kProgressSegment - 20, std::max(0, fill));
}

std::wstring ProgressText(const std::vector<int>& finished, size_t running, unsigned long long runningMs,
                          bool runningSilent, bool stopRequested, const std::wstring& runningName,
                          unsigned tick) {
    int done = 0;
    for (int f : finished) done += f;
    const size_t total = finished.size();
    if (total == 0) return {};
    if (running >= total) {
        return stopRequested ? FormatW(L"⏹ 正在停止：已完成 %d / %zu 项", done, total)
                             : FormatW(L"已完成 %d / %zu 项，准备下一项…", done, total);
    }
    static const wchar_t* const kSpinner = L"◐◓◑◒";
    std::wstring text = FormatW(L"%lc 正在%s卸载 %zu / %zu：%s", static_cast<wint_t>(kSpinner[tick % 4]),
                                runningSilent ? L"静默" : L"", running + 1, total, runningName.c_str());
    if (runningSilent) text += L"（不显示卸载界面，请稍候）";
    // A line that counts from the first tenth of a second only says "slow".
    if (runningMs >= 3000) text += L"　已用 " + ElapsedText(runningMs);
    return text;
}

Summary Run(std::vector<Target> targets, RunState& run, const Platform& pf, DWORD gapMs) {
    Summary s;
    s.total = targets.size();
    for (size_t i = 0; i < targets.size(); ++i) {
        const Target& t = targets[i];
        if (run.CancelRequested()) {
            ++s.cancelled;
            run.Finish(i, Outcome::Cancelled, L"已跳过（已停止）");
            continue;
        }
        run.Begin(i);
        const Verdict v = RunOne(t, pf);
        switch (v.outcome) {
            case Outcome::Success:
            case Outcome::RebootRequired:
                s.freedBytes += t.entry.sizeBytes;
                if (v.outcome == Outcome::Success) ++s.success; else ++s.reboot;
                break;
            case Outcome::Cancelled:     ++s.cancelled; break;
            case Outcome::Failed:        ++s.failed; break;
            case Outcome::NotCompleted:  ++s.notCompleted; break;
        }
        MS_LOG_INFO(L"Uninstall %ls: %ls", t.entry.name.c_str(), v.text.c_str());
        run.Finish(i, v.outcome, v.text);
        // Give the shell a moment before the next uninstaller starts.
        if (i + 1 < targets.size() && !run.CancelRequested()) Sleep(gapMs);
    }
    run.Complete(s);
    return s;
}

} // namespace SoftwareUninstall
} // namespace minisys
