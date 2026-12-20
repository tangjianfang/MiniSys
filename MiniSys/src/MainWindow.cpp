#include "MainWindow.h"
#include "res/resource.h"
#include "res/version.h"   // generated per build (tools/incr_build.bat)

#include "core/DeleteOp.h"
#include "core/GuardRails.h"
#include "core/JunkRules.h"
#include "core/OperationLog.h"
#include "core/PlanBuilder.h"
#include "core/ReportHtml.h"
#include "core/Scope.h"
#include "core/SessionService.h"
#include "core/SoftwareCompare.h"
#include "core/SoftwareInventory.h"
#include "core/SoftwareScanner.h"
#include "core/SoftwareUninstall.h"
#include "core/VolumeIndex.h"
#include "ui/CommandPalette.h"
#include "ui/Controls.h"
#include "ui/Dashboard.h"
#include "ui/Dialogs.h"
#include "ui/Icons.h"
#include "ui/Layout.h"
#include "ui/PromptDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/SoftwarePresenter.h"
#include "ui/UninstallDialog.h"
#include "ui/UiAudit.h"

#include "platform/Privilege.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"
#include "util/Json.h"
#include "util/Logger.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <atomic>
#include <set>
#include <vector>
#include <algorithm>
#include <filesystem>
#include <fstream>

#pragma comment(linker, "\"/manifestdependency:type='win32' \
name='Microsoft.Windows.Common-Controls' version='6.0.0.0' \
processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace minisys {

namespace {

constexpr wchar_t kWindowClass[] = L"MiniSysMainWnd";
// v2.11: identity widened from C 盘瘦身助手 to 磁盘瘦身助手 — the tool now
// indexes/scans ALL fixed disks by default.
constexpr wchar_t kWindowTitle[] =
    L"MiniSys — 磁盘瘦身助手 " MINISYS_VERSION_TITLE;

const wchar_t* TabName(TabId t) {
    switch (t) {
        case TabId::Junk:       return L"垃圾清理";
        case TabId::Search:     return L"文件搜索";
        case TabId::LargeFiles: return L"大文件 / 去重";
        case TabId::Apps:       return L"应用迁移";
        case TabId::FolderTree: return L"文件夹分析";
        case TabId::History:    return L"操作历史";
        case TabId::Software:   return L"软件清单";   // v2.29
        default:                return L"";
    }
}

std::wstring EditText(HWND edit) {
    wchar_t buf[512] = {};
    if (!edit) return {};
    GetWindowTextW(edit, buf, 512);
    return buf;
}

// v2.3: thousands-separator count formatting ("1,234,567").
std::wstring FormatCount(size_t n) {
    std::wstring raw = std::to_wstring(n);
    std::wstring out;
    for (size_t i = 0; i < raw.size(); ++i) {
        size_t fromEnd = raw.size() - i;
        out += raw[i];
        if (fromEnd > 1 && (fromEnd - 1) % 3 == 0) out += L',';
    }
    return out;
}

// v2.5 cached results: human-readable age of a FILETIME timestamp.
std::wstring FormatAge(uint64_t filetime) {
    if (filetime == 0) return {};
    FILETIME localNow{};
    SYSTEMTIME st{};
    GetLocalTime(&st);
    SystemTimeToFileTime(&st, &localNow);
    uint64_t now = (static_cast<uint64_t>(localNow.dwHighDateTime) << 32) |
                   localNow.dwLowDateTime;
    uint64_t ageMs = (now > filetime) ? (now - filetime) / 10000 : 0;
    if (ageMs < 10 * 60 * 1000) return L"刚刚";
    if (ageMs < 60 * 60 * 1000) {
        return std::to_wstring(ageMs / (60 * 1000)) + L" 分钟前";
    }
    if (ageMs < 24ULL * 3600 * 1000) {
        return std::to_wstring(ageMs / (3600 * 1000)) + L" 小时前";
    }
    ULARGE_INTEGER ul{};
    ul.QuadPart = filetime;
    FILETIME local{};
    local.dwLowDateTime  = ul.LowPart;
    local.dwHighDateTime = ul.HighPart;
    SYSTEMTIME out{};
    FileTimeToSystemTime(&local, &out);
    wchar_t buf[64] = {};
    swprintf_s(buf, L"%04d-%02d-%02d %02d:%02d",
               out.wYear, out.wMonth, out.wDay, out.wHour, out.wMinute);
    return buf;
}

// v2.19 (user image #8): bold variant of a control's UI font.
// R-4 (review r6-04): a one-shot static also cached FAILURE — if the first
// call preceded WM_SETFONT the bold font stayed dead for the process
// lifetime. Retry until it succeeds (UI thread only).
HFONT BoldUiFont(HWND ctl) {
    static HFONT bold = nullptr;
    if (!bold) {
        HFONT base = reinterpret_cast<HFONT>(
            SendMessageW(ctl, WM_GETFONT, 0, 0));
        if (base) {
            LOGFONTW lf{};
            if (GetObjectW(base, sizeof(lf), &lf) != 0) {
                lf.lfWeight = FW_BOLD;
                bold = CreateFontIndirectW(&lf);
            }
        }
    }
    return bold;
}

// v2.23 (user: "table 栏有点土,以浅色为主"): light-theme tokens shared by
// the chrome erase and the tab strip.
constexpr COLORREF kChromeBgr = RGB(0xF5, 0xF6, 0xF8);   // near-white chrome
constexpr COLORREF kTabPill   = RGB(0xE8, 0xF1, 0xFB);   // soft accent tint

// High-contrast themes keep the system surface (no custom chrome colours).
bool HighContrastOn() {
    HIGHCONTRASTW hc{ sizeof(hc) };
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
           (hc.dwFlags & HCF_HIGHCONTRASTON);
}

// v2.22→v2.23: owner-drawn tab strip — the selected page is now a SOFT
// LIGHT-BLUE PILL with accent bold text (the v2.22 white-chip + hard
// underline read as dated); unselected tabs melt into the light chrome.
void DrawTabItem(const DRAWITEMSTRUCT& dis) {
    wchar_t text[64] = {};
    TCITEMW ti{};
    ti.mask = TCIF_TEXT;
    ti.pszText = text;
    ti.cchTextMax = 64;
    if (SendMessageW(dis.hwndItem, TCM_GETITEMW, dis.itemID,
                     reinterpret_cast<LPARAM>(&ti)) == FALSE) {
        return;
    }
    bool selected = (dis.itemState & ODS_SELECTED) != 0;
    bool focused = (dis.itemState & ODS_FOCUS) != 0;
    HDC dc = dis.hDC;
    RECT rc = dis.rcItem;

    HIGHCONTRASTW hct{ sizeof(hct) };
    bool hcOn = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hct),
                                      &hct, 0) &&
                (hct.dwFlags & HCF_HIGHCONTRASTON);

    if (hcOn) {
        FillRect(dc, &rc, selected ? GetSysColorBrush(COLOR_WINDOW)
                                   : GetSysColorBrush(COLOR_BTNFACE));
    } else if (selected) {
        // rounded pill in the accent tint
        HBRUSH pill = CreateSolidBrush(kTabPill);
        HPEN pen = CreatePen(PS_SOLID, 1, kTabPill);
        HGDIOBJ op = SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, pill);
        int r = (rc.bottom - rc.top) / 2;
        if (r > UiScale(dis.hwndItem, 14)) r = UiScale(dis.hwndItem, 14);
        RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, r, r);
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(pen);
        DeleteObject(pill);
    } else {
        HBRUSH chrome = CreateSolidBrush(kChromeBgr);
        FillRect(dc, &rc, chrome);
        DeleteObject(chrome);
    }

    SetBkMode(dc, TRANSPARENT);
    if (selected) {
        HFONT bold = BoldUiFont(dis.hwndItem);
        if (bold) SelectObject(dc, bold);
    } else {
        HFONT base = reinterpret_cast<HFONT>(
            SendMessageW(dis.hwndItem, WM_GETFONT, 0, 0));
        if (base) SelectObject(dc, base);
    }
    SetTextColor(dc, hcOn ? GetSysColor(COLOR_WINDOWTEXT)
                : selected ? RGB(0x00, 0x5A, 0xB4)   // accent, darker for text
                           : RGB(0x44, 0x44, 0x48));
    RECT tr = rc;
    DrawTextW(dc, text, -1, &tr,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  DT_END_ELLIPSIS);
    if (focused) {
        RECT fr = rc;
        InflateRect(&fr, -3, -2);
        DrawFocusRect(dc, &fr);
    }
}

// v2.21 (简洁美观): the window's SINGLE accent — the 执行 primary button.
// Accent fill, white bold label, 5px radius; everything else on the
// chrome stays neutral so this is the one saturated element (design
// rule: spend the boldness in one place).
void DrawPrimaryButton(const DRAWITEMSTRUCT& dis) {
    wchar_t text[160] = {};
    GetWindowTextW(dis.hwndItem, text, 160);
    bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    bool focused  = (dis.itemState & ODS_FOCUS) != 0;

    HDC dc = dis.hDC;
    RECT rc = dis.rcItem;
    int r = UiScale(dis.hwndItem, 5);

    COLORREF fill = disabled ? RGB(0xE4, 0xE4, 0xE8) : RGB(0x00, 0x67, 0xC0);
    COLORREF edge = disabled ? RGB(0xC6, 0xC6, 0xCA) : RGB(0x00, 0x54, 0x9E);
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBr = SelectObject(dc, br);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, r, r);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBr);
    DeleteObject(pen);
    DeleteObject(br);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, disabled ? RGB(0x8A, 0x8A, 0x8E) : RGB(0xFF, 0xFF, 0xFF));
    HFONT bold = BoldUiFont(dis.hwndItem);
    HGDIOBJ oldFont = bold ? SelectObject(dc, bold) : nullptr;
    RECT tr = rc;
    InflateRect(&tr, -UiScale(dis.hwndItem, 8), 0);
    DrawTextW(dc, text, -1, &tr,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  DT_END_ELLIPSIS);
    if (oldFont) SelectObject(dc, oldFont);

    if (focused) {
        RECT fr = rc;
        InflateRect(&fr, -3, -3);
        DrawFocusRect(dc, &fr);
    }
}

// v2.19 (user image #8 “UI上的文本没有排版”): owner-draw for the info
// strip (IDC_LABEL_INFO). Typography a plain STATIC cannot do: the first
// (summary) line bold + near-black, hint lines grey, ⚠-prefixed warning
// lines amber, and actual spacing between logical lines.
void DrawInfoText(const DRAWITEMSTRUCT& dis) {
    wchar_t buf[2048] = {};
    int len = GetWindowTextW(dis.hwndItem, buf, 2048);
    if (len <= 0) return;
    std::wstring text(buf, static_cast<size_t>(len));

    HDC dc = dis.hDC;
    // v2.21 (简洁美观): the strip renders as a quiet CARD — white surface
    // with a hairline border, inset from the grey chrome. High-contrast
    // themes keep the plain system surfaces (no card).
    // v2.19a FIX (live screenshot caught it): nothing erases an
    // SS_OWNERDRAW static between draws here (no WM_CTLCOLORSTATIC
    // handler), so a redraw after the text/height changed left the OLD
    // pixels under the new lines — early lines read as interleaved
    // garbage while the last line (never overlapped) stayed clean.
    // Paint the slate ourselves, every draw.
    HIGHCONTRASTW hcard{ sizeof(hcard) };
    bool cardHc = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hcard),
                                        &hcard, 0) &&
                  (hcard.dwFlags & HCF_HIGHCONTRASTON);
    if (cardHc) {
        FillRect(dc, &dis.rcItem, GetSysColorBrush(COLOR_BTNFACE));
    } else {
        FillRect(dc, &dis.rcItem,
                 reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        static HBRUSH hairline = CreateSolidBrush(RGB(0xDC, 0xDC, 0xDE));
        FrameRect(dc, &dis.rcItem, hairline);
    }

    static int loggedDraws = 0;
    if (loggedDraws++ < 2) {
        MS_LOG_INFO(L"DrawInfoText: %d chars, %d lines", len,
                    1 + static_cast<int>(std::count(text.begin(), text.end(),
                                                    L'\n')));
    }

    RECT rc = dis.rcItem;
    // card inner padding (v2.21)
    rc.left += UiScale(dis.hwndItem, 8);
    rc.top += UiScale(dis.hwndItem, 4);
    rc.right -= UiScale(dis.hwndItem, 8);

    SetBkMode(dc, TRANSPARENT);
    // X-43 (review r6-07, P1): the fixed grey/amber text colours are
    // unreadable on unpredictable high-contrast backgrounds — fall back
    // to the theme's window-text colour there (the fill already uses
    // GetSysColorBrush, which adapts by itself).
    HIGHCONTRASTW hci{ sizeof(hci) };
    bool hcOn = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hci),
                                      &hci, 0) &&
                (hci.dwFlags & HCF_HIGHCONTRASTON);
    HFONT base = reinterpret_cast<HFONT>(
        SendMessageW(dis.hwndItem, WM_GETFONT, 0, 0));
    HFONT bold = BoldUiFont(dis.hwndItem);
    HGDIOBJ oldFont = base ? SelectObject(dc, base) : nullptr;

    size_t pos = 0;
    bool first = true;
    while (pos < text.size() && rc.top < dis.rcItem.bottom) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line =
            text.substr(pos, nl == std::wstring::npos
                                 ? std::wstring::npos : nl - pos);
        pos = (nl == std::wstring::npos) ? text.size() : nl + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (!line.empty()) {
            bool warn = line[0] == L'⚠' || line[0] == L'❗';
            if (first && bold) SelectObject(dc, bold);
            else if (base) SelectObject(dc, base);
            SetTextColor(dc, hcOn ? GetSysColor(COLOR_WINDOWTEXT)
                         : first ? RGB(0x1A, 0x1A, 0x1A)
                         : warn ? RGB(0xB2, 0x50, 0x00)
                                : RGB(0x5A, 0x5A, 0x5A));
            RECT lineRc = rc;
            int h = DrawTextW(dc, line.c_str(), -1, &lineRc,
                              DT_LEFT | DT_WORDBREAK | DT_NOPREFIX |
                                  DT_EDITCONTROL);
            rc.top += (h > 0 ? h : UiScale(dis.hwndItem, 15)) +
                      UiScale(dis.hwndItem, 2);
        }
        first = false;
    }
    if (oldFont) SelectObject(dc, oldFont);
}

} // namespace

bool MainWindow::Create(HINSTANCE hInst, int nCmdShow) {
    hInst_ = hInst;
    INITCOMMONCONTROLSEX icc{ sizeof(icc),
        ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES |
        ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_TREEVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &MainWindow::StaticWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kWindowClass;
    wc.hIcon = reinterpret_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    wc.hIconSm = reinterpret_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 16, 16, 0));
    if (!RegisterClassExW(&wc)) {
        MessageBoxW(nullptr, L"RegisterClassEx failed", L"MiniSys", MB_ICONERROR);
        return false;
    }
    hwnd_ = CreateWindowExW(0, kWindowClass, kWindowTitle,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        // REVIEW-UI P2 (L-12): the old fixed 1100×720 physical pixels
        // shrank with every DPI step — scale the initial size for the
        // primary monitor's DPI.
        UiScale(nullptr, 1100), UiScale(nullptr, 720),
        nullptr, nullptr, hInst, this);
    if (!hwnd_) {
        MessageBoxW(nullptr, L"CreateWindow failed", L"MiniSys", MB_ICONERROR);
        return false;
    }
    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
    return true;
}

int MainWindow::RunMessageLoop() {
    // REVIEW P2 (07-X12): keyboard accelerators — F5 = scan/cancel,
    // Ctrl+A = toggle-select all rows. IsDialogMessage gives Tab-order.
    ACCEL acc[] = {
        { FVIRTKEY, VK_F5,      IDC_BTN_SCAN },
        { FVIRTKEY | FCONTROL, 'A', IDC_ACCEL_SELECTALL },
        { FVIRTKEY | FCONTROL, 'I', IDM_LIST_INVERT },   // v2.22: 反选
        { FVIRTKEY | FCONTROL, 'K', IDC_ACCEL_PALETTE },   // v2.10 命令面板
    };
    // r7 X-1 (U-3): v2.22 added Ctrl+I as the 4th entry but kept the
    // hand-written count 3 — Ctrl+K (the command palette, the app's
    // "zero-depth access" entry) silently died while About/empty-state
    // text kept advertising it. Derive the count; never hand-write it again.
    static_assert(sizeof(acc) / sizeof(acc[0]) == 4,
                  "accelerator count drifted from the array");
    HACCEL hAccel = CreateAcceleratorTableW(acc, ARRAYSIZE(acc));
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (hAccel && TranslateAcceleratorW(hwnd_, hAccel, &msg)) continue;
        // Tab navigation across child controls.
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB) {
            HWND focus = GetFocus();
            HWND next = GetNextDlgTabItem(hwnd_, focus, (GetKeyState(VK_SHIFT) & 0x8000) ? TRUE : FALSE);
            if (next) { SetFocus(next); continue; }
        }
        // v2.9: Enter in the search box re-runs the query (the cached rows
        // from last session display without running anything; this is the
        // explicit "refresh"). review-07 X-19 (v2.10): Esc clears it.
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
            GetFocus() == h_.editSearch && taskMode_ == TaskMode::None) {
            // v2.29: on 软件清单 the box is the page filter — Enter applies
            // it now instead of waiting out the debounce.
            if (CurrentTab() == TabId::Software) {
                KillTimer(hwnd_, TIMER_SEARCH_DEBOUNCE);
                if (auto* spf = Software()) spf->SetTextFilter(EditText(h_.editSearch));
                continue;
            }
            RunSearch();
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_SPACE &&
            GetFocus() == h_.list && taskMode_ == TaskMode::None) {
            // v2.15: Space toggles the focused row's check (virtual mode).
            if (auto* lp3 =
                    dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
                int focus = ListView_GetNextItem(h_.list, -1, LVNI_FOCUSED);
                if (focus >= 0) {
                    lp3->ToggleCheckAt(focus);
                    UpdateExecButton();
                }
            }
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE &&
            GetFocus() == h_.editSearch) {
            SetWindowTextW(h_.editSearch, L"");
            if (taskMode_ == TaskMode::None) RunSearch();
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (hAccel) DestroyAcceleratorTable(hAccel);
    SessionService::Instance().Shutdown();
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK MainWindow::StaticWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    MainWindow* self = nullptr;
    if (m == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(l);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = h;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    }
    if (self) return self->WndProc(m, w, l);
    return DefWindowProcW(h, m, w, l);
}

LRESULT MainWindow::WndProc(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            OnCreate();
            return 0;
        case WM_SIZE:
            OnSize();
            return 0;
        case WM_DPICHANGED: {
            // review-07 X-4: the manifest declares PerMonitorV2 but this
            // message was never handled — after dragging across monitors
            // the window kept its physical size while LayoutWindow started
            // scaling for the new DPI (controls overflow). Adopt the
            // system's suggested rectangle; the WM_SIZE that follows
            // re-runs the layout at the new scale.
            auto prc = reinterpret_cast<LPRECT>(lp);
            SetWindowPos(hwnd_, nullptr, prc->left, prc->top,
                         prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            // review-07 X-5: no minimum size — below ~936 logical px the
            // button row clips and on the Apps page targetBtn overlaps
            // advancedChk (W < 1068). Clamp to the layout's real floor.
            auto mmi = reinterpret_cast<LPMINMAXINFO>(lp);
            mmi->ptMinTrackSize.x = UiScale(hwnd_, 1080);   // X-31: Apps collision floor is 1068
            mmi->ptMinTrackSize.y = UiScale(hwnd_, 560);
            return 0;
        }
        case WM_ERASEBKGND: {
            // v2.23: light near-white chrome (the stock BTNFACE grey read
            // dated); high-contrast themes keep the system surface.
            HDC dc = reinterpret_cast<HDC>(wp);
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            if (HighContrastOn()) {
                FillRect(dc, &rc, GetSysColorBrush(COLOR_BTNFACE));
            } else {
                HBRUSH bg = CreateSolidBrush(kChromeBgr);
                FillRect(dc, &rc, bg);
                DeleteObject(bg);
            }
            return 1;
        }
        case WM_CTLCOLORSTATIC: {
            // v2.26: the plain STATIC labels (最小大小 / MB / 文件类型 / 搜索)
            // painted the stock BTNFACE grey over the near-white chrome — a
            // visible grey slab behind each label (seen in the user's
            // screenshot of the 大文件 tab). Paint them with the chrome.
            if (HighContrastOn()) break;
            static HBRUSH chrome = CreateSolidBrush(kChromeBgr);   // process-lifetime
            SetBkColor(reinterpret_cast<HDC>(wp), kChromeBgr);
            return reinterpret_cast<LRESULT>(chrome);
        }
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<LPDRAWITEMSTRUCT>(lp);
            if (dis->CtlType == ODT_TAB) {
                // v2.22: owner-drawn tab strip (see DrawTabItem).
                DrawTabItem(*dis);
                return TRUE;
            }
            if (dis->CtlType == ODT_BUTTON &&
                dis->CtlID == IDC_BTN_EXECUTE) {
                // v2.21: accent primary button (see DrawPrimaryButton).
                DrawPrimaryButton(*dis);
                return TRUE;
            }
            // v2.19 (user image #8): the info strip is owner-drawn —
            // DrawInfoText provides the typography (see above).
            if (dis->CtlType == ODT_STATIC && dis->CtlID == IDC_LABEL_INFO) {
                DrawInfoText(*dis);
                return TRUE;
            }
            // v2.29: the 软件清单 summary strip (KPI tiles + category bars).
            if (dis->CtlType == ODT_STATIC && dis->CtlID == IDC_LABEL_DASH) {
                if (auto* sp = Software()) dashboard::Draw(*dis, sp->Dashboard());
                return TRUE;
            }
            break;
        }
        case WM_NOTIFY: {
            auto nm = reinterpret_cast<LPNMHDR>(lp);
            if (nm->hwndFrom == h_.tab && nm->code == TCN_SELCHANGE) {
                OnTabChanged();
            } else if (nm->hwndFrom == h_.list &&
                       nm->code == LVN_ITEMCHANGED &&
                       taskMode_ == TaskMode::None) {
                // Live "执行选中操作（N 项 · X）" (REVIEW P0-6).
                // REVIEW-UI P1 (L-6/04-7): react only when the CHECK IMAGE
                // actually flipped — selection-only changes and batch
                // renders must not trigger the O(N) recount.
                auto* nmlv = reinterpret_cast<LPNMLISTVIEW>(lp);
                bool checkFlipped =
                    (nmlv->uChanged & LVIF_STATE) &&
                    ((nmlv->uNewState ^ nmlv->uOldState) & LVIS_STATEIMAGEMASK);
                auto* lp2 = dynamic_cast<ListTabPresenter*>(ActivePresenter());
                if (checkFlipped && lp2 && !lp2->InBatchUpdate()) {
                    // v2.15: the authoritative map is written by the
                    // NM_CLICK / Space paths below; here we only refresh.
                    UpdateExecButton();
                }
            } else if (nm->hwndFrom == h_.list &&
                       nm->code == LVN_ITEMACTIVATE) {
                // REVIEW P1-6: double-click = "why is this here" panel.
                auto* nmia = reinterpret_cast<LPNMITEMACTIVATE>(lp);
                if (CurrentTab() == TabId::Search) {
                    OnOpenLocation();   // Everything-style: locate the file
                } else if (auto* p = ActivePresenter()) {
                    p->OnItemActivated(nmia->iItem);
                }
            } else if (nm->hwndFrom == h_.list && nm->code == NM_CUSTOMDRAW) {
                // REVIEW P3: risk-tinted rows (07-X2 / 3-B) — text colour by
                // risk level from the presenter's UI-private snapshot.
                auto* lpnmcd = reinterpret_cast<LPNMLVCUSTOMDRAW>(lp);
                switch (lpnmcd->nmcd.dwDrawStage) {
                    case CDDS_PREPAINT:
                        return CDRF_NOTIFYITEMDRAW;
                    case CDDS_ITEMPREPAINT: {
                        // v2.21a (简洁美观): zebra rows — a whisper of tint
                        // on odd rows so long dense lists scan by pairing.
                        // Selected rows keep their highlight and
                        // high-contrast themes skip the tint entirely.
                        if (!(lpnmcd->nmcd.uItemState & CDIS_SELECTED)) {
                            HIGHCONTRASTW hcz{ sizeof(hcz) };
                            bool zebraHc =
                                SystemParametersInfoW(SPI_GETHIGHCONTRAST,
                                                      sizeof(hcz), &hcz, 0) &&
                                (hcz.dwFlags & HCF_HIGHCONTRASTON);
                            if (!zebraHc &&
                                (lpnmcd->nmcd.dwItemSpec & 1) == 1) {
                                RECT zr = lpnmcd->nmcd.rc;
                                if (zr.right > zr.left) {
                                    HBRUSH zb = CreateSolidBrush(
                                        RGB(0xF6, 0xF8, 0xFA));
                                    FillRect(lpnmcd->nmcd.hdc, &zr, zb);
                                    DeleteObject(zb);
                                }
                            }
                        }
                        // X-41 (review r6-07, P0 · pixel-verified): with
                        // LVS_OWNERDATA the comctl6 ListView NEVER paints
                        // the state-image slot even though LVN_GETDISPINFO
                        // answers LVIF_STATE — every row's checkbox was
                        // invisible while toggling kept working blindly.
                        // Paint the glyph ourselves into the reserved slot
                        // (before the high-contrast early return — the
                        // glyph must render in HC themes too).
                        if (auto* lpX = dynamic_cast<ListTabPresenter*>(
                                ActivePresenter())) {
                            RECT& rr = lpnmcd->nmcd.rc;
                            if (rr.bottom > rr.top) {
                                int box = UiScale(h_.list, 13);
                                int pad = UiScale(h_.list, 2);
                                RECT cb{ rr.left + pad,
                                         rr.top + ((rr.bottom - rr.top) - box) / 2,
                                         rr.left + pad + box,
                                         rr.top + ((rr.bottom - rr.top) + box) / 2 };
                                DrawFrameControl(
                                    lpnmcd->nmcd.hdc, &cb, DFC_BUTTON,
                                    DFCS_BUTTONCHECK |
                                        (lpX->IsCheckedAt(static_cast<int>(
                                             lpnmcd->nmcd.dwItemSpec))
                                             ? DFCS_CHECKED
                                             : 0));
                            }
                        }
                        // review-07 X-14 (v2.10): skip the risk tints under
                        // high-contrast themes — fixed warm colours on an
                        // unpredictable background can be unreadable; the
                        // badge column carries the information anyway.
                        HIGHCONTRASTW hc{ sizeof(hc) };
                        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST,
                                                  sizeof(hc), &hc, 0) &&
                            (hc.dwFlags & HCF_HIGHCONTRASTON)) {
                            return CDRF_DODEFAULT;
                        }
                        // v2.24 (r7 X-2): rows the presenter marks as dead
                        // (history: [已释放] — permanently deleted) render in
                        // grey so a cleaned quarantine reads at a glance.
                        if (auto* pAny = ActivePresenter();
                            pAny && pAny->RowIsDimmed(lpnmcd->nmcd.dwItemSpec)) {
                            lpnmcd->clrText = GetSysColor(COLOR_GRAYTEXT);
                            return CDRF_NEWFONT;
                        }
                        auto* p = dynamic_cast<ListTabPresenter*>(ActivePresenter());
                        const ScanItem* it = p ? p->ItemAtRow(
                            static_cast<int>(lpnmcd->nmcd.dwItemSpec)) : nullptr;
                        if (it) {
                            if (it->riskLevel == RiskLevel::Advanced) {
                                lpnmcd->clrText = RGB(0xB2, 0x50, 0x00);
                            } else if (it->riskLevel == RiskLevel::InfoOnly) {
                                lpnmcd->clrText = RGB(0x88, 0x88, 0x88);
                            } else if (it->riskLevel == RiskLevel::Cautious &&
                                       !it->ruleId.empty()) {
                                lpnmcd->clrText = RGB(0x70, 0x5A, 0x00);
                            }
                        }
                        return CDRF_DODEFAULT;
                    }
                }
            } else if (nm->hwndFrom == h_.list &&
                       nm->code == LVN_GETDISPINFO) {
                // v2.15: virtual list — the active presenter supplies cells.
                // L-1 (round-5 07, CONFIRMED catastrophic): this branch
                // failed to apply via a scripted edit and every list page
                // rendered EMPTY while counts stayed non-zero. Applied with
                // the Edit tool and verified by grep.
                auto* di = reinterpret_cast<NMLVDISPINFOW*>(lp);
                if (auto* p = ActivePresenter()) {
                    if (!p->SupplyDispInfo(di)) di->item.mask = 0;
                } else {
                    di->item.mask = 0;
                }
            } else if (nm->hwndFrom == h_.list &&
                       nm->code == LVN_GETEMPTYMARKUP) {
                // V-A2: an empty page says WHY it's empty.
                auto* em = reinterpret_cast<NMLVEMPTYMARKUP*>(lp);
                switch (CurrentTab()) {
                    case TabId::Search:
                        wcscpy_s(em->szMarkup,
                                 L"输入关键词或点「快速筛选」开始搜索（Ctrl+K 命令面板）");
                        break;
                    case TabId::History:
                        wcscpy_s(em->szMarkup,
                                 L"暂无操作记录——清理或迁移后会显示在这里");
                        break;
                    case TabId::Software:
                        wcscpy_s(em->szMarkup,
                                 L"列表为空——点「扫描」读取本机已安装软件（只读清单，不会删除任何东西）");
                        break;
                    default:
                        wcscpy_s(em->szMarkup, L"列表为空——点「扫描」查看可清理项");
                        break;
                }
                em->dwFlags = EMF_CENTERED;
                return TRUE;
            } else if (nm->hwndFrom == h_.list && nm->code == NM_CLICK) {
                // v2.15: virtual checkbox semantics — toggle on state-icon
                // click (owner-data lists don't store state themselves).
                DWORD posClick = GetMessagePos();
                POINT ptClick{ GET_X_LPARAM(posClick), GET_Y_LPARAM(posClick) };
                ScreenToClient(h_.list, &ptClick);
                LVHITTESTINFO ht{}; ht.pt = ptClick;
                int row = ListView_SubItemHitTest(h_.list, &ht);
                if (row >= 0 && (ht.flags & LVHT_ONITEMSTATEICON)) {
                    if (auto* lp3 =
                            dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
                        lp3->ToggleCheckAt(row);
                        UpdateExecButton();
                    }
                }
            } else if (nm->hwndFrom == h_.list && nm->code == LVN_COLUMNCLICK) {
                auto nmlv = reinterpret_cast<LPNMLISTVIEW>(lp);
                if (auto* p = ActivePresenter()) p->OnColumnClick(nmlv->iSubItem);
            } else if (nm->hwndFrom == h_.tree &&
                       nm->code == TVN_ITEMEXPANDING) {
                // v2.23: lazy folder-tree expansion — unloaded nodes fetch
                // their children on the worker (see FolderTreePresenter).
                auto* nmtv = reinterpret_cast<LPNMTREEVIEW>(lp);
                if (nmtv->action == TVE_EXPAND) {
                    if (auto* p = ActivePresenter()) {
                        if (auto* ftp = dynamic_cast<FolderTreePresenter*>(p)) {
                            ftp->OnItemExpanding(nmtv->itemNew.hItem);
                        }
                    }
                }
            } else if (nm->hwndFrom == h_.tree && nm->code == NM_RCLICK) {
                if (auto* p = ActivePresenter()) {
                    auto* ftp = dynamic_cast<FolderTreePresenter*>(p);
                    if (ftp) ftp->OnContextMenu();
                }
            } else if (nm->hwndFrom == h_.list && nm->code == NM_RCLICK) {
                OnListContextMenu();   // REVIEW P2
            } else if (nm->hwndFrom == h_.tree && nm->code == NM_DBLCLK) {
                // REVIEW P3: double-click a folder = drill into it.
                if (auto* p = ActivePresenter()) {
                    auto* ftp = dynamic_cast<FolderTreePresenter*>(p);
                    if (!ftp) return 0;
                    DWORD pos = GetMessagePos();
                    POINT ptClient{ GET_X_LPARAM(pos), GET_Y_LPARAM(pos) };
                    ScreenToClient(h_.tree, &ptClient);
                    TVHITTESTINFO hti{}; hti.pt = ptClient;
                    HTREEITEM hItem = TreeView_HitTest(h_.tree, &hti);
                    if (!hItem) return 0;
                    // v2.23: lazy nodes carry no lParam index — ask the
                    // presenter for the item's path directly.
                    if (hti.flags & TVHT_ONITEMLABEL) {
                        auto path = ftp->PathOfItem(hItem);
                        if (!path.empty()) {
                            ftp->SetFocusRoot(path);
                            // review-07 X-11 (v2.10): say WHERE the view
                            // is now and how to get back.
                            ShowHint(L"ℹ 已下钻到 " + path.wstring() +
                                     L"（再点一次“扫描”返回全盘视图）");
                            OnScan();   // scan the drilled subtree
                        }
                    }
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            // v2.3: instant-search input (debounced) + match-path toggle.
            if (HIWORD(wp) == EN_CHANGE && LOWORD(wp) == IDC_EDIT_SEARCH) {
                SetTimer(hwnd_, TIMER_SEARCH_DEBOUNCE, 200, nullptr);
                return 0;
            }
            if (HIWORD(wp) == BN_CLICKED && LOWORD(wp) == IDC_CHK_MATCHPATH) {
                // REVIEW-UI P1 (04-2): gated like the debounce timer.
                if (taskMode_ == TaskMode::None) RunSearch();
                SaveSettings();   // v2.9: persist the toggle
                return 0;
            }
            // v2.29: a KPI tile / category bar of the 软件清单 strip.
            if (HIWORD(wp) == STN_CLICKED && LOWORD(wp) == IDC_LABEL_DASH) {
                OnSoftwareDashboardClick();
                return 0;
            }
            switch (LOWORD(wp)) {
                case IDC_BTN_SCAN:    OnScan(); break;
                case IDC_BTN_EXECUTE: OnExecute(); break;
                case IDC_BTN_QUICKFILTER:
                    OnQuickFilterMenu();
                    break;
                case IDC_ACCEL_PALETTE:
                    OnCommandPalette();
                    break;
                case IDC_BTN_UNDO:
                    if (CurrentTab() == TabId::History) {
                        static_cast<HistoryPresenter*>(
                            presenters_[static_cast<size_t>(TabId::History)].get())
                            ->UndoSelected();
                    }
                    break;
                case IDC_BTN_OPENLOC: OnOpenLocation(); break;
                case IDC_BTN_EMPTY_Q: OnEmptyQuarantine(); break;
                case IDC_BTN_CHOOSE_TARGET: OnChooseTarget(); break;
                case IDC_BTN_SETTINGS: OnSettings(); break;
                case IDC_BTN_DRIVES: OnChooseDrives(); break;
                case IDC_BTN_ABOUT:
                    OnAbout();
                    break;
                case IDC_CHK_ADVANCED:
                    useSymlink_ = (Button_GetCheck(h_.advancedChk) == BST_CHECKED);
                    SaveSettings();
                    break;
                case IDC_ACCEL_SELECTALL:
                    // review-07 X-2: with focus in an edit box Ctrl+A must
                    // select the TEXT, not flip every list checkbox.
                    if (HWND focus = GetFocus()) {
                        wchar_t cls[8] = {};
                        GetClassNameW(focus, cls, 8);
                        if (wcscmp(cls, L"Edit") == 0) {
                            SendMessageW(focus, EM_SETSEL, 0, -1);
                            break;
                        }
                    }
                    OnSelectAll();
                    break;
                // List context menu (REVIEW P2 / 07-X24).
                case IDM_LIST_OPEN:      OnOpenLocation(); break;
                case IDM_LIST_INFO:
                    if (auto* p = ActivePresenter()) {
                        int sel = ListView_GetNextItem(h_.list, -1, LVNI_SELECTED);
                        if (sel >= 0) p->OnItemActivated(sel);
                    }
                    break;
                case IDM_LIST_SELECTALL:
                case IDM_LIST_SELECTNONE: {
                    // v2.15: map-based bulk toggle (review-04 R-2's storm is
                    // structurally impossible now).
                    bool on = (LOWORD(wp) == IDM_LIST_SELECTALL);
                    if (auto* lp2 =
                            dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
                        lp2->SetAllChecked(on);
                    }
                    UpdateExecButton();
                    break;
                }
                case IDM_LIST_INVERT: {
                    // v2.22 (user request): 反选 — same map semantics.
                    if (HWND focus = GetFocus()) {   // mirror Ctrl+A's edit guard
                        wchar_t cls[8] = {};
                        GetClassNameW(focus, cls, 8);
                        if (wcscmp(cls, L"Edit") == 0) break;
                    }
                    if (auto* lp2 =
                            dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
                        lp2->InvertChecked();
                    }
                    UpdateExecButton();
                    break;
                }
                case IDM_LIST_CHECKEDFIRST: {
                    // v2.26: see ListTabPresenter::MoveCheckedToTop.
                    if (auto* lp2 =
                            dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
                        lp2->MoveCheckedToTop();
                    }
                    break;
                }
                case IDM_LIST_PREVIEW:   OnPreviewExecution(); break;
                case IDM_LIST_EXCLUDE:   OnExcludeSelected(); break;
                case IDM_LIST_VERIFY:    OnVerifyList(/*manual=*/true); break;
                // v2.29: 软件清单 commands
                case IDC_BTN_SW_EXPORT_JSON: OnSoftwareExportJson(); break;
                case IDC_BTN_SW_EXPORT_HTML: OnSoftwareExportHtml(); break;
                case IDC_BTN_SW_COMPARE:     OnSoftwareCompare(); break;
                case IDC_BTN_SW_CATEGORY:    OnSoftwareCategoryMenu(); break;
                case IDM_SW_OPEN_DIR:        OnSoftwareOpenDir(); break;
                case IDM_SW_CAT_CUSTOM:      OnSoftwareCustomCategory(); break;
                case IDM_SW_CAT_CLEAR:       OnSoftwarePickCategory(-1, false); break;
                // v2.30: 卸载 / 软件详情
                case IDC_BTN_SW_UNINSTALL:   OnSoftwareUninstall(); break;
                case IDM_SW_UNINSTALL:       OnSoftwareUninstall(); break;
                case IDM_SW_DETAIL:          OnSoftwareDetail(); break;
                default:
                    // IDM_SW_CAT_FIRST + i: a category from the picker or the
                    // 归类为 submenu. Which menu it was is remembered.
                    if (LOWORD(wp) >= IDM_SW_CAT_FIRST && LOWORD(wp) < IDM_SW_CAT_FIRST + 100) {
                        OnSoftwarePickCategory(static_cast<int>(LOWORD(wp)) - IDM_SW_CAT_FIRST,
                                               swMenuAssigns_);
                    }
                    break;
            }
            return 0;
        }
        case WM_APP_SCAN_PROGRESS:
            // REVIEW-UI P2 (L-13): wp = done, lp = total. A phase that knows
            // its totals switches the bar from marquee to a percentage; the
            // next indeterminate phase switches it back.
            if (lp > 0 && wp <= static_cast<unsigned long long>(lp)) {
                if (!progDeterminate_) {
                    SendMessageW(h_.progress, PBM_SETMARQUEE, FALSE, 0);
                    progDeterminate_ = true;
                }
                SendMessageW(h_.progress, PBM_SETPOS,
                             static_cast<int>(wp * 100 /
                                 static_cast<unsigned long long>(lp)), 0);
            } else if (progDeterminate_) {
                progDeterminate_ = false;
                SendMessageW(h_.progress, PBM_SETPOS, 0, 0);
                SendMessageW(h_.progress, PBM_SETMARQUEE, TRUE, 25);
            }
            UpdateStatusBar();
            return 0;
        case WM_APP_OP_PROGRESS:
            // Determinate execution progress (REVIEW P0-5 / 07-X8).
            SendMessageW(h_.progress, PBM_SETPOS, static_cast<int>(wp), 0);
            UpdateStatusBar();
            return 0;
        case WM_APP_SCAN_DONE:
            // review-04 R-4: drop stale completions from superseded tasks.
            if (wp != SessionService::Instance().CurrentTaskGen()) return 0;
            OnScanDone();
            if (probeStage_ == 0 && !probeQuery_.empty() &&
                VolumeIndex::AnyValid()) {
                probeStage_ = 1;
                MS_LOG_INFO(L"PROBE: starting search phase");
                SetWindowTextW(h_.editSearch, probeQuery_.c_str());
                RunSearch();
            }
            return 0;
        case WM_APP_TASK_STARTED:
            // An ExecutePlan launched outside OnExecute (folder-tree right
            // click) — lock the action matrix for it.
            // REVIEW-UI P1 (04-4): gate on IsBusy — if the worker already
            // finished (its OP_DONE was queued first), locking now would
            // deadlock the matrix forever.
            // R-4: plus the generation gate (stale START of an old task).
            if (wp == SessionService::Instance().CurrentTaskGen() &&
                SessionService::Instance().IsBusy()) {
                SetTaskBusy(TaskMode::Executing);
                UpdateStatusBar();
            }
            return 0;
        case WM_APP_OP_DONE:
            if (wp != SessionService::Instance().CurrentTaskGen()) return 0;
            OnPlanDone();
            return 0;
        case WM_APP_TREE_CHILDREN: {
            // v2.23: lazy expansion payload from the worker — LPARAM owns a
            // heap TreeChildren*; consume or drop it (never leak).
            auto* tc = reinterpret_cast<SessionService::TreeChildren*>(lp);
            std::unique_ptr<SessionService::TreeChildren> own(tc);
            if (CurrentTab() == TabId::FolderTree) {
                if (auto* p = ActivePresenter()) {
                    if (auto* ftp = dynamic_cast<FolderTreePresenter*>(p)) {
                        ftp->ApplyChildren(tc->parent, std::move(tc->items));
                    }
                }
            }
            SessionService::Instance().SetProgressText(L"");
            return 0;
        }
        case WM_APP_SEARCH_DONE:
            // REVIEW-UI P1 (04-1/U-1): async search completed on the worker.
            if (wp != SessionService::Instance().CurrentTaskGen()) return 0;
            if (CurrentTab() == TabId::Search) {
                if (auto* p = ActivePresenter()) p->Refresh();
                UpdateSearchStatus();
            }
            UpdateStatusBar();
            if (probeStage_ == 1) {
                // -probe self-test: report where the chain actually got.
                size_t rows = 0;
                if (auto* lp3 = dynamic_cast<ListTabPresenter*>(
                        presenters_[static_cast<size_t>(TabId::Search)].get())) {
                    rows = lp3->Snapshot().size();
                }
                size_t cells = 0;
                if (auto* sp = dynamic_cast<SearchPresenter*>(
                        presenters_[static_cast<size_t>(TabId::Search)].get())) {
                    cells = sp->CellCountForProbe();
                }
                // Probe numbers go to the LOG too — the popup can be
                // dismissed before anyone reads it.
                MS_LOG_INFO(
                    L"PROBE: total=%zu vols=%zu hits=%zu rows=%zu cells=%zu "
                    L"rawPdb=%zu rawE=%zu sample0='%s' sample5='%s' "
                    L"pass1=%zd firstPath='%s'",
                    VolumeIndex::TotalEntries(), VolumeIndex::ValidVolumeCount(),
                    rows, rows, cells,
                    VolumeIndex::For(L'C').DebugNameMatchCount(L"pdb"),
                    VolumeIndex::For(L'C').DebugNameMatchCount(L"e"),
                    VolumeIndex::For(L'C').DebugNameSample(0).c_str(),
                    VolumeIndex::For(L'C').DebugNameSample(5).c_str(),
                    static_cast<ptrdiff_t>(
                        VolumeIndex::For(L'C').DebugSearchPass1(L"pdb", false)),
                    VolumeIndex::For(L'C').DebugFirstPath(L"pdb").c_str());
                MessageBoxW(hwnd_,
                    FormatW(L"自检结果：\n索引条目 %s（%zu 个磁盘）\n查询“%s”命中 %zu 项\n快照行数 %zu\n渲染缓存 %zu 格\n\n原始名池含“pdb”：%zu 项；含“e”：%zu 项\n样本名：%s | %s\n\n原始>0 且命中=0 → Search 内部 Bug；原始=0 → 索引名池 Bug。",
                            FormatCount(VolumeIndex::TotalEntries()).c_str(),
                            VolumeIndex::ValidVolumeCount(),
                            probeQuery_.c_str(), rows, rows, cells,
                            VolumeIndex::For(L'C').DebugNameMatchCount(L"pdb"),
                            VolumeIndex::For(L'C').DebugNameMatchCount(L"e"),
                            VolumeIndex::For(L'C').DebugNameSample(0).c_str(),
                            VolumeIndex::For(L'C').DebugNameSample(5).c_str()).c_str(),
                    L"MiniSys 自检", MB_OK | MB_ICONINFORMATION);
                probeStage_ = 2;
            }
            return 0;
        case WM_APP_VERIFY_DONE:
            if (wp != SessionService::Instance().CurrentTaskGen()) return 0;
            OnVerifyDone(static_cast<TabId>(lp));
            UpdateStatusBar();
            return 0;
        case WM_APP_PREVIEW_DONE:
            if (wp != SessionService::Instance().CurrentTaskGen()) return 0;
            OnPreviewDone();
            UpdateStatusBar();
            return 0;
        case WM_APP_EXPORT_DONE:
            // v2.29: the 软件清单 export / migration compare job finished.
            if (wp != SessionService::Instance().CurrentTaskGen()) return 0;
            OnExportDone();
            UpdateStatusBar();
            return 0;
        case WM_APP_UNINSTALL_DONE:
            // v2.30: the uninstall run is over (its dialog showed the outcome).
            if (wp != SessionService::Instance().CurrentTaskGen()) return 0;
            OnUninstallDone();
            UpdateStatusBar();
            return 0;
        case WM_TIMER:
            // v2.3: search debounce elapsed — apply the query.
            if (wp == TIMER_SEARCH_DEBOUNCE) {
                KillTimer(hwnd_, TIMER_SEARCH_DEBOUNCE);
                // REVIEW-UI P1 (04-2): never touch the snapshot/results from
                // a timer while any task is live.
                if (taskMode_ == TaskMode::None) {
                    // v2.29: on 软件清单 the same box filters the page's rows.
                    if (CurrentTab() == TabId::Software) {
                        if (auto* sp = Software()) sp->SetTextFilter(EditText(h_.editSearch));
                    } else {
                        RunSearch();
                    }
                } else if (CurrentTab() == TabId::Software) {
                    // v2.30: the page's filter is a view over a finished scan.
                    // Dropping the edit here left the box empty and the list
                    // still filtered once the task (e.g. the rescan after an
                    // uninstall) ended — apply it then instead.
                    SetTimer(hwnd_, TIMER_SEARCH_DEBOUNCE, 200, nullptr);
                }
            } else if (wp == TIMER_SEARCH_RETRY) {
                // A previous search was still draining — try again.
                KillTimer(hwnd_, TIMER_SEARCH_RETRY);
                if (taskMode_ == TaskMode::None) RunSearch();
            } else if (wp == TIMER_IDLE_REFRESH) {
                // v2.5 cached results: while the user is away, refresh the
                // active tab's stale list in the background — the cache
                // stays accurate without anyone asking.
                OnIdleCheck();
            } else if (wp == TIMER_VERIFY_LIST) {
                KillTimer(hwnd_, TIMER_VERIFY_LIST);
                OnVerifyList(/*manual=*/false);
            } else if (wp == TIMER_SELFTEST && selfTest_) {
                KillTimer(hwnd_, TIMER_SELFTEST);
                RunSelfTest();
            } else if (wp == TIMER_TOUR && tourMode_) {
                // v2.13c: next tab in the visual-review walk.
                int cur = TabCtrl_GetCurSel(h_.tab);
                int next = (cur + 1) % static_cast<int>(TabId::Count);
                TabCtrl_SetCurSel(h_.tab, next);
                OnTabChanged();
            } else if (wp == TIMER_IDLE_COUNTDOWN) {
                // v2.10 (X-10): grace countdown for the idle rescan — any
                // global input since arming cancels it.
                KillTimer(hwnd_, TIMER_IDLE_COUNTDOWN);
                LASTINPUTINFO li{ sizeof(li) };
                if (idleCountdown_ <= 0 || !GetLastInputInfo(&li) ||
                    li.dwTime != idleArmInput_ || taskMode_ != TaskMode::None) {
                    idleCountdown_ = 0;
                    // X-29: leave a clean pane instead of the frozen countdown.
                    SessionService::Instance().SetProgressText(L"已取消空闲刷新");
                    UpdateStatusBar();
                    return 0;   // user came back — cancelled
                }
                --idleCountdown_;
                if (idleCountdown_ > 0) {
                    // X-29 (round-4 07): per-second text goes to the STATUS
                    // pane — the info dashboard must not churn (X-3 relapse).
                    SessionService::Instance().SetProgressText(
                        FormatW(L"空闲 %d 秒后自动刷新（动一下即取消）", idleCountdown_));
                    UpdateStatusBar();
                    SetTimer(hwnd_, TIMER_IDLE_COUNTDOWN, 1000, nullptr);
                    return 0;
                }
                SessionService::Instance().SetProgressText(L"系统空闲 — 自动刷新中…");
                UpdateStatusBar();
                OnScan();
            }
            return 0;
        case WM_ACTIVATE:
            // v2.7: coming back from Explorer after deleting things by
            // hand — verify the visible list shortly (debounced; a one-shot
            // timer so the activation burst doesn't run during redraw).
            if (LOWORD(wp) != WA_INACTIVE && HIWORD(wp) == 0) {
                // B-3: the user is back — idle maintenance yields at its
                // next checkpoint (their own scans are never cancelled).
                auto& svc = SessionService::Instance();
                if (svc.IsVerifying()) svc.CancelScan();
                SetTimer(hwnd_, TIMER_VERIFY_LIST, 400, nullptr);
            }
            return 0;
        case WM_CLOSE:
            SaveSettings();   // v2.9: keep query/tab/filters for next session
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(selfTest_ ? selfTestExit_ : 0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

void MainWindow::OnCreate() {
    // v2.25: decided FIRST — the very first OnTabChanged below must already
    // skip the index build and the settings write.
    selfTest_ = wcsstr(GetCommandLineW(), L"-selftest") != nullptr;
    h_ = CreateControls(hwnd_, hInst_);

    // v2.29: the strip shows the tabs in DISPLAY order, which is no longer
    // the enum order (TabId.h) — 软件清单 sits after 应用迁移.
    for (int i = 0; i < static_cast<int>(TabId::Count); ++i) {
        TCITEMW ti{}; ti.mask = TCIF_TEXT;
        ti.pszText = const_cast<LPWSTR>(TabName(TabFromDisplayIndex(i)));
        TabCtrl_InsertItem(h_.tab, i, &ti);
    }

    // ---- presenters + service wiring ----
    auto& svc = SessionService::Instance();
    svc.SetWindow(hwnd_);
    presenters_[static_cast<size_t>(TabId::Junk)]        = std::make_unique<JunkPresenter>(TabId::Junk, h_);
    presenters_[static_cast<size_t>(TabId::Search)]     = std::make_unique<SearchPresenter>(TabId::Search, h_);
    presenters_[static_cast<size_t>(TabId::LargeFiles)]  = std::make_unique<LargeFilesPresenter>(TabId::LargeFiles, h_);
    presenters_[static_cast<size_t>(TabId::Apps)]        = std::make_unique<AppsPresenter>(TabId::Apps, h_);
    presenters_[static_cast<size_t>(TabId::FolderTree)]  = std::make_unique<FolderTreePresenter>(h_, svc);
    presenters_[static_cast<size_t>(TabId::History)]     = std::make_unique<HistoryPresenter>(h_, svc);
    presenters_[static_cast<size_t>(TabId::Software)]    = std::make_unique<SoftwarePresenter>(h_);

    // ---- classic stock icons on the action buttons ----
    // REVIEW P2 (07-X13): the exec button deliberately has NO icon — it is
    // owner-drawn as the window's single accent (v2.21); the destructive
    // weight is carried by the confirm dialog instead.
    using icons::SetStockButtonIcon;
    SetStockButtonIcon(h_.scan,      SIID_FIND);         // 扫描 = 放大镜
    SetStockButtonIcon(h_.undo,      SIID_FOLDERBACK);   // 撤销 = 回退箭头
    SetStockButtonIcon(h_.emptyQ,    SIID_RECYCLERFULL); // 清空隔离区 = 回收站
    SetStockButtonIcon(h_.open,      SIID_FOLDEROPEN);   // 打开位置 = 打开的文件夹
    SetStockButtonIcon(h_.targetBtn, SIID_DRIVEFIXED);   // 迁移目标 = 硬盘
    // V-A8: the About button keeps NO icon — the saturated blue question
    // mark was the only stable saturated color on screen and stole
    // attention from semantic colors.

    // v2.9: restore persisted state FIRST (it re-selects the last active
    // tab and refills the search box), so the initial tab change renders
    // the right page.
    LoadSettings();   // REVIEW P2: restore persisted state + exclusions
    OnTabChanged();
    // v2.5 cached results: restore the last session's scan lists so tabs
    // open populated; each tab's staleness is judged separately and shown
    // ("上次扫描: …（缓存）"). v2.9: the search tab joins (query + results).
    // Execution re-verifies every item regardless.
    for (int i = 0; i < static_cast<int>(TabId::Count); ++i) {
        svc.TryLoadCachedResults(static_cast<TabId>(i));
    }
    // The active tab rendered before the cache load — re-render it now.
    if (auto* p = ActivePresenter()) p->Refresh();
    // v2.5: idle-time refresh cadence (see OnIdleCheck).
    SetTimer(hwnd_, TIMER_IDLE_REFRESH, 30 * 1000, nullptr);
    // v2.13c: `-tour` — automated visual-review walk. The app cycles its
    // own tabs every 4 s so a passive screenshot poller (tools/screenshot.ps1)
    // captures every page without any input injection (which UIPI forbids
    // against an elevated window anyway). Review mode only; close the
    // window to stop.
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            for (int i = 0; i < argc; ++i) {
                if (_wcsicmp(argv[i], L"-tour") == 0) {
                    tourMode_ = true;
                    SetTimer(hwnd_, TIMER_TOUR, 4000, nullptr);
                }
                if (_wcsicmp(argv[i], L"-selftest") == 0) {
                    // v2.25: runs once the window is shown; see RunSelfTest.
                    SetTimer(hwnd_, TIMER_SELFTEST, 500, nullptr);
                }
                if (_wcsicmp(argv[i], L"-probe") == 0 && i + 1 < argc) {
                    probeQuery_ = argv[i + 1];
                    ++i;
                    // The probe waits for an index build; make sure one
                    // actually starts regardless of the restored tab.
                    TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(TabId::Search));
                    OnTabChanged();
                }
            }
            LocalFree(argv);
        }
    }
    UpdateStatusBar();
    UpdateExecButton();
}

void MainWindow::OnSize() {
    RECT rc; GetClientRect(hwnd_, &rc);
    LayoutWindow(h_, rc.right, rc.bottom,
                 CurrentTab() == TabId::LargeFiles,
                 CurrentTab() == TabId::Search,
                 DrivePickerVisible(),
                 CurrentTab() == TabId::Software);
    // v2.5: the progress bar overlays the 4th status pane — reposition it
    // whenever the parts move.
    UpdateStatusBar();
}

TabId MainWindow::CurrentTab() const {
    // v2.29: the tab control's index is a DISPLAY slot, not the TabId value.
    return TabFromDisplayIndex(TabCtrl_GetCurSel(h_.tab));
}

TabPresenter* MainWindow::ActivePresenter() const {
    auto t = CurrentTab();
    // REVIEW P0-5 (04-R3): TabCtrl_GetCurSel returns -1 for an empty tab
    // control; cast-to-size_t of -1 indexed past the array.
    if (t < TabId::Junk || t >= TabId::Count) return nullptr;
    return presenters_[static_cast<size_t>(t)].get();
}

SoftwarePresenter* MainWindow::Software() const {
    return dynamic_cast<SoftwarePresenter*>(
        presenters_[static_cast<size_t>(TabId::Software)].get());
}

// v2.6: one-click search filter presets (.pdb / .obj / Debug 文件夹 …).
// Selecting one rewrites the query's filter token (same category replaced,
// other categories and free text preserved) and runs the search.
void MainWindow::OnQuickFilterMenu() {
    struct QF { int id; const wchar_t* label; const wchar_t* token; };
    static const QF kPresets[] = {
        { IDM_QF_PDB,       L"调试符号  .pdb",                          L"ext:pdb" },
        { IDM_QF_OBJ,       L"编译中间文件  .obj",                       L"ext:obj" },
        { IDM_QF_BUILD_TMP, L"链接/构建临时  .ilk;.idb;.tlog",          L"ext:ilk;idb;tlog;lastbuildstate" },
        { IDM_QF_PCH,       L"预编译头  .ipch;.pch",                     L"ext:ipch;pch" },
        { 0, nullptr, nullptr },
        { IDM_QF_DIR_DEBUG,   L"Debug 文件夹",   L"folder:debug" },
        { IDM_QF_DIR_RELEASE, L"Release 文件夹", L"folder:release" },
        { IDM_QF_DIR_BIN,     L"bin 文件夹",     L"folder:bin" },
        { IDM_QF_DIR_OBJ,     L"obj 文件夹",     L"folder:obj" },
        { 0, nullptr, nullptr },
        { IDM_QF_EXE,     L"安装包/程序  .exe;.msi",   L"ext:exe;msi" },
        { IDM_QF_ARCHIVE, L"压缩包  .zip;.rar;.7z",    L"ext:zip;rar;7z" },
        { IDM_QF_VIDEO,   L"视频  .mp4;.mkv;.avi",     L"ext:mp4;mkv;avi" },
        { IDM_QF_IMAGE,   L"图片  .jpg;.png;.bmp",     L"ext:jpg;jpeg;png;bmp" },
        { IDM_QF_AUDIO,   L"音频  .mp3;.flac;.wav",    L"ext:mp3;flac;wav" },
        { IDM_QF_DOC,     L"文档  .doc;.xls;.pdf",     L"ext:doc;docx;xls;xlsx;pdf" },
        { 0, nullptr, nullptr },
        { IDM_QF_CLEAR,   L"清除全部过滤条件",  L"" },
    };

    HMENU m = CreatePopupMenu();
    wchar_t cur[512] = {};
    GetWindowTextW(h_.editSearch, cur, 512);
    std::wstring curLower = ToLower(cur);
    for (const auto& p : kPresets) {
        if (!p.label) {
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        } else {
            // review-07 X-8: mark the active preset so "what am I filtering
            // by" is visible on the menu itself.
            UINT flags = MF_STRING;
            if (p.token[0] &&
                curLower.find(ToLower(p.token)) != std::wstring::npos) {
                flags |= MF_CHECKED;
            }
            AppendMenuW(m, flags, p.id, p.label);
        }
    }
    RECT rc{};
    GetWindowRect(h_.btnQuickFilter, &rc);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                             rc.left, rc.bottom, 0, hwnd_, nullptr);
    DestroyMenu(m);
    if (!cmd) return;

    wchar_t buf[512] = {};
    GetWindowTextW(h_.editSearch, buf, 512);
    for (const auto& p : kPresets) {
        if (p.id != cmd) continue;
        if (cmd == IDM_QF_CLEAR) {
            // Strip ALL filter tokens, keep the free text.
            std::wstring free;
            VolumeIndex::ParseFilterTerms(buf, free);
            SetWindowTextW(h_.editSearch, free.c_str());
        } else {
            SetWindowTextW(h_.editSearch,
                VolumeIndex::ToggleQueryToken(buf, p.token).c_str());
        }
        break;
    }

    if (taskMode_ == TaskMode::None) {
        // review-07 X-8: SetWindowText above fired EN_CHANGE which armed the
        // 200 ms debounce — kill it or the query runs twice (the second run
        // cancelling and restarting the first for nothing).
        KillTimer(hwnd_, TIMER_SEARCH_DEBOUNCE);
        RunSearch();
    } else {
        // Index still building (most common busy case here) — OnScanDone
        // re-applies the (now non-empty) query when it lands.
        ShowHint(L"ℹ 索引构建中，完成后将自动应用该筛选。");
    }
}

// v2.7: sync the visible list with reality after out-of-tool deletions.
// v2.8: the disk checks run on the worker (attribute queries against
// hundreds of rows would stutter the UI); WM_APP_VERIFY_DONE applies.
void MainWindow::OnVerifyList(bool manual) {
    if (taskMode_ != TaskMode::None) return;
    auto t = CurrentTab();
    // v2.29: 软件清单 rows are registry entries, not files — nothing to verify. (v2.30: uninstall runs the vendor's own uninstaller instead.)
    if (t == TabId::History || t == TabId::FolderTree || t == TabId::Software) {
        if (manual) ShowHint(L"ℹ 本页无需校验。");
        return;
    }
    auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter());
    if (!lp) return;
    std::vector<std::wstring> paths;
    for (const auto& it : lp->Snapshot()) paths.push_back(it.path.wstring());
    if (!SessionService::Instance().VerifyPathsAsync(t, std::move(paths))) {
        if (manual) ShowHint(L"ℹ 已有任务在进行中，请稍候。");
    }
}

// v2.8: worker verify finished — prune the ghost rows (even if the user
// switched tabs meanwhile; the presenter outlives the switch).
// R-4 (round-4 04): the tab arrives in LPARAM (idle maintenance posts one
// VERIFY_DONE per pruned tab — a single shared slot got overwritten).
void MainWindow::OnVerifyDone(TabId tab) {
    auto& svc = SessionService::Instance();
    auto dead = svc.LastDeadPaths(tab);
    // review-07 X-3: nothing removed → silent success (pane2 already says
    // "校验完成"). This used to clobber the info dashboard on EVERY Alt-Tab.
    if (dead.empty()) return;
    if (tab < TabId::Junk || tab >= TabId::Count) return;
    auto* lp = dynamic_cast<ListTabPresenter*>(
        presenters_[static_cast<size_t>(tab)].get());
    if (!lp) return;
    // review-04 R-1: the user may have switched tabs while the verify ran —
    // only the ACTIVE tab may render into the shared ListView; a background
    // tab prunes silently and shows its updated list on next activation.
    bool active = (CurrentTab() == tab);
    size_t removed = lp->ApplyDeadPaths(dead, /*render=*/active);
    if (removed > 0) {
        ShowHint(FormatW(L"ℹ 已移除 %zu 项（在磁盘上已不存在，可能已被手动删除）。", removed));
        if (active) UpdateExecButton();
    }
}

// v2.8: worker preview finished — show the dry-run report.
void MainWindow::OnPreviewDone() {
    const auto& rpt = SessionService::Instance().LastPreview();
    std::wstring content = FormatW(L"通过安全闸：%d 项（可执行）\n被拒：%d 项\n\n%s",
                                   rpt.pass, rpt.denied, rpt.details.c_str());
    MessageBoxW(hwnd_, content.c_str(), L"预览执行（不会做任何更改）",
                MB_OK | MB_ICONINFORMATION);
}

// v2.10 (review-07 blueprint #5): Ctrl+K command palette — every buried
// action at zero depth.
void MainWindow::OnCommandPalette() {
    std::vector<palette::Command> cmds;
    auto add = [&](const wchar_t* name, std::function<void()> run) {
        cmds.push_back({ name, std::move(run) });
    };

    bool searchTab = (CurrentTab() == TabId::Search);
    add(searchTab ? L"重建索引" : L"扫描当前页（F5）", [this] { OnScan(); });
    add(L"刷新列表 — 移除已手动删除的项", [this] { OnVerifyList(true); });
    add(L"全选 / 全不选切换（Ctrl+A）", [this] { OnSelectAll(); });
    add(L"反选 — 勾选 ↔ 未勾选（Ctrl+I）", [this] {
        if (auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
            lp->InvertChecked();
            UpdateExecButton();
        }
    });
    add(L"预览执行 — 安全闸检查", [this] { OnPreviewExecution(); });
    add(L"设置 — 扫描范围与操作直达…", [this] { OnSettings(); });
    add(L"清空隔离区（旧数据）…", [this] { OnEmptyQuarantine(); });
    add(L"关于 MiniSys", [this] { OnAbout(); });
    add(L"信任并签名旧记录…", [this] {
        // v2.14 (T-A1): upgrade path — legacy unsigned records are undo-
        // blocked by default; the admin explicitly adopts the ones whose
        // quarantine target sits under a MiniSys.Quarantine root.
        if (dialogs::ConfirmTask(hwnd_, L"信任旧记录",
                L"为升级前的旧操作记录补加防伪签名？",
                L"仅会对隔离区目标位于 MiniSys.Quarantine 目录下的旧记录签名；"
                L"签名后这些记录恢复可撤销。请确认这些记录确实由本工具生成。",
                /*warning=*/true, L"信任并签名")) {
            size_t n = OperationLog::Instance().SignUnsignedLegacy();
            ShowHint(n ? FormatW(L"✓ 已为 %zu 条旧记录签名，恢复可撤销。", n)
                       : L"ℹ 没有可签名的旧记录。");
        }
    });

    struct TabCmd { const wchar_t* name; TabId tab; };
    static const TabCmd kTabs[] = {
        { L"切换到 垃圾清理",   TabId::Junk },
        { L"切换到 文件搜索",   TabId::Search },
        { L"切换到 大文件/去重", TabId::LargeFiles },
        { L"切换到 应用迁移",   TabId::Apps },
        { L"切换到 软件清单",   TabId::Software },
        { L"切换到 文件夹分析", TabId::FolderTree },
        { L"切换到 操作历史",   TabId::History },
    };
    for (const auto& t : kTabs) {
        add(t.name, [this, tab = t.tab] {
            TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(tab));   // v2.29: display slot
            OnTabChanged();
        });
    }
    // v2.29: the 软件清单 page's exports, reachable from anywhere.
    add(L"软件清单 — 导出清单 JSON（换机时带走）", [this] {
        TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(TabId::Software));
        OnTabChanged();
        OnSoftwareExportJson();
    });
    add(L"软件清单 — 导出分析报表 HTML", [this] {
        TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(TabId::Software));
        OnTabChanged();
        OnSoftwareExportHtml();
    });
    add(L"软件清单 — 迁移对比（新旧电脑逐项核对）", [this] {
        TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(TabId::Software));
        OnTabChanged();
        OnSoftwareCompare();
    });

    // Quick filters jump to the search tab and apply the token.
    auto quickFilter = [this](const wchar_t* token) {
        TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(TabId::Search));
        OnTabChanged();
        wchar_t buf[512] = {};
        GetWindowTextW(h_.editSearch, buf, 512);
        SetWindowTextW(h_.editSearch,
            VolumeIndex::ToggleQueryToken(buf, token).c_str());
        KillTimer(hwnd_, TIMER_SEARCH_DEBOUNCE);
        if (taskMode_ == TaskMode::None) RunSearch();
    };
    add(L"筛选：调试符号 .pdb", [quickFilter] { quickFilter(L"ext:pdb"); });
    add(L"筛选：编译中间文件 .obj", [quickFilter] { quickFilter(L"ext:obj"); });
    add(L"筛选：Debug 文件夹", [quickFilter] { quickFilter(L"folder:debug"); });
    add(L"筛选：bin 文件夹", [quickFilter] { quickFilter(L"folder:bin"); });

    palette::Show(hwnd_, cmds);
}

// v2.25 (user request): 设置 — the one menu that owns WHAT the app operates
// on (fixed-drive checkboxes generated from the drives actually present,
// default all checked; optional extra folders/files) and offers direct
// access to every operation page. Replaces both the old LargeFiles-only
// drive edit and the v2.12 dev-cache roots editor (whose paths folded into
// the global scope at Settings::Load).
void MainWindow::OnSettings() {
    auto res = settings_dlg::Show(hwnd_, hInst_,
                                  settings_.scopeDrives, settings_.scopePaths);
    if (!res.ok) return;

    // v2.28 merge: the 扫描盘 picker's in-memory state is the single LIVE
    // source — sync it from the dialog BEFORE SaveSettings (which derives
    // both settings keys from TabPresenter::ScanDrives).
    {
        std::vector<std::wstring> sel;
        const auto fixed = EnumerateDrives();
        for (wchar_t ch : res.drives) {
            wchar_t l = ::towupper(ch);
            if (l < L'A' || l > L'Z') continue;
            wchar_t rootBuf[4] = { l, L':', L'\\', 0 };
            std::wstring root(rootBuf);
            for (const auto& f : fixed) {
                if (IEquals(f, root)) { sel.push_back(root); break; }
            }
        }
        TabPresenter::SetScanDrives(std::move(sel));
        UpdateDrivesButton();
    }

    bool drivesChanged = (settings_.scopeDrives != res.drives);
    settings_.scopeDrives = res.drives;
    settings_.scopePaths = res.paths;
    SaveSettings();

    // A narrowed scope must not leave a stale search index for the dropped
    // drives answering queries (Scope::DriveSelected also filters hits, this
    // is the second layer).
    if (drivesChanged) {
        for (const auto& root : EnumerateDrives()) {
            if (root.empty()) continue;
            wchar_t l = ::towupper(root[0]);
            if (!Scope::DriveSelected(l)) {
                VolumeIndex::For(l).Invalidate();
            }
        }
    }

    std::wstring note = L"✓ 已保存扫描范围: " + Scope::Describe();
    if (res.droppedPaths > 0) {
        note += FormatW(L"（忽略了 %zu 个无效/不存在的路径）", res.droppedPaths);
    }
    note += drivesChanged
        ? L"。范围变化后请重新扫描/重建索引。"
        : L"。";
    ShowHint(note);

    if (res.switchTab >= 0 && res.switchTab < static_cast<int>(TabId::Count)) {
        TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(static_cast<TabId>(res.switchTab)));
        OnTabChanged();
    } else {
        OnTabChanged();   // refresh the scope-aware tab descriptions
    }
}
std::wstring MainWindow::ComposeScanTimeLine() const {
    auto& svc = SessionService::Instance();
    uint64_t at = svc.LastScanAt(CurrentTab());
    if (at == 0) return {};
    std::wstring line = L"上次扫描: " + FormatAge(at);
    if (svc.ResultsFromCache(CurrentTab())) line += L"（上次会话的缓存结果）";
    // v2.26: say WHICH drives that scan covered, and flag a stale list when
    // the 扫描盘 has been changed since (the list still shows the old scope).
    const auto& sc = scanScope_[static_cast<size_t>(CurrentTab())];
    if (sc.known) {
        line += L" · 范围: " + (!sc.drives.empty() ? sc.drives
                                 : (CurrentTab() == TabId::Apps ? std::wstring(L"系统盘")
                                                                : std::wstring(L"全部固定盘")));
        if (sc.drives != FormatDriveList(TabPresenter::ScanDrives())) {
            line += L"（⚠ 扫描盘已更改，点“扫描”刷新）";
        }
    }
    // v2.29: the read-only page re-verifies nothing — say so instead of the
    // execute-time promise.
    line += (CurrentTab() == TabId::Software) ? L" — 只读清单，点“扫描”刷新。\n"
                                              : L" — 执行前会逐项复验文件是否已变化。\n";
    return line;
}

void MainWindow::RefreshInfoCard() {
    SetWindowTextW(h_.info, (ComposeScanTimeLine() + tabInfoText_).c_str());
    OnSize();   // the strip's height follows its text
}

// v2.5 cached results: while the user has been idle for 5+ minutes and the
// active tab's data is older than 30 minutes, rescan it automatically.
// review-07 X-10 (v2.10): with a 10 s grace countdown — any input anywhere
// in the system cancels, so the rescan never ambushes a returning user.
void MainWindow::OnIdleCheck() {
    if (taskMode_ != TaskMode::None) return;
    if (idleCountdown_ > 0) return;   // countdown already armed
    LASTINPUTINFO li{ sizeof(li) };
    if (!GetLastInputInfo(&li)) return;
    DWORD idleMs = GetTickCount() - li.dwTime;
    if (idleMs < 5u * 60u * 1000u) return;
    if (!IsWindowVisible(hwnd_)) return;

    auto t = CurrentTab();
    if (t != TabId::Junk && t != TabId::LargeFiles && t != TabId::Apps &&
        t != TabId::FolderTree) {
        return;
    }
    auto& svc = SessionService::Instance();
    uint64_t at = svc.LastScanAt(t);
    uint64_t ageMs = 0;
    if (at != 0) {
        FILETIME ftNow{};
        SYSTEMTIME st{};
        GetLocalTime(&st);
        SystemTimeToFileTime(&st, &ftNow);
        uint64_t now = (static_cast<uint64_t>(ftNow.dwHighDateTime) << 32) |
                       ftNow.dwLowDateTime;
        ageMs = (now > at) ? (now - at) / 10000 : 0;
    }
    if (at != 0 && ageMs < 30ULL * 60 * 1000) {
        // v2.11: not stale enough for a full rescan, but stale enough for
        // idle maintenance — journal deltas + ghost prune through the index
        // (near-zero cost, keeps every tab's data fresh without rescanning).
        // B-3 (review-03, CONFIRMED): no cooldown + no cancel path meant
        // the 30 s tick re-fired maintenance forever while idle, and the
        // returning user could neither cancel it nor start their own work.
        // Now: ≥15 min between runs, and WM_ACTIVATE cancels a running one.
        if (ageMs >= 10ULL * 60 * 1000 &&
            GetTickCount64() - lastIdleMaintTick_ > 15ULL * 60 * 1000) {
            lastIdleMaintTick_ = GetTickCount64();
            svc.IdleMaintenanceAsync();
        }
        return;
    }

    idleCountdown_ = 10;
    idleArmInput_ = li.dwTime;
    SessionService::Instance().SetProgressText(L"空闲 10 秒后自动刷新（动一下即取消）");
    UpdateStatusBar();
    SetTimer(hwnd_, TIMER_IDLE_COUNTDOWN, 1000, nullptr);
}

void MainWindow::OnTabChanged() {
    auto t = CurrentTab();
    bool isHistory    = (t == TabId::History);
    bool isFolderTree = (t == TabId::FolderTree);
    bool isApps       = (t == TabId::Apps);
    bool isLargeFiles = (t == TabId::LargeFiles);
    bool isSearch     = (t == TabId::Search);
    bool isSoftware   = (t == TabId::Software);
    bool isScanTab    = !isHistory && !isFolderTree && !isSoftware;

    // v2.29: the 软件清单 filter shares the search box with the search tab.
    // Swap the two texts so neither page sees — or persists — the other's.
    // (EN_CHANGE arms the search debounce; it is disarmed right after.)
    if (auto* sp = Software()) {
        if (isSoftware && prevTab_ != TabId::Software) {
            searchBoxText_ = EditText(h_.editSearch);
            SetWindowTextW(h_.editSearch, sp->TextFilter().c_str());
            SetWindowTextW(h_.lblSearch, L"筛选:");
            SendMessageW(h_.editSearch, EM_SETCUEBANNER, TRUE,
                         reinterpret_cast<LPARAM>(L"筛选名称 / 发布者 / 版本 / 安装位置"));
            KillTimer(hwnd_, TIMER_SEARCH_DEBOUNCE);
        } else if (!isSoftware && prevTab_ == TabId::Software) {
            sp->SetTextFilter(EditText(h_.editSearch));
            SetWindowTextW(h_.editSearch, searchBoxText_.c_str());
            SetWindowTextW(h_.lblSearch, L"搜索:");
            SendMessageW(h_.editSearch, EM_SETCUEBANNER, TRUE,
                         reinterpret_cast<LPARAM>(
                             L"输入关键词，或点右侧“快速筛选”一键过滤"));
            KillTimer(hwnd_, TIMER_SEARCH_DEBOUNCE);
        }
    }

    // Main action buttons. 软件清单 is read-only: no 执行, no 打开所在位置.
    ShowWindow(h_.scan,   (isScanTab || isFolderTree || isSoftware) ? SW_SHOW : SW_HIDE);
    ShowWindow(h_.exec,   isScanTab ? SW_SHOW : SW_HIDE);
    ShowWindow(h_.undo,   isHistory ? SW_SHOW : SW_HIDE);
    ShowWindow(h_.emptyQ, isHistory ? SW_SHOW : SW_HIDE);
    ShowWindow(h_.open,   isScanTab ? SW_SHOW : SW_HIDE);

    // Apps-only controls
    ShowWindow(h_.targetBtn,   isApps ? SW_SHOW : SW_HIDE);
    ShowWindow(h_.advancedChk, isApps ? SW_SHOW : SW_HIDE);

    // v2.29: 软件清单 controls
    for (HWND h : { h_.swExportJson, h_.swExportHtml, h_.swCompare, h_.swCategory,
                    h_.swUninstall, h_.dash }) {
        ShowWindow(h, isSoftware ? SW_SHOW : SW_HIDE);
    }

    // Search row (v2.3) / LargeFiles settings panel
    // v2.25: btnQuickFilter was missing here since v2.6 — it stayed visible
    // on every other tab once the search row had positioned it (found by
    // -selftest: it floated beside the drive picker and over the History
    // info card).
    for (HWND h : { h_.chkMatchPath, h_.btnQuickFilter }) {
        ShowWindow(h, isSearch ? SW_SHOW : SW_HIDE);
    }
    for (HWND h : { h_.lblSearch, h_.editSearch }) {
        ShowWindow(h, (isSearch || isSoftware) ? SW_SHOW : SW_HIDE);
    }
    for (HWND h : { h_.lblMinSize, h_.editMinSize, h_.lblMinSizeUnit,
                    h_.lblFileType, h_.editFileType }) {
        ShowWindow(h, isLargeFiles ? SW_SHOW : SW_HIDE);
    }
    // v2.25: the 扫描盘 picker serves 大文件 / 应用迁移 / 文件夹分析.
    ShowWindow(h_.btnDrives, DrivePickerVisible() ? SW_SHOW : SW_HIDE);
    UpdateDrivesButton();   // the default scope differs per tab

    // v2.21 (简洁美观): the 按大小/按时间排序 toolbar buttons are GONE —
    // they duplicated the (arrow-annotated) column-header sorting that the
    // hint text already teaches; the row reads far cleaner without them.

    // Content areas
    ShowWindow(h_.list, !isFolderTree ? SW_SHOW : SW_HIDE);
    ShowWindow(h_.tree, isFolderTree  ? SW_SHOW : SW_HIDE);

    if (auto* p = ActivePresenter()) p->OnActivate();

    // REVIEW-UI P1 (L-25): the scan button on the search tab rebuilds the
    // index — relabel it.
    SetWindowTextW(h_.scan, t == TabId::Search ? L"重建索引" : L"扫描");
    // REVIEW-UI P1 (L-3): remember the static per-tab description so
    // OnScanDone can compose dashboard + notices + description in order.
    // v2.25: permanent-delete wording everywhere + scope-aware lines
    // (Scope::Describe(), from the 设置 dialog).
    switch (t) {
        case TabId::Junk:
            tabInfoText_ =
                L"扫描系统/浏览器/开发缓存等可清理项；勾选后执行将直接永久删除（不进回收站、不进隔离区），空间立即释放；点列标题排序。\n"
                L"· 含程序员构建缓存（bin/obj/.vs/ipch/x64 等，仅限项目目录内；24 小时内编译过的跳过）。\n"
                L"⚠ 危险项（清空回收站、WinSxS 等）默认不勾选；执行前会逐项复验文件是否已变化，变化即跳过。";
            break;
        case TabId::Search: {
            tabInfoText_ =
                L"输入即搜（多词为“并且”，支持 * ? 通配符，Enter 立即刷新）；双击定位文件，勾选后可永久删除；点列标题排序。\n"
                L"· 点“快速筛选”一键过滤：.pdb / .obj / Debug 文件夹等；手动过滤词：folder: / file: / ext:cpp;h。\n";
            tabInfoText_ += L"ℹ 范围：" + Scope::Describe() +
                L"的文件索引（可在“设置”中调整）；上次的搜索词与结果会原样恢复；系统空闲时自动增量维护。";
            break;
        }
        case TabId::LargeFiles: {
            tabInfoText_ =
                L"按最小大小与文件类型（.ext;..）查找大文件与重复文件（范围见“扫描盘”/“设置”）；点列标题排序。\n";
            tabInfoText_ += L"ℹ 范围：" + Scope::Describe() +
                L"（可在“扫描盘”或“设置”中调整，还可添加指定文件夹/文件）。\n"
                L"⚠ 重复文件默认保留最新一份、预选其余副本（版本库 .git 内部文件不参与，风险列标出仓库数据）；"
                L"执行将永久删除，整组全选时自动保留最新一份；执行前逐项复验。";
            break;
        }
        case TabId::Apps:
            tabInfoText_ =
                L"扫描“扫描盘”上已安装的应用；先点“选择迁移目标盘…”，勾选后执行迁移，原位置以 Junction 保持可用。\n"
                L"⚠ 迁移目标必须与应用所在盘不同；迁移前自动检查目标空间与文件占用；UWP/商店应用不支持迁移，已自动排除。";
            break;
        case TabId::FolderTree: {
            tabInfoText_ =
                L"按所选“扫描盘”显示顶层文件夹及其大小，快速定位空间大户。\n";
            tabInfoText_ += L"ℹ 范围：" + Scope::Describe() +
                L"（可在“扫描盘”或“设置”中调整）。\n"
                L"⚠ 右键文件夹可永久删除（不可撤销），系统目录受保护名单拦截。";
            break;
        }
        case TabId::History:
            tabInfoText_ =
                L"操作历史：应用迁移与旧版隔离记录可一键撤销；v2.25 起的清理为永久删除，不可撤销。\n"
                L"⚠ 旧“隔离区”（各盘 MiniSys.Quarantine）可在本页清空以释放空间；撤销时若原路径已被占用，文件将还原为 *.restored。";
            break;
        case TabId::Software:
            // v2.29. Three lines: the card has a 6-line cap and at the minimum
            // window size every line costs the list 19 px (the layout audit
            // wants 150 px of list). v2.31: the ≈ of a fallback install date.
            tabInfoText_ =
                L"读取本机已安装软件（注册表卸载项 + 商店应用）和运行时安装的包与扩展，按分类展示、导出报表；「卸载…」逐项确认后调用其自己的卸载命令。\n"
                L"· 「参考」列：卸载方式、是否在运行、开机自启、已装天数；筛选框可直接输入这些词（如「运行中」）。双击一行看详情。\n"
                L"· 「安装日期」前的 ≈ 是参考日期：安装目录的创建时间，或注册表项最后写入的时间。有选中行时只卸载选中行，否则卸载筛选出的全部。";
            break;
        default: tabInfoText_.clear(); break;
    }
    // v2.5: provenance line for tabs with cached/persisted results.
    SetWindowTextW(h_.info, (ComposeScanTimeLine() + tabInfoText_).c_str());

    if (t == TabId::Search) {
        // v2.3: auto-build the index on first visit.
        // REVIEW-UI P1 (L-5): Indexing mode — tabs stay switchable.
        if (!VolumeIndex::AnyValid() && !selfTest_ &&   // -selftest: no disk walk
            !SessionService::Instance().IsBusy()) {
            if (SessionService::Instance().BuildIndexAsync()) {
                SetTaskBusy(TaskMode::Indexing);
            }
        } else {
            // v2.9: opening the tab NEVER re-runs the search — the cached
            // rows from the last query display as-is (restore-on-open);
            // Enter in the box or editing the query refreshes explicitly.
            UpdateSearchStatus();
        }
    }
    if (auto* p = ActivePresenter()) p->Refresh();
    UpdateStatusBar();
    UpdateExecButton();
    SessionService::Instance().SetProgressText(L"就绪");   // V-R6: no cross-page residue
    UpdateStatusBar();
    SaveSettings();   // v2.9: remember the active tab
    // Re-layout for the new tab (settings row shown/hidden dynamically).
    OnSize();
    prevTab_ = t;     // v2.29: the search-box swap needs to know where we came from
}

void MainWindow::UpdateStatusBar() {
    // Four status-bar parts: disk | quarantine/migrate-target | progress
    // text | (empty strip the progress BAR overlays — v2.5: the bar used to
    // float over the list's scrollbar at the bottom-right).
    // v2.25: on the tabs that use the 扫描盘 picker the first pane shows the
    // SELECTED drives' free space (compact); with the default selection, and
    // on every other tab, it is the system drive as before. Computed first —
    // more than two drives widen the pane.
    std::wstring disk;
    int shownDrives = 0;
    if (DrivePickerVisible()) {
        for (const auto& root : TabPresenter::ScanDrives()) {
            DiskSpace d;
            if (!QueryDiskSpace(root, d)) continue;
            disk += shownDrives ? L"  ·  " : L" ";
            disk += FormatW(L"%s 可用 %s", root.substr(0, 2).c_str(),
                            FormatSize(d.freeBytes).c_str());
            ++shownDrives;
        }
    }
    if (shownDrives == 0) {
        DiskSpace ds;
        if (QueryDiskSpace(SystemDriveRoot(), ds)) {
            disk = FormatW(L" 系统盘 %s  可用 %s / 共 %s",
                SystemDriveRoot().c_str(),
                FormatSize(ds.freeBytes).c_str(),
                FormatSize(ds.totalBytes).c_str());
        }
    }

    RECT rc; GetClientRect(h_.status, &rc);
    int W = rc.right;
    int barW = UiScale(hwnd_, 220);
    int widen = shownDrives > 2 ? (shownDrives - 2) * UiScale(hwnd_, 120) : 0;
    int e0 = UiScale(hwnd_, 340) + widen, e1 = UiScale(hwnd_, 660) + widen;
    if (e1 > W - barW - 160) { e0 = W / 4; e1 = W / 2; }
    int e2 = (W - barW > e1 + 40) ? (W - barW) : (3 * W / 4);
    int edges[4] = { e0, e1, e2, -1 };
    SendMessageW(h_.status, SB_SETPARTS, 4, reinterpret_cast<LPARAM>(edges));
    std::wstring mid;
    // REVIEW P0-6 (07-X22): the migrate target used to displace the
    // quarantine usage permanently — show it only where it matters.
    if (CurrentTab() == TabId::Apps && !migrateTargetRoot_.empty()) {
        mid = L" 迁移目标: " + migrateTargetRoot_;
    } else if (auto q = SessionService::Instance().QuarantineUsageText(); !q.empty()) {
        mid = L" " + q;
    }
    std::wstring prog = L" " + SessionService::Instance().ProgressText();

    SendMessageW(h_.status, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(disk.c_str()));
    SendMessageW(h_.status, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(mid.c_str()));
    SendMessageW(h_.status, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(prog.c_str()));
    SendMessageW(h_.status, SB_SETTEXTW, 3,
                 reinterpret_cast<LPARAM>(L""));

    // Overlay the progress bar on the reserved 4th pane. review-07 X-20:
    // keep clear of the status bar's size grip at the far right.
    RECT pane{};
    if (SendMessageW(h_.status, SB_GETRECT, 3,
                     reinterpret_cast<LPARAM>(&pane))) {
        POINT tl{ pane.left, pane.top };
        POINT br{ pane.right, pane.bottom };
        MapWindowPoints(h_.status, hwnd_, &tl, 1);
        MapWindowPoints(h_.status, hwnd_, &br, 1);
        int grip = (W >= static_cast<int>(GetSystemMetrics(SM_CXVSCROLL)))
                       ? GetSystemMetrics(SM_CXVSCROLL) : 0;
        SetWindowPos(h_.progress, nullptr, tl.x + 2, tl.y + 2,
                     (br.x - tl.x) - 4 - grip, (br.y - tl.y) - 4, SWP_NOZORDER);
    }
}

void MainWindow::OnScan() {
    auto& svc = SessionService::Instance();
    // REVIEW P1-5 / 07-X8: while scanning, the scan button doubles as
    // Cancel (SessionService::CancelScan existed with no caller).
    if (svc.IsScanning()) {
        svc.CancelScan();
        ShowHint(L"ℹ 正在取消扫描…");
        return;
    }
    // r7 X-9: executing was un-cancellable — a multi-minute DISM run or a
    // 2.5 GB quarantine sweep locked every action with no way out.
    if (svc.IsExecuting()) {
        svc.CancelScan();
        ShowHint(L"ℹ 正在取消——当前项完成后停止，剩余项将跳过（文件未改动）。");
        return;
    }
    // r7 U-4: a lazy tree expansion is cancellable the same way.
    if (svc.IsExpanding()) {
        svc.CancelScan();
        ShowHint(L"ℹ 正在取消文件夹展开…");
        return;
    }
    if (svc.IsBusy()) {
        ShowHint(L"ℹ 已有任务在进行中，请稍候。");
        return;
    }
    // r7 X-10: F5 with the caret in the search box means "refresh
    // results" (every browser's muscle memory), not "rebuild the whole
    // index for a minute". Rebuild stays on the button/panel entry.
    if (CurrentTab() == TabId::Search && GetFocus() == h_.editSearch) {
        RunSearch();
        return;
    }
    auto scanner = ActivePresenter() ? ActivePresenter()->BuildScanner() : nullptr;
    if (!scanner) {
        // v2.3: on the search tab the scan button rebuilds the index.
        // v2.10: FORCED — a "valid" but truncated index (the 703-entry
        // defect) used to make this a silent no-op (EnsureBuilt refreshed
        // incrementally and returned within milliseconds).
        if (CurrentTab() == TabId::Search && svc.BuildIndexAsync(/*forceRebuild=*/true)) {
            SetTaskBusy(TaskMode::Indexing);
        }
        return;
    }
    if (!svc.StartScan(CurrentTab(), std::move(scanner))) return;

    if (DrivePickerVisible()) {   // v2.26: remember the scope this scan used
        auto& sc = scanScope_[static_cast<size_t>(CurrentTab())];
        sc.known = true;
        sc.drives = FormatDriveList(TabPresenter::ScanDrives());
    }
    SetTaskBusy(TaskMode::Scanning);
    UpdateStatusBar();
}

// v2.3: result-count line for the search tab.
void MainWindow::UpdateSearchStatus() {
    auto* sp = dynamic_cast<SearchPresenter*>(ActivePresenter());
    if (!sp) return;
    // v2.11: aggregates over ALL indexed volumes (磁盘瘦身助手).
    if (!VolumeIndex::AnyValid()) {
        ShowHint(L"ℹ 文件索引构建中/不可用——完成后即可搜索（垃圾扫描也可用，较慢）。");
        return;
    }
    size_t total = VolumeIndex::TotalEntries();
    size_t shown = sp->Snapshot().size();
    wchar_t buf[512] = {};
    GetWindowTextW(h_.editSearch, buf, 512);
    if (buf[0] == L'\0') {
        // REVIEW-UI P2 (L-24, search-tab half): a <10k-entry "ready" index is
        // broken — the junk tab said so since v2.4; the search tab claimed
        // "索引就绪" regardless.
        if (total < 10000) {
            ShowHint(FormatW(
                L"⚠ 索引条目异常少（%s 项），搜索结果可能不完整，建议点“重建索引”。",
                FormatCount(total).c_str()));
        } else {
            ShowHint(FormatW(L"索引就绪：%s 项（%zu 个磁盘）。输入关键词即可开始搜索。",
                             FormatCount(total).c_str(),
                             VolumeIndex::ValidVolumeCount()));
        }
    } else {
        // r6-07 P2: the one-line match count permanently displaced the
        // page's usage hints — compose them (the owner-drawn strip gives
        // line 1 the summary styling).
        ShowHint(FormatW(L"匹配 %s 项（索引共 %s 项，最多显示前 1,000）。\n"
                         L"双击定位文件；勾选后可永久删除（不可还原）。",
                         FormatCount(shown).c_str(),
                         FormatCount(total).c_str()));
    }
}

void MainWindow::OnScanDone() {
    MS_LOG_INFO(L"OnScanDone: tab=%d probe=%d stage=%d q='%s'",
                static_cast<int>(CurrentTab()), probeQuery_.empty() ? 0 : 1,
                probeStage_, probeQuery_.c_str());
    auto& svc = SessionService::Instance();
    SetTaskBusy(TaskMode::None);

    // r7 X-5: compose for the tab the scan STARTED on. During a 20 s scan
    // the user often switches pages — v2.23 then wrote the origin tab's
    // dashboard (or a bogus "系统状况良好") onto whatever page happened to
    // be visible, and the origin tab never saw its own result. Background
    // tabs refresh from Results() when the user switches to them.
    TabId t = svc.LastScanTab();
    const bool onScanTab = (t == CurrentTab());
    if (onScanTab && ActivePresenter()) ActivePresenter()->OnScanDone();
    // v2.31: 卸载 was clicked on a list that had no commands behind it — the
    // confirmation for the rows picked then opens now that the list is real.
    if (t == TabId::Software && !swPendingUninstall_.empty()) ContinueUninstallAfterScan();
    // v2.3: after an index build, re-apply the pending search query.
    if (t == TabId::Search) {
        if (onScanTab && VolumeIndex::AnyValid()) {
            // v2.6: never auto-fire an empty search (it blanked the list
            // right after the index finished building).
            wchar_t buf[512] = {};
            GetWindowTextW(h_.editSearch, buf, 512);
            if (buf[0]) RunSearch();   // REVIEW-UI P1: worker-side re-filter
            else UpdateSearchStatus();
        } else if (onScanTab) {
            UpdateSearchStatus();
        }
        UpdateStatusBar();
        UpdateExecButton();
        return;
    }
    if (!onScanTab) {
        // The finished scan belongs to a background tab — leave the info
        // area to the page the user is looking at.
        UpdateStatusBar();
        UpdateExecButton();
        return;
    }

    // REVIEW-UI P1 (L-3): compose the info area fresh — dashboard first,
    // then degradation notices, then the static tab description. The old
    // "append to the tail" order put the notices below the 3-line fold.
    std::wstring composed;
    if (svc.LastScanIncomplete()) {
        // r7-08 T3: cancelled / interrupted scans are never "状况良好".
        composed += L"ℹ 扫描已取消或中断（结果不完整）——点「扫描」重新开始。\n";
    } else if (t != TabId::History && t != TabId::Software && svc.Results(t).empty()) {
        composed += L"✓ 未发现可处理项，系统状况良好。\n";
    }

    // v2.29: one-line summary after a 软件清单 scan (the strip below has the
    // breakdown).
    if (t == TabId::Software) {
        const auto& items = svc.Results(t);
        unsigned long long bytes = 0, compBytes = 0;
        size_t other = 0, components = 0;
        for (const auto& it : items) {
            // v2.31: packages and extensions are summed apart from the programs.
            if (SoftwareInventory::IsComponentCategory(it.category)) {
                ++components;
                compBytes += it.sizeBytes;
                continue;
            }
            bytes += it.sizeBytes;
            if (it.category == L"other") ++other;
        }
        if (!items.empty()) {
            composed += FormatW(L"已安装软件 %zu 项 / %s", items.size() - components,
                                FormatSize(bytes).c_str());
            if (components) {
                composed += FormatW(L"，另有 %zu 个包与扩展 / %s", components, FormatSize(compBytes).c_str());
            }
            if (other) composed += FormatW(L"，其中未分类 %zu 项（右键可归类）", other);
            composed += L"。可导出报表或做迁移对比；筛选之后可点「卸载…」。\n";
        }
    }

    // REVIEW P2 (08-F6): one-line dashboard after a junk scan.
    if (t == TabId::Junk) {
        auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter());
        if (lp) {
            const auto& items = lp->Snapshot();
            unsigned long long safe = 0, cautious = 0;
            unsigned long long safeB = 0, cautiousB = 0;
            for (const auto& it : items) {
                if (it.riskLevel == RiskLevel::Safe) { safe += 1; safeB += it.sizeBytes; }
                else if (it.riskLevel == RiskLevel::Cautious) { cautious += 1; cautiousB += it.sizeBytes; }
            }
            if (!items.empty()) {
                composed += FormatW(
                    L"可释放：安全 %llu 项 / %s，谨慎 %llu 项 / %s（勾选后执行，直接永久删除释放空间）\n",
                    safe, FormatSize(safeB).c_str(),
                    cautious, FormatSize(cautiousB).c_str());
            }
        }
    }

    // REVIEW P1-5 (07-X10 / 05-T-C3): silent degradation made visible —
    // now placed BEFORE the static description so it stays above the fold.
    if (t == TabId::Junk) {
        const auto& rl = JunkRules::LastLoad();
        if (!rl.usedExternal && !rl.externalError.empty()) {
            composed += L"ℹ 外置规则不可用（" + rl.externalError + L"），已使用内置规则。\n";
        } else if (!rl.rejected.empty()) {
            composed += FormatW(L"ℹ 已拒绝 %zu 条不安全的外置规则（详见日志）。\n",
                                rl.rejected.size());
        }
        if (!VolumeIndex::AnyValid()) {
            composed += L"ℹ 快速索引未启用，本次为全量扫描（较慢）。\n";
        }
        // REVIEW-UI P1 (L-24): an index this small is broken — say so
        // instead of showing a confident "索引就绪".
        if (VolumeIndex::AnyValid() &&
            VolumeIndex::TotalEntries() < 10000) {
            composed += FormatW(L"⚠ 索引条目异常少（%zu 项），搜索结果可能不完整，建议重建索引。\n",
                                VolumeIndex::Instance().EntryCount());
        }
    }

    if (!composed.empty()) {
        SetWindowTextW(h_.info, (composed + ComposeScanTimeLine() + tabInfoText_).c_str());
    } else {
        SetWindowTextW(h_.info, (ComposeScanTimeLine() + tabInfoText_).c_str());
    }
    OnSize();   // X-28: re-measure the adaptive info height
    UpdateStatusBar();
    UpdateExecButton();
}

void MainWindow::SetTaskBusy(TaskMode mode) {
    taskMode_ = mode;
    bool busy = mode != TaskMode::None;
    bool scanning = mode == TaskMode::Scanning || mode == TaskMode::Indexing;

    // Everything that could race the worker on the results vector goes off;
    // the scan button doubles as Cancel while scanning (REVIEW P1-5 /
    // 07-X8: CancelScan existed with no caller).
    // REVIEW-UI P1 (L-5): Indexing keeps the TAB control enabled —
    // switching tabs is browsing, not acting.
    // review-07 X-12: Indexing doesn't touch results_ either — the cached
    // lists stay browsable/sortable/checkable while the index builds (the
    // same read-only-browsing reasoning as verify/preview in v2.8).
    // r7-02 U-5: Scanning joins Indexing — RunScan accumulates into a
    // worker-local buffer and moves it into results_ once, under the lock,
    // at completion; browsing/switching during a 20 s scan can't race it.
    // Locking the whole UI for the scan's duration ("everything frozen,
    // is it hung?") was the single largest perceived-lag complaint.
    bool lockBrowse = (mode == TaskMode::Executing);
    // r7 X-9: Executing offers Cancel too (RunPlan/undo/empty-quarantine
    // stop at the next item boundary).
    bool cancellable = scanning || mode == TaskMode::Executing;
    for (HWND h : { h_.list, h_.tree }) {
        if (h) EnableWindow(h, lockBrowse ? FALSE : TRUE);
    }
    for (HWND h : { h_.exec, h_.undo, h_.emptyQ, h_.open,
                    h_.targetBtn, h_.advancedChk, h_.btnDrives,
                    h_.editSearch, h_.chkMatchPath, h_.btnQuickFilter,
                    h_.swExportJson, h_.swExportHtml, h_.swCompare, h_.swCategory,
                    h_.swUninstall }) {
        if (h) EnableWindow(h, scanning ? FALSE : (busy ? FALSE : TRUE));
    }
    EnableWindow(h_.tab, busy && !scanning ? FALSE : TRUE);
    EnableWindow(h_.scan, cancellable ? TRUE : (busy ? FALSE : TRUE));
    // REVIEW-UI P1 (L-25): on the search tab the button means "rebuild
    // index", not "scan".
    bool searchTab = (CurrentTab() == TabId::Search);
    SetWindowTextW(h_.scan, cancellable ? L"取消"
                                        : (searchTab ? L"重建索引" : L"扫描"));
    // V-A7 (aesthetics): a window-level busy state — the title carries it
    // even when the status pane is off-screen.
    {
        const wchar_t* base = L"MiniSys — 磁盘瘦身助手 " MINISYS_VERSION_TITLE;
        std::wstring title = base;
        if (mode == TaskMode::Scanning || mode == TaskMode::Indexing) {
            title = L"⟳ 扫描中 — " + title;
        } else if (mode == TaskMode::Executing) {
            title = L"⚙ 执行中 — " + title;
        } else if (mode == TaskMode::Exporting) {
            title = L"⟳ 生成报表中 — " + title;
        } else if (mode == TaskMode::Uninstalling) {
            title = L"⚙ 卸载软件中 — " + title;
        }
        SetWindowTextW(hwnd_, title.c_str());
    }
    // v2.5 (L-22, live-confirmed): while the button means CANCEL it must not
    // keep the magnifying-glass icon — swap to the red ✕ (this SDK has no
    // SIID_STOP; SIID_DELETE's glyph is the standard cancel cross) and back.
    if (cancellable != scanIconIsStop_) {
        icons::SetStockButtonIcon(h_.scan, cancellable ? SIID_DELETE : SIID_FIND);
        scanIconIsStop_ = cancellable;
    }

    if (mode == TaskMode::None) {
        progDeterminate_ = false;
        SendMessageW(h_.progress, PBM_SETMARQUEE, FALSE, 0);
        ShowWindow(h_.progress, SW_HIDE);
        UpdateExecButton();
    } else if (scanning) {
        progDeterminate_ = false;
        SendMessageW(h_.progress, PBM_SETPOS, 0, 0);
        SendMessageW(h_.progress, PBM_SETMARQUEE, TRUE, 25);
        ShowWindow(h_.progress, SW_SHOW);
    } else {
        SendMessageW(h_.progress, PBM_SETMARQUEE, FALSE, 0);
        SendMessageW(h_.progress, PBM_SETPOS, 0, 0);
        ShowWindow(h_.progress, SW_SHOW);
    }
}

// REVIEW-UI P1 (04-1/U-1): apply the pending search on the worker. An
// in-flight search is cancelled and retried via a short timer; other busy
// tasks simply defer the retry.
void MainWindow::RunSearch() {
    MS_LOG_INFO(L"RunSearch: tab=%d", static_cast<int>(CurrentTab()));
    auto* sp = dynamic_cast<SearchPresenter*>(ActivePresenter());
    if (!sp) return;
    auto& svc = SessionService::Instance();
    wchar_t buf[512] = {};
    GetWindowTextW(h_.editSearch, buf, 512);
    sp->SetQuery(buf, Button_GetCheck(h_.chkMatchPath) == BST_CHECKED);

    if (svc.IsSearching()) {
        svc.CancelScan();   // abort the in-flight search at its checkpoint
    }
    if (!svc.SearchAsync(sp->Query(), sp->MatchPath())) {
        // Still busy (draining the cancelled search or another task) —
        // retry shortly; the UI stays responsive meanwhile.
        SetTimer(hwnd_, TIMER_SEARCH_RETRY, 80, nullptr);
        return;
    }
    UpdateSearchStatus();
}

void MainWindow::UpdateExecButton() {
    if (taskMode_ != TaskMode::None) return;
    auto t = CurrentTab();
    if (t == TabId::History) {
        SetWindowTextW(h_.exec, L"执行选中操作");
        return;
    }
    auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter());
    if (!lp) {
        SetWindowTextW(h_.exec, L"执行选中操作");
        return;
    }
    auto& items = lp->Snapshot();   // presenter snapshot (P1-1)
    auto checked = lp->CollectChecked();
    unsigned long long total = 0;
    size_t actionable = 0;
    for (auto idx : checked) {
        if (idx >= items.size()) continue;
        if (items[idx].riskLevel == RiskLevel::InfoOnly) continue;  // P0-6
        total += items[idx].sizeBytes;
        ++actionable;
    }
    if (actionable == 0) {
        SetWindowTextW(h_.exec, L"执行选中操作");
        EnableWindow(h_.exec, FALSE);
    } else {
        EnableWindow(h_.exec, TRUE);
        // review-07 X-15 (v2.10): compact form — the old label clipped at
        // the fixed button width ("…（123 项 · 123.4GB）" lost the tail).
        SetWindowTextW(h_.exec, FormatW(L"执行（%zu 项·%s）",
                                        actionable, FormatSize(total).c_str())
                           .c_str());
    }
}

void MainWindow::ShowHint(const std::wstring& text) {
    // Non-modal feedback: guidance and success results go to the info label
    // instead of a MessageBox — modal popups are reserved for confirmations
    // and errors (v2.2 dialog-noise fix).
    SetWindowTextW(h_.info, text.c_str());
    // X-28 (round-4 07): the info height follows its TEXT — re-layout, or
    // longer hints/scan results clip at the old height.
    OnSize();
}

void MainWindow::OnExecute() {
    auto t = CurrentTab();
    if (t == TabId::History) return;
    // v2.29: 软件清单 is a read-only inventory — there is nothing to execute. (v2.30: the page's one action, uninstall, is its own command.)
    // (Its presenter is no ListTabPresenter either, so the cast below fails.)
    if (t == TabId::Software) return;
    auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter());
    if (!lp) return;

    auto& svc = SessionService::Instance();
    // REVIEW P0-5 (04-R2): with the exec button live during scans, the
    // confirm dialog could outlive the scan and build a plan from stale
    // indices × new data. The busy gate closes the entry; the snapshot
    // contract (P1-1) removes the class.
    if (svc.IsBusy()) {
        ShowHint(L"ℹ 已有任务在进行中，请稍候。");
        return;
    }
    auto& items = lp->Snapshot();   // presenter snapshot (P1-1)
    if (items.empty()) {
        ShowHint(L"ℹ 列表为空，请先点击“扫描”。");
        return;
    }
    auto checked = lp->CollectChecked();
    if (checked.empty()) {
        ShowHint(L"ℹ 请先勾选要操作的项目（列表左侧复选框）。");
        return;
    }

    // REVIEW P0-6 (07-X3): InfoOnly items are display-only — drop them from
    // the plan up front and say so, instead of letting GuardRails deny them
    // after the user has confirmed.
    std::vector<size_t> selected;
    size_t infoOnly = 0;
    for (auto idx : checked) {
        if (idx >= items.size()) continue;
        if (items[idx].riskLevel == RiskLevel::InfoOnly) { ++infoOnly; continue; }
        selected.push_back(idx);
    }
    if (selected.empty()) {
        ShowHint(L"ℹ 所勾选项目均为“仅提示”项，不可执行（详见风险列）。");
        return;
    }

    if (t == TabId::Apps && migrateTargetRoot_.empty()) {
        // REVIEW P0-6 (07-X15): validate prerequisites BEFORE asking for
        // confirmation — the dialog used to come first.
        MessageBoxW(hwnd_, L"请先点击『选择迁移目标盘…』指定目标根目录。",
                    L"提示", MB_OK | MB_ICONWARNING);
        return;
    }

    // v2.25 (REVIEW-2026-11-13 F1): a duplicate group selected to the last
    // copy is cut back to keep its newest member — the user must see that
    // BEFORE confirming, not in a post-hoc skip line.
    auto heldBack = PlanBuilder::HeldBackDupMembers(items, selected);
    if (!heldBack.empty()) {
        std::set<size_t> hold(heldBack.begin(), heldBack.end());
        std::vector<size_t> reduced;
        for (auto idx : selected) {
            if (!hold.count(idx)) reduced.push_back(idx);
        }
        selected.swap(reduced);
    }
    // v2.26: rows already on the migration target's drive free nothing —
    // drop them NOW (and say so in the dialog) instead of letting each one
    // fail in the MoveJunctionOp preflight after the user has confirmed.
    size_t sameDriveDropped = 0;
    if (t == TabId::Apps) {
        selected = PlanBuilder::DropSameDrive(items, selected, migrateTargetRoot_,
                                              &sameDriveDropped);
        if (selected.empty()) {
            ShowHint(FormatW(L"ℹ 所选 %zu 项应用与迁移目标同在一个盘，迁移不会释放空间。"
                             L"请换一个迁移目标，或在“扫描盘”里改选应用所在的盘。",
                             sameDriveDropped));
            return;
        }
    }

    // REVIEW P0-6 (08-F1): risk-grouped summary instead of "N 项 + 总大小".
    struct Group { size_t count = 0; unsigned long long bytes = 0; };
    Group gSafe, gCautious, gDelegate, gGuarded;
    bool hasRecycleBin = false;
    std::wstring dangerousNames, guardedNames;
    for (auto idx : selected) {
        const auto& it = items[idx];
        if (it.path == L"$RECYCLE.BIN") { hasRecycleBin = true; continue; }
        if (PlanBuilder::IsGuarded(it)) {   // v2.26: repo internals etc.
            ++gGuarded.count; gGuarded.bytes += it.sizeBytes;
            if (guardedNames.size() < 120) {
                guardedNames += (guardedNames.empty() ? L"" : L"、") + it.title;
            }
            continue;
        }
        if (it.riskLevel == RiskLevel::Safe) {
            ++gSafe.count; gSafe.bytes += it.sizeBytes;
        } else if (it.riskLevel == RiskLevel::Advanced) {
            ++gDelegate.count; gDelegate.bytes += it.sizeBytes;
            if (dangerousNames.size() < 80) {
                dangerousNames += (dangerousNames.empty() ? L"" : L"、") + it.title;
            }
        } else {
            ++gCautious.count; gCautious.bytes += it.sizeBytes;
        }
    }

    unsigned long long totalSize = 0;
    for (auto idx : selected) totalSize += items[idx].sizeBytes;

    std::wstring groups;
    auto line = [](const wchar_t* badge, size_t n, unsigned long long bytes,
                   const wchar_t* consequence) {
        return FormatW(L"%s %zu 项（%s）— %s\n", badge, n,
                       FormatSize(bytes).c_str(), consequence);
    };
    if (gSafe.count) groups += line(L"🛡 安全", gSafe.count, gSafe.bytes,
                                    L"缓存类，删除后程序自动重建");
    // REVIEW-UI P1 (L-7): search results are arbitrary files — the
    // "cautious cache" wording was nonsense for a personal document.
    if (gCautious.count) {
        if (t == TabId::Search) {
            groups += line(L"ℹ 普通文件/文件夹", gCautious.count, gCautious.bytes,
                           L"将永久删除（原路径消失，相关快捷方式可能失效），不可还原");
        } else {
            groups += line(L"ℹ 谨慎", gCautious.count, gCautious.bytes,
                           L"永久删除后系统/程序需重新下载或重建");
        }
    }
    if (gDelegate.count) groups += line(L"⚠ 系统组件", gDelegate.count, gDelegate.bytes,
                                        L"通过系统命令处理，不可自动撤销");
    if (hasRecycleBin) {
        groups += L"⚠ 清空回收站 — 不可逆（包括您手动删除放入的文件）\n";
    }
    if (gGuarded.count) groups += line(L"⚠ 仓库数据", gGuarded.count, gGuarded.bytes,
                                       L"版本库内部文件，只删一部分会损坏整个仓库");
    if (hasRecycleBin) groups += L"⚠ 清空回收站 — 不可逆\n";
    if (sameDriveDropped) {
        groups += FormatW(L"ℹ 另有 %zu 项与迁移目标同在一个盘，已自动排除（迁移不会释放空间）\n",
                          sameDriveDropped);
    }
    if (infoOnly) {
        groups += FormatW(L"⊘ 仅提示 %zu 项 — 不可执行，已自动排除\n", infoOnly);
    }
    if (!heldBack.empty()) {
        groups += FormatW(
            L"🛡 重复文件保护：%zu 个重复组已自动保留最新一份（同组其余副本按上述处理）\n",
            heldBack.size());
    }
    if (!dangerousNames.empty()) {
        groups += L"\n涉及: " + dangerousNames + L"\n";
    }
    // review-07 X-13 (v2.10): the actual item list — "🛡 安全 28 项" without
    // names asked users to confirm blind. First 12 + overflow line.
    {
        std::wstring names;
        size_t shown = 0;
        for (auto idx : selected) {
            if (shown >= 12) break;
            const auto& it = items[idx];
            names += FormatW(L"· %s — %s\n", it.title.c_str(),
                             FormatSize(it.sizeBytes).c_str());
            ++shown;
        }
        if (selected.size() > shown) {
            names += FormatW(L"…（共 %zu 项）\n", selected.size());
        }
        groups += L"\n【项目清单】\n" + names;
    }

    std::wstring confirm = FormatW(
        L"将处理 %zu 项，合计 %s。\n\n%s\n%s",
        selected.size(), FormatSize(totalSize).c_str(), groups.c_str(),
        t == TabId::Apps
            ? L"迁移后原位置以 Junction 保持可用，可在“操作历史”中撤销。"
            : L"⚠ 选中文件/文件夹将被直接永久删除（不进回收站、不进隔离区），"
              L"删除后无法还原；执行前会逐项复验，已变化的项自动跳过。");

    bool createRestorePoint = false;
    // REVIEW P0-6 (07-X5): destructive confirmations default to CANCEL —
    // Enter no longer executes. Apps migrations additionally get a restore-
    // point checkbox (REVIEW P3 / 08-F8) via a verification TaskDialog.
    if (t == TabId::Apps) {
        TASKDIALOGCONFIG tc{};
        tc.cbSize = sizeof(tc);
        tc.hwndParent = hwnd_;
        tc.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
        tc.pszWindowTitle = L"确认操作";
        tc.pszMainIcon = (gDelegate.count || hasRecycleBin) ? TD_WARNING_ICON
                                                            : TD_INFORMATION_ICON;
        std::wstring mainInstr = FormatW(L"将迁移 %zu 项应用，合计 %s",
                                         selected.size(),
                                         FormatSize(totalSize).c_str());
        tc.pszMainInstruction = mainInstr.c_str();
        tc.pszContent = confirm.c_str();
        TASKDIALOG_BUTTON btns[] = {
            { IDOK,   L"开始迁移" },
            { IDCANCEL, L"取消（默认）" },
        };
        tc.pButtons = btns;
        tc.cButtons = 2;
        tc.nDefaultButton = IDCANCEL;   // default CANCEL
        tc.pszVerificationText = L"迁移前创建系统还原点（推荐）";
        tc.dwFlags |= TDF_VERIFICATION_FLAG_CHECKED;
        BOOL verified = FALSE;
        int pressed = IDCANCEL;
        TaskDialogIndirect(&tc, &pressed, nullptr, &verified);
        if (pressed != IDOK) return;
        createRestorePoint = (verified == TRUE);
    } else {
        // REVIEW-UI P2 (L-9): unified TaskDialog confirm (default CANCEL).
        // v2.25: every non-Apps execution is irreversible — always the
        // warning icon.
        confirm += L"\n确定继续？";
        if (!dialogs::ConfirmTask(hwnd_, L"确认永久删除",
                FormatW(L"将永久删除 %zu 项，合计 %s", selected.size(),
                        FormatSize(totalSize).c_str()),
                confirm,
                /*warning=*/true, L"永久删除（不可恢复）")) {
            return;
        }
    }

    // v2.26: the ScanItem::dangerous promise, finally kept — repo internals
    // need a SECOND, specific confirmation (default Cancel) naming them.
    if (gGuarded.count &&
        !dialogs::ConfirmTask(hwnd_, L"再次确认",
            FormatW(L"其中 %zu 项是版本库（.git 等）内部文件", gGuarded.count),
            L"只移走仓库里的一部分文件，会让对应的仓库无法使用，通常无法修复。\n\n涉及: " +
                guardedNames +
                L"\n\n除非确定这些仓库已不再需要，否则请取消。移入隔离区后仍可在“操作历史”还原，"
                L"但“清空隔离区”之后就回不来了。",
            true, L"仍然移入隔离区")) {
        return;
    }

    // Everything goes through PlanBuilder + GuardRails from here on.
    auto plan = PlanBuilder::Build(t, items, selected, migrateTargetRoot_, useSymlink_);
    plan.createRestorePoint = createRestorePoint;
    switch (svc.ExecutePlan(plan)) {
        case SessionService::PlanStart::Started:
            SetTaskBusy(TaskMode::Executing);
            UpdateStatusBar();
            break;
        case SessionService::PlanStart::Busy:
            ShowHint(L"ℹ 已有任务在进行中，请稍候。");
            break;
        case SessionService::PlanStart::PlanStale:
            ShowHint(L"⚠ 计划已过期（扫描结果已变化），请重新扫描。");
            break;
    }
}

void MainWindow::OnPlanDone() {
    auto& svc = SessionService::Instance();
    SetTaskBusy(TaskMode::None);

    const auto& rpt = svc.LastReport();

    // Success feedback is non-modal: one line in the info label.
    // v2.25: execution is permanent deletion — report released space only.
    std::wstring line;
    if (rpt.quarantinedBytes > 0) {   // legacy empty-quarantine reports only
        line += FormatW(L"已隔离 %s", FormatSize(rpt.quarantinedBytes).c_str());
    }
    if (rpt.freedBytes > 0) {
        if (!line.empty()) line += L"，";
        line += FormatW(L"已释放 %s（永久删除）",
                        FormatSize(rpt.freedBytes).c_str());
    }
    std::wstring info = FormatW(L"✓ 完成: 成功 %d · 跳过 %d · 失败 %d",
                                rpt.succeeded, rpt.skipped, rpt.failed);
    if (!line.empty()) info += L" — " + line;
    // r7-08 T8: every outcome names the NEXT action — "成功 24 · 失败 1"
    // alone leaves the user wondering what to do about the 1.
    if (rpt.failed > 0) {
        info += L"\n→ 失败项已保留勾选：关闭占用它的程序后可直接再次执行；详情见下方弹窗。";
    } else if (rpt.skipped > 0) {
        info += L"\n→ 跳过项详情见下方弹窗（多为扫描后已变化/受保护的项）。";
    }
    ShowHint(info);

    // A modal dialog appears only when something needs attention:
    // failures (warning) or guard-rail skips (information with reasons).
    if (rpt.failed > 0 || rpt.skipped > 0) {
        std::wstring lines;
        if (rpt.quarantinedBytes > 0) {
            lines += FormatW(L"已隔离 %s\n",
                             FormatSize(rpt.quarantinedBytes).c_str());
        }
        if (rpt.freedBytes > 0) {
            lines += FormatW(L"已永久删除并释放 %s\n",
                             FormatSize(rpt.freedBytes).c_str());
        }
        auto summary = FormatW(L"完成: 成功 %d, 跳过 %d, 失败 %d。\n%s%s",
                               rpt.succeeded, rpt.skipped, rpt.failed,
                               lines.c_str(), rpt.details.c_str());
        MessageBoxW(hwnd_, summary.c_str(),
                    rpt.failed > 0 ? L"操作完成（有失败项）" : L"操作完成（有跳过项）",
                    MB_OK | (rpt.failed > 0 ? MB_ICONWARNING : MB_ICONINFORMATION));
    }

    if (auto* p = ActivePresenter()) p->Refresh();
    UpdateStatusBar();
}

void MainWindow::OnEmptyQuarantine() {
    auto& svc = SessionService::Instance();
    std::wstring usage = svc.QuarantineUsageText();
    std::wstring confirm = FormatW(
        L"将永久删除隔离区中的所有文件并释放空间，此操作不可撤销。\n%s\n\n确定继续？",
        usage.empty() ? L"" : (L"当前占用: " + usage).c_str());
    // REVIEW P0-6 (07-X5): the single irreversible file deletion in the app
    // defaults to CANCEL. REVIEW-UI P2 (L-9): unified TaskDialog.
    if (!dialogs::ConfirmTask(hwnd_, L"清空隔离区",
            L"永久删除隔离区中的所有文件？", confirm,
            /*warning=*/true, L"清空（不可恢复）")) {
        return;
    }
    if (!svc.EmptyQuarantine()) {
        ShowHint(L"ℹ 已有任务在进行中，请稍候。");
        return;
    }
    SetTaskBusy(TaskMode::Executing);
}

void MainWindow::OnAbout() {
    TASKDIALOGCONFIG tc{};
    tc.cbSize = sizeof(tc);
    tc.hwndParent = hwnd_;
    tc.hInstance = hInst_;
    tc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
    tc.pszWindowTitle = L"关于 MiniSys";
    tc.pszMainIcon = MAKEINTRESOURCEW(IDI_APPICON);
    // REVIEW-UI P2 (L-18): version + the search tab finally documented.
    tc.pszMainInstruction = L"MiniSys — 磁盘瘦身助手  " MINISYS_VERSION_TITLE;
    tc.pszContent =
        L"磁盘清理与迁移工具（所有固定磁盘）。所有文件操作先经安全闸复验；"
        L"v2.25 起清理为直接永久删除——不进回收站、不做隔离暂存，空间立即释放。\n"
        L"\n【使用说明】\n"
        L"· 设置…（右上角）：选择要操作的磁盘（按检测到的固定磁盘勾选，默认全选）、"
        L"添加指定文件夹/文件，并可直达各操作页面。\n"
        L"· Ctrl+K 命令面板：所有操作零层级直达。垃圾清理：勾选执行，直接永久删除。"
        L"含程序员构建缓存（bin/obj/.vs 等）。\n"
        L"· 文件搜索：输入即搜（参考 Everything）；“快速筛选”一键列出 .pdb/.obj/Debug 文件夹"
        L"等；双击定位文件；索引缓存加速启动并自动增量更新。\n"
        L"· 大文件/去重：按大小、类型过滤；重复文件保留最新一份，预选其余副本"
        L"（整组全选时自动保留最新一份）。\n"
        L"· 应用迁移：先选目标盘再执行；原位置以 Junction 保持路径可用，历史页可撤销。\n"
        L"· 文件夹分析：右键顶层文件夹可永久删除。\n"
        L"· 软件清单（只读）：本机装了什么、各占多少空间，按分类看板展示；右键可归类，"
        L"可导出分析报表。换电脑时先「导出清单 JSON」带走，在新机上「迁移对比」逐项核对。\n"
        L"· 扫描结果会跨会话缓存并显示“上次扫描”时间；系统空闲时自动刷新过期结果"
        L"（执行前仍会逐项复验，已变化的项自动跳过）。\n"
        L"· AI/命令行接口：所有结果同步为文本缓存（%LOCALAPPDATA%\\MiniSys\\ai，JSONL），"
        L"可用 MiniSys.exe scan / search / delete / status 命令行操作，"
        L"详见 docs/AI-INTERFACE.md。\n"
        L"\n【注意事项】\n"
        L"· 删除不可还原：确认框会列出项目清单，默认“取消”；请确认后再执行。\n"
        L"· 系统目录（Windows、WinSxS、System32、盘根系统文件等）一律拒绝操作。\n"
        L"· 组件存储/休眠文件通过系统命令（DISM / powercfg）处理，耗时数分钟属正常。\n"
        L"· 旧版本隔离区位于各盘根目录 MiniSys.Quarantine，可在“操作历史”页清空以释放空间。\n"
        L"· 迁移杀毒软件等敏感应用前，建议先创建系统还原点。";
    tc.dwCommonButtons = TDCBF_OK_BUTTON;
    tc.nDefaultButton = IDOK;
    int pressed = 0;
    TaskDialogIndirect(&tc, &pressed, nullptr, nullptr);
}

void MainWindow::OnOpenLocation() {
    int sel = ListView_GetNextItem(h_.list, -1, LVNI_SELECTED);
    if (sel < 0) return;
    auto t = CurrentTab();
    if (t == TabId::History) return;
    auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter());
    if (!lp) return;
    const auto& items = lp->Snapshot();
    // L-3: virtual mode — the selected row IS the snapshot index.
    if (sel < 0 || static_cast<size_t>(sel) >= items.size()) return;
    size_t idx = static_cast<size_t>(sel);
    auto path = items[idx].path;
    // v2.14 (review-05 T-A8): a quote in the path breaks out of the
    // "/select,"…" argument — strip quotes (a tampered cache can put
    // anything in there) so explorer receives one well-formed token.
    std::wstring clean = path.wstring();
    clean.erase(std::remove(clean.begin(), clean.end(), L'"'), clean.end());
    std::wstring args = L"/select,\"" + clean + L"\"";
    ShellExecuteW(hwnd_, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

// REVIEW P2: settings persistence — load once at startup, save on change.
void MainWindow::LoadSettings() {
    settings_ = Settings::Load();
    migrateTargetRoot_ = settings_.migrateTargetRoot;
    useSymlink_ = settings_.useSymlink;
    Button_SetCheck(h_.advancedChk, useSymlink_ ? BST_CHECKED : BST_UNCHECKED);
    SetWindowTextW(h_.editMinSize, std::to_wstring(settings_.largeFilesMinMB).c_str());
    SetWindowTextW(h_.editFileType, settings_.largeFilesExtFilter.c_str());
    // v2.25: 扫描盘 — keep only drives that still exist as fixed disks (a
    // saved "E" whose disk is gone falls back to the default instead of
    // scanning nothing).
    {
        std::vector<std::wstring> sel;
        const auto fixed = EnumerateDrives();
        for (auto& r : ParseDriveList(settings_.scopeDrives.empty()
                                    ? settings_.scanDrives
                                    : settings_.scopeDrives)) {
            if (IsOnAnyDrive(r, fixed)) sel.push_back(std::move(r));
        }
        TabPresenter::SetScanDrives(std::move(sel));
        UpdateDrivesButton();
    }
    GuardRails::SetUserExclusions(settings_.exclusions);
    // v2.25: indexes for drives outside the scope never answer searches.
    {
        std::wstring sel = ToLower(settings_.scopeDrives.empty()
                                       ? settings_.scanDrives
                                       : settings_.scopeDrives);
        if (!sel.empty()) {
            for (const auto& root : EnumerateDrives()) {
                if (root.empty()) continue;
                if (sel.find(::towlower(root[0])) == std::wstring::npos) {
                    VolumeIndex::For(::towupper(root[0])).Invalidate();
                }
            }
        }
    }
    // v2.9: session restore — search box, match-path toggle, active tab.
    // The cached result list (incl. the last search) is loaded separately
    // in OnCreate; together the app reopens exactly where it was left.
    SetWindowTextW(h_.editSearch, settings_.lastSearchQuery.c_str());
    searchBoxText_ = settings_.lastSearchQuery;   // v2.29
    Button_SetCheck(h_.chkMatchPath,
                    settings_.searchMatchPath ? BST_CHECKED : BST_UNCHECKED);
    int tab = settings_.lastTab;
    if (tab < 0 || tab >= static_cast<int>(TabId::Count)) tab = 0;
    TabCtrl_SetCurSel(h_.tab, DisplayIndexOf(static_cast<TabId>(tab)));   // v2.29: display slot
}

void MainWindow::SaveSettings() {
    if (selfTest_) return;   // v2.25: the audit walks every tab — never persist that
    settings_.migrateTargetRoot = migrateTargetRoot_;
    settings_.useSymlink = useSymlink_;
    wchar_t buf[512] = {};
    GetWindowTextW(h_.editMinSize, buf, 32);
    if (int mb = _wtoi(buf); mb > 0) settings_.largeFilesMinMB = mb;
    GetWindowTextW(h_.editFileType, buf, 512);
    settings_.largeFilesExtFilter = buf;
    // v2.28 merge: 扫描盘选择器与设置对话框双 UI 同步——两键同写，
    // 读取统一走 Scope（scopeDrives 优先）；内存态由 TabPresenter::ScanDrives 承载。
    {
        std::wstring unifiedDrives = FormatDriveList(TabPresenter::ScanDrives());
        settings_.scanDrives = unifiedDrives;
        settings_.scopeDrives = unifiedDrives;
    }
    // v2.9: session-restore fields.
    // v2.29: on 软件清单 the edit box holds that page's filter — save the
    // search tab's query instead.
    settings_.lastSearchQuery =
        (CurrentTab() == TabId::Software) ? searchBoxText_ : EditText(h_.editSearch);
    settings_.searchMatchPath = (Button_GetCheck(h_.chkMatchPath) == BST_CHECKED);
    settings_.lastTab = static_cast<int>(CurrentTab());
    settings_.Save();
    GuardRails::SetUserExclusions(settings_.exclusions);
}

// REVIEW P2 (07-X12): Ctrl+A toggles all rows (select-all when none or some
// checked, clear when all checked).
void MainWindow::OnSelectAll() {
    auto t = CurrentTab();
    if (t == TabId::History || t == TabId::FolderTree) return;
    int n = ListView_GetItemCount(h_.list);
    if (n == 0) return;
    // v2.15: the virtual list stores no state — count via the map.
    size_t checked = 0;
    if (auto* lpc = dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
        checked = lpc->CollectChecked().size();
    }
    bool target = (checked < static_cast<size_t>(n));
    // v2.15: bulk toggle writes the presenter's map + one repaint — zero
    // per-row messages (the old loop was an O(N²) storm source).
    if (auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter())) {
        lp->SetAllChecked(target);
    }
    UpdateExecButton();
}

// REVIEW P2 (08-F7): dry-run preview — batch GuardRails::Validate over the
// checked rows and show which would pass / be denied, with reasons. Pure
// (no side effects); state can drift before a real execute, which planHash
// and the per-item re-verification still guard.
// v2.8: the validation loop (canonical-path I/O per item) moved to the
// worker — the dialog now appears from WM_APP_PREVIEW_DONE.
void MainWindow::OnPreviewExecution() {
    auto t = CurrentTab();
    auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter());
    if (!lp) return;
    auto checked = lp->CollectChecked();
    if (checked.empty()) {
        ShowHint(L"ℹ 请先勾选要预览的项目。");
        return;
    }
    if (!SessionService::Instance().PreviewAsync(t, lp->Snapshot(), std::move(checked))) {
        ShowHint(L"ℹ 已有任务在进行中，请稍候。");
    }
}

// REVIEW P2 (08-F9): add the selected item's path to the exclusion list.
void MainWindow::OnExcludeSelected() {
    auto* lp = dynamic_cast<ListTabPresenter*>(ActivePresenter());
    if (!lp) return;
    int sel = ListView_GetNextItem(h_.list, -1, LVNI_SELECTED);
    if (sel < 0) {
        ShowHint(L"ℹ 请先选中要排除的项目。");
        return;
    }
    const ScanItem* it = lp->ItemAtRow(sel);
    if (!it) return;
    auto path = it->path.wstring();
    // Avoid duplicates.
    for (const auto& e : settings_.exclusions) {
        if (IEquals(e, path)) {
            ShowHint(L"ℹ 该项目已在排除清单中。");
            return;
        }
    }
    settings_.exclusions.push_back(path);
    SaveSettings();
    ShowHint(L"✓ 已加入排除清单（永不清理）: " + path +
             L"。重新扫描后将不再出现；已在列表中的项目执行时也会被安全闸拒绝。");
    MS_LOG_INFO(L"Exclusion added: %s", path.c_str());
}

// List context menu (REVIEW P2 / 07-X24).
void MainWindow::OnListContextMenu() {
    auto t = CurrentTab();
    if (t == TabId::History || t == TabId::FolderTree) return;
    if (t == TabId::Software) {   // v2.29: its own menu — 归类为, no delete verbs
        OnSoftwareContextMenu();
        return;
    }
    DWORD pos = GetMessagePos();
    POINT pt{ GET_X_LPARAM(pos), GET_Y_LPARAM(pos) };

    // r7 X-6: right-click acts on the row UNDER the cursor. v2.23 ran the
    // commands against the current SELECTION instead — right-clicking row
    // B while row A was selected quietly did something to A. The folder
    // tree already did this; the list is now held to the same standard.
    {
        POINT lv = pt;
        ScreenToClient(h_.list, &lv);
        LVHITTESTINFO ht{ };
        ht.pt = lv;
        ListView_SubItemHitTest(h_.list, &ht);
        if (ht.iItem >= 0) {
            ListView_SetItemState(h_.list, -1, 0,
                                  LVIS_SELECTED | LVIS_FOCUSED);
            ListView_SetItemState(h_.list, ht.iItem,
                                  LVIS_SELECTED | LVIS_FOCUSED,
                                  LVIS_SELECTED | LVIS_FOCUSED);
            UpdateWindow(h_.list);
        }
        // No row hit (blank area): fall through with the selection as-is —
        // the list-style selection commands below are still meaningful.
    }

    HMENU hMenu = CreatePopupMenu();
    // REVIEW-UI P2 (L-15): the Enter shortcut hint is only true on the
    // search tab (Enter activates the row → locate). "此文件夹" was wrong
    // for file rows — files and folders both get "此项目".
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_OPEN,
        t == TabId::Search ? L"打开所在位置\tEnter" : L"打开所在位置");
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_INFO,       L"说明（这是什么？）…");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_SELECTALL,  L"全选\tCtrl+A");
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_SELECTNONE, L"全不选");
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_INVERT,     L"反选\tCtrl+I");
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_CHECKEDFIRST, L"已勾选项置顶");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_PREVIEW,    L"预览执行（安全闸检查）…");
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_EXCLUDE,    L"永不清理此项目");
    // v2.7: hand-deleted rows — full rescan is ~30 s, existence-checking
    // the current list is <100 ms.
    AppendMenuW(hMenu, MF_STRING, IDM_LIST_VERIFY,     L"刷新列表（移除已手动删除的项）");
    int cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                             pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(hMenu);
    if (cmd == 0) return;
    // Re-dispatch through the command path so all handlers stay in one place.
    SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
}

// =====================================================================
// v2.29: the 软件清单 page (read-only inventory). Nothing here deletes:
// exports write files, 归类 writes software-categories.json.
// =====================================================================

namespace {

// "MiniSys-清单-<host>.json" — what a save dialog starts with.
std::wstring SuggestedName(const wchar_t* kind, const std::wstring& host,
                           const wchar_t* ext) {
    return FormatW(L"MiniSys-%s-%s%s", kind,
                   SoftwareInventory::FileSafeName(host).c_str(), ext);
}

bool PickSaveFile(HWND owner, const wchar_t* title, const wchar_t* filter,
                  const wchar_t* defExt, const std::wstring& suggested,
                  std::wstring& pathOut) {
    wchar_t file[MAX_PATH] = {};
    wcsncpy_s(file, suggested.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrDefExt = defExt;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                OFN_HIDEREADONLY;
    if (!GetSaveFileNameW(&ofn) || !file[0]) return false;
    pathOut = file;
    return true;
}

constexpr const wchar_t* kJsonFilter = L"MiniSys 清单 (JSON)\0*.json\0所有文件\0*.*\0";

// After a report was written: offer to open it.
void OfferToOpen(HWND owner, const std::wstring& path, const wchar_t* title) {
    if (MessageBoxW(owner, (L"已生成：\n" + path + L"\n\n现在用浏览器打开吗？").c_str(),
                    title, MB_YESNO | MB_ICONINFORMATION) == IDYES) {
        ShellExecuteW(owner, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

// The exports write the scanner's own snapshot, which carries what a row of
// the list does not (machine, generation time, per-entry flags). Rows restored
// from the last session's cache are therefore not exportable yet.
bool SoftwareExportReady(HWND owner) {
    if (!SoftwareScanner::LastSnapshot().entries.empty()) return true;
    MessageBoxW(owner,
                L"这份清单是上次会话留下的缓存，缺少导出需要的完整信息。\n"
                L"请先在本页点「扫描」读取一次（几秒钟），再导出或做迁移对比。",
                L"软件清单", MB_OK | MB_ICONINFORMATION);
    return false;
}

} // namespace

void MainWindow::OnSoftwareExportJson() {
    if (!SoftwareExportReady(hwnd_)) return;
    const auto snap = SoftwareScanner::LastSnapshot();
    std::wstring path;
    if (!PickSaveFile(hwnd_, L"导出软件清单（带到新电脑做迁移对比）", kJsonFilter,
                      L"json", SuggestedName(L"清单-", snap.machine.host, L".json"),
                      path)) {
        return;
    }
    std::wstring err;
    if (!SoftwareInventory::SaveSnapshot(snap, path, err)) {
        MessageBoxW(hwnd_, err.c_str(), L"导出清单", MB_OK | MB_ICONERROR);
        return;
    }
    ShowHint(L"✓ 清单已导出：" + path +
             L"\n把它拷到新电脑，在新机的「软件清单」页点「迁移对比…」选中它即可逐项核对。");
}

void MainWindow::OnSoftwareExportHtml() {
    if (!SoftwareExportReady(hwnd_)) return;
    const auto snap = SoftwareScanner::LastSnapshot();
    std::wstring path;
    if (!PickSaveFile(hwnd_, L"导出分析报表（自包含网页，可直接发给别人）",
                      L"网页 (HTML)\0*.html\0所有文件\0*.*\0", L"html",
                      SuggestedName(L"分析报表-", snap.machine.host, L".html"), path)) {
        return;
    }
    const std::string html =
        ReportHtml::Render(SoftwareInventory::InventoryPageJson(snap));
    std::wstring err;
    if (!ReportHtml::WriteTo(path, html, err)) {
        MessageBoxW(hwnd_, err.c_str(), L"导出报表", MB_OK | MB_ICONERROR);
        return;
    }
    OfferToOpen(hwnd_, path, L"导出分析报表");
    ShowHint(L"✓ 报表已导出：" + path);
}

void MainWindow::OnSoftwareCompare() {
    // 1) the old PC's snapshot, carried over as a file.
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = kJsonFilter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle =
        L"迁移对比：选择旧电脑的软件清单（旧机上用「导出清单 JSON」或 MiniSys.exe inventory 生成）";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn) || !file[0]) return;
    const std::wstring oldFile = file;

    // 2) where the report goes (this PC is the "new" one).
    wchar_t host[256] = {};
    DWORD n = 256;
    GetComputerNameExW(ComputerNameDnsHostname, host, &n);
    std::wstring htmlFile;
    if (!PickSaveFile(hwnd_, L"保存迁移核对报告",
                      L"网页 (HTML)\0*.html\0所有文件\0*.*\0", L"html",
                      SuggestedName(L"迁移核对-to-", host, L".html"), htmlFile)) {
        return;
    }

    // 3) the job on the worker: load, scan this PC, compare, write.
    exportResult_ = ExportResult{};
    const HWND hwnd = hwnd_;
    auto& svc = SessionService::Instance();
    if (!svc.RunExportAsync([hwnd, oldFile, htmlFile, this]() {
        ExportResult r;
        std::wstring err;
        InventorySnapshot oldSnap, newSnap;
        if (!SoftwareInventory::LoadSnapshot(oldFile, oldSnap, err)) {
            r.error = L"读不了旧电脑清单：" + err;
        } else {
            InventoryConfig cfg;
            cfg.toolVersion = MINISYS_VERSION_TITLE;
            std::atomic<bool> cancel(false);
            std::wstring warn;
            newSnap = SoftwareInventory::Scan(cfg, cancel,
                [hwnd](unsigned long long, unsigned long long, const std::wstring& msg) {
                    SessionService::Instance().SetProgressText(L"迁移对比：" + msg);
                    PostMessageW(hwnd, WM_APP_SCAN_PROGRESS, 0, 0);
                }, &warn);
            const CompareResult res =
                SoftwareCompare::Compare(oldSnap, newSnap, CompareOptions{}, true);
            const Json page = SoftwareCompare::ToJson(res, MINISYS_VERSION_TITLE,
                                                      newSnap.generatedAt);
            if (!ReportHtml::WriteTo(htmlFile, ReportHtml::Render(page), err)) {
                r.error = err;
            } else {
                r.ok = true;
                r.path = htmlFile;
                r.summary = FormatW(
                    L"旧电脑 %s（%zu 项）→ 新电脑 %s（%zu 项）：缺失 %zu · 部分缺失 %zu · "
                    L"版本不同 %zu · 新增 %zu · 一致 %zu",
                    oldSnap.machine.host.c_str(), res.oldTotal,
                    newSnap.machine.host.c_str(), res.newTotal, res.missing, res.partial,
                    res.version, res.extra, res.matched);
                if (!warn.empty()) r.summary += L"\n提示：" + warn;
            }
        }
        exportResult_ = std::move(r);
        // The UI reads exportResult_ only after this message.
        PostMessageW(hwnd, WM_APP_EXPORT_DONE,
                     static_cast<WPARAM>(SessionService::Instance().CurrentTaskGen()), 0);
    })) {
        ShowHint(L"ℹ 已有任务在进行中，请稍候。");
        return;
    }
    SetTaskBusy(TaskMode::Exporting);
    UpdateStatusBar();
}

void MainWindow::OnExportDone() {
    SetTaskBusy(TaskMode::None);
    SessionService::Instance().SetProgressText(L"就绪");
    if (!exportResult_.ok) {
        MessageBoxW(hwnd_, exportResult_.error.c_str(), L"迁移对比", MB_OK | MB_ICONERROR);
        return;
    }
    OfferToOpen(hwnd_, exportResult_.path, L"迁移对比完成");
    ShowHint(L"✓ " + exportResult_.summary);
}

void MainWindow::OnSoftwarePickCategory(int index, bool assignToRow) {
    auto* sp = Software();
    if (!sp) return;
    if (index < 0) {
        sp->SetCategoryFilter(L"");
    } else {
        const auto cats = SoftwarePresenter::CategoryMenu(sp->AllRows());
        if (static_cast<size_t>(index) >= cats.size()) return;
        if (assignToRow) {
            const size_t n = sp->AssignCategory(swAssignKey_, cats[static_cast<size_t>(index)].first);
            ShowHint(n ? FormatW(L"✓ 已归入「%s」（同类共 %zu 行），已记住，下次扫描仍然有效。",
                                 cats[static_cast<size_t>(index)].second.c_str(), n)
                       : L"ℹ 没有保存成功（software-categories.json 不可写？详见日志）。");
        } else {
            sp->SetCategoryFilter(cats[static_cast<size_t>(index)].first);
        }
    }
    // The picker's caption names the filter in force when it fits.
    const std::wstring cap =
        sp->CategoryFilter().empty()
            ? std::wstring(L"分类 ▾")
            : L"分类: " + SoftwareInventory::CategoryLabel(sp->CategoryFilter()) + L" ▾";
    SetWindowTextW(h_.swCategory,
                   CaptionFits(h_.swCategory, cap) ? cap.c_str() : L"分类 ▾");
}

void MainWindow::OnSoftwareCategoryMenu() {
    auto* sp = Software();
    if (!sp) return;
    const auto cats = SoftwarePresenter::CategoryMenu(sp->AllRows());
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (sp->CategoryFilter().empty() ? MF_CHECKED : 0),
                IDM_SW_CAT_CLEAR, L"全部分类");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < cats.size() && i < 100; ++i) {
        AppendMenuW(m, MF_STRING | (cats[i].first == sp->CategoryFilter() ? MF_CHECKED : 0),
                    IDM_SW_CAT_FIRST + static_cast<int>(i), cats[i].second.c_str());
    }
    swMenuAssigns_ = false;
    RECT rc{};
    GetWindowRect(h_.swCategory, &rc);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                   rc.left, rc.bottom, 0, hwnd_, nullptr);
    DestroyMenu(m);
    if (cmd) SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
}

void MainWindow::OnSoftwareCustomCategory() {
    auto* sp = Software();
    if (!sp) return;
    std::wstring label;
    if (!dialogs::PromptText(hwnd_, hInst_, L"自定义分类",
                             L"给这个软件归的新分类叫什么？（最多 24 个字）", L"", label)) {
        return;
    }
    const std::wstring id = SoftwarePresenter::CustomCategoryId(label);
    if (id.empty()) {
        ShowHint(L"ℹ 名字不可用（太长，或只有空格）。");
        return;
    }
    const size_t n = sp->AssignCategory(swAssignKey_, id);
    ShowHint(n ? FormatW(L"✓ 已归入新分类「%s」（同类共 %zu 行），已记住。", label.c_str(), n)
               : L"ℹ 没有保存成功（software-categories.json 不可写？详见日志）。");
}

void MainWindow::OnSoftwareOpenDir() {
    auto* sp = Software();
    const int sel = ListView_GetNextItem(h_.list, -1, LVNI_SELECTED);
    const ScanItem* it = sp ? sp->ItemAtRow(sel) : nullptr;
    if (!it) return;
    std::error_code ec;
    const std::wstring dir = it->path.wstring();
    // Rows without a registered location carry a `software:` pseudo-path.
    if (dir.rfind(L"software:", 0) == 0 ||
        !std::filesystem::is_directory(it->path, ec)) {
        ShowHint(L"ℹ 这一项没有登记安装目录。");
        return;
    }
    ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void MainWindow::OnSoftwareUninstall() {
    auto* sp = Software();
    if (!sp) return;
    // Selected rows when there are any, otherwise everything the filter shows.
    std::vector<const ScanItem*> picked;
    for (int i = ListView_GetNextItem(h_.list, -1, LVNI_SELECTED); i >= 0;
         i = ListView_GetNextItem(h_.list, i, LVNI_SELECTED)) {
        if (const ScanItem* it = sp->ItemAtRow(i)) picked.push_back(it);
    }
    if (picked.empty()) {
        for (const auto& it : sp->Snapshot()) picked.push_back(&it);
    }
    auto& svc = SessionService::Instance();
    // A list restored from an earlier session has no commands behind it. Read
    // the machine again and open the confirmation for the picked rows then —
    // one click, not a hint that sends the user to the 扫描 button first.
    if (SoftwareScanner::LastSnapshot().entries.empty()) {
        swPendingUninstall_.clear();
        for (const ScanItem* it : picked) swPendingUninstall_.emplace_back(it->uid, it->version);
        if (swPendingUninstall_.empty()) {
            ShowHint(L"ℹ 列表里没有软件。先点「扫描」读取本机已安装的软件。");
            return;
        }
        if (svc.IsScanning() && svc.LastScanTab() == TabId::Software) {
            ShowHint(FormatW(L"ℹ 清单正在读取，读完后自动打开所选 %zu 项的卸载确认…",
                             swPendingUninstall_.size()));
        } else if (svc.IsBusy()) {
            swPendingUninstall_.clear();
            ShowHint(L"ℹ 这份清单是上次会话留下的缓存，没有卸载命令；等当前任务结束后点「扫描」重新读取，再卸载。");
        } else {
            ShowHint(FormatW(L"ℹ 这份清单是上次会话留下的缓存，没有卸载命令——正在重新读取，"
                             L"读完后自动打开所选 %zu 项的卸载确认…",
                             swPendingUninstall_.size()));
            OnScan();
        }
        return;
    }
    std::vector<SoftwareUninstall::Target> targets;
    for (const ScanItem* it : picked) {
        SoftwareEntry e;
        if (!SoftwareScanner::FindEntry(*it, e)) continue;
        targets.push_back(SoftwareUninstall::MakeTarget(e));
    }
    OpenUninstallDialog(std::move(targets));
}

void MainWindow::OpenUninstallDialog(std::vector<SoftwareUninstall::Target> targets) {
    if (targets.empty()) {
        ShowHint(L"ℹ 列表里没有软件。先点「扫描」读取本机已安装的软件。");
        return;
    }
    auto& svc = SessionService::Instance();
    const uninstall_dlg::Result result = uninstall_dlg::Show(
        hwnd_, hInst_, std::move(targets),
        [this, &svc](const uninstall_dlg::Request& req,
                     std::shared_ptr<SoftwareUninstall::RunState> run) {
            SetTaskBusy(TaskMode::Uninstalling);
            UpdateStatusBar();
            const HWND hwnd = hwnd_;
            const bool started = svc.RunUninstallAsync([req, run, hwnd] {
                SoftwareUninstall::Run(req.targets, *run, SoftwareUninstall::MakePlatform(hwnd));
            });
            if (!started) SetTaskBusy(TaskMode::None);
            return started;
        });
    // The list is stale once anything ran: read it again from the machine.
    if (result.ran) OnScan();
}

void MainWindow::ContinueUninstallAfterScan() {
    const size_t picked = swPendingUninstall_.size();
    std::vector<SoftwareUninstall::Target> targets;
    const auto snap = SoftwareScanner::LastSnapshot();
    for (const auto& key : swPendingUninstall_) {
        for (const auto& e : snap.entries) {
            if (e.matchKey != key.first || e.version != key.second) continue;
            targets.push_back(SoftwareUninstall::MakeTarget(e));
            break;
        }
    }
    swPendingUninstall_.clear();
    if (targets.empty()) {
        ShowHint(snap.entries.empty() ? L"ℹ 清单没有读取完成，无法卸载——请先点「扫描」。"
                                      : L"ℹ 重新读取后，清单里找不到所选的软件（可能已被卸载）。");
        return;
    }
    if (targets.size() < picked) {
        ShowHint(FormatW(L"ℹ 所选 %zu 项中有 %zu 项已不在清单里；其余 %zu 项见卸载确认。", picked,
                         picked - targets.size(), targets.size()));
    }
    OpenUninstallDialog(std::move(targets));
}

void MainWindow::OnUninstallDone() {
    SetTaskBusy(TaskMode::None);
    SessionService::Instance().SetProgressText(L"就绪");
}

void MainWindow::OnSoftwareDetail() {
    auto* sp = Software();
    const int sel = ListView_GetNextItem(h_.list, -1, LVNI_SELECTED);
    const ScanItem* it = sp ? sp->ItemAtRow(sel) : nullptr;
    if (!it) return;
    SoftwareEntry e;
    const std::wstring facts =
        SoftwareScanner::FindEntry(*it, e) ? SoftwareUninstall::DetailText(e) : it->detail;
    const std::wstring content = SoftwareInventory::CategoryLabel(it->category) +
        (it->version.empty() ? std::wstring() : L" · " + it->version);
    TASKDIALOGCONFIG tc{};
    tc.cbSize = sizeof(tc);
    tc.hwndParent = hwnd_;
    tc.pszWindowTitle = L"软件详情";
    tc.pszMainIcon = TD_INFORMATION_ICON;
    tc.pszMainInstruction = it->title.c_str();
    tc.pszContent = content.c_str();
    tc.pszExpandedInformation = facts.c_str();
    // The facts are the point of this dialog: expanded from the start (a task
    // dialog hides them behind a "show details" link otherwise), and the dialog
    // grows to fit them instead of scrolling a fixed-height box. With no Cancel
    // button, the title bar's X and Esc only work with the last flag.
    tc.dwFlags = TDF_EXPANDED_BY_DEFAULT | TDF_SIZE_TO_CONTENT | TDF_ALLOW_DIALOG_CANCELLATION;
    // 关闭 is the default: Enter never starts an uninstall (same rule as
    // dialogs::ConfirmTask).
    TASKDIALOG_BUTTON buttons[] = {
        { IDM_SW_OPEN_DIR,      L"打开安装目录" },
        { IDM_SW_SYS_SETTINGS,  L"在系统设置中打开" },
        { IDC_BTN_SW_UNINSTALL, L"卸载…" },
    };
    tc.cButtons = ARRAYSIZE(buttons);
    tc.pButtons = buttons;
    tc.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    tc.nDefaultButton = IDCLOSE;
    int button = 0;
    TaskDialogIndirect(&tc, &button, nullptr, nullptr);
    if (button == IDM_SW_OPEN_DIR) {
        OnSoftwareOpenDir();
    } else if (button == IDM_SW_SYS_SETTINGS) {
        // 设置 → 应用 → 已安装的应用 (the ms-settings URI scheme).
        ShellExecuteW(hwnd_, L"open", L"ms-settings:appsfeatures", nullptr, nullptr, SW_SHOWNORMAL);
    } else if (button == IDC_BTN_SW_UNINSTALL) {
        OnSoftwareUninstall();   // the row is still selected
    }
}

void MainWindow::OnSoftwareContextMenu() {
    auto* sp = Software();
    if (!sp) return;
    DWORD pos = GetMessagePos();
    POINT pt{ GET_X_LPARAM(pos), GET_Y_LPARAM(pos) };

    // r7 X-6: the menu acts on the row UNDER the cursor.
    {
        POINT lv = pt;
        ScreenToClient(h_.list, &lv);
        LVHITTESTINFO ht{};
        ht.pt = lv;
        ListView_SubItemHitTest(h_.list, &ht);
        if (ht.iItem >= 0) {
            ListView_SetItemState(h_.list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_SetItemState(h_.list, ht.iItem, LVIS_SELECTED | LVIS_FOCUSED,
                                  LVIS_SELECTED | LVIS_FOCUSED);
            UpdateWindow(h_.list);
        }
    }
    const int sel = ListView_GetNextItem(h_.list, -1, LVNI_SELECTED);
    const ScanItem* it = sp->ItemAtRow(sel);
    swAssignKey_ = it ? it->uid : L"";
    swMenuAssigns_ = true;   // the category ids below re-label the row

    const auto cats = SoftwarePresenter::CategoryMenu(sp->AllRows());
    HMENU hMenu = CreatePopupMenu();
    AppendMenuW(hMenu, MF_STRING | (it ? 0 : MF_GRAYED), IDM_SW_OPEN_DIR, L"打开安装目录");
    AppendMenuW(hMenu, MF_STRING | (it ? 0 : MF_GRAYED), IDM_SW_DETAIL, L"软件详情…");
    AppendMenuW(hMenu, MF_STRING | (it ? 0 : MF_GRAYED), IDM_SW_UNINSTALL, L"卸载…");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    HMENU sub = CreatePopupMenu();
    for (size_t i = 0; i < cats.size() && i < 100; ++i) {
        AppendMenuW(sub, MF_STRING | ((it && it->category == cats[i].first) ? MF_CHECKED : 0),
                    IDM_SW_CAT_FIRST + static_cast<int>(i), cats[i].second.c_str());
    }
    AppendMenuW(hMenu, MF_POPUP | (it ? 0 : MF_GRAYED),
                reinterpret_cast<UINT_PTR>(sub), L"归类为");
    AppendMenuW(hMenu, MF_STRING | (it ? 0 : MF_GRAYED), IDM_SW_CAT_CUSTOM, L"自定义分类…");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDC_BTN_SW_EXPORT_JSON, L"导出清单 JSON…");
    AppendMenuW(hMenu, MF_STRING, IDC_BTN_SW_EXPORT_HTML, L"导出分析报表 HTML…");
    AppendMenuW(hMenu, MF_STRING, IDC_BTN_SW_COMPARE,    L"迁移对比…");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDC_BTN_SCAN, L"重新扫描");
    const int cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                   pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(hMenu);   // recursive — releases 归类为 as well
    if (cmd) SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
}

void MainWindow::OnSoftwareDashboardClick() {
    auto* sp = Software();
    if (!sp) return;
    DWORD pos = GetMessagePos();
    POINT pt{ GET_X_LPARAM(pos), GET_Y_LPARAM(pos) };
    ScreenToClient(h_.dash, &pt);
    std::wstring category;
    if (!dashboard::HitTest(sp->Dashboard(), pt, h_.dash, category)) return;
    // Clicking the bar of the category already in force clears the filter.
    if (category.empty() || category == sp->CategoryFilter()) {
        OnSoftwarePickCategory(-1, false);
        return;
    }
    const auto cats = SoftwarePresenter::CategoryMenu(sp->AllRows());
    for (size_t i = 0; i < cats.size(); ++i) {
        if (cats[i].first == category) {
            OnSoftwarePickCategory(static_cast<int>(i), false);
            return;
        }
    }
}

void MainWindow::OnChooseTarget() {
    BROWSEINFOW bi{};
    bi.hwndOwner = hwnd_;
    bi.lpszTitle = L"选择迁移目标根目录 (例如 D:\\MigratedApps)";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t buf[MAX_PATH];
    if (SHGetPathFromIDListW(pidl, buf)) {
        migrateTargetRoot_ = buf;
        // v2.25: the apps' source drives are the 扫描盘 selection (default:
        // the system drive). A target on the ONLY source drive frees nothing;
        // with several source drives it can be right for the others, and
        // MoveJunctionOp's preflight rejects the same-drive items.
        std::vector<std::wstring> srcDrives = TabPresenter::ScanDrives();
        if (srcDrives.empty()) srcDrives.push_back(SystemDriveRoot());
        if (srcDrives.size() == 1 && IsOnAnyDrive(migrateTargetRoot_, srcDrives)) {
            MessageBoxW(hwnd_,
                FormatW(L"目标与待迁移应用同在 %s 盘，迁移无意义。已忽略选择。\n"
                        L"（可在“扫描盘”里改选应用所在的盘。）",
                        srcDrives[0].substr(0, 2).c_str()).c_str(),
                L"提示", MB_OK | MB_ICONWARNING);
            migrateTargetRoot_.clear();
        }
    }
    CoTaskMemFree(pidl);
    SaveSettings();   // REVIEW P2 (08-F11): persist across restarts
    UpdateStatusBar();
}

bool MainWindow::DrivePickerVisible() const {
    auto t = CurrentTab();
    return t == TabId::LargeFiles || t == TabId::Apps || t == TabId::FolderTree;
}

// v2.25: caption states the EFFECTIVE scope, never a bare "默认" — with no
// selection that is the active tab's own default (应用迁移 = 系统盘, the
// others = 全部固定盘); otherwise the chosen letters ("C D").
void MainWindow::UpdateDrivesButton() {
    const auto& sel = TabPresenter::ScanDrives();
    std::wstring cap = L"扫描盘: ";
    if (sel.empty()) {
        cap += (CurrentTab() == TabId::Apps) ? L"系统盘" : L"全部固定盘";
    } else if (sel.size() > 5) {
        cap += FormatW(L"%u 个盘", static_cast<unsigned>(sel.size()));
    } else {
        for (size_t i = 0; i < sel.size(); ++i) {
            if (i) cap += L' ';
            cap += sel[i][0];
        }
    }
    cap += L" ▾";
    SetWindowTextW(h_.btnDrives, cap.c_str());
}

// v2.25: 扫描盘 picker — one checkable entry per fixed drive, the menu
// re-opens after every toggle (multi-select) until dismissed. "默认" clears
// the selection: each tab keeps its own scope (all fixed drives; 应用迁移 =
// system drive). The change applies to the NEXT scan.
void MainWindow::OnChooseDrives() {
    auto selected = TabPresenter::ScanDrives();
    const auto fixed = EnumerateDrives();
    bool changed = false;
    RECT rc{};
    GetWindowRect(h_.btnDrives, &rc);
    for (;;) {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING | (selected.empty() ? MF_CHECKED : 0),
                    IDM_DRIVE_DEFAULT,
                    L"默认（应用迁移：系统盘；其余：全部固定盘）");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        for (const auto& root : fixed) {
            std::wstring label = root.substr(0, 2);
            if (IEquals(root, SystemDriveRoot())) label += L"  系统盘";
            DiskSpace d;
            if (QueryDiskSpace(root, d)) {
                label += FormatW(L"    可用 %s / 共 %s",
                                 FormatSize(d.freeBytes).c_str(),
                                 FormatSize(d.totalBytes).c_str());
            }
            UINT flags = MF_STRING | (IsOnAnyDrive(root, selected) ? MF_CHECKED : 0);
            AppendMenuW(m, flags, IDM_DRIVE_FIRST + (root[0] - L'A'), label.c_str());
        }
        int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                 rc.left, rc.bottom, 0, hwnd_, nullptr);
        DestroyMenu(m);
        if (cmd == 0) break;
        changed = true;
        if (cmd == IDM_DRIVE_DEFAULT) {
            selected.clear();
            continue;
        }
        const std::wstring root = { static_cast<wchar_t>(L'A' + (cmd - IDM_DRIVE_FIRST)),
                                    L':', L'\\' };
        auto it = std::find_if(selected.begin(), selected.end(),
            [&](const std::wstring& s) { return IEquals(s, root); });
        if (it != selected.end()) selected.erase(it);
        else selected.push_back(root);
    }
    if (!changed) return;

    std::sort(selected.begin(), selected.end());
    TabPresenter::SetScanDrives(selected);
    UpdateDrivesButton();
    SaveSettings();
    UpdateStatusBar();
    if (scanScope_[static_cast<size_t>(CurrentTab())].known) {
        RefreshInfoCard();   // the 上次扫描 line now warns that the list is stale
    } else {
        ShowHint(selected.empty()
            ? L"ℹ 扫描盘已恢复默认，点击“扫描”生效。"
            : L"ℹ 扫描盘已改为 " + FormatDriveList(selected) + L"，点击“扫描”生效。");
    }
}

// v2.25 (win32-gui-tool-dev): `-selftest` — NON-VISUAL layout audit. Walks
// every tab at the default window size and at the minimum track size, audits
// the visible controls (ui/UiAudit), writes %TEMP%\minisys-selftest.txt and
// exits 0 (clean) or 5 (layout problems). It proves nothing is clipped,
// covered or overlapping; it does NOT judge how the window looks.
void MainWindow::RunSelfTest() {
    std::wstring report;
    size_t total = 0;
    auto line = [&report](const std::wstring& s) { report += s; report += L"\r\n"; };

    RECT wr{}; GetWindowRect(hwnd_, &wr);
    const int origW = wr.right - wr.left, origH = wr.bottom - wr.top;
    MINMAXINFO mmi{};
    SendMessageW(hwnd_, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&mmi));
    const int minW = mmi.ptMinTrackSize.x, minH = mmi.ptMinTrackSize.y;

    line(FormatW(L"MiniSys UI selftest   dpi=%d   default window %dx%d, minimum %dx%d",
                 UiScale(hwnd_, 96), origW, origH, minW, minH));

    for (int t = 0; t < static_cast<int>(TabId::Count); ++t) {
        TabCtrl_SetCurSel(h_.tab, t);   // display slots, in strip order (v2.29)
        OnTabChanged();
        for (int pass = 0; pass < 2; ++pass) {
            SetWindowPos(hwnd_, nullptr, 0, 0, pass ? minW : origW,
                         pass ? minH : origH,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            RECT cr{}; GetClientRect(hwnd_, &cr);
            AuditReport rep = AuditVisibleControls(
                h_, HighContrastOn() ? CLR_INVALID : kChromeBgr);
            line(FormatW(L"\r\n[%s] %s size, client %ldx%ld: %zu controls, %zu problem(s)",
                         TabName(TabFromDisplayIndex(t)),
                         pass ? L"minimum" : L"default", cr.right, cr.bottom,
                         rep.inventory.size(), rep.problems.size()));
            if (pass == 0) {
                for (const auto& s : rep.inventory) line(L"    " + s);
            }
            for (const auto& s : rep.problems) line(L"  PROBLEM " + s);
            total += rep.problems.size();
        }
    }
    SetWindowPos(hwnd_, nullptr, 0, 0, origW, origH,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    line(FormatW(L"\r\nRESULT: %s (%zu problem(s))", total ? L"FAIL" : L"PASS", total));
    line(L"NOT JUDGED: how it looks (spacing, colour, alignment, real-DPI feel).");

    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    std::ofstream f(std::filesystem::path(tmp) / L"minisys-selftest.txt",
                    std::ios::binary | std::ios::trunc);
    f << "\xEF\xBB\xBF" << WideToUtf8(report);

    selfTestExit_ = total ? 5 : 0;
    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

} // namespace minisys
