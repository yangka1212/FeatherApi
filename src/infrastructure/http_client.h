#pragma once

#include "domain/models.h"
#include "platform/windows.h"
#include <winhttp.h>
#include <atomic>

// Compact omits an identical prettyBody and leaves the truncation notice to the UI.
// Full includes the notice in prettyBody. RawOnly skips formatting entirely.
enum class ResponseMode { Full, Compact, RawOnly };
inline constexpr char ResponseTruncationNotice[] = "\r\n\r\n[响应超过 5 MB，内容已截断]";

struct HttpTimeouts {
    int resolveMs = 10000;
    int connectMs = 15000;
    int sendMs = 30000;
    int receiveMs = 60000;

    static HttpTimeouts fromEnvironment();
};

HttpResult executeHttp(const RequestSnapshot& request, std::atomic<bool>& cancel,
                       std::atomic<HINTERNET>* activeRequest = nullptr,
                       ResponseMode mode = ResponseMode::Full, HttpTimeouts timeouts = {});
std::string buildRequestUrl(const RequestSnapshot& request);
bool isValidHttpUrl(const RequestSnapshot& request);
std::string buildFormBody(const std::vector<KeyValueEntry>& fields);
bool buildMultipartFormBody(const std::vector<KeyValueEntry>& fields, const std::string& boundary,
                            std::string& body, std::wstring& error);
