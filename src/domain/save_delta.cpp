#include "domain/save_delta.h"

#include <algorithm>
#include <string_view>

namespace {
CaseChange changedFields(const SavePlan::Case& candidate) {
    const auto& item = *candidate.row;
    if (!candidate.previous) return {&item};
    auto before = *candidate.previous;
    auto after = item.responseBody;
    const bool payload = candidate.payload;
    // The tab and baseline usually share their immutable response. In that
    // case even a large body requires no byte comparisons on a rename.
    if (before.sameSnapshot(after)) return {&item, payload, false, false};
    // Never substitute an empty response for an unavailable revision. The
    // version-checked writer will reject a stale row or missing source.
    if (!before.load() || !after.load()) return {&item, payload, true, true};
    const bool pretty = before.hasFormatting() != after.hasFormatting() ||
                        (before.hasFormatting() && before.formatted() != after.formatted());
    return {&item, payload, before.raw() != after.raw(), pretty};
}

struct Planner {
    const WorkspaceContent& saved;
    const WorkspaceContent& pending;
    const std::vector<std::string>& catalog;
    const SaveSelection& selection;
    SaveDelta& delta;
    std::vector<SavePlan::Case>& candidates;
    size_t matched = 0;

    template<class Rows>
    static const typename Rows::mapped_type* findRow(const Rows& rows, const Rows& newer, const std::string& id) {
        if (!newer.empty()) {
            const auto next = newer.find(id);
            if (next != newer.end()) return &next->second;
        }
        const auto original = rows.find(id);
        return original == rows.end() ? nullptr : &original->second;
    }

    // Compare the incoming catalog in place. Editing an existing request
    // usually leaves the hierarchy untouched, so no catalog copy is needed.
    void emit(std::string_view token) {
        if (!delta.catalog) {
            if (matched < catalog.size() && catalog[matched] == token) {
                ++matched;
                return;
            }
            delta.catalog.emplace(catalog.begin(), catalog.begin() + matched);
        }
        delta.catalog->emplace_back(token);
    }

    void visit(const ApiRequest& request) {
        const auto* original = findRow(saved.requests, pending.requests, request.id);
        const bool added = !original;
        const bool selected = selection.all || selection.requests.count(request.id);
        // A new child requires its parent. A stored parent can keep all of its
        // previous values while the user saves just a case.
        if (added && !selected &&
            std::none_of(request.cases.begin(), request.cases.end(), [&](const auto& item) {
                return selection.cases.count(item->id);
            })) {
            for (const auto& item : request.cases)
                if (item->responseBody.pending()) delta.draftResponses.push_back(item->responseBody);
            return;
        }

        emit("request");
        emit(request.id);
        if (added || (selected && !original->matches(request)))
            delta.requests.push_back(&request);

        for (const auto& item : request.cases) {
            const auto* previous = findRow(saved.cases, pending.cases, item->id);
            // Cloning a request also clones its cases with new IDs.
            const bool include = added || selection.all || selection.cases.count(item->id);
            if (!include && !previous) {
                if (item->responseBody.pending()) delta.draftResponses.push_back(item->responseBody);
                continue;
            }
            emit("case");
            emit(item->id);
            if (!include) continue;
            if (!previous) {
                candidates.push_back({item.get(), true, std::nullopt});
                continue;
            }
            const auto& prior = *previous;
            const bool payload = !prior.request.matches(*item) || prior.summary != item->responseSummary ||
                                 !sameEntries(prior.headers, item->responseHeaders);
            if (payload || !prior.responseBody.sameSnapshot(item->responseBody))
                candidates.push_back({item.get(), payload, prior.responseBody});
        }
        emit("end-request");
    }

    void visit(const ApiFolder& folder) {
        emit("folder");
        emit(folder.id);
        emit(folder.name);
        for (const auto& child : folder.children) visit(*child);
        for (const auto& request : folder.requests) visit(*request);
        emit("end-folder");
    }
};

using Ids = std::unordered_set<std::string_view>;

template<class Rows>
void removeMissing(Rows& rows, const Ids& ids) {
    for (auto it = rows.begin(); it != rows.end();) {
        if (ids.count(it->first)) ++it;
        else it = rows.erase(it);
    }
}

void acceptCatalog(WorkspaceContent& saved, const std::vector<std::string>& catalog) {
    Ids requests, cases;
    // Only inspect token positions. Names and IDs may themselves be keywords.
    for (size_t i = 0; i < catalog.size();) {
        const auto& token = catalog[i++];
        if (token == "folder") i += 2;
        else if (token == "request") requests.insert(catalog.at(i++));
        else if (token == "case") cases.insert(catalog.at(i++));
    }
    removeMissing(saved.requests, requests);
    removeMissing(saved.cases, cases);
    saved.catalog = catalog;
}
}

SavePlan prepareSave(const AppData& data, const WorkspaceContent& saved, const SaveSelection& selection,
                     const std::vector<const SavePlan*>& pending) {
    // Only overlay submitted rows. The active worker can still be computing
    // delta.cases, so read its immutable candidates, never its comparison result.
    WorkspaceContent newer;
    const auto* catalog = &saved.catalog;
    for (const auto* job : pending) {
        if (job->delta.catalog) catalog = &*job->delta.catalog;
        for (const auto* request : job->delta.requests)
            newer.requests.insert_or_assign(request->id, RequestContent::from(*request));
        for (const auto& c : job->candidates)
            newer.cases.insert_or_assign(c.row->id, CaseContent::from(*c.row));
    }
    SavePlan plan;
    Planner planner{saved, newer, *catalog, selection, plan.delta, plan.candidates};
    for (const auto& folder : data.folders) planner.visit(*folder);
    // Removing a trailing root folder can leave a strict matching prefix.
    if (!plan.delta.catalog && planner.matched != catalog->size())
        plan.delta.catalog.emplace(catalog->begin(), catalog->begin() + planner.matched);
    return plan;
}

void SavePlan::compareResponses() {
    delta.cases.clear();
    delta.cases.reserve(candidates.size());
    for (const auto& candidate : candidates) {
        const auto change = changedFields(candidate);
        if (change.payload || change.raw || change.pretty) delta.cases.push_back(change);
    }
}

SaveDelta planSave(const AppData& data, const WorkspaceContent& saved, const SaveSelection& selection) {
    auto plan = prepareSave(data, saved, selection);
    plan.compareResponses();
    return std::move(plan.delta);
}

void acceptSave(WorkspaceContent& saved, const SaveDelta& delta) {
    if (delta.catalog) acceptCatalog(saved, *delta.catalog);
    for (const auto* request : delta.requests)
        saved.requests.insert_or_assign(request->id, RequestContent::from(*request));
    for (const auto& change : delta.cases) {
        const auto& item = *change.row;
        if (change.payload) {
            auto content = CaseContent::from(item);
            // SQLite advances the existing reader's revision for a metadata
            // update. Keep that reader even if the submitted bytes were fresh.
            if (!change.raw && !change.pretty)
                content.responseBody = saved.cases.at(item.id).responseBody;
            saved.cases.insert_or_assign(item.id, std::move(content));
        } else saved.cases.at(item.id).responseBody = item.responseBody;
    }
}
