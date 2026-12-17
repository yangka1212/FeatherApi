#pragma once

#include <cstddef>
#include <memory>
#include <functional>
#include <stdexcept>
#include <map>
#include <string>
#include <utility>
#include <vector>

struct KeyValueEntry {
    bool enabled = true;
    std::string key;
    std::string value;
    std::string type;
    std::string description;
};

// A saved case, its editing tab and the undo baseline can share the same
// immutable payload. Replacing a response never mutates an older snapshot.
class ResponseBody {
public:
    ResponseBody() = default;
    explicit ResponseBody(std::string raw, std::string formatted = {}) {
        if (raw.empty() && formatted.empty()) return;
        if (formatted == raw) formatted = std::string{};
        data_ = std::make_shared<const Text>(Text{std::move(raw), std::move(formatted)});
    }

    // A deferred copy holds only a versioned reader. Resolve on a short-lived
    // copy so a tab or a workspace baseline never pins every response it saw.
    using Reader = std::function<bool(std::string&, std::string&)>;
    static ResponseBody deferred(Reader read) {
        ResponseBody result;
        result.reader_ = std::make_shared<const Reader>(std::move(read));
        return result;
    }
    bool pending() const { return reader_ && !data_; }
    bool load() const {
        if (!pending()) return true;
        Text value;
        if (!(*reader_)(value.raw, value.formatted)) return false;
        if (value.raw == value.formatted) value.formatted = {};
        data_ = std::make_shared<const Text>(std::move(value));
        return true;
    }
    bool sameSnapshot(const ResponseBody& other) const {
        return reader_ ? reader_ == other.reader_ : !other.reader_ && data_ == other.data_;
    }
    size_t residentBytes() const {
        return data_ ? data_->raw.size() + data_->formatted.size() : 0;
    }
    const std::string& raw() const { return text().raw; }
    const std::string& formatted() const { return hasFormatting() ? text().formatted : raw(); }
    bool hasFormatting() const { return !text().formatted.empty(); }
    bool operator==(const ResponseBody& other) const {
        if (sameSnapshot(other)) return true;
        auto a = *this, b = other;
        return a.load() && b.load() && a.raw() == b.raw() && a.text().formatted == b.text().formatted;
    }

private:
    struct Text { std::string raw, formatted; };
    mutable std::shared_ptr<const Text> data_;
    std::shared_ptr<const Reader> reader_;
    const Text& text() const {
        if (!load()) throw std::runtime_error("Unavailable response revision");
        static const Text empty;
        return data_ ? *data_ : empty;
    }
};

struct ApiRequestCase {
    std::string id;
    std::string name = "请求用例";
    std::string method = "GET";
    std::string url;
    std::vector<KeyValueEntry> query;
    std::vector<KeyValueEntry> headers;
    std::string bodyType = "None";
    std::string body;
    std::vector<KeyValueEntry> formFields;
    std::string responseSummary;
    ResponseBody responseBody;
    std::vector<KeyValueEntry> responseHeaders;
};

struct ApiRequest {
    std::string id;
    std::string name = "新接口";
    std::string method = "GET";
    std::string url;
    std::vector<KeyValueEntry> query;
    std::vector<KeyValueEntry> headers;
    std::string bodyType = "None";
    std::string body;
    std::vector<KeyValueEntry> formFields;
    std::vector<std::unique_ptr<ApiRequestCase>> cases;
};

struct ApiFolder {
    std::string id;
    std::string name = "新目录";
    bool expanded = false;
    std::vector<std::unique_ptr<ApiFolder>> children;
    std::vector<std::unique_ptr<ApiRequest>> requests;
};

struct EnvironmentSettings {
    std::map<std::string,std::string> environmentHosts;
    std::string activeEnvironment;
};

struct AppData : EnvironmentSettings {
    bool hasLegacyEnvironments = false;
    int sidebarWidth = 320;
    int requestPanelHeight = 330;
    bool requestPanelHeightManual = false;
    std::vector<std::unique_ptr<ApiFolder>> folders;
};

struct RequestSnapshot {
    std::string method;
    std::string url;
    std::vector<KeyValueEntry> query;
    std::vector<KeyValueEntry> headers;
    std::string bodyType;
    std::string body;
    std::vector<KeyValueEntry> formFields;
};

struct HttpResult {
    bool transportSuccess = false;
    bool cancelled = false;
    std::string finalUrl;
    unsigned statusCode = 0;
    std::wstring statusText;
    unsigned long errorCode = 0;
    long long durationMs = 0;
    bool truncated = false;
    std::string rawBody;
    std::string prettyBody;
    std::vector<KeyValueEntry> headers;
    std::wstring errorMessage;
};
