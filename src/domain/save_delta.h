#pragma once

#include "domain/interaction_state.h"
#include <optional>
#include <unordered_set>

struct SaveSelection {
    bool all = false;
    std::unordered_set<std::string> requests, cases;
};

// A new case needs all fields, including an empty response. For edits the
// formatted field represents only distinct formatting, never the raw fallback.
struct CaseChange {
    const ApiRequestCase* row;
    bool payload = true; // Request fields, response summary and headers.
    bool raw = true;
    bool pretty = true;
};

// Borrowed rows are valid through a synchronous save, while AppData is stable.
// A present catalog describes the complete post-commit hierarchy, including
// removals, in the same order and format as WorkspaceContent::catalog.
struct SaveDelta {
    std::vector<const ApiRequest*> requests;
    std::vector<CaseChange> cases;
    std::optional<std::vector<std::string>> catalog;
    bool empty() const { return requests.empty() && cases.empty() && !catalog; }
};

SaveDelta planSave(const AppData& data, const WorkspaceContent& saved, const SaveSelection& selection);
void acceptSave(WorkspaceContent& saved, const SaveDelta& delta);
