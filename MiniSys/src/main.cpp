#include "MainWindow.h"
#include "core/AiCache.h"
#include "core/AiDelete.h"
#include "core/AppScanner.h"
#include "core/FolderTreeScanner.h"
#include "core/JunkScanner.h"
#include "core/LargeFileScanner.h"
#include "core/SessionService.h"
#include "core/TabId.h"
#include "platform/CrashDump.h"
#include "platform/Privilege.h"
#include "util/Logger.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <chrono>
#include <memory>
#include <string>
#include <thread>

namespace {

// v2.26 (user request): headless AI-middleware modes.
//   MiniSys.exe -ai-scan
//       Run every scan tab (junk → large files → apps → folder tree) with
//       no UI and exit; results land in the AI text cache
//       (%LOCALAPPDATA%\MiniSys\ai\results-*.jsonl) — see core/AiCache.h.
//   MiniSys.exe -ai-delete <request-file> [-dry-run]
//       Permanently delete the paths listed in the request file, through
//       the full safety-gate chain (cache membership, protected paths,
//       reparse, size/mtime re-verify, duplicate-group hold-back). Verdict
//       per path: ai\ai-delete-report.jsonl. Contract: docs/AI-INTERFACE.md.
struct HeadlessArgs {
    bool aiScan = false;
    std::wstring aiDeleteFile;
    bool dryRun = false;
};

HeadlessArgs ParseHeadlessArgs() {
    HeadlessArgs a;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return a;
    for (int i = 0; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"-ai-scan") == 0) {
            a.aiScan = true;
        } else if (_wcsicmp(argv[i], L"-ai-delete") == 0 && i + 1 < argc) {
            a.aiDeleteFile = argv[++i];
        } else if (_wcsicmp(argv[i], L"-dry-run") == 0) {
            a.dryRun = true;
        }
    }
    LocalFree(argv);
    return a;
}

// If launched FROM a terminal, show our progress there (the exe is a
// GUI-subsystem binary; without this the console shows nothing).
void AttachToParentConsole() {
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* out = nullptr;
    freopen_s(&out, "CONOUT$", "w", stdout);
    freopen_s(&out, "CONOUT$", "w", stderr);
}

// Both headless modes write files the GUI also writes (results caches, the
// AI cache, history.jsonl) — refuse to race a live GUI instance.
bool GuiInstanceRunning() {
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\MiniSys.SingleInstance");
    bool running = single && GetLastError() == ERROR_ALREADY_EXISTS;
    if (single) CloseHandle(single);
    return running;
}

int RunAiScan() {
    if (GuiInstanceRunning()) {
        fwprintf(stderr, L"[ai-scan] GUI 实例正在运行，请先关闭它（或用 -takeover）。\n");
        return 3;
    }
    auto& svc = minisys::SessionService::Instance();
    svc.SetWindow(nullptr);

    struct Step { minisys::TabId tab; const wchar_t* name;
                  std::unique_ptr<minisys::Scanner> (*make)(); };
    const Step steps[] = {
        { minisys::TabId::Junk,       L"垃圾清理", []() -> std::unique_ptr<minisys::Scanner> {
              return std::make_unique<minisys::JunkScanner>(); } },
        { minisys::TabId::LargeFiles, L"大文件/去重", []() -> std::unique_ptr<minisys::Scanner> {
              return std::make_unique<minisys::LargeFileScanner>(); } },
        { minisys::TabId::Apps,       L"应用迁移", []() -> std::unique_ptr<minisys::Scanner> {
              return std::make_unique<minisys::AppScanner>(); } },
        { minisys::TabId::FolderTree, L"文件夹分析", []() -> std::unique_ptr<minisys::Scanner> {
              return std::make_unique<minisys::FolderTreeScanner>(); } },
    };

    using clock = std::chrono::steady_clock;
    for (const auto& s : steps) {
        auto t0 = clock::now();
        if (!svc.StartScan(s.tab, s.make())) {
            fwprintf(stderr, L"[ai-scan] worker 忙，无法开始 %s。\n", s.name);
            return 5;
        }
        // Wait for the serial worker to drain (timeout: 60 min per tab).
        while (svc.IsBusy()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (std::chrono::duration_cast<std::chrono::minutes>(
                    clock::now() - t0).count() > 60) {
                svc.CancelScan();
                fwprintf(stderr, L"[ai-scan] %s 超时（60 分钟），已取消。\n", s.name);
                return 5;
            }
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      clock::now() - t0).count();
        size_t n = svc.Results(s.tab).size();
        wprintf(L"[ai-scan] %-10s %6zu 项  (%lld ms)\n", s.name, n,
                static_cast<long long>(ms));
    }
    svc.Shutdown();
    wprintf(L"[ai-scan] 完成。AI 缓存: %s\n",
            minisys::AiCache::Dir().wstring().c_str());
    return 0;
}

int RunAiDelete(const std::wstring& file, bool dryRun) {
    std::wstring summary;
    int rc = minisys::AiDelete::Run(std::filesystem::path(file), dryRun, summary);
    wprintf(L"%s\n", summary.c_str());
    if (rc != 0) fwprintf(stderr, L"[ai-delete] 退出码 %d\n", rc);
    return rc;
}

} // namespace

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    // v2.26: headless AI-middleware modes run before anything GUI-related.
    {
        auto a = ParseHeadlessArgs();
        if (a.aiScan || !a.aiDeleteFile.empty()) {
            AttachToParentConsole();
            HRESULT hrCom = CoInitializeEx(nullptr,
                COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            minisys::InstallCrashHandler();
            minisys::Logger::Instance();
            MS_LOG_INFO(L"MiniSys headless: aiScan=%d aiDelete='%s' dryRun=%d",
                        a.aiScan ? 1 : 0, a.aiDeleteFile.c_str(),
                        a.dryRun ? 1 : 0);
            int rc = a.aiScan ? RunAiScan()
                              : RunAiDelete(a.aiDeleteFile, a.dryRun);
            if (SUCCEEDED(hrCom)) CoUninitialize();
            return rc;
        }
    }

    // REVIEW P2 (08-F13): single instance — two elevated copies racing the
    // quarantine area and the history file is a real foot-gun.
    // v2.16c (user directive): launching with `-takeover` closes the OLD
    // instance (gracefully — settings save, worker joins) and this one
    // takes over, so every build rotation replaces the running copy.
    bool takeover = lpCmdLine && wcsstr(lpCmdLine, L"-takeover") != nullptr;
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\MiniSys.SingleInstance");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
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
