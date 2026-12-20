#pragma once
#include <windows.h>

#include <string>

namespace minisys {
namespace dialogs {

// v2.29: one-line text input. The project has no dialog resources, so the
// window is built at run time (the same pattern as settings_dlg::Show):
// Enter = OK, Esc = cancel, Tab moves between the edit and the buttons.
// Returns false on cancel or when the text is empty.
bool PromptText(HWND owner, HINSTANCE inst, const wchar_t* title,
                const std::wstring& instruction, const std::wstring& initial,
                std::wstring& out, size_t maxChars = 40);

} // namespace dialogs
} // namespace minisys
