#include "platform/encoding.h"
#include "platform/windows.h"

using std::string;
using std::wstring;

wstring toWide(const string& value, std::wstring_view suffix) {
    if (value.empty()) return wstring(suffix);
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), (int)value.size(), nullptr, 0);
    if (!count) count = MultiByteToWideChar(CP_ACP, 0, value.data(), (int)value.size(), nullptr, 0);
    // Allocate once even when adding a short notice to a multi-MiB response.
    wstring result((size_t)count + suffix.size(), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), (int)value.size(), result.data(), count))
        MultiByteToWideChar(CP_ACP, 0, value.data(), (int)value.size(), result.data(), count);
    if (!suffix.empty()) suffix.copy(result.data() + count, suffix.size());
    return result;
}

string toUtf8(std::wstring_view value) {
    if (value.empty()) return {};
    int count = WideCharToMultiByte(CP_UTF8, 0, value.data(), (int)value.size(), nullptr, 0, nullptr, nullptr);
    string result((size_t)count, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), (int)value.size(), result.data(), count, nullptr, nullptr);
    return result;
}
