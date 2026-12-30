#include "infrastructure/storage.h"
#include "infrastructure/storage_codec.h"
#include "domain/normalization.h"
#include "json/detail/value.h"
#include "json/detail/writer.h"
#include "platform/identity.h"
#include "platform/files.h"
#include "platform/encoding.h"
#include "platform/windows.h"
#include <shlobj.h>
#include <filesystem>
#include <functional>
#include <cstring>
#include <string_view>
#include <unordered_set>

using namespace feather::json_detail;

static wstring localAppData() {
    PWSTR path = nullptr;
    wstring result;
    if (SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path) == S_OK) {
        result = path;
        CoTaskMemFree(path);
    }
    return result;
}

wstring win32DataPath() {
    // An absolute override lets integration runs exercise the production storage path
    // without reading or replacing the current user's workspace.
    SetLastError(ERROR_SUCCESS);
    const DWORD length=GetEnvironmentVariableW(L"FEATHERAPI_DATA_PATH",nullptr,0);
    if(length==0&&GetLastError()!=ERROR_ENVVAR_NOT_FOUND)return {};
    if(length>0){
        if(length>=32768)return {};
        wstring value(length,L'\0');
        const DWORD copied=GetEnvironmentVariableW(L"FEATHERAPI_DATA_PATH",value.data(),length);
        if(copied>0&&copied<length){
            value.resize(copied);
            if(std::filesystem::path(value).is_absolute())return value;
        }
        return {};
    }
    const auto root=localAppData();
    return root.empty()?wstring():root+L"\\FeatherApi-Win32\\data.json";
}

namespace {
string getStoredText(const Json& object,const char* name,const string& fallback={}){auto p=object.getInsensitive(name);return p?p->text(fallback):fallback;}
bool getStoredBool(const Json& object,const char* name,bool fallback=true){auto p=object.getInsensitive(name);return p?p->boolean(fallback):fallback;}
string normalizedId(string value){return trimText(value).empty()?newId():value;}
std::vector<KeyValueEntry> readEntries(const Json* json) {
    std::vector<KeyValueEntry> result; if(!json||!json->array())return result;
    for(const auto& item:*json->array()) result.push_back({getStoredBool(item,"IsEnabled",getStoredBool(item,"Enabled",true)),getStoredText(item,"Key"),getStoredText(item,"Value"),normalizedParameterType(getStoredText(item,"Type")),getStoredText(item,"Description")});
    return result;
}

ApiRequestCase readCase(const Json& json) {
    ApiRequestCase c; c.id=normalizedId(getStoredText(json,"Id")); c.name=normalizedName(getStoredText(json,"Name"),"请求用例"); c.method=normalizedMethod(getStoredText(json,"Method")); c.url=getStoredText(json,"Url");
    c.query=readEntries(json.getInsensitive("QueryParams")); c.headers=readEntries(json.getInsensitive("Headers")); c.bodyType=getStoredText(json,"BodyType","None");if(trimText(c.bodyType).empty())c.bodyType="None";c.body=getStoredText(json,"BodyContent"); c.formFields=readEntries(json.getInsensitive("FormFields"));
    c.responseSummary=getStoredText(json,"ResponseSummary");
    if(c.responseSummary=="暂无响应")c.responseSummary.clear();
    // Older saved cases appended a byte count after the duration.
    auto durationEnd=c.responseSummary.find(" ms");
    if(durationEnd!=string::npos){bool truncated=c.responseSummary.find("响应已截断",durationEnd)!=string::npos;c.responseSummary.resize(durationEnd+3);if(truncated)c.responseSummary+=" · 响应已截断";}
    c.responseBody = ResponseBody(getStoredText(json, "ResponseRawBody"), getStoredText(json, "ResponsePrettyBody"));
    c.responseHeaders = readEntries(json.getInsensitive("ResponseHeaders"));
    return c;
}

std::unique_ptr<ApiRequest> readRequest(const Json& json) {
    auto r=std::make_unique<ApiRequest>();r->id=normalizedId(getStoredText(json,"Id"));r->name=normalizedName(getStoredText(json,"Name"),"未命名接口");r->method=normalizedMethod(getStoredText(json,"Method"));r->url=getStoredText(json,"Url");
    r->query=readEntries(json.getInsensitive("QueryParams"));r->headers=readEntries(json.getInsensitive("Headers"));r->bodyType=getStoredText(json,"BodyType","None");if(trimText(r->bodyType).empty())r->bodyType="None";r->body=getStoredText(json,"BodyContent");r->formFields=readEntries(json.getInsensitive("FormFields"));
    if(auto cases=json.getInsensitive("Cases");cases&&cases->array())for(const auto& c:*cases->array())r->cases.push_back(std::make_unique<ApiRequestCase>(readCase(c)));return r;
}

std::unique_ptr<ApiFolder> readFolder(const Json& json) {
    auto f=std::make_unique<ApiFolder>();f->id=normalizedId(getStoredText(json,"Id"));f->name=normalizedName(getStoredText(json,"Name"),"未命名目录");f->expanded=getStoredBool(json,"IsExpanded",false);
    if(auto children=json.getInsensitive("Children");children&&children->array())for(const auto& child:*children->array())f->children.push_back(readFolder(child));
    if(auto requests=json.getInsensitive("Requests");requests&&requests->array())for(const auto& request:*requests->array())f->requests.push_back(readRequest(request));return f;
}

void writeEntries(JsonWriter& out,const std::vector<KeyValueEntry>& values){out<<'[';for(size_t i=0;i<values.size();++i){if(i)out<<',';out<<"{\"IsEnabled\":"<<(values[i].enabled?"true":"false")<<",\"Key\":";escape(out,values[i].key);out<<",\"Value\":";escape(out,values[i].value);out<<",\"Type\":";escape(out,values[i].type);out<<",\"Description\":";escape(out,values[i].description);out<<'}';}out<<']';}
struct ConflictExport {
    ConflictCopyMode mode;
    std::vector<string> missing;
};

void writeCase(JsonWriter& out, const ApiRequestCase& c, bool includeBody, ConflictExport* copy = nullptr) {
    out << "{\"Id\":"; escape(out, c.id);
    out << ",\"Name\":"; escape(out, c.name);
    out << ",\"Method\":"; escape(out, c.method);
    out << ",\"Url\":"; escape(out, c.url);
    out << ",\"QueryParams\":"; writeEntries(out, c.query);
    out << ",\"Headers\":"; writeEntries(out, c.headers);
    out << ",\"BodyType\":"; escape(out, c.bodyType);
    out << ",\"BodyContent\":"; escape(out, c.body.text());
    out << ",\"FormFields\":"; writeEntries(out, c.formFields);
    if (!out.good()) return;
    auto response = c.responseBody;
    if (includeBody && !response.load()) {
        if (copy) copy->missing.push_back(c.id);
        if (!copy || copy->mode != ConflictCopyMode::Drafts) {
            out.fail();
            return;
        }
        // Keep the metadata for manual recovery without displaying a successful
        // empty response if a legacy reader opens this explicitly partial copy.
        out << ",\"ResponseBodyUnavailable\":true,\"OriginalResponseSummary\":";
        escape(out, c.responseSummary);
    } else {
        out << ",\"ResponseSummary\":"; escape(out, c.responseSummary);
        if (includeBody) {
            out << ",\"ResponseRawBody\":"; escape(out, response.raw());
            // Empty formatting falls back to raw. Preserve distinct legacy
            // formatting verbatim, including truncation notices and line endings.
            if (response.hasFormatting()) {
                out << ",\"ResponsePrettyBody\":"; escape(out, response.formatted());
            }
        }
    }
    out << ",\"ResponseHeaders\":"; writeEntries(out, c.responseHeaders);
    out << '}';
}
void writeRequest(JsonWriter& out, const ApiRequest& r, bool includeCases, ConflictExport* copy = nullptr) {
    out << "{\"Id\":"; escape(out, r.id);
    out << ",\"Name\":"; escape(out, r.name);
    out << ",\"Method\":"; escape(out, r.method);
    out << ",\"Url\":"; escape(out, r.url);
    out << ",\"QueryParams\":"; writeEntries(out, r.query);
    out << ",\"Headers\":"; writeEntries(out, r.headers);
    out << ",\"BodyType\":"; escape(out, r.bodyType);
    out << ",\"BodyContent\":"; escape(out, r.body.text());
    out << ",\"FormFields\":"; writeEntries(out, r.formFields);
    if (includeCases) {
        out << ",\"Cases\":[";
        for (size_t i = 0; i < r.cases.size() && out.good(); ++i) {
            if (i) out << ',';
            writeCase(out, *r.cases[i], true, copy);
        }
        out << ']';
    }
    out << '}';
}
void writeFolder(JsonWriter& out, const ApiFolder& folder, ConflictExport* copy) {
    out << "{\"Id\":"; escape(out, folder.id);
    out << ",\"Name\":"; escape(out, folder.name);
    out << ",\"IsExpanded\":" << (folder.expanded ? "true" : "false") << ",\"Children\":[";
    for (size_t i = 0; i < folder.children.size() && out.good(); ++i) {
        if (i) out << ',';
        writeFolder(out, *folder.children[i], copy);
    }
    out << "],\"Requests\":[";
    for (size_t i = 0; i < folder.requests.size() && out.good(); ++i) {
        if (i) out << ',';
        writeRequest(out, *folder.requests[i], true, copy);
    }
    out << "]}";
}

}

static void readEnvironments(const Json& settings,EnvironmentSettings& loaded) {
        if(auto environments=settings.getInsensitive("Environments");environments&&environments->array()){
            for(const auto& entry:*environments->array()){
                auto name=getStoredText(entry,"Name"),host=getStoredText(entry,"Host");
                if(!name.empty()&&!host.empty())loaded.environmentHosts.emplace(name,host);
            }
        }
        auto active=getStoredText(settings,"ActiveEnvironment");
        if(loaded.environmentHosts.count(active))loaded.activeEnvironment=active;
}

static std::filesystem::path environmentFile(const wstring& workspace) {
    std::filesystem::path path(workspace);
    if(path.filename()==L"data.json")return path.parent_path()/L"environments.json";
    return path+=L".environments.json";
}

namespace {
using winFiles::FileHandle;

enum class ReadResult { Ok, Missing, Error };

ReadResult readBytes(const wstring& path, string& bytes) {
    bytes.clear();
    if (path.empty()) return ReadResult::Error;
    FileHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) {
        const auto error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
            ? ReadResult::Missing : ReadResult::Error;
    }
    // Avoid repeated allocation and copying as multi-megabyte cases are read.
    LARGE_INTEGER length{};
    if (GetFileSizeEx(file.handle, &length) && length.QuadPart > 0 && length.QuadPart <= 128 * 1024 * 1024)
        bytes.reserve(static_cast<size_t>(length.QuadPart));
    char block[32768];
    DWORD count = 0;
    do {
        if (!ReadFile(file.handle, block, sizeof(block), &count, nullptr)) return ReadResult::Error;
        bytes.append(block, count);
    } while (count);
    return ReadResult::Ok;
}

// Serialize version checks, backup rotation and replacement across FeatherApi
// processes. CREATE_NEW never opens or removes a pre-existing unrelated file.
FileHandle lockWorkspace(const wstring& path) {
    if (!winFiles::ensureParentDirectory(path)) return FileHandle(INVALID_HANDLE_VALUE);
    return FileHandle(CreateFileW((path + L".lock").c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
}

class PendingFile final : public JsonWriter {
public:
    wstring path;
private:
    FileHandle file_;
    std::string buffer_;

    bool writeBlock(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto count = static_cast<DWORD>(std::min<size_t>(bytes.size(), 1024 * 1024));
            DWORD written = 0;
            if (!WriteFile(file_.handle, bytes.data(), count, &written, nullptr) || !written) return false;
            bytes.remove_prefix(written);
        }
        return true;
    }

    bool append(std::string_view bytes) override {
        // Batch small JSON tokens and pass large response bodies through directly.
        constexpr size_t capacity = 32768;
        if (bytes.size() > capacity - buffer_.size()) {
            if (!writeBlock(buffer_)) return false;
            buffer_.clear();
            if (bytes.size() >= capacity) return writeBlock(bytes);
        }
        buffer_.append(bytes);
        return true;
    }
public:
    explicit PendingFile(const wstring& target)
        : path(target + L"." + toWide(newId()) + L".tmp"),
          file_(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (!file_) {
            path.clear();
            fail();
        }
    }
    ~PendingFile() {
        file_.close();
        if (!path.empty()) DeleteFileW(path.c_str());
    }
    bool finish() {
        if (!good() || !writeBlock(buffer_) || !file_.close()) fail();
        return good();
    }
    bool write(const string& bytes) {
        *this << bytes;
        return finish();
    }
    bool commit(const wstring& target, bool replace) {
        if (!good() || file_ || path.empty()) return false;
        const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
        if (!MoveFileExW(path.c_str(), target.c_str(), flags)) return false;
        path.clear();
        return true;
    }
    WorkspaceSave replaceUnchanged(const wstring& target, const string& original) {
        // Non-FeatherApi editors do not take our lock. Recheck the exact bytes
        // after preparing the new file. The workspace lock spans the entire operation.
        FileHandle file(CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file) return GetLastError() == ERROR_FILE_NOT_FOUND ? WorkspaceSave::Conflict : WorkspaceSave::Failed;
        char block[32768];
        size_t offset = 0;
        DWORD count = 0;
        do {
            if (!ReadFile(file.handle, block, sizeof(block), &count, nullptr)) return WorkspaceSave::Failed;
            if (count > original.size() - offset || std::memcmp(block, original.data() + offset, count))
                return WorkspaceSave::Conflict;
            offset += count;
        } while (count);
        if (offset != original.size()) return WorkspaceSave::Conflict;
        // MoveFileEx may refuse to replace an open destination even with FILE_SHARE_DELETE.
        file.close();
        return commit(target, true) ? WorkspaceSave::Saved : WorkspaceSave::Failed;
    }
};

bool writeBytes(const wstring& path, const string& bytes, bool replace) {
    PendingFile pending(path);
    return pending.write(bytes) && pending.commit(path, replace);
}

void readPanelSettings(const Json& settings, AppData& data) {
    if (auto width = settings.getInsensitive("SidebarWidth"))
        data.sidebarWidth = std::clamp(width->integer(320), 180, 420);
    if (auto height = settings.getInsensitive("RequestPanelHeight"))
        data.requestPanelHeight = std::max(180, height->integer(330));
    data.requestPanelHeightManual = getStoredBool(settings, "RequestPanelHeightManual", data.requestPanelHeight != 330);
}

// The deserializers accept missing legacy fields. A present but malformed
// collection would otherwise silently turn into an empty list on the next save.
bool validList(const Json& parent, const char* key, bool (*validate)(const Json&) = nullptr) {
    const auto* field = parent.getInsensitive(key);
    if (!field) return true;
    const auto* entries = field->array();
    return entries && std::all_of(entries->begin(), entries->end(), [&](const Json& item) {
        return item.object() && (!validate || validate(item));
    });
}

bool validRequestFields(const Json& request) {
    return validList(request, "QueryParams") && validList(request, "Headers") &&
           validList(request, "FormFields") && validList(request, "ResponseHeaders");
}

bool validFolder(const Json& folder) {
    return validList(folder, "Children", validFolder) && validList(folder, "Requests", [](const Json& request) {
        return validRequestFields(request) && validList(request, "Cases", validRequestFields);
    });
}

// An imported or hand-edited workspace may reuse IDs. Independent snapshots
// and discard operations require a distinct key per object of the same kind.
struct WorkspaceIds {
    using IdSet = std::unordered_set<std::string_view>;
    IdSet folders, requests, cases;

    static void track(IdSet& used, string& id) {
        if (!used.insert(id).second) {
            id = newId();
            used.insert(id);
        }
    }

    void visit(ApiFolder& folder) {
        track(folders, folder.id);
        for (const auto& request : folder.requests) {
            track(requests, request->id);
            for (const auto& item : request->cases) track(cases, item->id);
        }
        for (const auto& child : folder.children) visit(*child);
    }
};

bool parseWorkspace(const string& source, AppData& data) {
    Json root;
    const bool parsed = source.compare(0, 3, "\xef\xbb\xbf") == 0
        ? Parser(source.substr(3)).parse(root) : Parser(source).parse(root);
    if (!parsed || !root.object()) return false;
    const auto* settings = root.getInsensitive("Settings");
    const auto* folders = root.getInsensitive("Folders");
    // Legacy files can have only Settings. Unrelated JSON must not be treated as an empty workspace.
    if ((!folders && !settings) || !validList(root, "Folders", validFolder) ||
        (settings && (!settings->object() || !validList(*settings, "Environments")))) return false;
    AppData loaded;
    if (settings) {
        readPanelSettings(*settings, loaded);
        readEnvironments(*settings, loaded);
        loaded.hasLegacyEnvironments = !loaded.environmentHosts.empty();
    }
    if (folders) {
        WorkspaceIds ids;
        for (const auto& folder : *folders->array()) {
            loaded.folders.push_back(readFolder(folder));
            ids.visit(*loaded.folders.back());
        }
    }
    if (loaded.folders.empty()) {
        auto folder = std::make_unique<ApiFolder>();
        folder->id = newId();
        folder->name = "默认目录";
        loaded.folders.push_back(std::move(folder));
    }
    data = std::move(loaded);
    return true;
}

void writePanels(JsonWriter& out, const AppData& data) {
    out << "\"SidebarWidth\":" << std::to_string(data.sidebarWidth) << ",\"RequestPanelHeight\":" << std::to_string(data.requestPanelHeight)
        << ",\"RequestPanelHeightManual\":" << (data.requestPanelHeightManual ? "true" : "false");
}

bool writeWorkspace(PendingFile& out, const AppData& data, ConflictExport* copy = nullptr) {
    if (!out.good()) return false;
    out << "{\"Settings\":{";
    writePanels(out, data);
    out << "},\"Folders\":[";
    for (size_t i = 0; i < data.folders.size() && out.good(); ++i) {
        if (i) out << ',';
        writeFolder(out, *data.folders[i], copy);
    }
    out << ']';
    if (copy && copy->mode == ConflictCopyMode::Drafts) {
        out << ",\"MissingResponseCaseIds\":[";
        for (size_t i = 0; i < copy->missing.size() && out.good(); ++i) {
            if (i) out << ',';
            escape(out, copy->missing[i]);
        }
        out << ']';
    }
    out << '}';
    return out.finish();
}

template<class Function>
void visitFolders(const std::vector<std::unique_ptr<ApiFolder>>& folders, const Function& visit) {
    for (const auto& folder : folders) {
        visit(*folder);
        visitFolders(folder->children, visit);
    }
}

string layoutText(const AppData& data) {
    string text;
    JsonString out(text);
    out << '{';
    writePanels(out, data);
    out << ",\"FolderExpansion\":[";
    bool first = true;
    visitFolders(data.folders, [&](const ApiFolder& folder) {
        if (!first) out << ',';
        first = false;
        out << "{\"Id\":";
        escape(out, folder.id);
        out << ",\"Expanded\":" << (folder.expanded ? "true" : "false") << '}';
    });
    out << "]}";
    return text;
}

void loadLayout(const wstring& path, AppData& data) {
    string bytes;
    Json root;
    if (readBytes(path, bytes) != ReadResult::Ok || !Parser(bytes).parse(root) || !root.object()) return;
    readPanelSettings(root, data);
    auto folders = root.get("FolderExpansion");
    if (!folders || !folders->array()) return;
    std::map<string, bool> expanded;
    for (const auto& item : *folders->array())
        expanded.emplace(getStoredText(item, "Id"), getStoredBool(item, "Expanded", false));
    visitFolders(data.folders, [&](ApiFolder& folder) {
        auto found = expanded.find(folder.id);
        if (found != expanded.end()) folder.expanded = found->second;
    });
}

bool backupPrevious(const wstring& path, const string& previous, winFiles::BackupRotation& rotation) {
    const auto base = path + L".bak.";
    string last;
    const auto status = readBytes(base + L"1", last);
    if (status == ReadResult::Error) return false;
    // A previous attempt may already have published this exact snapshot.
    if (status == ReadResult::Ok && last == previous) return true;
    PendingFile pending(base + L"1");
    return pending.write(previous) && rotation.stage(path, pending.path);
}
} // namespace

namespace workspace_codec {
string requestText(const ApiRequest& request) {
    string text;
    JsonString out(text);
    writeRequest(out, request, false);
    return text;
}
string caseText(const ApiRequestCase& item) {
    string text;
    JsonString out(text);
    writeCase(out, item, false);
    return text;
}
// SQLite v1 stores the canonical fields produced above. Missing keys must
// fail the read instead of silently supplying legacy defaults on every open.
static bool field(const Json& obj, const char* key, string& value) {
    const auto* node = obj.get(key);
    const auto* text = node ? std::get_if<string>(&node->value) : nullptr;
    if (!text) return false;
    value = *text;
    return true;
}
static bool entries(const Json& obj, const char* key, std::vector<KeyValueEntry>& result) {
    const auto* node = obj.get(key);
    if (!node || !node->array()) return false;
    result.reserve(node->array()->size());
    for (const auto& row : *node->array()) {
        const auto* enabled = row.get("IsEnabled");
        if (!enabled || !std::holds_alternative<bool>(enabled->value)) return false;
        auto& item = result.emplace_back();
        item.enabled = enabled->boolean();
        if (!field(row, "Key", item.key) || !field(row, "Value", item.value) ||
            !field(row, "Type", item.type) || !field(row, "Description", item.description)) return false;
    }
    return true;
}
// The parsed SQLite record is temporary. Transfer its potentially large body
// directly to the shared snapshot, preserving the strict string type check.
static bool takeBody(Json& obj, RequestBody& body) {
    auto* fields = std::get_if<Json::Object>(&obj.value);
    if (!fields) return false;
    for (auto& [key, node] : *fields) {
        if (key != "BodyContent") continue;
        auto* text = std::get_if<string>(&node.value);
        if (!text) return false;
        body = std::move(*text);
        return true;
    }
    return false;
}
template<class Row>
bool readRecord(Json& obj, Row& row) {
    return field(obj, "Id", row.id) && field(obj, "Name", row.name) &&
           field(obj, "Method", row.method) && field(obj, "Url", row.url) &&
           field(obj, "BodyType", row.bodyType) && takeBody(obj, row.body) &&
           entries(obj, "QueryParams", row.query) && entries(obj, "Headers", row.headers) &&
           entries(obj, "FormFields", row.formFields) && !obj.get("Cases");
}
std::unique_ptr<ApiRequest> parseRequest(const string& text) {
    Json record;
    auto request = std::make_unique<ApiRequest>();
    if (!Parser(text).parse(record) || !readRecord(record, *request)) return {};
    return request;
}
std::unique_ptr<ApiRequestCase> parseCase(const string& text) {
    Json record;
    auto item = std::make_unique<ApiRequestCase>();
    if (!Parser(text).parse(record) || !readRecord(record, *item) ||
        !field(record, "ResponseSummary", item->responseSummary) ||
        !entries(record, "ResponseHeaders", item->responseHeaders)) return {};
    return item;
}
}

static bool parseEnvironments(const string& bytes, EnvironmentSettings& data) {
    Json root;
    if (!Parser(bytes).parse(root) || !root.object() || !root.getInsensitive("Environments") ||
        !validList(root, "Environments")) return false;
    EnvironmentSettings loaded;
    readEnvironments(root, loaded);
    data = std::move(loaded);
    return true;
}

bool saveEnvironmentSettings(const EnvironmentSettings& data, const wstring& workspace,
                             const EnvironmentSettings* previous) {
    if (workspace.empty()) return false;
    const auto path = environmentFile(workspace).wstring();
    const auto lock = lockWorkspace(path);
    if (!lock) return false;
    string bytes;
    const auto status = readBytes(path, bytes);
    if (status == ReadResult::Error) return false;
    if (previous) {
        EnvironmentSettings disk;
        if (status == ReadResult::Ok && !parseEnvironments(bytes, disk)) return false;
        if (disk.activeEnvironment != previous->activeEnvironment ||
            disk.environmentHosts != previous->environmentHosts) return false;
    }
    PendingFile out(path);
    if (!out.good()) return false;
    out << "{\"ActiveEnvironment\":";
    escape(out, data.activeEnvironment);
    out << ",\"Environments\":[";
    bool first = true;
    for (const auto& [name,host] : data.environmentHosts) {
        if (!first) out << ',';
        first = false;
        out << "{\"Name\":";
        escape(out, name);
        out << ",\"Host\":";
        escape(out, host);
        out << '}';
    }
    out << "]}";
    if (!out.finish()) return false;
    return status == ReadResult::Missing ? out.commit(path, false)
        : out.replaceUnchanged(path, bytes) == WorkspaceSave::Saved;
}

bool loadEnvironmentSettings(EnvironmentSettings& data, const wstring& workspace) {
    if (workspace.empty()) return false;
    string bytes;
    const auto status = readBytes(environmentFile(workspace).wstring(), bytes);
    if (status == ReadResult::Missing) {
        const EnvironmentSettings empty;
        return data.environmentHosts.empty() || saveEnvironmentSettings(data, workspace, &empty);
    }
    return status == ReadResult::Ok && parseEnvironments(bytes, data);
}

bool loadAppDataFromPath(const wstring& path, AppData& data) {
    string bytes;
    return readBytes(path, bytes) == ReadResult::Ok && parseWorkspace(bytes, data);
}

static bool ensureMigrated(const AppData& data, const wstring& filePath) {
    if (!data.hasLegacyEnvironments) return true;
    // A corrupt or unreadable sidecar is not evidence that migration succeeded.
    EnvironmentSettings environments = data;
    return loadEnvironmentSettings(environments, filePath);
}

bool saveAppDataToPath(const AppData& data, const wstring& filePath) {
    if (!winFiles::ensureParentDirectory(filePath) || !ensureMigrated(data, filePath)) return false;
    PendingFile pending(filePath);
    return writeWorkspace(pending, data) && pending.commit(filePath, true);
}

WorkspaceLoad WorkspaceStore::load(AppData& data) {
    string bytes;
    const auto result = readBytes(path_, bytes);
    state_ = WorkspaceLoad::Unreadable;
    revision_.reset();
    previousLayout_.clear();
    if (result == ReadResult::Error) return state_;
    if (result == ReadResult::Missing) {
        data = AppData{};
        auto folder = std::make_unique<ApiFolder>();
        folder->id = newId();
        folder->name = "默认目录";
        data.folders.push_back(std::move(folder));
        state_ = WorkspaceLoad::Missing;
    } else {
        revision_ = std::hash<string>{}(bytes);
        if (!parseWorkspace(bytes, data)) {
            // A retry of the same damaged workspace does not create another copy.
            string copy;
            if (corruptCopy_.empty() || readBytes(corruptCopy_, copy) != ReadResult::Ok || copy != bytes) {
                corruptCopy_ = path_ + L".corrupt-" + toWide(newId());
                if (!writeBytes(corruptCopy_, bytes, false)) return state_ = WorkspaceLoad::CorruptUnbacked;
            }
            return state_ = WorkspaceLoad::Corrupt;
        }
        state_ = WorkspaceLoad::Loaded;
    }
    loadLayout(path_ + L".layout.json", data);
    previousLayout_ = layoutText(data);
    return state_;
}

void WorkspaceStore::attachLayout(AppData& data) {
    state_ = WorkspaceLoad::Loaded;
    revision_.reset();
    loadLayout(path_ + L".layout.json", data);
    previousLayout_ = layoutText(data);
}

bool WorkspaceStore::publishMigration(const wstring& temporary, const wstring& destination,
                                      const AppData& data) const {
    if (state_ != WorkspaceLoad::Missing && state_ != WorkspaceLoad::Loaded) return false;
    const auto lock = lockWorkspace(path_);
    if (!lock) return false;
    string current;
    const auto status = readBytes(path_, current);
    if (status == ReadResult::Error || (status == ReadResult::Ok) != revision_.has_value() ||
        (revision_ && *revision_ != std::hash<string>{}(current))) return false;
    if (!ensureMigrated(data, path_)) return false;
    // Publish only a complete, closed database. Never overwrite a winner of
    // a concurrent first launch, or alter the old JSON and its backups.
    return MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
}

bool WorkspaceStore::saveLayout(const AppData& data) {
    if (state_ != WorkspaceLoad::Loaded && state_ != WorkspaceLoad::Missing) return false;
    auto layout = layoutText(data);
    if (layout == previousLayout_) return true;
    if (!winFiles::ensureParentDirectory(path_) || !writeBytes(path_ + L".layout.json", layout, true)) return false;
    previousLayout_ = std::move(layout);
    return true;
}

WorkspaceSave WorkspaceStore::save(const AppData& data) {
    if (state_ != WorkspaceLoad::Loaded && state_ != WorkspaceLoad::Missing) return WorkspaceSave::Protected;
    const auto lock = lockWorkspace(path_);
    if (!lock) return WorkspaceSave::Failed;
    string current;
    const auto status = readBytes(path_, current);
    if (status == ReadResult::Error) return WorkspaceSave::Failed;
    if ((status == ReadResult::Ok) != revision_.has_value() ||
        (revision_ && *revision_ != std::hash<string>{}(current))) return WorkspaceSave::Conflict;
    if (!ensureMigrated(data, path_)) return WorkspaceSave::Failed;

    PendingFile pending(path_);
    if (!writeWorkspace(pending, data)) return WorkspaceSave::Failed;
    size_t nextRevision;
    bool changed;
    {
        string next;
        if (readBytes(pending.path, next) != ReadResult::Ok) return WorkspaceSave::Failed;
        nextRevision = std::hash<string>{}(next);
        changed = !revision_ || next != current;
    }
    if (changed) {
        if (revision_) {
            winFiles::BackupRotation rotation;
            if (!backupPrevious(path_, current, rotation)) return WorkspaceSave::BackupFailed;
            const auto saved = pending.replaceUnchanged(path_, current);
            if (saved != WorkspaceSave::Saved) return saved;
            rotation.commit();
        } else if (!pending.commit(path_, false)) {
            return GetLastError() == ERROR_ALREADY_EXISTS ? WorkspaceSave::Conflict : WorkspaceSave::Failed;
        }
        revision_ = nextRevision;
        state_ = WorkspaceLoad::Loaded;
    }
    saveLayout(data);
    return WorkspaceSave::Saved;
}

bool WorkspaceStore::restoreBackup() {
    if (state_ != WorkspaceLoad::Corrupt) return false;
    const auto lock = lockWorkspace(path_);
    if (!lock) return false;
    string current, copy;
    if (readBytes(path_, current) != ReadResult::Ok || std::hash<string>{}(current) != revision_ ||
        readBytes(corruptCopy_, copy) != ReadResult::Ok || copy != current) return false;
    for (int i = 1; i <= 3; ++i) {
        string bytes;
        AppData restored;
        if (readBytes(path_ + L".bak." + std::to_wstring(i), bytes) != ReadResult::Ok ||
            !parseWorkspace(bytes, restored)) continue;
        PendingFile pending(path_);
        if (!pending.write(bytes) || pending.replaceUnchanged(path_, current) != WorkspaceSave::Saved) return false;
        state_ = WorkspaceLoad::Unreadable; // Require a fresh load after restoring.
        return true;
    }
    return false;
}

ConflictCopyResult WorkspaceStore::exportConflictCopy(const AppData& data, ConflictCopyMode mode) const {
    if (state_ != WorkspaceLoad::Loaded && state_ != WorkspaceLoad::Missing) return {};
    auto target = path_ + (mode == ConflictCopyMode::Drafts ? L".drafts-" : L".conflict-") + toWide(newId()) + L".json";
    PendingFile pending(target);
    ConflictExport copy{mode, {}};
    if (!writeWorkspace(pending, data, &copy)) {
        if (mode == ConflictCopyMode::Complete) return {{}, std::move(copy.missing)};
        return {};
    }
    if (!pending.commit(target, false)) return {};
    return {std::move(target), std::move(copy.missing)};
}

wstring WorkspaceStore::saveConflictCopy(const AppData& data) const {
    return exportConflictCopy(data, ConflictCopyMode::Complete).path;
}
