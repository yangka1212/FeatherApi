#include "domain/save_delta.h"

#include <algorithm>
#include <string_view>

namespace {
CaseChange changedFields(const ApiRequestCase& item, const CaseContent& previous) {
    auto before = previous.responseBody;
    auto after = item.responseBody;
    const bool payload = !previous.request.matches(item) || previous.summary != item.responseSummary ||
                         !sameEntries(previous.headers, item.responseHeaders);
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
    const SaveSelection& selection;
    SaveDelta delta;
    size_t matched = 0;

    // Compare the incoming catalog in place. Editing an existing request
    // usually leaves the hierarchy untouched, so no catalog copy is needed.
    void emit(std::string_view token) {
        if (!delta.catalog) {
            if (matched < saved.catalog.size() && saved.catalog[matched] == token) {
                ++matched;
                return;
            }
            delta.catalog.emplace(saved.catalog.begin(), saved.catalog.begin() + matched);
        }
        delta.catalog->emplace_back(token);
    }

    void visit(const ApiRequest& request) {
        const auto original = saved.requests.find(request.id);
        const bool added = original == saved.requests.end();
        const bool selected = selection.all || selection.requests.count(request.id);
        // A new child requires its parent. A stored parent can keep all of its
        // previous values while the user saves just a case.
        if (added && !selected &&
            std::none_of(request.cases.begin(), request.cases.end(), [&](const auto& item) {
                return selection.cases.count(item->id);
            })) return;

        emit("request");
        emit(request.id);
        if (added || (selected && !original->second.matches(request)))
            delta.requests.push_back(&request);

        for (const auto& item : request.cases) {
            const auto previous = saved.cases.find(item->id);
            // Cloning a request also clones its cases with new IDs.
            const bool include = added || selection.all || selection.cases.count(item->id);
            if (!include && previous == saved.cases.end()) continue;
            emit("case");
            emit(item->id);
            if (!include) continue;
            const auto change = previous == saved.cases.end() ? CaseChange{item.get()}
                                                               : changedFields(*item, previous->second);
            if (change.payload || change.raw || change.pretty) delta.cases.push_back(change);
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

SaveDelta planSave(const AppData& data, const WorkspaceContent& saved, const SaveSelection& selection) {
    Planner planner{saved, selection, {}};
    for (const auto& folder : data.folders) planner.visit(*folder);
    // Removing a trailing root folder can leave a strict matching prefix.
    if (!planner.delta.catalog && planner.matched != saved.catalog.size())
        planner.delta.catalog.emplace(saved.catalog.begin(), saved.catalog.begin() + planner.matched);
    return std::move(planner.delta);
}

void acceptSave(WorkspaceContent& saved, const SaveDelta& delta) {
    if (delta.catalog) acceptCatalog(saved, *delta.catalog);
    for (const auto* request : delta.requests)
        saved.requests.insert_or_assign(request->id, RequestContent::from(*request));
    for (const auto& change : delta.cases) {
        const auto& item = *change.row;
        if (change.payload) saved.cases.insert_or_assign(item.id, CaseContent::from(item));
        else saved.cases.at(item.id).responseBody = item.responseBody;
    }
}
