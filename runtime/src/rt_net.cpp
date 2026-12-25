// rt_net.cpp - MKOD runtime: TCP and UDP sockets on Winsock 2.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

struct SockHandle {
    SOCKET socket = INVALID_SOCKET;
    int32_t family = AF_INET;
};

SOCKET rawSocket(void* handle) {
    auto* sock = static_cast<SockHandle*>(handle);
    return sock == nullptr ? INVALID_SOCKET : sock->socket;
}

bool ensureWinsock() {
    static const bool ready = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
}

void setSocketError() { mk_rt_set_last_error("socket operation failed"); }

}  // namespace

extern "C" {

int32_t mk_net_init() { return ensureWinsock() ? 1 : 0; }

void* mk_tcp_connect(const char* host, int32_t port, int32_t timeout_ms) {
    if (!ensureWinsock() || host == nullptr) return nullptr;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* results = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(host, service.c_str(), &hints, &results) != 0) {
        setSocketError();
        return nullptr;
    }
    SOCKET connected = INVALID_SOCKET;
    int32_t family = AF_INET;
    const int32_t budget = timeout_ms <= 0 ? 10000 : timeout_ms;
    for (addrinfo* candidate = results; candidate != nullptr; candidate = candidate->ai_next) {
        SOCKET sock = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        u_long nonBlocking = 1;
        ioctlsocket(sock, FIONBIO, &nonBlocking);
        const int rc = connect(sock, candidate->ai_addr, static_cast<int>(candidate->ai_addrlen));
        if (rc == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) {
            closesocket(sock);
            continue;
        }
        if (rc == SOCKET_ERROR) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(sock, &writable);
            timeval wait{};
            wait.tv_sec = budget / 1000;
            wait.tv_usec = (budget % 1000) * 1000;
            if (select(0, nullptr, &writable, nullptr, &wait) <= 0) {
                closesocket(sock);
                continue;
            }
            int error = 0;
            int length = sizeof(error);
            getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length);
            if (error != 0) {
                closesocket(sock);
                continue;
            }
        }
        nonBlocking = 0;
        ioctlsocket(sock, FIONBIO, &nonBlocking);
        connected = sock;
        family = candidate->ai_family;
        break;
    }
    freeaddrinfo(results);
    if (connected == INVALID_SOCKET) {
        setSocketError();
        return nullptr;
    }
    auto* handle = new SockHandle();
    handle->socket = connected;
    handle->family = family;
    return handle;
}

void* mk_tcp_listen(const char* address, int32_t port, int32_t backlog) {
    if (!ensureWinsock()) return nullptr;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* results = nullptr;
    const std::string service = std::to_string(port);
    const char* host = (address != nullptr && *address != '\0') ? address : nullptr;
    if (getaddrinfo(host, service.c_str(), &hints, &results) != 0) {
        setSocketError();
        return nullptr;
    }
    SOCKET listener = INVALID_SOCKET;
    for (addrinfo* candidate = results; candidate != nullptr; candidate = candidate->ai_next) {
        SOCKET sock = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
        if (sock == INVALID_SOCKET) continue;
        BOOL reuse = TRUE;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
                   sizeof(reuse));
        if (bind(sock, candidate->ai_addr, static_cast<int>(candidate->ai_addrlen)) == 0 &&
            listen(sock, backlog <= 0 ? SOMAXCONN : backlog) == 0) {
            listener = sock;
            break;
        }
        closesocket(sock);
    }
    freeaddrinfo(results);
    if (listener == INVALID_SOCKET) {
        setSocketError();
        return nullptr;
    }
    auto* handle = new SockHandle();
    handle->socket = listener;
    return handle;
}

void* mk_tcp_accept(void* listenerHandle, int32_t timeout_ms) {
    const SOCKET listener = rawSocket(listenerHandle);
    if (listener == INVALID_SOCKET) return nullptr;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(listener, &readable);
    timeval wait{};
    const int32_t budget = timeout_ms < 0 ? 30000 : timeout_ms;
    wait.tv_sec = budget / 1000;
    wait.tv_usec = (budget % 1000) * 1000;
    if (select(0, &readable, nullptr, nullptr, &wait) <= 0) return nullptr;
    const SOCKET client = accept(listener, nullptr, nullptr);
    if (client == INVALID_SOCKET) return nullptr;
    auto* handle = new SockHandle();
    handle->socket = client;
    return handle;
}

int32_t mk_sock_recv(void* socketHandle, void* out, int32_t maxBytes, int32_t timeout_ms) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET || out == nullptr) return -1;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(sock, &readable);
    timeval wait{};
    const int32_t budget = timeout_ms < 0 ? 30000 : timeout_ms;
    wait.tv_sec = budget / 1000;
    wait.tv_usec = (budget % 1000) * 1000;
    if (select(0, &readable, nullptr, nullptr, &wait) <= 0) return -1;
    std::vector<char> buffer(static_cast<size_t>(maxBytes <= 0 ? 4096 : maxBytes));
    const int received = recv(sock, buffer.data(), static_cast<int>(buffer.size()), 0);
    if (received <= 0) return received == 0 ? 0 : -1;
    auto& text = *static_cast<std::string*>(out);
    text.append(buffer.data(), static_cast<size_t>(received));
    return received;
}

int32_t mk_sock_send(void* socketHandle, const char* data, int32_t length) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET || data == nullptr) return -1;
    const int size = length < 0 ? static_cast<int>(std::strlen(data)) : length;
    return send(sock, data, size, 0);
}

int32_t mk_sock_send_all(void* socketHandle, const void* data, int32_t length) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET || data == nullptr) return 0;
    const char* bytes = static_cast<const char*>(data);
    const int size = length < 0 ? static_cast<int>(std::strlen(bytes)) : length;
    int sent = 0;
    while (sent < size) {
        const int chunk = send(sock, bytes + sent, size - sent, 0);
        if (chunk <= 0) return 0;
        sent += chunk;
    }
    return sent;
}

void mk_sock_close(void* socketHandle) {
    auto* sock = static_cast<SockHandle*>(socketHandle);
    if (sock == nullptr) return;
    if (sock->socket != INVALID_SOCKET) {
        shutdown(sock->socket, SD_BOTH);
        closesocket(sock->socket);
    }
    delete sock;
}

int32_t mk_sock_set_timeout(void* socketHandle, int32_t milliseconds) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET) return 0;
    DWORD value = static_cast<DWORD>(milliseconds < 0 ? 0 : milliseconds);
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&value),
               sizeof(value));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&value),
               sizeof(value));
    return 1;
}

int32_t mk_sock_set_nodelay(void* socketHandle, int32_t enable) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET) return 0;
    BOOL value = enable ? TRUE : FALSE;
    return setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&value),
                      sizeof(value)) == 0
               ? 1
               : 0;
}

int32_t mk_sock_local_port(void* socketHandle) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET) return -1;
    sockaddr_in address{};
    int length = sizeof(address);
    if (getsockname(sock, reinterpret_cast<sockaddr*>(&address), &length) != 0) return -1;
    return ntohs(address.sin_port);
}

// Raw socket handle round trip (MKOD 1.0.3). std.websocket upgrades a TCP
// stream taken either from std.net or from a std.http request; both are
// SOCKET handles stored in a SockHandle. The value 0 means "invalid".
int64_t mk_sock_raw(void* socketHandle) {
    const SOCKET sock = rawSocket(socketHandle);
    return sock == INVALID_SOCKET ? 0 : static_cast<int64_t>(static_cast<uintptr_t>(sock));
}

// Wraps an existing raw socket value in a SockHandle. Ownership moves to the
// returned handle; the caller must not close the original handle afterwards.
void* mk_sock_from_raw(int64_t raw) {
    if (raw == 0) return nullptr;
    auto* handle = new SockHandle();
    handle->socket = static_cast<SOCKET>(static_cast<uintptr_t>(raw));
    return handle;
}

// Detaches the socket from a std.net handle so a protocol upgrade (see
// std.websocket) can take over the connection. Returns the raw socket value
// (0 when invalid); the handle stays valid and mk_sock_close() only frees the
// wrapper afterwards.
int64_t mk_sock_detach(void* socketHandle) {
    auto* sock = static_cast<SockHandle*>(socketHandle);
    if (sock == nullptr || sock->socket == INVALID_SOCKET) return 0;
    const SOCKET socket = sock->socket;
    sock->socket = INVALID_SOCKET;
    return static_cast<int64_t>(static_cast<uintptr_t>(socket));
}

void* mk_udp_bind(const char* address, int32_t port) {
    if (!ensureWinsock()) return nullptr;
    const SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return nullptr;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(static_cast<u_short>(port));
    if (address != nullptr && *address != '\0') {
        inet_pton(AF_INET, address, &local.sin_addr);
    } else {
        local.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        closesocket(sock);
        return nullptr;
    }
    auto* handle = new SockHandle();
    handle->socket = sock;
    return handle;
}

int32_t mk_udp_send_to(void* socketHandle, const char* host, int32_t port, const void* data,
                       int32_t length) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET || host == nullptr || data == nullptr) return 0;
    const char* bytes = static_cast<const char*>(data);
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(static_cast<u_short>(port));
    if (inet_pton(AF_INET, host, &target.sin_addr) != 1) return 0;
    const int size = length < 0 ? static_cast<int>(std::strlen(bytes)) : length;
    return sendto(sock, bytes, size, 0, reinterpret_cast<sockaddr*>(&target), sizeof(target)) == size
               ? 1
               : 0;
}

int32_t mk_udp_recv_from(void* socketHandle, void* outData, void* outHost, int32_t* outPort,
                         int32_t timeout_ms) {
    const SOCKET sock = rawSocket(socketHandle);
    if (sock == INVALID_SOCKET) return 0;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(sock, &readable);
    timeval wait{};
    const int32_t budget = timeout_ms < 0 ? 30000 : timeout_ms;
    wait.tv_sec = budget / 1000;
    wait.tv_usec = (budget % 1000) * 1000;
    if (select(0, &readable, nullptr, nullptr, &wait) <= 0) return 0;
    static thread_local char buffer[65536];
    sockaddr_in from{};
    int fromLength = sizeof(from);
    const int received =
        recvfrom(sock, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromLength);
    if (received <= 0) return 0;
    if (outData != nullptr) {
        static_cast<std::string*>(outData)->assign(buffer, static_cast<size_t>(received));
    }
    if (outHost != nullptr) {
        char text[INET_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
        *static_cast<std::string*>(outHost) = text;
    }
    if (outPort != nullptr) *outPort = ntohs(from.sin_port);
    return received;
}

int32_t mk_net_resolve(const char* host, void* outAddresses) {
    if (!ensureWinsock() || host == nullptr || outAddresses == nullptr) return 0;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    if (getaddrinfo(host, nullptr, &hints, &results) != 0) return 0;
    auto& out = *static_cast<std::vector<std::string>*>(outAddresses);
    out.clear();
    char text[INET6_ADDRSTRLEN];
    for (addrinfo* candidate = results; candidate != nullptr; candidate = candidate->ai_next) {
        void* address = nullptr;
        if (candidate->ai_family == AF_INET) {
            address = &reinterpret_cast<sockaddr_in*>(candidate->ai_addr)->sin_addr;
        } else if (candidate->ai_family == AF_INET6) {
            address = &reinterpret_cast<sockaddr_in6*>(candidate->ai_addr)->sin6_addr;
        } else {
            continue;
        }
        if (inet_ntop(candidate->ai_family, address, text, sizeof(text)) != nullptr) {
            out.emplace_back(text);
        }
    }
    freeaddrinfo(results);
    return static_cast<int32_t>(out.size());
}

}  // extern "C"