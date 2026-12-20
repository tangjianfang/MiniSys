#include "ui/SettingsDialog.h"

#include "core/TabId.h"
#include "ui/Layout.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shlobj.h>

#include <filesystem>
#include <set>

namespace fs = std::filesystem;

namespace minisys {
namespace settings_dlg {
namespace {

constexpr wchar_t kClass[] = L"MiniSysSettingsDlg";

// Control ids — the multiline edit is 1001 (round-4 R-1: an edit sharing
// IDOK's id self-destructed the dialog on the first EN_CHANGE; button ids
// and edit ids must never collide).
constexpr int kIdEditPaths  = 1001;
constexpr int kIdAddFolder  = 100;
constexpr int kIdAddFile    = 101;
constexpr int kIdDriveBase  = 2000;   // + drive letter index (0..25)
constexpr int kIdTabBase    = 110;    // + TabId

struct DlgState {
    std::vector<wchar_t> letters;     // fixed drives present (uppercase)
    Result result;
};

std::wstring JoinPaths(const std::vector<std::wstring>& paths) {
    std::wstring out;
    for (const auto& p : paths) {
        if (!out.empty()) out += L"\r\n";
        out += p;
    }
    return out;
}

// Split the edit text into lines; keep only absolute, still-existing paths.
std::vector<std::wstring> SplitAndValidatePaths(const std::wstring& text,
                                                size_t& dropped) {
    std::vector<std::wstring> out;
    std::set<std::wstring> seen;
    std::wstring cur;
    std::error_code ec;
    auto flush = [&] {
        if (cur.empty()) return;
        bool okAbs = cur.size() >= 3 && cur[1] == L':';
        if (okAbs && fs::exists(fs::path(cur), ec)) {
            auto key = ToLower(cur);
            if (seen.insert(key).second) out.push_back(std::move(cur));
        } else {
            ++dropped;
        }
        cur.clear();
    };
    for (wchar_t ch : text) {
        if (ch == L'\n') flush();
        else if (ch != L'\r') cur += ch;
    }
    flush();
    return out;
}

LRESULT CALLBACK DlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_COMMAND: {
            int id = LOWORD(w);
            if (id == kIdEditPaths) break;   // EN_CHANGE noise — ignore
            auto* st = reinterpret_cast<DlgState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
            if (!st) break;

            // Operation quick-jump buttons: remember the target tab, then
            // close (the caller saves and switches). Only real button
            // clicks count (round-4 R-1: an unchecked HIWORD once
            // self-destructed a dialog on the first keystroke).
            // v2.29: seven pages (软件清单 added) — kIdTabBase + TabId.
            if (id >= kIdTabBase && id < kIdTabBase + 7) {
                if (HIWORD(w) != BN_CLICKED) break;
                st->result.switchTab = id - kIdTabBase;
                st->result.ok = true;   // treat like OK (scope is saved)
                // Pick up the edit content before closing.
                HWND edit = GetDlgItem(h, kIdEditPaths);
                int len = GetWindowTextLengthW(edit);
                std::wstring text(static_cast<size_t>(len) + 1, L'\0');
                GetWindowTextW(edit, text.data(), len + 1);
                text.resize(len);
                st->result.paths =
                    SplitAndValidatePaths(text, st->result.droppedPaths);
                // Drive letters: read checkbox state directly.
                st->result.drives.clear();
                for (wchar_t letter : st->letters) {
                    HWND chk = GetDlgItem(h, kIdDriveBase + (letter - L'A'));
                    if (chk && Button_GetCheck(chk) == BST_CHECKED) {
                        st->result.drives += letter;
                    }
                }
                DestroyWindow(h);
                return 0;
            }

            switch (id) {
                case IDOK: {
                    if (HIWORD(w) != BN_CLICKED) break;
                    // At least one drive must stay selected — a scope of
                    // nothing is never saveable.
                    std::wstring selected;
                    for (wchar_t letter : st->letters) {
                        HWND chk = GetDlgItem(h, kIdDriveBase + (letter - L'A'));
                        if (chk && Button_GetCheck(chk) == BST_CHECKED) {
                            selected += letter;
                        }
                    }
                    if (selected.empty()) {
                        MessageBoxW(h, L"至少需要勾选一个磁盘。",
                                    L"设置", MB_OK | MB_ICONWARNING);
                        return 0;
                    }
                    HWND edit = GetDlgItem(h, kIdEditPaths);
                    int len = GetWindowTextLengthW(edit);
                    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
                    GetWindowTextW(edit, text.data(), len + 1);
                    text.resize(len);
                    st->result.paths =
                        SplitAndValidatePaths(text, st->result.droppedPaths);
                    st->result.drives = selected;
                    st->result.ok = true;
                    DestroyWindow(h);
                    return 0;
                }
                case IDCANCEL:
                    DestroyWindow(h);
                    return 0;
                case kIdAddFolder: {
                    BROWSEINFOW bi{};
                    bi.hwndOwner = h;
                    bi.lpszTitle = L"选择要纳入扫描范围的文件夹";
                    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
                    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
                    if (pidl) {
                        wchar_t buf[MAX_PATH]{};
                        if (SHGetPathFromIDListW(pidl, buf) && buf[0]) {
                            HWND edit = GetDlgItem(h, kIdEditPaths);
                            int len = GetWindowTextLengthW(edit);
                            if (len > 0) {
                                SendMessageW(edit, EM_SETSEL, len, len);
                                SendMessageW(edit, EM_REPLACESEL, TRUE,
                                             reinterpret_cast<LPARAM>(L"\r\n"));
                            }
                            SendMessageW(edit, EM_REPLACESEL, TRUE,
                                         reinterpret_cast<LPARAM>(buf));
                        }
                        CoTaskMemFree(pidl);
                    }
                    return 0;
                }
                case kIdAddFile: {
                    if (HIWORD(w) != BN_CLICKED) break;
                    wchar_t buf[MAX_PATH] = {};
                    OPENFILENAMEW ofn{};
                    ofn.lStructSize = sizeof(ofn);
                    ofn.hwndOwner = h;
                    ofn.lpstrFilter = L"所有文件\0*.*\0\0";
                    ofn.lpstrFile = buf;
                    ofn.nMaxFile = MAX_PATH;
                    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
                    if (GetOpenFileNameW(&ofn) && buf[0]) {
                        HWND edit = GetDlgItem(h, kIdEditPaths);
                        int len = GetWindowTextLengthW(edit);
                        if (len > 0) {
                            SendMessageW(edit, EM_SETSEL, len, len);
                            SendMessageW(edit, EM_REPLACESEL, TRUE,
                                         reinterpret_cast<LPARAM>(L"\r\n"));
                        }
                        SendMessageW(edit, EM_REPLACESEL, TRUE,
                                     reinterpret_cast<LPARAM>(buf));
                    }
                    return 0;
                }
                default:
                    break;   // drive checkboxes: state read on OK, nothing here
            }
            break;
        }
    }
    return DefWindowProcW(h, m, w, l);
}

} // namespace

Result Show(HWND owner, HINSTANCE inst,
            const std::wstring& currentDrives,
            const std::vector<std::wstring>& currentPaths) {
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

    auto letters = [] {
        std::vector<wchar_t> out;
        for (const auto& root : EnumerateDrives()) {
            if (!root.empty()) out.push_back(::towupper(root[0]));
        }
        return out;
    }();

    DlgState st;
    st.letters = letters;

    // Current selection: empty = all checked.
    std::wstring selLower = ToLower(currentDrives);

    RECT or_{};
    GetWindowRect(owner, &or_);
    const int W = UiScale(owner, 600), H = UiScale(owner, 470);
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass,
        L"MiniSys — 设置",
        WS_POPUPWINDOW | WS_CAPTION,
        or_.left + ((or_.right - or_.left) - W) / 2,
        or_.top + ((or_.bottom - or_.top) - H) / 3,
        W, H, owner, nullptr, inst, nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));
    HFONT font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style,
                  int x, int y, int w, int h, int id) {
        HWND c = CreateWindowExW(
            (wcscmp(cls, L"EDIT") == 0) ? WS_EX_CLIENTEDGE : 0, cls,
            text, style, x, y, w, h, dlg,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return c;
    };
    const int px = UiScale(owner, 12);
    int y = px;

    // ---- 操作直达 ----
    // v2.29: seven pages now. Side by side with the label they ran past the
    // 600 px dialog (文件夹分析 was clipped, 操作历史 invisible) — the label
    // took its own line and the buttons are sized to their captions.
    // Order = TabId order: the button id is kIdTabBase + TabId.
    mk(L"STATIC", L"操作（点击直达对应页面）:", WS_CHILD | WS_VISIBLE,
       px, y, W - 2 * px, UiScale(owner, 20), 0);
    y += UiScale(owner, 24);
    {
        const wchar_t* names[7] = { L"垃圾清理", L"文件搜索", L"大文件/去重",
                                    L"应用迁移", L"文件夹分析", L"操作历史",
                                    L"软件清单" };
        const int widths[7] = { 72, 72, 96, 72, 84, 72, 72 };
        int bx = px;
        for (int i = 0; i < 7; ++i) {
            int bw = UiScale(owner, widths[i]);
            mk(L"BUTTON", names[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP |
               BS_PUSHBUTTON, bx, y, bw, UiScale(owner, 26), kIdTabBase + i);
            bx += bw + UiScale(owner, 6);
        }
    }
    y += UiScale(owner, 34);

    // ---- 磁盘勾选 ----
    mk(L"STATIC", L"要操作的磁盘（按实际检测到的固定磁盘列出，默认全选；缩小范围可加快扫描）:",
       WS_CHILD | WS_VISIBLE, px, y, W - 2 * px, UiScale(owner, 20), 0);
    y += UiScale(owner, 26);
    {
        int bx = px;
        wchar_t sysDrive = 0;
        {
            auto sd = SystemDriveRoot();
            if (!sd.empty()) sysDrive = ::towupper(sd[0]);
        }
        for (wchar_t letter : letters) {
            std::wstring label = std::wstring(1, letter) + L":";
            if (letter == sysDrive) label += L"（系统盘）";
            int bw = UiScale(owner, static_cast<int>(label.size()) * UiScale(owner, 9) +
                             UiScale(owner, 36));
            HWND chk = mk(L"BUTTON", label.c_str(),
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                          bx, y, bw, UiScale(owner, 24),
                          kIdDriveBase + (letter - L'A'));
            bool on = selLower.empty() ||
                      selLower.find(::towlower(letter)) != std::wstring::npos;
            Button_SetCheck(chk, on ? BST_CHECKED : BST_UNCHECKED);
            bx += bw + UiScale(owner, 8);
            if (bx > W - UiScale(owner, 110)) {   // wrap for many drives
                bx = px;
                y += UiScale(owner, 28);
            }
        }
    }
    y += UiScale(owner, 34);

    // ---- 额外路径 ----
    mk(L"STATIC",
       L"额外包含的文件夹 / 文件（每行一个绝对路径，可选；会参与大文件扫描与开发缓存扫描，无需手动展开到子目录）:",
       WS_CHILD | WS_VISIBLE, px, y, W - 2 * px, UiScale(owner, 20), 0);
    y += UiScale(owner, 24);
    int editH = H - y - UiScale(owner, 130);
    mk(L"EDIT", JoinPaths(currentPaths).c_str(),
       WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL |
           WS_VSCROLL,
       px, y, W - 2 * px, editH, kIdEditPaths);
    y += editH + UiScale(owner, 8);
    mk(L"BUTTON", L"浏览添加文件夹…", WS_CHILD | WS_VISIBLE | WS_TABSTOP |
       BS_PUSHBUTTON, px, y, UiScale(owner, 130), UiScale(owner, 26),
       kIdAddFolder);
    mk(L"BUTTON", L"添加文件…", WS_CHILD | WS_VISIBLE | WS_TABSTOP |
       BS_PUSHBUTTON, px + UiScale(owner, 140), y, UiScale(owner, 96),
       UiScale(owner, 26), kIdAddFile);
    mk(L"BUTTON", L"确定", WS_CHILD | WS_VISIBLE | WS_TABSTOP |
       BS_DEFPUSHBUTTON, W - px - UiScale(owner, 190), y, UiScale(owner, 88),
       UiScale(owner, 26), IDOK);
    mk(L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP |
       BS_PUSHBUTTON, W - px - UiScale(owner, 95), y, UiScale(owner, 88),
       UiScale(owner, 26), IDCANCEL);
    y += UiScale(owner, 34);

    mk(L"STATIC",
       L"范围适用于：文件搜索（索引）、大文件/去重、文件夹分析、开发构建缓存扫描；垃圾清理的浏览器/系统缓存位置由规则固定。\n"
       L"取消勾选的磁盘若已有搜索索引，将在下次启动时失效。",
       WS_CHILD | WS_VISIBLE, px, y, W - 2 * px, UiScale(owner, 40), 0);

    EnableWindow(owner, FALSE);   // modal
    ShowWindow(dlg, SW_SHOW);
    SetFocus(GetDlgItem(dlg, kIdEditPaths));

    MSG msg{};
    BOOL got = 0;
    while (IsWindow(dlg) && (got = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    // Round-4 R-1 lesson (legacy roots editor): a WM_QUIT arriving inside a
    // hand-rolled pump must be re-posted or the process zombies on.
    if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
    EnableWindow(owner, TRUE);
    SetActiveWindow(owner);
    return st.result;
}

} // namespace settings_dlg
} // namespace minisys
