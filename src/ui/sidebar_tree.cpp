#include "ui/sidebar_tree.h"
#include "platform/encoding.h"
#include <shlwapi.h>
#include <winhttp.h>
#include <algorithm>
#include <string_view>
#include <unordered_map>

using std::string;
using std::wstring;
using Kind = NodeRef::Kind;

namespace {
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

void SidebarTree::add(ApiFolder& folder, size_t parent) {
    const size_t index = nodes_.size();
    nodes_.push_back({Kind::Folder, &folder, &folder, nullptr, parent});
    for (auto& child : folder.children) add(*child, index);
    for (auto& request : folder.requests) {
        const size_t owner = nodes_.size();
        nodes_.push_back({Kind::Request, request.get(), &folder, request.get(), index});
        for (auto& item : request->cases)
            nodes_.push_back({Kind::Case, item.get(), &folder, request.get(), owner});
    }
}

void SidebarTree::reset(HWND tree, const AppData& data) {
    TreeView_DeleteAllItems(tree);
    nodes_.clear();
    text_.clear();
    edits_.clear();
    for (auto& root : data.folders) add(*root, wstring::npos);
}

HTREEITEM SidebarTree::find(Kind kind, const void* value) const {
    for (const auto& row : nodes_)
        if (row.value == value && row.kind == kind) return row.item;
    return nullptr;
}

void SidebarTree::match(const wstring& query, bool newQuery) {
    const bool first = text_.empty();
    if (first) text_.resize(nodes_.size());
    // First propagate matches downwards. A matching folder includes its
    // descendants, while a matching case must not include its siblings.
    for (size_t i = 0; i < nodes_.size(); ++i) {
        auto& row = nodes_[i];
        auto& text = text_[i];
        const bool edited = first || edits_.count(row.value);
        if (edited) {
            text.name = toWide(nameOf(row));
            if (row.kind == Kind::Request) text.url = toWide(row.ownerRequest->url);
        }
        if (edited || newQuery)
            text.matched = StrStrIW(text.name.c_str(), query.c_str()) ||
                           (row.kind == Kind::Request && StrStrIW(text.url.c_str(), query.c_str()));
        const bool parent = row.parent != wstring::npos && nodes_[row.parent].included;
        row.included = parent || text.matched;
        row.searchHit = row.included && row.kind != Kind::Folder;
        if (row.kind == Kind::Case && text.matched) nodes_[row.parent].expand = true;
        if (!row.searchHint.empty()) {
            text.previousHint = std::move(row.searchHint);
            row.searchHint.clear();
        }
    }
    // Only after the forward pass include the ancestors of matching rows.
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it)
        if (it->included && it->parent != wstring::npos) nodes_[it->parent].included = true;
    disambiguate();
}

void SidebarTree::disambiguate() {
    std::unordered_map<std::string_view, std::vector<size_t>> groups;
    for (size_t i = 0; i < nodes_.size(); ++i) {
        const auto& row = nodes_[i];
        if (row.included && row.kind == Kind::Request) groups[nameOf(row)].push_back(i);
    }
    for (const auto& group : groups) {
        const auto& rows = group.second;
        if (rows.size() < 2) continue;
        std::unordered_map<wstring, size_t> paths;
        for (size_t i : rows) {
            nodes_[i].searchHint = pathOnly(text_[i].url);
            ++paths[nodes_[i].searchHint];
        }
        for (size_t i : rows) {
            auto& path = nodes_[i].searchHint;
            if (paths.at(path) > 1) addHost(text_[i].url, path);
        }
        const auto& first = nodes_[rows.front()].searchHint;
        size_t prefix = first.size();
        for (size_t i : rows) {
            const auto& path = nodes_[i].searchHint;
            size_t j = 0;
            while (j < prefix && j < path.size() && first[j] == path[j]) ++j;
            prefix = j;
        }
        if (prefix && prefix < first.size()) {
            const size_t slash = first.rfind(L'/', prefix - 1);
            if (slash != wstring::npos)
                for (size_t i : rows) nodes_[i].searchHint.erase(0, slash);
        }
    }
}

void SidebarTree::render(HWND tree, const wstring& query, const std::unordered_set<string>& expanded,
                         bool newQuery) {
    const bool searching = !query.empty();
    const bool full = newQuery || !TreeView_GetRoot(tree);
    if (newQuery) TreeView_DeleteAllItems(tree);
    for (auto& row : nodes_) {
        if (newQuery) row.item = nullptr;
        row.lastChild = TVI_FIRST;
        row.newChild = false;
        row.expand = row.kind == Kind::Folder ? searching || row.ownerFolder->expanded :
                     row.kind == Kind::Request && expanded.count(row.ownerRequest->id);
        if (!searching) {
            row.included = true;
            row.searchHit = false;
            if (!row.searchHint.empty()) wstring().swap(row.searchHint);
        }
    }
    if (searching) match(query, newQuery);
    else std::vector<SearchText>().swap(text_);

    // A change to a URL, name or method can affect a previously hidden
    // branch or another row's disambiguation hint. Keep unaffected handles.
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        if (it->item && !it->included) {
            if (TreeView_GetSelection(tree) == it->item) TreeView_SelectItem(tree, nullptr);
            TreeView_DeleteItem(tree, it->item);
            it->item = nullptr;
        }
    }
    auto labelFor = [&](size_t i) {
        auto& row = nodes_[i];
        wstring label = searching ? text_[i].name : toWide(nameOf(row));
        if (searching && row.kind == Kind::Request) {
            label = toWide(row.ownerRequest->method) + L" " + label;
            if (!row.searchHint.empty()) label += L"  " + row.searchHint;
        }
        return label;
    };
    auto insertRow = [&](size_t i, HTREEITEM previous) {
        auto& row = nodes_[i];
        auto label = labelFor(i);
        TVINSERTSTRUCTW insert{};
        insert.hParent = row.parent == wstring::npos ? TVI_ROOT : nodes_[row.parent].item;
        insert.hInsertAfter = previous;
        insert.item.mask = TVIF_TEXT | TVIF_PARAM;
        insert.item.pszText = label.data();
        insert.item.lParam = (LPARAM)&row;
        row.item = TreeView_InsertItem(tree, &insert);
        if (row.parent != wstring::npos) nodes_[row.parent].newChild = true;
    };
    if (full) {
        // Prepending siblings in reverse order avoids a linear scan to the
        // tail of a native tree for every insertion into a large folder.
        auto prepend = [&](auto&& self, size_t i) -> void {
            auto& row = nodes_[i];
            if (!row.included || row.item) return;
            if (row.parent != wstring::npos) self(self, row.parent);
            insertRow(i, TVI_FIRST);
        };
        for (size_t i = nodes_.size(); i > 0; --i) prepend(prepend, i - 1);
    } else {
        HTREEITEM lastRoot = TVI_FIRST;
        for (size_t i = 0; i < nodes_.size(); ++i) {
            auto& row = nodes_[i];
            if (!row.included) continue;
            auto& previous = row.parent == wstring::npos ? lastRoot : nodes_[row.parent].lastChild;
            if (!row.item) insertRow(i, previous);
            else if (edits_.count(row.value) || (searching && text_[i].previousHint != row.searchHint)) {
                auto label = labelFor(i);
                TVITEMW info{};
                info.mask = TVIF_TEXT;
                info.hItem = row.item;
                info.pszText = label.data();
                TreeView_SetItem(tree, &info);
            }
            previous = row.item;
        }
    }
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it)
        if (it->item && it->expand && it->newChild)
            TreeView_Expand(tree, it->item, TVE_EXPAND);
    for (auto& text : text_)
        if (!text.previousHint.empty()) wstring().swap(text.previousHint);
    edits_.clear();
}
