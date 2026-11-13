#include "core/Scope.h"

#include "core/Settings.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <set>

namespace fs = std::filesystem;

namespace minisys {
namespace {

// Test override (empty string = no override → read Settings).
std::wstring g_testDrives;
std::vector<std::wstring> g_testPaths;
bool g_testOverride = false;

std::wstring NormalizedSelection() {
    if (g_testOverride) return g_testDrives;
    Settings s = Settings::Load();
    if (!s.scopeDrives.empty()) return s.scopeDrives;
    // v2.25 migration: the old LargeFiles-only drive filter carries over
    // as the initial global scope so nobody's restriction silently
    // widens to all disks.
    return s.largeFilesDrives;
}

std::vector<wchar_t> SelectedLetters() {
    std::vector<wchar_t> letters;
    for (wchar_t c : NormalizedSelection()) {
        wchar_t l = ::towupper(c);
        if (l >= L'A' && l <= L'Z') letters.push_back(l);
    }
    return letters;
}

std::vector<std::wstring> RawExtraPaths() {
    if (g_testOverride) return g_testPaths;
    return Settings::Load().scopePaths;
}

} // namespace

std::vector<std::wstring> Scope::Drives() {
    auto fixed = EnumerateDrives();
    auto letters = SelectedLetters();
    if (letters.empty()) return fixed;   // default: ALL fixed drives
    std::vector<std::wstring> out;
    for (const auto& root : fixed) {
        if (root.empty()) continue;
        wchar_t l = ::towupper(root[0]);
        for (wchar_t x : letters) {
            if (x == l) { out.push_back(root); break; }
        }
    }
    // Never scan nothing: a selection with zero fixed drives falls back to
    // all (the dialog refuses to save such a state, this is the safety net).
    return out.empty() ? fixed : out;
}

bool Scope::DriveSelected(wchar_t letter) {
    auto letters = SelectedLetters();
    if (letters.empty()) return true;
    wchar_t l = ::towupper(letter);
    for (wchar_t x : letters) {
        if (x == l) return true;
    }
    return false;
}

std::vector<fs::path> Scope::ExtraPaths() {
    std::vector<fs::path> out;
    std::set<std::wstring> seen;
    std::error_code ec;
    for (const auto& raw : RawExtraPaths()) {
        if (raw.size() < 3 || raw[1] != L':') continue;   // absolute only
        fs::path p(raw);
        if (!fs::exists(p, ec)) continue;
        auto key = ToLower(p.wstring());
        if (!seen.insert(key).second) continue;
        out.push_back(std::move(p));
    }
    return out;
}

std::wstring Scope::Describe() {
    auto selected = Drives();
    if (selected.size() >= EnumerateDrives().size()) return L"全部固定磁盘";
    std::wstring out;
    for (const auto& root : selected) {
        if (!out.empty()) out += L" ";
        out += std::wstring(1, ::towupper(root[0])) + L":";
    }
    return out.empty() ? L"全部固定磁盘" : out;
}

void Scope::SetForTesting(const std::wstring& drives,
                          const std::vector<std::wstring>& paths) {
    g_testDrives = drives;
    g_testPaths = paths;
    g_testOverride = true;
}

} // namespace minisys
