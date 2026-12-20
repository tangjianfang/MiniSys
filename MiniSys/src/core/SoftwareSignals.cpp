// v2.30: matching the system snapshot onto the inventory. Rules and the
// reason for each are in docs/DESIGN-v2.30-software-uninstall.md (参考信息).
#include "core/SoftwareSignals.h"

#include "core/SoftwareUninstall.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace minisys {
namespace SoftwareSignals {

namespace {

// A directory as a prefix key: trimmed, unquoted, no trailing backslash,
// lowercased.
std::wstring NormDir(const std::wstring& raw) {
    std::wstring s = raw;
    s.erase(std::remove(s.begin(), s.end(), L'"'), s.end());
    const size_t b = s.find_first_not_of(L" \t");
    if (b == std::wstring::npos) return {};
    s.erase(0, b);
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return ToLower(s);
}

// Is `pathLower` inside directory `dir`? A bare drive root ("c:") matches
// everything on the disk, so it matches nothing.
bool Under(const std::wstring& dir, const std::wstring& pathLower) {
    return dir.size() >= 3 && pathLower.rfind(dir + L"\\", 0) == 0;
}

void Push(std::vector<std::wstring>& v, const std::wstring& name) {
    if (!name.empty() && std::find(v.begin(), v.end(), name) == v.end()) v.push_back(name);
}

} // namespace

void Attach(std::vector<SoftwareEntry>& entries, const SystemSnapshot& sys) {
    struct Loc {
        std::wstring dir;
        size_t idx;
    };
    std::vector<Loc> locs;
    for (size_t i = 0; i < entries.size(); ++i) {
        entries[i].signals = RuntimeSignals{};
        const std::wstring d = NormDir(entries[i].installLocation);
        if (!d.empty()) locs.push_back({ d, i });
    }
    // Longest first: the first hit is the most specific install location.
    std::stable_sort(locs.begin(), locs.end(), [](const Loc& a, const Loc& b) {
        return a.dir.size() > b.dir.size();
    });
    std::vector<unsigned long long> memory(entries.size(), 0);

    for (const ProcessInfo& p : sys.processes) {
        size_t hit = entries.size();
        const std::wstring image = ToLower(p.image);
        if (!image.empty()) {
            for (const Loc& l : locs) {
                if (Under(l.dir, image)) { hit = l.idx; break; }
            }
        }
        if (hit == entries.size() && !p.packageFamily.empty()) {
            for (size_t i = 0; i < entries.size(); ++i) {
                const std::wstring& fam = entries[i].uninstall.packageFamilyName;
                if (!fam.empty() && IEquals(fam, p.packageFamily)) { hit = i; break; }
            }
        }
        if (hit == entries.size()) continue;
        Push(entries[hit].signals.processes, p.name);
        memory[hit] += p.workingSetBytes;
    }
    for (const ServiceInfo& s : sys.services) {
        const std::wstring bin = ToLower(s.binaryPath);
        for (const Loc& l : locs) {
            if (!Under(l.dir, bin)) continue;
            RuntimeSignals& sig = entries[l.idx].signals;
            Push(sig.services, s.displayName.empty() ? s.name : s.displayName);
            sig.hasDriver = sig.hasDriver || s.driver;
            break;
        }
    }
    for (const AutostartEntry& a : sys.autostart) {
        // A command line of up to 260 characters, quoted or not: containment
        // of the install location is the one test that holds for both. A
        // drive root ("d:") is contained in every path on that disk.
        const std::wstring cmd = ToLower(a.command);
        for (const Loc& l : locs) {
            if (l.dir.size() < 3 || cmd.find(l.dir + L"\\") == std::wstring::npos) continue;
            Push(entries[l.idx].signals.autostart, a.name);
            break;
        }
    }
    for (size_t i = 0; i < entries.size() && i < memory.size(); ++i) {
        entries[i].signals.processMemoryBytes = memory[i];
    }
}

int DaysSince(const std::wstring& isoDate) {
    if (isoDate.size() != 10 || isoDate[4] != L'-' || isoDate[7] != L'-') return -1;
    SYSTEMTIME day{};
    day.wYear = static_cast<WORD>(_wtoi(isoDate.substr(0, 4).c_str()));
    day.wMonth = static_cast<WORD>(_wtoi(isoDate.substr(5, 2).c_str()));
    day.wDay = static_cast<WORD>(_wtoi(isoDate.substr(8, 2).c_str()));
    if (day.wYear < 1980 || day.wMonth < 1 || day.wMonth > 12 || day.wDay < 1 || day.wDay > 31) return -1;
    FILETIME then{}, today{};
    if (!SystemTimeToFileTime(&day, &then)) return -1;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    now.wHour = now.wMinute = now.wSecond = now.wMilliseconds = 0;
    if (!SystemTimeToFileTime(&now, &today)) return -1;
    ULARGE_INTEGER a{}, b{};
    a.LowPart = then.dwLowDateTime;
    a.HighPart = then.dwHighDateTime;
    b.LowPart = today.dwLowDateTime;
    b.HighPart = today.dwHighDateTime;
    if (b.QuadPart < a.QuadPart) return 0;   // a clock that moved backwards
    return static_cast<int>((b.QuadPart - a.QuadPart) / 10000000ULL / 86400ULL);
}

unsigned long long SizeWithDeadline(const fs::path& root, ULONGLONG deadline, bool& complete) {
    complete = true;
    unsigned long long total = 0;
    std::vector<fs::path> stack{ root };
    unsigned sinceCheck = 0;
    while (!stack.empty()) {
        const fs::path dir = std::move(stack.back());
        stack.pop_back();
        WIN32_FIND_DATAW fd{};
        // \\?\ prefix: package data holds node_modules-like trees that exceed
        // MAX_PATH. Reparse points are skipped, never followed.
        HANDLE h = FindFirstFileExW(LongPath(dir / L"*").c_str(), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const wchar_t* n = fd.cFileName;
            if (n[0] == L'.' && (n[1] == L'\0' || (n[1] == L'.' && n[2] == L'\0'))) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                stack.push_back(dir / n);
            } else {
                total += (static_cast<unsigned long long>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            }
            if (++sinceCheck >= 64) {
                sinceCheck = 0;
                if (GetTickCount64() > deadline) {
                    complete = false;
                    FindClose(h);
                    return 0;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return total;
}

void MeasureAppData(std::vector<SoftwareEntry>& entries, const ProgressFn& progress) {
    const std::wstring base = LocalAppDataPath();
    if (base.empty()) return;
    std::vector<size_t> todo;
    for (size_t i = 0; i < entries.size(); ++i) {
        SoftwareEntry& e = entries[i];
        if (e.uninstall.packageFamilyName.empty()) continue;
        e.signals.appDataPath = base + L"\\Packages\\" + e.uninstall.packageFamilyName;
        std::error_code ec;
        if (fs::is_directory(fs::path(e.signals.appDataPath), ec)) todo.push_back(i);
    }
    std::atomic<size_t> next(0);
    auto work = [&] {
        for (;;) {
            const size_t k = next.fetch_add(1);
            if (k >= todo.size()) return;
            SoftwareEntry& e = entries[todo[k]];
            // 300 ms per package, then "unknown" rather than a slow scan.
            bool complete = true;
            const unsigned long long size =
                SizeWithDeadline(fs::path(e.signals.appDataPath), GetTickCount64() + 300, complete);
            if (complete) {
                e.signals.appDataBytes = size;
                e.signals.appDataKnown = true;
            }
            if (progress) progress(0, 0, L"测量应用数据: " + e.name);
        }
    };
    size_t threads = std::min<size_t>(4, std::max<size_t>(1, todo.size()));
    threads = std::min<size_t>(threads, std::max<size_t>(1, std::thread::hardware_concurrency()));
    std::vector<std::thread> pool;
    for (size_t i = 1; i < threads; ++i) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
}

void Finalize(std::vector<SoftwareEntry>& entries) {
    for (auto& e : entries) {
        e.installedDays = DaysSince(e.installDate);
        const SoftwareUninstall::Plan plan = SoftwareUninstall::BuildPlan(e, SoftwareUninstall::Options{});
        e.uninstallMethod = plan.method;
        e.hints = SoftwareUninstall::HintTags(e, plan);
    }
}

} // namespace SoftwareSignals
} // namespace minisys
