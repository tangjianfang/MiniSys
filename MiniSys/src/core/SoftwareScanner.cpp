#include "core/SoftwareScanner.h"

#include "util/Logger.h"
#include "util/StringUtils.h"

#include <windows.h>

namespace minisys {

std::mutex SoftwareScanner::lastMu_;
InventorySnapshot SoftwareScanner::last_;

namespace {

const wchar_t* SourceTag(SoftwareSource s) {
    switch (s) {
        case SoftwareSource::Arp64:   return L"arp64";
        case SoftwareSource::Arp32:   return L"arp32";
        case SoftwareSource::ArpUser: return L"arpuser";
        case SoftwareSource::Appx:    return L"appx";
    }
    return L"arp64";
}

// "Arp64,Appx" — the JSON spelling of the sources, as the report uses it.
std::wstring SourceTags(const std::vector<SoftwareSource>& sources) {
    std::wstring out;
    for (SoftwareSource s : sources) {
        if (!out.empty()) out += L',';
        out += SoftwareInventory::SourceKey(s);
    }
    return out;
}

// "yyyy-MM-dd" → FILETIME (for the 安装日期 column's sort); 0 when unknown.
uint64_t FiletimeOfIsoDate(const std::wstring& iso) {
    if (iso.size() != 10) return 0;
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(_wtoi(iso.substr(0, 4).c_str()));
    st.wMonth = static_cast<WORD>(_wtoi(iso.substr(5, 2).c_str()));
    st.wDay = static_cast<WORD>(_wtoi(iso.substr(8, 2).c_str()));
    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft)) return 0;
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

} // namespace

void SoftwareScanner::Scan(std::vector<ScanItem>& out,
                           ProgressFn progress,
                           const std::atomic<bool>& cancel) {
    std::wstring err;
    InventorySnapshot snap = SoftwareInventory::Scan(cfg_, cancel, progress, &err);
    out = ToItems(snap.entries);
    if (!err.empty()) MS_LOG_WARN(L"SoftwareScanner: %s", err.c_str());
    std::lock_guard<std::mutex> g(lastMu_);
    last_ = std::move(snap);
}

std::vector<ScanItem> SoftwareScanner::ToItems(const std::vector<SoftwareEntry>& entries) {
    std::vector<ScanItem> out;
    out.reserve(entries.size());
    for (const auto& e : entries) {
        ScanItem it;
        // The category column shows the id; the presenter maps it to its label
        // (built-in table, or the name after "u_" for the user's own).
        it.category = e.category;
        it.title = e.name;
        if (!e.installLocation.empty()) {
            it.path = e.installLocation;
        } else {
            it.path = std::wstring(L"software:") + SourceTag(e.sources.empty()
                                   ? SoftwareSource::Arp64 : e.sources.front()) +
                      L"/" + e.matchKey + L"@" + e.version;
        }
        it.sizeBytes = e.sizeBytes;
        it.createTime = FiletimeOfIsoDate(e.installDate);
        it.uid = e.matchKey;
        it.version = e.version;
        it.publisher = e.publisher;
        it.sources = SourceTags(e.sources);
        it.detail = SoftwareInventory::CategoryLabel(e.category);
        if (!e.publisher.empty()) it.detail += L"\n发布者: " + e.publisher;
        if (!e.installLocation.empty()) it.detail += L"\n安装位置: " + e.installLocation;
        if (!e.reparseTarget.empty()) it.detail += L"\n已迁移（Junction）→ " + e.reparseTarget;
        // v2.31: a fallback date is marked, and the detail says what it is.
        const bool approx = e.installDateSource == InstallDateSource::FolderCreated ||
                            e.installDateSource == InstallDateSource::RegistryKey;
        if (!e.installDate.empty()) {
            it.dateApprox = approx;
            it.detail += std::wstring(L"\n安装日期: ") + (approx ? L"≈ " : L"") + e.installDate +
                         (approx ? L"（" + SoftwareInventory::DateSourceLabel(e.installDateSource) + L"）"
                                 : std::wstring());
        } else {
            it.detail += L"\n安装日期: —";
        }
        // v2.31: what a package manager says about a component.
        for (size_t at = 0; !e.description.empty() && at <= e.description.size();) {
            const size_t eol = e.description.find(L'\n', at);
            const std::wstring part =
                e.description.substr(at, eol == std::wstring::npos ? std::wstring::npos : eol - at);
            if (!part.empty()) it.detail += std::wstring(L"\n") + (at == 0 ? L"说明: " : L"  ") + part;
            if (eol == std::wstring::npos) break;
            at = eol + 1;
        }
        if (e.isInbox) it.detail += L"\n系统自带";
        if (e.isUpdate) it.detail += L"\n更新补丁";
        if (e.isHidden) it.detail += L"\n隐藏组件";
        // v2.30: the 参考 column, the JSONL mirror and the search box all read
        // this one string ("Windows Installer · 可静默 · 运行中 2").
        for (size_t k = 0; k < e.hints.size(); ++k) {
            if (k) it.hints += L" · ";
            it.hints += e.hints[k];
        }
        if (!it.hints.empty()) it.detail += L"\n参考: " + it.hints;
        // Display-only by construction: the exec button never counts these and
        // OnExecute refuses them outright.
        it.recommended = false;
        it.riskLevel = RiskLevel::InfoOnly;
        it.strategy = CleanStrategy::InfoOnly;
        out.push_back(std::move(it));
    }
    return out;
}

InventorySnapshot SoftwareScanner::LastSnapshot() {
    std::lock_guard<std::mutex> g(lastMu_);
    return last_;
}

bool SoftwareScanner::FindEntry(const ScanItem& item, SoftwareEntry& out) {
    std::lock_guard<std::mutex> g(lastMu_);
    for (const auto& e : last_.entries) {
        if (e.matchKey != item.uid || e.version != item.version) continue;
        out = e;
        return true;
    }
    return false;
}

} // namespace minisys
