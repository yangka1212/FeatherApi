#pragma once

#include "domain/models.h"
#include "platform/windows.h"
#include <commctrl.h>
#include <memory>
#include <unordered_set>

struct NodeRef {
    enum class Kind { Folder, Request, Case } kind;
    void* value;
    ApiFolder* ownerFolder;
    ApiRequest* ownerRequest;
    size_t parent;
    HTREEITEM item{};
    HTREEITEM lastChild{}, insertAfter{};
    bool searchHit = false, included = false, expand = false, syncExpansion = false, removed = false;
    std::wstring searchHint;
};

class SidebarTree {
public:
    void reset(HWND tree, const AppData& data);
    void insertFolder(ApiFolder* parent, ApiFolder& folder);
    void insertRequest(ApiFolder& folder, ApiRequest& request, ApiRequest* before = nullptr);
    void mergeImport(ApiFolder& folder, const std::unordered_set<std::string>& changed);
    void appendCase(ApiRequest& request, ApiRequestCase& item);
    void removeBranch(const void* value);
    bool updateUnfilteredName(HWND tree, const NodeRef& row) const;
    void markEdited(const void* value) { edits_.insert(value); }
    bool hasEdits() const { return !edits_.empty() || !removed_.empty(); }
    bool needsReset() const { return missingParent_; }
    void syncFolderExpansion(HWND tree) const;
    HTREEITEM find(NodeRef::Kind kind, const void* value) const;
    struct View {
        HTREEITEM firstVisible{}, previousSelection{};
    };
    View render(HWND tree, const std::wstring& query, const std::unordered_set<std::string>& expanded,
                bool newQuery);
private:
    struct SearchText {
        std::wstring name, url, previousHint;
        bool matched = false, wasFirstVisible = false, wasSelected = false;
    };
    // TreeView lParam and the current selection keep pointers to these rows.
    // Preorder keeps each branch contiguous. Moving a pointer in the index
    // does not move the row referenced by the native tree.
    using Rows = std::vector<std::unique_ptr<NodeRef>>;
    Rows nodes_, removed_;
    bool missingParent_ = false;
    std::vector<SearchText> text_;
    std::unordered_set<const void*> edits_;
    size_t indexOf(const void* value) const;
    size_t branchEnd(size_t index) const;
    void insert(size_t pos, Rows rows);
    void addFolder(Rows& rows, size_t offset, size_t parent, ApiFolder& folder);
    void addRequest(Rows& rows, size_t offset, size_t parent, ApiFolder& folder, ApiRequest& request);
    void match(HWND tree, const std::wstring& query, bool newQuery);
    void disambiguate();
};
