#include "application/request_operations.h"
#include "infrastructure/sqlite_workspace.h"
#include "platform/encoding.h"
#include "platform/files.h"
#include "platform/identity.h"
#include "platform/windows.h"
#include <sqlite3.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
using std::string;
using std::wstring;

void check(bool value, const char* label) {
    if (!value) throw std::runtime_error(label);
    std::cout << "PASS " << label << '\n';
}

struct Sandbox {
    fs::path root = fs::temp_directory_path() / ("FeatherApi-db-" + newId());
    Sandbox() {
        if (!fs::create_directory(root)) throw std::runtime_error("create sandbox");
    }
    ~Sandbox() {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(root, ec)) fs::remove(entry, ec);
        fs::remove(root, ec);
    }
};

string read(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) throw std::runtime_error("missing test file");
    return string(std::istreambuf_iterator<char>(stream), {});
}
void write(const fs::path& file, const string& content) {
    std::ofstream stream(file, std::ios::binary);
    stream << content;
    if (!stream) throw std::runtime_error("write fixture");
}

struct Connection {
    sqlite3* db = nullptr;
    explicit Connection(const fs::path& file) {
        if (sqlite3_open_v2(toUtf8(file.wstring()).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
            throw std::runtime_error("open test DB");
    }
    void exec(const char* sql) {
        if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db));
    }
    bool integrityOk() const {
        // An unknown PRAGMA can succeed without returning any rows.
        int rows = 0;
        const auto verify = [](void* count, int columns, char** values, char**) {
            ++*static_cast<int*>(count);
            return columns == 1 && values[0] && std::strcmp(values[0], "ok") == 0 ? 0 : 1;
        };
        return sqlite3_exec(db, "PRAGMA integrity_check", verify, &rows, nullptr) == SQLITE_OK && rows == 1;
    }
    ~Connection() { sqlite3_close(db); }
};

struct Client {
    SqliteWorkspace store;
    AppData data;
    WorkspaceContent baseline;
    explicit Client(const fs::path& file) : store(file.wstring()) {
        auto result = store.load(data);
        if (result != WorkspaceLoad::Loaded && result != WorkspaceLoad::Missing)
            throw std::runtime_error("load isolated workspace");
        baseline = WorkspaceContent::from(data);
    }
    ApiFolder& folder() { return *data.folders.at(0); }
    ApiRequest& at(size_t n) { return *folder().requests.at(n); }
    WorkspaceSave save(SaveSelection selection) {
        auto delta = planSave(data, baseline, selection);
        auto result = store.saveChanges(data, delta);
        if (result == WorkspaceSave::Saved) acceptSave(baseline, delta);
        return result;
    }
};

const string seed = R"json({
    "Settings":{"SidebarWidth":345,"RequestPanelHeight":404,"ActiveEnvironment":"测试",
                "Environments":[{"Name":"测试","Host":"https://example.invalid"}]},
    "Folders":[{"Id":"root","Name":"测试","IsExpanded":true,"Children":[{"Id":"nested","Name":"子目录",
    "Requests":[{"Id":"child","Name":"子接口","Url":"https://example.invalid/子"}]}],
    "Requests":[{"Id":"a","Name":"A","Method":"post","Url":"https://example.invalid/a",
      "Headers":[{"Key":"测试","Value":"x","IsEnabled":false}],"QueryParams":[{"Key":"q","Value":"中文"}],
      "BodyType":"Raw","BodyContent":"一\r\n二","FormFields":[{"Key":"k","Value":"v"}],
      "Cases":[{"Id":"test","Name":"样例","ResponseRawBody":"raw\u0000body","ResponsePrettyBody":"pretty",
      "ResponseHeaders":[{"Key":"q","Value":"v"}],"ResponseSummary":"200 OK    1 ms"},
      {"Id":"same","Name":"text","ResponseRawBody":"only raw"}]},
      {"Id":"b","Name":"B","Url":"https://example.invalid/b"}]}]
})json";

void workspaceDirectories() {
    Sandbox tmp;
    const auto parent = tmp.root / L"子目录" / "nested";
    const auto json = parent / "data.json";
    Client first(json);
    check(fs::exists(parent / "data.db"), "first launch creates nested workspace directories");
    Client second(json);
    check(first.baseline == second.baseline, "reopen workspace in an existing directory");
    SqliteWorkspace blocked((parent / "data.db" / "child.json").wstring());
    AppData data;
    check(blocked.load(data) == WorkspaceLoad::Unreadable, "file cannot act as a workspace directory");
    fs::remove(parent / "data.db");
    fs::remove(parent);
    fs::remove(parent.parent_path());
}

void migrationAndSaving() {
    Sandbox tmp;
    const auto json = tmp.root / L"data.json";
    const auto db = tmp.root / L"data.db";
    const string original = "\xef\xbb\xbf" + seed;
    write(json, original);
    Client first(json);
    AppData source;
    check(loadAppDataFromPath(json.wstring(), source) && first.baseline.matches(source) &&
          read(json) == original && read(db).substr(0,15) == "SQLite format 3",
          "BOM legacy JSON migrates all nested content, leaves the original unchanged");
    check(first.data.sidebarWidth == 345 && first.data.requestPanelHeight == 404 && first.folder().expanded &&
          first.at(0).cases[0]->responseBody.raw() == string("raw\0body", 8) &&
          first.at(0).cases[1]->responseBody.formatted() == "only raw",
          "layout, NUL bytes, distinct formatting and compact response fallback survive");
    EnvironmentSettings env;
    check(loadEnvironmentSettings(env, json.wstring()) && env.activeEnvironment == "测试" &&
          env.environmentHosts.at("测试") == "https://example.invalid", "legacy environment becomes sidecar");
    write(json, "{}");
    Client other(json);
    check(other.baseline == first.baseline, "later launches use SQLite without reimporting a changed JSON file");
    const auto unchanged = read(db);
    Client stale(json);
    check(first.save({false, {"a"}, {}}) == WorkspaceSave::Saved && read(db) == unchanged &&
          !fs::exists(tmp.root / "data.db.bak.1"), "no-op save does not write a database or rotate backups");

    first.at(0).url = "changed A";
    first.at(1).url = "draft B";
    first.at(0).cases[0]->url = "draft case";
    check(first.save({false, {"a"}, {}}) == WorkspaceSave::Saved && !first.baseline.matches(first.data) &&
          fs::exists(tmp.root / "data.db.bak.1"), "first changed row commits with session backup");
    stale.at(0).url = "attempted overwrite";
    for (int i = 0; i < 3; ++i)
        check(stale.save({false, {"a"}, {}}) == WorkspaceSave::Conflict &&
              read(tmp.root / "data.db.bak.1") == unchanged && !fs::exists(tmp.root / "data.db.bak.2"),
              "conflict retry cannot rotate away an earlier backup");
    Client reader(json);
    check(reader.at(0).url == "changed A" && reader.at(1).url == other.at(1).url &&
          reader.at(0).cases[0]->url.empty(), "saving A excludes both B and A's edited case");
    other.at(1).url = "updated independently";
    check(other.save({false, {"b"}, {}}) == WorkspaceSave::Saved,
          "different instances can independently commit A and B");
    other.at(0).url = "stale";
    other.at(1).url = "must roll back";
    auto changes = planSave(other.data, other.baseline, {true, {}, {}});
    std::reverse(changes.requests.begin(), changes.requests.end());
    check(other.store.saveChanges(other.data, changes) == WorkspaceSave::Conflict &&
          Client(json).at(1).url == "updated independently", "conflicting second row rolls back entire transaction");
    check(first.save({false, {}, {"test"}}) == WorkspaceSave::Saved &&
          Client(json).at(0).cases[0]->url == "draft case" && Client(json).at(1).url == "updated independently",
          "case updates do not replay other unsaved requests");
    check(first.save({false, {"b"}, {}}) == WorkspaceSave::Conflict, "same row conflict leaves newer data intact");
    const auto exportPath = first.store.saveConflictCopy(first.data);
    AppData exported;
    check(!exportPath.empty() && loadAppDataFromPath(exportPath, exported) && WorkspaceContent::from(first.data).matches(exported),
          "conflict export is valid legacy JSON with drafts");
    first.folder().requests.pop_back();
    check(first.save({true, {}, {}}) == WorkspaceSave::Conflict && Client(json).folder().requests.size() == 2,
          "stale deletion cannot remove an independently edited request");
    Client editor(json);
    auto& folder = editor.folder();
    folder.children[0]->requests.push_back(std::move(folder.requests[0]));
    folder.requests.erase(folder.requests.begin());
    folder.children[0]->requests.back()->cases.erase(folder.children[0]->requests.back()->cases.begin());
    folder.name = "重命名";
    check(editor.save({true, {}, {}}) == WorkspaceSave::Saved && editor.baseline == Client(json).baseline,
          "rename, move and delete a case persist in order");
    check(reader.save({false, {"a"}, {}}) == WorkspaceSave::Conflict, "stale hierarchy detected");
    editor.data.sidebarWidth = 411;
    editor.folder().expanded = false;
    check(editor.store.saveLayout(editor.data) && Client(json).data.sidebarWidth == 411 &&
          !Client(json).folder().expanded, "independent layout sidecar retained on restart");
    check(read(json) == "{}", "no new saves leaked into the old JSON");
}

void conflictDraftExport() {
    Sandbox tmp;
    const auto json = tmp.root / "data.json";
    const auto db = tmp.root / "data.db";
    write(json, seed);
    Client first(json), other(json);
    first.at(0).cases[0]->name = "renamed elsewhere";
    check(first.save({false, {}, {"test"}}) == WorkspaceSave::Saved, "rename advances the case revision");
    const auto saved = read(db);
    auto& item = *other.at(0).cases[0];
    item.body = "case draft";
    other.at(1).url = "another draft";
    check(item.responseBody.pending() && other.save({false, {}, {"test"}}) == WorkspaceSave::Conflict,
          "a second instance editing the renamed case must resolve the conflict");

    const auto complete = other.store.exportConflictCopy(other.data, ConflictCopyMode::Complete);
    check(complete.path.empty() && complete.missingResponseIds == std::vector<string>{"test"} &&
          other.store.saveConflictCopy(other.data).empty(),
          "complete export reports the stale body and never publishes a partial copy");
    for (const auto& entry : fs::directory_iterator(tmp.root)) {
        if (entry.path().filename().wstring().find(L"data.json.conflict-") == 0)
            throw std::runtime_error("incomplete export left a conflict file");
    }

    // A second draft can share the stale reader but must be listed by its own ID.
    auto& duplicate = *other.at(1).cases.emplace_back(std::make_unique<ApiRequestCase>(item));
    duplicate.id = "copy\"id";
    const auto drafts = other.store.exportConflictCopy(other.data, ConflictCopyMode::Drafts);
    AppData loaded;
    check(fs::path(drafts.path).filename().wstring().find(L"data.json.drafts-") == 0 &&
          drafts.missingResponseIds == std::vector<string>{item.id, duplicate.id} &&
          loadAppDataFromPath(drafts.path, loaded), "draft copy lists all unavailable cases and reopens as JSON");
    const auto bytes = read(drafts.path);
    const auto& requests = loaded.folders.at(0)->requests;
    const auto& recovered = *requests.at(0)->cases.at(0);
    check(bytes.find(R"("MissingResponseCaseIds":["test","copy\"id"])") != string::npos &&
          bytes.find(R"("ResponseBodyUnavailable":true,"OriginalResponseSummary":"200 OK    1 ms")") != string::npos &&
          recovered.responseSummary.empty() && recovered.responseBody.raw().empty() &&
          sameEntries(recovered.responseHeaders, item.responseHeaders) &&
          recovered.body == item.body && requests.at(1)->url == other.at(1).url &&
          requests.at(1)->cases.at(0)->id == duplicate.id && requests.at(0)->cases.at(1)->responseBody.raw() == "only raw",
          "draft JSON preserves requests, readable responses and missing-body metadata without a false HTTP success");
    check(read(db) == saved && read(json) == seed && item.responseBody.pending() &&
          other.at(0).cases[1]->responseBody.pending() && item.responseSummary == "200 OK    1 ms",
          "recovery changes neither the workspace nor its deferred readers");

    WorkspaceStore blocked((tmp.root / "absent" / "data.json").wstring());
    AppData empty;
    check(blocked.load(empty) == WorkspaceLoad::Missing, "missing parent fixture is isolated");
    for (const auto mode : {ConflictCopyMode::Complete, ConflictCopyMode::Drafts}) {
        const auto failure = blocked.exportConflictCopy(other.data, mode);
        check(failure.path.empty() && failure.missingResponseIds.empty(),
              "file creation failure is distinct from a stale response");
    }
}

void caseColumnUpdates() {
    Sandbox tmp;
    const auto json = tmp.root / "data.json";
    write(json, seed);
    Client editor(json), stale(json);
    // UPDATE OF fires for columns named in SET even if the value is unchanged.
    // These guards would reject a full-row rewrite on any partial edit.
    Connection guard(tmp.root / "data.db");
    guard.exec(R"sql(
        CREATE TRIGGER unchanged_payload BEFORE UPDATE OF payload ON cases
        WHEN old.payload = new.payload BEGIN SELECT RAISE(ABORT,'redundant payload'); END;
        CREATE TRIGGER unchanged_raw BEFORE UPDATE OF raw ON cases
        WHEN old.raw = new.raw BEGIN SELECT RAISE(ABORT,'redundant raw'); END;
        CREATE TRIGGER unchanged_pretty BEFORE UPDATE OF pretty ON cases
        WHEN old.pretty = new.pretty BEGIN SELECT RAISE(ABORT,'redundant pretty'); END;
    )sql");
    auto& first = *editor.at(0).cases[0];
    auto& second = *editor.at(0).cases[1];
    const SaveSelection both{false, {}, {first.id, second.id}};
    const auto saveAndReopen = [&](const char* label) {
        check(editor.save(both) == WorkspaceSave::Saved && editor.baseline.matches(editor.data) &&
              Client(json).baseline == editor.baseline, label);
    };
    // A repeated HTTP request creates a new snapshot even when only the timing changes.
    const auto original = first.responseBody;
    first.responseBody = ResponseBody(string("raw\0body", 8), "pretty");
    first.responseSummary = "200 OK    42 ms";
    const auto delta = planSave(editor.data, editor.baseline, both);
    check(original.pending() && !original.sameSnapshot(first.responseBody) && !delta.catalog &&
          delta.requests.empty() && delta.cases.size() == 1 && delta.cases[0].row == &first &&
          delta.cases[0].payload && !delta.cases[0].raw && !delta.cases[0].pretty,
          "a fresh response with identical bytes only changes case metadata");
    check(editor.store.saveChanges(editor.data, delta) == WorkspaceSave::Saved,
          "updating response timing does not rewrite either response column");
    acceptSave(editor.baseline, delta);
    const auto& saved = editor.baseline.cases.at(first.id);
    auto view = saved.responseBody;
    check(saved.summary == first.responseSummary && saved.responseBody.pending() &&
          saved.responseBody.sameSnapshot(original) && view.load() && view == first.responseBody &&
          Client(json).at(0).cases[0]->responseSummary == first.responseSummary,
          "the original lazy reader resolves both columns at the new metadata version");

    first.name = "rename";
    second.responseSummary = "日常测试";
    saveAndReopen("case metadata edits omit both response columns, preserving embedded NUL and formatting");
    stale.at(0).cases[0]->responseBody = ResponseBody("stale");
    check(stale.save(both) == WorkspaceSave::Conflict && Client(json).baseline == editor.baseline,
          "a stale response-only write cannot overwrite a newer metadata-only edit");
    Client concurrent(json);
    first.responseBody = ResponseBody(first.responseBody.raw());
    second.responseBody = ResponseBody("raw replacement");
    saveAndReopen("a transaction can clear formatting for one case and replace only raw on another");
    check(!original.load() && view.formatted() == "pretty" && first.responseBody.formatted() == first.responseBody.raw(),
          "a later formatting change invalidates the old reader but preserves its loaded view");
    concurrent.at(0).url = "must roll back";
    concurrent.at(0).cases[0]->name = "stale metadata";
    check(concurrent.save({true, {}, {}}) == WorkspaceSave::Conflict &&
          Client(json).baseline == editor.baseline && !concurrent.baseline.matches(concurrent.data),
          "a stale metadata-only update after a response edit rolls back earlier request writes");
    first.responseBody = ResponseBody(first.responseBody.raw(), "distinct");
    first.responseHeaders.clear();
    second.responseBody = ResponseBody("other raw");
    second.name = "second";
    saveAndReopen("mixed edits update metadata with just the raw or formatted field");
    first.responseBody = {};
    second.responseBody = ResponseBody("raw", "pretty");
    second.name = "all";
    saveAndReopen("response removal and replacement round-trip together with distinct column sets");
    first.responseBody = ResponseBody(string(3 * 1024 * 1024, 'a'), string(2 * 1024 * 1024, 'b'));
    saveAndReopen("large raw and formatted responses round-trip unchanged");
    Client otherWindow(json);
    first.name = "new name for a large case";
    saveAndReopen("a large case rename preserves the original response and formatting");
    otherWindow.at(0).cases[0]->name = "stale";
    check(otherWindow.save(both) == WorkspaceSave::Conflict && Client(json).baseline == editor.baseline,
          "large case writes still check versions before committing");

    // Check the stored BLOB before ResponseBody can collapse identical raw and pretty text.
    guard.exec("CREATE TRIGGER raw_only BEFORE UPDATE ON cases WHEN new.id='test' AND length(new.pretty) != 0 "
               "BEGIN SELECT RAISE(ABORT,'unexpected formatted copy'); END;");
    const string raw("raw\0body", 8);
    first.responseBody = ResponseBody(raw);
    first.responseSummary = "200 OK    42 ms · 响应已截断";
    saveAndReopen("a truncated response stores the notice in its summary and keeps only the raw bytes");
    Client reopened(json);
    auto& item = *reopened.at(0).cases[0];
    auto reader = item.responseBody;
    item.responseSummary = "200 OK    42 ms";
    item.responseBody = ResponseBody(raw);
    check(reopened.save(both) == WorkspaceSave::Saved && reader.pending() && reader.load() &&
          reader.raw() == raw && !reader.hasFormatting() && Client(json).baseline == reopened.baseline,
          "clearing truncation on identical bytes preserves the lazy reader and survives reopening");
}

void lazyResponses() {
    Sandbox tmp;
    const auto json = tmp.root / "lazy.json";
    const auto db = tmp.root / "lazy.db";
    write(json, seed);
    {
        Client migrated(json);
        check(migrated.at(0).cases[0]->responseBody.pending(), "migration releases verified response buffers");
        for(auto& item:migrated.at(0).cases)
            item->responseBody=ResponseBody(string(3145728,'x'),string(2097152,'y'));
        check(migrated.save({true, {}, {}})==WorkspaceSave::Saved,"seed 10 MiB response workspace");
    }
    const auto start = std::chrono::steady_clock::now();
    Client reader(json);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "10 MiB response workspace startup (us): "
              << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << '\n';
    auto& item = *reader.at(0).cases[0];
    check(item.responseBody.pending() && reader.at(0).cases[1]->responseBody.pending() &&
          reader.baseline.matches(reader.data) && planSave(reader.data, reader.baseline, {true, {}, {}}).empty() &&
          !item.responseBody.residentBytes(), "startup and dirty checks do not fetch response blobs");
    item.name = "renamed";
    const auto blocked=tmp.root / "lazy.db.bak.1";
    const auto held=CreateFileW(blocked.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    check(held!=INVALID_HANDLE_VALUE,"hold old backup open without delete sharing");
    check(reader.save({true, {}, {}})==WorkspaceSave::BackupFailed &&
          Client(json).at(0).cases[0]->name!="renamed" && item.responseBody.pending(),
          "a blocked backup publication rolls back metadata without losing a deferred response");
    CloseHandle(held);
    check(reader.save({true, {}, {}}) == WorkspaceSave::Saved && item.responseBody.pending() &&
          reader.baseline.cases.at(item.id).responseBody.pending(),
          "metadata-only save and backup keep the model and baseline lazy");
    auto view = item.responseBody;
    check(view.load() && view.residentBytes() == 5 * 1024 * 1024 && item.responseBody.pending() &&
          view.sameSnapshot(item.responseBody), "temporary view resolves both columns after a metadata revision");
    const auto exported = reader.store.saveConflictCopy(reader.data);
    check(!exported.empty() && reader.at(0).cases[1]->responseBody.pending(),
          "conflict export streams bodies without retaining all of them");
    {
        Connection writer(db);
        writer.exec("UPDATE cases SET raw=x'61',version='different' WHERE id='test'");
    }
    check(!item.responseBody.load() && item.responseBody.pending() && view.raw().size()==3145728 &&
          reader.store.saveConflictCopy(reader.data).empty(),
          "an unavailable version cannot silently mix newer data or export a partial workspace");
    item.name = "stale";
    check(reader.save({true, {}, {}}) == WorkspaceSave::Conflict, "a stale lazy case cannot overwrite newer data");
    check(fs::file_size(tmp.root / "lazy.db.bak.1")>=10*1024*1024, "lazy rename retains a pre-write backup");
}

// Pause the worker after it captures its revision and opens SQLite, before
// its SELECT. Other threads and any retry on the worker run normally.
struct ReadPause {
    inline static thread_local ReadPause* waiting = nullptr;
    std::promise<void> entered, resume;
    std::future<void> resumed = resume.get_future();
    bool timedOut = false;

    static int onOpen(sqlite3*, char**, const sqlite3_api_routines*) {
        auto* pause = waiting;
        if (!pause) return SQLITE_OK;
        waiting = nullptr;
        pause->entered.set_value();
        pause->timedOut = pause->resumed.wait_for(std::chrono::seconds(5)) != std::future_status::ready;
        return pause->timedOut ? SQLITE_ERROR : SQLITE_OK;
    }
    // SQLite's built-in connection initializer takes a type-erased entry point.
    using Entry = void (*)();
    const Entry hook = reinterpret_cast<Entry>(reinterpret_cast<void*>(&onOpen));
    ReadPause() {
        if (sqlite3_auto_extension(hook) != SQLITE_OK) throw std::runtime_error("register read pause");
    }
    ~ReadPause() { sqlite3_cancel_auto_extension(hook); }
};

template<class Action>
bool loadDuring(ResponseBody& copy, Action action) {
    ReadPause pause;
    auto entered = pause.entered.get_future();
    auto loaded = std::async(std::launch::async, [&] {
        ReadPause::waiting = &pause;
        const bool success = copy.load();
        ReadPause::waiting = nullptr;
        return success;
    });
    if (entered.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        throw std::runtime_error("worker did not open a deferred response");
    action();
    pause.resume.set_value();
    const bool success = loaded.get();
    if (pause.timedOut) throw std::runtime_error("a paused read blocked the writer");
    return success;
}

void concurrentResponses() {
    Sandbox tmp;
    const auto json = tmp.root / "concurrent.json";
    write(json, seed);
    auto editor = std::make_unique<Client>(json);
    auto& source = *editor->at(0).cases[0];
    const SaveSelection selected{false, {}, {source.id}};
    auto renamed = source.responseBody;
    check(loadDuring(renamed, [&] {
        source.name = "renamed while reading";
        check(editor->save(selected) == WorkspaceSave::Saved, "commit metadata during a deferred read");
    }) && renamed.raw() == string("raw\0body", 8) && renamed.formatted() == "pretty" &&
          source.responseBody.pending() && renamed.sameSnapshot(source.responseBody),
          "in-flight read follows a local metadata advance without pinning the model");

    editor->folder().requests.push_back(cloneRequest(editor->at(0)));
    auto draft = editor->at(2).cases[0]->responseBody;
    check(loadDuring(draft, [&] {
        source.responseBody = ResponseBody("new response");
        check(editor->save(selected) == WorkspaceSave::Saved, "retire the draft source during a read");
    }) && draft.raw() == renamed.raw() && draft.formatted() == renamed.formatted(),
          "in-flight draft read uses the retained snapshot after replacement");

    auto replaced = editor->store.storedResponse("test");
    check(!loadDuring(replaced, [&] {
        source.responseBody = ResponseBody("another response");
        check(editor->save(selected) == WorkspaceSave::Saved, "replace an unshared response during a read");
    }) && replaced.pending(), "a stale read cannot return a replacement response");

    auto deleted = editor->store.storedResponse("test");
    check(!loadDuring(deleted, [&] {
        auto& items = editor->at(0).cases;
        items.erase(items.begin());
        check(editor->save({}) == WorkspaceSave::Saved, "delete a case during a read");
    }) && deleted.pending(), "an unavailable revision stays unavailable after deletion");

    auto survivor = editor->store.storedResponse("same");
    check(loadDuring(survivor, [&] {
        AppData reloaded;
        check(editor->store.load(reloaded) == WorkspaceLoad::Loaded, "reload workspace during a read");
        editor.reset();
    }) && survivor.raw() == "only raw", "independent readers outlive the workspace and its session");
}

void duplicateResponses() {
    Sandbox tmp;
    const auto json = tmp.root / "duplicate.json";
    write(json, seed);
    Client editor(json);
    auto& requests = editor.folder().requests;
    requests.push_back(cloneRequest(editor.at(0)));
    auto& copy = editor.at(2);
    const auto original = copy.cases[0]->responseBody;
    check(original.pending() && original.sameSnapshot(editor.at(0).cases[0]->responseBody) &&
          copy.cases[1]->responseBody.pending(), "copying a request shares pending snapshots without resolving them");

    editor.at(0).cases[0]->name = "rename original";
    check(editor.save({false, {}, {"test"}}) == WorkspaceSave::Saved &&
          original.sameSnapshot(editor.store.storedResponse("test")) && !editor.baseline.requests.count(copy.id),
          "a metadata-only source save advances the reader without saving the duplicate");
    editor.at(0).cases[0]->responseBody = ResponseBody("replacement");
    check(editor.save({false, {}, {"test"}}) == WorkspaceSave::Saved &&
          !original.sameSnapshot(editor.store.storedResponse("test")) && Client(json).folder().requests.size() == 2,
          "a scoped response replacement leaves the copy unsaved");
    requests.erase(requests.begin());
    check(editor.save({false, {"b"}, {}}) == WorkspaceSave::Saved &&
          Client(json).folder().requests.size() == 1, "source deletion does not publish an unrelated draft");
    auto first = copy.cases[0]->responseBody;
    auto second = copy.cases[1]->responseBody;
    check(first.load() && first.raw() == string("raw\0body", 8) && first.formatted() == "pretty" &&
          second.load() && second.formatted() == "only raw" && copy.cases[0]->responseBody.pending(),
          "both replaced and deleted sources remain readable through an unsaved duplicate");
    check(editor.save({false, {copy.id}, {}}) == WorkspaceSave::Saved, "save the surviving copy independently");
    Client reopened(json);
    check(reopened.at(1).cases[0]->responseBody == first && reopened.at(1).cases[1]->responseBody == second &&
          reopened.at(1).cases[0]->name == "样例", "retired data, formatting and the original name survive reopening");

    Client stale(json);
    stale.folder().requests.push_back(cloneRequest(stale.at(1)));
    reopened.at(1).cases[1]->responseBody = ResponseBody("another window");
    check(reopened.save({true, {}, {}}) == WorkspaceSave::Saved &&
          stale.save({true, {}, {}}) == WorkspaceSave::Conflict && Client(json).folder().requests.size() == 2,
          "a stale source version rolls back the whole copy instead of mixing responses");
}

void largeDuplicate() {
    Sandbox tmp;
    const auto json = tmp.root / "batch.json";
    write(json, seed);
    constexpr size_t mib = 1024 * 1024;
    {
        Client initial(json);
        auto& items = initial.at(0).cases;
        items.push_back(std::make_unique<ApiRequestCase>());
        items.back()->id = "third";
        for (size_t i = 0; i < items.size(); ++i)
            items[i]->responseBody = ResponseBody(string(3 * mib, static_cast<char>('a' + i)), string(2 * mib, 'p'));
        check(initial.save({true, {}, {}}) == WorkspaceSave::Saved, "seed a batch larger than the writer page cache");
    }
    Client editor(json);
    const auto start = std::chrono::steady_clock::now();
    auto copy = cloneRequest(editor.at(0));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "15 MiB response clone (us): "
              << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << '\n';
    check(std::all_of(copy->cases.begin(), copy->cases.end(), [](const auto& item) {
        return item->responseBody.pending() && item->responseBody.residentBytes() == 0;
    }), "a large duplicate retains no response buffers");
    copy->cases[0]->name = "local edit";
    editor.folder().requests.push_back(std::move(copy));
    editor.at(0).cases[0]->responseBody = ResponseBody("new");
    editor.at(0).cases.erase(editor.at(0).cases.begin() + 1);
    check(editor.save({true, {}, {}}) == WorkspaceSave::Saved,
          "large copies read old columns before source updates and deletes in the same transaction");
    Client reader(json);
    check(reader.at(0).cases.size() == 2 && reader.at(0).cases[0]->responseBody.raw() == "new" &&
          reader.at(2).cases.size() == 3 && reader.at(2).cases[0]->name == "local edit",
          "copy and source commit their own metadata and edits");
    for (size_t i = 0; i < 3; ++i) {
        auto view = reader.at(2).cases[i]->responseBody;
        check(view.load() && view.raw() == string(3 * mib, static_cast<char>('a' + i)) &&
              view.formatted() == string(2 * mib, 'p'), "copied raw and pretty bytes match the original snapshot");
    }
}

void backupRotation() {
    Sandbox tmp;
    const auto json = tmp.root / "rotation.json";
    const auto db = tmp.root / "rotation.db";
    const auto first = tmp.root / "rotation.db.bak.1";
    const auto second = tmp.root / "rotation.db.bak.2";
    const auto third = tmp.root / "rotation.db.bak.3";
    const auto noStagingFiles = [&] {
        for (const auto& entry : fs::directory_iterator(tmp.root)) {
            const auto& file = entry.path();
            if (file.extension() == L".tmp" ||
                (file.filename().wstring().find(L"rotation.db.bak.") == 0 &&
                 file != first && file != second && file != third)) return false;
        }
        return true;
    };
    write(json, seed);
    const SaveSelection selection{false, {"a"}, {}};
    for (const auto* url : {"one", "two", "three"}) {
        Client session(json);
        session.at(0).url = url;
        check(session.save(selection) == WorkspaceSave::Saved, "seed a distinct session backup");
    }
    const auto a = read(first), b = read(second), c = read(third);
    check(a != b && b != c && a != c && Connection(first).integrityOk() &&
          Connection(second).integrityOk() && Connection(third).integrityOk(),
          "rotation starts with three distinct, valid databases");

    // Fail the very last move, after all three old snapshots have shifted.
    const auto prepared = tmp.root / "rotation.pending";
    write(prepared, read(db));
    auto pending = prepared.wstring();
    winFiles::FileHandle busy(CreateFileW(prepared.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                         nullptr, OPEN_EXISTING, 0, nullptr));
    {
        winFiles::BackupRotation rotation;
        check(busy && !rotation.stage(db.wstring(), pending) && pending == prepared.wstring(),
              "a blocked final publish keeps the temporary file with its caller");
    }
    check(read(first) == a && read(second) == b && read(third) == c && noStagingFiles(),
          "a blocked final publish reverses every completed move");
    busy.close();
    fs::remove(prepared);

    Client editor(json);
    editor.at(0).url = "four";
    const auto before = read(db);
    const auto held = CreateFileW(first.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    check(held != INVALID_HANDLE_VALUE, "lock the newest backup against renaming");
    const auto blocked = editor.save(selection);
    CloseHandle(held);
    check(blocked == WorkspaceSave::BackupFailed && read(db) == before && read(first) == a &&
          read(second) == b && read(third) == c && noStagingFiles(),
          "failed rotation restores all three backups and rolls back the main database");
    check(editor.save(selection) == WorkspaceSave::Saved && Client(json).at(0).url == "four" &&
          read(first) == before && read(second) == a && read(third) == b && noStagingFiles(),
          "retry after unlocking publishes exactly one new snapshot");

    fs::remove(second);
    {
        // An interrupted rotation must put back the gap as well. A second
        // writer cannot start rotating the staged files during rollback.
        write(prepared, read(db));
        pending = prepared.wstring();
        winFiles::BackupRotation rotation;
        check(rotation.stage(db.wstring(), pending) && pending.empty() &&
              read(second) == before && read(third) == b, "a staged rotation stops at the gap");
        const auto competing = tmp.root / "competing.pending";
        write(competing, "other");
        auto other = competing.wstring();
        winFiles::BackupRotation concurrent;
        check(!concurrent.stage(db.wstring(), other) && read(competing) == "other",
              "a second rotation cannot replace an uncommitted snapshot");
    }
    check(read(first) == before && !fs::exists(second) && read(third) == b &&
          !fs::exists(prepared) && noStagingFiles(), "rollback restores a gap and cleans up the new snapshot");
    Client next(json);
    next.at(0).url = "five";
    const auto latest = read(db);
    check(next.save(selection) == WorkspaceSave::Saved && read(first) == latest &&
          read(second) == before && read(third) == b && noStagingFiles(),
          "rotation fills a gap without displacing an older backup beyond it");

    Client retry(json);
    retry.at(0).name = "pending rename";
    const auto original = read(db), old1 = read(first), old2 = read(second), old3 = read(third);
    {
        // A shared reader permits BEGIN IMMEDIATE and this small update, but
        // blocks the exclusive lock needed to commit in DELETE journal mode.
        Connection reader(db);
        reader.exec("PRAGMA journal_mode=DELETE; BEGIN; SELECT payload FROM requests WHERE id='a'");
        check(retry.save(selection) == WorkspaceSave::Failed, "a shared reader blocks the first commit");
        reader.exec("ROLLBACK");
    }
    check(read(db) == original && read(first) == old1 && read(second) == old2 &&
          read(third) == old3 && noStagingFiles(),
          "a failed commit leaves the database and all three snapshots unchanged");

    // This session already has its backup, so its edit changes only the main file.
    next.at(1).url = "independent edit";
    check(next.save({false, {"b"}, {}}) == WorkspaceSave::Saved, "another session updates a different request");
    const auto beforeRetry = read(db);
    check(beforeRetry != original && retry.save(selection) == WorkspaceSave::Saved &&
          read(first) == beforeRetry && read(second) == old1 && read(third) == old2 && noStagingFiles(),
          "retry in the same session takes a fresh snapshot including the intervening edit");
    Client reopened(json);
    check(reopened.at(0).name == "pending rename" && reopened.at(1).url == "independent edit",
          "retry preserves both the pending rename and the independent edit");
}

void walBackup() {
    Sandbox tmp;
    const auto json = tmp.root / "wal.json";
    write(json, seed);
    Client first(json);
    // Keep a committed change in the WAL while the app takes its first snapshot.
    Connection writer(tmp.root / "wal.db");
    writer.exec("PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0;"
                "UPDATE catalog SET name='写入日志' WHERE kind='folder' AND id='root'");
    check(fs::file_size(tmp.root / "wal.db-wal") > 32, "workspace has a populated WAL");
    Client editor(json);
    check(editor.folder().name == "写入日志", "read committed rows from a live WAL");
    editor.folder().name = "new name";
    check(editor.save({true, {}, {}}) == WorkspaceSave::Saved && Client(json).folder().name == "new name",
          "commit a workspace change in WAL mode");
    fs::copy_file(tmp.root / "wal.db.bak.1", tmp.root / "snapshot.db");
    check(writer.integrityOk() && Connection(tmp.root / "snapshot.db").integrityOk(),
          "live WAL database and online backup pass integrity_check");
    check(Client(tmp.root / "snapshot.json").folder().name == "写入日志",
          "online backup includes the WAL commit but excludes the later edit");
}

void restoreLargeResponses() {
    Sandbox tmp;
    const auto json = tmp.root / "restore.json";
    const auto db = tmp.root / "restore.db";
    const auto first = tmp.root / "restore.db.bak.1";
    const auto second = tmp.root / "restore.db.bak.2";
    const auto third = tmp.root / "restore.db.bak.3";
    write(json, seed);
    constexpr size_t count = 8;
    const ResponseBody large(string(1024 * 1024, 'r'), string(512 * 1024, 'p'));
    {
        Client initial(json);
        auto& items = initial.at(0).cases;
        for (size_t i = 0; i < count; ++i) {
            auto item = std::make_unique<ApiRequestCase>();
            item->id = "large-" + std::to_string(i);
            item->responseBody = large;
            items.push_back(std::move(item));
        }
        check(initial.save({true, {}, {}}) == WorkspaceSave::Saved, "seed 12 MiB of backup responses");
    }
    // The first save backed up the original two cases. Break a different
    // column on the last case of each candidate, after one valid row.
    fs::copy_file(first, second);
    Connection(first).exec("UPDATE cases SET raw='not a blob' WHERE id='same'");
    Connection(second).exec("UPDATE cases SET pretty='not a blob' WHERE id='same'");
    fs::rename(db, third);
    SqliteWorkspace recovery(json.wstring());
    AppData data;
    check(recovery.load(data) == WorkspaceLoad::DatabaseMissing && recovery.restoreBackup() &&
          winFiles::sameContents(db.wstring(), third.wstring()),
          "recovery rejects invalid raw and pretty storage classes and publishes the intact large backup");
    Client restored(json);
    const auto& items = restored.at(0).cases;
    check(items.size() == count + 2 && std::all_of(items.begin(), items.end(), [](const auto& item) {
        return item->responseBody.pending() && !item->responseBody.residentBytes();
    }), "reopening a restored workspace keeps every response deferred");
    check(items[0]->responseBody.raw() == string("raw\0body", 8) &&
          items[1]->responseBody.formatted() == "only raw" &&
          std::all_of(items.begin() + 2, items.end(), [&](const auto& item) {
              return item->responseBody == large;
          }), "restored bodies preserve embedded NUL, empty formatting and both large columns");
}

void protection() {
    Sandbox tmp;
    const auto json = tmp.root / "new.json";
    const auto db = tmp.root / "new.db";
    Client first(json);
    check(!fs::exists(json) && first.folder().requests.empty(), "new workspace starts in SQLite");
    auto request = std::make_unique<ApiRequest>();
    request->id = newId();
    request->url = "https://example.invalid";
    first.folder().requests.push_back(std::move(request));
    {
        Connection blocker(db);
        blocker.exec("BEGIN IMMEDIATE");
        check(first.save({true, {}, {}}) == WorkspaceSave::Failed && !first.baseline.matches(first.data),
              "locked database preserves drafts for retry");
    }
    check(first.save({true, {}, {}}) == WorkspaceSave::Saved && Client(json).baseline == first.baseline,
          "releasing the lock allows retry");
    Client next(json);
    next.at(0).name = "updated";
    check(next.save({true, {}, {}}) == WorkspaceSave::Saved, "second session saves a new backup");
    write(db, "broken database");
    write(json, seed);
    AppData loaded;
    SqliteWorkspace damaged(json.wstring());
    check(damaged.load(loaded) == WorkspaceLoad::Corrupt && damaged.saveChanges(loaded, {}) == WorkspaceSave::Protected &&
          loaded.folders.empty() && read(db) == "broken database", "corrupt database never falls back to stale JSON");
    write(db, "changed after detection");
    check(!damaged.restoreBackup(), "changed database cannot be overwritten by recovery");
    check(damaged.load(loaded) == WorkspaceLoad::Corrupt && damaged.restoreBackup() &&
          Client(json).baseline == first.baseline, "last known good session backup restores prior contents");
    fs::rename(db, tmp.root / "moved.db");
    check(damaged.load(loaded) == WorkspaceLoad::DatabaseMissing && !fs::exists(db) &&
          damaged.restoreBackup() && Client(json).baseline == first.baseline,
          "missing database with backups offers recovery instead of reimporting old JSON");
    Client earlier(json);
    {
        Connection newer(db);
        newer.exec("PRAGMA user_version=999");
    }
    auto bytes = read(db);
    earlier.at(0).name = "old software";
    check(earlier.save({true, {}, {}}) == WorkspaceSave::Conflict && read(db) == bytes,
          "schema upgrade while open blocks an old writer");
    check(damaged.load(loaded) == WorkspaceLoad::Unsupported && !damaged.restoreBackup() &&
          read(db) == bytes, "unknown future schema is protected");
    const auto invalid = tmp.root / "invalid.json";
    write(invalid, "{corrupt");
    write(tmp.root / "invalid.json.bak.1", seed);
    SqliteWorkspace old(invalid.wstring());
    check(old.load(loaded) == WorkspaceLoad::Corrupt && !fs::exists(tmp.root / "invalid.db") &&
          read(invalid) == "{corrupt", "corrupt legacy input creates no empty database");
    check(old.restoreBackup() && old.load(loaded) == WorkspaceLoad::Loaded && loaded.folders[0]->requests.size() == 2,
          "recover legacy backup then migrate");
    const auto badEnv = tmp.root / "env.json";
    write(badEnv, seed);
    write(tmp.root / "env.json.environments.json", "{bad");
    SqliteWorkspace migrate(badEnv.wstring());
    check(migrate.load(loaded) == WorkspaceLoad::Unreadable && !fs::exists(tmp.root / "env.db") &&
          read(badEnv) == seed, "unreadable environment blocks publication of partial migration");
    const auto other = tmp.root / L"中文目录.json";
    write(other, seed);
    Client user(other);
    {
        Connection broken(tmp.root / L"中文目录.db");
        broken.exec(R"sql(UPDATE requests SET payload='{"Id":"a"}' WHERE id='a')sql");
    }
    check(user.store.load(loaded) == WorkspaceLoad::Corrupt, "incomplete SQLite records never turn into blank requests");
    write(tmp.root / "absent.db-wal", "orphan");
    SqliteWorkspace orphan((tmp.root / "absent.json").wstring());
    check(orphan.load(loaded) == WorkspaceLoad::Unreadable && !fs::exists(tmp.root / "absent.db"),
          "stranded WAL blocks new database creation");
}
}

int main() {
    try {
        workspaceDirectories();
        migrationAndSaving();
        conflictDraftExport();
        caseColumnUpdates();
        lazyResponses();
        concurrentResponses();
        duplicateResponses();
        largeDuplicate();
        backupRotation();
        walBackup();
        restoreLargeResponses();
        protection();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
