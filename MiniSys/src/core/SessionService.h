#pragma once
#include "core/TabId.h"
#include "core/Scanner.h"
#include "core/Operation.h"
#include "core/PlanBuilder.h"

#include <windows.h>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace minisys {

// Owns the background machinery (M0: scan thread; M1: one serial worker for
// scan / plan execution / quarantine maintenance). The UI interacts
// exclusively via StartScan / ExecutePlan / PostMessage — the service never
// touches controls.
//
// Execution invariant (DESIGN-v2 §3): every Operation is constructed only
// behind PlanBuilder + GuardRails; the UI never builds operations itself.
class SessionService {
public:
    static SessionService& Instance();

    // Window receiving WM_APP_SCAN_* / WM_APP_OP_* messages.
    // nullptr (tests) disables posting.
    void SetWindow(HWND hwnd) { hwnd_ = hwnd; }

    enum class TaskKind { None = 0, Scanning = 1, Executing = 2, Searching = 3,
                          Verifying = 4, Previewing = 5, FolderExpand = 6,
                          Exporting = 7,   // v2.29: 软件清单 export / compare
                          Uninstalling = 8 };   // v2.30: the 软件清单 uninstall run

    bool IsBusy() const { return taskKind_.load() != 0; }
    bool IsScanning() const { return taskKind_.load() == static_cast<int>(TaskKind::Scanning); }
    bool IsSearching() const { return taskKind_.load() == static_cast<int>(TaskKind::Searching); }
    // r7 X-9: executing (plan/undo/empty-quarantine) is cancellable between
    // items — the UI offers the scan button as 取消 while a task runs.
    bool IsExecuting() const { return taskKind_.load() == static_cast<int>(TaskKind::Executing); }
    // r7 U-4: a lazy tree expansion can run for minutes; the UI offers the
    // same Cancel affordance (the worker checks cancelScan_ per child).
    bool IsExpanding() const { return taskKind_.load() == static_cast<int>(TaskKind::FolderExpand); }
    // B-3 (review-03): idle maintenance runs as Verifying — the UI needs to
    // tell it apart so a returning user can cancel it (never their scans).
    bool IsVerifying() const { return taskKind_.load() == static_cast<int>(TaskKind::Verifying); }
    // v2.29: a 软件清单 export / migration compare is running (a live scan
    // takes seconds) — not cancellable, but browsing stays free.
    bool IsExporting() const { return taskKind_.load() == static_cast<int>(TaskKind::Exporting); }
    // v2.30: an uninstall run is in progress; its modal dialog owns the
    // outcome, so no scan may start until it is over.
    bool IsUninstalling() const { return taskKind_.load() == static_cast<int>(TaskKind::Uninstalling); }
    void CancelScan() { cancelScan_.store(true); }

    // v2.24 (r7 X-5): the tab a finished scan was STARTED for —
    // OnScanDone must compose the completion info for THAT tab, not for
    // whatever tab the user switched to during a 20 s scan (v2.23 wrote
    // the junk dashboard onto the large-files page, including a bogus
    // "系统状况良好" for a page that never scanned).
    TabId LastScanTab() const {
        int t = lastScanTab_.load();
        return t < 0 ? TabId::Junk : static_cast<TabId>(t);
    }
    // v2.24 (r7-08 T3): the last scan ended cancelled or with an exception
    // — its (partial) results must not be reported as "扫描完成/状况良好".
    bool LastScanIncomplete() const { return lastScanIncomplete_.load(); }

    // review-04 R-4 fix (v2.10): monotonic task generation. Every DONE /
    // TASK_STARTED message carries the generation of the task that posted
    // it (in wParam); a message from an older task is stale — a new task
    // already started — and the UI must ignore it instead of unlocking the
    // action matrix underneath the running task.
    uint64_t CurrentTaskGen() const { return taskGen_.load(); }

    // ---- scanning --------------------------------------------------------
    // Returns false when another task is running.
    bool StartScan(TabId tab, std::unique_ptr<Scanner> scanner);

    // v2.3: build/refresh the shared volume index on the worker thread
    // (powers the instant-search tab). Posts WM_APP_SCAN_* like a scan.
    // v2.10: forceRebuild = true first marks the index stale — the button
    // must mean what it says even when the current index is "valid".
    // v2.11 (磁盘瘦身助手): indexes EVERY fixed drive.
    bool BuildIndexAsync(bool forceRebuild = false);

    // v2.11: idle-time maintenance on the single worker (no second scan
    // thread — that would reopen the races three review rounds closed):
    //  1) USN journal delta refresh for every volume's index (near-zero I/O)
    //  2) existence-verify each cached tab's rows THROUGH the index
    //     (zero disk I/O) and prune ghosts
    // The result: tabs open to fresh data without anyone re-running scans.
    // Completion posts WM_APP_VERIFY_DONE per pruned tab (gen-stamped).
    bool IdleMaintenanceAsync();

    // REVIEW-UI P1 (04-1/U-1): instant search runs ON THE WORKER — the
    // UI thread never touches the index containers. Cancels/queues behind
    // an in-flight search via CancelScan(); completion posts
    // WM_APP_SEARCH_DONE, results land in Results(TabId::Search).
    bool SearchAsync(const std::wstring& query, bool matchPath);
    // v2.23: lazy folder-tree expansion — enumerate `dir`'s subdirectories
    // (with parallel subtree sizes) on the worker; the result arrives as
    // WM_APP_TREE_CHILDREN with a heap TreeChildren* in LPARAM.
    struct TreeChildren {
        std::wstring parent;          // lowercased match key
        std::vector<ScanItem> items;  // category = parent's full path
    };
    bool FolderChildrenAsync(const std::wstring& dir);

    // v2.29: run `body` on the single worker as an Exporting task. The body
    // posts its own result (the caller knows what to deliver); an exception
    // inside it posts WM_APP_EXPORT_DONE so the UI never stays locked.
    // Returns false when another task is running.
    bool RunExportAsync(std::function<void()> body);

    // v2.30: run `body` on the single worker as an Uninstalling task. Same
    // contract as RunExportAsync (the body reports its own progress; the
    // completion message is WM_APP_UNINSTALL_DONE).
    bool RunUninstallAsync(std::function<void()> body);

    // ---- execution -------------------------------------------------------
    struct ExecuteReport {
        int succeeded = 0;
        int failed = 0;
        int skipped = 0;              // GuardRails denials
        // v2.25: legacy — RunPlan deletes permanently and reports into
        // freedBytes; quarantinedBytes stays for old history-side reports.
        unsigned long long quarantinedBytes = 0;
        unsigned long long freedBytes = 0;        // actually freed (permanent delete, recycle bin emptied, ...)
        std::wstring details;         // per-item failure/skip lines
    };

    enum class PlanStart { Started, Busy, PlanStale };

    // Execute a confirmed plan on the worker thread. Completion is posted as
    // WM_APP_OP_DONE; the report is then available via LastReport().
    PlanStart ExecutePlan(const CleanPlan& plan);

    // Permanently delete all quarantine roots and mark their records as
    // purged (async; the real space release step). Completion: WM_APP_OP_DONE.
    bool EmptyQuarantine();

    const ExecuteReport& LastReport() const;

    // "Quarantine: N items / X" computed from history (for the status bar).
    std::wstring QuarantineUsageText() const;

    // ---- results ---------------------------------------------------------
    // REVIEW P1-1 (04-R1): returns a COPY under a lock — the UI used to hold
    // a live reference to the worker-owned vector across message loops.
    std::vector<ScanItem> Results(TabId tab) const;
    // REVIEW-UI P1 (04-2): worker-side locked store (replaces the unlocked
    // MutableResults escape hatch that raced RunPlan).
    void StoreResults(TabId tab, std::vector<ScanItem> items);
    // v2.29: write a tab's current rows to its on-disk cache (after the UI
    // changed them in place — 软件清单's 归类).
    void PersistResults(TabId tab);

    // v2.5 cached results: when was this tab last scanned (FILETIME ticks),
    // and did the current list come from the on-disk cache? Per-tab — each
    // tab's staleness is judged separately. Execution safety does not depend
    // on freshness (planHash + per-item size/mtime re-verification).
    uint64_t LastScanAt(TabId tab) const;
    bool     ResultsFromCache(TabId tab) const;
    // Load a persisted result list from %LOCALAPPDATA%\MiniSys\cache (UI
    // startup convenience). Returns false when no usable cache exists.
    bool TryLoadCachedResults(TabId tab);
    // Stamp "this tab's data was produced at time T" (v2.9: the search tab
    // stamps on each completed query, not just scanners).
    void NoteScanTime(TabId tab);

    // Redirect the results-cache base directory (unit tests only).
    static void SetCacheDirForTesting(const std::filesystem::path& p);

    // Latest progress text (thread-safe read).
    std::wstring ProgressText() const;
    // v2.13c (V-R6): the UI resets the progress text on tab switches — a
    // finished search's "匹配 0 项(索引共…)" used to linger in pane 2 on
    // every other page.
    void SetProgressText(const std::wstring& text) { SetProgress(text); }
    // v2.14 (round-4 04 / R-3): gen-stamped WM_APP_TASK_STARTED — presenters
    // used to post it with wp=0, which the v2.10 generation gate dropped
    // (folder-tree quarantine / history undo ran with the matrix unlocked).
    void NotifyTaskStarted();

    // ---- undo ------------------------------------------------------------
    enum class UndoResult { Ok, NotReversible, DeleteType, Failed };
    UndoResult UndoRecord(const OpRecord& rec, std::wstring& errOut);

    // ---- v2.8 read-only helpers on the worker ------------------------------
    // Batch existence check for a tab's visible list ("deleted by hand in
    // Explorer"). Completion posts WM_APP_VERIFY_DONE with the tab in
    // LPARAM; the dead paths are then available via LastDeadPaths(tab).
    bool VerifyPathsAsync(TabId tab, std::vector<std::wstring> paths);
    // R-4 (round-4 04): results are per-tab — VERIFY_DONE carries the tab
    // in LPARAM; the UI reads that tab's list (a single shared slot was
    // overwritten by consecutive per-tab posts from idle maintenance).
    std::vector<std::wstring> LastDeadPaths(TabId tab) const;

    // GuardRails dry-run ("预览执行") over the checked rows. Completion posts
    // WM_APP_PREVIEW_DONE; the report is in LastPreview(). The canonical-
    // path resolution does real I/O per item — this used to freeze the UI.
    struct PreviewReport {
        int pass = 0;
        int denied = 0;
        std::wstring details;   // "⊘ title — reason" lines
    };
    bool PreviewAsync(TabId tab, std::vector<ScanItem> items,
                      std::vector<size_t> selected);
    const PreviewReport& LastPreview() const;

    // REVIEW P1-4 (04-R5 / 03-B10): batch undo on the worker thread — the
    // synchronous UI-thread version froze the window for the whole
    // (multi-GB) copy-back. Completion: WM_APP_OP_DONE, report in
    // LastReport(); per-record failures listed in details.
    bool UndoRecordsAsync(const std::vector<OpRecord>& records);

    // Cancels and joins any running task (call before the window goes away).
    void Shutdown();

private:
    SessionService();
    ~SessionService();
    SessionService(const SessionService&) = delete;
    SessionService& operator=(const SessionService&) = delete;

    bool StartTask(TaskKind kind, std::function<void()> body);
    void RunScan(TabId tab, std::shared_ptr<Scanner> scanner, HWND hwnd);
    void RunPlan(const CleanPlan plan, HWND hwnd);
    void RunEmptyQuarantine(HWND hwnd);
    void SaveResultsCache(TabId tab, bool allowEmpty = false);   // v2.5/v2.9
    void PublishAi(TabId tab);   // v2.26: mirror results to core/AiCache

    void SetProgress(const std::wstring& text);
    void Post(HWND hwnd, UINT msg, WPARAM wp = 0, LPARAM lp = 0);
    static std::wstring FormatCountSimple(size_t n);   // "1,234,567"

    HWND hwnd_ = nullptr;
    std::thread worker_;
    std::atomic<int> taskKind_{0};          // TaskKind
    std::atomic<uint64_t> taskGen_{0};      // R-4: stamps DONE messages
    std::atomic<bool> cancelScan_{false};
    std::atomic<int>  lastScanTab_{-1};     // X-5: origin tab of the finished scan
    std::atomic<bool> lastScanIncomplete_{false};   // T3: cancelled / threw
    // B-3 (review r6-03, P0): true while the idle-maintenance task runs
    // (minutes-long re-walk) — interactive tasks preempt it via
    // cancelScan_ so the 80 ms search retry converges in seconds.
    std::atomic<bool> maintenanceActive_{false};
    mutable std::mutex progressMu_;
    std::wstring progressText_;
    mutable std::mutex resultsMu_;          // REVIEW P1-1
    std::vector<std::vector<ScanItem>> results_;   // indexed by TabId
    // v2.5 cache metadata (guarded by resultsMu_ alongside results_).
    uint64_t scanAt_[static_cast<size_t>(TabId::Count)] = {};
    bool     fromCache_[static_cast<size_t>(TabId::Count)] = {};

    // v2.5 (U-5): quarantine usage text is recomputed only when the
    // operation log generation changes, not on every progress tick.
    mutable std::mutex qCacheMu_;
    mutable uint64_t    qCacheGen_ = 0;
    mutable std::wstring qCacheText_;

    mutable std::mutex reportMu_;
    ExecuteReport lastReport_;

    // v2.8 verify / preview results (worker writes, UI reads on DONE).
    mutable std::mutex verifyMu_;
    std::map<int, std::vector<std::wstring>> lastDeadByTab_;   // R-4
    mutable std::mutex previewMu_;
    PreviewReport lastPreview_;
};

} // namespace minisys
