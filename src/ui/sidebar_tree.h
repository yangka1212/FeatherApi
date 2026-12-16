#pragma once

#include "domain/models.h"
#include "platform/windows.h"
#include <commctrl.h>
#include <unordered_set>

struct NodeRef {
    enum class Kind { Folder, Request, Case } kind;
    void* value;
    ApiFolder* ownerFolder;
    ApiRequest* ownerRequest;
    size_t parent;
    HTREEITEM item{};
    HTREEITEM lastChild{};
    bool searchHit = false, included = false, expand = false, newChild = false;
    std::wstring searchHint;
};

// Row addresses are stable between structural edits. The native tree only
// holds pointers into this vector after the complete hierarchy has been built.
class SidebarTree {
public:
    void reset(HWND tree, const AppData& data);
    void markEdited(const void* value) { edits_.insert(value); }
    bool hasEdits() const { return !edits_.empty(); }
    const std::vector<NodeRef>& nodes() const { return nodes_; }
    HTREEITEM find(NodeRef::Kind kind, const void* value) const;
    void render(HWND tree, const std::wstring& query, const std::unordered_set<std::string>& expanded,
                bool newQuery);
private:
    struct SearchText {
        std::wstring name, url, previousHint;
        bool matched = false;
    };
    std::vector<NodeRef> nodes_;
    std::vector<SearchText> text_;
    std::unordered_set<const void*> edits_;
    void add(ApiFolder& folder, size_t parent);
    void match(const std::wstring& query, bool newQuery);
    void disambiguate();
};
