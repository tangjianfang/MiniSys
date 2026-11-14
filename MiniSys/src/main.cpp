#include "MainWindow.h"
#include "core/AiCache.h"
#include "core/AiDelete.h"
#include "core/AppScanner.h"
#include "core/Cli.h"
#include "core/FolderTreeScanner.h"
#include "core/JunkScanner.h"
#include "core/LargeFileScanner.h"
#include "core/Scope.h"
#include "core/SessionService.h"
#include "core/TabId.h"
#include "core/VolumeIndex.h"
#include "platform/CrashDump.h"
#include "platform/Privilege.h"
#include "util/Logger.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"
#include "res/version.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

// v2.26+: the headless CLI (see core/Cli.h for the surface).
//   scan / search / delete / status / help   (+ legacy -ai-scan/-ai-delete)
// Everything prints to the parent console when one exists and always leaves
// the machine-readable trail in the AI cache / report files
// (%LOCALAPPDATA%\MiniSys\ai — contract: docs/AI-INTERFACE.md).

// The exe is a GUI-subsystem binary — stdio is not bound by default.
//   * launched with REDIRECTED stdout/stderr (pipe/file — how AI agents
//     and scripts capture output): bind CRT to the inherited handles and
//     emit UTF-8 (matches the AI cache files' encoding);
//   * launched from an interactive console: attach to the parent's console
//     and use wide text so Chinese renders correctly.
void AttachToParentConsole() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    bool redirected = h != nullptr && h != INVALID_HANDLE_VALUE &&
                      GetFileType(h) != FILE_TYPE_UNKNOWN;
    if (redirected) {
        _setmode(_fileno(stdout), _O_U8TEXT);
        _setmode(_fileno(stderr), _O_U8TEXT);
        return;
    }
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
    _setmode(_fileno(stdout), _O_U16TEXT);
    _setmode(_fileno(stderr), _O_U16TEXT);
}

// Headless modes write files the GUI also writes (results caches, the AI
// cache, history.jsonl) — refuse to race a live GUI instance. `scan
// -takeover` (and the GUI's own -takeover) asks a running instance to close
// first and waits up to 10 s for it.
bool GuiInstanceRunning() {
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\MiniSys.SingleInstance");
    bool running = single && GetLastError() == ERROR_ALREADY_EXISTS;
    if (single) CloseHandle(single);
    return running;
}

bool TakeoverGuiInstance() {
    RegisterWindowMessageW(L"MiniSys.Takeover");
    HWND existing = FindWindowW(L"MiniSysMainWnd", nullptr);
    if (!existing) return !GuiInstanceRunning();
    for (int i = 0; i < 50; ++i) {
        PostMessageW(existing, WM_CLOSE, 0, 0);
        Sleep(200);
        if (!GuiInstanceRunning()) return true;
        existing = FindWindowW(L"MiniSysMainWnd", nullptr);
        if (!existing) {
            // process gone; give the OS a moment to release the mutex
            for (int k = 0; k < 25; ++k) {
                if (!GuiInstanceRunning()) return true;
                Sleep(200);
            }
            return false;
        }
    }
    return false;
}

std::unique_ptr<minisys::Scanner> MakeScannerFor(minisys::TabId tab) {
    switch (tab) {
        case minisys::TabId::Junk:       return std::make_unique<minisys::JunkScanner>();
        case minisys::TabId::LargeFiles: return std::make_unique<minisys::LargeFileScanner>();
        case minisys::TabId::Apps:       return std::make_unique<minisys::AppScanner>();
        case minisys::TabId::FolderTree: return std::make_unique<minisys::FolderTreeScanner>();
        default:                         return nullptr;
    }
}

const wchar_t* TabLabel(minisys::TabId tab) {
    switch (tab) {
        case minisys::TabId::Junk:       return L"垃圾清理";
        case minisys::TabId::LargeFiles: return L"大文件/去重";
        case minisys::TabId::Apps:       return L"应用迁移";
        case minisys::TabId::FolderTree: return L"文件夹分析";
        default:                         return L"?";
    }
}

// Run ONE scan tab on the SessionService worker and wait (≤60 min).
int RunOneScanTab(minisys::SessionService& svc, minisys::TabId tab) {
    using clock = std::chrono::steady_clock;
    auto t0 = clock::now();
    auto scanner = MakeScannerFor(tab);
    if (!scanner) return 0;
    if (!svc.StartScan(tab, std::move(scanner))) {
        fwprintf(stderr, L"[scan] worker 忙，无法开始 %s。\n", TabLabel(tab));
        return 5;
    }
    while (svc.IsBusy()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (std::chrono::duration_cast<std::chrono::minutes>(
                clock::now() - t0).count() > 60) {
            svc.CancelScan();
            fwprintf(stderr, L"[scan] %s 超时（60 分钟），已取消。\n", TabLabel(tab));
            return 5;
        }
    }
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  clock::now() - t0).count();
    wprintf(L"[scan] %-10s %6zu 项  (%lld ms)\n", TabLabel(tab),
            svc.Results(tab).size(), static_cast<long long>(ms));
    return 0;
}

int CmdScan(const minisys::cli::Command& c) {
    if (GuiInstanceRunning()) {
        if (c.takeover && TakeoverGuiInstance()) {
            wprintf(L"[scan] 已接管（旧实例已关闭）。\n");
        } else {
            fwprintf(stderr, L"[scan] GUI 实例正在运行，请先关闭它（或加 -takeover）。\n");
            return 3;
        }
    }
    auto& svc = minisys::SessionService::Instance();
    svc.SetWindow(nullptr);
    int rc = 0;
    int tab = -1;
    if (minisys::cli::TryTabFromName(c.tab, tab)) {
        rc = RunOneScanTab(svc, static_cast<minisys::TabId>(tab));
    } else {
        const minisys::TabId kAll[] = { minisys::TabId::Junk,
                                        minisys::TabId::LargeFiles,
                                        minisys::TabId::Apps,
                                        minisys::TabId::FolderTree };
        for (auto t : kAll) {
            rc = RunOneScanTab(svc, t);
            if (rc != 0) break;
        }
    }
    svc.Shutdown();
    if (rc == 0) {
        wprintf(L"[scan] 完成。AI 缓存: %s\n",
                minisys::AiCache::Dir().wstring().c_str());
    }
    return rc;
}

int CmdSearch(const minisys::cli::Command& c) {
    if (GuiInstanceRunning()) {
        if (c.takeover && TakeoverGuiInstance()) {
            wprintf(L"[search] 已接管（旧实例已关闭）。\n");
        } else {
            fwprintf(stderr, L"[search] GUI 实例正在运行，请先关闭它（或加 -takeover）。\n");
            return 3;
        }
    }
    auto& svc = minisys::SessionService::Instance();
    svc.SetWindow(nullptr);
    using clock = std::chrono::steady_clock;

    // The search tab needs the volume index — build it when absent/invalid
    // (Scope-aware; typically loads from the on-disk index cache in seconds).
    if (!minisys::VolumeIndex::AnyValid()) {
        MS_LOG_INFO(L"CLI search: building index first");
        wprintf(L"[search] 索引未就绪，先构建（仅首次较慢）…\n");
        auto t0 = clock::now();
        if (!svc.BuildIndexAsync()) {
            fwprintf(stderr, L"[search] worker 忙，无法构建索引。\n");
            return 5;
        }
        while (svc.IsBusy()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (std::chrono::duration_cast<std::chrono::minutes>(
                    clock::now() - t0).count() > 30) {
                svc.CancelScan();
                fwprintf(stderr, L"[search] 索引构建超时（30 分钟），已取消。\n");
                return 5;
            }
        }
        if (!minisys::VolumeIndex::AnyValid()) {
            fwprintf(stderr, L"[search] 索引不可用（磁盘不支持或被取消）。\n");
            return 5;
        }
    }
    if (!svc.SearchAsync(c.query, c.matchPath)) {
        fwprintf(stderr, L"[search] worker 忙。\n");
        return 5;
    }
    while (svc.IsBusy()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    size_t hits = svc.Results(minisys::TabId::Search).size();
    svc.Shutdown();
    wprintf(L"[search] 查询“%s”命中 %zu 项（索引共 %zu 项）→ results-search.jsonl\n",
            c.query.c_str(), hits, minisys::VolumeIndex::TotalEntries());
    return 0;
}

int CmdDelete(const minisys::cli::Command& c) {
    std::wstring summary;
    int rc = minisys::AiDelete::Run(std::filesystem::path(c.deleteFile),
                                    c.dryRun, summary);
    wprintf(L"%s\n", summary.c_str());
    if (rc != 0) fwprintf(stderr, L"[delete] 退出码 %d\n", rc);
    return rc;
}

int CmdStatus() {
    minisys::DiskSpace ds{};
    std::wstring diskLine;
    if (minisys::QueryDiskSpace(minisys::SystemDriveRoot(), ds)) {
        diskLine = minisys::FormatW(L"系统盘 %s 可用 %s / 共 %s",
                                    minisys::SystemDriveRoot().c_str(),
                                    minisys::FormatSize(ds.freeBytes).c_str(),
                                    minisys::FormatSize(ds.totalBytes).c_str());
    }
    wprintf(L"MiniSys %s\n%s\n%s\n%s",
            MINISYS_VERSION_TITLE, minisys::AiCache::StatusText().c_str(),
            diskLine.c_str(), L"\n提示: scan / search / delete 详见 MiniSys.exe help\n");
    return 0;
}

// The headless entry: returns the process exit code, or -1 to fall through
// to the GUI (no CLI command given).
int RunCli(const minisys::cli::Command& c) {
    using minisys::cli::Action;
    switch (c.action) {
        case Action::Scan:   return CmdScan(c);
        case Action::Search: return CmdSearch(c);
        case Action::Delete: return CmdDelete(c);
        case Action::Status: return CmdStatus();
        case Action::Help:   wprintf(L"%s\n", minisys::cli::Usage().c_str());
                             return 0;
        case Action::Gui:    break;
    }
    return -1;   // caller launches the window
}

std::vector<std::wstring> ArgvWithoutProgram() {
    std::vector<std::wstring> out;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return out;
    for (int i = 1; i < argc; ++i) out.push_back(argv[i]);
    LocalFree(argv);
    return out;
}

} // namespace

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    // v2.27: CLI first — scan / search / delete / status / help run headless
    // before anything GUI-related; no arguments launches the window.
    {
        auto cmd = minisys::cli::Parse(ArgvWithoutProgram());
        if (cmd.action != minisys::cli::Action::Gui) {
            AttachToParentConsole();
            HRESULT hrCom = CoInitializeEx(nullptr,
                COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            minisys::InstallCrashHandler();
            minisys::Logger::Instance();
            MS_LOG_INFO(L"MiniSys CLI: action=%d tab='%s' query='%s' delete='%s' dryRun=%d",
                        static_cast<int>(cmd.action), cmd.tab.c_str(),
                        cmd.query.c_str(), cmd.deleteFile.c_str(),
                        cmd.dryRun ? 1 : 0);
            int rc = RunCli(cmd);
            if (rc >= 0) {
                if (SUCCEEDED(hrCom)) CoUninitialize();
                return rc;
            }
            if (SUCCEEDED(hrCom)) CoUninitialize();
            // (unreachable — RunCli returns -1 only for Gui)
        }
    }

    // REVIEW P2 (08-F13): single instance — two elevated copies racing the
    // quarantine area and the history file is a real foot-gun.
    // v2.16c (user directive): launching with `-takeover` closes the OLD
    // instance (gracefully — settings save, worker joins) and this one
    // takes over, so every build rotation replaces the running copy.
    bool takeover = lpCmdLine && wcsstr(lpCmdLine, L"-takeover") != nullptr;
    // v2.25: `-selftest` must never "surface the running copy and exit 0"
    // (a false PASS) — it takes its own mutex and skips the single-instance
    // hand-off entirely, so it can run next to a live MiniSys.
    bool selfTest = lpCmdLine && wcsstr(lpCmdLine, L"-selftest") != nullptr;
    HANDLE single = CreateMutexW(nullptr, TRUE,
        selfTest ? L"Local\\MiniSys.SelfTest" : L"Local\\MiniSys.SingleInstance");
    if (!selfTest && single && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"MiniSysMainWnd", nullptr);
        if (takeover && existing) {
            // Ask the old instance to close itself; both are elevated, so
            // the message goes through. Give it up to 10 s (a walk-index
            // save tail can be slow), then fall through to just surfacing.
            RegisterWindowMessageW(L"MiniSys.Takeover");
            for (int i = 0; i < 50; ++i) {
                PostMessageW(existing, WM_CLOSE, 0, 0);
                Sleep(200);
                if (WaitForSingleObject(single, 0) == WAIT_OBJECT_0) break;
                existing = FindWindowW(L"MiniSysMainWnd", nullptr);
                if (!existing) {
                    // Process gone — retry the mutex acquisition once the
                    // OS releases it (abandon detection is immediate on
                    // Local\ handles).
                    for (int k = 0; k < 25; ++k) {
                        CloseHandle(single);
                        single = CreateMutexW(nullptr, TRUE,
                                              L"Local\\MiniSys.SingleInstance");
                        if (single && GetLastError() != ERROR_ALREADY_EXISTS) {
                            goto have_mutex;
                        }
                        Sleep(200);
                    }
                    break;
                }
            }
            if (WaitForSingleObject(single, 0) != WAIT_OBJECT_0) {
                // Old instance refused/died holding the mutex — surface it.
                if (existing) {
                    ShowWindow(existing, SW_RESTORE);
                    SetForegroundWindow(existing);
                }
                return 0;
            }
        } else {
            if (existing) {
                ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            return 0;
        }
    }
have_mutex:;

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SetProcessDPIAware();
    minisys::InstallCrashHandler();
    minisys::Logger::Instance(); // ensure log file open
    MS_LOG_INFO(L"MiniSys starting; elevated=%d", minisys::IsElevated());
    minisys::EnablePrivilege(SE_CREATE_SYMBOLIC_LINK_NAME);
    minisys::EnablePrivilege(SE_BACKUP_NAME);
    minisys::EnablePrivilege(SE_RESTORE_NAME);

    minisys::MainWindow win;
    if (!win.Create(hInst, nCmdShow)) {
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return 1;
    }
    int rc = win.RunMessageLoop();
    if (SUCCEEDED(hrCom)) CoUninitialize();
    return rc;
}
