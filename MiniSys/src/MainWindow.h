#pragma once
#include "core/TabId.h"
#include "core/Settings.h"
#include "core/SoftwareUninstall.h"   // v2.31: Target (the uninstall confirmation)
#include "ui/UiHandles.h"
#include "ui/Presenters.h"

#include <windows.h>
#include <commctrl.h>
#include <memory>
#include <string>

namespace minisys {

class SoftwarePresenter;

// Main window shell: owns the controls, routes messages to the active
// TabPresenter and delegates scanning/execution to SessionService.
// Tab-specific behaviour lives in ui/Presenters.cpp (M0 refactor).
class MainWindow {
public:
    bool Create(HINSTANCE hInst, int nCmdShow);
    int  RunMessageLoop();

private:
    static LRESULT CALLBACK StaticWndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT WndProc(UINT msg, WPARAM wp, LPARAM lp);

    // REVIEW P0-5 (04-R1 stopgap): one place toggles every action control
    // for the current task state — the old per-handler EnableWindow calls
    // left sort buttons / column clicks / tab switches live while the
    // worker mutated the results vector.
    enum class TaskMode { None, Scanning, Indexing, Executing, Exporting, Uninstalling };
    void SetTaskBusy(TaskMode mode);
    void RunSearch();   // REVIEW-UI P1: worker-side search dispatch

    void OnCreate();
    void OnSize();
    void OnTabChanged();
    void OnScan();
    void OnScanDone();
    void OnExecute();
    void OnPlanDone();
    void OnEmptyQuarantine();
    void OnAbout();
    void OnOpenLocation();
    void OnChooseTarget();
    void OnChooseDrives();                    // v2.25: 扫描盘 picker menu
    void RefreshInfoCard();                   // v2.26: re-compose the info strip + relayout
    // v2.26: which drives the tab's LAST scan used, so the info strip can say
    // so and warn when the 扫描盘 has changed since. Unknown after a restart
    // (cached results carry no scope) — then nothing is claimed.
    struct ScanScope { bool known = false; std::wstring drives; };
    ScanScope scanScope_[static_cast<size_t>(TabId::Count)];
    void UpdateDrivesButton();                // v2.25: caption follows the selection
    bool DrivePickerVisible() const;          // v2.25: 大文件 / 应用迁移 / 文件夹分析
    void UpdateStatusBar();
    void UpdateExecButton();                  // REVIEW P0-6: live count/size
    void ShowHint(const std::wstring& text);   // non-modal hint in the info label

    // REVIEW P2 additions.
    void LoadSettings();
    void SaveSettings();
    void OnSelectAll();                        // Ctrl+A
    void OnPreviewExecution();                 // dry-run GuardRails (08-F7)
    void OnExcludeSelected();                  // "永不清理此文件夹" (08-F9)
    void OnListContextMenu();                  // list right-click menu
    void UpdateSearchStatus();                 // v2.3: search result count

    TabId CurrentTab() const;
    TabPresenter* ActivePresenter() const;

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    UiHandles h_{};
    std::unique_ptr<TabPresenter>
        presenters_[static_cast<size_t>(TabId::Count)];

    // Migration target dir (for Apps tab)
    std::wstring migrateTargetRoot_; // e.g. D:\MigratedApps
    bool useSymlink_ = false;
    TaskMode taskMode_ = TaskMode::None;
    Settings settings_;                       // REVIEW P2: persisted state
    std::wstring tabInfoText_;                // REVIEW-UI P1 (L-3): static per-tab description
    bool progDeterminate_ = false;            // v2.5 (L-13): bar mode flag
    bool scanIconIsStop_ = false;             // v2.5 (L-22): cancel-state icon
    int  idleCountdown_ = 0;                  // v2.10 (X-10): rescan grace
    DWORD idleArmInput_ = 0;                  // v2.10 (X-10): cancel on input
    bool tourMode_ = false;                   // v2.13c: -tour visual-review walk
    bool selfTest_ = false;                   // v2.25: -selftest (no writes, no index)
    int  selfTestExit_ = 0;                   // v2.25: process exit code in that mode
    void RunSelfTest();                       // v2.25: non-visual layout audit walk
    std::wstring probeQuery_;                 // v2.16b: -probe <q> self-test
    int  probeStage_ = 0;                     // 0=wait index,1=wait search
    ULONGLONG lastIdleMaintTick_ = 0;         // B-3: idle-maintenance cooldown
    void OnIdleCheck();                       // v2.5: idle background rescan
    std::wstring ComposeScanTimeLine() const; // v2.5: "上次扫描: …" per tab
    void OnQuickFilterMenu();                 // v2.6: search filter presets
    void OnVerifyList(bool manual);           // v2.7: drop hand-deleted rows
    void OnVerifyDone(TabId tab);             // v2.8/R-4: per-tab verify results
    void OnPreviewDone();                     // v2.8: worker preview report
    void OnCommandPalette();                  // v2.10: Ctrl+K command palette
    void OnSettings();                        // v2.25: scan-scope settings dialog

    // v2.29: the 软件清单 page (read-only). `index` is a row into
    // SoftwarePresenter::CategoryMenu(); -1 = all categories.
    SoftwarePresenter* Software() const;
    void OnSoftwareCategoryMenu();            // "分类 ▾"
    void OnSoftwareContextMenu();             // list right-click: 归类为 ▸ …
    void OnSoftwareDashboardClick();          // a KPI tile / category bar
    void OnSoftwarePickCategory(int index, bool assignToRow);
    void OnSoftwareCustomCategory();          // 自定义分类…
    void OnSoftwareOpenDir();                 // 打开安装目录
    void OnSoftwareExportJson();              // 导出清单 JSON…
    void OnSoftwareExportHtml();              // 导出报表 HTML…
    void OnSoftwareCompare();                 // 迁移对比… (worker, live scan)
    void OnExportDone();                      // WM_APP_EXPORT_DONE
    // v2.30: 卸载 (selected rows, else the filtered view) and 软件详情.
    void OnSoftwareUninstall();
    void OnSoftwareDetail();
    void OnUninstallDone();                   // WM_APP_UNINSTALL_DONE
    // v2.31: the confirmation itself, and what happens when 卸载 is clicked on
    // a list with no commands behind it (one restored from an earlier session):
    // the machine is read again and the confirmation opens for the rows that
    // were picked — (match key, version) — once that scan is done.
    void OpenUninstallDialog(std::vector<SoftwareUninstall::Target> targets);
    void ContinueUninstallAfterScan();
    std::vector<std::pair<std::wstring, std::wstring>> swPendingUninstall_;

    TabId prevTab_ = TabId::Junk;             // v2.29: for the search-box swap
    // The search tab's query while the 软件清单 filter occupies the edit box.
    std::wstring searchBoxText_;
    // Which of the two category menus was opened last: the picker filters the
    // list, the right-click 归类为 submenu re-labels the clicked row.
    bool swMenuAssigns_ = false;
    std::wstring swAssignKey_;                // match key of that row
    // The export job's result: the worker writes, WM_APP_EXPORT_DONE reads.
    struct ExportResult {
        bool ok = false;
        std::wstring path;
        std::wstring error;
        std::wstring summary;
    };
    ExportResult exportResult_;
};

} // namespace minisys
