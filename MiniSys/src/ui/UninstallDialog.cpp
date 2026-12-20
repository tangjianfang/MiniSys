// v2.30: the 卸载 dialog of the 软件清单 page. Same construction as
// SettingsDialog (runtime-built WS_POPUPWINDOW, owner disabled, a hand-rolled
// modal pump); the worker's progress arrives through RunState, drained by a
// timer so the UI thread never blocks on a running uninstaller.
#include "ui/UninstallDialog.h"

#include "core/SoftwareInventory.h"
#include "ui/Layout.h"
#include "util/StringUtils.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>

#include <algorithm>
#include <memory>

namespace minisys {
namespace uninstall_dlg {
namespace {

constexpr wchar_t kClass[] = L"MiniSysUninstallDlg";
constexpr UINT_PTR kTimer = 1;

// Control ids — never 1 (IDOK) or 2 (IDCANCEL): round-4 R-1, a control that
// shares an id with a common button self-destructs on its first notification.
constexpr int kIdList    = 1001;
constexpr int kIdDetail  = 1002;
constexpr int kIdSilent  = 1003;
constexpr int kIdSummary = 1004;
constexpr int kIdProg    = 1005;
constexpr int kIdLog     = 1006;
constexpr int kIdGo      = 1010;
constexpr int kIdClose   = 1011;
constexpr int kIdRescan  = 1012;

constexpr int kColStatus = 3;        // the list's last column: 参考, then 结果

enum class Phase { Confirm, Running, Done };

constexpr int kStateUnstarted = -3;  // not ticked
constexpr int kStateQueued    = -2;
constexpr int kStateRunning   = -1;

struct DlgState {
    std::vector<SoftwareUninstall::Target> targets;
    Starter start;
    Result result;
    // Shared with the worker: it outlives the dialog if the process is told
    // to quit while an uninstaller is still running.
    std::shared_ptr<SoftwareUninstall::RunState> run =
        std::make_shared<SoftwareUninstall::RunState>();

    Phase phase = Phase::Confirm;
    bool silent = false;
    bool closeWhenDone = false;
    // True while the list is being filled: every row's checkbox changes the
    // item state, and answering each of those with a summary over all rows
    // made opening the dialog quadratic (428 rows: half a minute of silence).
    bool filling = false;
    std::vector<int> rowState;        // one per list row
    std::vector<int> runRow;          // run item index → list row
    std::vector<int> runProgress;     // run item index → 1 once finished
    std::vector<int> runSilent;       // run item index → 1 when its plan is silent
    size_t running = static_cast<size_t>(-1);   // the run item being uninstalled
    ULONGLONG runningSince = 0;                  // GetTickCount64() when it began
    unsigned tick = 0;                           // turns the spinner
    SoftwareUninstall::Summary summary;

    HWND list = nullptr;
    HWND detail = nullptr;
    HWND silentChk = nullptr;
    HWND summaryLbl = nullptr;
    HWND prog = nullptr;
    HWND log = nullptr;
    HWND btnGo = nullptr;
    HWND btnCancel = nullptr;
    HWND btnClose = nullptr;
    HWND btnRescan = nullptr;
};

DlgState* State(HWND h) {
    return reinterpret_cast<DlgState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
}

bool Tickable(const SoftwareUninstall::Target& t) {
    return t.plan.blockReason.empty();
}

std::wstring HintText(const SoftwareUninstall::Target& t) {
    if (!Tickable(t)) return L"不可卸载：" + t.plan.blockReason;
    // The page's short tags (at most four, the ones that matter first); the
    // box below spells out the selected row's warnings in full.
    std::vector<std::wstring> tags =
        t.entry.hints.empty() ? SoftwareUninstall::HintTags(t.entry, t.plan) : t.entry.hints;
    if (tags.size() > 4) tags.resize(4);
    std::wstring out;
    for (const auto& tag : tags) {
        if (!out.empty()) out += L" · ";
        out += tag;
    }
    return out.empty() ? SoftwareUninstall::MethodLabel(t.plan.method) : out;
}

const wchar_t* StateGlyph(int state) {
    switch (state) {
        case kStateQueued:    return L"… 等待";
        case kStateRunning:   return L"⏳ 正在卸载…";
        case static_cast<int>(SoftwareUninstall::Outcome::Success):        return L"✓ 已卸载";
        case static_cast<int>(SoftwareUninstall::Outcome::RebootRequired): return L"↻ 需要重启完成";
        case static_cast<int>(SoftwareUninstall::Outcome::Cancelled):      return L"⏹ 已取消";
        case static_cast<int>(SoftwareUninstall::Outcome::Failed):         return L"✗ 失败";
        case static_cast<int>(SoftwareUninstall::Outcome::NotCompleted):   return L"⚠ 未完成";
        default:              return L"";
    }
}

const wchar_t* StateMark(SoftwareUninstall::Outcome o) {
    switch (o) {
        case SoftwareUninstall::Outcome::Success:        return L"✓";
        case SoftwareUninstall::Outcome::RebootRequired: return L"↻";
        case SoftwareUninstall::Outcome::Cancelled:      return L"⏹";
        case SoftwareUninstall::Outcome::Failed:         return L"✗";
        case SoftwareUninstall::Outcome::NotCompleted:   return L"⚠";
    }
    return L"";
}

void SetStatus(DlgState& st, int row, const wchar_t* text) {
    ListView_SetItemText(st.list, row, kColStatus, const_cast<wchar_t*>(text));
}

void AppendLog(DlgState& st, const std::wstring& line) {
    const int len = GetWindowTextLengthW(st.log);
    SendMessageW(st.log, EM_SETSEL, len, len);
    SendMessageW(st.log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line.c_str()));
    SendMessageW(st.log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L"\r\n"));
    SendMessageW(st.log, EM_SCROLLCARET, 0, 0);
}

// The box under the list: what will be run for the selected row, verbatim.
void UpdateDetail(DlgState& st) {
    const int row = ListView_GetNextItem(st.list, -1, LVNI_SELECTED);
    if (row < 0 || static_cast<size_t>(row) >= st.targets.size()) {
        SetWindowTextW(st.detail, L"选中一行，这里显示它的卸载命令和需要注意的事项。");
        return;
    }
    const SoftwareUninstall::Target& t = st.targets[static_cast<size_t>(row)];
    const SoftwareUninstall::Plan plan =
        SoftwareUninstall::BuildPlan(t.entry, SoftwareUninstall::Options{ st.silent });
    std::wstring text = t.entry.name;
    if (!t.entry.version.empty()) text += L" " + t.entry.version;
    text += L"\r\n卸载方式: " + SoftwareUninstall::MethodLabel(plan.method) +
            (plan.blockReason.empty() && plan.silent ? L"（静默）" : L"");
    if (plan.blockReason.empty()) {
        text += plan.canSilent
            ? (plan.silent ? L"\r\n本次: 静默卸载，不显示卸载界面。"
                           : L"\r\n本次: 显示卸载程序自己的界面；勾选下方「静默卸载」可改为静默。")
            : L"\r\n本次: 只能显示卸载程序自己的界面（没有静默方式）。";
    }
    if (!plan.blockReason.empty()) text += L"\r\n不可卸载: " + plan.blockReason;
    if (!plan.command.empty()) text += L"\r\n命令: " + plan.command;
    for (const auto& w : plan.warnings) text += L"\r\n⚠ " + w;
    SetWindowTextW(st.detail, text.c_str());
}

void UpdateConfirmSummary(DlgState& st) {
    size_t ticked = 0, blocked = 0, elevation = 0;
    unsigned long long bytes = 0;
    for (size_t i = 0; i < st.targets.size(); ++i) {
        const SoftwareUninstall::Target& t = st.targets[i];
        if (!Tickable(t)) { ++blocked; continue; }
        if (!ListView_GetCheckState(st.list, static_cast<int>(i))) continue;
        ++ticked;
        bytes += t.entry.sizeBytes;
        // The plan every target was built with; only MSI sets this.
        if (t.plan.needsElevation) ++elevation;
    }
    std::wstring text = L"已选 " + std::to_wstring(ticked) + L" 项";
    if (bytes) text += L" · 预计释放约 " + FormatSize(bytes);
    if (elevation) text += FormatW(L" · %zu 项需要管理员确认", elevation);
    if (blocked) text += FormatW(L" · %zu 项不可卸载", blocked);
    EnableWindow(st.btnGo, ticked > 0 ? TRUE : FALSE);
    SetWindowTextW(st.summaryLbl, text.c_str());
}

void SetPhase(DlgState& st, Phase phase) {
    st.phase = phase;
    const bool confirm = phase == Phase::Confirm;
    for (HWND c : { st.detail, st.silentChk, st.btnGo }) {
        if (c) ShowWindow(c, confirm ? SW_SHOW : SW_HIDE);
    }
    if (st.log) ShowWindow(st.log, confirm ? SW_HIDE : SW_SHOW);
    // The bar stays after the run: full, or red where something went wrong.
    if (st.prog) ShowWindow(st.prog, confirm ? SW_HIDE : SW_SHOW);
    if (st.btnCancel) ShowWindow(st.btnCancel, phase == Phase::Done ? SW_HIDE : SW_SHOW);
    for (HWND c : { st.btnClose, st.btnRescan }) {
        if (c) ShowWindow(c, phase == Phase::Done ? SW_SHOW : SW_HIDE);
    }
    if (st.btnCancel) SetWindowTextW(st.btnCancel, phase == Phase::Running ? L"停止后续" : L"取消");
    // The last column turns from 参考 into 结果 once the run starts.
    const HWND hdr = st.list ? ListView_GetHeader(st.list) : nullptr;
    if (hdr && Header_GetItemCount(hdr) > kColStatus) {
        HDITEMW hi{};
        hi.mask = HDI_TEXT;
        const std::wstring caption = confirm ? L"参考" : L"结果";
        hi.pszText = const_cast<wchar_t*>(caption.c_str());
        Header_SetItem(hdr, kColStatus, &hi);
    }
    if (confirm) UpdateConfirmSummary(st);
}

void UpdateProgress(DlgState& st);

void RequestCancel(DlgState& st) {
    if (st.phase != Phase::Running || st.run->CancelRequested()) return;
    st.run->RequestCancel();
    EnableWindow(st.btnCancel, FALSE);
    SetWindowTextW(st.btnCancel, L"正在停止…");
    AppendLog(st, L"⏹ 当前这一项结束后停止，不再继续后面的项目（不会强行结束正在运行的卸载程序）。");
    UpdateProgress(st);
}

void StartRun(HWND h, DlgState& st) {
    Request req;
    req.silent = st.silent;
    std::vector<int> rows;
    for (size_t i = 0; i < st.targets.size(); ++i) {
        const SoftwareUninstall::Target& t = st.targets[i];
        if (!Tickable(t) || !ListView_GetCheckState(st.list, static_cast<int>(i))) continue;
        req.targets.push_back(SoftwareUninstall::Target{
            t.entry, SoftwareUninstall::BuildPlan(t.entry, SoftwareUninstall::Options{ st.silent }) });
        rows.push_back(static_cast<int>(i));
    }
    if (req.targets.empty()) {
        MessageBoxW(h, L"没有勾选任何可卸载的软件。", L"卸载", MB_OK | MB_ICONWARNING);
        return;
    }
    if (!st.start(req, st.run)) {
        MessageBoxW(h, L"已有任务在进行中，请稍候再试。", L"卸载", MB_OK | MB_ICONWARNING);
        return;
    }
    st.result.ran = true;
    st.summary = SoftwareUninstall::Summary{};
    st.runRow = std::move(rows);
    st.runProgress.assign(req.targets.size(), 0);
    st.runSilent.clear();
    for (const auto& t : req.targets) st.runSilent.push_back(t.plan.silent ? 1 : 0);
    st.running = static_cast<size_t>(-1);
    st.runningSince = 0;
    std::fill(st.rowState.begin(), st.rowState.end(), kStateUnstarted);
    for (const int row : st.runRow) {
        st.rowState[static_cast<size_t>(row)] = kStateQueued;
        SetStatus(st, row, StateGlyph(kStateQueued));
    }
    // One segment per item; the range is in segments so a single item has a
    // bar too (a percent in a 0..1 range looked full after the first one).
    SendMessageW(st.prog, PBM_SETSTATE, PBST_NORMAL, 0);
    SendMessageW(st.prog, PBM_SETRANGE32, 0,
                 static_cast<int>(req.targets.size()) * SoftwareUninstall::kProgressSegment);
    SendMessageW(st.prog, PBM_SETPOS, 0, 0);
    AppendLog(st, L"开始卸载 " + std::to_wstring(req.targets.size()) + L" 项" +
                     (st.silent ? L"（静默模式）。" : L"。") +
                     L"请按各卸载程序自己的提示操作；需要关闭的程序请先保存。");
    SetPhase(st, Phase::Running);
    SetTimer(h, kTimer, 200, nullptr);
}

// The bar and the line over it, from what is known right now. Called on every
// tick: the running item's segment fills with time.
void UpdateProgress(DlgState& st) {
    const ULONGLONG ms = st.runningSince ? GetTickCount64() - st.runningSince : 0;
    std::wstring name;
    bool silent = false;
    if (st.running < st.runRow.size()) {
        const SoftwareUninstall::Target& t = st.targets[static_cast<size_t>(st.runRow[st.running])];
        name = t.entry.name;
        if (!t.entry.version.empty()) name += L" " + t.entry.version;
        silent = st.runSilent[st.running] != 0;
    }
    const bool stopping = st.run->CancelRequested();
    SendMessageW(st.prog, PBM_SETPOS,
                 static_cast<WPARAM>(SoftwareUninstall::ProgressPosition(st.runProgress, st.running, ms)), 0);
    SendMessageW(st.prog, PBM_SETSTATE, stopping ? PBST_PAUSED : PBST_NORMAL, 0);
    SetWindowTextW(st.summaryLbl,
                   SoftwareUninstall::ProgressText(st.runProgress, st.running, ms, silent, stopping, name,
                                                   st.tick).c_str());
}

// Applies what the worker reported since the last tick.
void Pump(DlgState& st, HWND h) {
    std::vector<SoftwareUninstall::RunState::Item> items;
    std::vector<std::wstring> notes;
    bool completed = false;
    SoftwareUninstall::Summary summary;
    st.run->Take(items, notes, completed, &summary);
    for (const auto& it : items) {
        if (it.index >= st.runRow.size()) continue;
        const int row = st.runRow[it.index];
        const std::wstring name = st.targets[static_cast<size_t>(row)].entry.name;
        // The mark plus the verdict's own words ("✓ 已卸载（登记信息已消失）"),
        // never "✓ 已卸载：已卸载（…）".
        const std::wstring text =
            it.finished && !it.text.empty()
                ? std::wstring(StateMark(it.outcome)) + L" " + it.text
                : StateGlyph(it.finished ? static_cast<int>(it.outcome) : kStateRunning);
        st.rowState[static_cast<size_t>(row)] =
            it.finished ? static_cast<int>(it.outcome) : kStateRunning;
        SetStatus(st, row, text.c_str());
        if (it.finished) {
            st.runProgress[it.index] = 1;
            if (st.running == it.index) {
                st.running = static_cast<size_t>(-1);
                st.runningSince = 0;
            }
            AppendLog(st, text + L"　" + name);
        } else {
            st.running = it.index;
            st.runningSince = GetTickCount64();
            AppendLog(st, L"▶ " + name);
        }
    }
    for (const auto& n : notes) AppendLog(st, n);
    ++st.tick;
    UpdateProgress(st);
    if (!completed) return;
    KillTimer(h, kTimer);
    SetPhase(st, Phase::Done);
    std::wstring text = FormatW(L"完成：已卸载 %zu 个", summary.success + summary.reboot);
    if (summary.reboot) text += FormatW(L"（其中 %zu 个需要重启才能完成）", summary.reboot);
    if (summary.failed) text += FormatW(L" · 失败 %zu 个", summary.failed);
    if (summary.notCompleted) text += FormatW(L" · 未完成 %zu 个", summary.notCompleted);
    if (summary.cancelled) text += FormatW(L" · 已取消 / 跳过 %zu 个", summary.cancelled);
    if (summary.freedBytes) text += L" · 约释放 " + FormatSize(summary.freedBytes);
    SetWindowTextW(st.summaryLbl, text.c_str());
    // The bar ends full; red says the list above is worth reading.
    SendMessageW(st.prog, PBM_SETSTATE,
                 (summary.failed || summary.notCompleted) ? PBST_ERROR : PBST_NORMAL, 0);
    SendMessageW(st.prog, PBM_SETPOS,
                 static_cast<WPARAM>(st.runProgress.size() * SoftwareUninstall::kProgressSegment), 0);
    AppendLog(st, text);
    if (st.closeWhenDone) DestroyWindow(h);
}

LRESULT CALLBACK DlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    DlgState* st = State(h);
    switch (m) {
        case WM_COMMAND: {
            if (!st) break;
            // Only real button clicks (round-4 R-1: other notifications arrive
            // here with the same id).
            if (HIWORD(w) != BN_CLICKED) break;
            switch (LOWORD(w)) {
                case kIdSilent:
                    if (st->phase != Phase::Confirm) break;
                    st->silent = Button_GetCheck(st->silentChk) == BST_CHECKED;
                    UpdateDetail(*st);
                    UpdateConfirmSummary(*st);
                    break;
                case kIdGo:      if (st->phase == Phase::Confirm) StartRun(h, *st); break;
                case kIdClose:   if (st->phase != Phase::Running) DestroyWindow(h); break;
                case kIdRescan:
                    if (st->phase == Phase::Done) {
                        st->result.rescan = true;
                        DestroyWindow(h);
                    }
                    break;
                case IDCANCEL:
                    if (st->phase == Phase::Running) RequestCancel(*st);
                    else DestroyWindow(h);
                    break;
                default: break;
            }
            return 0;
        }
        case WM_NOTIFY: {
            if (!st) break;
            const auto* nm = reinterpret_cast<NMHDR*>(l);
            if (nm->hwndFrom != st->list || nm->code != LVN_ITEMCHANGED) break;
            const auto* lv = reinterpret_cast<const NMLISTVIEW*>(l);
            const UINT diff = (lv->uChanged & LVIF_STATE) ? (lv->uNewState ^ lv->uOldState) : 0;
            // While the list is being filled every row changes state.
            if (!st->filling && st->phase == Phase::Confirm) {
                if (diff & LVIS_SELECTED) UpdateDetail(*st);
                if (diff & LVIS_STATEIMAGEMASK) UpdateConfirmSummary(*st);
            }
            break;
        }
        case WM_TIMER:
            if (st && w == kTimer) Pump(*st, h);
            return 0;
        case WM_CLOSE:
            if (st) {
                if (st->phase == Phase::Running) {
                    // Closing mid-run means "stop after the current item".
                    st->closeWhenDone = true;
                    RequestCancel(*st);
                } else {
                    DestroyWindow(h);
                }
            }
            return 0;
        default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

} // namespace

Result Show(HWND owner, HINSTANCE inst, std::vector<SoftwareUninstall::Target> targets,
            const Starter& start) {
    Result none;
    if (targets.empty() || !start) return none;

    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = &DlgProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = kClass;
        RegisterClassW(&wc);
        registered = true;
    }

    DlgState st;
    // Planned here against the real machine, whatever the caller passed: the
    // checkbox defaults and the 参考 column all read the plan.
    for (auto& t : targets) t.plan = SoftwareUninstall::BuildPlan(t.entry, SoftwareUninstall::Options{});
    st.targets = std::move(targets);
    st.start = start;
    st.rowState.assign(st.targets.size(), kStateUnstarted);

    size_t blocked = 0;
    for (const auto& t : st.targets) {
        if (!Tickable(t)) ++blocked;
    }
    const std::wstring intro =
        L"将逐个调用每个软件自己的卸载程序——与在系统「设置 → 应用 → 已安装的应用」里点卸载是同一条命令。\n"
        L"MiniSys 不删除文件、不改注册表；每项卸载后都会核对它是否真的从清单里消失。" +
        (blocked ? FormatW(L"\n%zu 项无法从这里卸载（没有勾选框，原因见「参考」列）。", blocked)
                 : std::wstring());

    RECT or_{};
    GetWindowRect(owner, &or_);
    const int px = UiScale(owner, 12);
    const int cw = UiScale(owner, 784);                 // client width
    const int listH = UiScale(owner, 180);
    const int introH = UiScale(owner, blocked ? 54 : 38);
    const int bh = UiScale(owner, 28);
    // The client height is the layout below, top to bottom; the caption and the
    // frame are added by AdjustWindowRectEx. Sizing the window itself instead
    // put the buttons below its bottom edge.
    RECT outer{ 0, 0, cw, px + introH + UiScale(owner, 8) + listH + UiScale(owner, 8) + UiScale(owner, 86) +
                           UiScale(owner, 26) + UiScale(owner, 22) + UiScale(owner, 24) + bh + px };
    AdjustWindowRectEx(&outer, WS_POPUPWINDOW | WS_CAPTION, FALSE, WS_EX_DLGMODALFRAME);
    const int W = outer.right - outer.left;
    const int H = outer.bottom - outer.top;
    const std::wstring title =
        L"MiniSys — 卸载 " + std::to_wstring(st.targets.size()) + L" 个软件";
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass, title.c_str(),
        WS_POPUPWINDOW | WS_CAPTION,
        or_.left + ((or_.right - or_.left) - W) / 2,
        or_.top + ((or_.bottom - or_.top) - H) / 3,
        W, H, owner, nullptr, inst, nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));
    HFONT font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
        const bool sunken = wcscmp(cls, L"EDIT") == 0 || wcscmp(cls, WC_LISTVIEWW) == 0;
        HWND c = CreateWindowExW(sunken ? WS_EX_CLIENTEDGE : 0, cls, text, style, x, y, w, h, dlg,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return c;
    };
    const int inner = cw - 2 * px;
    int y = px;

    // ---- intro ---------------------------------------------------------------
    mk(L"STATIC", intro.c_str(), WS_CHILD | WS_VISIBLE, px, y, inner, introH, 0);
    y += introH + UiScale(owner, 8);

    // ---- the list --------------------------------------------------------------
    st.list = mk(WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS |
            LVS_NOSORTHEADER,
        px, y, inner, listH, kIdList);
    ListView_SetExtendedListViewStyle(st.list, LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES |
                                                   LVS_EX_DOUBLEBUFFER);
    {
        struct Col { const wchar_t* name; int width; };
        const Col cols[] = { { L"软件", 260 }, { L"版本", 100 }, { L"大小", 84 } };
        LVCOLUMNW lc{};
        lc.mask = LVCF_TEXT | LVCF_WIDTH;
        int cx = 0;
        int used = 0;
        for (const Col& c : cols) {
            lc.pszText = const_cast<wchar_t*>(c.name);
            lc.cx = UiScale(owner, c.width);
            used += lc.cx;
            ListView_InsertColumn(st.list, cx++, &lc);
        }
        // The last column takes the rest: 参考 first, 结果 during the run.
        lc.pszText = const_cast<wchar_t*>(L"参考");
        lc.cx = inner - used - UiScale(owner, 6);
        ListView_InsertColumn(st.list, kColStatus, &lc);
    }
    st.filling = true;
    for (size_t i = 0; i < st.targets.size(); ++i) {
        const SoftwareUninstall::Target& t = st.targets[i];
        const int row = static_cast<int>(i);
        LVITEMW li{};
        li.mask = LVIF_TEXT;
        li.iItem = row;
        li.pszText = const_cast<wchar_t*>(t.entry.name.c_str());
        ListView_InsertItem(st.list, &li);
        ListView_SetItemText(st.list, row, 1,
            const_cast<wchar_t*>(t.entry.version.empty() ? L"—" : t.entry.version.c_str()));
        ListView_SetItemText(st.list, row, 2,
            const_cast<wchar_t*>(t.entry.sizeBytes ? FormatSize(t.entry.sizeBytes).c_str() : L"—"));
        SetStatus(st, row, HintText(t).c_str());
        if (Tickable(t)) {
            // 建议保留 (runtimes, drivers, security, updates) starts unchecked;
            // everything the user filtered for starts checked.
            ListView_SetCheckState(st.list, row, t.plan.recommended ? TRUE : FALSE);
        } else {
            // No checkbox at all for what cannot be uninstalled from here.
            ListView_SetItemState(st.list, row, INDEXTOSTATEIMAGEMASK(0), LVIS_STATEIMAGEMASK);
        }
    }
    st.filling = false;
    y += listH + UiScale(owner, 8);

    // ---- under the list: the selected row's command, or the run's log ---------
    // Two read-only edits in one rectangle. The command is long and wraps, and
    // a row with warnings needs more lines than a static of fixed height; a
    // vertical scrollbar appears only when the text still does not fit.
    st.detail = mk(L"EDIT", L"",
        WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        px, y, inner, UiScale(owner, 78), kIdDetail);
    st.log = mk(L"EDIT", L"",
        WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        px, y, inner, UiScale(owner, 78), kIdLog);
    y += UiScale(owner, 86);
    st.silentChk = mk(L"BUTTON",
        L"静默卸载（Windows Installer、Inno Setup、商店应用及登记了静默命令的软件；其余仍显示自己的界面；"
        L"npm 包与 VS Code 扩展只有命令行）",
        WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX, px, y, inner, UiScale(owner, 22), kIdSilent);
    y += UiScale(owner, 26);
    // v2.31: the line says what is being uninstalled and for how long, the bar
    // under it takes the whole width — a silent uninstaller shows nothing of
    // its own, so these two are what tells the user it is working.
    st.summaryLbl = mk(L"STATIC", L"", WS_CHILD | WS_VISIBLE, px, y, inner,
                       UiScale(owner, 20), kIdSummary);
    y += UiScale(owner, 22);
    st.prog = mk(PROGRESS_CLASSW, L"", WS_CHILD, px, y, inner, UiScale(owner, 16), kIdProg);
    y += UiScale(owner, 24);

    // ---- buttons: no default button — Enter never starts an uninstall ----------
    st.btnGo = mk(L"BUTTON", L"开始卸载", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                  cw - px - UiScale(owner, 116), y, UiScale(owner, 116), bh, kIdGo);
    st.btnCancel = mk(L"BUTTON", L"取消", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                      cw - px - UiScale(owner, 116) - UiScale(owner, 8) - UiScale(owner, 100), y,
                      UiScale(owner, 100), bh, IDCANCEL);
    st.btnClose = mk(L"BUTTON", L"关闭", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                     cw - px - UiScale(owner, 92), y, UiScale(owner, 92), bh, kIdClose);
    st.btnRescan = mk(L"BUTTON", L"重新扫描", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                      cw - px - UiScale(owner, 92) - UiScale(owner, 8) - UiScale(owner, 116), y,
                      UiScale(owner, 116), bh, kIdRescan);

    SetPhase(st, Phase::Confirm);
    UpdateDetail(st);

    EnableWindow(owner, FALSE);   // modal
    ShowWindow(dlg, SW_SHOW);
    SetFocus(st.list);

    MSG msg{};
    BOOL got = 0;
    while (IsWindow(dlg) && (got = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    // Round-4 R-1 lesson: a WM_QUIT arriving inside a hand-rolled pump must
    // be re-posted or the process zombies on.
    if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
    KillTimer(dlg, kTimer);
    EnableWindow(owner, TRUE);
    SetActiveWindow(owner);
    return st.result;
}

} // namespace uninstall_dlg
} // namespace minisys
