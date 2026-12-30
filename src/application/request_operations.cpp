#include "application/request_operations.h"
#include "platform/identity.h"

#include "domain/normalization.h"
#include <algorithm>

std::string resolveEnvironmentUrl(const std::string& address,const std::string& host) {
    auto url=trimText(address);
    if(host.empty()||url.empty())return url;
    auto scheme=url.find("://");
    if(scheme!=std::string::npos&&scheme==url.find_first_of(":/?#")){
        auto protocol=url.substr(0,scheme);
        if(!equalsIgnoreCase(protocol,"http")&&!equalsIgnoreCase(protocol,"https"))return {};
        auto end=url.find_first_of("/?#",scheme+3);
        if(end==scheme+3||url.size()==scheme+3)return {};
        url=end==std::string::npos?"/":url.substr(end);
    }
    return host+(url.front()=='/'?"":"/")+url;
}

// A note (and the default "string" type filled in by the editor) belongs in
// the saved draft, but neither changes a sent parameter. Preserve duplicate
// order and distinguish multipart file uploads from literal text.
static bool sameSentFields(const std::vector<KeyValueEntry>& sent,
                           const std::vector<KeyValueEntry>& current, bool multipart=false) {
    const auto active=[](const KeyValueEntry& row) {
        return row.enabled && !row.key.empty();
    };
    auto a=sent.begin(), b=current.begin();
    for (;;) {
        a=std::find_if(a,sent.end(),active);
        b=std::find_if(b,current.end(),active);
        if (a==sent.end() || b==current.end()) return a==sent.end() && b==current.end();
        if (a->key!=b->key || a->value!=b->value) return false;
        if (multipart && equalsIgnoreCase(a->type,"file")!=equalsIgnoreCase(b->type,"file")) return false;
        ++a;
        ++b;
    }
}

bool sameRequestForResponse(const RequestSnapshot& sent, const RequestSnapshot& current) {
    if (sent.method!=current.method || sent.url!=current.url || sent.bodyType!=current.bodyType ||
        !sameSentFields(sent.query,current.query) || !sameSentFields(sent.headers,current.headers)) return false;
    const bool multipart=sent.bodyType=="Multipart Form Data";
    if (multipart || sent.bodyType=="Form URL Encoded")
        return sameSentFields(sent.formFields,current.formFields,multipart);
    return sent.bodyType=="None" || sent.body==current.body;
}

std::unique_ptr<ApiRequest> cloneRequest(const ApiRequest& source) {
    auto result=std::make_unique<ApiRequest>();
    result->id=newId();result->name=source.name+" - 副本";result->method=source.method;result->url=source.url;
    result->query=source.query;result->headers=source.headers;result->bodyType=source.bodyType;result->body=source.body;result->formFields=source.formFields;
    result->cases.reserve(source.cases.size());
    for(const auto& item:source.cases){
        // Share the immutable response (or its versioned reader) until save.
        auto copy=std::make_unique<ApiRequestCase>(*item);
        copy->id=newId();
        result->cases.push_back(std::move(copy));
    }
    return result;
}
