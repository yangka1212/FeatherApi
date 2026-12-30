#pragma once

#include <cstddef>
#include <memory>
#include <functional>
#include <stdexcept>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct KeyValueEntry {
    bool enabled = true;
    std::string key;
    std::string value;
    std::string type;
    std::string description;
};

// Editing replaces the UTF-8 text. Saved baselines, queued writes and HTTP
// workers keep their original bytes without copying them on every snapshot.
class RequestBody {
public:
    RequestBody() = default;
    explicit RequestBody(std::string value) {
        if (!value.empty()) data_ = std::make_shared<const std::string>(std::move(value));
    }
    RequestBody& operator=(std::string value) {
        return *this = RequestBody(std::move(value));
    }
    const std::string& text() const {
        static const std::string emptyText;
        return data_ ? *data_ : emptyText;
    }
    bool empty() const { return !data_; }
    size_t size() const { return data_ ? data_->size() : 0; }
    void clear() { data_.reset(); }
    bool sameSnapshot(const RequestBody& other) const { return data_ == other.data_; }
    bool operator==(const RequestBody& other) const {
        return sameSnapshot(other) || text() == other.text();
    }
    bool operator==(std::string_view other) const { return std::string_view(text()) == other; }

private:
    std::shared_ptr<const std::string> data_;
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
    static ResponseBody deferred(Reader read, std::string sourceId = {}) {
        ResponseBody result;
        result.reader_ = std::make_shared<const Source>(Source{std::move(read), std::move(sourceId)});
        return result;
    }
    bool pending() const { return reader_ && !data_; }
    // A lookup hint only. The store must also match the snapshot identity.
    const std::string& sourceId() const {
        static const std::string empty;
        return reader_ ? reader_->id : empty;
    }
    bool load() const {
        if (!pending()) return true;
        Text value;
        if (!reader_->read(value.raw, value.formatted)) return false;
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
    struct Source { Reader read; std::string id; };
    mutable std::shared_ptr<const Text> data_;
    std::shared_ptr<const Source> reader_;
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
    RequestBody body;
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
    RequestBody body;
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
    RequestBody body;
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
