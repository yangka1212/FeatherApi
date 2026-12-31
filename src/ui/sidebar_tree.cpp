#include "ui/sidebar_tree.h"
#include "platform/encoding.h"
#include <shlwapi.h>
#include <winhttp.h>
#include <algorithm>
#include <iterator>
#include <string_view>
#include <unordered_map>

using std::string;
using std::wstring;
using Kind = NodeRef::Kind;

namespace {
HTREEITEM firstSurvivingRow(HWND tree) {
    TVITEMW top{};
    top.mask = TVIF_PARAM;
    top.hItem = TreeView_GetFirstVisible(tree);
    while (top.hItem && TreeView_GetItem(tree, &top)) {
        const auto* row = reinterpret_cast<const NodeRef*>(top.lParam);
        if (row && !row->removed && row->included) return top.hItem;
        top.hItem = TreeView_GetNextVisible(tree, top.hItem);
    }
    return nullptr;
}

void removeRow(HWND tree, NodeRef& row) {
    if (!row.item) return;
    if (TreeView_GetSelection(tree) == row.item) TreeView_SelectItem(tree, nullptr);
    TreeView_DeleteItem(tree, row.item);
    row.item = nullptr;
}

bool setLabel(HWND tree, HTREEITEM item, wstring label) {
    TVITEMW info{};
    info.mask = TVIF_TEXT;
    info.hItem = item;
    info.pszText = label.data();
    return TreeView_SetItem(tree, &info) != FALSE;
}

const string& nameOf(const NodeRef& row) {
    if (row.kind == Kind::Folder) return row.ownerFolder->name;
    if (row.kind == Kind::Request) return row.ownerRequest->name;
    return static_cast<ApiRequestCase*>(row.value)->name;
}

wstring pathOnly(const wstring& url) {
    auto path = url.substr(0, url.find_first_of(L"?#"));
    const auto scheme = path.find(L"://");
    if (scheme == wstring::npos) return path;
    const auto slash = path.find(L'/', scheme + 3);
    return slash == wstring::npos ? L"/" : path.substr(slash);
}

void addHost(const wstring& url, wstring& path) {
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || !parts.dwHostNameLength) return;
    wstring host(parts.lpszHostName, parts.dwHostNameLength);
    if (parts.nPort != (parts.nScheme == INTERNET_SCHEME_HTTPS ? 443 : 80))
        host += L":" + std::to_wstring(parts.nPort);
    path.insert(0, host);
}
}

void SidebarTree::addFolder(Rows& rows, size_t offset, size_t parent, ApiFolder& folder) {
    const size_t index = offset + rows.size();
    rows.push_back(std::make_unique<NodeRef>(NodeRef{Kind::Folder, &folder, &folder, nullptr, parent}));
    for (auto& child : folder.children) addFolder(rows, offset, index, *child);
    for (auto& request : folder.requests) addRequest(rows, offset, index, folder, *request);
}

void SidebarTree::addRequest(Rows& rows, size_t offset, size_t parent, ApiFolder& folder, ApiRequest& request) {
    const size_t index = offset + rows.size();
    rows.push_back(std::make_unique<NodeRef>(NodeRef{Kind::Request, &request, &folder, &request, parent}));
    for (auto& item : request.cases)
        rows.push_back(std::make_unique<NodeRef>(NodeRef{Kind::Case, item.get(), &folder, &request, index}));
}

void SidebarTree::reset(HWND tree, const AppData& data) {
    TreeView_DeleteAllItems(tree);
    nodes_.clear();
    removed_.clear();
    missingParent_ = false;
    text_.clear();
    edits_.clear();
    for (auto& root : data.folders) addFolder(nodes_, 0, wstring::npos, *root);
}

size_t SidebarTree::indexOf(const void* value) const {
    for (size_t i = 0; i < nodes_.size(); ++i)
        if (nodes_[i]->value == value) return i;
    return wstring::npos;
}

size_t SidebarTree::branchEnd(size_t index) const {
    size_t end = index + 1;
    while (end < nodes_.size() && nodes_[end]->parent != wstring::npos && nodes_[end]->parent >= index) ++end;
    return end;
}

void SidebarTree::insert(size_t pos, Rows rows) {
    for (auto& row : rows) markEdited(row->value);
    for (size_t i = pos; i < nodes_.size(); ++i) {
        auto& parent = nodes_[i]->parent;
        if (parent != wstring::npos && parent >= pos) parent += rows.size();
    }
    if (!text_.empty()) text_.insert(text_.begin() + pos, rows.size(), SearchText{});
    nodes_.insert(nodes_.begin() + pos, std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
}

void SidebarTree::insertFolder(ApiFolder* parent, ApiFolder& folder) {
    const size_t owner = parent ? indexOf(parent) : wstring::npos;
    if (parent && owner == wstring::npos) { missingParent_ = true; return; }
    size_t pos = nodes_.size();
    // Child folders come before the parent's requests.
    if (parent) pos = parent->requests.empty() ? branchEnd(owner) : indexOf(parent->requests.front().get());
    if (pos == wstring::npos) { missingParent_ = true; return; }
    Rows rows;
    addFolder(rows, pos, owner, folder);
    insert(pos, std::move(rows));
}

void SidebarTree::insertRequest(ApiFolder& folder, ApiRequest& request, ApiRequest* before) {
    const size_t owner = indexOf(&folder);
    if (owner == wstring::npos) { missingParent_ = true; return; }
    const size_t pos = before ? indexOf(before) : branchEnd(owner);
    if (pos == wstring::npos) { missingParent_ = true; return; }
    Rows rows;
    addRequest(rows, pos, owner, folder, request);
    insert(pos, std::move(rows));
}

void SidebarTree::mergeImport(ApiFolder& folder, const std::unordered_set<string>& changed) {
    const size_t root = indexOf(&folder);
    if (root == wstring::npos) { missingParent_ = true; return; }
    // Import only appends folders and requests or updates fields in place.
    // Merge each run of additions together, skipping intact case subtrees.
    const auto merge = [&](auto&& self, size_t owner, ApiFolder& parent) -> size_t {
        size_t pos = owner + 1;
        Rows additions;
        auto flush = [&] {
            if (additions.empty()) return;
            const size_t count = additions.size();
            insert(pos, std::move(additions));
            additions.clear();
            pos += count;
        };
        for (auto& child : parent.children) {
            if (pos < nodes_.size() && nodes_[pos]->value == child.get()) pos = self(self, pos, *child);
            else addFolder(additions, pos, owner, *child);
        }
        flush();
        for (auto& request : parent.requests) {
            if (pos < nodes_.size() && nodes_[pos]->value == request.get()) {
                if (changed.count(request->id)) markEdited(request.get());
                pos = branchEnd(pos);
            } else addRequest(additions, pos, owner, parent, *request);
        }
        flush();
        return pos;
    };
    merge(merge, root, folder);
}

void SidebarTree::appendCase(ApiRequest& request, ApiRequestCase& item) {
    const size_t owner = indexOf(&request);
    if (owner == wstring::npos) { missingParent_ = true; return; }
    Rows rows;
    rows.push_back(std::make_unique<NodeRef>(NodeRef{Kind::Case, &item, nodes_[owner]->ownerFolder, &request, owner}));
    insert(branchEnd(owner), std::move(rows));
}

void SidebarTree::removeBranch(const void* value) {
    const size_t pos = indexOf(value);
    if (pos == wstring::npos) return;
    const size_t end = branchEnd(pos);
    // The native control deletes descendants with their parent. Keep their
    // lParams alive through the deletion notifications, including on moves.
    for (size_t i = pos; i < end; ++i) {
        auto& row = *nodes_[i];
        // If the pre-search top row is deleted, return to the next branch
        // when the search is cleared, even if it is currently filtered out.
        if (!text_.empty() && text_[i].wasFirstVisible && end < text_.size())
            text_[end].wasFirstVisible = true;
        edits_.erase(row.value);
        row.removed = true;
        if (i != pos) row.item = nullptr;
        removed_.push_back(std::move(nodes_[i]));
    }
    for (size_t i = end; i < nodes_.size(); ++i) {
        auto& parent = nodes_[i]->parent;
        if (parent != wstring::npos && parent >= end) parent -= end - pos;
    }
    nodes_.erase(nodes_.begin() + pos, nodes_.begin() + end);
    if (!text_.empty()) text_.erase(text_.begin() + pos, text_.begin() + end);
}

bool SidebarTree::updateUnfilteredName(HWND tree, const NodeRef& row) const {
    // An active search can change the visibility and labels of other rows.
    if (!row.item || !text_.empty() || hasEdits() || needsReset()) return false;
    return setLabel(tree, row.item, toWide(nameOf(row)));
}

void SidebarTree::syncFolderExpansion(HWND tree) const {
    for (const auto& node : nodes_) {
        const auto& row = *node;
        if (row.kind != Kind::Folder || !row.item) continue;
        TVITEMW item{};
        item.hItem = row.item;
        item.mask = TVIF_STATE;
        item.stateMask = TVIS_EXPANDED;
        if (TreeView_GetItem(tree, &item)) row.ownerFolder->expanded = (item.state & TVIS_EXPANDED) != 0;
    }
}

HTREEITEM SidebarTree::find(Kind kind, const void* value) const {
    for (const auto& row : nodes_)
        if (row->value == value && row->kind == kind) return row->item;
    return nullptr;
}

void SidebarTree::match(HWND tree, const wstring& query, bool newQuery) {
    const bool first = text_.empty();
    if (first) text_.resize(nodes_.size());
    // The search cache follows inserts and removals, including when the
    // filter temporarily hides every native item.
    const auto top = first ? TreeView_GetFirstVisible(tree) : nullptr;
    const auto selected = first ? TreeView_GetSelection(tree) : nullptr;
    if (selected) TreeView_SelectItem(tree, nullptr);
    // First propagate matches downwards. A matching folder includes its
    // descendants, while a matching case must not include its siblings.
    for (size_t i = 0; i < nodes_.size(); ++i) {
        auto& row = *nodes_[i];
        auto& text = text_[i];
        if (first) {
            text.wasFirstVisible = top && row.item == top;
            text.wasSelected = selected && row.item == selected;
        }
        const bool edited = first || edits_.count(row.value);
        if (edited) {
            text.name = toWide(nameOf(row));
            if (row.kind == Kind::Request) text.url = toWide(row.ownerRequest->url);
        }
        const bool wasMatch = text.matched;
        if (edited || newQuery)
            text.matched = StrStrIW(text.name.c_str(), query.c_str()) ||
                           (row.kind == Kind::Request && StrStrIW(text.url.c_str(), query.c_str()));
        const bool parent = row.parent != wstring::npos && nodes_[row.parent]->included;
        row.included = parent || text.matched;
        row.searchHit = row.included && row.kind != Kind::Folder;
        if (row.kind == Kind::Case) {
            auto& request = *nodes_[row.parent];
            if (text.matched) request.expand = true;
            // A previous case match may have temporarily opened this request.
            if (newQuery && text.matched != wasMatch) request.syncExpansion = true;
        }
        if (!row.searchHint.empty()) {
            text.previousHint = std::move(row.searchHint);
            row.searchHint.clear();
        }
    }
    // Only after the forward pass include the ancestors of matching rows.
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        const auto& row = **it;
        if (!row.included || row.parent == wstring::npos) continue;
        auto& parent = *nodes_[row.parent];
        parent.included = true;
        if (newQuery && row.syncExpansion) parent.syncExpansion = true;
    }
    disambiguate();
}

void SidebarTree::disambiguate() {
    std::unordered_map<std::string_view, std::vector<size_t>> groups;
    for (size_t i = 0; i < nodes_.size(); ++i) {
        const auto& row = *nodes_[i];
        if (row.included && row.kind == Kind::Request) groups[nameOf(row)].push_back(i);
    }
    for (const auto& group : groups) {
        const auto& rows = group.second;
        if (rows.size() < 2) continue;
        std::unordered_map<wstring, size_t> paths;
        for (size_t i : rows) {
            nodes_[i]->searchHint = pathOnly(text_[i].url);
            ++paths[nodes_[i]->searchHint];
        }
        for (size_t i : rows) {
            auto& path = nodes_[i]->searchHint;
            if (paths.at(path) > 1) addHost(text_[i].url, path);
        }
        const auto& first = nodes_[rows.front()]->searchHint;
        size_t prefix = first.size();
        for (size_t i : rows) {
            const auto& path = nodes_[i]->searchHint;
            size_t j = 0;
            while (j < prefix && j < path.size() && first[j] == path[j]) ++j;
            prefix = j;
        }
        if (prefix && prefix < first.size()) {
            const size_t slash = first.rfind(L'/', prefix - 1);
            if (slash != wstring::npos)
                for (size_t i : rows) nodes_[i]->searchHint.erase(0, slash);
        }
    }
}

SidebarTree::View SidebarTree::render(HWND tree, const wstring& query, const std::unordered_set<string>& expanded,
                                      bool newQuery) {
    const bool searching = !query.empty();
    const bool wasSearching = !text_.empty();
    const bool switchingMode = searching != wasSearching;
    const NodeRef* originalTop = nullptr;
    const NodeRef* originalSelection = nullptr;
    const bool deleteOnly = !newQuery && !searching && edits_.empty() && TreeView_GetRoot(tree);
    if (!deleteOnly) {
        for (size_t i = 0; i < nodes_.size(); ++i) {
            auto& row = *nodes_[i];
            row.lastChild = TVI_FIRST;
            row.syncExpansion = !row.item || switchingMode;
            row.expand = row.kind == Kind::Folder ? searching || row.ownerFolder->expanded :
                         row.kind == Kind::Request && expanded.count(row.ownerRequest->id);
            if (!searching) {
                if (wasSearching) {
                    if (text_[i].wasFirstVisible) originalTop = &row;
                    if (text_[i].wasSelected) originalSelection = &row;
                }
                row.included = true;
                row.searchHit = false;
                if (!row.searchHint.empty()) wstring().swap(row.searchHint);
            }
        }
        if (searching) match(tree, query, newQuery);
        else std::vector<SearchText>().swap(text_);
    }

    // A rename may filter out the top row and its ancestors. Check the new
    // matches while the native tree still has the old visible order.
    View view{firstSurvivingRow(tree)};
    for (auto& row : removed_) removeRow(tree, *row);
    removed_.clear();
    if (deleteOnly) return view;

    // Removing a hidden ancestor also deletes its native descendants.
    const auto selected = TreeView_GetSelection(tree);
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        auto& row = **it;
        if (row.included || !row.item) continue;
        if (row.parent != wstring::npos && !nodes_[row.parent]->included) {
            if (row.item == selected) TreeView_SelectItem(tree, nullptr);
            row.item = nullptr;
        } else removeRow(tree, row);
    }
    auto labelFor = [&](size_t i) {
        auto& row = *nodes_[i];
        wstring label = searching ? text_[i].name : toWide(nameOf(row));
        if (searching && row.kind == Kind::Request) {
            label = toWide(row.ownerRequest->method) + L" " + label;
            if (!row.searchHint.empty()) label += L"  " + row.searchHint;
        }
        return label;
    };
    // Keep each surviving sibling as the insertion point for the following
    // run of missing rows. Prepending the run in reverse also keeps a large
    // folder cheap to restore when the filter is cleared.
    HTREEITEM lastRoot = TVI_FIRST;
    for (size_t i = 0; i < nodes_.size(); ++i) {
        auto& row = *nodes_[i];
        if (!row.included) continue;
        auto& previous = row.parent == wstring::npos ? lastRoot : nodes_[row.parent]->lastChild;
        if (!row.item) {
            row.insertAfter = previous;
            continue;
        }
        if (edits_.count(row.value) || (switchingMode && row.kind == Kind::Request) ||
            (searching && text_[i].previousHint != row.searchHint))
            setLabel(tree, row.item, labelFor(i));
        previous = row.item;
    }
    auto insertRow = [&](auto&& self, size_t i) -> void {
        auto& row = *nodes_[i];
        if (!row.included || row.item) return;
        if (row.parent != wstring::npos) self(self, row.parent);
        auto label = labelFor(i);
        TVINSERTSTRUCTW insert{};
        insert.hParent = row.parent == wstring::npos ? TVI_ROOT : nodes_[row.parent]->item;
        insert.hInsertAfter = row.insertAfter;
        insert.item.mask = TVIF_TEXT | TVIF_PARAM;
        insert.item.pszText = label.data();
        insert.item.lParam = (LPARAM)&row;
        row.item = TreeView_InsertItem(tree, &insert);
    };
    for (size_t i = nodes_.size(); i > 0; --i) insertRow(insertRow, i - 1);
    for (size_t i = nodes_.size(); i > 0; --i) {
        const auto& row = *nodes_[i - 1];
        if (!row.item || !row.syncExpansion || row.kind == Kind::Case) continue;
        if (row.kind == Kind::Request && row.ownerRequest->cases.empty()) continue;
        if (row.expand) TreeView_Expand(tree, row.item, TVE_EXPAND);
        else if (wasSearching && newQuery) TreeView_Expand(tree, row.item, TVE_COLLAPSE);
    }
    for (auto& text : text_)
        if (!text.previousHint.empty()) wstring().swap(text.previousHint);
    edits_.clear();
    if (originalTop) view.firstVisible = originalTop->item;
    if (originalSelection) view.previousSelection = originalSelection->item;
    return view;
}
