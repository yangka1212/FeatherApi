#pragma once

#include "domain/models.h"
#include <bitset>
#include <cstdint>
#include <map>
#include <string_view>
#include <tuple>
#include <cwctype>

inline bool sameEntries(const std::vector<KeyValueEntry>& a, const std::vector<KeyValueEntry>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tie(a[i].enabled,a[i].key,a[i].value,a[i].type,a[i].description) !=
            std::tie(b[i].enabled,b[i].key,b[i].value,b[i].type,b[i].description)) return false;
    return true;
}

// A copyable editing baseline. IDs and child cases are deliberately not edited.
struct RequestContent {
    std::string name, method, url, bodyType;
    RequestBody body;
    std::vector<KeyValueEntry> query, headers, formFields;
    // Copy directly into a draft or save row. A temporary baseline would
    // duplicate all three lists before copying them to the destination.
    template<class Source, class Target> static void copyFields(const Source& source, Target& target) {
        target.name=source.name;
        target.method=source.method;
        target.url=source.url;
        target.bodyType=source.bodyType;
        target.body=source.body;
        target.query=source.query;
        target.headers=source.headers;
        target.formFields=source.formFields;
    }
    template<class T> static RequestContent from(const T& r) {
        return {r.name,r.method,r.url,r.bodyType,r.body,r.query,r.headers,r.formFields};
    }
    template<class T> void apply(T& r) const { copyFields(*this,r); }
    template<class T> bool matches(const T& r) const {
        return std::tie(name,method,url,bodyType,body)==std::tie(r.name,r.method,r.url,r.bodyType,r.body) &&
            sameEntries(query,r.query)&&sameEntries(headers,r.headers)&&sameEntries(formFields,r.formFields);
    }
    bool operator==(const RequestContent& r) const { return matches(r); }
};

struct CaseContent {
    RequestContent request;
    std::string summary;
    ResponseBody responseBody;
    std::vector<KeyValueEntry> headers;
    static CaseContent from(const ApiRequestCase& c) {
        return {RequestContent::from(c),c.responseSummary,c.responseBody,c.responseHeaders};
    }
    void apply(ApiRequestCase& c) const {
        request.apply(c);c.responseSummary=summary;c.responseBody=responseBody;c.responseHeaders=headers;
    }
    bool operator==(const CaseContent& c) const {
        return request==c.request&&summary==c.summary&&responseBody==c.responseBody&&sameEntries(headers,c.headers);
    }
    bool matches(const ApiRequestCase& c) const {
        return request.matches(c) && summary == c.responseSummary && responseBody == c.responseBody &&
               sameEntries(headers, c.responseHeaders);
    }
};

struct WorkspaceContent {
    std::map<std::string,RequestContent> requests;
    std::map<std::string,CaseContent> cases;
    std::vector<std::string> catalog;
    void add(const ApiFolder& f) {
        catalog.insert(catalog.end(),{"folder",f.id,f.name});
        for (const auto& child:f.children) add(*child);
        for (const auto& r:f.requests) {
            catalog.insert(catalog.end(),{"request",r->id});requests.emplace(r->id,RequestContent::from(*r));
            for (const auto& c:r->cases) {catalog.insert(catalog.end(),{"case",c->id});cases.emplace(c->id,CaseContent::from(*c));}
            catalog.push_back("end-request");
        }
        catalog.push_back("end-folder");
    }
    static WorkspaceContent from(const AppData& data) {
        WorkspaceContent result;
        for(const auto& folder:data.folders)result.add(*folder);return result;
    }
    bool operator==(const WorkspaceContent& c) const {return requests==c.requests&&cases==c.cases&&catalog==c.catalog;}
    bool matches(const AppData& data) const;
};

struct EntryCell {int row, column;};
// A negative row means leave the grid; the final blank row never creates another blank row.
inline EntryCell nextEntryCell(int row,int column,int count,bool backwards) {
    int index=row*4+column-1+(backwards?-1:1);
    return index<0||index>=count*4?EntryCell{-1,backwards?-1:1}:EntryCell{index/4,index%4+1};
}

// Sparse results store offsets. For dense results each bit marks a match
// start and each block counts all matches before it, for indexed navigation.
class MatchPositions {
public:
    bool empty() const { return size() == 0; }
    size_t size() const { return blocks_.empty() ? offsets_.size() : total_; }
    size_t front() const { return (*this)[0]; }
    size_t back() const { return (*this)[size() - 1]; }
    size_t operator[](size_t index) const;
    size_t indexOf(size_t position) const;
    void appendRange(size_t first, size_t last, std::vector<size_t>& output) const;
    size_t allocatedBytes() const {
        return offsets_.capacity() * sizeof(uint32_t) + blocks_.capacity() * sizeof(Block);
    }

private:
    friend struct ResponseMatches;
    void build(std::wstring_view text, std::wstring_view query);
    static constexpr size_t width = 512;
    struct Block {
        std::bitset<width> hits;
        size_t before = 0;
    };
    std::vector<uint32_t> offsets_;
    std::vector<Block> blocks_;
    size_t total_ = 0;
};

struct ResponseMatches {
    MatchPositions positions;
    bool indexed() const { return indexed_; }
    void setText(std::wstring content);
    void search(std::wstring query);
private:
    std::wstring text_;
    bool indexed_ = false;
};

int tabSelectionAfterClose(int selectedIndex, int closedIndex, int tabCountBeforeClose);
bool listCheckboxStateChanged(unsigned oldState, unsigned newState);
