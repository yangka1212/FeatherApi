#pragma once

#include <string>
#include <string_view>

namespace feather::json_detail {
// Errors are sticky so a failed write or missing response prevents publication.
class JsonWriter {
    bool ok_ = true;
    virtual bool append(std::string_view bytes) = 0;
protected:
    ~JsonWriter() = default;
public:
    void fail() { ok_ = false; }
    bool good() const { return ok_; }
    JsonWriter& operator<<(std::string_view bytes) {
        if (ok_ && !append(bytes)) fail();
        return *this;
    }
    JsonWriter& operator<<(char byte) { return *this << std::string_view(&byte, 1); }
};

class JsonString final : public JsonWriter {
    std::string& text_;
    bool append(std::string_view bytes) override {
        text_.append(bytes);
        return true;
    }
public:
    explicit JsonString(std::string& text) : text_(text) {}
};

void escape(JsonWriter& out, const std::string& value);
}
