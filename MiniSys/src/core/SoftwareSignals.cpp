// v2.30: matching the system snapshot onto the inventory. Rules and the
// reason for each are in docs/DESIGN-v2.30-software-uninstall.md (参考信息).
#include "core/SoftwareSignals.h"

#include "core/SoftwareUninstall.h"
#include "util/Logger.h"
#include "util/Parallel.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <algorithm>
#include <atomic>
#include <filesystem>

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
    ParallelFor(todo.size(), [&](size_t k) {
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
    });
}

void MeasureComponents(std::vector<SoftwareEntry>& entries) {
    std::vector<size_t> todo;
    for (size_t i = 0; i < entries.size(); i++) {
        const SoftwareEntry& e = entries[i];
        // A Python package is summed from its RECORD by the collector; its
        // folder may be one it shares with other packages.
        const bool python = !e.sources.empty() && e.sources.front() == SoftwareSource::PythonPkg;
        if (python || e.sizeSource != SizeSource::Unknown || e.installLocation.empty() ||
            !SoftwareInventory::IsComponent(e)) {
            continue;
        }
        todo.push_back(i);
    }
    const ULONGLONG start = GetTickCount64();
    // Two budgets, so a cold disk with an antivirus looking at every folder
    // costs seconds, not a size on every second package: 2 s for any one
    // package (one with tens of thousands of small files is reported without
    // a size rather than stalling the scan), and 8 s for all of them together.
    const ULONGLONG allDone = start + 8000;
    std::atomic<size_t> sized(0);
    ParallelFor(todo.size(), [&](size_t k) {
        SoftwareEntry& e = entries[todo[k]];
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG deadline = std::min(now + 2000, std::max(now + 50, allDone));
        bool complete = true;
        const unsigned long long size = SizeWithDeadline(fs::path(e.installLocation), deadline, complete);
        if (complete && size > 0) {
            e.sizeBytes = size;
            e.sizeSource = SizeSource::Measured;
            ++sized;
        }
    });
    MS_LOG_INFO(L"包与扩展体积: %zu 项中 %zu 项实测，用时 %llu ms", todo.size(), sized.load(),
                static_cast<unsigned long long>(GetTickCount64() - start));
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
