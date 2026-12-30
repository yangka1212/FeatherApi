#include <winsock2.h>
#include "ui/ui_helpers.h"
#include "domain/interaction_state.h"
#include "application/openapi_import.h"
#include "application/request_operations.h"
#include "application/url_query.h"
#include "infrastructure/http_client.h"
#include "json/json.h"
#include "platform/encoding.h"
#include "platform/files.h"
#include "platform/identity.h"
#include "infrastructure/storage.h"
#include <objbase.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>
#include <chrono>


namespace {
int failures=0;
void check(bool condition,const char* name) {
    if(condition)std::cout<<"PASS  "<<name<<"\n";
    else { std::cout<<"FAIL  "<<name<<"\n";++failures; }
}

std::string fileBytes(const std::filesystem::path& path) {
    std::ifstream input(path,std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),{});
}

void testStorageEncoding(const std::filesystem::path& root) {
    const auto path = root / L"编码.json";
    const auto copy = root / L"编码副本.json";
    const auto id = newId();
    check(id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos,
          "IDs remain 32 lowercase hex digits");
    AppData data;
    auto folder = std::make_unique<ApiFolder>();
    folder->id = id;
    const std::string name = std::string(32768, 'a') + "\"\\\b\f\n\r\t" +
        std::string("\0\x0b\x1f", 3) + std::string(1024 * 1024 + 1, 'b') + "中文";
    folder->name = name;
    data.folders.push_back(std::move(folder));
    AppData loaded;
    check(saveAppDataToPath(data, path.wstring()) &&
          fileBytes(path).find(R"(\"\\\b\f\n\r\t\u0000\u000b\u001f)") != std::string::npos &&
          loadAppDataFromPath(path.wstring(), loaded) && loaded.folders.size() == 1 &&
          loaded.folders.front()->name == name, "JSON escapes and UTF-8 survive buffered and direct writes");
    std::filesystem::copy_file(path, copy);
    check(winFiles::sameContents(path.wstring(), copy.wstring()), "multi-block file comparison matches");
    std::ofstream(copy, std::ios::binary | std::ios::app) << 'x';
    check(!winFiles::sameContents(path.wstring(), copy.wstring()), "file comparison detects a trailing byte");
    std::ofstream(path) << R"({"Settings":{"SidebarWidth":2.955e2,"RequestPanelHeight":1e999},"Folders":[]})";
    check(loadAppDataFromPath(path.wstring(), loaded) && loaded.sidebarWidth == 295 &&
          loaded.requestPanelHeight == 330, "panel dimensions truncate fractions and reject overflow");
}

void testResponseMatches() {
    ResponseMatches matches;
    const auto& hits = matches.positions;
    matches.setText(L"中文 Foo foo");
    matches.search(L"FOO");
    check(hits.size() == 2 && hits.front() == 3 && hits.back() == 7,
          "response matching is Unicode-positioned and case-insensitive");
    matches.search(L"");
    check(hits.empty(), "empty query resets matches");
    matches.search(L"z");
    check(hits.empty(), "missing query returns no matches");

    const size_t length = 128 * 1024 + 3;
    matches.setText(std::wstring(length, L'A') + L"\r尾");
    matches.search(L"a");
    check(hits.size() == length && hits.front() == 0 && hits.back() == length - 1 &&
          hits.indexOf(512) == 512 && hits.indexOf(length) == std::wstring::npos &&
          hits.indexOf(std::wstring::npos) == std::wstring::npos && hits.allocatedBytes() < length / 4,
          "dense search keeps all positions in a compact index, including the final partial block");
    std::vector<size_t> visible;
    hits.appendRange(65534, 65537, visible);
    check(visible == std::vector<size_t>({65534,65535,65536,65537}),
          "dense viewport includes both edges across block and 64K boundaries");
    matches.search(L"\r尾");
    visible.clear();
    hits.appendRange(length - 1, length, visible);
    check(visible == std::vector<size_t>({length}) && hits.indexOf(length) == 0 &&
          hits.indexOf(0) == std::wstring::npos && hits.allocatedBytes() == sizeof(uint32_t),
          "sparse search keeps Rich Edit paragraph offsets and releases the old bitmap");
    matches.search(L"none");
    check(hits.empty() && hits.allocatedBytes() == 0, "an unmatched query releases all position storage");

    // Leading, internal and trailing empty blocks share counts with their neighbors.
    const std::wstring text = std::wstring(513,L'.') + std::wstring(1025,L'x') +
                              std::wstring(1536,L'.') + std::wstring(513,L'x') + std::wstring(1024,L'.');
    matches.setText(text);
    matches.search(L"Xx");
    std::vector<size_t> expected;
    for (size_t pos = text.find(L"xx"); pos != std::wstring::npos; pos = text.find(L"xx", pos + 2))
        expected.push_back(pos);
    bool navigate = hits.size() == expected.size();
    for (size_t i = 0; navigate && i < expected.size(); ++i)
        navigate = hits[i] == expected[i] && hits.indexOf(expected[i]) == i &&
                   hits.indexOf(expected[i] + 1) == std::wstring::npos;
    visible.clear();
    hits.appendRange(0, std::wstring::npos, visible);
    check(navigate && visible == expected,
          "dense multi-character navigation and highlights preserve non-overlap across empty blocks");
    matches.setText(L"");
    check(hits.empty() && hits.allocatedBytes() == 0, "replacing the response releases dense search storage");
}

void testCompactResponses(const std::filesystem::path& root) {
    const auto path = root / L"responses.json";
    const std::string text = "中文" + std::string(64 * 1024, 'x') + "\"\\\n\r\t\b\f" + std::string("\0\1", 2);
    const std::string formatted = "formatted\r\n" + text;
    const ResponseBody raw(text, text);
    check(!raw.hasFormatting() && &raw.raw() == &raw.formatted(), "equal response views share one string");
    ApiRequestCase item;
    item.responseBody = raw;
    const auto baseline = CaseContent::from(item);
    item.responseBody = ResponseBody(text, formatted);
    check(!baseline.matches(item) && &baseline.responseBody.raw() == &raw.raw(),
          "a new formatted view cannot change the shared baseline");
    baseline.apply(item);
    check(baseline.matches(item) && item.responseBody.formatted() == text,
          "discard restores the previous immutable response");

    AppData data;
    auto folder = std::make_unique<ApiFolder>();
    folder->id = "folder";
    auto request = std::make_unique<ApiRequest>();
    request->id = "request";
    item.id = "case";
    request->cases.push_back(std::make_unique<ApiRequestCase>(item));
    folder->requests.push_back(std::move(request));
    data.folders.push_back(std::move(folder));
    check(saveAppDataToPath(data, path.wstring()) && std::filesystem::file_size(path) < text.size() + 1024 &&
          fileBytes(path).find("ResponsePrettyBody") == std::string::npos,
          "raw-only response is serialized once, including escaped controls");
    AppData reloaded;
    check(loadAppDataFromPath(path.wstring(), reloaded) && WorkspaceContent::from(data).matches(reloaded),
          "compact response round-trips without changing either view");
    data.folders[0]->requests[0]->cases[0]->responseBody = ResponseBody(text, formatted);
    check(saveAppDataToPath(data, path.wstring()) && loadAppDataFromPath(path.wstring(), reloaded) &&
          WorkspaceContent::from(data).matches(reloaded), "distinct formatted content round-trips byte for byte");
    std::ofstream(path, std::ios::binary) << R"({"Folders":[{"Id":"f","Requests":[
        {"Id":"r","Cases":[{"Id":"c","ResponseRawBody":"old","ResponsePrettyBody":"old"}]},
        {"Id":"r","Name":"duplicate","Cases":[{"Id":"c","ResponsePrettyBody":"pretty only"}]}]},
        {"Id":"f"}]})";
    if (!loadAppDataFromPath(path.wstring(), reloaded)) {
        check(false, "read legacy duplicate fixture");
        return;
    }
    const auto& requests = reloaded.folders[0]->requests;
    const auto& first = *requests[0]->cases[0];
    const auto& second = *requests[1]->cases[0];
    check(first.responseBody.formatted() == "old" && !first.responseBody.hasFormatting() &&
          second.responseBody.raw().empty() && second.responseBody.formatted() == "pretty only",
          "legacy duplicated and formatted-only response fields load correctly");
    check(first.id == "c" && first.id != second.id && requests[0]->id == "r" && requests[1]->id != "r" &&
          reloaded.folders[1]->id != "f" && WorkspaceContent::from(reloaded).matches(reloaded),
          "duplicate legacy IDs do not alias another request, case or folder baseline");
}

void testLargeWorkspace() {
    AppData data;
    data.folders.push_back(std::make_unique<ApiFolder>());
    auto& folder = *data.folders.front();
    folder.id = "top";
    for (int i = 0; i < 10000; ++i) {
        auto request = std::make_unique<ApiRequest>();
        request->id = std::to_string(i);
        request->url = "/items/" + request->id;
        folder.requests.push_back(std::move(request));
    }
    const auto saved = WorkspaceContent::from(data);
    folder.expanded = true;
    check(saved.matches(data), "10k request workspace ignores layout-only changes");
    folder.requests.back()->headers.push_back({false, "key", "value", "string", "description"});
    check(!saved.matches(data), "last unopened request edit is detected without a second snapshot");
    folder.requests.back()->headers.clear();
    std::swap(folder.requests.front(), folder.requests.back());
    check(!saved.matches(data), "request order remains part of the saved baseline");
    std::swap(folder.requests.front(), folder.requests.back());
    data.folders.push_back(std::make_unique<ApiFolder>());
    check(!saved.matches(data), "trailing folders are detected");
    data.folders.pop_back();
    check(saved.matches(data), "reverting changes restores the clean baseline");
    folder.requests.pop_back();
    check(!saved.matches(data), "removed requests are detected");
}

void testWorkspaceWrites(const std::filesystem::path& root) {
    const auto path=root/L"writers.json";
    WorkspaceStore writer(path.wstring()),other(path.wstring());
    AppData data,draft;
    check(writer.load(data)==WorkspaceLoad::Missing&&other.load(draft)==WorkspaceLoad::Missing,
          "two first launches both see a missing workspace");
    auto folder=std::make_unique<ApiFolder>();
    folder->id="folder";folder->name="first";
    folder->requests.push_back(std::make_unique<ApiRequest>());
    folder->requests.front()->id="request";
    data.folders.clear();data.folders.push_back(std::move(folder));
    check(writer.save(data)==WorkspaceSave::Saved,"first launch creates the workspace");
    const auto first=fileBytes(path);
    check(!first.empty()&&other.save(draft)==WorkspaceSave::Conflict&&fileBytes(path)==first,
          "a second first launch cannot overwrite the new workspace");

    const bool loaded=other.load(draft)==WorkspaceLoad::Loaded&&draft.folders.size()==1;
    check(loaded,"the second instance can reload the newly created workspace");
    if(!loaded)return;
    draft.folders.front()->name="stale";
    data.folders.front()->name="second";
    check(writer.save(data)==WorkspaceSave::Saved,"the original writer can advance its saved version");
    const auto second=fileBytes(path);
    check(second!=first&&other.save(draft)==WorkspaceSave::Conflict&&fileBytes(path)==second,
          "saving stale edits preserves the other instance's changes");
    const auto copyPath=other.saveConflictCopy(draft);
    AppData copy;
    check(!copyPath.empty()&&loadAppDataFromPath(copyPath,copy)&&copy.folders.front()->name=="stale"&&
          fileBytes(path)==second,"a conflict copy captures the draft without changing the newer workspace");
    {
        const auto guard=path.wstring()+L".lock";
        const auto lock=CreateFileW(guard.c_str(),GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,FILE_FLAG_DELETE_ON_CLOSE,nullptr);
        check(lock!=INVALID_HANDLE_VALUE&&writer.save(data)==WorkspaceSave::Failed&&fileBytes(path)==second,
              "a competing writer cannot enter the revision check and replace sequence");
        if(lock!=INVALID_HANDLE_VALUE)CloseHandle(lock);
    }

    HANDLE locked=CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    check(locked!=INVALID_HANDLE_VALUE,"workspace can be locked against reads");
    if(locked!=INVALID_HANDLE_VALUE){
        WorkspaceStore blocked(path.wstring());
        AppData empty;
        check(blocked.load(empty)==WorkspaceLoad::Unreadable,"a sharing violation is not a first launch");
        CloseHandle(locked);
        check(blocked.save(empty)==WorkspaceSave::Protected&&!blocked.restoreBackup()&&fileBytes(path)==second,
              "releasing the read lock does not authorize saving or restoring an unreadable workspace");
    }

    data.sidebarWidth=284;data.requestPanelHeight=390;data.requestPanelHeightManual=true;
    data.folders.front()->expanded=true;data.folders.front()->name="unsaved";
    check(writer.saveLayout(data)&&std::filesystem::exists(path.wstring()+L".layout.json")&&fileBytes(path)==second,
          "layout changes leave the workspace byte-for-byte intact");
    WorkspaceStore reopened(path.wstring());
    AppData layout;
    check(reopened.load(layout)==WorkspaceLoad::Loaded&&layout.sidebarWidth==284&&
          layout.requestPanelHeight==390&&layout.requestPanelHeightManual&&layout.folders.size()==1&&
          layout.folders.front()->expanded&&layout.folders.front()->name=="second",
          "reopening applies layout and folder expansion without committing a draft");

    const auto backup=path.wstring()+L".bak.1";
    locked=CreateFileW(backup.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    check(locked!=INVALID_HANDLE_VALUE,"the latest backup can be locked against replacement");
    if(locked!=INVALID_HANDLE_VALUE){
        const auto result=writer.save(data);
        CloseHandle(locked);
        check(result==WorkspaceSave::BackupFailed&&fileBytes(path)==second&&fileBytes(backup)==first,
              "a failed backup leaves both the workspace and its latest backup intact");
        check(writer.save(data)==WorkspaceSave::Saved&&fileBytes(backup)==second,
              "the same writer can retry after the backup lock is released");
    }
}

void testWorkspaceRecovery(const std::filesystem::path& root) {
    const auto path=root/L"recovery.json";
    const auto backup=[&](int index){return std::filesystem::path(path.wstring()+L".bak."+std::to_wstring(index));};
    WorkspaceStore writer(path.wstring());
    AppData data;
    check(writer.load(data)==WorkspaceLoad::Missing,"backup rotation starts with a new workspace");
    data.folders.clear();data.folders.push_back(std::make_unique<ApiFolder>());
    data.folders.front()->id="history";
    std::vector<std::string> versions;
    for(int version=1;version<=5;++version){
        data.folders.front()->name="version "+std::to_string(version);
        if(writer.save(data)!=WorkspaceSave::Saved){check(false,"writing five successive versions");return;}
        versions.push_back(fileBytes(path));
    }
    check(fileBytes(backup(1))==versions[3]&&fileBytes(backup(2))==versions[2]&&
          fileBytes(backup(3))==versions[1]&&!std::filesystem::exists(backup(4)),
          "rotation keeps only the three previous versions in newest-first order");
    check(!writer.restoreBackup()&&fileBytes(path)==versions[4],"a healthy workspace rejects recovery");

    const auto held=CreateFileW(backup(1).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    check(held!=INVALID_HANDLE_VALUE,"hold the latest JSON backup against renaming");
    if(held!=INVALID_HANDLE_VALUE){
        data.folders.front()->name="blocked";
        const auto result=writer.save(data);
        CloseHandle(held);
        check(result==WorkspaceSave::BackupFailed && fileBytes(path)==versions[4] &&
              fileBytes(backup(1))==versions[3] && fileBytes(backup(2))==versions[2] && fileBytes(backup(3))==versions[1],
              "a blocked JSON rotation preserves all three backups and the current document");
    }

    // Allow the final version check, but deny the rename over the main file.
    const auto document=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    check(document!=INVALID_HANDLE_VALUE,"hold the JSON document against replacement");
    if(document!=INVALID_HANDLE_VALUE){
        data.folders.front()->name="failed replacement";
        const auto result=writer.save(data);
        CloseHandle(document);
        check(result==WorkspaceSave::Failed && fileBytes(path)==versions[4] &&
              fileBytes(backup(1))==versions[3] && fileBytes(backup(2))==versions[2] && fileBytes(backup(3))==versions[1],
              "a failed JSON replacement rolls back the staged rotation");
    }

    const std::string corrupt="{bad json\r\n";
    std::ofstream(path,std::ios::binary)<<corrupt;
    std::ofstream(backup(1),std::ios::binary)<<R"({"Folders":[{"Requests":{"unreadable":1}}]})";
    WorkspaceStore recovery(path.wstring());
    AppData recovered;
    check(recovery.load(recovered)==WorkspaceLoad::Corrupt&&recovery.save(recovered)==WorkspaceSave::Protected&&
          fileBytes(path)==corrupt,"corrupt workspaces reject ordinary saves");
    std::vector<std::filesystem::path> copies;
    for(const auto& entry:std::filesystem::directory_iterator(root))
        if(entry.path().filename().wstring().find(L"recovery.json.corrupt-")==0)copies.push_back(entry.path());
    check(copies.size()==1&&fileBytes(copies.front())==corrupt,"corruption creates one byte-exact diagnostic copy");
    WorkspaceStore concurrent(path.wstring());
    AppData other;
    check(concurrent.load(other)==WorkspaceLoad::Corrupt,"another instance observes the same damage");
    check(recovery.restoreBackup()&&recovery.load(recovered)==WorkspaceLoad::Loaded&&recovered.folders.size()==1&&
          recovered.folders.front()->name=="version 3"&&fileBytes(path)==versions[2],
          "recovery skips a broken newest backup and restores the next valid version");
    check(!concurrent.restoreBackup()&&fileBytes(path)==versions[2],
          "a stale recovery cannot replace a workspace already repaired elsewhere");
    const auto removed=root/L"removed.json";
    std::ofstream(removed,std::ios::binary)<<versions[2];
    WorkspaceStore deleted(removed.wstring());
    check(deleted.load(other)==WorkspaceLoad::Loaded&&std::filesystem::remove(removed)&&
          deleted.save(other)==WorkspaceSave::Conflict&&!std::filesystem::exists(removed),
          "external removal is not mistaken for permission to re-create the workspace");
}

void testRepeatedQueryEdits() {
    const KeyValueEntry a{true, "tag", "a", "string", "first"};
    const KeyValueEntry b{true, "tag", "b", "number", "second"};
    const KeyValueEntry c{true, "tag", "c", "file", "third"};
    const KeyValueEntry other{true, "Tag", "a", "string", "different key"};
    const KeyValueEntry disabled{false, "tag", "b", "file", "disabled"};
    const KeyValueEntry added{true, "tag", "new", "", ""};
    ApiRequest request;
    request.query = {a, b};
    updateRequestUrl(request, "/items?tag=b&tag=a");
    check(sameEntries(request.query, {b, a}), "swapping repeated keys moves type and description with each value");

    request.query = {a, b};
    updateRequestUrl(request, "/items?tag=b");
    check(sameEntries(request.query, {b}), "deleting the first occurrence keeps the surviving row's metadata");

    request.query = {a, b};
    updateRequestUrl(request, "/items?tag=new&tag=a&tag=b");
    check(sameEntries(request.query, {added, a, b}), "prepending a duplicate does not steal later exact matches");
    request.query = {a, b};
    updateRequestUrl(request, "/items?tag=a&tag=new&tag=b");
    check(sameEntries(request.query, {a, added, b}), "inserting between duplicates leaves the new row unannotated");

    request.query = {a, disabled, b, other, c};
    updateRequestUrl(request, "/items?tag=edited&Tag=a&t%61g=%63&tag=%61#part");
    check(request.url == "/items#part" &&
          sameEntries(request.query, {{true, "tag", "edited", "number", "second"}, disabled, other, c, a}),
          "decoded exact matches precede edited rows and exclude disabled and differently cased keys");

    const KeyValueEntry anotherA{true, "tag", "a", "number", "another a"};
    request.query = {a, anotherA, b};
    updateRequestUrl(request, "/items?tag=b&tag=a&tag=a");
    check(sameEntries(request.query, {b, a, anotherA}), "identical key-value pairs keep their original relative order");
}

void testOpenApiParameterOverrides() {
    OpenApiImportPlan plan;
    std::wstring error;
    const auto document=R"({
        "openapi":"3.0.1",
        "components":{"parameters":{
            "Page":{"in":"query","name":"page","example":"first","description":"shared"},
            "Header":{"in":"header","name":"page","example":"new"}
        }},
        "paths":{"/items":{
            "parameters":[
                {"$ref":"#/components/parameters/Page"},
                {"in":"query","name":"sort","example":"desc"},
                {"in":"header","name":"Page","example":"old","description":"shared"}
            ],
            "get":{"parameters":[
                {"in":"query","name":"Page","example":"case-sensitive"},
                {"in":"QUERY","name":"page","schema":{"type":"integer","default":2,"description":"local"}},
                {"$ref":"#/components/parameters/Header"}
            ]},
            "post":{}
        }}
    })";
    check(prepareOpenApiImport(document,plan,error)&&plan.requests.size()==2,
          "OpenAPI imports both operations sharing path parameters");
    if(plan.requests.size()!=2)return;
    const auto& get=plan.requests[0];
    const auto& post=plan.requests[1];
    check(sameEntries(get.query,{{true,"page","2","number","local"},{true,"sort","desc","string",""},
                                 {true,"Page","case-sensitive","string",""}}),
          "operation query replaces inherited metadata in place and preserves distinct casing");
    check(sameEntries(get.headers,{{true,"page","new","string",""}}),
          "referenced headers override by case-insensitive name independently of query parameters");
    check(sameEntries(post.query,{{true,"page","first","string","shared"},{true,"sort","desc","string",""}})&&
          sameEntries(post.headers,{{true,"Page","old","string","shared"}}),
          "other operations still inherit the original path parameters");
    ApiFolder imported;
    const auto applied=applyOpenApiImport(imported,plan,false);
    check(applied.added==2 && imported.requests.size()==2 &&
          buildRequestUrl({"GET",imported.requests[0]->url,imported.requests[0]->query})==
              "/items?page=2&sort=desc&Page=case-sensitive",
          "the imported request URL contains only the effective value for each query name");

    const auto swagger=R"({"swagger":"2.0","paths":{"/search":{
        "parameters":[{"in":"query","name":"q","type":"integer","default":7}],
        "post":{"parameters":[{"in":"query","name":"q","type":"string"},{"in":"body","name":"q"}]}
    }}})";
    check(prepareOpenApiImport(swagger,plan,error)&&plan.requests.size()==1&&
          sameEntries(plan.requests[0].query,{{true,"q","","string",""}})&&plan.requests[0].bodyType=="JSON",
          "Swagger overrides clear inherited defaults and preserve a body with the same name");
}

void testLargeSchemaImports() {
    constexpr size_t count=512;
    std::string schemas,paths;
    for(size_t i=0;i<count;++i){
        if(i){schemas+=',';paths+=',';}
        const auto id=std::to_string(i);
        schemas+="\"N/"+id+"~\":{\"type\":\"integer\",\"default\":"+id+",\"example\":"+id+"}";
        const auto ref="N~1"+std::to_string(count-1-i)+"~0";
        paths+="\"/p"+id+R"(":{"get":{"parameters":[{"in":"query","name":"n","schema":{"$ref":"#/components/schemas/)"+
               ref+R"("}}]}})";
    }
    OpenApiImportPlan plan;
    std::wstring error;
    const auto document=R"({"openapi":"3.0.3","components":{"schemas":{)"+schemas+R"(}},"paths":{)"+paths+"}}";
    bool ordered=prepareOpenApiImport(document,plan,error)&&plan.requests.size()==count;
    for(size_t i=0;ordered&&i<count;++i){
        const auto& item=plan.requests[i];
        ordered=item.url=="/p"+std::to_string(i)&&item.query.size()==1&&
                item.query.front().value==std::to_string(count-1-i);
    }
    check(ordered,"large schema lookups honor escaped pointers without reordering paths");
    const auto swagger=R"({"swagger":"2.0","definitions":{)"+schemas+R"(},"paths":{"/item":{"post":{
      "parameters":[{"in":"body","name":"item","schema":{"$ref":"#/definitions/N~1511~0"}}]
    }}}})";
    check(prepareOpenApiImport(swagger,plan,error)&&plan.requests.size()==1&&plan.requests.front().body=="511",
          "Swagger resolves escaped names in a large definitions object");
}

void testLargeOpenApiPathImports() {
    constexpr size_t count=512;
    std::string aliases,paths,parameters;
    for(size_t i=0;i<count;++i){
        if(i){aliases+=',';paths+=',';parameters+=',';}
        const auto id=std::to_string(i);
        const auto reverse=std::to_string(count-1-i);
        aliases+="\"/alias"+id+R"(":{"$ref":"#/paths/~1base~1)"+reverse+R"(~0"})";
        paths+="\"/base/"+id+R"(~":{"get":{"parameters":[{"$ref":"#/components/parameters/P~1)"+id+R"(~0"}]}})";
        parameters+="\"P/"+id+R"(~":{"name":"page","in":"query","example":)"+id+"}";
    }
    const auto document=R"({"openapi":"3.0.3","components":{"parameters":{)"+parameters+
        R"(}},"paths":{)"+aliases+","+paths+R"(,"/missing":{"$ref":"#/paths/~1absent"}}})";
    OpenApiImportPlan plan;
    std::wstring error;
    bool ordered=prepareOpenApiImport(document,plan,error)&&plan.requests.size()==2*count&&plan.skippedOperations==1;
    for(size_t i=0;ordered&&i<count;++i){
        const auto& alias=plan.requests[i];
        const auto& base=plan.requests[count+i];
        ordered=alias.url=="/alias"+std::to_string(i)&&alias.query.size()==1&&
                alias.query[0].value==std::to_string(count-1-i)&&
                base.url=="/base/"+std::to_string(i)+"~"&&base.query.size()==1&&base.query[0].value==std::to_string(i);
    }
    check(ordered,"large paths and parameters resolve escaped references in document order and report missing targets");
}

void testOpenApiPathRefSiblings() {
    const auto document=R"({
        "openapi":"3.0.3",
        "paths":{
            "/v~":{"delete":{}},
            "/v~0":{
                "servers":[{"url":"/base"}],
                "parameters":[{"name":"n","in":"query","example":1},{"name":"lang","in":"query","example":"en"}],
                "get":{"summary":"original"}
            },
            "/alias":{
                "$ref":"#/paths/~1v~00",
                "parameters":[{"name":"n","in":"query","example":2}],
                "post":{"servers":[{"url":"/post"}]}
            },
            "/child":{
                "$ref":"#/paths/~1alias",
                "servers":[{"url":"/child-base"}],
                "get":{"summary":"replacement","parameters":[{"name":"n","in":"query","example":3}]},
                "patch":{}
            },
            "/partial":{"$ref":"#/paths/~1missing","put":{}},
            "/loop":{"$ref":"#/paths/~1loop","head":{}}
        }
    })";
    OpenApiImportPlan plan;
    std::wstring error;
    if(!prepareOpenApiImport(document,plan,error,"https://api.test/spec.json")||plan.requests.size()!=9){
        check(false,"path references preserve independent methods from every layer");
        return;
    }
    const auto& alias=plan.requests[2];
    check(alias.method=="GET"&&alias.name=="original"&&alias.url=="https://api.test/base/alias"&&
          sameEntries(alias.query,{{true,"n","2","string",""},{true,"lang","en","string",""}})&&
          plan.requests[3].method=="POST"&&plan.requests[3].url=="https://api.test/post/alias",
          "a literal ~0 in a path resolves once and the alias keeps both inherited and local operations");
    const auto& child=plan.requests[4];
    check(child.method=="GET"&&child.name=="replacement"&&child.url=="https://api.test/child-base/child"&&
          sameEntries(child.query,{{true,"n","3","string",""},{true,"lang","en","string",""}})&&
          plan.requests[5].method=="POST"&&plan.requests[5].url=="https://api.test/post/child"&&
          plan.requests[6].method=="PATCH"&&sameEntries(plan.requests[6].query,alias.query),
          "nested aliases replace a method once and inherit parameters and server overrides by scope");
    check(plan.skippedOperations==2&&plan.requests[7].method=="PUT"&&plan.requests[8].method=="HEAD",
          "missing and cyclic references each count once without discarding their local methods");
}

void testOpenApiServersAndEmptyMedia() {
    const auto document=R"({
        "openapi":"3.0.3","servers":[{"url":"https://api.test/v1"}],
        "paths":{
            "/items":{
                "servers":[{"url":"//path.test/v2/"}],
                "get":{"servers":[]},
                "patch":{
                    "summary":"Edit item",
                    "servers":[{"url":"/patch/"},{"url":"https://unused.test"}],
                    "requestBody":{"content":{"application/merge-patch+json":{}}}
                }
            },
            "/new":{"servers":[],"post":{"requestBody":{"content":{"application/json":{}}}}},
            "/other":{"post":{"requestBody":{"content":{"*/*":{}}}}}
        }
    })";
    OpenApiImportPlan plan;
    std::wstring error;
    check(prepareOpenApiImport(document,plan,error,"https://docs.test:8443/spec/openapi.json")&&plan.requests.size()==4,
          "OpenAPI imports operations with local server lists");
    if(plan.requests.size()!=4)return;
    const auto& patch=plan.requests[1];
    check(plan.requests[0].url=="https://path.test/v2/items"&&patch.url=="https://docs.test:8443/patch/items"&&
          plan.requests[2].url=="https://api.test/v1/new"&&plan.requests[3].url=="https://api.test/v1/other",
          "operation and path servers override the document and resolve relative URLs against its source");
    check(patch.bodyType=="JSON"&&patch.body.empty()&&
          sameEntries(patch.headers,{{true,"Content-Type","application/merge-patch+json","string",""}})&&
          plan.requests[2].bodyType=="JSON"&&plan.requests[2].body.empty()&&plan.requests[3].bodyType=="None",
          "explicit JSON media retain the editor and subtype without inventing a sample for empty media");

    ApiFolder target;
    auto existing=std::make_unique<ApiRequest>();
    existing->id="existing";existing->method="PATCH";existing->url="https://docs.test:8443/patch/items";
    existing->name="local";
    target.requests.push_back(std::move(existing));
    const auto preview=previewOpenApiImport(target,plan);
    check(preview.skipped==1&&preview.added==3&&target.requests.size()==1&&target.requests[0]->name=="local",
          "preview detects a conflict on the operation server without changing the target");
    const auto applied=applyOpenApiImport(target,plan,true);
    check(applied.overwritten==1&&applied.added==3&&target.requests.size()==4&&
          target.requests[0]->id=="existing"&&patch.matches(*target.requests[0]),
          "apply overwrites the same operation-server request and preserves its identity");

    const auto swagger="\xEF\xBB\xBF" R"({"swagger":"2.0","host":"legacy.test","basePath":"/v1",
        "paths":{"/ok":{"servers":[{"url":"/ignored"}],"get":{"servers":[{"url":"/ignored"}]}}}})";
    check(prepareOpenApiImport(swagger,plan,error)&&plan.requests.size()==1&&plan.requests[0].url=="https://legacy.test/v1/ok",
          "import tolerates a leading UTF-8 BOM and Swagger retains its host and basePath");
}

void testOpenApiPlan() {
    OpenApiImportPlan plan;
    std::wstring error;
    const auto document=R"({"openapi":"3.0.1","paths":{
        "/User":{"get":{"summary":"First","tags":[" A ","a","B"]}},
        "/user":{"GET":{"summary":"Second","tags":["A","b","C"]}}
    }})";
    check(prepareOpenApiImport(document,plan,error,"https://api.test/openapi.json"),
          "an OpenAPI plan can be prepared without a target");
    ApiFolder target;
    auto preview=previewOpenApiImport(target,plan);
    check(preview.added==3&&!preview.skipped&&target.children.empty()&&target.requests.empty(),
          "preview deduplicates within each tag and leaves the target untouched");

    auto folder=std::make_unique<ApiFolder>();folder->id="local";folder->name="a";
    for(const auto& suffix:{"/User","/User","/user"}){
        auto request=std::make_unique<ApiRequest>();request->method="get";request->name="local";
        request->url=std::string("https://api.test")+suffix;
        folder->requests.push_back(std::move(request));
    }
    target.children.push_back(std::move(folder));
    auto applied=applyOpenApiImport(target,plan,false);
    check(applied.skipped==1&&applied.added==2&&target.children.size()==3,
          "apply checks the current target when conflicts appeared after preview");
    if(target.children.size()!=3)return;
    auto& a=target.children[0]->requests;
    const auto& b=target.children[1]->requests;
    const auto& c=target.children[2]->requests;
    check(a.size()==3&&a[0]->name=="local"&&b.size()==1&&b[0]->name=="First"&&
          c.size()==1&&c[0]->name=="Second"&&target.children[1]->name=="B"&&target.children[2]->name=="C",
          "the first operation wins per tag and groups follow document order");
    if(a.size()!=3||b.empty())return;
    const auto identity=b[0]->id;
    a.erase(a.begin(),a.begin()+2);
    preview=previewOpenApiImport(target,plan);
    applied=applyOpenApiImport(target,plan,true);
    check(preview.skipped==2&&preview.added==1&&applied.overwritten==2&&applied.added==1&&
          b[0]->id==identity&&a.size()==2&&a[0]->name=="local"&&a[1]->url=="https://api.test/User",
          "the reusable plan matches existing methods case-insensitively but URLs exactly");

    std::atomic<bool> cancelled=true;
    check(!prepareOpenApiImport(document,plan,error,{},&cancelled)&&!previewOpenApiImport(target,plan).added&&
          !previewOpenApiImport(target,plan).skipped,"cancelled preparation leaves no stale operations");
    check(!prepareOpenApiImport("{",plan,error)&&!error.empty(),"malformed input reports an error during preparation");

    std::string large=R"({"openapi":"3.0.1","paths":{"/first":{"get":{}})";
    for(int i=0;i<1000;++i)large+=",\"/p"+std::to_string(i)+"\":{\"get\":{}}";
    large+=R"(,"/First":{"post":{}},"/\u0066irst":{"put":{}},"/p999":{"patch":{}}}})";
    ApiFolder many;
    OpenApiImportSummary summary;
    check(importOpenApiJson(many,large,false,summary,error)&&summary.added==1002&&many.requests.size()==1002&&
          many.requests[0]->method=="PUT"&&many.requests[1]->url=="/p0"&&
          many.requests[1000]->method=="PATCH"&&many.requests.back()->url=="/First",
          "large JSON objects retain exact key casing, original positions and last duplicate values");
}

struct LoopbackExchange {
    SOCKET listener=INVALID_SOCKET;
    unsigned short port=0;
    std::string request;
    std::string responseBody=R"({"ok":true})";
    std::string responseContentType="application/json; charset=utf-8";
    std::string responseHeaders="X-FeatherApi-Test: loopback\r\nX-Order: first\r\nX-Order: second\r\n";
    bool served=false;
    std::string status="201 Created";
    int delayMs=0;
    std::atomic<bool> received=false;
    std::thread worker;

    bool start() {
        listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);if(listener==INVALID_SOCKET)return false;
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);address.sin_port=0;
        if(bind(listener,reinterpret_cast<const sockaddr*>(&address),sizeof(address))==SOCKET_ERROR||listen(listener,1)==SOCKET_ERROR)return false;
        int length=sizeof(address);if(getsockname(listener,reinterpret_cast<sockaddr*>(&address),&length)==SOCKET_ERROR)return false;port=ntohs(address.sin_port);
        worker=std::thread([this](){
            fd_set readable;FD_ZERO(&readable);FD_SET(listener,&readable);timeval timeout{5,0};
            if(select(0,&readable,nullptr,nullptr,&timeout)<=0)return;
            SOCKET client=accept(listener,nullptr,nullptr);if(client==INVALID_SOCKET)return;
            char buffer[2048];size_t expected=std::string::npos;
            while(request.size()<64*1024){
                int count=recv(client,buffer,sizeof(buffer),0);if(count<=0)break;request.append(buffer,(size_t)count);
                auto headersEnd=request.find("\r\n\r\n");if(headersEnd!=std::string::npos){
                    if(expected==std::string::npos){expected=headersEnd+4;auto contentLength=request.find("Content-Length:");if(contentLength!=std::string::npos){contentLength+=15;while(contentLength<request.size()&&request[contentLength]==' ')++contentLength;expected+=(size_t)std::stoul(request.substr(contentLength));}}
                    if(request.size()>=expected)break;
                }
            }
            received=true;if(delayMs)std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            const std::string response="HTTP/1.1 "+status+"\r\nContent-Type: "+responseContentType+"\r\nContent-Length: "+std::to_string(responseBody.size())+"\r\n"+responseHeaders+"Connection: close\r\n\r\n"+responseBody;
            size_t sent=0;while(sent<response.size()){int count=send(client,response.data()+sent,(int)(response.size()-sent),0);if(count<=0)break;sent+=(size_t)count;}
            served=sent==response.size();shutdown(client,SD_BOTH);closesocket(client);
        });return true;
    }
    ~LoopbackExchange(){if(worker.joinable())worker.join();if(listener!=INVALID_SOCKET)closesocket(listener);}
};

void testOpenApiEncodedForm(bool winsockReady) {
    const auto document=R"({
      "openapi":"3.0.3",
      "components":{"schemas":{
        "Search":{"type":"object","properties":{
          "q":{"type":"string","example":"a b+&中","description":"search text"},
          "page":{"type":"integer","default":2},
          "active":{"type":"boolean","example":false}
        }}
      }},
      "paths":{
        "/search":{"post":{"requestBody":{"content":{
          "Application/X-WWW-Form-Urlencoded ; charset=utf-8":{"schema":{"$ref":"#/components/schemas/Search"}}
        }}}},
        "/example":{"post":{"requestBody":{"content":{
          "application/x-www-form-urlencoded":{"schema":{"$ref":"#/components/schemas/Search"},
            "example":{"page":5,"q":"updated","extra":"!"}}
        }}}},
        "/json":{"post":{"requestBody":{"content":{
          "application/x-www-form-urlencoded":{},"application/json":{"example":{"id":1}}
        }}}},
        "/multipart":{"post":{"requestBody":{"content":{
          "application/json":{"example":{}},"multipart/form-data":{},"application/x-www-form-urlencoded":{}
        }}}}
      }
    })";
    ApiFolder imported;
    OpenApiImportSummary summary;
    std::wstring error;
    if(!importOpenApiJson(imported,document,false,summary,error)||imported.requests.size()!=4){
        check(false,"OpenAPI imports URL-encoded and mixed-media requests");
        return;
    }
    const auto& form=*imported.requests[0];
    check(form.bodyType=="Form URL Encoded"&&form.body.empty()&&
          sameEntries(form.formFields,{{true,"q","a b+&中","string","search text"},
                                       {true,"page","2","number",""},{true,"active","false","string",""}}),
          "URL-encoded forms retain referenced schema examples, defaults and metadata");
    check(sameEntries(imported.requests[1]->formFields,{{true,"q","updated","string","search text"},
          {true,"page","5","number",""},{true,"active","false","string",""},{true,"extra","!","string",""}}),
          "form object examples override schema values in place and append new fields");
    check(imported.requests[2]->bodyType=="JSON"&&imported.requests[3]->bodyType=="Multipart Form Data",
          "mixed media retain multipart and JSON priority over URL-encoded forms");

    if(!winsockReady)return;
    LoopbackExchange server;
    if(!server.start()){check(false,"URL-encoded loopback server starts");return;}
    RequestSnapshot request{form.method,"http://127.0.0.1:"+std::to_string(server.port)+form.url,
                            form.query,form.headers,form.bodyType,form.body,form.formFields};
    std::atomic<bool> cancel{false};
    const auto result=executeHttp(request,cancel);
    server.worker.join();
    const auto end=server.request.find("\r\n\r\n");
    check(result.transportSuccess&&server.served&&
          server.request.find("Content-Type: application/x-www-form-urlencoded\r\n")!=std::string::npos&&
          end!=std::string::npos&&server.request.substr(end+4)=="q=a+b%2B%26%E4%B8%AD&page=2&active=false",
          "imported URL-encoded forms send the correct content type and encode UTF-8 values exactly once");
}

void testOpenApiPathRefsAndMedia(bool winsockReady) {
    const auto document=R"({
      "openapi":"3.0.3",
      "components":{"schemas":{
        "Count":{"type":"integer","default":2,"description":"count"},
        "Xml":{"type":"string","example":"<item>中文</item>"}
      }},
      "paths":{
        "/base":{
          "parameters":[{"in":"query","name":"n","schema":{"$ref":"#/components/schemas/Count"}}],
          "post":{"requestBody":{"content":{"text/plain":{"example":"hello"}}}}
        },
        "/alias":{"$ref":"#/paths/~1base"},
        "/xml":{"post":{
          "parameters":[{"in":"header","name":"content-type","example":"old"}],
          "requestBody":{"content":{"application/xml; charset=UTF-8":{"schema":{"$ref":"#/components/schemas/Xml"}}}}
        }},
        "/patch":{"patch":{"requestBody":{"content":{
          "text/plain":{"example":"ignore"},"application/x-www-form-urlencoded":{},
          "application/merge-patch+json":{"example":{"name":"Ada"}}
        }}}},
        "/missing":{"$ref":"#/paths/~1unknown"},
        "/cycle":{"$ref":"#/paths/~1cycle"},
        "/broken":{"get":{"$ref":"#/missing"}}
      }
    })";
    OpenApiImportPlan plan;
    std::wstring error;
    if(!prepareOpenApiImport(document,plan,error)||plan.requests.size()!=4){
        check(false,"OpenAPI resolves path references without creating placeholder requests");
        return;
    }
    ApiFolder target;
    const auto preview=previewOpenApiImport(target,plan);
    const auto applied=applyOpenApiImport(target,plan,false);
    check(preview.skippedOperations==3&&applied.skippedOperations==3&&applied.added==4,
          "missing and cyclic path or operation references are reported in preview and apply");
    if(target.requests.size()!=4)return;
    const auto& alias=*target.requests[1];
    check(alias.method=="POST"&&alias.url=="/alias"&&alias.bodyType=="Raw"&&alias.body=="hello"&&
          sameEntries(alias.query,{{true,"n","2","number","count"}})&&
          sameEntries(alias.headers,{{true,"Content-Type","text/plain","string",""}}),
          "a path alias keeps its URL and inherits the parameters and raw text body");
    const auto& xml=*target.requests[2];
    check(xml.bodyType=="Raw"&&xml.body=="<item>中文</item>"&&
          sameEntries(xml.headers,{{true,"content-type","application/xml; charset=UTF-8","string",""}}),
          "XML uses a referenced text example and replaces an existing content type in place");
    const auto& patch=*target.requests[3];
    check(patch.bodyType=="JSON"&&prettyJson(patch.body.text(),true)==R"({"name":"Ada"})"&&
          sameEntries(patch.headers,{{true,"Content-Type","application/merge-patch+json","string",""}}),
          "structured JSON media retain their content type and take priority over form and text");

    if(!winsockReady)return;
    LoopbackExchange server;
    if(!server.start()){check(false,"plain text loopback server starts");return;}
    RequestSnapshot request{alias.method,"http://127.0.0.1:"+std::to_string(server.port)+alias.url,
                            alias.query,alias.headers,alias.bodyType,alias.body,alias.formFields};
    std::atomic<bool> cancel{false};
    const auto result=executeHttp(request,cancel);
    server.worker.join();
    const auto end=server.request.find("\r\n\r\n");
    check(result.transportSuccess&&server.served&&server.request.rfind("POST /alias?n=2 ",0)==0&&
          server.request.find("Content-Type: text/plain\r\n")!=std::string::npos&&
          end!=std::string::npos&&server.request.substr(end+4)=="hello",
          "an imported plain text example sends its original bytes without JSON quoting");
}

void testResponseFormatting() {
    using std::string;
    const string source = R"({"n":-0.21e+03,"n":[{},[],null],"s":"\u0041\u00e9\u540c\uD83D\uDE80\/\u0022\u005C\u001f\n"})";
    const string expected = "{\r\n  \"n\": -0.21e+03,\r\n  \"n\": [\r\n    {},\r\n    [],\r\n    null\r\n  ],\r\n"
                            R"(  "s": "Aé同🚀/\"\\\u001F\n")" "\r\n}";
    check(formatJsonResponse(source) == expected,
          "response formatting preserves duplicate keys, number spelling, escapes and Unicode with CRLF");
    check(formatJsonResponse("{\n  \"x\":\r\n}\r") == "{\r\n  \"x\":\r\n}\r",
          "malformed JSON normalizes only lone line feeds");

    // n nested arrays around an empty string occupy 2*(n+1)^2 LF bytes.
    constexpr size_t depth = 2047;
    const auto nested = [](const string& value) {
        return string(depth, '[') + '"' + value + '"' + string(depth, ']');
    };
    const string atLimit = nested("");
    const string oversized = nested("x");
    check(formatJsonResponse(atLimit).size() == JsonExpandedByteLimit + 2 * depth &&
          formatJsonResponse(oversized) == oversized,
          "response expansion checks 8 MiB before adding the Windows carriage returns");
    string escaped;
    for (size_t i = 0; i < 8190; ++i) escaped += "\\u0061";
    const string normalized = string(depth - 1, '[') + '"' + escaped + '"' + string(depth - 1, ']');
    check(formatJsonResponse(normalized).size() == JsonExpandedByteLimit + 2 * (depth - 1),
          "normalization may shrink an overestimated response back to exactly 8 MiB");
}

void testResponseDecoding() {
    using std::string;
    auto receive = [](const string& bytes, const string& charset) {
        LoopbackExchange server;
        server.responseBody = bytes;
        server.responseContentType = "application/json; charset=" + charset;
        if (!server.start()) return HttpResult{};
        RequestSnapshot request;
        request.url = "http://127.0.0.1:" + std::to_string(server.port) + "/body";
        std::atomic<bool> cancel{false};
        return executeHttp(request, cancel, nullptr, ResponseMode::Compact);
    };
    const auto invalid = receive("\"\xFF\"", "utf-8");
    const auto legacy = receive("\"\xE9\"", "windows-1252");
    const auto utf16 = receive(string("\xFF\xFE\"\0\x0C\x54\"\0", 8), "utf-16");
    check(invalid.transportSuccess && invalid.rawBody == "\"\uFFFD\"" && invalid.prettyBody.empty() &&
          legacy.transportSuccess && legacy.rawBody == "\"é\"" && utf16.transportSuccess && utf16.rawBody == "\"同\"",
          "invalid UTF-8 uses replacement characters and other charsets are still transcoded");

    const string suffix = "中文🚀\"]";
    const string body = "[\"" + string(2 * 1024 * 1024 - 2 - suffix.size(), 'x') + suffix;
    const auto atLimit = receive(body, "utf-8");
    const auto overLimit = receive(body + " ", "utf-8");
    check(atLimit.transportSuccess && atLimit.rawBody == body &&
          atLimit.prettyBody == "[\r\n  " + body.substr(1, body.size() - 2) + "\r\n]" &&
          overLimit.transportSuccess && overLimit.rawBody == body + " " && overLimit.prettyBody.empty(),
          "UTF-8 JSON auto-formatting includes exactly 2 MiB and skips one byte over");
}
}

int main() {
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    WSADATA winsock{};const bool winsockReady=WSAStartup(MAKEWORD(2,2),&winsock)==0;

    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_LISTVIEW_CLASSES};
    check(InitCommonControlsEx(&controls)!=FALSE,"list controls initialize");
    HWND list=CreateWindowExW(0,WC_LISTVIEWW,L"",LVS_REPORT,0,0,100,100,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(list!=nullptr,"hidden list control creates");
    const std::wstring longField=std::wstring(12000,L'x')+L"中文尾部";
    std::string longHeader;
    if(list){
        LVCOLUMNW column{};column.mask=LVCF_WIDTH;column.cx=100;ListView_InsertColumn(list,0,&column);
        LVITEMW item{};item.mask=LVIF_TEXT;item.pszText=const_cast<wchar_t*>(longField.c_str());ListView_InsertItem(list,&item);
        check(listCellText(list,0,0)==longField,"list reads long Unicode values without truncation");
        ListView_SetItemText(list,0,0,const_cast<wchar_t*>(L""));check(listCellText(list,0,0).empty(),"list reads empty values");
        std::wstring token(12000,L'a');token+=L"-tail";ListView_SetItemText(list,0,0,token.data());
        longHeader=toUtf8(listCellText(list,0,0));DestroyWindow(list);
    }

    ApiRequest original;
    original.id=newId();original.name="用户详情";original.method="POST";original.url="https://example.test/users";
    original.query.push_back({true,"名字","张三"});
    original.headers.push_back({true,"Authorization","Bearer token"});
    original.query[0].type="string";original.query[0].description="user name";
    original.bodyType="JSON";original.body=R"({"name":"张三"})";
    auto requestCase=std::make_unique<ApiRequestCase>();requestCase->id=newId();requestCase->name="成功";original.cases.push_back(std::move(requestCase));
    original.cases[0]->bodyType = "Raw";
    original.cases[0]->body = "第一行\r\nsecond line";
    auto copy=cloneRequest(original);
    check(copy->id!=original.id,"clone gives request a new id");
    check(copy->name=="用户详情 - 副本","clone uses WPF-compatible copy suffix");
    check(copy->query.size()==1&&copy->query[0].value=="张三","clone preserves Unicode params");
    check(copy->cases.size()==1&&copy->cases[0]->id!=original.cases[0]->id,"clone gives cases new ids");
    check(copy->body.sameSnapshot(original.body) && copy->cases[0]->body.sameSnapshot(original.cases[0]->body),
          "cloned requests and cases share their original immutable request text");
    copy->body = "{}";
    copy->cases[0]->body.clear();
    check(original.body == R"({"name":"张三"})" && original.cases[0]->body == "第一行\r\nsecond line",
          "editing the clone leaves both original request bodies intact");
    check(copy->query[0].type=="string"&&copy->query[0].description=="user name","clone preserves parameter metadata");
    auto baseline=RequestContent::from(original);auto restored=cloneRequest(original);baseline.apply(*restored);
    check(baseline==RequestContent::from(*restored)&&restored->id!=original.id,"editing baseline restores content without changing identity");
    restored->headers[0].enabled=false;check(!(baseline==RequestContent::from(*restored)),"dirty comparison includes enabled flags");
    baseline.apply(*restored);restored->query[0].description="changed";check(!(baseline==RequestContent::from(*restored)),"dirty comparison includes metadata");
    check(nextEntryCell(0,4,2,false).row==1&&nextEntryCell(1,1,2,true).column==4,"grid navigation crosses row boundaries");
    check(nextEntryCell(0,1,2,true).row==-1&&nextEntryCell(1,4,2,false).row==-1,"grid navigation leaves at both boundaries");
    testResponseMatches();
    check(tabSelectionAfterClose(2,0,4)==1,"closing a tab before the selection preserves the selected tab");
    check(tabSelectionAfterClose(1,3,4)==1,"closing a tab after the selection preserves the selected tab");
    check(tabSelectionAfterClose(1,1,4)==1,"closing the selected tab selects the tab now at its position");
    check(tabSelectionAfterClose(3,3,4)==2,"closing the last selected tab selects its left neighbor");
    check(tabSelectionAfterClose(0,0,1)==-1,"closing the only tab clears the selection");
    check(listCheckboxStateChanged(0x1000,0x2000),"checking an entry is detected as a checkbox change");
    check(listCheckboxStateChanged(0x2000,0x1000),"unchecking an entry is detected as a checkbox change");
    check(!listCheckboxStateChanged(0x2002,0x2003)&&!listCheckboxStateChanged(0,0),"selection and empty state notifications do not mimic checkbox changes");

    auto tempRoot=std::filesystem::temp_directory_path()/std::filesystem::path(L"FeatherApi-SelfTests")/toWide(newId());
    auto dataPath=tempRoot/L"data.json";AppData stored;stored.environmentHosts={{"QA","https://qa.test:8443"}};stored.activeEnvironment="QA";stored.sidebarWidth=275;stored.requestPanelHeight=360;
    auto storedFolder=std::make_unique<ApiFolder>();storedFolder->id=newId();storedFolder->name="测试目录";storedFolder->expanded=false;
    storedFolder->requests.push_back(cloneRequest(original));stored.folders.push_back(std::move(storedFolder));
    stored.folders[0]->requests[0]->headers.push_back({true,"X-Long",toUtf8(longField)});
    check(saveAppDataToPath(stored,dataPath.wstring()),"storage saves to an explicit path");
    AppData loaded;check(loadAppDataFromPath(dataPath.wstring(),loaded),"storage loads from an explicit path");
    check(loaded.sidebarWidth==275&&loaded.requestPanelHeight==360,"storage preserves panel settings");
    check(loaded.folders.size()==1&&!loaded.folders[0]->expanded&&loaded.folders[0]->requests[0]->name=="用户详情 - 副本","storage round-trips nested request data");
    check(loaded.folders[0]->requests[0]->headers.back().value==toUtf8(longField),"storage preserves long Unicode fields");
    const auto& reloaded = *loaded.folders[0]->requests[0];
    check(reloaded.body == original.body && reloaded.cases.size() == 1 &&
          reloaded.cases[0]->body == original.cases[0]->body,
          "request and case bodies round-trip through the existing JSON fields");
    HANDLE locked=CreateFileW(dataPath.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    check(locked!=INVALID_HANDLE_VALUE,"storage target locks for failure test");
    check(loaded.environmentHosts.empty(),"workspace file contains no environment settings");
    check(saveEnvironmentSettings(stored,dataPath.wstring()),"environment save succeeds while workspace is locked");
    EnvironmentSettings diskEnvironments;
    check(loadEnvironmentSettings(diskEnvironments,dataPath.wstring())&&diskEnvironments.environmentHosts==stored.environmentHosts&&diskEnvironments.activeEnvironment=="QA","standalone environments restore hosts and selection");
    auto changedEnv=diskEnvironments;
    changedEnv.environmentHosts["QA"]="https://updated.test";
    EnvironmentSettings readback;
    check(saveEnvironmentSettings(changedEnv,dataPath.wstring(),&diskEnvironments)&&
          !saveEnvironmentSettings(EnvironmentSettings{},dataPath.wstring(),&diskEnvironments)&&
          loadEnvironmentSettings(readback,dataPath.wstring())&&readback.environmentHosts==changedEnv.environmentHosts,
          "stale environment edits cannot replace changes saved by another instance");
    auto legacyPath=tempRoot/L"legacy.json";
    {std::ofstream legacy(legacyPath);legacy<<R"({"Settings":{"Environments":[{"Name":"old","Host":"http://old.test"}],"ActiveEnvironment":"old"}})";}
    AppData legacyWorkspace;check(loadAppDataFromPath(legacyPath.wstring(),legacyWorkspace)&&loadEnvironmentSettings(legacyWorkspace,legacyPath.wstring())&&legacyWorkspace.activeEnvironment=="old","legacyWorkspace settings migrate on first load");
    check(saveEnvironmentSettings(EnvironmentSettings{},legacyPath.wstring())&&loadAppDataFromPath(legacyPath.wstring(),legacyWorkspace)&&loadEnvironmentSettings(legacyWorkspace,legacyPath.wstring())&&legacyWorkspace.environmentHosts.empty(),"deleted environments stay deleted when legacyWorkspace settings still exist");
    if(locked!=INVALID_HANDLE_VALUE){stored.sidebarWidth=310;check(!saveAppDataToPath(stored,dataPath.wstring()),"save reports replacement failure");CloseHandle(locked);
        AppData preserved;check(loadAppDataFromPath(dataPath.wstring(),preserved)&&preserved.sidebarWidth==275,"failed save preserves previous data");
        check(saveAppDataToPath(stored,dataPath.wstring()),"save retry succeeds after unlocking");}
    auto normalizedPath=tempRoot/L"normalized.json";{
        std::ofstream normalized(normalizedPath,std::ios::binary);normalized<<R"({"Settings":{"SidebarWidth":999,"RequestPanelHeight":10},"Folders":[{"Id":"","Name":"   ","Children":[],"Requests":[{"Id":"","Name":" ","Method":" post ","Cases":[]}]}]})";
    }
    AppData normalized;check(loadAppDataFromPath(normalizedPath.wstring(),normalized),"storage loads WPF-compatible JSON");
    check(normalized.sidebarWidth==420&&normalized.requestPanelHeight==180,"storage clamps settings like WPF");
    check(!normalized.folders[0]->id.empty()&&normalized.folders[0]->name=="未命名目录","storage normalizes folder identity and name");
    check(!normalized.folders[0]->requests[0]->id.empty()&&normalized.folders[0]->requests[0]->name=="未命名接口"&&normalized.folders[0]->requests[0]->method=="POST","storage normalizes request identity, name and method");
    auto casingPath=tempRoot/L"storage-casing.json";{std::ofstream casingFile(casingPath,std::ios::binary);casingFile<<R"({"settings":{"sidebarwidth":300},"folders":[{"id":"folder","name":"Case","children":[],"requests":[{"id":"request","name":"Loaded","method":"get","bodytype":"","queryparams":[{"isenabled":false,"key":"q","value":"x"}],"cases":[]}]}]})";}
    AppData storageCasing;check(loadAppDataFromPath(casingPath.wstring(),storageCasing),"storage accepts property casing like WPF");
    check(storageCasing.sidebarWidth==300&&storageCasing.folders[0]->requests[0]->bodyType=="None"&&!storageCasing.folders[0]->requests[0]->query[0].enabled,"storage property casing and blank body type normalize like WPF");
    auto emptyPath=tempRoot/L"empty.json";{std::ofstream empty(emptyPath,std::ios::binary);empty<<R"({"Folders":[]})";}
    AppData empty;check(loadAppDataFromPath(emptyPath.wstring(),empty)&&empty.folders.size()==1&&empty.folders[0]->name=="默认目录","storage normalizes empty catalogs");
    testStorageEncoding(tempRoot);
    testWorkspaceWrites(tempRoot);
    testWorkspaceRecovery(tempRoot);
    testCompactResponses(tempRoot);
    testLargeWorkspace();
    std::error_code cleanupError;std::filesystem::remove_all(tempRoot,cleanupError);

    testRepeatedQueryEdits();
    testOpenApiPlan();
    testLargeSchemaImports();
    testLargeOpenApiPathImports();
    testOpenApiPathRefSiblings();
    testOpenApiServersAndEmptyMedia();
    testOpenApiParameterOverrides();
    testOpenApiEncodedForm(winsockReady);
    testOpenApiPathRefsAndMedia(winsockReady);
    const std::string openApi=R"({
      "openapi":"3.0.1",
      "servers":[{"url":"https://api.example.com"}],
      "paths":{
        "/users":{
          "get":{"summary":"用户列表","tags":["用户"],"parameters":[
            {"in":"query","name":"page","description":"page number","schema":{"type":"integer","format":"int32"}},{"in":"query","name":"attachment","description":"attachment file","schema":{"type":"string","format":"binary"}},{"in":"header","name":"X-Tenant","description":"tenant","schema":{"type":"string"}}
          ]},
          "post":{"operationId":"createUser","tags":["用户"],"requestBody":{"content":{"application/json":{"schema":{"type":"object","properties":{"name":{"type":"string"}}}}}}}
        }
      }
    })";
    ApiFolder target;target.id=newId();target.name="模块";
    OpenApiImportSummary first;std::wstring error;
    check(importOpenApiJson(target,openApi,false,first,error),"OpenAPI 3 document imports");
    check(first.skippedOperations==0,"OpenAPI reports skipped-operation count");
    check(first.added==2&&target.children.size()==1&&target.children[0]->requests.size()==2,"OpenAPI tags create child folder");
    check(target.children[0]->requests[0]->query.size()==2&&target.children[0]->requests[0]->headers.size()==1,"OpenAPI parameters import");
    check(target.children[0]->requests[0]->query[0].type=="number"&&target.children[0]->requests[0]->query[0].description=="page number","OpenAPI parameter metadata imports");
    check(target.children[0]->requests[0]->query[1].type=="file","OpenAPI binary parameter imports as file");
    check(target.children[0]->requests[1]->bodyType=="JSON","OpenAPI JSON body imports");
    check(target.children[0]->requests[1]->body.text().find("\"name\"")!=std::string::npos,"OpenAPI schema creates JSON sample");
    for(const std::string token: {"9007199254740993","18446744073709551615","0.1234567890123456789","1.234567890123456789e+123","1e400","-0"}) {
        std::string document=R"({"openapi":"3.0.1","paths":{"/number":{"post":{"parameters":[{"in":"query","name":"n","schema":{"type":"number","default":)"+token+R"(}}],"requestBody":{"content":{"application/json":{"example":{"n":)"+token+R"(}}}}}}}})";
        ApiFolder numbers;OpenApiImportSummary summary;
        bool imported=importOpenApiJson(numbers,document,false,summary,error);
        check(imported&&numbers.requests.size()==1,"numeric example imports");
        if(imported&&numbers.requests.size()==1){check(numbers.requests[0]->body.text().find(token)!=std::string::npos,"JSON body preserves numeric spelling and precision");check(numbers.requests[0]->query.size()==1&&numbers.requests[0]->query[0].value==token,"parameter default preserves numeric precision");}
    }
    const std::string multipart=R"({"openapi":"3.0.4","paths":{"/api/Reconciliation/import":{"post":{"summary":"导入账单","requestBody":{"content":{"multipart/form-data":{"schema":{"type":"object","properties":{"File":{"type":"string","format":"binary","description":"账单文件"},"SourceName":{"type":"string","description":"渠道名称"},"Cycle":{"type":"string","format":"date-time"},"OrderWeek":{"type":"integer","format":"int32"}}}}}}}}}})";
    ApiFolder multipartTarget;multipartTarget.id=newId();OpenApiImportSummary multipartSummary;
    check(importOpenApiJson(multipartTarget,multipart,false,multipartSummary,error),"OpenAPI multipart document imports");
    check(multipartTarget.requests.size()==1&&multipartTarget.requests[0]->bodyType=="Multipart Form Data"&&multipartTarget.requests[0]->formFields.size()==4,"multipart request imports as form fields");
    check(multipartTarget.requests[0]->formFields[0].type=="file"&&multipartTarget.requests[0]->formFields[1].type=="string"&&multipartTarget.requests[0]->formFields[3].type=="number","multipart field types import");
    OpenApiImportSummary skipped;
    check(importOpenApiJson(target,openApi,false,skipped,error)&&skipped.skipped==2,"OpenAPI conflicts can skip");
    OpenApiImportSummary overwritten;
    check(importOpenApiJson(target,openApi,true,overwritten,error)&&overwritten.overwritten==2,"OpenAPI conflicts can overwrite");

    const std::string referenced=R"({
      "openapi":"3.0.1",
      "components":{
        "parameters":{"Page":{"name":"page","in":"query","schema":{"type":"integer","default":2}}},
        "schemas":{"User":{"type":"object","properties":{"name":{"type":"string","example":"Ada"},"active":{"type":"boolean"}}}},
        "requestBodies":{"UserBody":{"content":{"application/json":{"schema":{"$ref":"#/components/schemas/User"}}}}}
      },
      "paths":{"/users":{"post":{
        "summary":"创建用户","tags":["用户","管理"],
        "parameters":[{"$ref":"#/components/parameters/Page"}],
        "requestBody":{"$ref":"#/components/requestBodies/UserBody"}
      }}}
    })";
    ApiFolder refs;refs.id=newId();refs.name="引用";OpenApiImportSummary refSummary;
    check(importOpenApiJson(refs,referenced,false,refSummary,error),"OpenAPI local refs import");
    check(refSummary.added==2&&refs.children.size()==2,"multiple tags duplicate operation into each folder");
    check(refs.children[0]->requests[0]->query[0].value=="2","parameter schema default imports");
    check(refs.children[0]->requests[0]->body.text().find("Ada")!=std::string::npos,"referenced schema example builds body");
    auto keptId=refs.children[0]->requests[0]->id;
    auto keptCase=std::make_unique<ApiRequestCase>();keptCase->id=newId();refs.children[0]->requests[0]->cases.push_back(std::move(keptCase));
    OpenApiImportSummary refOverwrite;
    check(importOpenApiJson(refs,referenced,true,refOverwrite,error),"referenced OpenAPI overwrites");
    check(refs.children[0]->requests[0]->id==keptId&&refs.children[0]->requests[0]->cases.size()==1,"overwrite preserves request id and cases");

    const std::string swagger=R"({
      "swagger":"2.0","schemes":["https"],"host":"legacy.example.com","basePath":"/v1",
      "paths":{"/search":{"post":{"summary":"搜索","parameters":[
        {"in":"query","name":"keyword","type":"string","description":"search keyword"},{"in":"formData","name":"formKeyword"},{"in":"body","name":"payload"}
      ]}}}
    })";
    ApiFolder legacy;legacy.id=newId();legacy.name="旧接口";OpenApiImportSummary legacySummary;
    check(importOpenApiJson(legacy,swagger,false,legacySummary,error),"Swagger 2 document imports");
    check(legacy.requests.size()==1&&legacy.requests[0]->url=="https://legacy.example.com/v1/search","Swagger base URL resolves");
    check(legacy.requests[0]->query[0].type=="string"&&legacy.requests[0]->query[0].description=="search keyword","Swagger URL parameter metadata imports");
    check(legacy.requests[0]->formFields.empty()&&legacy.requests[0]->bodyType=="JSON","Swagger formData handling matches WPF");

    const std::string swaggerDefaults=R"({
      "swagger":"2.0","host":"api.example.com","basePath":"/v2/",
      "paths":{"/orders":{"get":{"tags":[" Orders ","orders"]}}}
    })";
    ApiFolder defaults;defaults.id=newId();defaults.name="默认";OpenApiImportSummary defaultsSummary;
    check(importOpenApiJson(defaults,swaggerDefaults,false,defaultsSummary,error),"Swagger defaults import");
    check(defaults.children.size()==1&&defaults.children[0]->name=="Orders","tags are trimmed and deduplicated case-insensitively");
    check(defaults.children[0]->requests[0]->url=="https://api.example.com/v2/orders","Swagger defaults to HTTPS and combines slashes");

    const std::string relativeSwagger=R"({"swagger":"2.0","basePath":"/v1","paths":{"/health":{"get":{}}}})";
    ApiFolder relative;relative.id=newId();relative.name="相对";OpenApiImportSummary relativeSummary;
    check(importOpenApiJson(relative,relativeSwagger,false,relativeSummary,error)&&relative.requests[0]->url=="/v1/health","Swagger without host preserves basePath");
    ApiFolder sourcedSwagger;sourcedSwagger.id=newId();OpenApiImportSummary sourcedSwaggerSummary;
    check(importOpenApiJson(sourcedSwagger,relativeSwagger,false,sourcedSwaggerSummary,error,"https://gateway.example.com:8443/swagger/v1/swagger.json")&&sourcedSwagger.requests[0]->url=="https://gateway.example.com:8443/v1/health","Swagger without host uses document URL origin");
    const std::string serverlessOpenApi=R"({"openapi":"3.0.1","paths":{"/health":{"get":{}}}})";
    ApiFolder sourcedOpenApi;sourcedOpenApi.id=newId();OpenApiImportSummary sourcedOpenApiSummary;
    check(importOpenApiJson(sourcedOpenApi,serverlessOpenApi,false,sourcedOpenApiSummary,error,"https://api.example.com?document=openapi")&&sourcedOpenApi.requests[0]->url=="https://api.example.com/health","OpenAPI without servers uses document URL origin");

    const std::string casing=R"({"openapi":"3.0.1","paths":{"/items":{"POST":{"parameters":[{"in":"QUERY","name":"page"}],"requestBody":{"content":{"Application/JSON; charset=utf-8":{"schema":{"type":"object","properties":{"id":{"type":"integer"}}}}}}}}}})";
    ApiFolder casingTarget;casingTarget.id=newId();casingTarget.name="大小写";OpenApiImportSummary casingSummary;
    check(importOpenApiJson(casingTarget,casing,false,casingSummary,error),"OpenAPI casing variants import");
    check(casingTarget.requests[0]->method=="POST"&&casingTarget.requests[0]->query.size()==1&&casingTarget.requests[0]->bodyType=="JSON","OpenAPI method, parameter location and media type match WPF casing rules");
    const std::string noOperations=R"({"openapi":"3.0.1","paths":{"/metadata":{"parameters":[]}}})";
    ApiFolder emptyImport;emptyImport.id=newId();emptyImport.name="空文档";emptyImport.expanded=false;OpenApiImportSummary emptyImportSummary;
    check(importOpenApiJson(emptyImport,noOperations,false,emptyImportSummary,error)&&emptyImportSummary.added==0&&emptyImport.requests.empty()&&!emptyImport.expanded,"OpenAPI document without operations is a non-error like WPF");
    const std::string duplicatePlan=R"({"openapi":"3.0.1","servers":[{"url":"https://api.example.com/"}],"paths":{"/Items":{"get":{"summary":"First"}},"items":{"get":{"summary":"Second"}}}})";
    ApiFolder deduplicated;deduplicated.id=newId();deduplicated.name="去重";OpenApiImportSummary deduplicatedSummary;
    check(importOpenApiJson(deduplicated,duplicatePlan,false,deduplicatedSummary,error)&&deduplicatedSummary.added==1&&deduplicatedSummary.skipped==0&&deduplicated.requests.size()==1,"OpenAPI import plan deduplicates method and normalized URL like WPF");
    const std::string orderedPaths=R"({"openapi":"3.0.1","paths":{"/z-last":{"get":{"summary":"First in document"}},"/a-first":{"get":{"summary":"Second in document"}}}})";
    ApiFolder ordered;ordered.id=newId();ordered.name="顺序";OpenApiImportSummary orderedSummary;
    check(importOpenApiJson(ordered,orderedPaths,false,orderedSummary,error)&&ordered.requests.size()==2&&ordered.requests[0]->name=="First in document"&&ordered.requests[1]->name=="Second in document","OpenAPI preserves document path order like WPF");
    const std::string orderedMethods=R"({"openapi":"3.0.1","paths":{"/items":{"post":{"summary":"POST first"},"get":{"summary":"GET second"}}}})";
    ApiFolder methodOrder;methodOrder.id=newId();methodOrder.name="方法顺序";OpenApiImportSummary methodOrderSummary;
    check(importOpenApiJson(methodOrder,orderedMethods,false,methodOrderSummary,error)&&methodOrder.requests.size()==2&&methodOrder.requests[0]->method=="POST"&&methodOrder.requests[1]->method=="GET","OpenAPI preserves document method order like WPF");

    check(isValidJson(R"({"ok":[1,true,null]})"),"JSON validation accepts valid input");
    check(isValidJson(R"({"emoji":"\uD83D\uDE80"})"),"JSON validation accepts UTF-16 surrogate pairs");
    check(!isValidJson(R"({"emoji":"\uD83D"})"),"JSON validation rejects unpaired high surrogate");
    check(!isValidJson(R"({"bad":"\u12XZ"})"),"JSON validation rejects invalid Unicode escapes");
    check(!isValidJson(R"({"broken":})"),"JSON validation rejects invalid input");
    check(jsonValidationMessage("{\n  \"broken\": }",true).find(L"第 2 行，第")!=std::wstring::npos&&jsonValidationMessage("{\n  \"broken\": }",false).find(L"第 2 行附近")!=std::wstring::npos,"JSON validation reports WPF-style line and column context");
    check(!isValidJson("+1")&&!isValidJson(".5")&&!isValidJson("01")&&!isValidJson("1."),"JSON validation rejects non-JSON number syntax");
    check(!isValidJson("\"line\nfeed\""),"JSON validation rejects unescaped control characters");
    check(isValidJson("-12.5e+2"),"JSON validation accepts JSON number syntax");
    check(prettyJson(R"({"a":1})").find('\n')!=std::string::npos,"JSON pretty output is multiline");
    check(prettyJson(R"({"a":1})",true)==R"({"a":1})","JSON compact output is compact");
    check(prettyJson(R"({"text":"\u540C\u6B65\/ok","quote":"\u0022"})").find("同步/ok")!=std::string::npos&&prettyJson(R"({"text":"\u540C\u6B65\/ok","quote":"\u0022"})").find(R"("quote": "\"")")!=std::string::npos,"JSON formatting keeps readable Unicode and relaxed escaping like WPF");
    check(prettyJson(R"({"object":{},"array":[]})").find(R"("object": {})")!=std::string::npos&&prettyJson(R"({"object":{},"array":[]})").find(R"("array": [])")!=std::string::npos,"JSON formatting keeps empty objects and arrays compact like WPF");
    check(prettyJson("plain { text") == "plain { text","JSON pretty leaves non-JSON text unchanged");
    testResponseFormatting();
    if (winsockReady) testResponseDecoding();

    std::atomic<bool> cancel=false;
    RequestSnapshot queryUrl;queryUrl.url="https://example.test/items?sort=asc#top";queryUrl.query={{true," page ","1"},{true,"q","测试 空格"},{false,"ignored","x"}};
    check(buildRequestUrl(queryUrl)=="https://example.test/items?sort=asc&page=1&q=%E6%B5%8B%E8%AF%95%20%E7%A9%BA%E6%A0%BC#top","HTTP query encoding matches WPF");
    queryUrl.url="https://example.test/items?";queryUrl.query={{true,"page","1"}};check(buildRequestUrl(queryUrl)=="https://example.test/items?page=1","HTTP query avoids an extra separator after question mark");
    queryUrl.url="https://example.test/items?sort=asc&";check(buildRequestUrl(queryUrl)=="https://example.test/items?sort=asc&page=1","HTTP query avoids an extra separator after ampersand");
    std::vector<KeyValueEntry> formFields={{true," user name ","测试 空格"},{true,"symbol","a+b&c"},{false,"ignored","x"}};
    check(buildFormBody(formFields)=="user+name=%E6%B5%8B%E8%AF%95+%E7%A9%BA%E6%A0%BC&symbol=a%2Bb%26c","form URL encoding matches WPF");
    auto multipartFile=std::filesystem::temp_directory_path()/L"feather-api-multipart-test.txt";{std::ofstream file(multipartFile,std::ios::binary);file<<"file-content";}std::string multipartBody;std::wstring multipartError;
    check(buildMultipartFormBody({{true,"File",toUtf8(multipartFile.wstring()),"file",""},{true,"SourceName","渠道 A","string",""},{true,"OrderWeek","2","number",""}},"test-boundary",multipartBody,multipartError)&&multipartBody.find("filename=\"feather-api-multipart-test.txt\"")!=std::string::npos&&multipartBody.find("file-content")!=std::string::npos&&multipartBody.find("name=\"SourceName\"")!=std::string::npos,"multipart body includes files and text fields");std::filesystem::remove(multipartFile);
    RequestSnapshot missingScheme;missingScheme.method="GET";missingScheme.url="example.test/users";
    auto missingSchemeResult=executeHttp(missingScheme,cancel);
    check(!missingSchemeResult.transportSuccess&&missingSchemeResult.errorCode==ERROR_WINHTTP_INVALID_URL&&missingSchemeResult.rawBody==toUtf8(missingSchemeResult.errorMessage)&&missingSchemeResult.prettyBody==missingSchemeResult.rawBody,"HTTP rejects URL without scheme like WPF");
    RequestSnapshot unsupportedScheme;unsupportedScheme.method="GET";unsupportedScheme.url="ftp://example.test/file";
    auto unsupportedSchemeResult=executeHttp(unsupportedScheme,cancel);
    check(!unsupportedSchemeResult.transportSuccess&&unsupportedSchemeResult.errorCode==ERROR_WINHTTP_INVALID_URL&&unsupportedSchemeResult.rawBody==toUtf8(unsupportedSchemeResult.errorMessage),"HTTP rejects non-HTTP schemes like WPF");
    cancel=true;RequestSnapshot preCancelled;preCancelled.method="GET";preCancelled.url="http://127.0.0.1:1/";auto preCancelledResult=executeHttp(preCancelled,cancel);cancel=false;
    check(preCancelledResult.cancelled&&!preCancelledResult.transportSuccess&&preCancelledResult.rawBody=="请求已取消。"&&preCancelledResult.prettyBody==preCancelledResult.rawBody,"HTTP honors cancellation before opening a connection");

    check(resolveEnvironmentUrl("/api?q=1#x","https://qa.test:8443")=="https://qa.test:8443/api?q=1#x"&&
          resolveEnvironmentUrl("users","https://qa.test")=="https://qa.test/users"&&
          resolveEnvironmentUrl("http://old.test?q=1","https://qa.test")=="https://qa.test/?q=1"&&
          resolveEnvironmentUrl("https://old.test/path","")=="https://old.test/path","environment URL resolution retains path and query");
    LoopbackExchange loopback;
    loopback.responseHeaders += "X-Endpoint:   https://example.test:8443/path\r\n";
    check(winsockReady&&loopback.start(),"HTTP loopback server starts");
    if(loopback.port!=0){
        RequestSnapshot live;live.method="POST";live.url=resolveEnvironmentUrl("https://old.invalid/echo#client","http://127.0.0.1:"+std::to_string(loopback.port));live.query={{true,"q","a b"}};live.bodyType="Raw";live.body="payload";live.headers={{true,"X-Request-Test","native"},{true,"X-Multi","one"},{true,"X-Multi","two"}};
        live.headers.push_back({true,"X-Long",longHeader});
        auto liveResult=executeHttp(live,cancel);
        if(loopback.worker.joinable())loopback.worker.join();
        const bool responseHeader=std::any_of(liveResult.headers.begin(),liveResult.headers.end(),[](const KeyValueEntry& header){return _stricmp(header.key.c_str(),"X-FeatherApi-Test")==0&&header.value=="loopback";});
        std::vector<std::string> orderedHeaders;for(const auto& header:liveResult.headers)if(_stricmp(header.key.c_str(),"X-Order")==0)orderedHeaders.push_back(header.value);
        check(longHeader.size()>4096&&loopback.request.find("X-Long: "+longHeader+"\r\n")!=std::string::npos,"HTTP sends full long field read from control");
        check(loopback.served&&liveResult.transportSuccess&&liveResult.statusCode==201,"HTTP loopback request completes");
        check(liveResult.finalUrl.rfind("http://127.0.0.1:"+std::to_string(loopback.port)+"/echo",0)==0,"HTTP exposes the final response URL for imports");
        check(loopback.request.find("POST /echo?q=a%20b HTTP/1.1")!=std::string::npos&&loopback.request.find("X-Request-Test: native")!=std::string::npos,"HTTP sends method, query and custom header");
        check(loopback.request.find("User-Agent:")==std::string::npos,"HTTP does not add a User-Agent when WPF would not");
        check(loopback.request.find("one")!=std::string::npos&&loopback.request.find("two")!=std::string::npos,"HTTP preserves multiple values for a request header");
        const bool hasPayload=loopback.request.size()>=7&&loopback.request.compare(loopback.request.size()-7,7,"payload")==0;
        check(loopback.request.find("Content-Type: text/plain; charset=utf-8")!=std::string::npos&&hasPayload,"HTTP sends Raw body like WPF");
        check(liveResult.rawBody==R"({"ok":true})"&&liveResult.prettyBody.find("\r\n")!=std::string::npos&&liveResult.durationMs>=0&&responseHeader,"HTTP reads status, headers, duration and Windows-formatted JSON body");
        check(orderedHeaders==std::vector<std::string>({"first","second"}),"HTTP preserves repeated response header order like WPF");
        check(std::any_of(liveResult.headers.begin(), liveResult.headers.end(), [](const KeyValueEntry& header) {
            return _stricmp(header.key.c_str(), "X-Endpoint") == 0 && header.value == "https://example.test:8443/path";
        }), "HTTP keeps colons inside response header values");
        closesocket(loopback.listener);loopback.listener=INVALID_SOCKET;
    }

    LoopbackExchange jsonSuffix;jsonSuffix.responseContentType="Application/Problem+JSON; Charset=UTF-8";
    check(winsockReady&&jsonSuffix.start(),"HTTP JSON-suffix response loopback starts");
    if(jsonSuffix.port!=0){RequestSnapshot request;request.method="GET";request.url="http://127.0.0.1:"+std::to_string(jsonSuffix.port)+"/problem";auto result=executeHttp(request,cancel);if(jsonSuffix.worker.joinable())jsonSuffix.worker.join();
        check(result.transportSuccess&&result.prettyBody.find('\n')!=std::string::npos,"HTTP formats structured-suffix JSON based on Content-Type");closesocket(jsonSuffix.listener);jsonSuffix.listener=INVALID_SOCKET;}

    LoopbackExchange plainJson;plainJson.responseContentType="text/plain";
    check(winsockReady&&plainJson.start(),"HTTP plain-text response loopback starts");
    if(plainJson.port!=0){RequestSnapshot request;request.method="GET";request.url="http://127.0.0.1:"+std::to_string(plainJson.port)+"/plain";auto result=executeHttp(request,cancel);if(plainJson.worker.joinable())plainJson.worker.join();
        check(result.transportSuccess&&result.prettyBody==plainJson.responseBody,"HTTP does not format JSON-looking text without a JSON Content-Type");closesocket(plainJson.listener);plainJson.listener=INVALID_SOCKET;}

    LoopbackExchange oversized;oversized.responseBody.assign(5*1024*1024+1,'x');oversized.responseHeaders.clear();
    check(winsockReady&&oversized.start(),"HTTP oversized-response loopback starts");
    if(oversized.port!=0){RequestSnapshot large;large.method="GET";large.url="http://127.0.0.1:"+std::to_string(oversized.port)+"/large";auto largeResult=executeHttp(large,cancel);if(oversized.worker.joinable())oversized.worker.join();
        check(largeResult.transportSuccess&&largeResult.truncated&&largeResult.rawBody.size()==5*1024*1024&&largeResult.prettyBody.find("[响应超过 5 MB，内容已截断]")!=std::string::npos,"HTTP marks a response truncated when data continues past the exact 5 MB boundary");closesocket(oversized.listener);oversized.listener=INVALID_SOCKET;}

    LoopbackExchange errorResponse;errorResponse.status="500 Internal Server Error";errorResponse.responseBody=R"({"error":"test"})";
    check(winsockReady&&errorResponse.start(),"HTTP error-response loopback starts");
    if(errorResponse.port!=0){RequestSnapshot request;request.method="GET";request.url="http://127.0.0.1:"+std::to_string(errorResponse.port)+"/error";
        auto result=executeHttp(request,cancel);if(errorResponse.worker.joinable())errorResponse.worker.join();
        check(result.transportSuccess&&result.statusCode==500&&result.rawBody==errorResponse.responseBody,"HTTP 500 is a readable HTTP response, not a transport failure");closesocket(errorResponse.listener);errorResponse.listener=INVALID_SOCKET;}

    LoopbackExchange slow;slow.delayMs=600;
    check(winsockReady&&slow.start(),"HTTP delayed-response loopback starts");
    if(slow.port!=0){RequestSnapshot request;request.method="GET";request.url="http://127.0.0.1:"+std::to_string(slow.port)+"/slow";
        std::atomic<HINTERNET> active=nullptr;HttpResult result;
        std::thread client([&](){result=executeHttp(request,cancel,&active);});
        auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!slow.received&&std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(5));
        cancel=true;HINTERNET handle=active.exchange(nullptr);if(handle)WinHttpCloseHandle(handle);client.join();cancel=false;
        check(slow.received&&result.cancelled&&!result.transportSuccess,"cancellation interrupts a pending response");
        if(slow.worker.joinable())slow.worker.join();closesocket(slow.listener);slow.listener=INVALID_SOCKET;}

    if(winsockReady)WSACleanup();
    CoUninitialize();
    std::cout<<(failures?"SELF TESTS FAILED":"ALL SELF TESTS PASSED")<<"\n";
    return failures?1:0;
}
