// rt_http.cpp - MKOD runtime: HTTP/1.1 server, HTTP(S) client (WinHTTP) and
// URL helpers.
#include <windows.h>
#include <winhttp.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

struct HttpServerHandle {
    SOCKET listener = INVALID_SOCKET;
};

struct HttpRequestHandle {
    SOCKET socket = INVALID_SOCKET;
    std::string method;
    std::string target;
    std::string path;
    std::string query;
    std::string version;
    std::vector<std::string> names;
    std::vector<std::string> values;
    std::string body;
    // Bytes received after the headers that are not part of the body. A
    // protocol upgrade (std.websocket) takes them over as the first frames.
    std::string extra;
};

std::string lower(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string trim(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
    while (end > begin &&
           (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r'))
        --end;
    return text.substr(begin, end - begin);
}

const char* statusText(int32_t status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 415: return "Unsupported Media Type";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 503: return "Service Unavailable";
        default: return "OK";
    }
}

bool sendAll(SOCKET socket, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const int chunk =
            send(socket, data.data() + sent, static_cast<int>(data.size() - sent), 0);
        if (chunk <= 0) return false;
        sent += static_cast<size_t>(chunk);
    }
    return true;
}

bool ensureWinsock() {
    static const bool ready = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
}

}  // namespace

extern "C" {

void* mk_http_server_new(const char* address, int32_t port) {
    if (!ensureWinsock()) return nullptr;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) return nullptr;
    BOOL reuse = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
               sizeof(reuse));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(static_cast<u_short>(port));
    if (address != nullptr && *address != '\0') {
        inet_pton(AF_INET, address, &local.sin_addr);
    } else {
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    if (bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
        listen(listener, SOMAXCONN) != 0) {
        closesocket(listener);
        mk_rt_set_last_error("cannot bind the HTTP server socket");
        return nullptr;
    }
    auto* server = new HttpServerHandle();
    server->listener = listener;
    return server;
}

int32_t mk_http_server_port(void* handle) {
    auto* server = static_cast<HttpServerHandle*>(handle);
    if (server == nullptr) return -1;
    sockaddr_in address{};
    int length = sizeof(address);
    if (getsockname(server->listener, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        return -1;
    }
    return ntohs(address.sin_port);
}

void mk_http_server_free(void* handle) {
    auto* server = static_cast<HttpServerHandle*>(handle);
    if (server == nullptr) return;
    if (server->listener != INVALID_SOCKET) closesocket(server->listener);
    delete server;
}

void* mk_http_accept(void* handle, int32_t timeout_ms) {
    auto* server = static_cast<HttpServerHandle*>(handle);
    if (server == nullptr) return nullptr;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(server->listener, &readable);
    timeval wait{};
    const int32_t budget = timeout_ms < 0 ? 30000 : timeout_ms;
    wait.tv_sec = budget / 1000;
    wait.tv_usec = (budget % 1000) * 1000;
    if (select(0, &readable, nullptr, nullptr, &wait) <= 0) return nullptr;
    const SOCKET client = accept(server->listener, nullptr, nullptr);
    if (client == INVALID_SOCKET) return nullptr;
    DWORD receiveTimeout = 10000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&receiveTimeout),
               sizeof(receiveTimeout));

    std::string data;
    char buffer[8192];
    while (data.find("\r\n\r\n") == std::string::npos) {
        const int received = recv(client, buffer, sizeof(buffer), 0);
        if (received <= 0) {
            closesocket(client);
            return nullptr;
        }
        data.append(buffer, static_cast<size_t>(received));
        if (data.size() > (1u << 20)) {
            closesocket(client);
            return nullptr;
        }
    }
    const size_t headerEnd = data.find("\r\n\r\n") + 4;
    const std::string head = data.substr(0, headerEnd);

    auto* request = new HttpRequestHandle();
    request->socket = client;
    const size_t lineEnd = head.find("\r\n");
    const std::string requestLine =
        head.substr(0, lineEnd == std::string::npos ? head.size() : lineEnd);
    {
        const size_t first = requestLine.find(' ');
        const size_t second =
            first == std::string::npos ? std::string::npos : requestLine.find(' ', first + 1);
        if (first != std::string::npos) {
            request->method = requestLine.substr(0, first);
            request->target = second == std::string::npos
                                  ? requestLine.substr(first + 1)
                                  : requestLine.substr(first + 1, second - first - 1);
            if (second != std::string::npos) request->version = requestLine.substr(second + 1);
        }
        const size_t question = request->target.find('?');
        request->path = question == std::string::npos ? request->target
                                                      : request->target.substr(0, question);
        request->query = question == std::string::npos
                             ? std::string()
                             : request->target.substr(question + 1);
    }
    {
        size_t pos = (lineEnd == std::string::npos) ? head.size() : lineEnd + 2;
        while (pos < head.size()) {
            size_t end = head.find("\r\n", pos);
            if (end == std::string::npos) end = head.size();
            const std::string line = head.substr(pos, end - pos);
            const size_t colon = line.find(':');
            if (colon != std::string::npos) {
                request->names.push_back(lower(trim(line.substr(0, colon))));
                request->values.push_back(trim(line.substr(colon + 1)));
            }
            pos = end + 2;
        }
    }

    int64_t contentLength = 0;
    for (size_t i = 0; i < request->names.size(); ++i) {
        if (request->names[i] == "content-length") {
            contentLength = std::strtoll(request->values[i].c_str(), nullptr, 10);
        }
    }
    request->body = data.substr(headerEnd);
    while (static_cast<int64_t>(request->body.size()) < contentLength) {
        const int received = recv(client, buffer, sizeof(buffer), 0);
        if (received <= 0) break;
        request->body.append(buffer, static_cast<size_t>(received));
    }
    if (static_cast<int64_t>(request->body.size()) > contentLength) {
        request->extra = request->body.substr(static_cast<size_t>(contentLength));
        request->body.resize(static_cast<size_t>(contentLength));
    }
    return request;
}

void mk_req_method(void* handle, void* out) {
    if (handle == nullptr || out == nullptr) return;
    *static_cast<std::string*>(out) = static_cast<HttpRequestHandle*>(handle)->method;
}

void mk_req_path(void* handle, void* out) {
    if (handle == nullptr || out == nullptr) return;
    *static_cast<std::string*>(out) = static_cast<HttpRequestHandle*>(handle)->path;
}

void mk_req_query(void* handle, void* out) {
    if (handle == nullptr || out == nullptr) return;
    *static_cast<std::string*>(out) = static_cast<HttpRequestHandle*>(handle)->query;
}

void mk_req_body(void* handle, void* out) {
    if (handle == nullptr || out == nullptr) return;
    *static_cast<std::string*>(out) = static_cast<HttpRequestHandle*>(handle)->body;
}

int32_t mk_req_header_count(void* handle) {
    if (handle == nullptr) return 0;
    return static_cast<int32_t>(static_cast<HttpRequestHandle*>(handle)->names.size());
}

int32_t mk_req_header_at(void* handle, int32_t index, void* outName, void* outValue) {
    auto* request = static_cast<HttpRequestHandle*>(handle);
    if (request == nullptr || index < 0 ||
        static_cast<size_t>(index) >= request->names.size()) {
        return 0;
    }
    if (outName != nullptr)
        *static_cast<std::string*>(outName) = request->names[static_cast<size_t>(index)];
    if (outValue != nullptr)
        *static_cast<std::string*>(outValue) = request->values[static_cast<size_t>(index)];
    return 1;
}

int32_t mk_req_header(void* handle, const char* name, void* out) {
    auto* request = static_cast<HttpRequestHandle*>(handle);
    if (request == nullptr || name == nullptr) return 0;
    const std::string wanted = lower(name);
    for (size_t i = 0; i < request->names.size(); ++i) {
        if (request->names[i] == wanted) {
            if (out != nullptr) *static_cast<std::string*>(out) = request->values[i];
            return 1;
        }
    }
    if (out != nullptr) static_cast<std::string*>(out)->clear();
    return 0;
}

// All request headers as one CRLF separated text block ("Name: value\r\n").
void mk_req_headers_text(void* handle, void* out) {
    if (out == nullptr) return;
    auto* request = static_cast<HttpRequestHandle*>(handle);
    std::string text;
    if (request != nullptr) {
        for (size_t i = 0; i < request->names.size(); ++i) {
            text += request->names[i];
            text += ": ";
            text += request->values[i];
            text += "\r\n";
        }
    }
    *static_cast<std::string*>(out) = text;
}

int32_t mk_resp_send(void* handle, int32_t status, const char* contentType, const char* body,
                     int32_t bodyLength) {
    auto* request = static_cast<HttpRequestHandle*>(handle);
    if (request == nullptr) return 0;
    const int32_t size = body == nullptr
                             ? 0
                             : (bodyLength < 0 ? static_cast<int32_t>(std::strlen(body))
                                               : bodyLength);
    std::string response =
        "HTTP/1.1 " + std::to_string(status) + " " + statusText(status) + "\r\n";
    response += "Content-Type: ";
    response += (contentType == nullptr ? "text/plain; charset=utf-8" : contentType);
    response += "\r\nContent-Length: " + std::to_string(size) + "\r\n";
    response += "Connection: close\r\nServer: MKOD\r\n\r\n";
    if (size > 0) response.append(body, static_cast<size_t>(size));
    return sendAll(request->socket, response) ? 1 : 0;
}

void mk_req_free(void* handle) {
    auto* request = static_cast<HttpRequestHandle*>(handle);
    if (request == nullptr) return;
    if (request->socket != INVALID_SOCKET) {
        shutdown(request->socket, SD_BOTH);
        closesocket(request->socket);
    }
    delete request;
}

// Socket takeover for protocol upgrades (MKOD 1.0.3). Returns the raw SOCKET
// value (0 when the request is gone) and detaches it from the request, so the
// caller owns the connection and mk_req_free() no longer closes it. This is
// what std.websocket uses to upgrade a std.http.HttpServer request.
int64_t mk_req_take_socket(void* handle) {
    auto* request = static_cast<HttpRequestHandle*>(handle);
    if (request == nullptr || request->socket == INVALID_SOCKET) return 0;
    const SOCKET socket = request->socket;
    request->socket = INVALID_SOCKET;
    return static_cast<int64_t>(static_cast<uintptr_t>(socket));
}

// Writes raw bytes to the request's connection (used for the 101 response of
// a protocol upgrade).
int32_t mk_req_send_raw(void* handle, const void* data, int32_t length) {
    auto* request = static_cast<HttpRequestHandle*>(handle);
    if (request == nullptr || request->socket == INVALID_SOCKET) return 0;
    if (data == nullptr || length < 0) return 0;
    return sendAll(request->socket,
                   std::string(static_cast<const char*>(data), static_cast<size_t>(length)))
               ? 1
               : 0;
}

// HTTP version of the request line ("HTTP/1.1").
void mk_req_version(void* handle, void* out) {
    if (handle == nullptr || out == nullptr) return;
    *static_cast<std::string*>(out) = static_cast<HttpRequestHandle*>(handle)->version;
}

// Bytes that arrived together with the headers but are not part of the body
// (moved to `out`, the request keeps none). A protocol upgrade uses them as
// the first WebSocket frames.
int64_t mk_req_take_extra(void* handle, void* out) {
    auto* request = static_cast<HttpRequestHandle*>(handle);
    if (request == nullptr) return 0;
    if (out != nullptr) *static_cast<std::string*>(out) = request->extra;
    const int64_t size = static_cast<int64_t>(request->extra.size());
    request->extra.clear();
    return size;
}

// ---------------------------------------------------------------------------
// HTTP(S) client on WinHTTP (the same TLS stack as the operating system, so
// HTTPS never depends on a hand written implementation).
// ---------------------------------------------------------------------------
// Shared WinHTTP client implementation. `maxBody` limits the response body
// (0 = unlimited, -1 = error "response body exceeds the limit"),
// `followRedirects` = 0 disables automatic redirects, and `outFile` (when not
// null) streams the body into that file instead of into `outBody`.
int32_t clientRequestImpl(const char* method, const char* url, const char* extraHeaders,
                          const char* body, int32_t bodyLength, int32_t timeout_ms,
                          int64_t maxBody, int32_t followRedirects, int32_t* outStatus,
                          void* outHeaders, void* outBody, void* outError,
                          const char* outFile, void* outReceived) {
    auto fail = [&](const char* message) {
        if (outError != nullptr) *static_cast<std::string*>(outError) = message;
        if (outStatus != nullptr) *outStatus = 0;
        return 0;
    };
    if (url == nullptr) return fail("no URL");

    std::wstring wideUrl;
    {
        const int length = MultiByteToWideChar(CP_UTF8, 0, url, -1, nullptr, 0);
        if (length > 1) wideUrl.resize(static_cast<size_t>(length - 1));
        if (length > 1) MultiByteToWideChar(CP_UTF8, 0, url, -1, wideUrl.data(), length);
    }
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256] = {0};
    wchar_t path[4096] = {0};
    wchar_t extra[4096] = {0};
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 4096;
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &parts)) {
        return fail("cannot parse the URL");
    }
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    std::wstring target = path;
    target += extra;

    HINTERNET session = WinHttpOpen(L"MKOD/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) return fail("WinHttpOpen failed");
    const int32_t budget = timeout_ms <= 0 ? 30000 : timeout_ms;
    WinHttpSetTimeouts(session, budget, budget, budget, budget);

    HINTERNET connection = WinHttpConnect(session, host, parts.nPort, 0);
    if (connection == nullptr) {
        WinHttpCloseHandle(session);
        return fail("WinHttpConnect failed");
    }
    std::wstring verb;
    {
        const char* text = method == nullptr ? "GET" : method;
        const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
        if (length > 1) verb.resize(static_cast<size_t>(length - 1));
        if (length > 1) MultiByteToWideChar(CP_UTF8, 0, text, -1, verb.data(), length);
    }
    HINTERNET request = WinHttpOpenRequest(
        connection, verb.c_str(), target.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == nullptr) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpOpenRequest failed");
    }
    if (followRedirects == 0) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    } else {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }
    if (extraHeaders != nullptr && *extraHeaders != '\0') {
        const int length = MultiByteToWideChar(CP_UTF8, 0, extraHeaders, -1, nullptr, 0);
        std::wstring headers;
        if (length > 1) headers.resize(static_cast<size_t>(length - 1));
        if (length > 1) MultiByteToWideChar(CP_UTF8, 0, extraHeaders, -1, headers.data(), length);
        WinHttpAddRequestHeaders(request, headers.c_str(), static_cast<DWORD>(-1),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    const int32_t size = body == nullptr
                             ? 0
                             : (bodyLength < 0 ? static_cast<int32_t>(std::strlen(body))
                                               : bodyLength);
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            size > 0 ? const_cast<char*>(body) : WINHTTP_NO_REQUEST_DATA,
                            static_cast<DWORD>(size), static_cast<DWORD>(size), 0)) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpSendRequest failed");
    }
    if (!WinHttpReceiveResponse(request, nullptr)) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpReceiveResponse failed");
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                        WINHTTP_NO_HEADER_INDEX);
    if (outStatus != nullptr) *outStatus = static_cast<int32_t>(statusCode);
    if (outHeaders != nullptr) {
        auto& headers = *static_cast<std::vector<std::string>*>(outHeaders);
        headers.clear();
        DWORD bytes = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                            WINHTTP_NO_OUTPUT_BUFFER, &bytes, WINHTTP_NO_HEADER_INDEX);
        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && bytes > 0) {
            std::wstring raw(bytes / sizeof(wchar_t) + 1, L'\0');
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                    WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &bytes,
                                    WINHTTP_NO_HEADER_INDEX)) {
                const int length = WideCharToMultiByte(CP_UTF8, 0, raw.c_str(), -1, nullptr, 0,
                                                       nullptr, nullptr);
                std::string text;
                if (length > 1) text.resize(static_cast<size_t>(length - 1));
                if (length > 1) {
                    WideCharToMultiByte(CP_UTF8, 0, raw.c_str(), -1, text.data(), length, nullptr,
                                        nullptr);
                }
                size_t pos = 0;
                while (pos < text.size()) {
                    size_t end = text.find("\r\n", pos);
                    if (end == std::string::npos) end = text.size();
                    const std::string line = text.substr(pos, end - pos);
                    if (!line.empty()) headers.push_back(line);
                    pos = end + 2;
                }
            }
        }
    }

    std::string received;
    std::ofstream file;
    if (outFile != nullptr) {
        file.open(outFile, std::ios::binary | std::ios::trunc);
        if (!file) {
            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            return fail("cannot open the output file");
        }
    }
    int64_t total = 0;
    bool tooLarge = false;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0) break;
        chunk.resize(read);
        total += static_cast<int64_t>(chunk.size());
        if (maxBody > 0 && total > maxBody) {
            tooLarge = true;
            break;
        }
        if (outFile != nullptr) {
            file.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
            if (!file) {
                WinHttpCloseHandle(request);
                WinHttpCloseHandle(connection);
                WinHttpCloseHandle(session);
                return fail("cannot write the output file");
            }
        } else {
            received += chunk;
        }
    }
    if (outFile != nullptr) file.close();
    if (tooLarge) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        if (outReceived != nullptr) *static_cast<int64_t*>(outReceived) = total;
        if (outError != nullptr) *static_cast<std::string*>(outError) = "response body exceeds the limit";
        return 0;
    }
    if (outBody != nullptr) *static_cast<std::string*>(outBody) = std::move(received);
    if (outReceived != nullptr) *static_cast<int64_t*>(outReceived) = total;
    if (outError != nullptr) static_cast<std::string*>(outError)->clear();
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return 1;
}

// Existing entry point: unlimited body, automatic redirects.
int32_t mk_http_client_request(const char* method, const char* url, const char* extraHeaders,
                               const char* body, int32_t bodyLength, int32_t timeout_ms,
                               int32_t* outStatus, void* outHeaders, void* outBody,
                               void* outError) {
    return clientRequestImpl(method, url, extraHeaders, body, bodyLength, timeout_ms, 0, 1,
                             outStatus, outHeaders, outBody, outError, nullptr, nullptr);
}

// MKOD 1.0.3: with a response body limit and redirect control.
int32_t mk_http_client_request_ex(const char* method, const char* url, const char* extraHeaders,
                                  const char* body, int32_t bodyLength, int32_t timeout_ms,
                                  int64_t max_body, int32_t follow_redirects,
                                  int32_t* outStatus, void* outHeaders, void* outBody,
                                  void* outError) {
    return clientRequestImpl(method, url, extraHeaders, body, bodyLength, timeout_ms, max_body,
                             follow_redirects, outStatus, outHeaders, outBody, outError, nullptr,
                             nullptr);
}

// MKOD 1.0.3: streams the response body into `path` instead of memory.
int32_t mk_http_client_download(const char* method, const char* url, const char* extraHeaders,
                                const char* body, int32_t bodyLength, int32_t timeout_ms,
                                const char* path, int32_t* outStatus, void* outHeaders,
                                int64_t* outBytes, void* outError) {
    return clientRequestImpl(method, url, extraHeaders, body, bodyLength, timeout_ms, 0, 1,
                             outStatus, outHeaders, nullptr, outError, path, outBytes);
}

// ---------------------------------------------------------------------------
// URL helpers
// ---------------------------------------------------------------------------
void mk_url_encode(const char* text, void* out) {
    if (out == nullptr) return;
    static const char hexDigits[] = "0123456789ABCDEF";
    std::string encoded;
    for (const char* p = text; p != nullptr && *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (plain) {
            encoded.push_back(static_cast<char>(c));
        } else {
            encoded.push_back('%');
            encoded.push_back(hexDigits[c >> 4]);
            encoded.push_back(hexDigits[c & 0x0F]);
        }
    }
    *static_cast<std::string*>(out) = encoded;
}

void mk_url_decode(const char* text, void* out) {
    if (out == nullptr) return;
    std::string decoded;
    for (const char* p = text; p != nullptr && *p != '\0'; ++p) {
        if (*p == '%' && p[1] != '\0' && p[2] != '\0') {
            const auto hexValue = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int high = hexValue(p[1]);
            const int low = hexValue(p[2]);
            if (high >= 0 && low >= 0) {
                decoded.push_back(static_cast<char>((high << 4) | low));
                p += 2;
                continue;
            }
        }
        decoded.push_back(*p == '+' ? ' ' : *p);
    }
    *static_cast<std::string*>(out) = decoded;
}

void mk_url_parse(const char* url, void* outScheme, void* outHost, int32_t* outPort,
                  void* outPath, void* outQuery) {
    std::string scheme = "http";
    std::string host;
    std::string path = "/";
    std::string query;
    int32_t port = -1;
    std::string text = url == nullptr ? std::string() : std::string(url);
    const size_t schemeEnd = text.find("://");
    if (schemeEnd != std::string::npos) {
        scheme = text.substr(0, schemeEnd);
        text = text.substr(schemeEnd + 3);
    }
    const size_t pathStart = text.find('/');
    const std::string authority =
        pathStart == std::string::npos ? text : text.substr(0, pathStart);
    const std::string remainder =
        pathStart == std::string::npos ? std::string() : text.substr(pathStart);
    const size_t colon = authority.find(':');
    if (colon != std::string::npos) {
        host = authority.substr(0, colon);
        port = std::atoi(authority.c_str() + colon + 1);
    } else {
        host = authority;
    }
    if (port < 0) port = scheme == "https" ? 443 : 80;
    const size_t question = remainder.find('?');
    if (question != std::string::npos) {
        path = remainder.substr(0, question);
        query = remainder.substr(question + 1);
    } else {
        path = remainder;
    }
    if (path.empty()) path = "/";
    if (outScheme != nullptr) *static_cast<std::string*>(outScheme) = scheme;
    if (outHost != nullptr) *static_cast<std::string*>(outHost) = host;
    if (outPort != nullptr) *outPort = port;
    if (outPath != nullptr) *static_cast<std::string*>(outPath) = path;
    if (outQuery != nullptr) *static_cast<std::string*>(outQuery) = query;
}

int32_t mk_query_parse(const char* query, void* outKeys, void* outValues) {
    if (query == nullptr || outKeys == nullptr || outValues == nullptr) return 0;
    auto& keys = *static_cast<std::vector<std::string>*>(outKeys);
    auto& values = *static_cast<std::vector<std::string>*>(outValues);
    keys.clear();
    values.clear();
    const std::string text = query;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t amp = text.find('&', pos);
        const std::string pair =
            amp == std::string::npos ? text.substr(pos) : text.substr(pos, amp - pos);
        if (!pair.empty()) {
            const size_t equals = pair.find('=');
            const std::string key = equals == std::string::npos ? pair : pair.substr(0, equals);
            const std::string value =
                equals == std::string::npos ? std::string() : pair.substr(equals + 1);
            std::string decodedKey;
            std::string decodedValue;
            mk_url_decode(key.c_str(), &decodedKey);
            mk_url_decode(value.c_str(), &decodedValue);
            keys.push_back(decodedKey);
            values.push_back(decodedValue);
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return static_cast<int32_t>(keys.size());
}

void mk_http_mime_type(const char* path, void* out) {
    if (out == nullptr) return;
    const std::string name = path == nullptr ? std::string() : std::string(path);
    const size_t dot = name.find_last_of('.');
    const std::string extension =
        dot == std::string::npos ? std::string() : lower(name.substr(dot + 1));
    std::string type = "application/octet-stream";
    if (extension == "html" || extension == "htm") {
        type = "text/html; charset=utf-8";
    } else if (extension == "css") {
        type = "text/css; charset=utf-8";
    } else if (extension == "js" || extension == "mjs") {
        type = "application/javascript; charset=utf-8";
    } else if (extension == "json") {
        type = "application/json; charset=utf-8";
    } else if (extension == "txt" || extension == "log" || extension == "md") {
        type = "text/plain; charset=utf-8";
    } else if (extension == "svg") {
        type = "image/svg+xml";
    } else if (extension == "png") {
        type = "image/png";
    } else if (extension == "jpg" || extension == "jpeg") {
        type = "image/jpeg";
    } else if (extension == "gif") {
        type = "image/gif";
    } else if (extension == "ico") {
        type = "image/x-icon";
    } else if (extension == "wasm") {
        type = "application/wasm";
    } else if (extension == "pdf") {
        type = "application/pdf";
    } else if (extension == "zip") {
        type = "application/zip";
    }
    *static_cast<std::string*>(out) = type;
}

}  // extern "C"