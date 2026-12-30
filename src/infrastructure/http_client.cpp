#include "infrastructure/http_client.h"
#include "json/json.h"
#include "platform/encoding.h"
#include "platform/identity.h"

#include <chrono>
#include <cctype>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <string_view>
#include <limits>

using std::string;
using std::wstring;

namespace {
bool unsupportedOption(DWORD error) {
    return error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_SUPPORTED ||
           error == ERROR_WINHTTP_INVALID_OPTION;
}

HINTERNET openSession() {
    auto session = WinHttpOpen(L"", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    // Automatic proxy discovery is available starting with Windows 8.1.
    if (!session && unsupportedOption(GetLastError()))
        return WinHttpOpen(L"", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    return session;
}

bool setResponseTimeout(HINTERNET request, DWORD timeout) {
    // WinHttpSetTimeouts already configured the receive timeout on older hosts.
    return WinHttpSetOption(request, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &timeout, sizeof(timeout))
        || unsupportedOption(GetLastError());
}

string trimAscii(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return string(value);
}

enum class FieldEncoding { Query, Form };

void appendEncoded(string& out, std::string_view value, FieldEncoding encoding) {
    static constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : value) {
        if (c == ' ' && encoding == FieldEncoding::Form) out += '+';
        else if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
}

void appendFields(string& out, const std::vector<KeyValueEntry>& fields, FieldEncoding encoding) {
    char separator = 0;
    if (encoding == FieldEncoding::Query) {
        if (out.find('?') == string::npos) separator = '?';
        else if (out.back() != '?' && out.back() != '&') separator = '&';
    }
    for (const auto& entry : fields) {
        if (!entry.enabled) continue;
        const auto key = trimAscii(entry.key);
        if (key.empty()) continue;
        if (separator) out += separator;
        appendEncoded(out, key, encoding);
        out += '=';
        appendEncoded(out, entry.value, encoding);
        separator = '&';
    }
}

wstring errorText(DWORD code) {
    wchar_t* message=nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER|FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr,code,0,(LPWSTR)&message,0,nullptr);
    wstring result=message?message:L"未知网络错误";
    if(message)LocalFree(message);
    while(!result.empty()&&(result.back()==L'\r'||result.back()==L'\n'))result.pop_back();
    return result;
}

wstring normalizedHttpError(DWORD code) {
    switch(code){
    case ERROR_WINHTTP_INVALID_URL:return L"请求地址无效，请输入以 http:// 或 https:// 开头的完整地址。";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:return L"无法解析服务器地址，请检查域名是否填写正确。";
    case ERROR_WINHTTP_CANNOT_CONNECT:return L"服务器拒绝连接，请检查接口地址或目标服务是否已启动。";
    case ERROR_WINHTTP_CONNECTION_ERROR:return L"无法连接到服务器，请检查网络连接。";
    case ERROR_WINHTTP_TIMEOUT:return L"请求超时，请检查网络或稍后重试。";
    case ERROR_WINHTTP_SECURE_FAILURE:return L"安全连接失败，目标服务器的 HTTPS 证书可能无效或不受信任。";
    default:return L"请求连接失败："+errorText(code);
    }
}

string headerValue(const std::vector<KeyValueEntry>& headers,const string& key) {
    for(const auto& item:headers)if(_stricmp(item.key.c_str(),key.c_str())==0)return item.value;
    return {};
}

bool isJsonContentType(string contentType) {
    auto parameter=contentType.find(';');if(parameter!=string::npos)contentType.resize(parameter);
    contentType=trimAscii(contentType);for(char& c:contentType)c=(char)std::tolower((unsigned char)c);
    auto slash=contentType.find('/');if(slash==string::npos)return false;
    string subtype=trimAscii(contentType.substr(slash+1));
    return subtype=="json"||(subtype.size()>5&&subtype.compare(subtype.size()-5,5,"+json")==0);
}

// Chunked reads and normalized escapes can leave large spare capacities.
// Avoid retaining them in tabs, but don't copy a response just for alignment.
void releaseExcessCapacity(string& text) {
    if (text.capacity() - text.size() >= 64 * 1024) text.shrink_to_fit();
}

void formatResponseBody(HttpResult& result, ResponseMode mode) {
    if (mode == ResponseMode::RawOnly || result.rawBody.empty()) return;
    if (result.rawBody.size() <= 2 * 1024 * 1024 && isJsonContentType(headerValue(result.headers, "Content-Type"))) {
        auto formatted = formatJsonResponse(result.rawBody);
        if (mode == ResponseMode::Full || formatted != result.rawBody) result.prettyBody = std::move(formatted);
    }
    if (mode == ResponseMode::Full) {
        constexpr std::string_view notice = ResponseTruncationNotice;
        if (result.prettyBody.empty()) {
            if (result.truncated) result.prettyBody.reserve(result.rawBody.size() + notice.size());
            result.prettyBody = result.rawBody;
        }
        if (result.truncated) result.prettyBody += notice;
    }
    releaseExcessCapacity(result.prettyBody);
}

string decodeBody(string bytes,const std::vector<KeyValueEntry>& headers) {
    string contentType=headerValue(headers,"Content-Type"),lowerType=contentType,charset;for(char& c:lowerType)c=(char)std::tolower((unsigned char)c);
    auto position=lowerType.find("charset");if(position!=string::npos){position=lowerType.find('=',position+7);if(position!=string::npos){charset=contentType.substr(position+1);auto end=charset.find(';');if(end!=string::npos)charset.resize(end);charset=trimAscii(charset);while(charset.size()>=2&&charset.front()=='"'&&charset.back()=='"'){charset.erase(charset.begin());charset.pop_back();}}}for(char& c:charset)c=(char)std::tolower((unsigned char)c);
    if(charset=="utf-16"||charset=="utf-16le"||charset=="unicode"){
        if(bytes.empty())return {};size_t start=bytes.size()>=2&&(unsigned char)bytes[0]==0xFF&&(unsigned char)bytes[1]==0xFE?2:0;wstring result;result.reserve((bytes.size()-start)/2);for(size_t i=start;i+1<bytes.size();i+=2)result+=(wchar_t)((unsigned char)bytes[i]|((unsigned char)bytes[i+1]<<8));return toUtf8(result);
    }
    if(charset=="utf-16be"){
        size_t start=bytes.size()>=2&&(unsigned char)bytes[0]==0xFE&&(unsigned char)bytes[1]==0xFF?2:0;wstring result;result.reserve((bytes.size()-start)/2);for(size_t i=start;i+1<bytes.size();i+=2)result+=(wchar_t)(((unsigned char)bytes[i]<<8)|(unsigned char)bytes[i+1]);return toUtf8(result);
    }
    UINT codePage=CP_UTF8;
    if(charset=="gbk"||charset=="gb2312")codePage=936;else if(charset=="gb18030")codePage=54936;
    else if(charset=="big5")codePage=950;else if(charset=="shift_jis"||charset=="shift-jis"||charset=="windows-31j")codePage=932;
    else if(charset=="windows-1252")codePage=1252;else if(charset=="iso-8859-1"||charset=="latin1")codePage=28591;else if(charset=="us-ascii")codePage=20127;
    if(bytes.empty())return {};
    int count=MultiByteToWideChar(codePage,codePage==CP_UTF8?MB_ERR_INVALID_CHARS:0,bytes.data(),(int)bytes.size(),nullptr,0);
    // Keep valid UTF-8 in its receive buffer. Invalid input still goes through
    // the Windows decoder to replace malformed sequences as before.
    if (codePage == CP_UTF8) {
        if (count) {
            releaseExcessCapacity(bytes);
            return bytes;
        }
        count = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
    }
    if (!count) return toUtf8(toWide(bytes));
    wstring result((size_t)count,L'\0');
    MultiByteToWideChar(codePage,0,bytes.data(),(int)bytes.size(),result.data(),count);
    return toUtf8(result);
}

std::vector<KeyValueEntry> parseHeaders(const wstring& raw) {
    std::vector<KeyValueEntry> result;
    // Skip the HTTP status line. Split only on the first colon in each header.
    auto end = raw.find(L'\n');
    while (end != wstring::npos) {
        const auto start = end + 1;
        end = raw.find(L'\n', start);
        std::wstring_view line(raw.data() + start, (end == wstring::npos ? raw.size() : end) - start);
        if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);
        const auto colon = line.find(L':');
        if (colon == wstring::npos) continue;
        auto value = line.substr(colon + 1);
        while (!value.empty() && value.front() == L' ') value.remove_prefix(1);
        result.push_back({true, toUtf8(line.substr(0, colon)), toUtf8(value)});
    }
    return result;
}
}

HttpTimeouts HttpTimeouts::fromEnvironment() {
    auto milliseconds = [](const wchar_t* name, int fallback) {
        wchar_t text[11]{};
        const DWORD count = GetEnvironmentVariableW(name, text, 11);
        if (!count || count >= 11) return fallback;
        long long value = 0;
        for (DWORD i = 0; i < count; ++i) {
            if (text[i] < L'0' || text[i] > L'9') return fallback;
            value = value * 10 + (text[i] - L'0');
        }
        return value > 0 && value <= std::numeric_limits<int>::max() ? static_cast<int>(value) : fallback;
    };
    HttpTimeouts limits;
    limits.resolveMs = milliseconds(L"FEATHERAPI_RESOLVE_TIMEOUT_MS", limits.resolveMs);
    limits.connectMs = milliseconds(L"FEATHERAPI_CONNECT_TIMEOUT_MS", limits.connectMs);
    limits.sendMs = milliseconds(L"FEATHERAPI_SEND_TIMEOUT_MS", limits.sendMs);
    limits.receiveMs = milliseconds(L"FEATHERAPI_RECEIVE_TIMEOUT_MS", limits.receiveMs);
    return limits;
}

string buildRequestUrl(const RequestSnapshot& input) {
    string result = trimAscii(input.url);
    if (input.query.empty()) return result;
    string fragment;
    if (const auto pos = result.find('#'); pos != string::npos) {
        fragment = result.substr(pos);
        result.resize(pos);
    }
    appendFields(result, input.query, FieldEncoding::Query);
    result += fragment;
    return result;
}

string buildFormBody(const std::vector<KeyValueEntry>& fields) {
    string body;
    appendFields(body, fields, FieldEncoding::Form);
    return body;
}

namespace {
struct HttpTarget {
    wstring host, object;
    INTERNET_PORT port = 0;
    bool secure = false;
};

bool parseHttpUrl(const RequestSnapshot& input, HttpTarget* target) {
    auto address = buildRequestUrl(input);
    if (const auto fragment = address.find('#'); fragment != string::npos) address.resize(fragment);
    if (address.empty() || address.find('\0') != string::npos) return false;

    // Borrow spans in the input, so long paths and percent-encoded queries have
    // the same parsing rules in the editor and the worker, without fixed buffers.
    const auto url = toWide(address);
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || !parts.dwHostNameLength ||
        (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)) return false;
    if (target) {
        target->host.assign(parts.lpszHostName, parts.dwHostNameLength);
        target->port = parts.nPort;
        target->secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
        if (parts.dwUrlPathLength) target->object.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
        else target->object = L"/";
        if (parts.dwExtraInfoLength) target->object.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    return true;
}

constexpr DWORD fileLimit = 100 * 1024 * 1024;
constexpr DWORD uploadChunkSize = 64 * 1024;

string quotedField(const string& value) {
    string result;
    for (char c : value) {
        if (c == '\r' || c == '\n') continue;
        if (c == '\\' || c == '"') result += '\\';
        result += c;
    }
    return result;
}

struct CloseFile {
    void operator()(HANDLE file) const { CloseHandle(file); }
};

struct MultipartPart {
    string header;
    std::string_view text;
    std::unique_ptr<void, CloseFile> file;
    DWORD fileSize = 0;
};

struct MultipartUpload {
    std::vector<MultipartPart> parts;
    string closing;
    DWORD length = 0;
};

// Pin the files while measuring and transmitting so Content-Length describes the
// same bytes even if another process tries to replace a file during the upload.
DWORD prepareMultipart(const std::vector<KeyValueEntry>& fields, const string& boundary,
                       MultipartUpload& upload, const std::atomic<bool>& cancel, wstring& error) {
    upload.closing = "--" + boundary + "--\r\n";
    uint64_t total = upload.closing.size();
    for (const auto& field : fields) {
        if (cancel.load()) return ERROR_WINHTTP_OPERATION_CANCELLED;
        if (!field.enabled) continue;
        const string key = trimAscii(field.key);
        if (key.empty()) continue;
        auto& part = upload.parts.emplace_back();
        part.header = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + quotedField(key) + "\"";
        if (_stricmp(field.type.c_str(), "file") == 0) {
            const std::filesystem::path path(toWide(field.value));
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                const DWORD code = GetLastError();
                error = L"无法读取表单文件：" + path.wstring();
                return code;
            }
            part.file.reset(file);
            LARGE_INTEGER size{};
            if (GetFileType(file) != FILE_TYPE_DISK || !GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
                size.QuadPart > fileLimit) {
                error = L"表单文件无效或超过 100 MB：" + path.wstring();
                return ERROR_FILE_TOO_LARGE;
            }
            part.fileSize = static_cast<DWORD>(size.QuadPart);
            part.header += "; filename=\"" + quotedField(toUtf8(path.filename().wstring())) +
                           "\"\r\nContent-Type: application/octet-stream\r\n\r\n";
        } else {
            part.header += "\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n";
            part.text = field.value;
        }
        total += part.header.size() + part.text.size() + part.fileSize + 2; // trailing CRLF
        if (total > MAXDWORD) {
            error = L"表单总大小超过 4 GB，请分批上传。";
            return ERROR_FILE_TOO_LARGE;
        }
    }
    upload.length = static_cast<DWORD>(total);
    return ERROR_SUCCESS;
}

template<class Write>
DWORD streamMultipart(const MultipartUpload& upload, const std::atomic<bool>& cancel, Write write, wstring& error) {
    char buffer[uploadChunkSize];
    for (const auto& part : upload.parts) {
        if (cancel.load()) return ERROR_WINHTTP_OPERATION_CANCELLED;
        if (DWORD code = write(part.header)) return code;
        if (part.file) {
            for (DWORD left = part.fileSize; left;) {
                if (cancel.load()) return ERROR_WINHTTP_OPERATION_CANCELLED;
                DWORD n = 0;
                if (!ReadFile(part.file.get(), buffer, std::min(left, uploadChunkSize), &n, nullptr) || !n) {
                    error = L"读取表单文件失败，上传已中止。";
                    return ERROR_READ_FAULT;
                }
                if (DWORD code = write(std::string_view(buffer, n))) return code;
                left -= n;
            }
        } else if (DWORD code = write(part.text)) {
            return code;
        }
        if (DWORD code = write("\r\n")) return code;
    }
    return write(upload.closing);
}

DWORD writeUpload(HINTERNET request, const std::atomic<bool>& cancel, std::string_view data) {
    while (!data.empty()) {
        if (cancel.load()) return ERROR_WINHTTP_OPERATION_CANCELLED;
        const DWORD size = static_cast<DWORD>(std::min<size_t>(uploadChunkSize, data.size()));
        DWORD written = 0;
        if (!WinHttpWriteData(request, data.data(), size, &written)) return GetLastError();
        if (!written) return ERROR_WINHTTP_CONNECTION_ERROR;
        data.remove_prefix(written);
    }
    return ERROR_SUCCESS;
}

DWORD sendMultipart(HINTERNET request, const MultipartUpload& upload, const std::atomic<bool>& cancel,
                    wstring& error) {
    const auto write = [&](std::string_view chunk) { return writeUpload(request, cancel, chunk); };
    // A 307/308 can require an explicit replay because WinHTTP does not own the
    // streamed bytes. Never retry ordinary transport failures for a write.
    constexpr int maxReplays = 10;
    for (int attempt = 0; attempt <= maxReplays; ++attempt) {
        if (cancel.load()) return ERROR_WINHTTP_OPERATION_CANCELLED;
        if (attempt) {
            for (const auto& part : upload.parts) {
                if (part.file && !SetFilePointerEx(part.file.get(), {}, nullptr, FILE_BEGIN)) {
                    error = L"无法重新读取表单文件，上传已中止。";
                    return ERROR_READ_FAULT;
                }
            }
        }
        DWORD code = ERROR_SUCCESS;
        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA,
                                0, upload.length, 0)) {
            code = GetLastError();
        } else {
            code = streamMultipart(upload, cancel, write, error);
            if (!code && !cancel.load() && !WinHttpReceiveResponse(request, nullptr)) code = GetLastError();
        }
        if (code != ERROR_WINHTTP_RESEND_REQUEST) return code;
    }
    return ERROR_WINHTTP_RESEND_REQUEST;
}
}

// Used by callers that explicitly need an encoded body. The HTTP path streams it.
bool buildMultipartFormBody(const std::vector<KeyValueEntry>& fields, const string& boundary,
                            string& body, wstring& error) {
    body.clear();
    error.clear();
    MultipartUpload upload;
    const std::atomic<bool> cancel{false};
    if (prepareMultipart(fields, boundary, upload, cancel, error)) return false;
    body.reserve(upload.length);
    const auto append = [&](std::string_view chunk) { body.append(chunk); return DWORD{ERROR_SUCCESS}; };
    if (!streamMultipart(upload, cancel, append, error)) return true;
    body.clear();
    return false;
}

bool isValidHttpUrl(const RequestSnapshot& request) {
    return parseHttpUrl(request, nullptr);
}

HttpResult executeHttp(const RequestSnapshot& input, std::atomic<bool>& cancel,
                       std::atomic<HINTERNET>* activeRequest, ResponseMode mode, HttpTimeouts timeouts) {
    HttpResult result;
    const auto started = std::chrono::steady_clock::now();
    auto setFailureBody = [&](const wstring& message) {
        result.errorMessage = message;
        result.rawBody = toUtf8(message);
        if (mode == ResponseMode::Full) result.prettyBody = result.rawBody;
    };
    if(cancel.load()){result.cancelled=true;setFailureBody(L"请求已取消。");return result;}
    HttpTarget target;
    if (!parseHttpUrl(input, &target)) {
        result.errorCode = ERROR_WINHTTP_INVALID_URL;
        setFailureBody(normalizedHttpError(result.errorCode));
        return result;
    }
    const bool multipart = input.bodyType == "Multipart Form Data";
    MultipartUpload upload;
    string formBody, boundary;
    wstring uploadError;
    std::string_view body = input.body.text();
    if (input.bodyType == "Form URL Encoded") {
        formBody = buildFormBody(input.formFields);
        body = formBody;
    } else if (multipart) {
        body = {};
        boundary = "----FeatherApi" + newId();
        const DWORD code = prepareMultipart(input.formFields, boundary, upload, cancel, uploadError);
        if (code) {
            result.cancelled = cancel.load();
            result.errorCode = result.cancelled ? 0 : code;
            setFailureBody(result.cancelled ? L"请求已取消。" : uploadError);
            result.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
            return result;
        }
    } else if (input.bodyType == "None") {
        body = {};
    }
    if (body.size() > MAXDWORD) {
        result.errorCode = ERROR_FILE_TOO_LARGE;
        setFailureBody(L"请求正文超过 4 GB，请分批发送。");
        return result;
    }

    wstring headers;
    bool hasContentType = false;
    for (const auto& entry : input.headers) {
        if (!entry.enabled) continue;
        const string key = trimAscii(entry.key);
        if (key.empty()) continue;
        const bool type = _stricmp(key.c_str(), "Content-Type") == 0;
        const bool length = _stricmp(key.c_str(), "Content-Length") == 0;
        // Multipart framing is owned by the encoder, including for imported requests.
        if ((multipart || input.bodyType == "None") && (type || length)) continue;
        if (multipart && _stricmp(key.c_str(), "Transfer-Encoding") == 0) continue;
        headers += toWide(key) + L": " + toWide(entry.value) + L"\r\n";
        if (type) hasContentType = true;
    }
    if(!hasContentType&&input.bodyType=="JSON")headers+=L"Content-Type: application/json; charset=utf-8\r\n";
    if(!hasContentType&&input.bodyType=="Form URL Encoded")headers+=L"Content-Type: application/x-www-form-urlencoded\r\n";
    if(multipart)headers+=L"Content-Type: multipart/form-data; boundary="+toWide(boundary)+L"\r\n";
    if(!hasContentType&&input.bodyType=="Raw")headers+=L"Content-Type: text/plain; charset=utf-8\r\n";

    // A WinHTTP session owns its automatic cookie cache. Keep it local to this
    // request and its redirects instead of sharing cookies between tabs.
    HINTERNET session=openSession();
    HINTERNET connection = session ? WinHttpConnect(session, target.host.c_str(), target.port, 0) : nullptr;
    HINTERNET request = connection ? WinHttpOpenRequest(connection, toWide(input.method).c_str(),
        target.object.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        target.secure ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    DWORD headerTimeout = static_cast<DWORD>(timeouts.receiveMs);
    DWORD code = ERROR_SUCCESS;
    if (!request ||
        !WinHttpSetTimeouts(request, timeouts.resolveMs, timeouts.connectMs, timeouts.sendMs, timeouts.receiveMs) ||
        !setResponseTimeout(request, headerTimeout) ||
        !WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
        (!headers.empty() && !WinHttpAddRequestHeaders(request, headers.c_str(), DWORD(-1), WINHTTP_ADDREQ_FLAG_ADD))) {
        code = GetLastError();
    }
    if (activeRequest) activeRequest->store(request);
    if (!code && !cancel.load() && multipart) {
        code = sendMultipart(request, upload, cancel, uploadError);
        upload.parts.clear();
    } else if (!code && !cancel.load()) {
        const DWORD bodySize = static_cast<DWORD>(body.size());
        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                                bodySize, bodySize, 0)) {
            code = GetLastError();
        }
        if (!code && !cancel.load() && !WinHttpReceiveResponse(request, nullptr)) code = GetLastError();
    }
    if (!code && !cancel.load()) {
        DWORD finalUrlSize=0;WinHttpQueryOption(request,WINHTTP_OPTION_URL,nullptr,&finalUrlSize);
        if(GetLastError()==ERROR_INSUFFICIENT_BUFFER&&finalUrlSize){wstring finalUrl(finalUrlSize/sizeof(wchar_t),L'\0');if(WinHttpQueryOption(request,WINHTTP_OPTION_URL,finalUrl.data(),&finalUrlSize)){while(!finalUrl.empty()&&!finalUrl.back())finalUrl.pop_back();result.finalUrl=toUtf8(finalUrl);}}
        DWORD size=sizeof(result.statusCode);
        WinHttpQueryHeaders(request,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,WINHTTP_HEADER_NAME_BY_INDEX,
                            &result.statusCode,&size,WINHTTP_NO_HEADER_INDEX);
        DWORD statusTextSize=0;WinHttpQueryHeaders(request,WINHTTP_QUERY_STATUS_TEXT,WINHTTP_HEADER_NAME_BY_INDEX,nullptr,&statusTextSize,WINHTTP_NO_HEADER_INDEX);
        if(GetLastError()==ERROR_INSUFFICIENT_BUFFER&&statusTextSize){wstring text(statusTextSize/sizeof(wchar_t),L'\0');if(WinHttpQueryHeaders(request,WINHTTP_QUERY_STATUS_TEXT,WINHTTP_HEADER_NAME_BY_INDEX,text.data(),&statusTextSize,WINHTTP_NO_HEADER_INDEX)){while(!text.empty()&&!text.back())text.pop_back();result.statusText=std::move(text);}}
        DWORD headerSize=0;WinHttpQueryHeaders(request,WINHTTP_QUERY_RAW_HEADERS_CRLF,WINHTTP_HEADER_NAME_BY_INDEX,nullptr,&headerSize,WINHTTP_NO_HEADER_INDEX);
        if(GetLastError()==ERROR_INSUFFICIENT_BUFFER&&headerSize) {
            wstring rawHeaders(headerSize/sizeof(wchar_t),L'\0');
            if(WinHttpQueryHeaders(request,WINHTTP_QUERY_RAW_HEADERS_CRLF,WINHTTP_HEADER_NAME_BY_INDEX,rawHeaders.data(),&headerSize,WINHTTP_NO_HEADER_INDEX))
                result.headers=parseHeaders(rawHeaders);
        }
        std::stable_sort(result.headers.begin(),result.headers.end(),[](const KeyValueEntry& left,const KeyValueEntry& right){return _stricmp(left.key.c_str(),right.key.c_str())<0;});
        char buffer[8192];DWORD read=0;
        while(!cancel) {
            if(!WinHttpReadData(request,buffer,sizeof(buffer),&read)){code=GetLastError();break;}
            if(!read)break;size_t remaining=5*1024*1024-result.rawBody.size();if(!remaining){result.truncated=true;break;}size_t take=std::min<size_t>(read,remaining);result.rawBody.append(buffer,take);if(take<read){result.truncated=true;break;}
        }
    }
    result.cancelled=cancel.load();
    result.transportSuccess=!code&&!result.cancelled;
    if(result.cancelled)setFailureBody(L"请求已取消。");
    else if(!result.transportSuccess) {
        result.errorCode=code;
        setFailureBody(uploadError.empty() ? normalizedHttpError(code) : uploadError);
    }
    if(result.transportSuccess){
        result.rawBody=decodeBody(std::move(result.rawBody),result.headers);
        formatResponseBody(result, mode);
    }
    result.durationMs=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();
    if(activeRequest){HINTERNET owned=activeRequest->exchange(nullptr);if(owned)WinHttpCloseHandle(owned);}
    else if(request)WinHttpCloseHandle(request);
    if(connection)WinHttpCloseHandle(connection);if(session)WinHttpCloseHandle(session);
    return result;
}
