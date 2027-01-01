// rt_websocket.cpp - MKOD runtime: WebSocket (RFC 6455) client and server for
// std.websocket.
//
// MKOD 1.0.2 added a client on WinHTTP's WebSocket API (wss:// uses the
// operating system TLS stack).
//
// MKOD 1.0.3 completes the protocol:
//   - a framing layer shared by client and server over a raw SOCKET: masking,
//     fragmentation, ping/pong, close with code and reason, UTF-8 validation of
//     text frames, message size limit and read/write timeouts;
//   - ws:// client on the framing layer (full control: subprotocols, extra
//     headers, ping with timeout, close code); wss:// keeps using WinHTTP so
//     TLS never depends on hand written cryptography;
//   - server handshake: validates the request headers, computes
//     Sec-WebSocket-Accept = base64(SHA-1(key + GUID)), answers 101 with the
//     selected subprotocol, and reports protocol violations with close codes;
//   - the server accepts a connection from std.net (TcpListener) or from a
//     std.http.HttpServer request (the socket is taken over from the request).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

// Socket handoff helpers from rt_net.cpp and rt_http.cpp (MKOD 1.0.3) used to
// upgrade a std.net stream or a std.http.HttpServer request to a WebSocket.
extern "C" int64_t mk_sock_raw(void* socketHandle);
extern "C" int64_t mk_sock_detach(void* socketHandle);
extern "C" void* mk_sock_from_raw(int64_t raw);
extern "C" int64_t mk_req_take_socket(void* handle);
extern "C" int64_t mk_req_take_extra(void* handle, void* out);
extern "C" void mk_req_method(void* handle, void* out);
extern "C" void mk_req_path(void* handle, void* out);
extern "C" void mk_req_version(void* handle, void* out);
extern "C" int32_t mk_req_header_count(void* handle);
extern "C" int32_t mk_req_header_at(void* handle, int32_t index, void* outName, void* outValue);

namespace {

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------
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

std::string lowerText(const std::string& text) {
    std::string out = text;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string trimText(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r'))
        ++begin;
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r'))
        --end;
    return text.substr(begin, end - begin);
}

bool ensureWinsock() {
    static const bool ready = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
}

// ---------------------------------------------------------------------------
// SHA-1 and Base64 (server handshake, self-contained)
// ---------------------------------------------------------------------------
inline uint32_t rol32(uint32_t value, int bits) {
    return (value << bits) | (value >> (32 - bits));
}

std::string sha1Raw(const std::string& data) {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::string message = data;
    const uint64_t bitLength = static_cast<uint64_t>(data.size()) * 8;
    message.push_back(static_cast<char>(0x80));
    while (message.size() % 64 != 56) message.push_back('\0');
    for (int i = 7; i >= 0; --i)
        message.push_back(static_cast<char>((bitLength >> (i * 8)) & 0xFF));
    for (size_t chunk = 0; chunk < message.size(); chunk += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const unsigned char* p =
                reinterpret_cast<const unsigned char*>(message.data() + chunk + i * 4);
            w[i] = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                   (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const uint32_t temp = rol32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol32(b, 30);
            b = a;
            a = temp;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::string out(20, '\0');
    for (int i = 0; i < 5; ++i) {
        out[static_cast<size_t>(i) * 4] = static_cast<char>((h[i] >> 24) & 0xFF);
        out[static_cast<size_t>(i) * 4 + 1] = static_cast<char>((h[i] >> 16) & 0xFF);
        out[static_cast<size_t>(i) * 4 + 2] = static_cast<char>((h[i] >> 8) & 0xFF);
        out[static_cast<size_t>(i) * 4 + 3] = static_cast<char>(h[i] & 0xFF);
    }
    return out;
}

std::string base64Encode(const std::string& input) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((input.size() + 2) / 3 * 4);
    size_t i = 0;
    while (i + 3 <= input.size()) {
        const uint32_t triple = (static_cast<uint8_t>(input[i]) << 16) |
                                (static_cast<uint8_t>(input[i + 1]) << 8) |
                                static_cast<uint8_t>(input[i + 2]);
        out.push_back(alphabet[(triple >> 18) & 0x3F]);
        out.push_back(alphabet[(triple >> 12) & 0x3F]);
        out.push_back(alphabet[(triple >> 6) & 0x3F]);
        out.push_back(alphabet[triple & 0x3F]);
        i += 3;
    }
    const size_t rest = input.size() - i;
    if (rest == 1) {
        const uint32_t triple = static_cast<uint32_t>(static_cast<uint8_t>(input[i])) << 16;
        out.push_back(alphabet[(triple >> 18) & 0x3F]);
        out.push_back(alphabet[(triple >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rest == 2) {
        const uint32_t triple = (static_cast<uint32_t>(static_cast<uint8_t>(input[i])) << 16) |
                                (static_cast<uint32_t>(static_cast<uint8_t>(input[i + 1])) << 8);
        out.push_back(alphabet[(triple >> 18) & 0x3F]);
        out.push_back(alphabet[(triple >> 12) & 0x3F]);
        out.push_back(alphabet[(triple >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

bool base64Decode(const std::string& text, std::string& out) {
    out.clear();
    int value = 0;
    int bits = 0;
    for (char c : text) {
        int digit = -1;
        if (c >= 'A' && c <= 'Z') digit = c - 'A';
        else if (c >= 'a' && c <= 'z') digit = c - 'a' + 26;
        else if (c >= '0' && c <= '9') digit = c - '0' + 52;
        else if (c == '+') digit = 62;
        else if (c == '/') digit = 63;
        else if (c == '=' || c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
        else return false;
        value = (value << 6) | digit;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((value >> bits) & 0xFF));
        }
    }
    return true;
}


// True when `text` is valid UTF-8 (rejects overlong forms, surrogates and code
// points above U+10FFFF). Used to validate text frames.
bool isValidUtf8(const std::string& text) {
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        size_t extra = 0;
        uint32_t codePoint = 0;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            codePoint = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            codePoint = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            codePoint = c & 0x07;
        } else {
            return false;
        }
        if (i + extra >= text.size()) return false;
        for (size_t k = 1; k <= extra; ++k) {
            const unsigned char cc = static_cast<unsigned char>(text[i + k]);
            if ((cc & 0xC0) != 0x80) return false;
            codePoint = (codePoint << 6) | (cc & 0x3F);
        }
        if (extra == 2 && codePoint < 0x800) return false;    // overlong
        if (extra == 3 && codePoint < 0x10000) return false;  // overlong
        if (codePoint >= 0xD800 && codePoint <= 0xDFFF) return false;
        if (codePoint > 0x10FFFF) return false;
        i += extra + 1;
    }
    return true;
}


// ---------------------------------------------------------------------------
// Connection handle: either a raw socket (ws:// client and server) or WinHTTP
// (wss:// client, so TLS uses the operating system stack).
// ---------------------------------------------------------------------------
struct WsHandle {
    // Raw socket mode.
    SOCKET sock = INVALID_SOCKET;
    bool server = false;
    bool rawMode = false;
    // WinHTTP mode.
    HINTERNET session = nullptr;
    HINTERNET connection = nullptr;
    HINTERNET httpSocket = nullptr;
    std::string url;
    // Shared state.
    bool closed = false;
    bool closeSent = false;
    bool closeReceived = false;
    uint16_t closeCode = 0;
    std::string closeReason;
    std::string protocol;
    size_t maxMessage = 16ull * 1024 * 1024;  // 16 MiB per message
    int32_t timeoutMs = 15000;
    std::string buffer;  // unread bytes from the socket
    // Messages that arrived while ping_wait() was waiting for its pong; the
    // next receive call returns them in order.
    struct PendingMessage {
        bool binary = false;
        std::string text;
        std::vector<uint8_t> bytes;
    };
    std::vector<PendingMessage> pending;
    bool pongSeen = false;
};

bool sendAll(SOCKET socket, const char* data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        const int chunk = send(socket, data + sent, static_cast<int>(length - sent), 0);
        if (chunk <= 0) return false;
        sent += static_cast<size_t>(chunk);
    }
    return true;
}

// Waits until the socket is readable (or writable) within `timeout_ms`.
bool waitSocket(SOCKET socket, bool forWrite, int32_t timeoutMs) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(socket, &set);
    timeval wait{};
    const int32_t budget = timeoutMs < 0 ? 0 : timeoutMs;
    wait.tv_sec = budget / 1000;
    wait.tv_usec = (budget % 1000) * 1000;
    const int rc = forWrite ? select(0, nullptr, &set, nullptr, &wait)
                            : select(0, &set, nullptr, nullptr, &wait);
    return rc > 0;
}

void setSocketTimeouts(SOCKET socket, int32_t timeoutMs) {
    DWORD value = static_cast<DWORD>(timeoutMs < 0 ? 0 : timeoutMs);
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&value),
               sizeof(value));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&value),
               sizeof(value));
}

// Reads exactly `length` bytes. Returns false on timeout or when the peer
// closed the connection.
bool readExact(WsHandle* handle, char* out, size_t length, int32_t timeoutMs) {
    if (!handle->buffer.empty()) {
        const size_t take = std::min(length, handle->buffer.size());
        std::memcpy(out, handle->buffer.data(), take);
        handle->buffer.erase(0, take);
        if (take == length) return true;
        out += take;
        length -= take;
    }
    while (length > 0) {
        if (!waitSocket(handle->sock, false, timeoutMs)) return false;
        const int received = recv(handle->sock, out, static_cast<int>(length), 0);
        if (received <= 0) return false;
        out += received;
        length -= static_cast<size_t>(received);
    }
    return true;
}

void frameHeader(std::string& out, bool fin, uint8_t opcode, uint64_t length, bool masked) {
    out.push_back(static_cast<char>((fin ? 0x80 : 0x00) | (opcode & 0x0F)));
    const uint8_t maskBit = masked ? 0x80 : 0x00;
    if (length < 126) {
        out.push_back(static_cast<char>(maskBit | length));
    } else if (length <= 0xFFFF) {
        out.push_back(static_cast<char>(maskBit | 126));
        out.push_back(static_cast<char>((length >> 8) & 0xFF));
        out.push_back(static_cast<char>(length & 0xFF));
    } else {
        out.push_back(static_cast<char>(maskBit | 127));
        for (int i = 7; i >= 0; --i) out.push_back(static_cast<char>((length >> (i * 8)) & 0xFF));
    }
}


// Sends one frame on a raw socket. Client frames are masked, server frames are
// not (RFC 6455, 5.1).
bool writeFrame(WsHandle* handle, uint8_t opcode, const char* payload, size_t length, bool fin) {
    if (handle->sock == INVALID_SOCKET || handle->closed) return false;
    std::string frame;
    frame.reserve(length + 14);
    const bool masked = !handle->server;
    frameHeader(frame, fin, opcode, length, masked);
    if (masked) {
        uint8_t key[4];
        const uint32_t seed = static_cast<uint32_t>(GetTickCount()) ^
                              static_cast<uint32_t>(reinterpret_cast<uintptr_t>(handle)) ^
                              static_cast<uint32_t>(length * 2654435761u);
        key[0] = static_cast<uint8_t>(seed & 0xFF);
        key[1] = static_cast<uint8_t>((seed >> 8) & 0xFF);
        key[2] = static_cast<uint8_t>((seed >> 16) & 0xFF);
        key[3] = static_cast<uint8_t>((seed >> 24) & 0xFF);
        frame.append(reinterpret_cast<const char*>(key), 4);
        const size_t offset = frame.size();
        frame.resize(offset + length);
        for (size_t i = 0; i < length; ++i)
            frame[offset + i] = static_cast<char>(static_cast<unsigned char>(payload[i]) ^
                                                  key[i & 3]);
    } else {
        frame.append(payload, length);
    }
    if (!waitSocket(handle->sock, true, handle->timeoutMs)) {
        mk_rt_set_last_error("WebSocket send timed out");
        return false;
    }
    if (!sendAll(handle->sock, frame.data(), frame.size())) {
        mk_rt_set_last_error("WebSocket send failed");
        return false;
    }
    return true;
}

// Sends a close frame (server or client) with a status code and a reason.
bool sendCloseFrame(WsHandle* handle, uint16_t code, const std::string& reason) {
    if (handle->closeSent) return true;
    std::string payload;
    payload.push_back(static_cast<char>((code >> 8) & 0xFF));
    payload.push_back(static_cast<char>(code & 0xFF));
    payload += reason.substr(0, 123);  // control frames carry at most 125 bytes
    const bool ok = writeFrame(handle, 0x8, payload.data(), payload.size(), true);
    handle->closeSent = true;
    return ok;
}


// Reads one complete message (handling fragmentation and control frames).
// Returns: 1 text, 2 binary, 0 close, -1 error/timeout, -2 closed, and 3 when
// `stopOnPong` is set and a pong arrived between messages (the pong is consumed
// and handle->pongSeen is set either way, so a pong that arrives in the middle
// of a fragmented message is not lost).
// On a protocol violation the peer receives a close frame with the RFC code
// and the call fails with a clear last_error().
int32_t readMessage(WsHandle* handle, int32_t timeoutMs, std::string& outText,
                    std::vector<uint8_t>* outBytes, bool stopOnPong = false) {
    std::string textPayload;
    std::vector<uint8_t> binaryPayload;
    bool inMessage = false;
    bool binaryMessage = false;
    for (;;) {
        unsigned char header[2];
        if (!readExact(handle, reinterpret_cast<char*>(header), 2, timeoutMs)) {
            if (handle->closed || handle->closeReceived) return -2;
            mk_rt_set_last_error("WebSocket receive timed out or the peer closed the connection");
            return -1;
        }
        const bool fin = (header[0] & 0x80) != 0;
        const uint8_t opcode = static_cast<uint8_t>(header[0] & 0x0F);
        const bool masked = (header[1] & 0x80) != 0;
        uint64_t length = header[1] & 0x7F;
        if (length == 126) {
            unsigned char ext[2];
            if (!readExact(handle, reinterpret_cast<char*>(ext), 2, timeoutMs)) return -1;
            length = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
        } else if (length == 127) {
            unsigned char ext[8];
            if (!readExact(handle, reinterpret_cast<char*>(ext), 8, timeoutMs)) return -1;
            length = 0;
            for (int i = 0; i < 8; ++i) length = (length << 8) | ext[i];
        }
        // Protocol checks (RFC 6455, 5.1 and 5.5).
        if (handle->server && !masked) {
            sendCloseFrame(handle, 1002, "unmasked client frame");
            mk_rt_set_last_error("protocol error: client frames must be masked");
            handle->closed = true;
            return -1;
        }
        if (!handle->server && masked) {
            sendCloseFrame(handle, 1002, "masked server frame");
            mk_rt_set_last_error("protocol error: server frames must not be masked");
            handle->closed = true;
            return -1;
        }
        if (opcode >= 0x8 && (length > 125 || !fin)) {
            sendCloseFrame(handle, 1002, "invalid control frame");
            mk_rt_set_last_error("protocol error: control frames must be short and final");
            handle->closed = true;
            return -1;
        }
        const size_t already = textPayload.size() + binaryPayload.size();
        if (length > handle->maxMessage || already + length > handle->maxMessage) {
            sendCloseFrame(handle, 1009, "message too big");
            mk_rt_set_last_error("protocol error: message exceeds the size limit");
            handle->closed = true;
            return -1;
        }
        uint8_t maskKey[4] = {0, 0, 0, 0};
        if (masked && !readExact(handle, reinterpret_cast<char*>(maskKey), 4, timeoutMs))
            return -1;
        std::string payload(static_cast<size_t>(length), '\0');
        if (length > 0 && !readExact(handle, payload.data(), static_cast<size_t>(length), timeoutMs))
            return -1;
        if (masked) {
            for (size_t i = 0; i < payload.size(); ++i)
                payload[i] = static_cast<char>(static_cast<unsigned char>(payload[i]) ^
                                               maskKey[i & 3]);
        }


        // Control frames may appear in the middle of a fragmented message.
        if (opcode == 0x9) {  // ping -> automatic pong
            writeFrame(handle, 0xA, payload.data(), payload.size(), true);
            continue;
        }
        if (opcode == 0xA) {  // pong
            handle->pongSeen = true;
            if (stopOnPong && !inMessage) return 3;
            continue;
        }
        if (opcode == 0x8) {          // close
            handle->closeReceived = true;
            handle->closed = true;
            if (payload.size() >= 2) {
                handle->closeCode = static_cast<uint16_t>(
                    (static_cast<unsigned char>(payload[0]) << 8) |
                    static_cast<unsigned char>(payload[1]));
                handle->closeReason = payload.substr(2);
            }
            // Echo the peer's status code (RFC 6455, 5.5.1). The close frame
            // has to leave before `closed` stops writeFrame().
            if (!handle->closeSent) {
                handle->closed = false;
                std::string echo;
                if (payload.size() >= 2) echo = payload.substr(0, 2);
                writeFrame(handle, 0x8, echo.data(), echo.size(), true);
                handle->closeSent = true;
                handle->closed = true;
            }
            return 0;
        }
        if (opcode == 0x1 || opcode == 0x2) {
            if (inMessage) {
                sendCloseFrame(handle, 1002, "unexpected new message");
                mk_rt_set_last_error(
                    "protocol error: a new message started before the previous one finished");
                handle->closed = true;
                return -1;
            }
            inMessage = true;
            binaryMessage = opcode == 0x2;
            textPayload.clear();
            binaryPayload.clear();
        } else if (opcode == 0x0) {
            if (!inMessage) {
                sendCloseFrame(handle, 1002, "unexpected continuation");
                mk_rt_set_last_error("protocol error: continuation frame without a message");
                handle->closed = true;
                return -1;
            }
        } else {
            sendCloseFrame(handle, 1002, "unknown opcode");
            mk_rt_set_last_error("protocol error: unknown opcode");
            handle->closed = true;
            return -1;
        }
        if (binaryMessage) {
            binaryPayload.insert(binaryPayload.end(), payload.begin(), payload.end());
        } else {
            textPayload += payload;
        }
        if (!fin) continue;  // wait for the continuation frames
        if (!binaryMessage && !isValidUtf8(textPayload)) {
            sendCloseFrame(handle, 1007, "invalid UTF-8");
            mk_rt_set_last_error("protocol error: text frame is not valid UTF-8");
            handle->closed = true;
            return -1;
        }
        if (binaryMessage) {
            if (outBytes != nullptr) *outBytes = std::move(binaryPayload);
            outText.clear();
            return 2;
        }
        outText = std::move(textPayload);
        return 1;
    }
}


// Half-closes the connection, drains bytes that the peer may still be sending
// (so the kernel does not answer with a TCP RST that would destroy our final
// close frame), then closes the socket.
void closeGracefully(SOCKET sock) {
    if (sock == INVALID_SOCKET) return;
    shutdown(sock, SD_SEND);
    char discard[512];
    for (int i = 0; i < 16 && waitSocket(sock, false, 50); ++i) {
        const int received = recv(sock, discard, sizeof(discard), 0);
        if (received <= 0) break;
    }
    closesocket(sock);
}

// Records the close status reported by WinHTTP (after a close frame arrived or
// after WinHttpWebSocketClose). The reason buffer holds UTF-8 bytes.
void captureWinHttpClose(WsHandle* handle) {
    if (handle == nullptr || handle->httpSocket == nullptr) return;
    USHORT status = 0;
    char reason[128] = {0};
    DWORD consumed = 0;
    if (WinHttpWebSocketQueryCloseStatus(handle->httpSocket, &status, reason,
                                         static_cast<DWORD>(sizeof(reason)),
                                         &consumed) == ERROR_SUCCESS) {
        handle->closeCode = status;
        if (consumed > sizeof(reason)) consumed = static_cast<DWORD>(sizeof(reason));
        handle->closeReason.assign(reason, static_cast<size_t>(consumed));
        handle->closeReceived = true;
    }
}

// Sends our close frame (when not sent yet) with a graceful shutdown.
bool closeGracefully(WsHandle* handle, uint16_t code, const std::string& reason) {
    if (handle == nullptr) return false;
    if (handle->rawMode) {
        if (handle->sock == INVALID_SOCKET) return true;
        if (!handle->closeSent) {
            const bool wasClosed = handle->closed;
            handle->closed = false;
            sendCloseFrame(handle, code, reason);
            handle->closed = wasClosed || handle->closed;
        }
        closeGracefully(handle->sock);
        handle->sock = INVALID_SOCKET;
        handle->closed = true;
        return true;
    }
    if (handle->httpSocket != nullptr) {
        std::string reasonTrunc = reason.substr(0, 123);
        WinHttpWebSocketClose(handle->httpSocket, code,
                              reasonTrunc.empty() ? nullptr : &reasonTrunc[0],
                              static_cast<DWORD>(reasonTrunc.size()));
        captureWinHttpClose(handle);
        handle->closed = true;
    }
    return true;
}

// Returns true when the handle is still usable for sending/receiving.
bool isOpen(const WsHandle* handle) {
    if (handle == nullptr) return false;
    if (handle->closed) return false;
    if (handle->rawMode) return handle->sock != INVALID_SOCKET;
    return handle->httpSocket != nullptr;
}

// Pushes a message onto the pending queue (used by ping_wait).
void enqueuePending(WsHandle* handle, int32_t kind, std::string& text,
                    std::vector<uint8_t>* bytes) {
    WsHandle::PendingMessage message;
    message.binary = kind == 2;
    if (message.binary) {
        message.bytes = bytes != nullptr ? *bytes : std::vector<uint8_t>();
    } else {
        message.text = std::move(text);
    }
    handle->pending.push_back(std::move(message));
}

// Pops the oldest queued message into the receive outputs. Returns 1 (text),
// 2 (binary) or 0 when nothing is queued.
int32_t dequeuePending(WsHandle* handle, std::string& outText, std::vector<uint8_t>* outBytes) {
    if (handle == nullptr || handle->pending.empty()) return 0;
    WsHandle::PendingMessage message = std::move(handle->pending.front());
    handle->pending.erase(handle->pending.begin());
    if (message.binary) {
        if (outBytes != nullptr) *outBytes = std::move(message.bytes);
        outText.clear();
        return 2;
    }
    outText = std::move(message.text);
    if (outBytes != nullptr) outBytes->clear();
    return 1;
}


// Performs the server-side HTTP/1.1 upgrade handshake on `socket`. Returns a
// connection handle, or nullptr after sending an HTTP error response.
WsHandle* serverHandshake(SOCKET socket, const std::string& offeredProtocols, int32_t timeoutMs,
                          const std::string& preRead = std::string(),
                          const std::string& pendingExtra = std::string()) {
    std::string request = preRead;
    char chunk[4096];
    while (request.find("\r\n\r\n") == std::string::npos) {
        if (!waitSocket(socket, false, timeoutMs)) {
            mk_rt_set_last_error("WebSocket handshake timed out");
            return nullptr;
        }
        const int received = recv(socket, chunk, sizeof(chunk), 0);
        if (received <= 0) {
            mk_rt_set_last_error("WebSocket handshake failed: connection closed");
            return nullptr;
        }
        request.append(chunk, static_cast<size_t>(received));
        if (request.size() > 65536) {
            mk_rt_set_last_error("WebSocket handshake failed: request too large");
            return nullptr;
        }
    }
    const size_t headerEnd = request.find("\r\n\r\n");
    const std::string head = request.substr(0, headerEnd);
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= head.size()) {
        size_t end = head.find("\r\n", pos);
        if (end == std::string::npos) end = head.size();
        lines.push_back(head.substr(pos, end - pos));
        if (end >= head.size()) break;
        pos = end + 2;
    }
    auto fail = [&](int status, const char* text, const char* message) -> WsHandle* {
        const std::string response = "HTTP/1.1 " + std::to_string(status) + " " + text +
                                     "\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        sendAll(socket, response.data(), response.size());
        mk_rt_set_last_error(message);
        return nullptr;
    };
    if (lines.empty()) return fail(400, "Bad Request", "WebSocket handshake failed: empty request");
    const std::string& requestLine = lines[0];
    if (requestLine.rfind("GET ", 0) != 0)
        return fail(405, "Method Not Allowed", "WebSocket handshake failed: expected a GET request");
    if (requestLine.find("HTTP/1.1") == std::string::npos)
        return fail(400, "Bad Request", "WebSocket handshake failed: HTTP/1.1 is required");
    std::string key, version, upgrade, connection, requested;
    for (size_t i = 1; i < lines.size(); ++i) {
        const size_t colon = lines[i].find(':');
        if (colon == std::string::npos) continue;
        const std::string name = lowerText(trimText(lines[i].substr(0, colon)));
        const std::string value = trimText(lines[i].substr(colon + 1));
        if (name == "sec-websocket-key") key = value;
        else if (name == "sec-websocket-version") version = value;
        else if (name == "upgrade") upgrade = lowerText(value);
        else if (name == "connection") connection = lowerText(value);
        else if (name == "sec-websocket-protocol") requested = value;
    }
    if (upgrade.find("websocket") == std::string::npos)
        return fail(400, "Bad Request", "WebSocket handshake failed: missing 'Upgrade: websocket'");
    if (connection.find("upgrade") == std::string::npos)
        return fail(400, "Bad Request", "WebSocket handshake failed: missing 'Connection: Upgrade'");
    if (version != "13")
        return fail(426, "Upgrade Required",
                    "WebSocket handshake failed: Sec-WebSocket-Version must be 13");
    std::string decodedKey;
    if (key.empty() || !base64Decode(key, decodedKey) || decodedKey.size() != 16)
        return fail(400, "Bad Request", "WebSocket handshake failed: invalid Sec-WebSocket-Key");
    // Select a subprotocol from the comma separated list offered by the client.
    std::string selected;
    if (!offeredProtocols.empty() && !requested.empty()) {
        std::vector<std::string> offered;
        size_t start = 0;
        while (start <= requested.size()) {
            size_t comma = requested.find(',', start);
            if (comma == std::string::npos) comma = requested.size();
            offered.push_back(trimText(requested.substr(start, comma - start)));
            start = comma + 1;
        }
        std::vector<std::string> supported;
        start = 0;
        while (start <= offeredProtocols.size()) {
            size_t comma = offeredProtocols.find(',', start);
            if (comma == std::string::npos) comma = offeredProtocols.size();
            supported.push_back(trimText(offeredProtocols.substr(start, comma - start)));
            start = comma + 1;
        }
        for (const std::string& want : supported) {
            for (const std::string& have : offered) {
                if (want == have) {
                    selected = want;
                    break;
                }
            }
            if (!selected.empty()) break;
        }
    }
    const std::string accept = base64Encode(sha1Raw(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    std::string response =
        "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept + "\r\n";
    if (!selected.empty()) response += "Sec-WebSocket-Protocol: " + selected + "\r\n";
    response += "\r\n";
    if (!sendAll(socket, response.data(), response.size())) {
        mk_rt_set_last_error("WebSocket handshake failed: cannot send the 101 response");
        return nullptr;
    }
    auto* handle = new WsHandle();
    handle->sock = socket;
    handle->server = true;
    handle->rawMode = true;
    handle->protocol = selected;
    handle->timeoutMs = timeoutMs <= 0 ? 15000 : timeoutMs;
    // Bytes received after the header belong to the first WebSocket frame.
    const size_t extra = request.size() - (headerEnd + 4);
    if (extra > 0) handle->buffer = request.substr(headerEnd + 4);
    if (!pendingExtra.empty()) handle->buffer = pendingExtra + handle->buffer;
    return handle;
}


// Parses a ws:// or wss:// URL.
bool parseWsUrl(const std::string& url, std::string& host, int& port, std::string& path,
                bool& secure) {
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
    path = "/";
    const size_t slash = rest.find('/');
    if (slash != std::string::npos) {
        authority = rest.substr(0, slash);
        path = rest.substr(slash);
    }
    host = authority;
    std::string portText;
    const size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        host = authority.substr(0, colon);
        portText = authority.substr(colon + 1);
    }
    if (host.empty()) return false;
    port = secure ? 443 : 80;
    if (!portText.empty()) {
        const int parsed = std::atoi(portText.c_str());
        if (parsed > 0 && parsed <= 65535) port = parsed;
    }
    return true;
}

SOCKET connectTcp(const std::string& host, int port, int32_t timeoutMs) {
    if (!ensureWinsock()) return INVALID_SOCKET;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* results = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &results) != 0) return INVALID_SOCKET;
    SOCKET connected = INVALID_SOCKET;
    for (addrinfo* candidate = results; candidate != nullptr; candidate = candidate->ai_next) {
        SOCKET sock = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        u_long nonBlocking = 1;
        ioctlsocket(sock, FIONBIO, &nonBlocking);
        const int rc = connect(sock, candidate->ai_addr, static_cast<int>(candidate->ai_addrlen));
        bool ok = rc == 0;
        if (!ok && WSAGetLastError() == WSAEWOULDBLOCK) {
            if (waitSocket(sock, true, timeoutMs <= 0 ? 10000 : timeoutMs)) {
                int error = 0;
                int length = sizeof(error);
                getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length);
                ok = error == 0;
            }
        }
        nonBlocking = 0;
        ioctlsocket(sock, FIONBIO, &nonBlocking);
        if (ok) {
            connected = sock;
            break;
        }
        closesocket(sock);
    }
    freeaddrinfo(results);
    return connected;
}


// Performs the client-side HTTP upgrade handshake on an opened socket.
WsHandle* clientHandshake(SOCKET socket, const std::string& host, const std::string& path,
                          const std::string& protocol, const std::string& extraHeaders,
                          int32_t timeoutMs) {
    // 16 random bytes as the Sec-WebSocket-Key.
    std::string keyBytes;
    keyBytes.resize(16);
    HCRYPTPROV provider = 0;
    bool haveKey = false;
    if (CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_FULL,
                             CRYPT_VERIFYCONTEXT | CRYPT_SILENT)) {
        std::vector<BYTE> random(16);
        if (CryptGenRandom(provider, 16, random.data())) {
            keyBytes.assign(reinterpret_cast<const char*>(random.data()), 16);
            haveKey = true;
        }
        CryptReleaseContext(provider, 0);
    }
    if (!haveKey) {
        const uint32_t seed = static_cast<uint32_t>(GetTickCount());
        for (int i = 0; i < 16; ++i)
            keyBytes[static_cast<size_t>(i)] =
                static_cast<char>(((seed >> ((i % 4) * 8)) & 0xFF) ^ i);
    }
    const std::string key = base64Encode(keyBytes);
    std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\n";
    request += "Upgrade: websocket\r\nConnection: Upgrade\r\n";
    request += "Sec-WebSocket-Key: " + key + "\r\n";
    request += "Sec-WebSocket-Version: 13\r\n";
    if (!protocol.empty()) request += "Sec-WebSocket-Protocol: " + protocol + "\r\n";
    request += extraHeaders;
    request += "\r\n";
    if (!sendAll(socket, request.data(), request.size())) {
        mk_rt_set_last_error("WebSocket handshake failed: cannot send the request");
        return nullptr;
    }
    std::string response;
    char chunk[4096];
    while (response.find("\r\n\r\n") == std::string::npos) {
        if (!waitSocket(socket, false, timeoutMs <= 0 ? 15000 : timeoutMs)) {
            mk_rt_set_last_error("WebSocket handshake timed out");
            return nullptr;
        }
        const int received = recv(socket, chunk, sizeof(chunk), 0);
        if (received <= 0) {
            mk_rt_set_last_error("WebSocket handshake failed: connection closed");
            return nullptr;
        }
        response.append(chunk, static_cast<size_t>(received));
        if (response.size() > 65536) {
            mk_rt_set_last_error("WebSocket handshake failed: response too large");
            return nullptr;
        }
    }
    const size_t headerEnd = response.find("\r\n\r\n");
    const std::string head = response.substr(0, headerEnd);
    if (head.rfind("HTTP/1.1 101", 0) != 0) {
        mk_rt_set_last_error("server did not switch protocols (expected HTTP 101)");
        return nullptr;
    }
    std::string acceptHeader, protocolHeader;
    size_t pos = head.find("\r\n");
    while (pos != std::string::npos && pos + 2 < head.size()) {
        const size_t end = head.find("\r\n", pos + 2);
        const std::string line =
            head.substr(pos + 2, (end == std::string::npos ? head.size() : end) - pos - 2);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string name = lowerText(trimText(line.substr(0, colon)));
            const std::string value = trimText(line.substr(colon + 1));
            if (name == "sec-websocket-accept") acceptHeader = value;
            else if (name == "sec-websocket-protocol") protocolHeader = value;
        }
        pos = end;
    }
    const std::string expected = base64Encode(sha1Raw(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    if (acceptHeader != expected) {
        mk_rt_set_last_error("WebSocket handshake failed: invalid Sec-WebSocket-Accept");
        return nullptr;
    }
    if (!protocol.empty() && !protocolHeader.empty()) {
        // `protocol` may be a comma separated list the client offers; the
        // server's selection has to be one of them.
        bool offered = false;
        size_t start = 0;
        while (start <= protocol.size()) {
            size_t comma = protocol.find(',', start);
            if (comma == std::string::npos) comma = protocol.size();
            if (trimText(protocol.substr(start, comma - start)) == protocolHeader) {
                offered = true;
                break;
            }
            start = comma + 1;
        }
        if (!offered) {
            mk_rt_set_last_error("server selected an unexpected subprotocol");
            return nullptr;
        }
    }
    auto* handle = new WsHandle();
    handle->sock = socket;
    handle->server = false;
    handle->rawMode = true;
    handle->protocol = protocolHeader.empty() ? protocol : protocolHeader;
    handle->timeoutMs = timeoutMs <= 0 ? 15000 : timeoutMs;
    const size_t extra = response.size() - (headerEnd + 4);
    if (extra > 0) handle->buffer = response.substr(headerEnd + 4);
    return handle;
}


// ---------------------------------------------------------------------------
// WinHTTP client for wss:// (TLS through the operating system stack). ws://
// connections use the raw framing layer above so that the full protocol
// (subprotocols, extra headers, ping with timeout, close code) is available.
// ---------------------------------------------------------------------------
WsHandle* winHttpConnect(const std::string& url, const std::string& protocol,
                         const std::string& extraHeaders, int32_t timeoutMs) {
    std::string host;
    int port = 0;
    std::string path;
    bool secure = false;
    if (!parseWsUrl(url, host, port, path, secure)) {
        mk_rt_set_last_error("invalid WebSocket URL (expected ws:// or wss://)");
        return nullptr;
    }
    const int32_t budget = timeoutMs <= 0 ? 15000 : timeoutMs;
    const std::wstring wideHost = utf8ToWide(host);
    const std::wstring widePath = utf8ToWide(path);
    HINTERNET session = WinHttpOpen(L"MKOD-WebSocket/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        mk_rt_set_last_error("WinHttpOpen failed");
        return nullptr;
    }
    WinHttpSetTimeouts(session, budget, budget, budget, budget);
    HINTERNET connection = WinHttpConnect(session, wideHost.c_str(),
                                          static_cast<INTERNET_PORT>(port), 0);
    if (connection == nullptr) {
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WinHttpConnect failed");
        return nullptr;
    }
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", widePath.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == nullptr) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WinHttpOpenRequest failed");
        return nullptr;
    }
    if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        mk_rt_set_last_error("WinHttpSetOption(UPGRADE_TO_WEB_SOCKET) failed");
        return nullptr;
    }
    std::wstring headers = L"Connection: Upgrade\r\nUpgrade: websocket\r\n";
    if (!protocol.empty())
        headers += L"Sec-WebSocket-Protocol: " + utf8ToWide(protocol) + L"\r\n";
    if (!extraHeaders.empty()) headers += utf8ToWide(extraHeaders);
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
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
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
    handle->httpSocket = socket;
    handle->url = url;
    handle->rawMode = false;
    handle->timeoutMs = budget;
    handle->protocol = protocol;
    return handle;
}

}  // namespace

// A listening WebSocket server handle (raw SOCKET only).
struct WsListener {
    SOCKET sock = INVALID_SOCKET;
};

// ---------------------------------------------------------------------------
// C ABI for std.websocket (mk_ws_*).
// ---------------------------------------------------------------------------

// Makes sure a caller supplied header block ends with a single CRLF so it can
// be appended to the upgrade request.
std::string terminateHeaders(const std::string& headers) {
    if (headers.empty()) return std::string();
    if (headers.size() >= 2 && headers.compare(headers.size() - 2, 2, "\r\n") == 0) return headers;
    return headers + "\r\n";
}

extern "C" {

void* mk_ws_connect(const char* url, const char* protocol, int32_t timeout_ms) {
    if (url == nullptr) return nullptr;
    const std::string target(url);
    const std::string subprotocol = protocol == nullptr ? std::string() : std::string(protocol);
    std::string host, path;
    int port = 0;
    bool secure = false;
    if (!parseWsUrl(target, host, port, path, secure)) {
        mk_rt_set_last_error("invalid WebSocket URL (expected ws:// or wss://)");
        return nullptr;
    }
    if (secure) return winHttpConnect(target, subprotocol, std::string(), timeout_ms);
    const int32_t budget = timeout_ms <= 0 ? 15000 : timeout_ms;
    if (!ensureWinsock()) {
        mk_rt_set_last_error("Winsock initialization failed");
        return nullptr;
    }
    const SOCKET socket = connectTcp(host, port, budget);
    if (socket == INVALID_SOCKET) {
        mk_rt_set_last_error("cannot connect to the WebSocket server");
        return nullptr;
    }
    setSocketTimeouts(socket, budget);
    WsHandle* handle = clientHandshake(socket, host, path, subprotocol, std::string(), budget);
    if (handle == nullptr) {
        closeGracefully(socket);
        return nullptr;
    }
    return handle;
}

void* mk_ws_connect_ex(const char* url, const char* protocol, const char* headers,
                       int32_t timeout_ms) {
    if (url == nullptr) return nullptr;
    const std::string target(url);
    const std::string subprotocol = protocol == nullptr ? std::string() : std::string(protocol);
    const std::string extraHeaders = headers == nullptr ? std::string() : std::string(headers);
    std::string host, path;
    int port = 0;
    bool secure = false;
    if (!parseWsUrl(target, host, port, path, secure)) {
        mk_rt_set_last_error("invalid WebSocket URL (expected ws:// or wss://)");
        return nullptr;
    }
    if (secure)
        return winHttpConnect(target, subprotocol, terminateHeaders(extraHeaders), timeout_ms);
    const int32_t budget = timeout_ms <= 0 ? 15000 : timeout_ms;
    if (!ensureWinsock()) {
        mk_rt_set_last_error("Winsock initialization failed");
        return nullptr;
    }
    const SOCKET socket = connectTcp(host, port, budget);
    if (socket == INVALID_SOCKET) {
        mk_rt_set_last_error("cannot connect to the WebSocket server");
        return nullptr;
    }
    setSocketTimeouts(socket, budget);
    WsHandle* handle = clientHandshake(socket, host, path, subprotocol,
                                       terminateHeaders(extraHeaders), budget);
    if (handle == nullptr) {
        closeGracefully(socket);
        return nullptr;
    }
    return handle;
}
// Sends one complete message (text or binary).
int32_t mk_ws_send(void* handlePtr, const char* data, int64_t length, int32_t binary) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr || !isOpen(handle)) return 0;
    const size_t size = length < 0 ? 0 : static_cast<size_t>(length);
    const char* payload = data == nullptr ? "" : data;
    if (handle->rawMode) {
        return writeFrame(handle, binary != 0 ? 0x2 : 0x1, payload, size, true) ? 1 : 0;
    }
    const DWORD result = WinHttpWebSocketSend(
        handle->httpSocket,
        binary != 0 ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE
                    : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
        const_cast<BYTE*>(reinterpret_cast<const BYTE*>(payload)), static_cast<DWORD>(size));
    if (result != ERROR_SUCCESS) {
        mk_rt_set_last_error("WebSocket send failed");
        return 0;
    }
    return 1;
}

// Sends one fragment of a fragmented message. The first fragment carries the
// message type (text or binary), the last one sets FIN.
int32_t mk_ws_send_fragment(void* handlePtr, const char* data, int64_t length, int32_t binary,
                            int32_t is_first, int32_t is_final) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr || !isOpen(handle)) return 0;
    const size_t size = length < 0 ? 0 : static_cast<size_t>(length);
    const char* payload = data == nullptr ? "" : data;
    if (handle->rawMode) {
        uint8_t opcode = 0x0;
        if (is_first != 0) opcode = binary != 0 ? 0x2 : 0x1;
        return writeFrame(handle, opcode, payload, size, is_final != 0) ? 1 : 0;
    }
    WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
    if (binary != 0) {
        type = (is_first != 0 && is_final != 0) ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE
                                                : WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE;
    } else {
        type = (is_first != 0 && is_final != 0) ? WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE
                                                : WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE;
    }
    const DWORD result = WinHttpWebSocketSend(
        handle->httpSocket, type,
        const_cast<BYTE*>(reinterpret_cast<const BYTE*>(payload)), static_cast<DWORD>(size));
    if (result != ERROR_SUCCESS) {
        mk_rt_set_last_error("WebSocket send failed");
        return 0;
    }
    return 1;
}



// Receives one message. Returns 1 text, 2 binary, 0 close, -1 error/timeout and
// -2 closed.
int32_t mk_ws_receive(void* handlePtr, int32_t timeout_ms, void* outText, void* outBytes) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (outText != nullptr) strOut(outText).clear();
    auto* bytesOut = static_cast<std::vector<uint8_t>*>(outBytes);
    if (bytesOut != nullptr) bytesOut->clear();
    if (handle == nullptr) return -2;
    // Messages queued while ping_wait() waited for its pong come first.
    if (!handle->pending.empty()) {
        std::string queued;
        const int32_t kind = dequeuePending(handle, queued, bytesOut);
        if (outText != nullptr) strOut(outText) = queued;
        return kind;
    }
    if (handle->closed) return -2;
    if (handle->rawMode) {
        if (handle->sock == INVALID_SOCKET) return -2;
        std::string text;
        const int32_t kind = readMessage(handle, timeout_ms, text, bytesOut);
        if (kind == 1 || kind == 2) {
            if (outText != nullptr) strOut(outText) = std::move(text);
        } else if (kind == 0) {
            if (outText != nullptr) strOut(outText).clear();
        }
        return kind;
    }
    // WinHTTP mode (wss://).
    std::string payload;
    std::vector<uint8_t> binary;
    if (timeout_ms > 0) {
        WinHttpSetTimeouts(handle->session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    }
    for (;;) {
        std::vector<BYTE> buffer(16384);
        DWORD bytesRead = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        const DWORD result = WinHttpWebSocketReceive(handle->httpSocket, buffer.data(),
                                                     static_cast<DWORD>(buffer.size()), &bytesRead,
                                                     &type);
        if (result != ERROR_SUCCESS) {
            handle->closed = true;
            mk_rt_set_last_error("WebSocket receive failed");
            return -1;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
            payload.append(reinterpret_cast<const char*>(buffer.data()), bytesRead);
        } else if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
                   type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            binary.insert(binary.end(), buffer.begin(), buffer.begin() + bytesRead);
        } else if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            handle->closed = true;
            captureWinHttpClose(handle);
            return 0;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
            if (outText != nullptr) strOut(outText) = payload;
            return 1;
        }
        if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            if (bytesOut != nullptr) *bytesOut = binary;
            return 2;
        }
    }
}


// Sends a ping frame (raw connections). wss:// uses the WinHTTP keepalive, so
// there is nothing to send: the call reports whether the socket is open.
int32_t mk_ws_ping(void* handlePtr, const char* data, int64_t length) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr || !isOpen(handle)) return 0;
    const size_t size = length < 0 ? 0 : static_cast<size_t>(length);
    const char* payload = data == nullptr ? "" : data;
    if (!handle->rawMode) {
        DWORD keepalive = 15000;
        WinHttpSetOption(handle->httpSocket, WINHTTP_OPTION_WEB_SOCKET_KEEPALIVE_INTERVAL,
                         &keepalive, sizeof(keepalive));
        return 1;
    }
    return writeFrame(handle, 0x9, payload, size, true) ? 1 : 0;
}

// Sends a ping and waits up to `timeout_ms` for the pong. Messages that arrive
// while waiting are queued for the next receive call.
int32_t mk_ws_ping_wait(void* handlePtr, const char* data, int64_t length, int32_t timeout_ms) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr || !isOpen(handle)) return 0;
    if (!handle->rawMode) return mk_ws_ping(handlePtr, data, length);
    const size_t size = length < 0 ? 0 : static_cast<size_t>(length);
    const char* payload = data == nullptr ? "" : data;
    if (!writeFrame(handle, 0x9, payload, size, true)) return 0;
    handle->pongSeen = false;
    const int32_t budget = timeout_ms <= 0 ? 5000 : timeout_ms;
    const uint64_t deadline =
        static_cast<uint64_t>(GetTickCount64()) + static_cast<uint64_t>(budget);
    for (;;) {
        const uint64_t now = static_cast<uint64_t>(GetTickCount64());
        if (now >= deadline) break;
        const int32_t remaining = static_cast<int32_t>(deadline - now);
        std::string text;
        std::vector<uint8_t> binary;
        const int32_t kind = readMessage(handle, remaining, text, &binary, true);
        if (kind == 3) return 1;  // pong consumed
        if (kind == 1 || kind == 2) {
            enqueuePending(handle, kind, text, &binary);
            if (handle->pongSeen) return 1;
            continue;
        }
        if (kind == 0) return 0;   // peer closed while we waited
        if (kind == -1) return 0;  // timeout or protocol error
        if (kind == -2) return 0;
    }
    return handle->pongSeen ? 1 : 0;
}

void mk_ws_close(void* handlePtr, int32_t code, const char* reason) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr) return;
    const uint16_t status = code <= 0 ? 1000 : static_cast<uint16_t>(code);
    closeGracefully(handle, status, reason == nullptr ? std::string() : std::string(reason));
}

void mk_ws_free(void* handlePtr) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr) return;
    if (handle->rawMode) {
        if (handle->sock != INVALID_SOCKET) closeGracefully(handle->sock);
    } else {
        if (handle->httpSocket != nullptr) WinHttpCloseHandle(handle->httpSocket);
        if (handle->connection != nullptr) WinHttpCloseHandle(handle->connection);
        if (handle->session != nullptr) WinHttpCloseHandle(handle->session);
    }
    delete handle;
}

void mk_ws_protocol(void* handlePtr, void* out) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (out == nullptr) return;
    strOut(out) = handle == nullptr ? std::string() : handle->protocol;
}

int32_t mk_ws_close_code(void* handlePtr) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    return handle == nullptr ? 0 : static_cast<int32_t>(handle->closeCode);
}

void mk_ws_close_reason(void* handlePtr, void* out) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (out == nullptr) return;
    strOut(out) = handle == nullptr ? std::string() : handle->closeReason;
}

void mk_ws_set_max_message(void* handlePtr, int64_t bytes) {
    auto* handle = static_cast<WsHandle*>(handlePtr);
    if (handle == nullptr) return;
    handle->maxMessage = bytes > 0 ? static_cast<size_t>(bytes) : 16ull * 1024 * 1024;
}

int32_t mk_ws_is_open(void* handlePtr) {
    return isOpen(static_cast<WsHandle*>(handlePtr)) ? 1 : 0;
}


// --- server ----------------------------------------------------------------

void* mk_ws_listen(const char* address, int32_t port, int32_t backlog) {
    if (!ensureWinsock()) {
        mk_rt_set_last_error("Winsock initialization failed");
        return nullptr;
    }
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        mk_rt_set_last_error("cannot create the WebSocket listener socket");
        return nullptr;
    }
    BOOL reuse = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
               sizeof(reuse));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(static_cast<u_short>(port));
    if (address != nullptr && *address != '\0') {
        if (inet_pton(AF_INET, address, &local.sin_addr) != 1) {
            local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        }
    } else {
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    if (bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
        listen(listener, backlog <= 0 ? SOMAXCONN : backlog) != 0) {
        closesocket(listener);
        mk_rt_set_last_error("cannot bind the WebSocket server socket");
        return nullptr;
    }
    auto* server = new WsListener();
    server->sock = listener;
    return server;
}

int32_t mk_ws_listener_port(void* listenerPtr) {
    auto* listener = static_cast<WsListener*>(listenerPtr);
    if (listener == nullptr || listener->sock == INVALID_SOCKET) return -1;
    sockaddr_in local{};
    int length = sizeof(local);
    if (getsockname(listener->sock, reinterpret_cast<sockaddr*>(&local), &length) != 0) return -1;
    return static_cast<int32_t>(ntohs(local.sin_port));
}

void mk_ws_listener_close(void* listenerPtr) {
    auto* listener = static_cast<WsListener*>(listenerPtr);
    if (listener == nullptr) return;
    if (listener->sock != INVALID_SOCKET) closesocket(listener->sock);
    delete listener;
}

// Accepts one TCP connection and performs the WebSocket handshake on it.
void* mk_ws_accept(void* listenerPtr, const char* protocols, int32_t timeout_ms) {
    auto* listener = static_cast<WsListener*>(listenerPtr);
    if (listener == nullptr || listener->sock == INVALID_SOCKET) return nullptr;
    // MKOD 1.0.6: `timeout_ms == 0` only polls (the same rule as std.net's
    // accept), a negative budget waits the 15 second default, and a positive one
    // is the budget in milliseconds.
    if (!waitSocket(listener->sock, false, timeout_ms < 0 ? 15000 : timeout_ms)) {
        mk_rt_set_last_error("WebSocket accept timed out");
        return nullptr;
    }
    const SOCKET client = accept(listener->sock, nullptr, nullptr);
    if (client == INVALID_SOCKET) {
        mk_rt_set_last_error("WebSocket accept failed");
        return nullptr;
    }
    const std::string supported = protocols == nullptr ? std::string() : std::string(protocols);
    const int32_t budget = timeout_ms <= 0 ? 15000 : timeout_ms;
    setSocketTimeouts(client, budget);
    WsHandle* handle = serverHandshake(client, supported, budget);
    if (handle == nullptr) {
        closeGracefully(client);
        return nullptr;
    }
    return handle;
}

// Upgrades a connection accepted by std.net (SOCKET taken over from the stream).
void* mk_ws_accept_socket(void* socketHandle, const char* protocols, int32_t timeout_ms) {
    if (socketHandle == nullptr) return nullptr;
    const int64_t raw = mk_sock_raw(socketHandle);
    if (raw == 0) {
        mk_rt_set_last_error("WebSocket upgrade failed: the stream has no socket");
        return nullptr;
    }
    const SOCKET client = static_cast<SOCKET>(static_cast<uintptr_t>(raw));
    const int32_t budget = timeout_ms <= 0 ? 15000 : timeout_ms;
    setSocketTimeouts(client, budget);
    const std::string supported = protocols == nullptr ? std::string() : std::string(protocols);
    WsHandle* handle = serverHandshake(client, supported, budget);
    if (handle == nullptr) return nullptr;
    // Detach the socket from the std.net stream so closing the stream later
    // does not close the WebSocket connection.
    mk_sock_detach(socketHandle);
    return handle;
}

// Upgrades a std.http.HttpServer request: the request's socket moves to the
// WebSocket and the already parsed request line/headers are used for the
// handshake (the HTTP server consumed them from the socket).
void* mk_ws_accept_request(void* request, const char* protocols, int32_t timeout_ms) {
    if (request == nullptr) return nullptr;
    const int64_t raw = mk_req_take_socket(request);
    if (raw == 0) {
        mk_rt_set_last_error("WebSocket upgrade failed: the request has no socket");
        return nullptr;
    }
    const SOCKET client = static_cast<SOCKET>(static_cast<uintptr_t>(raw));
    const int32_t budget = timeout_ms <= 0 ? 15000 : timeout_ms;
    setSocketTimeouts(client, budget);
    const std::string supported = protocols == nullptr ? std::string() : std::string(protocols);
    std::string extra;
    mk_req_take_extra(request, &extra);
    // Rebuild the request head the HTTP server parsed so the same validation
    // (Upgrade, Connection, Sec-WebSocket-Key, Version) runs for upgrades.
    std::string method, path, version;
    mk_req_method(request, &method);
    mk_req_path(request, &path);
    mk_req_version(request, &version);
    if (method.empty()) method = "GET";
    if (path.empty()) path = "/";
    if (version.empty()) version = "HTTP/1.1";
    std::string head = method + " " + path + " " + version + "\r\n";
    const int32_t count = mk_req_header_count(request);
    for (int32_t i = 0; i < count; ++i) {
        std::string name, value;
        if (mk_req_header_at(request, i, &name, &value) != 0) {
            head += name + ": " + value + "\r\n";
        }
    }
    head += "\r\n";
    WsHandle* handle = serverHandshake(client, supported, budget, head, extra);
    if (handle == nullptr) {
        closeGracefully(client);
        return nullptr;
    }
    return handle;
}

}  // extern "C"

