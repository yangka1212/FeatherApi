#include <winsock2.h>
#include "infrastructure/http_client.h"
#include "platform/encoding.h"
#include "platform/identity.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <thread>

namespace {
using std::string;
namespace fs = std::filesystem;

int failures = 0;
void check(bool passed, const char* description) {
    std::cout << (passed ? "PASS  " : "FAIL  ") << description << "\n";
    if (!passed) ++failures;
}

struct TempFile {
    fs::path path = fs::temp_directory_path() / ("FeatherApi-" + newId() + ".bin");
    ~TempFile() { std::error_code ignored; fs::remove(path, ignored); }
};

struct Request {
    string headers, body;
    size_t length = 0;

    string header(const string& name) const {
        const string prefix = "\r\n" + name + ": ";
        auto pos = headers.find(prefix);
        if (pos == string::npos) return {};
        pos += prefix.size();
        return headers.substr(pos, headers.find("\r\n", pos) - pos);
    }

    bool readFrom(SOCKET client, bool stopAtFirstChunk) {
        char chunk[8192];
        for (;;) {
            const int count = recv(client, chunk, sizeof(chunk), 0);
            if (count <= 0) return false;
            if (headers.empty()) {
                body.append(chunk, count);
                auto split = body.find("\r\n\r\n");
                if (split == string::npos) continue;
                headers = body.substr(0, split + 4);
                body.erase(0, split + 4);
                const auto size = header("Content-Length");
                if (!size.empty()) length = std::stoull(size);
            } else {
                body.append(chunk, count);
            }
            if (stopAtFirstChunk && body.size() >= 8192) return true;
            if (body.size() >= length) return body.size() == length;
        }
    }
};

enum class Action { Reply, CancelUpload, Delay, Redirect307, Redirect308 };

struct Loopback {
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    string url;
    Request received, replay;
    std::atomic<bool> cancel{false};
    std::atomic<HINTERNET> active{nullptr};

    Loopback() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof(address);
        if (bind(listener, reinterpret_cast<sockaddr*>(&address), size) ||
            listen(listener, 1) || getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size)) return;
        url = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/test";
    }
    ~Loopback() { closesocket(listener); }

    SOCKET acceptClient() const {
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(listener, &ready);
        timeval wait{4, 0};
        if (select(0, &ready, nullptr, nullptr, &wait) != 1) return INVALID_SOCKET;
        SOCKET client = accept(listener, nullptr, nullptr);
        if (client != INVALID_SOCKET) {
            DWORD timeout = 3000;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        }
        return client;
    }

    static bool sendAll(SOCKET client, std::string_view data) {
        while (!data.empty()) {
            const int sent = send(client, data.data(), static_cast<int>(data.size()), 0);
            if (sent <= 0) return false;
            data.remove_prefix(static_cast<size_t>(sent));
        }
        return true;
    }

    HttpResult run(RequestSnapshot request, ResponseMode mode = ResponseMode::Full,
                   const string& type = "text/plain", Action action = Action::Reply,
                   std::string_view body = R"({"ok":1})") {
        received = {};
        replay = {};
        cancel = false;
        std::thread server([&] {
            SOCKET client = acceptClient();
            if (client == INVALID_SOCKET) return;
            if (received.readFrom(client, action == Action::CancelUpload)) {
                if (action == Action::CancelUpload) {
                    cancel = true;
                    if (auto handle = active.exchange(nullptr)) WinHttpCloseHandle(handle);
                } else if (action == Action::Delay) {
                    // WinHTTP polls some timers at multi-second intervals. Wait for
                    // the client to time out, with an independent ceiling on the fixture.
                    fd_set ready;
                    FD_ZERO(&ready);
                    FD_SET(client, &ready);
                    timeval deadline{10, 0};
                    select(0, &ready, nullptr, nullptr, &deadline);
                } else {
                    if (action == Action::Redirect307 || action == Action::Redirect308) {
                        const string status = action == Action::Redirect307 ? "307 Temporary Redirect" : "308 Permanent Redirect";
                        const string redirect = "HTTP/1.1 " + status + "\r\nLocation: " + url +
                            "/final\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                        sendAll(client, redirect);
                        closesocket(client);
                        client = acceptClient();
                        if (client == INVALID_SOCKET) return;
                        replay.readFrom(client, false);
                    }
                    const string headers = "HTTP/1.1 200 OK\r\nConnection: close\r\nSet-Cookie: demo=one; Path=/\r\n"
                                           "Content-Type: " + type + "\r\nContent-Length: " +
                                           std::to_string(body.size()) + "\r\n\r\n";
                    if (sendAll(client, headers)) sendAll(client, body);
                }
            }
            closesocket(client);
        });
        if (request.url.empty()) request.url = url;
        HttpTimeouts limits;
        if (action == Action::Delay) limits.receiveMs = 120;
        auto result = executeHttp(request, cancel, &active, mode, limits);
        server.join();
        return result;
    }
};

void checkRequestEncoding(Loopback& server) {
    RequestSnapshot request;
    request.method = "GET";
    request.bodyType = "None";
    request.url = server.url + "?existing=1#local";
    string value, encoded;
    for (int i = 0; i < 1000; ++i) {
        value += "中";
        encoded += "%E4%B8%AD";
    }
    request.query = {{true, "q", value}, {true, " x y ", " +#"}};
    const auto query = server.run(request);
    check(isValidHttpUrl(request) && query.transportSuccess &&
          server.received.headers.find("GET /test?existing=1&q=" + encoded + "&x%20y=%20%2B%23 HTTP/1.1\r\n") == 0,
          "long UTF-8 queries survive validation and transmission without the local fragment");

    const string path(9000, 'p');
    request.query.clear();
    request.url = server.url + "/" + path + "#local";
    const auto longPath = server.run(request);
    check(isValidHttpUrl(request) && longPath.transportSuccess &&
          server.received.headers.find("GET /test/" + path + " HTTP/1.1\r\n") == 0,
          "the full path reaches the server beyond the former 8K buffer");
    request.url = "ftp://127.0.0.1/file";
    check(!isValidHttpUrl(request), "the shared preflight rejects unsupported URL schemes");

    request.method = "POST";
    request.url = server.url;
    request.bodyType = "Raw";
    request.body = string(128 * 1024, 'x') + string("\0tail", 5);
    const auto submitted = request;
    request.body = "edited";
    const auto raw = server.run(submitted);
    check(raw.transportSuccess && server.received.body == submitted.body.text() &&
          server.received.body.size() == 128 * 1024 + 5 && server.received.body.back() == 'l',
          "raw HTTP preserves all submitted bytes including NUL after the draft is replaced");
    request.bodyType = "Form URL Encoded";
    request.formFields = {{false, "ignored", "field"}, {true, "  ", "ignored"},
                          {true, " a b ", string(80000, ' ')}, {true, "x+y", "%20 +&中"}};
    const auto form = server.run(request);
    check(form.transportSuccess && server.received.body == "a+b=" + string(80000, '+') +
          "&x%2By=%2520+%2B%26%E4%B8%AD", "dense form spaces, plus signs and UTF-8 are encoded exactly once");
}

void checkUploads(Loopback& server) {
    TempFile file, empty;
    string bytes(2 * 65536 + 17, '\0');
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>(i % 256);
    std::ofstream(file.path, std::ios::binary).write(bytes.data(), bytes.size());
    std::ofstream(empty.path, std::ios::binary).close();
    RequestSnapshot request;
    request.method = "POST";
    request.bodyType = "Multipart Form Data";
    request.formFields = {{true, "upload", toUtf8(file.path.wstring()), "file", ""},
                          {true, "note", "测试 + text", "string", ""},
                          {false, "skip", "missing.bin", "file", ""},
                          {true, "empty", toUtf8(empty.path.wstring()), "file", ""}};
    request.headers = {{true, "Content-Type", "multipart/form-data; boundary=stale"},
                       {true, "content-type", "multipart/form-data"}, {true, "Content-Length", "7"},
                       {true, "Transfer-Encoding", "chunked"}, {true, "X-Probe", "preserved"}};
    const auto result = server.run(request);
    const auto& wire = server.received;
    check(result.transportSuccess && result.statusCode == 200 && result.prettyBody == result.rawBody &&
          wire.length == wire.body.size() && wire.header("X-Probe") == "preserved" &&
          wire.header("Transfer-Encoding").empty(), "multipart length and custom headers reach the server");
    const auto type = wire.header("Content-Type");
    const string prefix = "multipart/form-data; boundary=";
    string expected;
    std::wstring error;
    check(type.size() > prefix.size() && type.find(prefix) == 0 &&
          buildMultipartFormBody(request.formFields, type.substr(prefix.size()), expected, error) &&
          wire.body == expected && wire.body.find(bytes) != string::npos &&
          wire.body.find("测试 + text") != string::npos && wire.body.find("missing.bin") == string::npos,
          "boundary, multiple binary chunks, empty file and UTF-8 fields match exact encoded bytes");

    request.headers.clear();
    for (auto action : {Action::Redirect307, Action::Redirect308}) {
        const auto redirected = server.run(request, ResponseMode::Full, "text/plain", action);
        check(redirected.transportSuccess && redirected.finalUrl == server.url + "/final" &&
              !wire.body.empty() && wire.body == server.replay.body && server.replay.headers.find("POST ") == 0,
              action == Action::Redirect307 ? "307 redirect preserves multipart POST and file bytes" :
                                              "308 redirect preserves multipart POST and file bytes");
    }
    request.formFields.resize(1);
    const auto fileField = request.formFields.front();
    fs::resize_file(file.path, 16 * 1024 * 1024);
    const auto cancelled = server.run(request, ResponseMode::Compact, "text/plain", Action::CancelUpload);
    check(cancelled.cancelled && !cancelled.transportSuccess && !server.active &&
          wire.body.size() >= 8192 && wire.body.size() < wire.length,
          "cancelling in the middle of a real upload stops the active request");

    request.url = server.url;
    std::atomic<bool> cancel{false};
    constexpr size_t maxFile = 100 * 1024 * 1024;
    fs::resize_file(file.path, maxFile + 1);
    const auto oversized = executeHttp(request, cancel);
    check(!oversized.transportSuccess && oversized.errorCode == ERROR_FILE_TOO_LARGE,
          "single-file size limit is checked before connecting");
    fs::resize_file(file.path, maxFile);
    request.formFields.assign(41, fileField);
    const auto tooLarge = executeHttp(request, cancel);
    check(!tooLarge.transportSuccess && tooLarge.errorCode == ERROR_FILE_TOO_LARGE &&
          tooLarge.errorMessage.find(L"4 GB") != std::wstring::npos,
          "exactly 100 MiB per file is accepted and total length is checked before DWORD narrowing");
    fs::remove(file.path);
    const auto missing = executeHttp(request, cancel);
    check(!missing.transportSuccess && missing.errorCode == ERROR_FILE_NOT_FOUND,
          "missing upload fails before a request is sent");
}

void checkResponses(Loopback& server) {
    RequestSnapshot request;
    request.method = "GET";
    request.bodyType = "None";
    const auto plain = server.run(request, ResponseMode::Compact);
    check(plain.transportSuccess && plain.rawBody == "{\"ok\":1}" && plain.prettyBody.empty() &&
          server.received.header("Cookie").empty(), "compact text keeps one body and ignores earlier cookies");
    const auto formatted = server.run(request, ResponseMode::Compact, "application/problem+json");
    check(formatted.transportSuccess && formatted.prettyBody.find("\r\n") != string::npos &&
          server.received.header("Cookie").empty(), "compact JSON keeps different formatted text and isolates cookies");
    request.headers = {{true, "Cookie", "explicit=1"}};
    const auto raw = server.run(request, ResponseMode::RawOnly, "application/json");
    check(raw.transportSuccess && raw.rawBody == formatted.rawBody && raw.prettyBody.empty() &&
          server.received.header("Cookie") == "explicit=1", "raw-only JSON skips formatting and keeps explicit cookies");
    request.method = "POST";
    const auto timedOut = server.run(request, ResponseMode::Full, "text/plain", Action::Delay);
    if (timedOut.errorCode != ERROR_WINHTTP_TIMEOUT)
        std::cerr << "expected timeout, error=" << timedOut.errorCode << " ms=" << timedOut.durationMs << "\n";
    check(!timedOut.cancelled && !timedOut.transportSuccess && timedOut.errorCode == ERROR_WINHTTP_TIMEOUT &&
          !server.active, "receive timeout is reported separately from cancellation");
}

void checkResponseLimit(Loopback& server) {
    RequestSnapshot request;
    request.method = "GET";
    request.bodyType = "None";
    constexpr size_t limit = 5 * 1024 * 1024;
    string body(limit, 'x');
    body.front() = 'a';
    body.back() = 'z';
    {
        const auto exact = server.run(request, ResponseMode::Compact, "text/plain", Action::Reply, body);
        check(exact.transportSuccess && !exact.truncated && exact.rawBody == body && exact.prettyBody.empty(),
              "compact response at 5 MiB retains one complete body without a truncation notice");
    }
    body += '!';
    const auto prefix = std::string_view(body).substr(0, limit);
    for (auto mode : {ResponseMode::Compact, ResponseMode::RawOnly, ResponseMode::Full}) {
        const auto result = server.run(request, mode, "text/plain", Action::Reply, body);
        const bool retained = result.transportSuccess && result.truncated && result.rawBody == prefix;
        if (mode == ResponseMode::Full) {
            check(retained && result.prettyBody == result.rawBody + ResponseTruncationNotice,
                  "full response keeps the first 5 MiB and appends the notice only to formatted text");
        } else {
            check(retained && result.prettyBody.empty(),
                  mode == ResponseMode::Compact ? "compact response flags truncation without duplicating the body" :
                                                  "raw-only response flags truncation without adding a notice");
        }
    }
}
}

int main() {
    // These settings affect this test process only.
    SetEnvironmentVariableW(L"FEATHERAPI_RESOLVE_TIMEOUT_MS", L"1200");
    SetEnvironmentVariableW(L"FEATHERAPI_CONNECT_TIMEOUT_MS", L"-1");
    SetEnvironmentVariableW(L"FEATHERAPI_SEND_TIMEOUT_MS", L"0");
    SetEnvironmentVariableW(L"FEATHERAPI_RECEIVE_TIMEOUT_MS", L"9999999999");
    const auto limits = HttpTimeouts::fromEnvironment();
    check(limits.resolveMs == 1200 && limits.connectMs == 15000 && limits.sendMs == 30000 &&
          limits.receiveMs == 60000, "only positive millisecond timeouts within WinHTTP's range override defaults");
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 1;
    {
        Loopback server;
        check(!server.url.empty(), "isolated loopback service starts");
        if (!server.url.empty()) {
            checkRequestEncoding(server);
            checkUploads(server);
            checkResponses(server);
            checkResponseLimit(server);
        }
    }
    WSACleanup();
    return failures ? 1 : 0;
}
