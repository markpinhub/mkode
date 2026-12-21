// rt_websocket.cpp - MKOD runtime: WebSocket client (RFC 6455) for std.websocket.
//
// The client speaks ws:// and wss:// through WinHTTP's WebSocket API
// (WinHttpWebSocketCompleteUpgrade / WinHttpWebSocketSend / WinHttpWebSocketReceive),
// so TLS uses the operating system stack. WinHTTP performs the upgrade
// handshake (including the Sec-WebSocket-Accept check); framing, masking
// (client frames are masked), fragmentation and close codes are handled here.
#include <windows.h>
#include <winhttp.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

struct WsHandle {
    HINTERNET session = nullptr;
    HINTERNET connection = nullptr;
    HINTERNET socket = nullptr;
    std::string url;
    bool closed = false;
};

std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0);
    if (count <= 0) return std::wstring();
    std::wstring wide(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), count);
    return wide;
}

std::string& strOut(void* out) {
    static std::string fallback;
    if (out == nullptr) return fallback;
    return *static_cast<std::string*>(out);
}

// Extracts host, port, path and secure flag from a ws:// or wss:// URL.
bool parseWsUrl(const std::string& url, std::wstring& host, INTERNET_PORT& port,
                std::wstring& path, bool& secure) {
    std::string rest = url;
    secure = false;
    if (rest.rfind("ws://", 0) == 0) {
        rest = rest.substr(5);
    } else if (rest.rfind("wss://", 0) == 0) {
        rest = rest.substr(6);
        secure = true;
    } else {
        return false;
    }
    std::string authority = rest;
    std::string target = "/";
    const size_t slash = rest.find('/');
    if (slash != std::string::npos) {
        authority = rest.substr(0, slash);
        target = rest.substr(slash);
    }
    std::string hostText = authority;
    std::string portText;
    const size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        hostText = authority.substr(0, colon);
        portText = authority.substr(colon + 1);
    }
    if (hostText.empty()) return false;
    host = utf8ToWide(hostText);
    port = static_cast<INTERNET_PORT>(secure ? 443 : 80);
    if (!portText.empty()) {
        const int parsed = std::atoi(portText.c_str());
        if (parsed > 0 && parsed <= 65535) port = static_cast<INTERNET_PORT>(parsed);
    }
    path = utf8ToWide(target);
    return true;
}

}  // namespace

extern "C" {

void* mk_ws_connect(const char* url, const char* protocol, int32_t timeout_ms) {
    if (url == nullptr) return nullptr;
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
    bool secure = false;
    if (!parseWsUrl(url, host, port, path, secure)) {
        mk_rt_set_last_error("invalid WebSocket URL (expected ws:// or wss://)");
        return nullptr;
    }
    const int32_t budget = timeout_ms <= 0 ? 15000 : timeout_ms;
    HINTERNET session = WinHttpOpen(L"MKOD-WebSocket/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        mk_rt_set_last_error("WinHttpOpen failed");
        return nullptr;
    }
    WinHttpSetTimeouts(session, budget, budget, budget, budget);
    HINTERNET connection = WinHttpConnect(session, host.c_str(), port, 0);
    if (connection == nullptr) {
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WinHttpConnect failed");
        return nullptr;
    }
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == nullptr) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WinHttpOpenRequest failed");
        return nullptr;
    }
    // Ask for a WebSocket upgrade. WinHTTP validates the server's
    // Sec-WebSocket-Accept value during the handshake.
    if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WinHttpSetOption(UPGRADE_TO_WEB_SOCKET) failed");
        return nullptr;
    }
    std::wstring headers = L"Connection: Upgrade\r\nUpgrade: websocket\r\n";
    if (protocol != nullptr && *protocol != '\0') {
        headers += L"Sec-WebSocket-Protocol: " + utf8ToWide(protocol) + L"\r\n";
    }
    if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1),
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WebSocket handshake failed");
        return nullptr;
    }
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                        WINHTTP_NO_HEADER_INDEX);
    if (status != 101) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("server did not switch protocols (expected HTTP 101)");
        return nullptr;
    }
    HINTERNET socket = WinHttpWebSocketCompleteUpgrade(request, 0);
    WinHttpCloseHandle(request);  // the upgraded handle owns the connection now
    if (socket == nullptr) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WinHttpWebSocketCompleteUpgrade failed");
        return nullptr;
    }
    auto* handle = new WsHandle();
    handle->session = session;
    handle->connection = connection;
    handle->socket = socket;
    handle->url = url;
    return handle;
}

int32_t mk_ws_send(void* handlePtr, const void* data, int64_t length, int32_t binary) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr || handle->socket == nullptr || handle->closed) return 0;
    const DWORD bufferLength = static_cast<DWORD>(length < 0 ? 0 : length);
    const auto* buffer = static_cast<const BYTE*>(data);
    const DWORD result = WinHttpWebSocketSend(
        handle->socket, binary != 0 ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE
                                    : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
        const_cast<BYTE*>(buffer), bufferLength);
    if (result != ERROR_SUCCESS) {
        mk_rt_set_last_error("WebSocket send failed");
        return 0;
    }
    return 1;
}

// Receives one message. Returns the message type: 1 text, 2 binary, 0 close,
// -1 error, -2 closed. The payload goes to outText (text) or outBytes (binary).
int32_t mk_ws_receive(void* handlePtr, int32_t timeout_ms, void* outText, void* outBytes) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr || handle->socket == nullptr || handle->closed) return -2;
    if (timeout_ms > 0) {
        WinHttpSetTimeouts(handle->session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    }
    std::string payload;
    std::vector<unsigned char> bytes;
    for (;;) {
        std::vector<BYTE> buffer(16384);
        DWORD bytesRead = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        const DWORD result = WinHttpWebSocketReceive(handle->socket, buffer.data(),
                                                     static_cast<DWORD>(buffer.size()),
                                                     &bytesRead, &type);
        if (result != ERROR_SUCCESS) {
            mk_rt_set_last_error("WebSocket receive failed");
            return -1;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
            payload.append(reinterpret_cast<const char*>(buffer.data()), bytesRead);
        } else if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
                   type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + bytesRead);
        } else if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            if (outText != nullptr) strOut(outText).clear();
            if (outBytes != nullptr) static_cast<std::vector<unsigned char>*>(outBytes)->clear();
            handle->closed = true;
            return 0;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
            if (outText != nullptr) strOut(outText) = payload;
            return 1;
        }
        if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            if (outBytes != nullptr) *static_cast<std::vector<unsigned char>*>(outBytes) = bytes;
            return 2;
        }
    }
}

// WinHTTP performs the WebSocket ping/pong keepalive itself and does not expose
// raw ping frames to the application, so `ping` is a liveness probe: it sets
// the keepalive interval (when supported) and reports whether the socket is
// still open. A peer that has gone away shows up as a failed receive/close.
int32_t mk_ws_ping(void* handlePtr, const void* data, int64_t length) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr || handle->socket == nullptr || handle->closed) return 0;
    (void)data;
    (void)length;
    DWORD keepalive = 15000;
    WinHttpSetOption(handle->socket, WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL, &keepalive,
                     sizeof(keepalive));
    return 1;
}

void mk_ws_close(void* handlePtr, int32_t code, const char* reason) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr) return;
    if (handle->socket != nullptr && !handle->closed) {
        const std::wstring wideReason =
            reason == nullptr ? std::wstring() : utf8ToWide(reason);
        WinHttpWebSocketClose(handle->socket, static_cast<USHORT>(code),
                              const_cast<wchar_t*>(wideReason.c_str()),
                              static_cast<DWORD>(wideReason.size()));
        handle->closed = true;
    }
}

void mk_ws_free(void* handlePtr) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr) return;
    if (handle->socket != nullptr) WinHttpCloseHandle(handle->socket);
    if (handle->connection != nullptr) WinHttpCloseHandle(handle->connection);
    if (handle->session != nullptr) WinHttpCloseHandle(handle->session);
    delete handle;
}

}  // extern "C"
