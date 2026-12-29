#include "application/openapi_import.h"
#include "domain/normalization.h"
#include "json/detail/value.h"
#include "platform/identity.h"
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

using namespace feather::json_detail;
namespace {
string getText(const Json& object, const char* name, const string& fallback={}) { auto p=object.get(name);return p?p->text(fallback):fallback; }
string combineUrl(string baseUrl,string path){if(baseUrl.empty())return path;while(!baseUrl.empty()&&baseUrl.back()=='/')baseUrl.pop_back();size_t start=0;while(start<path.size()&&path[start]=='/')++start;return baseUrl+"/"+path.substr(start);}
string sourceOrigin(const string& url){size_t scheme=url.find("://");if(scheme==string::npos)return {};size_t authority=url.find_first_of("/?#",scheme+3);return url.substr(0,authority==string::npos?url.size():authority);}
string resolveImportBase(string baseUrl,const string& sourceUrl){
    baseUrl=trimText(baseUrl);string origin=sourceOrigin(sourceUrl);
    if(baseUrl.empty())return origin;
    if(baseUrl.rfind("//",0)==0){size_t scheme=sourceUrl.find("://");return scheme==string::npos?baseUrl:sourceUrl.substr(0,scheme)+":"+baseUrl;}
    if(baseUrl.find("://")!=string::npos)return baseUrl;
    return combineUrl(origin,baseUrl);
}
const Json* resolveRef(const Json& root,const Json* value,int depth=0) {
    if(!value||depth>16||!value->object())return value;
    auto reference=value->get("$ref");if(!reference)return value;string path=reference->text();
    if(path.rfind("#/",0)!=0)return value;const Json* current=&root;size_t start=2;
    while(start<=path.size()){
        size_t slash=path.find('/',start);string segment=path.substr(start,slash==string::npos?string::npos:slash-start);
        size_t pos=0;while((pos=segment.find("~1",pos))!=string::npos)segment.replace(pos,2,"/");pos=0;while((pos=segment.find("~0",pos))!=string::npos)segment.replace(pos,2,"~");
        current=current?current->get(segment.c_str()):nullptr;if(!current)return value;if(slash==string::npos)break;start=slash+1;
    }
    return resolveRef(root,current,depth+1);
}

Json sampleFromSchema(const Json& root,const Json* source,int depth=0) {
    if(depth>4||!source)return Json();const Json* schema=resolveRef(root,source);
    if(auto example=schema->get("example"))return *resolveRef(root,example);
    string type=getText(*schema,"type");
    if(type=="array"){Json::Array values;if(auto items=schema->get("items"))values.push_back(sampleFromSchema(root,items,depth+1));return Json(std::move(values));}
    if(type=="object"||schema->get("properties")){Json::Object values;if(auto properties=schema->get("properties");properties&&properties->object())for(const auto& property:*properties->object())values.emplace_back(property.first,sampleFromSchema(root,&property.second,depth+1));return Json(std::move(values));}
    if(type=="integer"||type=="number")return Json(JsonNumber{"0"});if(type=="boolean")return Json(false);return Json(string());
}

string scalarText(const Json* value) {
    if(!value)return {};if(auto text=std::get_if<string>(&value->value))return *text;if(auto boolean=std::get_if<bool>(&value->value))return *boolean?"true":"false";
    if(auto number=std::get_if<JsonNumber>(&value->value))return number->token;return jsonText(*value);
}

string parameterValue(const Json& root,const Json& parameter) {
    if(auto example=parameter.get("example"))return scalarText(example);
    if(auto value=parameter.get("default"))return scalarText(value);
    if(auto schema=resolveRef(root,parameter.get("schema")))if(auto value=schema->get("default"))return scalarText(value);
    return {};
}

string parameterType(const Json& root,const Json& parameter) {
    const Json* schema=resolveRef(root,parameter.get("schema"));string type=schema?getText(*schema,"type"):getText(parameter,"type");
    string format=schema?getText(*schema,"format"):getText(parameter,"format");
    if(equalsIgnoreCase(type,"integer")||equalsIgnoreCase(type,"int")||equalsIgnoreCase(type,"number"))return "number";
    if(equalsIgnoreCase(type,"file")||(equalsIgnoreCase(type,"string")&&equalsIgnoreCase(format,"binary")))return "file";
    return "string";
}
string parameterDescription(const Json& root,const Json& parameter) {
    string description=getText(parameter,"description");if(!description.empty())return description;
    if(const Json* schema=resolveRef(root,parameter.get("schema")))return getText(*schema,"description");return {};
}

const Json* mediaExample(const Json& root,const Json& media) {
    if(auto example=media.get("example"))return resolveRef(root,example);
    const auto* examples=media.get("examples");
    if(!examples||!examples->object()||examples->object()->empty())return nullptr;
    return resolveRef(root,&examples->object()->front().second)->get("value");
}

void appendFormFields(const Json& root,const Json& media,bool multipart,std::vector<KeyValueEntry>& fields) {
    const auto* schema=resolveRef(root,media.get("schema"));
    const auto* properties=schema?schema->get("properties"):nullptr;
    if(properties&&properties->object()){
        for(const auto& [key,property]:*properties->object()){
            const auto* field=resolveRef(root,&property);
            const auto type=getText(*field,"type");
            const bool file=equalsIgnoreCase(type,"file")||
                (equalsIgnoreCase(type,"string")&&equalsIgnoreCase(getText(*field,"format"),"binary"));
            const bool number=equalsIgnoreCase(type,"integer")||equalsIgnoreCase(type,"number");
            const auto* value=field->get("example");
            if(!value)value=field->get("default");
            fields.push_back({true,key,scalarText(value),multipart&&file?"file":number?"number":"string",
                              getText(*field,"description")});
        }
    }
    if(multipart)return;

    // Object examples override values without discarding schema order or descriptions.
    const auto* example=mediaExample(root,media);
    if(!example&&schema)example=schema->get("example");
    if(!example||!example->object())return;
    std::unordered_map<string,size_t> positions;
    for(size_t i=0;i<fields.size();++i)positions.emplace(fields[i].key,i);
    for(const auto& [key,value]:*example->object()){
        const auto found=positions.find(key);
        if(found!=positions.end())fields[found->second].value=scalarText(&value);
        else fields.push_back({true,key,scalarText(&value),"string",{}});
    }
}

bool bodySample(const Json& root,const Json* media,string& output) {
    media=resolveRef(root,media);if(!media)return false;
    if(auto example=mediaExample(root,*media)){output=jsonText(*example);return true;}
    if(auto schema=media->get("schema")){output=jsonText(sampleFromSchema(root,schema));return true;}return false;
}

string folded(string value) {
    for(char& c:value)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

void readParameters(const Json& root,const Json* pathParameters,const Json* operationParameters,
                    RequestContent& request) {
    if(!pathParameters&&!operationParameters)return;
    // Operation parameters replace inherited entries in place. Only HTTP header
    // names are case-insensitive, and each location has its own namespace.
    std::unordered_map<string,size_t> queryPositions,headerPositions;
    for(const auto* parameters:{pathParameters,operationParameters}){
        if(!parameters||!parameters->array())continue;
        for(const auto& unresolved:*parameters->array()){
            const Json* parameter=resolveRef(root,&unresolved);
            if(!parameter)continue;
            const auto where=getText(*parameter,"in"),key=getText(*parameter,"name");
            if(key.empty())continue;
            if(equalsIgnoreCase(where,"body")){
                request.bodyType="JSON";
                string sample;
                if(auto example=parameter->get("example"))sample=jsonText(*example);
                else if(auto schema=parameter->get("schema"))sample=jsonText(sampleFromSchema(root,schema));
                request.body=sample.empty()?"{}":std::move(sample);
                continue;
            }
            const bool query=equalsIgnoreCase(where,"query");
            if(!query&&!equalsIgnoreCase(where,"header"))continue;
            auto& entries=query?request.query:request.headers;
            auto& positions=query?queryPositions:headerPositions;
            const auto [position,added]=positions.try_emplace(query?key:folded(key),entries.size());
            if(added)entries.emplace_back();
            entries[position->second]={true,key,parameterValue(root,*parameter),parameterType(root,*parameter),
                                       parameterDescription(root,*parameter)};
        }
    }
}

void readRequestBody(const Json& root,const Json& operation,RequestContent& request) {
    const auto* body=resolveRef(root,operation.get("requestBody"));
    const auto* content=body?body->get("content"):nullptr;
    if(!content||!content->object()||content->object()->empty())return;
    const Json* multipartMedia=nullptr;
    const Json* jsonMedia=nullptr;
    const Json* encodedMedia=nullptr;
    for(const auto& candidate:*content->object()){
        const auto type=trimText(candidate.first.substr(0,candidate.first.find(';')));
        if(containsIgnoreCase(type,"multipart/form-data"))multipartMedia=&candidate.second;
        else if(!jsonMedia&&containsIgnoreCase(type,"application/json"))jsonMedia=&candidate.second;
        else if(!encodedMedia&&equalsIgnoreCase(type,"application/x-www-form-urlencoded"))encodedMedia=&candidate.second;
    }
    if(multipartMedia||(!jsonMedia&&encodedMedia)){
        const bool multipart=multipartMedia!=nullptr;
        request.bodyType=multipart?"Multipart Form Data":"Form URL Encoded";
        const auto* media=resolveRef(root,multipart?multipartMedia:encodedMedia);
        appendFormFields(root,*media,multipart,request.formFields);
    }else{
        const auto* media=jsonMedia?jsonMedia:&content->object()->front().second;
        string sample;
        if(bodySample(root,media,sample)){
            request.bodyType="JSON";
            request.body=std::move(sample);
        }
    }
}

// The first matching folder and first matching request win, as in the tree.
// Index only the immediate children and the requests of each affected folder.
// Preview and apply build fresh indices so edits made after preview are visible.
template<class Folder>
OpenApiImportSummary processImport(Folder& target,const OpenApiImportPlan& plan,bool overwrite,
                                   std::unordered_set<string>* changedRequests = nullptr) {
    OpenApiImportSummary summary;
    std::unordered_map<string,Folder*> children;
    children.reserve(target.children.size());
    for(const auto& child:target.children)children.try_emplace(folded(child->name),child.get());
    for(const auto& group:plan.groups){
        Folder* folder=&target;
        if(!group.tag.empty()){
            auto found=children.find(folded(group.tag));
            if(found!=children.end())folder=found->second;
            else if constexpr(std::is_const_v<Folder>){
                summary.added+=static_cast<int>(group.requestIndices.size());
                continue;
            }else{
                auto child=std::make_unique<ApiFolder>();
                child->id=newId();
                child->name=group.tag;
                folder=child.get();
                target.children.push_back(std::move(child));
            }
        }
        // Unlike duplicates within a document, existing URLs are case-sensitive.
        std::unordered_map<string,size_t> existing;
        existing.reserve(folder->requests.size());
        for(size_t i=0;i<folder->requests.size();++i){
            const auto& request=*folder->requests[i];
            existing.try_emplace(folded(request.method)+"|"+request.url,i);
        }
        for(const auto index:group.requestIndices){
            const auto& request=plan.requests[index];
            const auto match=existing.find(folded(request.method)+"|"+request.url);
            if(match==existing.end()){
                ++summary.added;
                if constexpr(!std::is_const_v<Folder>){
                    auto added=std::make_unique<ApiRequest>();
                    added->id=newId();
                    request.apply(*added);
                    if (changedRequests) changedRequests->insert(added->id);
                    folder->requests.push_back(std::move(added));
                }
            }else if(overwrite){
                ++summary.overwritten;
                if constexpr(!std::is_const_v<Folder>){
                    auto& updated = *folder->requests[match->second];
                    request.apply(updated);
                    if (changedRequests) changedRequests->insert(updated.id);
                }
            }else ++summary.skipped;
        }
    }
    return summary;
}
}

bool prepareOpenApiImport(const string& document,OpenApiImportPlan& plan,wstring& error,
                          const string& sourceUrl,const std::atomic<bool>* cancel) {
    plan={};
    error.clear();
    const auto cancelled=[&](){return cancel&&cancel->load(std::memory_order_relaxed);};
    if(cancelled())return false;
    Json root;
    if(!Parser(document).parse(root)||!root.object()){error=L"OpenAPI 文档不是有效的 JSON。";return false;}
    const bool openApi=root.get("openapi")!=nullptr;
    if(!openApi&&getText(root,"swagger").rfind("2.",0)!=0){error=L"文档中未找到 openapi 或 swagger 版本字段。";return false;}
    const auto* paths=root.get("paths");
    if(!paths||!paths->object()){error=L"文档中未找到 paths 节点。";return false;}
    string baseUrl;
    if(openApi){
        if(auto servers=root.get("servers");servers&&servers->array()&&!servers->array()->empty())
            baseUrl=getText(servers->array()->front(),"url");
    }else{
        string scheme="https";
        if(auto schemes=root.get("schemes");schemes&&schemes->array()&&!schemes->array()->empty())
            scheme=schemes->array()->front().text("https");
        const auto host=getText(root,"host"),basePath=getText(root,"basePath");
        baseUrl=host.empty()?basePath:scheme+"://"+host+basePath;
    }
    baseUrl=resolveImportBase(baseUrl,sourceUrl);
    OpenApiImportPlan pending;
    pending.requests.reserve(paths->object()->size());
    std::unordered_map<string,size_t> groups;
    std::vector<std::unordered_set<string>> seen;
    const char* methods[]={"get","post","put","patch","delete","head","options"};
    for(const auto& path:*paths->object()){
        if(cancelled())return false;
        const auto* operations=path.second.object();
        if(!operations)continue;
        const auto* parameters=path.second.get("parameters");
        for(const auto& entry:*operations){
            const auto method=folded(entry.first);
            if(std::find(std::begin(methods),std::end(methods),method)==std::end(methods))continue;
            const auto* operation=resolveRef(root,&entry.second);
            if(!operation||!operation->object())continue;

            const string url=combineUrl(baseUrl,path.first);
            const string key=method+"|"+folded(url);
            bool include=false;
            auto addTag=[&](const string& tag){
                const auto [it,created]=groups.try_emplace(folded(tag),pending.groups.size());
                if(created){
                    pending.groups.push_back({tag,{}});
                    seen.emplace_back();
                }
                const auto group=it->second;
                if(seen[group].insert(key).second){
                    pending.groups[group].requestIndices.push_back(pending.requests.size());
                    include=true;
                }
            };
            bool tagged=false;
            if(const auto* tags=operation->get("tags");tags&&tags->array()){
                for(const auto& tag:*tags->array()){
                    auto name=trimText(tag.text());
                    if(name.empty())continue;
                    tagged=true;
                    addTag(name);
                }
            }
            if(!tagged)addTag({});
            if(!include)continue;

            auto& request=pending.requests.emplace_back();
            request.method=normalizedMethod(method);
            request.url=url;
            request.bodyType="None";
            const auto fallback=request.method+" "+path.first;
            request.name=trimText(getText(*operation,"summary",getText(*operation,"operationId",getText(*operation,"description",fallback))));
            if(request.name.empty())request.name=fallback;
            readParameters(root,parameters,operation->get("parameters"),request);
            if(openApi)readRequestBody(root,*operation,request);
        }
    }
    if(cancelled())return false;
    plan=std::move(pending);
    return true;
}

OpenApiImportSummary previewOpenApiImport(const ApiFolder& target,const OpenApiImportPlan& plan) {
    return processImport(target,plan,false);
}

OpenApiImportSummary applyOpenApiImport(ApiFolder& target,const OpenApiImportPlan& plan,bool overwrite,
                                        std::unordered_set<string>* changedRequests) {
    return processImport(target,plan,overwrite,changedRequests);
}

bool importOpenApiJson(ApiFolder& target,const string& document,bool overwrite,OpenApiImportSummary& summary,
                       wstring& error,const string& sourceUrl) {
    OpenApiImportPlan plan;
    if(!prepareOpenApiImport(document,plan,error,sourceUrl))return false;
    const auto applied=applyOpenApiImport(target,plan,overwrite);
    summary.added+=applied.added;
    summary.overwritten+=applied.overwritten;
    summary.skipped+=applied.skipped;
    summary.skippedOperations+=applied.skippedOperations;
    return true;
}
