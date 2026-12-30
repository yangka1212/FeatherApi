#include "application/url_query.h"
#include "platform/encoding.h"
#include <algorithm>
#include <functional>
#include <map>
#include <string_view>

using std::string;

// Keep the stored address free of query entries: the HTTP layer appends r.query.
// An unfinished URL stays as entered so typing '?' or a percent escape survives
// tab switches and saves instead of being rewritten while the user is editing.
static bool decodeUrlQueryPart(const string& raw, string& decoded) {
    decoded.clear();
    decoded.reserve(raw.size());
    auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '+')
            decoded += ' ';
        else if (raw[i] == '%') {
            if (i + 2 >= raw.size()) return false;
            int high = digit(raw[i + 1]), low = digit(raw[i + 2]);
            if (high < 0 || low < 0) return false;
            char value = (char)((high << 4) | low);
            if (value == '\0') return false;
            decoded += value;
            i += 2;
        } else
            decoded += raw[i];
    }
    return toUtf8(toWide(decoded)) == decoded;
}
ParsedUrlQuery parseUrlQuery(const string& raw) {
    ParsedUrlQuery parsed;
    parsed.address = raw;
    size_t fragmentAt = raw.find('#'), queryAt = raw.find('?');
    if (queryAt == string::npos || (fragmentAt != string::npos && queryAt > fragmentAt)) return parsed;
    parsed.hasQuery = true;
    string query = raw.substr(queryAt + 1, (fragmentAt == string::npos ? raw.size() : fragmentAt) - queryAt - 1);
    if (query.empty() || query.back() == '&') {
        parsed.complete = false;
        return parsed;
    }
    for (size_t start = 0; start < query.size();) {
        size_t end = query.find('&', start);
        if (end == string::npos) end = query.size();
        if (end == start) {
            parsed.complete = false;
            return parsed;
        }
        string pair = query.substr(start, end - start);
        size_t equals = pair.find('=');
        string key, value;
        if (!decodeUrlQueryPart(pair.substr(0, equals), key) || key.empty() ||
            (equals != string::npos && !decodeUrlQueryPart(pair.substr(equals + 1), value))) {
            parsed.complete = false;
            return parsed;
        }
        parsed.entries.push_back({true, std::move(key), std::move(value)});
        start = end + 1;
    }
    parsed.address = raw.substr(0, queryAt) + (fragmentAt == string::npos ? string() : raw.substr(fragmentAt));
    return parsed;
}

void normalizeWorkspaceUrlQueries(AppData& data) {
    std::function<void(ApiFolder&)> normalizeFolder = [&](ApiFolder& folder) {
        for (auto& request : folder.requests) {
            normalizeStoredUrlQuery(*request);
            for (auto& requestCase : request->cases) normalizeStoredUrlQuery(*requestCase);
        }
        for (auto& child : folder.children) normalizeFolder(*child);
    };
    for (auto& folder : data.folders) normalizeFolder(*folder);
}

// A single value edit cannot swap two rows. Keep its position even if the
// new value duplicates another row, and avoid indexing on every keystroke.
static bool updateValuesOnly(std::vector<KeyValueEntry>& rows, std::vector<KeyValueEntry>& parsed) {
    size_t next = 0, changed = 0;
    KeyValueEntry* edited = nullptr;
    for (auto& row : rows) {
        if (!row.enabled) continue;
        if (next == parsed.size() || row.key != parsed[next].key) return false;
        if (row.value != parsed[next].value) {
            if (edited) return false;
            edited = &row;
            changed = next;
        }
        ++next;
    }
    if (next != parsed.size()) return false;
    if (edited) edited->value = std::move(parsed[changed].value);
    return true;
}

static void matchQueryMetadata(std::vector<KeyValueEntry>& rows, std::vector<KeyValueEntry>& parsed) {
    // Reserve every exact match before assigning any edited value. A multimap
    // retains insertion order among equal keys, including identical pairs.
    using Key = std::pair<std::string_view, std::string_view>;
    std::vector<bool> used(rows.size()), matched(parsed.size());
    for (bool exact : {true, false}) {
        const auto key = [exact](const KeyValueEntry& row) -> Key {
            return {row.key, exact ? std::string_view(row.value) : std::string_view{}};
        };
        std::multimap<Key, size_t> available;
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i].enabled && !used[i]) available.emplace(key(rows[i]), i);
        for (size_t i = 0; i < parsed.size() && !available.empty(); ++i) {
            if (matched[i]) continue;
            const auto [first, last] = available.equal_range(key(parsed[i]));
            if (first == last) continue;
            auto& source = rows[first->second];
            parsed[i].type = std::move(source.type);
            parsed[i].description = std::move(source.description);
            used[first->second] = matched[i] = true;
            available.erase(first);
        }
        if (available.empty()) return;
    }
}

void updateRequestUrl(ApiRequest& request, string address) {
    ParsedUrlQuery parsed = parseUrlQuery(address);
    if (!parsed.hasQuery) {
        request.url = std::move(address);
        request.query.erase(std::remove_if(request.query.begin(), request.query.end(),
                                           [](const KeyValueEntry& entry) { return entry.enabled; }),
                            request.query.end());
    } else if (!parsed.complete) {
        // Keep the last complete table while the user is still typing a query.
        // The raw draft is displayed and sent without appending those rows.
        request.url = std::move(address);
    } else if (updateValuesOnly(request.query, parsed.entries)) {
        request.url = std::move(parsed.address);
    } else {
        matchQueryMetadata(request.query, parsed.entries);
        // Disabled rows are absent from the URL. Preserve their table slots.
        std::vector<KeyValueEntry> merged;
        merged.reserve(request.query.size() + parsed.entries.size());
        size_t next = 0;
        for (auto& old : request.query) {
            if (!old.enabled)
                merged.push_back(std::move(old));
            else if (next < parsed.entries.size())
                merged.push_back(std::move(parsed.entries[next++]));
        }
        while (next < parsed.entries.size()) merged.push_back(std::move(parsed.entries[next++]));
        request.url = std::move(parsed.address);
        request.query = std::move(merged);
    }
}
