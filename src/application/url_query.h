#pragma once

#include "domain/models.h"

struct ParsedUrlQuery {
    std::string address;
    std::vector<KeyValueEntry> entries;
    bool hasQuery = false;
    bool complete = true;
};

ParsedUrlQuery parseUrlQuery(const std::string& raw);
void updateRequestUrl(ApiRequest& request, std::string address);
void normalizeWorkspaceUrlQueries(AppData& data);

template <class Request> void normalizeStoredUrlQuery(Request& request) {
    ParsedUrlQuery parsed = parseUrlQuery(request.url);
    if (!parsed.hasQuery || !parsed.complete) return;
    parsed.entries.insert(parsed.entries.end(), request.query.begin(), request.query.end());
    request.url = std::move(parsed.address);
    request.query = std::move(parsed.entries);
}
