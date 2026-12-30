#include "domain/save_delta.h"

#include <iostream>
#include <stdexcept>

namespace {
void check(bool ok, const char* text) {
    if (!ok) throw std::runtime_error(text);
    std::cout << "PASS " << text << '\n';
}

template<class T>
T& add(std::vector<std::unique_ptr<T>>& list, const char* id) {
    auto& item = *list.emplace_back(std::make_unique<T>());
    item.id = id;
    return item;
}

void individualSaves() {
    AppData data;
    auto& folder = add(data.folders, "f");
    auto& first = add(folder.requests, "first");
    auto& second = add(folder.requests, "second");
    auto& sample = add(first.cases, "sample");
    sample.responseBody = ResponseBody(std::string(1024 * 1024, 'x'));
    auto saved = WorkspaceContent::from(data);
    const auto before = saved;
    first.url = "one";
    second.body = "two";
    sample.url = "three";
    auto& draft = add(folder.requests, "draft");
    auto& draftCase = add(first.cases, "draftCase");
    const SaveSelection onlyFirst{false, {first.id}, {}};
    const auto attempt = planSave(data, saved, onlyFirst);
    check(attempt.requests.size() == 1 && attempt.requests[0] == &first &&
          attempt.cases.empty() && !attempt.catalog,
          "saving an existing request excludes sibling edits, new requests and cases");
    check(saved == before, "a failed write leaves all saved content untouched");
    auto retry = planSave(data, saved, onlyFirst);
    acceptSave(saved, retry);
    check(saved.requests.at(first.id).url == "one" && saved.requests.at(second.id).body.empty() &&
          saved.cases.at(sample.id).request.url.empty() && !saved.matches(data) &&
          planSave(data, saved, onlyFirst).empty(),
          "retry advances only the selected baseline and repeat save is a no-op");

    first.url = "pending";
    auto item = planSave(data, saved, {false, {}, {sample.id}});
    check(item.requests.empty() && item.cases.size() == 1 && item.cases[0].row == &sample && !item.catalog &&
          item.cases[0].payload && !item.cases[0].raw && !item.cases[0].pretty,
          "saving a case URL excludes its edited parent and the shared response");
    acceptSave(saved, item);
    check(saved.cases.at(sample.id).request.url == "three" && saved.requests.at(first.id).url == "one" &&
          saved.cases.at(sample.id).responseBody.raw().data() == sample.responseBody.raw().data(),
          "saved case shares the immutable response and keeps the parent baseline");

    auto create = planSave(data, saved, {false, {}, {draftCase.id}});
    check(create.requests.empty() && create.cases.size() == 1 && create.cases.front().row == &draftCase &&
          create.cases.front().payload && create.cases.front().raw && create.cases.front().pretty &&
          create.catalog, "a new case includes all fields and its catalog entry without saving the parent draft");
    acceptSave(saved, create);
    check(!saved.requests.count(draft.id) && !saved.matches(data) &&
          planSave(data, saved, {false, {}, {draftCase.id}}).empty(),
          "other unsaved entries remain excluded from the saved catalog");
    auto all = planSave(data, saved, {true, {}, {}});
    check(all.requests.size() == 3 && all.cases.empty() && all.catalog,
          "save all includes only remaining edits");
    acceptSave(saved, all);
    check(saved == WorkspaceContent::from(data) && planSave(data, saved, {true, {}, {}}).empty(),
          "a second save all needs no writes");
}

void requestBodySnapshots() {
    AppData data;
    auto& request = add(add(data.folders, "root").requests, "request");
    auto& item = add(request.cases, "case");
    request.bodyType = item.bodyType = "Raw";
    auto saved = WorkspaceContent::from(data);
    const SaveSelection all{true, {}, {}};
    constexpr size_t length = 2 * 1024 * 1024;
    request.body = std::string(length, 'x');
    item.body = request.body;
    const RequestSnapshot sent{request.method, request.url, request.query, request.headers,
                               request.bodyType, request.body, request.formFields};

    // Mirror how the writer captures the selected rows before the next edit.
    ApiRequest submitted;
    submitted.id = request.id;
    RequestContent::from(request).apply(submitted);
    auto submittedCase = item;
    auto delta = planSave(data, saved, all);
    check(delta.requests.size() == 1 && delta.cases.size() == 1 &&
          sent.body.sameSnapshot(request.body) && submitted.body.sameSnapshot(sent.body) &&
          submittedCase.body.sameSnapshot(sent.body),
          "sending and queuing a request and case share a single large body");
    delta.requests.front() = &submitted;
    delta.cases.front().row = &submittedCase;
    request.body = "new draft";
    item.body.clear();
    acceptSave(saved, delta);
    check(saved.requests.at(request.id).body.sameSnapshot(sent.body) &&
          saved.cases.at(item.id).request.body.sameSnapshot(sent.body) &&
          sent.body.size() == length && sent.body.text().back() == 'x' &&
          request.body == "new draft" && item.body.empty() && !saved.matches(data),
          "later edits leave the HTTP and committed request snapshots unchanged");

    request.body = std::string(length, 'x');
    item.body = request.body;
    check(!request.body.sameSnapshot(sent.body) && saved.matches(data) && planSave(data, saved, all).empty(),
          "independently restored text compares by value without a redundant save");
}

void changedCaseFields() {
    AppData data;
    auto& folder = add(data.folders, "root");
    auto& request = add(folder.requests, "request");
    auto& item = add(request.cases, "case");
    item.responseBody = ResponseBody("original", "formatted");
    auto saved = WorkspaceContent::from(data);
    const SaveSelection selection{false, {}, {item.id}};
    const auto verify = [&](bool payload, bool raw, bool pretty, const char* description) {
        const auto delta = planSave(data, saved, selection);
        check(delta.cases.size() == 1 && delta.cases.front().row == &item &&
              delta.cases.front().payload == payload && delta.cases.front().raw == raw &&
              delta.cases.front().pretty == pretty, description);
        acceptSave(saved, delta);
        if (!saved.matches(data) || !planSave(data, saved, selection).empty())
            throw std::runtime_error("case column baseline diverged after save");
    };
    item.responseBody = ResponseBody("original", "formatted");
    check(planSave(data, saved, selection).empty(), "independently allocated identical bodies are unchanged");
    item.responseHeaders.push_back({true, "key", "value", "", ""});
    verify(true, false, false, "response headers alone change only case metadata");
    item.responseBody = ResponseBody("original", "original");
    verify(false, false, true, "format reverting to raw clears only the formatted column");
    item.responseBody = ResponseBody("updated");
    verify(false, true, false, "raw edits with implicit formatting leave the formatted column empty");
    item.responseBody = ResponseBody("updated", "formatted");
    item.responseSummary = "new";
    verify(true, false, true, "summary and distinct formatting can change without touching raw bytes");
    item.responseBody = ResponseBody("changed", "formatted");
    item.name = "renamed";
    verify(true, true, false, "renaming and replacing raw content can keep distinct formatting");
    item.responseBody = {};
    verify(false, true, true, "clearing both response fields preserves unchanged metadata");
    item.name = "another";
    item.responseBody = ResponseBody("new", "pretty");
    verify(true, true, true, "metadata and both response columns may change together");
}

void deferredComparison() {
    AppData data;
    auto& request = add(add(data.folders, "root").requests, "request");
    auto& replay = add(request.cases, "replay");
    auto& edit = add(request.cases, "edit");
    auto& rename = add(request.cases, "rename");
    auto& missing = add(request.cases, "missing");
    int reads = 0;
    const auto response = ResponseBody::deferred([&](std::string& raw, std::string& pretty) {
        ++reads;
        raw = "body";
        pretty = "formatted";
        return true;
    });
    replay.responseBody = edit.responseBody = rename.responseBody = response;
    missing.responseBody = ResponseBody::deferred([&](std::string&, std::string&) {
        ++reads;
        return false;
    });
    auto saved = WorkspaceContent::from(data);
    replay.responseBody = ResponseBody("body", "formatted");
    edit.responseBody = ResponseBody("new", "formatted");
    rename.name = "new name";
    missing.responseBody = ResponseBody("replacement");
    auto plan = prepareSave(data, saved, {true, {}, {}});
    check(!reads && plan.candidates.size() == 4 && !plan.empty(),
          "preparing a save captures response snapshots without fetching any bytes");
    plan.compareResponses();
    const auto& changes = plan.delta.cases;
    check(reads == 3 && changes.size() == 3 && changes[0].row == &edit &&
          !changes[0].payload && changes[0].raw && !changes[0].pretty &&
          changes[1].row == &rename && changes[1].payload && !changes[1].raw && !changes[1].pretty &&
          changes[2].row == &missing && changes[2].raw && changes[2].pretty &&
          saved.cases.at(edit.id).responseBody.pending(),
          "comparison filters exact replays, skips shared readers and keeps stale writes version checked");
}

void newParentsAndClones() {
    AppData data;
    auto& root = add(data.folders, "root");
    auto saved = WorkspaceContent::from(data);
    auto& own = add(root.requests, "own");
    auto& example = add(own.cases, "example");
    auto& clone = add(root.requests, "clone");
    add(clone.cases, "a");
    add(clone.cases, "b");
    check(planSave(data, saved, {}).empty(), "unselected drafts do not affect a catalog-only save");
    auto create = planSave(data, saved, {false, {}, {example.id}});
    check(create.requests.size() == 1 && create.requests.front() == &own &&
          create.cases.size() == 1 && create.cases.front().row == &example && create.catalog,
          "saving a new case adds its required new parent");
    acceptSave(saved, create);
    auto duplicate = planSave(data, saved, {false, {clone.id}, {}});
    check(duplicate.requests.size() == 1 && duplicate.requests.front() == &clone &&
          duplicate.cases.size() == 2 && duplicate.catalog, "new clones include all cloned cases");
    acceptSave(saved, duplicate);
    check(saved == WorkspaceContent::from(data), "incremental insertions preserve the complete ordering");
}

void pendingSubmissions() {
    AppData data;
    auto& folder = add(data.folders, "root");
    auto& first = add(folder.requests, "first");
    auto& second = add(folder.requests, "second");
    auto& item = add(first.cases, "example");
    const auto saved = WorkspaceContent::from(data);
    first.url = "submitted";
    item.body = "submitted case";
    item.responseBody = ResponseBody("submitted response");
    add(folder.requests, "new");
    const SaveSelection all{true, {}, {}};
    const auto submitted = prepareSave(data, saved, all);
    check(prepareSave(data, saved, all, {&submitted}).empty(),
          "repeated save skips submitted requests, cases and newly inserted catalog rows");

    // The writer owns the old rows and need not have compared its responses yet.
    auto before = std::make_unique<ApiRequest>();
    before->id = first.id;
    RequestContent::from(first).apply(*before);
    auto earlier = item;
    auto pending = submitted;
    pending.delta.requests.front() = before.get();
    pending.candidates.front().row = &earlier;
    first.url.clear();
    item.body.clear();
    second.body = "unselected";
    auto next = prepareSave(data, saved, {false, {first.id}, {item.id}}, {&pending});
    next.compareResponses();
    check(!next.delta.catalog && next.delta.requests.size() == 1 && next.delta.requests.front() == &first &&
          next.delta.cases.size() == 1 && next.delta.cases.front().payload && !next.delta.cases.front().raw &&
          !next.delta.cases.front().pretty, "reverting to disk values queues a real edit after a pending write");
    const auto last = prepareSave(data, saved, all, {&pending, &next});
    check(!last.delta.catalog && last.candidates.empty() && last.delta.requests.size() == 1 &&
          last.delta.requests.front() == &second && saved.requests.at(first.id).url.empty() &&
          !saved.requests.count("new"), "later saves see the latest submitted values without altering the baseline");
}

void structuralSaves() {
    AppData data;
    auto& root = add(data.folders, "case");
    auto& request = add(root.requests, "request");
    add(request.cases, "folder");
    add(request.cases, "request");
    auto& removed = add(data.folders, "end-request");
    add(add(removed.requests, "end-folder").cases, "case");
    auto saved = WorkspaceContent::from(data);
    data.folders.pop_back();
    auto deletion = planSave(data, saved, {});
    check(deletion.catalog && deletion.requests.empty() && deletion.cases.empty(),
          "deleting the final root is detected when all other tokens match");
    acceptSave(saved, deletion);
    check(saved == WorkspaceContent::from(data), "deleting a folder drops its subtree from both maps");
    root.name = "case";
    auto& nested = add(root.children, "child");
    nested.requests.push_back(std::move(root.requests.front()));
    root.requests.clear();
    request.cases.erase(request.cases.begin());
    request.method = "PATCH";
    auto move = planSave(data, saved, {});
    check(move.catalog && move.requests.empty() && move.cases.empty(),
          "folder rename, move and case deletion exclude unsaved content");
    acceptSave(saved, move);
    check(saved.requests.at(request.id).method == "GET" && !saved.cases.count("folder") &&
          saved.cases.count("request") && !saved.matches(data), "IDs and names may equal catalog keywords");
    nested.requests.clear();
    acceptSave(saved, planSave(data, saved, {}));
    check(saved == WorkspaceContent::from(data) && saved.requests.empty() && saved.cases.empty(),
          "deleting a request removes its cases and edits");
}
}

int main() {
    try {
        individualSaves();
        requestBodySnapshots();
        changedCaseFields();
        deferredComparison();
        newParentsAndClones();
        pendingSubmissions();
        structuralSaves();
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
    return 0;
}
