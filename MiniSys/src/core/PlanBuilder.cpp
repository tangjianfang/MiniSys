#include "core/PlanBuilder.h"

#include "platform/Hash.h"
#include "util/PathUtils.h"
#include "util/StringUtils.h"

#include <map>
#include <set>

namespace minisys {

namespace {

// planHash input: tab id + "path|size|mtime;" per item, hashing the fields of
// the ScanItem at plan.items[i].itemIdx. Build hashes the scan-time list;
// PlanMatches hashes the live list — a rescan that replaced the results makes
// the digest differ and the plan is rejected as stale.
uint64_t HashPlanItems(TabId tab,
                       const std::vector<PlanItem>& pi,
                       const std::vector<ScanItem>& items) {
    std::wstring text;
    text.reserve(pi.size() * 96);
    text += std::to_wstring(static_cast<int>(tab));
    for (const auto& p : pi) {
        if (p.itemIdx >= items.size()) {
            text += L";<out-of-range>";
            continue;
        }
        const auto& it = items[p.itemIdx];
        text += L";" + it.path.wstring() + L"|" +
                std::to_wstring(it.sizeBytes) + L"|" +
                std::to_wstring(it.lastWriteFiletime);
    }
    return Hash64OfBuffer(text.data(), text.size() * sizeof(wchar_t));
}

} // namespace

CleanPlan PlanBuilder::Build(TabId tab,
                             const std::vector<ScanItem>& items,
                             const std::vector<size_t>& indices,
                             const std::wstring& migrateTargetRoot,
                             bool useSymlink) {
    CleanPlan plan;
    plan.tab = tab;
    plan.migrateTargetRoot = migrateTargetRoot;
    plan.useSymlink = useSymlink;
    // v2.25 (F1): never let a duplicate group be selected to the last copy.
    auto heldBack = HeldBackDupMembers(items, indices);
    std::set<size_t> hold(heldBack.begin(), heldBack.end());
    std::set<std::wstring> seen;   // reject duplicate paths (R-006 guard)
    for (size_t idx : indices) {
        if (idx >= items.size()) continue;
        if (hold.count(idx)) continue;   // newest of a fully-selected group
        const auto& it = items[idx];
        auto key = ToLower(it.path.wstring());
        if (!seen.insert(key).second) continue;   // same path twice in one plan
        PlanItem pi;
        pi.itemIdx = idx;
        pi.path = it.path;
        pi.sizeAtScan = it.sizeBytes;
        pi.lastWriteAtScan = it.lastWriteFiletime;
        plan.items.push_back(std::move(pi));
    }
    plan.planHash = HashPlanItems(tab, plan.items, items);
    return plan;
}

std::vector<size_t> PlanBuilder::HeldBackDupMembers(
    const std::vector<ScanItem>& items,
    const std::vector<size_t>& indices) {
    // Group all rows by groupKey (only duplicate groups carry one).
    std::map<std::wstring, std::vector<size_t>> groups;
    for (size_t i = 0; i < items.size(); ++i) {
        if (!items[i].groupKey.empty()) groups[items[i].groupKey].push_back(i);
    }
    if (groups.empty()) return {};
    std::set<size_t> selected(indices.begin(), indices.end());
    std::vector<size_t> out;
    for (auto& [key, members] : groups) {
        if (members.size() < 2) continue;   // not a duplicate group
        bool allSelected = true;
        for (size_t m : members) {
            if (!selected.count(m)) { allSelected = false; break; }
        }
        if (!allSelected) continue;
        // Hold back the NEWEST copy — the same survivor the scanner's
        // "[保留]" marking picks (ties broken by first appearance).
        size_t newest = members[0];
        for (size_t m : members) {
            if (items[m].lastWriteFiletime > items[newest].lastWriteFiletime) {
                newest = m;
            }
        }
        out.push_back(newest);
    }
    return out;
}

bool PlanBuilder::PlanMatches(const CleanPlan& plan,
                              const std::vector<ScanItem>& items) {
    return HashPlanItems(plan.tab, plan.items, items) == plan.planHash;
}

bool PlanBuilder::IsGuarded(const ScanItem& it) {
    return it.dangerous &&
           it.riskLevel != RiskLevel::Advanced &&
           it.strategy == CleanStrategy::Quarantine &&
           it.path != L"$RECYCLE.BIN";
}

std::vector<size_t> PlanBuilder::DropSameDrive(const std::vector<ScanItem>& items,
                                               const std::vector<size_t>& indices,
                                               const std::wstring& migrateTargetRoot,
                                               size_t* dropped) {
    const std::wstring targetRoot = DriveRootOf(migrateTargetRoot);
    std::vector<size_t> keep;
    size_t drop = 0;
    for (size_t idx : indices) {
        if (idx < items.size() && !targetRoot.empty() &&
            IEquals(DriveRootOf(items[idx].path), targetRoot)) {
            ++drop;
            continue;
        }
        keep.push_back(idx);
    }
    if (dropped) *dropped = drop;
    return keep;
}

} // namespace minisys
