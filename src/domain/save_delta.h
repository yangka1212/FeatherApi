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
    // Excluded drafts are never written. Their readers may need the old
    // response if this transaction removes or replaces the source row.
    std::vector<ResponseBody> draftResponses;
    bool empty() const { return requests.empty() && cases.empty() && !catalog; }
};

// Capture cheap field differences first. A background caller must replace
// borrowed row pointers with its own copies before comparing response bytes.
struct SavePlan {
    struct Case {
        const ApiRequestCase* row;
        bool payload;
        std::optional<ResponseBody> previous; // absent for a new case
    };
    SaveDelta delta;
    std::vector<Case> candidates;
    bool empty() const { return candidates.empty() && delta.empty(); }
    void compareResponses();
};

// Pending snapshots are in submission order. A plan prepared against them
// may run only after every predecessor has committed successfully.
SavePlan prepareSave(const AppData& data, const WorkspaceContent& saved, const SaveSelection& selection,
                     const std::vector<const SavePlan*>& pending = {});
SaveDelta planSave(const AppData& data, const WorkspaceContent& saved, const SaveSelection& selection);
void acceptSave(WorkspaceContent& saved, const SaveDelta& delta);
