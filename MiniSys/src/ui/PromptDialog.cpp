#include "ui/PromptDialog.h"

#include "ui/Layout.h"

namespace minisys {
namespace dialogs {

namespace {

constexpr wchar_t kClass[] = L"MiniSysPromptDlg";
// Never a button id: an edit sharing IDOK's id once closed its own dialog on
// the first EN_CHANGE (settings dialog, round-4 R-1).
constexpr int kIdEdit = 1001;

struct State {
    std::wstring text;
    bool ok = false;
};

std::wstring Trimmed(HWND edit) {
    const int len = GetWindowTextLengthW(edit);
    std::wstring t(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(edit, t.data(), static_cast<int>(t.size()));
    t.resize(static_cast<size_t>(len));
    const size_t b = t.find_first_not_of(L" \t");
    if (b == std::wstring::npos) return {};
    return t.substr(b, t.find_last_not_of(L" \t") - b + 1);
}

void Accept(HWND h) {
    auto* st = reinterpret_cast<State*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!st) return;
    st->text = Trimmed(GetDlgItem(h, kIdEdit));
    if (st->text.empty()) return;   // an empty name is not an answer
    st->ok = true;
    DestroyWindow(h);
}

LRESULT CALLBACK DlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_COMMAND:
            if (LOWORD(w) == IDOK && HIWORD(w) == BN_CLICKED) {
                Accept(h);
                return 0;
            }
            if (LOWORD(w) == IDCANCEL && HIWORD(w) == BN_CLICKED) {
                DestroyWindow(h);
                return 0;
            }
            break;   // kIdEdit's EN_CHANGE: nothing to do
        default:
            break;
    }
    return DefWindowProcW(h, m, w, l);
}

} // namespace

bool PromptText(HWND owner, HINSTANCE inst, const wchar_t* title,
                const std::wstring& instruction, const std::wstring& initial,
                std::wstring& out, size_t maxChars) {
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

    State st;
    RECT or_{};
    GetWindowRect(owner, &or_);
    const int W = UiScale(owner, 440), H = UiScale(owner, 112);
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass, title,
        WS_POPUPWINDOW | WS_CAPTION,
        or_.left + ((or_.right - or_.left) - W) / 2,
        or_.top + ((or_.bottom - or_.top) - H) / 3,
        W, H, owner, nullptr, inst, nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));
    HFONT font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    auto mk = [&](const wchar_t* cls, const std::wstring& text, DWORD style,
                  int x, int y, int w, int h, int id) {
        HWND c = CreateWindowExW(
            (wcscmp(cls, L"EDIT") == 0) ? WS_EX_CLIENTEDGE : 0, cls,
            text.c_str(), style, x, y, w, h, dlg,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return c;
    };
    const int px = UiScale(owner, 12);
    const int cw = W - 2 * px;   // client width minus the frame
    mk(L"STATIC", instruction, WS_CHILD | WS_VISIBLE, px, px,
       cw - UiScale(owner, 6), UiScale(owner, 20), 0);
    HWND edit = mk(L"EDIT", initial,
                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                   px, px + UiScale(owner, 26), cw - UiScale(owner, 6),
                   UiScale(owner, 24), kIdEdit);
    SendMessageW(edit, EM_LIMITTEXT, static_cast<WPARAM>(maxChars), 0);
    const int by = px + UiScale(owner, 60);
    mk(L"BUTTON", L"确定", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
       W - px - UiScale(owner, 196), by, UiScale(owner, 90), UiScale(owner, 26), IDOK);
    mk(L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
       W - px - UiScale(owner, 100), by, UiScale(owner, 90), UiScale(owner, 26), IDCANCEL);

    EnableWindow(owner, FALSE);   // modal
    ShowWindow(dlg, SW_SHOW);
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);

    MSG msg{};
    BOOL got = 0;
    while (IsWindow(dlg) && (got = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        // Enter / Esc decided here: this is not a DIALOG-class window, so
        // IsDialogMessage's default-button lookup does not apply.
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
            (msg.hwnd == edit || msg.hwnd == dlg)) {
            Accept(dlg);
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE &&
            (msg.hwnd == edit || msg.hwnd == dlg)) {
            DestroyWindow(dlg);
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {   // Tab order between the controls
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    // A WM_QUIT arriving inside a hand-rolled pump must be re-posted or the
    // process zombies on (same lesson as the settings dialog).
    if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
    EnableWindow(owner, TRUE);
    SetActiveWindow(owner);
    if (!st.ok) return false;
    out = st.text;
    return true;
}

} // namespace dialogs
} // namespace minisys
