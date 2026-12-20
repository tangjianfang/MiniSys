#include "core/SoftwareCompare.h"

#include "util/Json.h"
#include "util/StringUtils.h"

#include <algorithm>
#include <map>
#include <set>

namespace minisys {
namespace SoftwareCompare {
namespace {

// Everything one machine has for one product.
struct Agg {
    CompareSide side;
    const SoftwareEntry* rep = nullptr;   // first entry seen: name / publisher / category
    bool skip = false;                    // inbox app or update: not the user's job to install
    bool isInbox = false;                 // which of the two, for the note
    std::set<std::wstring> versions;      // "" when a side registered no version
};

bool HasSource(const std::vector<SoftwareSource>& v, SoftwareSource s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

std::vector<std::wstring> SortedVersions(const std::set<std::wstring>& in) {
    std::vector<std::wstring> v(in.begin(), in.end());
    std::sort(v.begin(), v.end(), SoftwareInventory::VersionLess);
    return v;
}

// "3.12.10、3.13.7" — in version order, an unregistered version spelled out.
std::wstring SortedText(const std::set<std::wstring>& in) {
    std::wstring out;
    const std::vector<std::wstring> v = SortedVersions(in);
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += L"、";
        out += v[i].empty() ? L"（未登记版本）" : v[i];
    }
    return out;
}

std::wstring SortedText(const std::vector<std::wstring>& unsorted) {
    return SortedText(std::set<std::wstring>(unsorted.begin(), unsorted.end()));
}

// Groups one snapshot by identity. `canon` is shared by both sides (the old
// PC is built first): an identity seen on the old PC lets the new PC's
// differently-spelled name land in the same group through its alias.
void BuildSide(const InventorySnapshot& s, const CompareOptions& opt,
               std::map<std::wstring, Agg>& out, std::map<std::wstring, std::wstring>& canon) {
    for (const auto& e : s.entries) {
        if (e.isHidden) continue;   // components never take part
        std::wstring key;
        auto it = canon.find(e.matchKey);
        if (it != canon.end()) key = it->second;
        if (key.empty() && !e.alias.empty()) {
            auto ia = canon.find(e.alias);
            if (ia != canon.end()) key = ia->second;
        }
        if (key.empty()) key = e.matchKey;
        canon[e.matchKey] = key;
        if (!e.alias.empty()) canon[e.alias] = key;

        Agg& a = out[key];
        if (!a.rep) a.rep = &e;
        a.versions.insert(e.version);
        if (e.isInbox) a.isInbox = true;
        if (!opt.includeInbox && e.isInbox) a.skip = true;
        if (!opt.includeUpdates && e.isUpdate) a.skip = true;
        if (e.sizeBytes > a.side.sizeBytes) {
            a.side.sizeBytes = e.sizeBytes;
            a.side.sizeSource = e.sizeSource;
        }
        if (a.side.installDate.empty()) a.side.installDate = e.installDate;
        if (a.side.location.empty()) a.side.location = e.installLocation;
        if (a.side.reparseTarget.empty()) a.side.reparseTarget = e.reparseTarget;
        if (a.side.url.empty()) a.side.url = e.urlInfo;
        for (SoftwareSource src : e.sources) {
            if (!HasSource(a.side.sources, src)) a.side.sources.push_back(src);
        }
    }
}

std::wstring LabelOf(const std::wstring& id, const InventorySnapshot& oldSnap,
                     const InventorySnapshot& newSnap) {
    // The old PC's label wins: that is where the user sorted the categories.
    auto it = oldSnap.categories.find(id);
    if (it != oldSnap.categories.end()) return it->second;
    it = newSnap.categories.find(id);
    if (it != newSnap.categories.end()) return it->second;
    return SoftwareInventory::CategoryLabel(id);
}

int StatusRank(CompareStatus s) {
    switch (s) {
        case CompareStatus::Missing: return 0;
        case CompareStatus::Partial: return 1;
        case CompareStatus::Version: return 2;
        case CompareStatus::Extra:   return 3;
        case CompareStatus::Matched: return 4;
        case CompareStatus::Skipped: return 5;
    }
    return 9;
}

void Count(CompareStatus s, size_t* matched, size_t* version, size_t* partial,
           size_t* missing, size_t* extra) {
    switch (s) {
        case CompareStatus::Matched: ++*matched; break;
        case CompareStatus::Version: ++*version; break;
        case CompareStatus::Partial: ++*partial; break;
        case CompareStatus::Missing: ++*missing; break;
        case CompareStatus::Extra:   ++*extra;   break;
        default: break;
    }
}

// Both sides have the product: are the versions the same? Anything not
// exactly equal is said in words, so the user never has to diff numbers.
void ClassifyPair(CompareRow& row, const Agg& o, const Agg& n) {
    if (o.versions.size() == 1 && n.versions.size() == 1) {
        const std::wstring a = *o.versions.begin();
        const std::wstring b = *n.versions.begin();
        if (a == b) return;
        if (b.empty()) {
            row.status = CompareStatus::Version;
            row.note = L"新机已安装，但没有登记版本号（旧机 " + a + L"），请手动确认";
            row.noteWarn = true;
            return;
        }
        if (a.empty()) {
            row.status = CompareStatus::Version;
            row.note = L"旧机没有登记版本号（新机 " + b + L"），请手动确认";
            row.noteWarn = true;
            return;
        }
        const int c = SoftwareInventory::CompareVersions(a, b);
        if (c == 0) return;                       // "12.0" vs "12.0.0": the same version
        row.status = CompareStatus::Version;
        // 2 is positive too — it must be tested before "older", or an
        // unorderable pair is reported as a downgrade.
        if (c < 0) {
            row.note = L"新机版本更新（" + a + L" → " + b + L"）";
        } else if (c == 1) {
            row.note = L"新机版本更旧（" + a + L" → " + b + L"）";
            row.noteWarn = true;
        } else {
            row.note = L"版本号写法不同（" + a + L" → " + b + L"），请手动确认";
            row.noteWarn = true;
        }
        return;
    }
    std::vector<std::wstring> missing, extra;
    for (const auto& v : o.versions) {
        if (n.versions.count(v) == 0) missing.push_back(v);
    }
    for (const auto& v : n.versions) {
        if (o.versions.count(v) == 0) extra.push_back(v);
    }
    if (missing.empty()) {                        // every old version is there
        if (!extra.empty()) {
            row.note = L"新机多出版本 " + SortedText(extra) + L"（旧机只有 " + SortedText(o.versions) + L"）";
        }
        return;
    }
    row.status = CompareStatus::Partial;
    row.note = L"缺少版本 " + SortedText(missing) + L"（新机 " + SortedText(n.versions) + L"）";
}

Json SideToJson(const CompareSide& s) {
    Json j = Json::Object();
    Json versions = Json::Array();
    for (const auto& v : s.versions) versions.Push(Json(v));
    j.Set(L"versions", std::move(versions));
    j.Set(L"sizeBytes", Json(static_cast<double>(s.sizeBytes)));
    j.Set(L"sizeSource", Json(SoftwareInventory::SizeKey(s.sizeSource)));
    j.Set(L"installDate", Json(s.installDate));
    j.Set(L"location", Json(s.location));
    j.Set(L"reparseTarget", Json(s.reparseTarget));
    j.Set(L"url", Json(s.url));
    Json sources = Json::Array();
    for (SoftwareSource src : s.sources) sources.Push(Json(SoftwareInventory::SourceKey(src)));
    j.Set(L"sources", std::move(sources));
    return j;
}

Json SideHeaderToJson(const wchar_t* label, const std::wstring& host,
                      const std::wstring& generatedAt, bool live, size_t total,
                      const MachineInfo& machine) {
    Json j = Json::Object();
    j.Set(L"label", Json(label));
    j.Set(L"host", Json(host));
    j.Set(L"generatedAt", Json(generatedAt));
    j.Set(L"live", Json(live));
    j.Set(L"total", Json(static_cast<double>(total)));
    j.Set(L"machine", SoftwareInventory::MachineToJson(machine));
    return j;
}

} // namespace

const wchar_t* StatusKey(CompareStatus s) {
    switch (s) {
        case CompareStatus::Missing: return L"MISSING";
        case CompareStatus::Partial: return L"PARTIAL";
        case CompareStatus::Version: return L"VERSION";
        case CompareStatus::Matched: return L"MATCHED";
        case CompareStatus::Extra:   return L"EXTRA";
        case CompareStatus::Skipped: return L"SKIPPED";
    }
    return L"MATCHED";
}

CompareResult Compare(const InventorySnapshot& oldSnap, const InventorySnapshot& newSnap,
                      const CompareOptions& opt, bool newIsLive) {
    CompareResult r;
    r.oldMachine = oldSnap.machine;
    r.newMachine = newSnap.machine;
    r.oldHost = oldSnap.machine.host;
    r.newHost = newSnap.machine.host;
    r.oldGeneratedAt = oldSnap.generatedAt;
    r.newGeneratedAt = newSnap.generatedAt;
    r.newIsLive = newIsLive;

    std::map<std::wstring, Agg> oldAgg, newAgg;
    std::map<std::wstring, std::wstring> canon;
    BuildSide(oldSnap, opt, oldAgg, canon);
    BuildSide(newSnap, opt, newAgg, canon);
    r.oldTotal = oldAgg.size();
    r.newTotal = newAgg.size();

    std::set<std::wstring> keys;
    for (const auto& kv : oldAgg) keys.insert(kv.first);
    for (const auto& kv : newAgg) keys.insert(kv.first);

    std::map<std::wstring, CategoryDiff> cats;
    r.rows.reserve(keys.size());
    for (const auto& key : keys) {
        const auto oi = oldAgg.find(key), ni = newAgg.find(key);
        const Agg* o = oi == oldAgg.end() ? nullptr : &oi->second;
        const Agg* n = ni == newAgg.end() ? nullptr : &ni->second;

        CompareRow row;
        row.matchKey = key;
        row.hasOld = o != nullptr;
        row.hasNew = n != nullptr;
        // The old PC's spelling is the one the user knows.
        const SoftwareEntry& lead = o ? *o->rep : *n->rep;
        row.name = lead.name.empty() ? key : lead.name;
        row.publisher = o && !o->rep->publisher.empty() ? o->rep->publisher : lead.publisher;
        row.category = lead.category.empty() ? std::wstring(L"other") : lead.category;
        row.categoryLabel = LabelOf(row.category, oldSnap, newSnap);
        if (o) {
            row.oldSide = o->side;
            row.oldSide.versions = SortedVersions(o->versions);
        }
        if (n) {
            row.newSide = n->side;
            row.newSide.versions = SortedVersions(n->versions);
        }

        if ((o && o->skip) || (n && n->skip)) {
            row.status = CompareStatus::Skipped;
            row.note = (o && o->isInbox) || (n && n->isInbox)
                           ? L"系统自带应用，随 Windows 一起安装"
                           : L"更新补丁，随主程序一起安装";
        } else if (!n) {
            row.status = CompareStatus::Missing;
            if (!o->side.reparseTarget.empty()) {
                row.note = L"旧机上这个应用的目录是 Junction，实际在 " + o->side.reparseTarget +
                           L"；新机装好后，数据要单独迁移";
                row.noteWarn = true;
            }
        } else if (!o) {
            row.status = CompareStatus::Extra;
        } else {
            row.status = CompareStatus::Matched;
            ClassifyPair(row, *o, *n);
        }

        Count(row.status, &r.matched, &r.version, &r.partial, &r.missing, &r.extra);
        if (row.status == CompareStatus::Skipped) {
            ++r.skipped;
        } else {
            CategoryDiff& c = cats[row.category];
            c.id = row.category;
            c.label = row.categoryLabel;
            if (row.hasOld) ++c.oldCount;
            if (row.hasNew) ++c.newCount;
            Count(row.status, &c.matched, &c.version, &c.partial, &c.missing, &c.extra);
        }
        r.rows.push_back(std::move(row));
    }

    // What the user has to act on comes first.
    std::sort(r.rows.begin(), r.rows.end(), [](const CompareRow& a, const CompareRow& b) {
        const int ra = StatusRank(a.status), rb = StatusRank(b.status);
        if (ra != rb) return ra < rb;
        const int c = _wcsicmp(a.categoryLabel.c_str(), b.categoryLabel.c_str());
        if (c != 0) return c < 0;
        return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
    });

    for (const auto& kv : cats) r.byCategory.push_back(kv.second);
    std::sort(r.byCategory.begin(), r.byCategory.end(), [](const CategoryDiff& a, const CategoryDiff& b) {
        const size_t pa = a.missing + a.partial, pb = b.missing + b.partial;
        if (pa != pb) return pa > pb;
        if (a.version != b.version) return a.version > b.version;
        if (a.extra != b.extra) return a.extra > b.extra;
        return _wcsicmp(a.label.c_str(), b.label.c_str()) < 0;
    });
    return r;
}

Json ToJson(const CompareResult& r, const std::wstring& toolVersion,
            const std::wstring& generatedAt) {
    Json j = Json::Object();
    j.Set(L"kind", Json(L"compare"));
    j.Set(L"schema", Json(L"minisys-software-compare/1"));
    j.Set(L"tool", Json(L"MiniSys " + toolVersion));
    j.Set(L"generatedAt", Json(generatedAt));
    j.Set(L"old", SideHeaderToJson(L"旧电脑", r.oldHost, r.oldGeneratedAt, false, r.oldTotal, r.oldMachine));
    j.Set(L"new", SideHeaderToJson(L"新电脑", r.newHost, r.newGeneratedAt, r.newIsLive, r.newTotal,
                                   r.newMachine));

    Json summary = Json::Object();
    summary.Set(L"matched", Json(static_cast<double>(r.matched)));
    summary.Set(L"version", Json(static_cast<double>(r.version)));
    summary.Set(L"partial", Json(static_cast<double>(r.partial)));
    summary.Set(L"missing", Json(static_cast<double>(r.missing)));
    summary.Set(L"extra", Json(static_cast<double>(r.extra)));
    summary.Set(L"skipped", Json(static_cast<double>(r.skipped)));
    Json byCategory = Json::Array();
    for (const auto& c : r.byCategory) {
        Json x = Json::Object();
        x.Set(L"id", Json(c.id));
        x.Set(L"label", Json(c.label));
        x.Set(L"old", Json(static_cast<double>(c.oldCount)));
        x.Set(L"new", Json(static_cast<double>(c.newCount)));
        x.Set(L"matched", Json(static_cast<double>(c.matched)));
        x.Set(L"version", Json(static_cast<double>(c.version)));
        x.Set(L"partial", Json(static_cast<double>(c.partial)));
        x.Set(L"missing", Json(static_cast<double>(c.missing)));
        x.Set(L"extra", Json(static_cast<double>(c.extra)));
        byCategory.Push(std::move(x));
    }
    summary.Set(L"byCategory", std::move(byCategory));
    j.Set(L"summary", std::move(summary));

    Json rows = Json::Array();
    for (const auto& row : r.rows) {
        Json x = Json::Object();
        x.Set(L"matchKey", Json(row.matchKey));
        x.Set(L"name", Json(row.name));
        x.Set(L"category", Json(row.category));
        x.Set(L"categoryLabel", Json(row.categoryLabel));
        x.Set(L"publisher", Json(row.publisher));
        x.Set(L"status", Json(StatusKey(row.status)));
        x.Set(L"note", Json(row.note));
        x.Set(L"noteWarn", Json(row.noteWarn));
        // null, not {}, for the side that does not have the product.
        x.Set(L"old", row.hasOld ? SideToJson(row.oldSide) : Json());
        x.Set(L"new", row.hasNew ? SideToJson(row.newSide) : Json());
        rows.Push(std::move(x));
    }
    j.Set(L"rows", std::move(rows));
    return j;
}

} // namespace SoftwareCompare
} // namespace minisys
