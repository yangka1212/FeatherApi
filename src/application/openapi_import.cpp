#include "application/openapi_import.h"
#include "domain/normalization.h"
#include "json/detail/value.h"
#include "platform/identity.h"
#include <algorithm>
#include <string_view>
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

// An absent or empty servers list inherits the enclosing scope. Relative
// overrides use the document origin, just like a top-level server URL.
string serverBase(const Json& scope,const string& sourceUrl) {
    const auto* servers=scope.get("servers");
    if(!servers||!servers->array()||servers->array()->empty())return {};
    auto url=trimText(getText(servers->array()->front(),"url"));
    return url.empty()?string{}:resolveImportBase(std::move(url),sourceUrl);
}

// Only reference lookup needs an index. The parsed document stays immutable,
// so names and values can be borrowed until this import finishes.
struct ImportSource {
    using Index=std::unordered_map<std::string_view,const Json*>;
    const Json& document;
    std::unordered_map<const Json*,Index> indices;

    explicit ImportSource(const Json& source):document(source) {}

    const Json* lookup(const Json* parent,const string& name) {
        constexpr size_t indexThreshold=64;
        const auto* entries=parent->object();
        if(!entries||entries->size()<indexThreshold)return parent->get(name.c_str());
        // Large paths, shared parameters and schemas all use JSON pointers.
        const auto [slot,created]=indices.try_emplace(parent);
        auto& index=slot->second;
        if(created){
            index.reserve(entries->size());
            for(const auto& [key,value]:*entries)index.emplace(key,&value);
        }
        const auto found=index.find(name);
        return found==index.end()?nullptr:found->second;
    }
};

const Json* referenceTarget(ImportSource& root,const Json& reference) {
    const auto path=reference.text();
    if(path.rfind("#/",0)!=0)return nullptr;
    const Json* current=&root.document;
    string segment;
    for(size_t pos=2;pos<=path.size();++pos){
        segment.clear();
        // Decode each escape once. In particular, "~00" names a literal "~0".
        while(pos<path.size()&&path[pos]!='/'){
            char c=path[pos++];
            if(c=='~'&&pos<path.size()&&(path[pos]=='0'||path[pos]=='1'))
                c=path[pos++]=='0'?'~':'/';
            segment+=c;
        }
        current=root.lookup(current,segment);
        if(!current)return nullptr;
    }
    return current;
}

constexpr size_t maxRefHops=17;

const Json* resolveRef(ImportSource& root,const Json* value) {
    for(size_t hop=0;value&&hop<maxRefHops;++hop){
        const auto* reference=value->get("$ref");
        if(!reference)break;
        const auto* target=referenceTarget(root,*reference);
        if(!target)break;
        value=target;
    }
    return value;
}

const Json* resolveOperationObject(ImportSource& root,const Json& source) {
    const auto* resolved=resolveRef(root,&source);
    // resolveRef leaves the reference intact for missing, external or cyclic
    // references. Such a placeholder cannot describe an operation.
    return resolved->object()&&!resolved->get("$ref")?resolved:nullptr;
}

Json sampleFromSchema(ImportSource& root,const Json* source,int depth=0) {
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

string parameterValue(const Json& parameter,const Json* schema) {
    if(auto example=parameter.get("example"))return scalarText(example);
    if(auto value=parameter.get("default"))return scalarText(value);
    if(schema)if(auto value=schema->get("default"))return scalarText(value);
    return {};
}

string parameterType(const Json& definition) {
    const auto type=getText(definition,"type"),format=getText(definition,"format");
    if(equalsIgnoreCase(type,"integer")||equalsIgnoreCase(type,"int")||equalsIgnoreCase(type,"number"))return "number";
    if(equalsIgnoreCase(type,"file")||(equalsIgnoreCase(type,"string")&&equalsIgnoreCase(format,"binary")))return "file";
    return "string";
}
string parameterDescription(const Json& parameter,const Json* schema) {
    string description=getText(parameter,"description");if(!description.empty())return description;
    return schema?getText(*schema,"description"):string{};
}

const Json* mediaExample(ImportSource& root,const Json& media) {
    if(auto example=media.get("example"))return resolveRef(root,example);
    const auto* examples=media.get("examples");
    if(!examples||!examples->object()||examples->object()->empty())return nullptr;
    return resolveRef(root,&examples->object()->front().second)->get("value");
}

void appendFormFields(ImportSource& root,const Json& media,bool multipart,std::vector<KeyValueEntry>& fields) {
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

void setContentType(RequestContent& request,const string& mediaType) {
    if(mediaType.empty()||mediaType.find_first_of("\r\n\0",0,3)!=string::npos)return;
    for(auto& header:request.headers){
        if(equalsIgnoreCase(trimText(header.key),"Content-Type")){
            header.value=mediaType;
            return;
        }
    }
    request.headers.push_back({true,"Content-Type",mediaType,"string",{}});
}

string folded(string value) {
    for(char& c:value)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

// Process the referenced path first so nearer aliases can override individual
// methods and parameters without losing unrelated declarations.
struct PathItem {
    std::vector<const Json*> parameters;
    std::vector<std::pair<string,const Json*>> operations;
    string base;

    bool read(ImportSource& root,const Json& path,bool openApi,const string& sourceUrl) {
        parameters.clear();
        operations.clear();
        base.clear();
        const Json* layers[maxRefHops+1];
        size_t count=0;
        const auto* item=&path;
        bool resolved=false;
        while(item&&item->object()&&count<=maxRefHops){
            if(std::find(layers,layers+count,item)!=layers+count)break;
            layers[count++]=item;
            const auto* reference=item->get("$ref");
            if(!reference){resolved=true;break;}
            if(count>maxRefHops)break;
            item=referenceTarget(root,*reference);
        }
        const char* methods[]={"get","post","put","patch","delete","head","options"};
        while(count){
            const auto* layer=layers[--count];
            if(const auto* params=layer->get("parameters"))parameters.push_back(params);
            if(openApi){
                auto server=serverBase(*layer,sourceUrl);
                if(!server.empty())base=std::move(server);
            }
            for(const auto& [name,operation]:*layer->object()){
                const auto method=folded(name);
                if(std::find(std::begin(methods),std::end(methods),method)==std::end(methods))continue;
                const auto found=std::find_if(operations.begin(),operations.end(),
                    [&](const auto& entry){return entry.first==method;});
                if(found==operations.end())operations.emplace_back(method,&operation);
                else found->second=&operation;
            }
        }
        return resolved;
    }
};

void readParameters(ImportSource& root,const std::vector<const Json*>& pathParameters,const Json* operationParameters,
                    RequestContent& request) {
    if(pathParameters.empty()&&!operationParameters)return;
    // Operation parameters replace inherited entries in place. Only HTTP header
    // names are case-insensitive, and each location has its own namespace.
    std::unordered_map<string,size_t> queryPositions,headerPositions;
    for(size_t i=0;i<=pathParameters.size();++i){
        const auto* parameters=i<pathParameters.size()?pathParameters[i]:operationParameters;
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
            const auto* schema=resolveRef(root,parameter->get("schema"));
            entries[position->second]={true,key,parameterValue(*parameter,schema),parameterType(schema?*schema:*parameter),
                                       parameterDescription(*parameter,schema)};
        }
    }
}

// Higher values take precedence when an operation offers multiple encodings.
enum class BodyMedia { Other, Wildcard, Text, Form, SuffixJson, Json, Multipart };

BodyMedia bodyMedia(const string& name) {
    const auto type=folded(trimText(name.substr(0,name.find(';'))));
    if(type=="multipart/form-data")return BodyMedia::Multipart;
    if(type=="application/json")return BodyMedia::Json;
    if(type.find('*')!=string::npos)return BodyMedia::Wildcard;
    if(type.size()>5&&type.compare(type.size()-5,5,"+json")==0)return BodyMedia::SuffixJson;
    if(type=="application/x-www-form-urlencoded")return BodyMedia::Form;
    if(type.rfind("text/",0)==0||type=="application/xml"||
       (type.size()>4&&type.compare(type.size()-4,4,"+xml")==0))return BodyMedia::Text;
    return BodyMedia::Other;
}

void readRequestBody(ImportSource& root,const Json& operation,RequestContent& request) {
    const auto* body=resolveRef(root,operation.get("requestBody"));
    const auto* content=body?body->get("content"):nullptr;
    if(!content||!content->object()||content->object()->empty())return;
    const auto* selected=&content->object()->front();
    auto kind=BodyMedia::Other;
    for(const auto& candidate:*content->object()){
        const auto format=bodyMedia(candidate.first);
        if(format>kind){
            kind=format;
            selected=&candidate;
        }
    }
    const auto* media=resolveRef(root,&selected->second);
    if(kind==BodyMedia::Multipart||kind==BodyMedia::Form){
        const bool multipart=kind==BodyMedia::Multipart;
        request.bodyType=multipart?"Multipart Form Data":"Form URL Encoded";
        appendFormFields(root,*media,multipart,request.formFields);
        return;
    }

    const auto* sample=mediaExample(root,*media);
    const auto* schema=media->get("schema");
    if(kind==BodyMedia::Json||kind==BodyMedia::SuffixJson||kind==BodyMedia::Wildcard){
        if(kind==BodyMedia::Wildcard&&!sample&&!schema)return;
        request.bodyType="JSON";
        if(sample)request.body=jsonText(*sample);
        else if(schema)request.body=jsonText(sampleFromSchema(root,schema));
        if(kind==BodyMedia::SuffixJson)setContentType(request,trimText(selected->first));
        return;
    }

    // A text or XML example is already the wire representation. Do not
    // introduce JSON quotes, escapes or a generated JSON object for it.
    if(!sample&&schema){
        schema=resolveRef(root,schema);
        sample=schema->get("example");
        if(!sample)sample=schema->get("default");
    }
    request.bodyType="Raw";
    if(sample&&!sample->array()&&!sample->object())request.body=scalarText(sample);
    setContentType(request,trimText(selected->first));
}

// The first matching folder and first matching request win, as in the tree.
// Index only the immediate children and the requests of each affected folder.
// Preview and apply build fresh indices so edits made after preview are visible.
template<class Folder>
OpenApiImportSummary processImport(Folder& target,const OpenApiImportPlan& plan,bool overwrite,
                                   std::unordered_set<string>* changedRequests = nullptr) {
    OpenApiImportSummary summary;
    summary.skippedOperations=plan.skippedOperations;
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
    const bool parsed=document.compare(0,3,"\xEF\xBB\xBF")==0
        ? Parser(document.substr(3)).parse(root) : Parser(document).parse(root);
    if(!parsed||!root.object()){error=L"OpenAPI 文档不是有效的 JSON。";return false;}
    const bool openApi=root.get("openapi")!=nullptr;
    if(!openApi&&getText(root,"swagger").rfind("2.",0)!=0){error=L"文档中未找到 openapi 或 swagger 版本字段。";return false;}
    const auto* paths=root.get("paths");
    if(!paths||!paths->object()){error=L"文档中未找到 paths 节点。";return false;}
    string baseUrl;
    if(openApi){
        baseUrl=serverBase(root,sourceUrl);
        if(baseUrl.empty())baseUrl=sourceOrigin(sourceUrl);
    }else{
        string scheme="https";
        if(auto schemes=root.get("schemes");schemes&&schemes->array()&&!schemes->array()->empty())
            scheme=schemes->array()->front().text("https");
        const auto host=getText(root,"host"),basePath=getText(root,"basePath");
        baseUrl=resolveImportBase(host.empty()?basePath:scheme+"://"+host+basePath,sourceUrl);
    }
    ImportSource source(root);
    OpenApiImportPlan pending;
    pending.requests.reserve(paths->object()->size());
    std::unordered_map<string,size_t> groups;
    std::vector<std::unordered_set<string>> seen;
    PathItem pathItem;
    for(const auto& path:*paths->object()){
        if(cancelled())return false;
        if(!path.second.object())continue;
        // Count a broken path reference once, but keep its local methods.
        if(!pathItem.read(source,path.second,openApi,sourceUrl))++pending.skippedOperations;
        const auto& inheritedBase=pathItem.base.empty()?baseUrl:pathItem.base;
        for(const auto& [method,entry]:pathItem.operations){
            const auto* operation=resolveOperationObject(source,*entry);
            if(!operation){++pending.skippedOperations;continue;}

            const auto operationBase=openApi?serverBase(*operation,sourceUrl):string{};
            const string url=combineUrl(operationBase.empty()?inheritedBase:operationBase,path.first);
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
            readParameters(source,pathItem.parameters,operation->get("parameters"),request);
            if(openApi)readRequestBody(source,*operation,request);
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
