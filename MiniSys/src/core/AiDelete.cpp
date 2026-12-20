#include "core/AiDelete.h"

#include "core/AiCache.h"
#include "core/GuardRails.h"
#include "core/OperationLog.h"
#include "core/PermanentDeleteOp.h"
#include "core/TabId.h"
#include "util/Json.h"
#include "util/Logger.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace minisys {
namespace AiDelete {
namespace {

std::wstring Trim(const std::wstring& s) {
    size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return {};
    size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

// Current disk attributes (size + mtime), false when the path is gone or
// unreadable.
bool DiskFacts(const fs::path& p, unsigned long long& sizeOut,
               uint64_t& mtimeOut, bool& isDirOut) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(LongPath(p).c_str(), GetFileExInfoStandard,
                              &fad)) {
        return false;
    }
    isDirOut = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    sizeOut = (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32) |
              static_cast<unsigned long long>(fad.nFileSizeLow);
    mtimeOut = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
               static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    return true;
}

std::wstring TimestampNow() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return FormatW(L"%04d-%02d-%02d %02d:%02d:%02d",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                   st.wSecond);
}

} // namespace

std::vector<Request> ParseRequestFile(const fs::path& file, size_t& skippedLines) {
    skippedLines = 0;
    std::vector<Request> out;
    std::ifstream f(file, std::ios::binary);
    if (!f) return out;
    std::string utf8((std::istreambuf_iterator<char>(f)), {});
    auto text = Utf8ToWide(utf8);
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line = text.substr(
            pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        pos = (nl == std::wstring::npos) ? text.size() : nl + 1;
        line = Trim(line);
        if (line.empty() || line[0] == L'#') continue;

        Request r;
        r.raw = line;
        if (line[0] == L'{') {
            Json j;
            std::wstring err;
            if (Json::Parse(line, j, err) && j.IsObject()) {
                r.path = j.Get(L"path").AsString();
                r.sizeBytes = static_cast<unsigned long long>(
                    j.Get(L"sizeBytes").AsNumber(0));
                r.lastWriteFiletime = static_cast<uint64_t>(
                    j.Get(L"lastWriteFiletime").AsNumber(0));
            }
        } else {
            // Strip one pair of surrounding quotes if present.
            if (line.size() >= 2 && line.front() == L'"' && line.back() == L'"') {
                line = line.substr(1, line.size() - 2);
            }
            r.path = line;
        }
        if (r.path.empty()) {
            ++skippedLines;
            continue;
        }
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<ScanItem> LoadUniverse() {
    std::vector<ScanItem> universe;
    std::set<std::wstring> seen;
    // Junk first (rule metadata is richest), then the rest.
    // An explicit list on purpose: v2.29's 软件清单 (results-software.jsonl)
    // is an inventory whose `path` is an install directory — it must never
    // become a delete candidate, so TabId::Software stays out.
    const TabId order[] = { TabId::Junk, TabId::LargeFiles, TabId::Search,
                            TabId::FolderTree, TabId::Apps };
    for (TabId tab : order) {
        std::vector<ScanItem> items;
        uint64_t scanAt = 0;
        if (!AiCache::LoadTab(tab, items, scanAt)) continue;
        for (auto& it : items) {
            if (it.path.empty()) continue;
            if (seen.insert(ToLower(it.path.wstring())).second) {
                universe.push_back(std::move(it));
            }
        }
    }
    return universe;
}

Plan Evaluate(const std::vector<Request>& requests,
              const std::vector<ScanItem>& universe) {
    Plan plan;

    // Universe lookup: lowercased path → item.
    std::map<std::wstring, const ScanItem*> byPath;
    // Duplicate groups from the universe (same contract as the GUI's F1).
    std::map<std::wstring, std::vector<const ScanItem*>> groups;
    for (const auto& it : universe) {
        if (it.path.empty()) continue;
        const ScanItem* p = &it;
        byPath[ToLower(it.path.wstring())] = p;
        if (!it.groupKey.empty()) groups[it.groupKey].push_back(p);
    }

    // Requested set (lowercased, deduped).
    std::set<std::wstring> requested;
    for (const auto& r : requests) {
        if (!r.path.empty()) requested.insert(ToLower(r.path.wstring()));
    }

    // F1: a duplicate group requested in full keeps its newest member.
    std::set<std::wstring> heldBack;
    for (const auto& [key, members] : groups) {
        if (members.size() < 2) continue;
        bool allRequested = true;
        for (const auto* m : members) {
            if (!requested.count(ToLower(m->path.wstring()))) {
                allRequested = false;
                break;
            }
        }
        if (!allRequested) continue;
        const ScanItem* newest = members[0];
        for (const auto* m : members) {
            if (m->lastWriteFiletime > newest->lastWriteFiletime) newest = m;
        }
        heldBack.insert(ToLower(newest->path.wstring()));
    }

    for (const auto& r : requests) {
        Decision d;
        d.rawPath = r.raw;
        d.path = r.path;

        auto uniIt = byPath.find(ToLower(r.path.wstring()));
        if (uniIt == byPath.end()) {
            d.status = Status::SkippedNotInCache;
            d.reason = L"路径不在 AI 缓存中（先运行 -ai-scan 并以缓存中的路径为准）";
            plan.decisions.push_back(std::move(d));
            continue;
        }
        const ScanItem& uni = *uniIt->second;
        d.sizeBytes = uni.sizeBytes;

        // v2.29: a display-only row is never a delete candidate, whichever
        // tab file it came from (the GUI's exec path refuses them too).
        if (uni.strategy == CleanStrategy::InfoOnly || uni.riskLevel == RiskLevel::InfoOnly) {
            d.status = Status::SkippedProtected;
            d.reason = L"只读条目（清单 / 分析行），不可删除";
            plan.decisions.push_back(std::move(d));
            continue;
        }

        // The universe row may carry a group whose newest member is held.
        if (!uni.groupKey.empty() &&
            heldBack.count(ToLower(uni.path.wstring()))) {
            d.status = Status::SkippedDupGroup;
            d.reason = L"重复文件组保护：整组请求时自动保留最新一份（F1）";
            plan.decisions.push_back(std::move(d));
            continue;
        }

        // Hard rails — identical semantics to the GUI execution path.
        if (GuardRails::IsProtectedPath(r.path)) {
            d.status = Status::SkippedProtected;
            d.reason = L"受保护系统路径，拒绝操作";
            plan.decisions.push_back(std::move(d));
            continue;
        }
        unsigned long long sizeNow = 0;
        uint64_t mtimeNow = 0;
        bool isDir = false;
        if (!DiskFacts(r.path, sizeNow, mtimeNow, isDir)) {
            d.status = Status::SkippedMissing;
            d.reason = L"路径已不存在";
            plan.decisions.push_back(std::move(d));
            continue;
        }
        if (IsReparsePoint(r.path)) {
            d.status = Status::SkippedReparse;
            d.reason = L"路径是 Junction/符号链接，拒绝操作";
            plan.decisions.push_back(std::move(d));
            continue;
        }
        // TOCTOU re-verify against the scanned snapshot (irreversible
        // semantics — no Safe-level mtime skip, REVIEW-2026-11-13 F4).
        bool changed = false;
        if (!isDir && uni.sizeBytes != 0 && sizeNow != uni.sizeBytes) {
            changed = true;
            d.reason = FormatW(L"大小已变化（扫描时 %s → 现在 %s）",
                               FormatSize(uni.sizeBytes).c_str(),
                               FormatSize(sizeNow).c_str());
        } else if (uni.lastWriteFiletime != 0 &&
                   mtimeNow != uni.lastWriteFiletime) {
            changed = true;
            d.reason = L"修改时间已变化（内容与扫描时不同），请重新扫描";
        } else if (r.sizeBytes != 0 && !isDir && sizeNow != r.sizeBytes) {
            changed = true;
            d.reason = L"请求文件中记录的大小与磁盘不符";
        } else if (r.lastWriteFiletime != 0 &&
                   mtimeNow != r.lastWriteFiletime) {
            changed = true;
            d.reason = L"请求文件中记录的修改时间与磁盘不符";
        }
        if (changed) {
            d.status = Status::SkippedChanged;
            plan.decisions.push_back(std::move(d));
            continue;
        }

        d.status = Status::Delete;
        ++plan.deleteCount;
        plan.deleteBytes += uni.sizeBytes;
        plan.decisions.push_back(std::move(d));
    }
    return plan;
}

std::wstring StatusKey(Status s) {
    switch (s) {
        case Status::Delete:            return L"PENDING_DELETE";
        case Status::Deleted:           return L"DELETED";
        case Status::SkippedNotInCache: return L"SKIPPED_NOT_IN_CACHE";
        case Status::SkippedProtected:  return L"SKIPPED_PROTECTED";
        case Status::SkippedMissing:    return L"SKIPPED_MISSING";
        case Status::SkippedReparse:    return L"SKIPPED_REPARSE";
        case Status::SkippedChanged:    return L"SKIPPED_CHANGED";
        case Status::SkippedDupGroup:   return L"SKIPPED_DUP_GROUP";
        case Status::Failed:            return L"FAILED";
    }
    return L"UNKNOWN";
}

int Run(const fs::path& requestFile, bool dryRun, std::wstring& summaryOut) {
    // Refuse to race the GUI instance on history.jsonl / the same caches.
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\MiniSys.SingleInstance");
    bool guiRunning = single && GetLastError() == ERROR_ALREADY_EXISTS;
    if (single) CloseHandle(single);
    if (guiRunning) {
        summaryOut = L"GUI 实例正在运行（history.jsonl 会被并发写入）。请先关闭它，或使用 -takeover。";
        return 3;
    }

    size_t skippedLines = 0;
    auto requests = ParseRequestFile(requestFile, skippedLines);
    if (requests.empty()) {
        summaryOut = L"请求文件为空或无法读取: " + requestFile.wstring();
        return 1;
    }

    auto universe = LoadUniverse();
    if (universe.empty()) {
        summaryOut = L"AI 缓存为空 — 请先运行 MiniSys.exe -ai-scan（或在 GUI 中完成各页扫描）。";
        return 4;
    }

    auto plan = Evaluate(requests, universe);

    if (!dryRun) {
        for (auto& d : plan.decisions) {
            if (d.status != Status::Delete) continue;
            PermanentDeleteOp op(d.path, d.sizeBytes);
            std::wstring err;
            if (op.Execute(err)) {
                d.status = Status::Deleted;
                d.reason = L"已永久删除（不进回收站）";
            } else {
                d.status = Status::Failed;
                d.reason = err;
            }
        }
    }

    // Report: {"_meta":{...}} line + one line per decision.
    unsigned long long freed = 0, deleted = 0, skipped = 0, failed = 0;
    std::string report;
    {
        Json meta = Json::Object();
        meta.Set(L"tool", Json(L"MiniSys"));
        meta.Set(L"mode", Json(L"ai-delete"));
        meta.Set(L"generatedAt", Json(TimestampNow()));
        meta.Set(L"requestFile", Json(requestFile.wstring()));
        meta.Set(L"dryRun", Json(dryRun));
        meta.Set(L"requested", Json(static_cast<double>(requests.size())));
        meta.Set(L"note", Json(
            L"PENDING_DELETE appears only in dry runs. Statuses: DELETED / "
            L"SKIPPED_NOT_IN_CACHE / SKIPPED_PROTECTED / SKIPPED_MISSING / "
            L"SKIPPED_REPARSE / SKIPPED_CHANGED / SKIPPED_DUP_GROUP / FAILED."));
        Json wrap = Json::Object();
        wrap.Set(L"_meta", meta);
        report = WideToUtf8(wrap.Dump());
        report += "\n";
    }
    for (const auto& d : plan.decisions) {
        if (d.status == Status::Deleted) {
            ++deleted;
            freed += d.sizeBytes;
        } else if (d.status == Status::Failed) {
            ++failed;
        } else {
            ++skipped;
        }
        Json j = Json::Object();
        j.Set(L"path", Json(d.path.wstring()));
        j.Set(L"status", Json(StatusKey(d.status)));
        if (!d.reason.empty()) j.Set(L"reason", Json(d.reason));
        j.Set(L"sizeBytes", Json(static_cast<double>(d.sizeBytes)));
        report += WideToUtf8(j.Dump());
        report += "\n";
    }
    {
        auto rep = AiCache::Dir() / L"ai-delete-report.jsonl";
        try {
            fs::create_directories(rep.parent_path());
            std::ofstream rf(rep, std::ios::binary | std::ios::trunc);
            if (rf) rf << report;
        } catch (...) {
        }
    }

    MS_LOG_INFO(L"ai-delete: requested=%zu deleted=%llu skipped=%llu failed=%llu%s",
                requests.size(), deleted, skipped, failed,
                dryRun ? L" (dry-run)" : L"");
    summaryOut = FormatW(
        L"请求 %zu 项：%s删除 %llu（释放 %s），跳过 %llu，失败 %llu。"
        L"逐项结果见 %s。",
        requests.size(), dryRun ? L"[演练] 将删除 " : L"",
        dryRun ? static_cast<unsigned long long>(plan.deleteCount) : deleted,
        FormatSize(plan.deleteBytes).c_str(),
        dryRun ? static_cast<unsigned long long>(
                     plan.decisions.size() - plan.deleteCount)
               : skipped,
        failed, (AiCache::Dir() / L"ai-delete-report.jsonl").wstring().c_str());
    return failed > 0 ? 2 : 0;
}

} // namespace AiDelete
} // namespace minisys
