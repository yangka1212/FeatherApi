#include "infrastructure/sqlite_workspace.h"
#include "infrastructure/storage_codec.h"
#include "platform/encoding.h"
#include "platform/identity.h"
#include "platform/files.h"
#include "platform/windows.h"
#include <sqlite3.h>
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <climits>
#include <unordered_map>

namespace {
namespace fs = std::filesystem;
using std::string;
using std::wstring;

// A database connection lives for one load or commit. Closing after a failed
// operation rolls back the transaction, including any catalog updates.
struct Failure { int code; };
void check(int code) {
    if (code != SQLITE_OK) throw Failure{code};
}
void require(bool ok) {
    if (!ok) throw Failure{SQLITE_CORRUPT};
}
void expectCurrent(bool ok) {
    if (!ok) throw WorkspaceSave::Conflict;
}
class Database {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> handle_{nullptr, sqlite3_close};
public:
    explicit Database(const wstring& path, int flags = SQLITE_OPEN_READWRITE) {
        sqlite3* opened = nullptr;
        const auto code = sqlite3_open_v2(toUtf8(path).c_str(), &opened, flags, nullptr);
        handle_.reset(opened);
        check(code);
        check(sqlite3_busy_timeout(get(), 350));
    }
    sqlite3* get() const { return handle_.get(); }
    void exec(const char* sql) const {
        check(sqlite3_exec(get(), sql, nullptr, nullptr, nullptr));
    }
};

class Statement {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr, sqlite3_finalize};
public:
    Statement(const Database& db, const char* sql) {
        sqlite3_stmt* prepared = nullptr;
        check(sqlite3_prepare_v2(db.get(), sql, -1, &prepared, nullptr));
        stmt_.reset(prepared);
    }
    void bind(int index, const string& value) {
        if (value.size() > INT_MAX) throw Failure{SQLITE_TOOBIG};
        check(sqlite3_bind_text(stmt_.get(), index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT));
    }
    // Only borrow immutable responses owned by the save's caller. Every run
    // clears its bindings, and a failed statement is finalized before return.
    void borrowBlob(int index, const string& value) {
        if (value.size() > INT_MAX) throw Failure{SQLITE_TOOBIG};
        check(sqlite3_bind_blob(stmt_.get(), index, value.data(), static_cast<int>(value.size()), SQLITE_STATIC));
    }
    void bind(int index, int value) { check(sqlite3_bind_int(stmt_.get(), index, value)); }
    bool row() {
        const int code = sqlite3_step(stmt_.get());
        if (code == SQLITE_ROW) return true;
        if (code != SQLITE_DONE) throw Failure{code};
        return false;
    }
    void run() {
        require(!row());
        check(sqlite3_reset(stmt_.get()));
        check(sqlite3_clear_bindings(stmt_.get()));
    }
    int number(int index) const {
        require(sqlite3_column_type(stmt_.get(), index) == SQLITE_INTEGER);
        return sqlite3_column_int(stmt_.get(), index);
    }
    string text(int index, bool blob = false) const {
        const auto* value = column(index, blob);
        return value ? string(value, sqlite3_column_bytes(stmt_.get(), index)) : string{};
    }
    // The SELECT materializes the whole BLOB, including overflow pages.
    // Let SQLite own these bytes until the next step instead of copying them.
    void verifyBlob(int index) const { column(index, true); }

private:
    const char* column(int index, bool blob) const {
        require(sqlite3_column_type(stmt_.get(), index) == (blob ? SQLITE_BLOB : SQLITE_TEXT));
        const auto* value = static_cast<const char*>(sqlite3_column_blob(stmt_.get(), index));
        if (!value) {
            if (sqlite3_errcode(sqlite3_db_handle(stmt_.get())) == SQLITE_NOMEM)
                throw Failure{SQLITE_NOMEM};
            require(sqlite3_column_bytes(stmt_.get(), index) == 0);
        }
        return value;
    }
};

struct Temporary {
    wstring path;
    explicit Temporary(const wstring& target) : path(target + L"." + toWide(newId()) + L".tmp") {}
    ~Temporary() { if (!path.empty()) DeleteFileW(path.c_str()); }
};

constexpr auto schema = R"sql(
    PRAGMA user_version=1;
    CREATE TABLE workspace (
        singleton INTEGER PRIMARY KEY CHECK(singleton=1),
        catalog_version TEXT NOT NULL,
        sidebar INTEGER NOT NULL, panel INTEGER NOT NULL, manual INTEGER NOT NULL
    );
    CREATE TABLE catalog (
        kind TEXT NOT NULL CHECK(kind IN ('folder','request','case')),
        id TEXT NOT NULL, parent TEXT NOT NULL, position INTEGER NOT NULL,
        name TEXT NOT NULL, expanded INTEGER NOT NULL, PRIMARY KEY(kind,id)
    );
    CREATE INDEX catalog_order ON catalog(position);
    CREATE TABLE requests (id TEXT PRIMARY KEY NOT NULL, payload TEXT NOT NULL, version TEXT NOT NULL);
    CREATE TABLE cases (id TEXT PRIMARY KEY NOT NULL, payload TEXT NOT NULL, version TEXT NOT NULL,
                        raw BLOB NOT NULL, pretty BLOB NOT NULL);
)sql";

struct Location {
    string kind, id, parent, name;
    int position = 0;
    bool expanded = false;
};
using Catalog = std::map<std::pair<string,string>, Location>;
using Versions = std::unordered_map<string,string>;

void collectExpansion(const ApiFolder& folder, std::unordered_set<string>& expanded) {
    if (folder.expanded) expanded.insert(folder.id);
    for (const auto& child : folder.children) collectExpansion(*child, expanded);
}

// Use the projected hierarchy, which excludes unselected new drafts.
Catalog project(const AppData& data, const std::vector<string>& tokens) {
    std::unordered_set<string> expanded;
    for (const auto& root : data.folders) collectExpansion(*root, expanded);
    Catalog result;
    std::vector<string> parents;
    string request;
    for (size_t i = 0; i < tokens.size();) {
        const auto& kind = tokens[i++];
        if (kind == "end-folder") {
            require(!parents.empty() && request.empty());
            parents.pop_back();
        } else if (kind == "end-request") {
            require(!request.empty());
            request.clear();
        } else {
            require(i < tokens.size());
            const auto& id = tokens[i++];
            require(!id.empty());
            Location item{kind, id, parents.empty() ? string{} : parents.back(), {},
                          static_cast<int>(result.size())};
            if (kind == "folder") {
                require(request.empty() && i < tokens.size());
                item.name = tokens[i++];
                item.expanded = expanded.count(id) != 0;
                parents.push_back(id);
            } else if (kind == "request") {
                require(!parents.empty() && request.empty());
                request = id;
            } else {
                require(kind == "case" && !request.empty());
                item.parent = request;
            }
            require(result.emplace(std::make_pair(kind,id), std::move(item)).second);
        }
    }
    require(!result.empty() && parents.empty() && request.empty());
    return result;
}

void updateCatalog(const Database& db, const Catalog& old, const Catalog& next,
                   const Versions& requests, const Versions& cases) {
    Statement remove(db, "DELETE FROM catalog WHERE kind=? AND id=?");
    Statement removeRequest(db, "DELETE FROM requests WHERE id=? AND version=?");
    Statement removeCase(db, "DELETE FROM cases WHERE id=? AND version=?");
    for (const auto& [key, item] : old) {
        if (next.count(key)) continue;
        if (item.kind != "folder") {
            const bool request = item.kind == "request";
            auto& erase = request ? removeRequest : removeCase;
            erase.bind(1, item.id);
            erase.bind(2, (request ? requests : cases).at(item.id));
            erase.run();
            expectCurrent(sqlite3_changes(db.get()) == 1);
        }
        remove.bind(1, item.kind);
        remove.bind(2, item.id);
        remove.run();
        expectCurrent(sqlite3_changes(db.get()) == 1);
    }
    Statement put(db, "INSERT OR REPLACE INTO catalog(kind,id,parent,position,name,expanded) VALUES(?,?,?,?,?,?)");
    for (const auto& [key, item] : next) {
        const auto prior = old.find(key);
        if (prior != old.end() && prior->second.parent == item.parent &&
            prior->second.position == item.position && prior->second.name == item.name) continue;
        put.bind(1, item.kind);
        put.bind(2, item.id);
        put.bind(3, item.parent);
        put.bind(4, item.position);
        put.bind(5, item.name);
        put.bind(6, item.expanded);
        put.run();
    }
}

void writeRequests(const Database& db, const std::vector<const ApiRequest*>& rows, const Catalog& catalog,
                   const Versions& versions, const string& version) {
    if (rows.empty()) return;
    Statement insert(db, "INSERT INTO requests(id,payload,version) VALUES(?,?,?)");
    Statement update(db, "UPDATE requests SET payload=?2,version=?3 WHERE id=?1 AND version=?4");
    for (const auto* row : rows) {
        require(catalog.count({"request", row->id}) != 0);
        const auto prior = versions.find(row->id);
        auto& command = prior == versions.end() ? insert : update;
        command.bind(1, row->id);
        command.bind(2, workspace_codec::requestText(*row));
        command.bind(3, version);
        if (prior != versions.end()) command.bind(4, prior->second);
        command.run();
        expectCurrent(sqlite3_changes(db.get()) == 1);
    }
}

void writeCases(const Database& db, const std::vector<CaseChange>& changes, const Catalog& catalog,
                const Versions& versions, const string& version) {
    // Slot zero inserts a complete row. Each nonzero slot updates one subset
    // of the three fields, with a single version check for the whole case.
    std::optional<Statement> commands[8];
    for (const auto& change : changes) {
        const auto& row = *change.row;
        require(catalog.count({"case", row.id}) != 0);
        const auto prior = versions.find(row.id);
        const bool insert = prior == versions.end();
        const int fields = (change.payload ? 1 : 0) | (change.raw ? 2 : 0) | (change.pretty ? 4 : 0);
        require(fields != 0 && (!insert || fields == 7));
        auto& command = commands[insert ? 0 : fields];
        if (!command) {
            if (insert) {
                command.emplace(db, "INSERT INTO cases(id,payload,version,raw,pretty) VALUES(?,?,?,?,?)");
            } else {
                string sql = "UPDATE cases SET version=?3";
                if (change.payload) sql += ",payload=?2";
                if (change.raw) sql += ",raw=?4";
                if (change.pretty) sql += ",pretty=?5";
                sql += " WHERE id=?1 AND version=?6";
                command.emplace(db, sql.c_str());
            }
        }
        command->bind(1, row.id);
        if (change.payload) command->bind(2, workspace_codec::caseText(row));
        command->bind(3, version);
        auto body = row.responseBody;
        if ((change.raw || change.pretty) && !body.load()) throw WorkspaceSave::Conflict;
        if (change.raw) command->borrowBlob(4, body.raw());
        if (change.pretty) {
            static const string empty;
            command->borrowBlob(5, body.hasFormatting() ? body.formatted() : empty);
        }
        if (!insert) command->bind(6, prior->second);
        command->run();
        expectCurrent(sqlite3_changes(db.get()) == 1);
    }
}

void checkCounts(const Database& db, size_t requests, size_t cases) {
    Statement counts(db, "SELECT (SELECT count(*) FROM requests), (SELECT count(*) FROM cases)");
    require(counts.row() && counts.number(0) == static_cast<int>(requests) &&
            counts.number(1) == static_cast<int>(cases));
}

void createDatabase(const wstring& path, const AppData& data) {
    Database db(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    db.exec("BEGIN IMMEDIATE");
    db.exec(schema);
    const string version = newId();
    Statement init(db, "INSERT INTO workspace VALUES(1,?,?,?,?)");
    init.bind(1, version);
    init.bind(2, data.sidebarWidth);
    init.bind(3, data.requestPanelHeight);
    init.bind(4, data.requestPanelHeightManual);
    init.run();
    const auto all = planSave(data, {}, SaveSelection{true, {}, {}});
    require(all.catalog.has_value());
    auto catalog = project(data, *all.catalog);
    updateCatalog(db, {}, catalog, {}, {});
    writeRequests(db, all.requests, catalog, {}, version);
    writeCases(db, all.cases, catalog, {}, version);
    checkCounts(db, all.requests.size(), all.cases.size());
    db.exec("COMMIT");
}

// Called only after BEGIN IMMEDIATE and before the first write, so no
// connection can change the database until we finish the snapshot.
bool snapshot(const Database& db, const wstring& path, const wstring& destination) {
    try {
        Statement mode(db, "PRAGMA journal_mode");
        // In DELETE mode, a successful read transaction has already recovered
        // any hot journal. The whole committed image is in the main file.
        if (mode.row() && mode.text(0) == "delete")
            return CopyFileW(path.c_str(), destination.c_str(), TRUE) != FALSE;
        // Other modes (notably WAL) may keep committed data outside the file.
        Database source(path, SQLITE_OPEN_READONLY);
        Database dest(destination, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        auto* backup = sqlite3_backup_init(dest.get(), "main", source.get(), "main");
        if (!backup) return false;
        const auto code = sqlite3_backup_step(backup, -1);
        if (sqlite3_backup_finish(backup) != SQLITE_OK || code != SQLITE_DONE) return false;
    } catch (const Failure&) {
        return false;
    }
    return true;
}

wstring databasePath(const wstring& legacy) {
    if (legacy.empty()) return {};
    fs::path file(legacy);
    if (_wcsicmp(file.extension().c_str(), L".json") == 0) return file.replace_extension(L".db").wstring();
    return legacy + L".db";
}

bool hasJournal(const wstring& path) {
    for (const auto* suffix : {L"-journal", L"-wal", L"-shm"})
        if (winFiles::state(path + suffix) != winFiles::State::Missing) return true;
    return false;
}

void tuneCaseWrites(const Database& db, const wstring& path, const SaveDelta& delta) {
    const bool large = std::any_of(delta.cases.begin(), delta.cases.end(), [](const CaseChange& change) {
        const auto& body = change.row->responseBody;
        return body.pending() || body.residentBytes() >= 1024 * 1024;
    });
    if (!large) return;
    // SQLite can still read overflow pages of unchanged columns when updating
    // a record. Bound the cache for this one commit, and only allow mapped
    // reads on a local fixed volume. Keep the journal and sync policy intact.
    db.exec("PRAGMA cache_size=-8192");
    wchar_t volume[MAX_PATH]{};
    if (GetVolumePathNameW(path.c_str(), volume, MAX_PATH) && GetDriveTypeW(volume) == DRIVE_FIXED)
        db.exec("PRAGMA mmap_size=67108864");
}
}

struct SqliteWorkspace::Session {
    string catalogVersion;
    Catalog catalog;
    Versions requests, cases;
    bool hasBackup = false;

    // Metadata-only updates advance the version without changing the BLOBs.
    // Replacing either BLOB starts a new identity for future readers.
    using Columns = std::pair<string, string>;
    struct Revision {
        string value;
        std::unique_ptr<const Columns> retired;
        explicit Revision(string token):value(std::move(token)){}
    };
    // Readers can outlive this session. They share only the publication lock
    // and their revision, never the workspace, maps or writer connection.
    std::shared_ptr<std::mutex> publication = std::make_shared<std::mutex>();
    struct StoredResponse {
        std::shared_ptr<Revision> revision;
        ResponseBody body;
    };
    std::unordered_map<string, StoredResponse> revisions;

    static bool readColumns(const wstring& path, const string& id, const string& token,
                            string& raw, string& pretty) {
        Database db(path, SQLITE_OPEN_READONLY);
        Statement row(db, "SELECT raw,pretty FROM cases WHERE id=? AND version=?");
        row.bind(1, id);
        row.bind(2, token);
        if (!row.row()) return false;
        raw = row.text(0, true);
        pretty = row.text(1, true);
        return true;
    }

    ResponseBody response(const wstring& path, const string& id) {
        auto& stored = revisions.at(id);
        if (stored.body.pending()) return stored.body;
        stored.revision = std::make_shared<Revision>(cases.at(id));
        stored.body = ResponseBody::deferred([path, id, version = stored.revision, gate = publication]
                                             (string& raw, string& pretty) {
            try {
                std::unique_lock<std::mutex> lock(*gate);
                while (!version->retired) {
                    const auto token = version->value;
                    lock.unlock();
                    // Drop the SQLite read lock before waiting for a commit.
                    if (readColumns(path, id, token, raw, pretty)) return true;
                    lock.lock();
                    // Retry only a local metadata advance. External edits and
                    // body replacements must never yield a different snapshot.
                    if (!version->retired && token == version->value) return false;
                }
                const auto& retained = *version->retired; // Immutable for the remaining lifetime of version.
                lock.unlock();
                raw = retained.first;
                pretty = retained.second;
                return true;
            } catch (const Failure&) {
                return false;
            }
        }, id);
        return stored.body;
    }

    bool current(const ResponseBody& body) const {
        if (!body.pending()) return false;
        const auto found = revisions.find(body.sourceId());
        return found != revisions.end() && found->second.body.sameSnapshot(body);
    }

    // Take the old columns in the writer's transaction, before any source is
    // updated or deleted. A second connection can be blocked by our own writes
    // once a large batch spills out of SQLite's page cache.
    std::vector<CaseChange> copyResponses(const Database& db, const Catalog& next,
                                         const SaveDelta& delta, const string& token) const {
        std::vector<CaseChange> remaining;
        std::optional<Statement> copy;
        for (const auto& change : delta.cases) {
            const auto& row = *change.row;
            if (cases.count(row.id) || !current(row.responseBody)) {
                remaining.push_back(change);
                continue;
            }
            require(change.payload && change.raw && change.pretty && next.count({"case", row.id}));
            if (!copy) copy.emplace(db,
                "INSERT INTO cases(id,payload,version,raw,pretty) "
                "SELECT ?1,?2,?3,raw,pretty FROM cases WHERE id=?4 AND version=?5");
            const auto& source = row.responseBody.sourceId();
            copy->bind(1, row.id);
            copy->bind(2, workspace_codec::caseText(row));
            copy->bind(3, token);
            copy->bind(4, source);
            copy->bind(5, cases.at(source));
            copy->run();
            expectCurrent(sqlite3_changes(db.get()) == 1);
        }
        return remaining;
    }

    // A scoped save can retire a source while its copy is still a draft.
    // Keep one snapshot per affected revision, shared by all such drafts.
    using Retired = std::unordered_map<string, std::unique_ptr<Columns>>;
    Retired preserveDrafts(const Database& db, const Catalog& next, const SaveDelta& delta) const {
        Retired retained;
        if (delta.draftResponses.empty()) return retained;
        std::unordered_set<string> replaced;
        for (const auto& change : delta.cases)
            if (change.raw || change.pretty) replaced.insert(change.row->id);
        for (const auto& body : delta.draftResponses) {
            const auto& id = body.sourceId();
            if (!current(body) || retained.count(id) ||
                (!replaced.count(id) && next.count({"case", id}))) continue;
            Statement row(db, "SELECT raw,pretty FROM cases WHERE id=? AND version=?");
            row.bind(1, id);
            row.bind(2, cases.at(id));
            expectCurrent(row.row());
            retained.emplace(id, std::make_unique<Columns>(row.text(0, true), row.text(1, true)));
        }
        return retained;
    }

    enum class ReadMode { Open, VerifyMigration, VerifyBackup };
    void read(const wstring& path, AppData& data, ReadMode mode = ReadMode::Open) {
        Database db(path);
        db.exec("BEGIN");
        Statement version(db, "PRAGMA user_version");
        require(version.row());
        if (version.number(0) != 1) {
            // Never try to initialize or recover over a newer schema.
            if (!version.number(0)) throw Failure{SQLITE_CORRUPT};
            throw Failure{SQLITE_SCHEMA};
        }
        Statement meta(db, "SELECT catalog_version,sidebar,panel,manual FROM workspace WHERE singleton=1");
        require(meta.row());
        catalogVersion = meta.text(0);
        data.sidebarWidth = std::clamp(meta.number(1), 180, 420);
        data.requestPanelHeight = std::max(180, meta.number(2));
        data.requestPanelHeightManual = meta.number(3) != 0;
        // Read in display order. A parent must precede its children. Invalid
        // references, missing rows and orphan payloads cannot load as empty data.
        // typeof() validates storage classes without copying overflow BLOBs.
        const string query = string(R"sql(
            SELECT c.kind,c.id,c.parent,c.position,c.name,c.expanded,
                   r.payload,r.version,t.payload,t.version,)sql") +
            (mode == ReadMode::Open ? "typeof(t.raw),typeof(t.pretty)" : "t.raw,t.pretty") + R"sql(
            FROM catalog c
            LEFT JOIN requests r ON c.kind='request' AND r.id=c.id
            LEFT JOIN cases t ON c.kind='case' AND t.id=c.id
            ORDER BY c.position
        )sql";
        Statement rows(db, query.c_str());
        std::vector<ApiFolder*> parents;
        ApiRequest* request = nullptr;
        while (rows.row()) {
            Location item{rows.text(0), rows.text(1), rows.text(2), rows.text(4), rows.number(3), rows.number(5) != 0};
            require(!item.id.empty() && item.position == static_cast<int>(catalog.size()));
            if (item.kind == "case") {
                require(request && request->id == item.parent);
                auto child = workspace_codec::parseCase(rows.text(8));
                require(child && child->id == item.id);
                cases.emplace(item.id, rows.text(9));
                if (mode == ReadMode::VerifyBackup) {
                    // Validate the entire row, then release its parsed fields.
                    // No reader or response from this temporary file escapes.
                    rows.verifyBlob(10);
                    rows.verifyBlob(11);
                } else {
                    revisions.try_emplace(item.id);
                    if (mode == ReadMode::VerifyMigration) {
                        child->responseBody = ResponseBody(rows.text(10, true), rows.text(11, true));
                    } else {
                        require(rows.text(10) == "blob" && rows.text(11) == "blob");
                        child->responseBody = response(path, item.id);
                    }
                    request->cases.push_back(std::move(child));
                }
            } else {
                while (!parents.empty() && parents.back()->id != item.parent) parents.pop_back();
                if (item.kind == "folder") {
                    require(item.parent.empty() || (!parents.empty() && parents.back()->requests.empty()));
                    auto folder = std::make_unique<ApiFolder>();
                    folder->id = item.id;
                    folder->name = item.name;
                    folder->expanded = item.expanded;
                    auto& list = parents.empty() ? data.folders : parents.back()->children;
                    parents.push_back(folder.get());
                    list.push_back(std::move(folder));
                    request = nullptr;
                } else {
                    require(item.kind == "request" && !parents.empty());
                    auto loaded = workspace_codec::parseRequest(rows.text(6));
                    require(loaded && loaded->id == item.id);
                    if (mode == ReadMode::VerifyBackup) loaded->body.clear();
                    request = loaded.get();
                    requests.emplace(item.id, rows.text(7));
                    parents.back()->requests.push_back(std::move(loaded));
                }
            }
            const auto key = std::make_pair(item.kind, item.id);
            require(catalog.emplace(key, std::move(item)).second);
        }
        require(!data.folders.empty());
        checkCounts(db, requests.size(), cases.size());
        db.exec("COMMIT");
    }

    void commit(const wstring& path, const AppData& data, const SaveDelta& delta) {
        Database db(path);
        tuneCaseWrites(db, path, delta);
        db.exec(delta.empty() ? "BEGIN" : "BEGIN IMMEDIATE");
        {
            Statement schemaVersion(db, "PRAGMA user_version");
            expectCurrent(schemaVersion.row() && schemaVersion.number(0) == 1);
            Statement version(db, "SELECT catalog_version FROM workspace WHERE singleton=1");
            expectCurrent(version.row() && version.text(0) == catalogVersion);
        }
        if (delta.empty()) {
            db.exec("COMMIT");
            return;
        }
        const auto token = newId();
        std::optional<Temporary> backup;
        if (!hasBackup && !snapshot(db, path, backup.emplace(path).path))
            throw WorkspaceSave::BackupFailed;
        // Make conflicts local to the affected record. A concurrent write to
        // another request must neither block nor be overwritten by this save.
        Catalog next;
        if (delta.catalog) next = project(data, *delta.catalog);
        const auto& active = delta.catalog ? next : catalog;
        auto retained = preserveDrafts(db, active, delta);
        // New rows always have a catalog change. Leave ordinary updates alone.
        const auto remaining = delta.catalog ? copyResponses(db, active, delta, token) : std::vector<CaseChange>{};
        if (delta.catalog) {
            updateCatalog(db, catalog, next, requests, cases);
            Statement change(db, "UPDATE workspace SET catalog_version=? WHERE singleton=1");
            change.bind(1, token);
            change.run();
        }
        writeRequests(db, delta.requests, active, requests, token);
        writeCases(db, delta.catalog ? remaining : delta.cases, active, cases, token);
        if (delta.catalog) {
            size_t nr = 0, nc = 0;
            for (const auto& [key, item] : next) {
                if (item.kind == "request") ++nr;
                if (item.kind == "case") ++nc;
            }
            checkCounts(db, nr, nc);
        }
        // Stage only after every row version has matched. A failed COMMIT
        // unwinds the rotation before closing the writer connection.
        winFiles::BackupRotation rotation;
        if (backup && !rotation.stage(path, backup->path)) throw WorkspaceSave::BackupFailed;
        {
            // A missed SELECT must see the corresponding revision advance or
            // draft retirement even if it raced the SQLite commit itself.
            std::lock_guard<std::mutex> guard(*publication);
            db.exec("COMMIT");
            if (backup) {
                rotation.commit();
                hasBackup = true;
            }
            for (auto& [id, columns] : retained)
                revisions.at(id).revision->retired = std::move(columns);
            for (const auto& change : delta.cases) {
                if (change.raw || change.pretty) continue;
                auto& revision = revisions.at(change.row->id).revision;
                if (revision) revision->value = token;
            }
        }
        if (delta.catalog) {
            for (const auto& [key, item] : catalog) {
                if (next.count(key)) continue;
                if (item.kind == "request") requests.erase(item.id);
                if (item.kind == "case") { cases.erase(item.id); revisions.erase(item.id); }
            }
            catalogVersion = token;
            catalog = std::move(next);
        }
        for (auto* request : delta.requests) requests[request->id] = token;
        for (const auto& change : delta.cases) {
            const auto& id = change.row->id;
            cases[id] = token;
            if (change.raw || change.pretty) revisions[id] = {};
        }
    }
};

SqliteWorkspace::SqliteWorkspace(const wstring& legacyJsonPath)
    : legacy_(legacyJsonPath), path_(databasePath(legacyJsonPath)) {}
SqliteWorkspace::~SqliteWorkspace() = default;

WorkspaceLoad SqliteWorkspace::load(AppData& data) {
    session_.reset();
    missingWithBackup_ = false;
    damagedCopy_.clear();
    if (path_.empty()) return WorkspaceLoad::Unreadable;
    const auto database = winFiles::state(path_);
    if (database == winFiles::State::Error) return WorkspaceLoad::Unreadable;
    auto loaded = std::make_unique<Session>();
    AppData contents;
    if (database == winFiles::State::Missing) {
        // A stranded journal or old snapshot is evidence that this is not
        // a first launch. Never replace newer work with a stale JSON seed.
        if (hasJournal(path_)) return WorkspaceLoad::Unreadable;
        for (int i = 1; i <= 3; ++i) {
            const auto backup = winFiles::state(path_ + L".bak." + std::to_wstring(i));
            if (backup == winFiles::State::Present) {
                missingWithBackup_ = true;
                return WorkspaceLoad::DatabaseMissing;
            }
            if (backup == winFiles::State::Error) return WorkspaceLoad::Unreadable;
        }
        AppData source;
        const auto state = legacy_.load(source);
        if (state != WorkspaceLoad::Loaded && state != WorkspaceLoad::Missing) return state;
        if (!winFiles::ensureParentDirectory(path_)) return WorkspaceLoad::Unreadable;
        Temporary prepared(path_);
        try {
            createDatabase(prepared.path, source);
            loaded->read(prepared.path, contents, Session::ReadMode::VerifyMigration);
            require(WorkspaceContent::from(source).matches(contents));
            if (legacy_.publishMigration(prepared.path, path_, source)) {
                // Temporary filenames cease to exist after publication.
                // Bind the verified cases to the final file and release the
                // migration buffers before handing the model to the UI.
                const auto defer = [&](const auto& self, ApiFolder& folder) -> void {
                    for (auto& request : folder.requests)
                        for (auto& item : request->cases)
                            item->responseBody = loaded->response(path_, item->id);
                    for (auto& child : folder.children) self(self, *child);
                };
                for (auto& root : contents.folders) defer(defer, *root);
                data = std::move(contents);
                session_ = std::move(loaded);
                return state;
            }
            if (winFiles::state(path_) != winFiles::State::Present) return WorkspaceLoad::Unreadable;
            // Another instance published its validated database first.
            loaded = std::make_unique<Session>();
            contents = AppData{};
        } catch (const Failure&) {
            return WorkspaceLoad::Unreadable;
        } catch (WorkspaceSave) {
            return WorkspaceLoad::Unreadable;
        }
    }
    try {
        loaded->read(path_, contents);
    } catch (const Failure& failure) {
        if (failure.code == SQLITE_SCHEMA) return WorkspaceLoad::Unsupported;
        if (failure.code != SQLITE_CORRUPT && failure.code != SQLITE_NOTADB) return WorkspaceLoad::Unreadable;
        auto copy = path_ + L".corrupt-" + toWide(newId());
        if (!CopyFileW(path_.c_str(), copy.c_str(), TRUE)) return WorkspaceLoad::CorruptUnbacked;
        damagedCopy_ = std::move(copy);
        return WorkspaceLoad::Corrupt;
    }
    legacy_.attachLayout(contents);
    data = std::move(contents);
    session_ = std::move(loaded);
    return WorkspaceLoad::Loaded;
}

WorkspaceSave SqliteWorkspace::saveChanges(const AppData& data, const SaveDelta& changes) {
    if (!session_) return WorkspaceSave::Protected;
    try {
        session_->commit(path_, data, changes);
    } catch (WorkspaceSave failure) {
        return failure;
    } catch (const Failure& failure) {
        return failure.code == SQLITE_CANTOPEN || failure.code == SQLITE_CONSTRAINT ?
            WorkspaceSave::Conflict : WorkspaceSave::Failed;
    }
    legacy_.saveLayout(data);
    return WorkspaceSave::Saved;
}

ResponseBody SqliteWorkspace::storedResponse(const string& id) const {
    return session_->response(path_, id);
}

bool SqliteWorkspace::saveLayout(const AppData& data) {
    return session_ && legacy_.saveLayout(data);
}

ConflictCopyResult SqliteWorkspace::exportConflictCopy(const AppData& data, ConflictCopyMode mode) const {
    return session_ ? legacy_.exportConflictCopy(data, mode) : ConflictCopyResult{};
}

wstring SqliteWorkspace::saveConflictCopy(const AppData& data) const {
    return exportConflictCopy(data, ConflictCopyMode::Complete).path;
}

bool SqliteWorkspace::restoreBackup() {
    if (session_ || path_.empty()) return false;
    if (!missingWithBackup_ && damagedCopy_.empty())
        return winFiles::state(path_) == winFiles::State::Missing && legacy_.restoreBackup();
    // Do not swap an active database or apply a stale journal to a replacement.
    if (hasJournal(path_)) return false;
    for (int i = 1; i <= 3; ++i) {
        Temporary candidate(path_);
        const auto file = path_ + L".bak." + std::to_wstring(i);
        if (!CopyFileW(file.c_str(), candidate.path.c_str(), TRUE)) continue;
        try {
            AppData restored;
            Session{}.read(candidate.path, restored, Session::ReadMode::VerifyBackup);
        } catch (const Failure&) {
            continue;
        }
        if (missingWithBackup_)
            return MoveFileExW(candidate.path.c_str(), path_.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
        if (!winFiles::sameContents(path_, damagedCopy_)) return false;
        return MoveFileExW(candidate.path.c_str(), path_.c_str(),
                           MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING) != FALSE;
    }
    return false;
}
