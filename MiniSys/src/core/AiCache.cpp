#include "core/AiCache.h"

#include "core/JunkRules.h"
#include "core/Scope.h"
#include "util/Json.h"
#include "util/Logger.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

namespace minisys {
namespace AiCache {

namespace {

std::filesystem::path g_dirOverride;

std::filesystem::path DefaultDir() {
    return AppDataDir() / L"ai";
}

std::wstring TimestampNow() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return FormatW(L"%04d-%02d-%02d %02d:%02d:%02d",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                   st.wSecond);
}

// FILETIME ticks → "yyyy-MM-dd HH:mm" (local). 0 → "".
std::wstring FiletimeText(uint64_t ft) {
    if (ft == 0) return {};
    FILETIME localFt{};
    SYSTEMTIME st{};
    ULARGE_INTEGER ul{};
    ul.QuadPart = ft;
    FILETIME in{};
    in.dwLowDateTime = ul.LowPart;
    in.dwHighDateTime = ul.HighPart;
    if (!FileTimeToLocalFileTime(&in, &localFt) ||
        !FileTimeToSystemTime(&localFt, &st)) {
        return {};
    }
    return FormatW(L"%04d-%02d-%02d %02d:%02d",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
}

const wchar_t* RiskKey(RiskLevel r) {
    switch (r) {
        case RiskLevel::Safe:     return L"safe";
        case RiskLevel::Cautious: return L"cautious";
        case RiskLevel::Advanced: return L"advanced";
        default:                  return L"info";
    }
}

const wchar_t* StrategyKey(CleanStrategy s) {
    switch (s) {
        case CleanStrategy::Delegate: return L"delegate";
        case CleanStrategy::InfoOnly: return L"info";
        default:                      return L"quarantine";
    }
}

bool WriteTextAtomic(const fs::path& path, const std::string& utf8) {
    try {
        fs::create_directories(path.parent_path());
        auto tmp = path;
        tmp += L".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return false;
            f << utf8;
        }
        if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        MS_LOG_WARN(L"AiCache write failed (%s): %hs", path.c_str(), ex.what());
        return false;
    }
}

} // namespace

std::filesystem::path Dir() {
    return g_dirOverride.empty() ? DefaultDir() : g_dirOverride;
}

void SetDirForTesting(const std::filesystem::path& p) {
    g_dirOverride = p;
}

std::wstring TabStem(TabId tab) {
    switch (tab) {
        case TabId::Junk:       return L"junk";
        case TabId::Search:     return L"search";
        case TabId::LargeFiles: return L"largefiles";
        case TabId::Apps:       return L"apps";
        case TabId::FolderTree: return L"foldertree";
        case TabId::Software:   return L"software";   // v2.29 (read-only inventory)
        default:                return {};
    }
}

bool ExportTab(TabId tab, const std::vector<ScanItem>& items,
               uint64_t scanAt, bool fromCache) {
    auto stem = TabStem(tab);
    if (stem.empty()) return false;   // history / unknown — not exported

    // Header first: what tool, what tab, when, which scope, how many rows.
    // The whole header is wrapped in a "_meta" object so consumers can tell
    // it from a row at a glance (rows never carry _meta).
    Json meta = Json::Object();
    meta.Set(L"tool", Json(L"MiniSys"));
    meta.Set(L"tab", Json(stem));
    meta.Set(L"generatedAt", Json(TimestampNow()));
    meta.Set(L"count", Json(static_cast<double>(items.size())));
    meta.Set(L"scope", Json(Scope::Describe()));
    if (scanAt != 0) {
        meta.Set(L"scannedAt", Json(FiletimeText(scanAt)));
        // u64 as a STRING — the Json number type is double and a FILETIME
        // (1.3e17) does not survive the round trip exactly.
        meta.Set(L"scannedAtFiletime", Json(std::to_wstring(scanAt)));
    }
    if (fromCache) meta.Set(L"restoredFromSessionCache", Json(true));
    meta.Set(L"note", Json(
        L"Rows are scan-time snapshots. Deletion happens via "
        L"MiniSys.exe -ai-delete (re-verifies every path against disk and "
        L"the protection tables). See docs/AI-INTERFACE.md."));
    Json wrap = Json::Object();
    wrap.Set(L"_meta", meta);

    std::string out = WideToUtf8(wrap.Dump());
    out += "\n";

    for (const auto& it : items) {
        Json j = Json::Object();
        j.Set(L"path", Json(it.path.wstring()));
        j.Set(L"sizeBytes", Json(static_cast<double>(it.sizeBytes)));
        if (it.sizeBytes) j.Set(L"size", Json(FormatSize(it.sizeBytes)));
        if (!it.category.empty()) j.Set(L"category", Json(it.category));
        if (!it.title.empty())    j.Set(L"title", Json(it.title));
        j.Set(L"risk", Json(RiskKey(it.riskLevel)));
        j.Set(L"recommended", Json(it.recommended));
        if (it.dangerous) j.Set(L"dangerous", Json(true));
        if (!it.ruleId.empty())   j.Set(L"ruleId", Json(it.ruleId));
        j.Set(L"strategy", Json(StrategyKey(it.strategy)));
        if (!it.command.empty())  j.Set(L"command", Json(it.command));
        if (!it.groupKey.empty()) j.Set(L"groupKey", Json(it.groupKey));
        if (it.lastWriteFiletime != 0) {
            // u64 as a STRING — exact round trip (double would truncate;
            // the -ai-delete TOCTOU gate compares this value bit-for-bit).
            j.Set(L"lastWriteFiletime", Json(std::to_wstring(it.lastWriteFiletime)));
            j.Set(L"mtime", Json(FiletimeText(it.lastWriteFiletime)));
        }
        if (!it.detail.empty())   j.Set(L"detail", Json(it.detail));
        // v2.29 软件清单: identity + descriptive fields. Rows are read-only
        // (risk "info", strategy "info") and AiDelete never loads that tab.
        if (!it.uid.empty())       j.Set(L"matchKey", Json(it.uid));
        if (!it.version.empty())   j.Set(L"version", Json(it.version));
        if (!it.publisher.empty()) j.Set(L"publisher", Json(it.publisher));
        if (!it.sources.empty())   j.Set(L"sources", Json(it.sources));
        // v2.30: 参考 tags — uninstall method, running, autostart, days
        // installed. Advice only: `delete` still refuses this tab.
        if (!it.hints.empty())     j.Set(L"hints", Json(it.hints));
    if (it.dateApprox)        j.Set(L"dateApprox", Json(true));
        out += WideToUtf8(j.Dump());
        out += "\n";
    }

    auto path = Dir() / (L"results-" + stem + L".jsonl");
    if (!WriteTextAtomic(path, out)) return false;
    WriteReadme();
    return true;
}

bool LoadTab(TabId tab, std::vector<ScanItem>& out, uint64_t& scanAtOut) {
    out.clear();
    scanAtOut = 0;
    auto stem = TabStem(tab);
    if (stem.empty()) return false;
    auto path = Dir() / (L"results-" + stem + L".jsonl");
    std::error_code ec;
    if (!fs::exists(path, ec)) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string utf8((std::istreambuf_iterator<char>(f)), {});
    auto text = Utf8ToWide(utf8);

    size_t pos = 0;
    bool first = true;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line = text.substr(
            pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        pos = (nl == std::wstring::npos) ? text.size() : nl + 1;
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) {
            line.pop_back();
        }
        if (line.empty()) continue;
        Json j;
        std::wstring err;
        if (!Json::Parse(line, j, err) || !j.IsObject()) continue;
        if (first) {
            first = false;
            const Json& m = j.Get(L"_meta");
            if (m.IsObject()) {
                // Written as a string (see ExportTab) — exact u64.
                scanAtOut = wcstoull(
                    m.Get(L"scannedAtFiletime").AsString().c_str(),
                    nullptr, 10);
                continue;   // header line, not a row
            }
        }
        ScanItem it;
        it.path = j.Get(L"path").AsString();
        if (it.path.empty()) continue;
        it.sizeBytes = static_cast<unsigned long long>(
            j.Get(L"sizeBytes").AsNumber(0));
        it.lastWriteFiletime = wcstoull(
            j.Get(L"lastWriteFiletime").AsString().c_str(), nullptr, 10);
        it.riskLevel = JunkRules::ParseRiskLevel(j.Get(L"risk").AsString());
        it.strategy = JunkRules::ParseStrategy(j.Get(L"strategy").AsString());
        it.ruleId = j.Get(L"ruleId").AsString();
        it.groupKey = j.Get(L"groupKey").AsString();
        it.recommended = j.Get(L"recommended").AsBool(false);
        it.dangerous = j.Get(L"dangerous").AsBool(false);
        it.command = j.Get(L"command").AsString();
        // v2.29 软件清单 fields (absent on every other tab).
        it.uid       = j.Get(L"matchKey").AsString();
        it.version   = j.Get(L"version").AsString();
        it.publisher = j.Get(L"publisher").AsString();
        it.sources   = j.Get(L"sources").AsString();
        it.hints     = j.Get(L"hints").AsString();
    it.dateApprox = j.Get(L"dateApprox").AsBool(false);
        out.push_back(std::move(it));
    }
    return true;
}

bool WriteReadme() {
    auto path = Dir() / L"README.txt";
    std::error_code ec;
    if (fs::exists(path, ec) && fs::file_size(path, ec) > 0) return true;
    std::string text =
        "MiniSys AI cache\n"
        "================\n\n"
        "results-<tab>.jsonl : scan/search/analysis snapshots (one JSON row "
        "per line; first line is a _meta header).\n\n"
        "Tabs: junk / search / largefiles / apps / foldertree / software.\n"
        "results-software.jsonl is the installed-software inventory — read-only,\n"
        "its rows are never accepted by -ai-delete (use `MiniSys.exe inventory`\n"
        "and `MiniSys.exe compare` for reports).\n\n"
        "To clean up paths from these files, write the paths (one per line, "
        "or JSON lines with \"path\") to a request file and run:\n\n"
        "    MiniSys.exe -ai-delete <request-file> [-dry-run]\n\n"
        "Every requested path is re-verified against disk and the "
        "protection tables before the irreversible delete; the verdict for "
        "each path lands in ai-delete-report.jsonl next to this file.\n\n"
        "Full contract: docs/AI-INTERFACE.md in the repository.\n";
    return WriteTextAtomic(path, text);
}

std::wstring StatusText() {
    std::wstring out = L"扫描范围: " + Scope::Describe() + L"\n";
    static const TabId kTabs[] = { TabId::Junk, TabId::LargeFiles, TabId::Search,
                                   TabId::FolderTree, TabId::Apps, TabId::Software };
    static const wchar_t* kLabels[] = { L"垃圾清理  ", L"大文件/去重", L"文件搜索  ",
                                        L"文件夹分析", L"应用迁移  ", L"软件清单  " };
    for (size_t i = 0; i < sizeof(kTabs) / sizeof(kTabs[0]); ++i) {
        std::vector<ScanItem> items;
        uint64_t scanAt = 0;
        std::wstring line = std::wstring(L"  ") + kLabels[i] + L": ";
        if (!LoadTab(kTabs[i], items, scanAt)) {
            out += line + L"（无缓存 — 未扫描过）\n";
            continue;
        }
        unsigned long long bytes = 0;
        for (const auto& it : items) bytes += it.sizeBytes;
        line += FormatW(L"%zu 项 / %s", items.size(), FormatSize(bytes).c_str());
        if (scanAt != 0) {
            line += L"，扫描于 " + FiletimeText(scanAt);
        } else {
            line += L"，时间未知（会话恢复的缓存）";
        }
        out += line + L"\n";
    }
    out += L"缓存目录: " + Dir().wstring() + L"\n";
    return out;
}

} // namespace AiCache
} // namespace minisys
