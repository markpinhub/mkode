// rt_multiplayer.cpp - MKOD runtime: ENet hosts (MKOD 1.0.7).
//
// The transport of `std.multiplayer`. ENet (github.com/lsalzman/enet, MIT) is
// vendored in runtime/third_party/enet and compiled into the runtime library:
// a UDP protocol with sequenced delivery, retransmission of lost packets,
// fragmentation of big messages, independent channels and congestion control.
// This file only hands ENet's host, peers and events to MKOD:
//
//   * mk_mp_host_create   - a server (a port) or a client host;
//   * mk_mp_connect       - a client asks to connect to a server; the peer id
//                           comes back and the CONNECT event arrives later;
//   * mk_mp_service       - pumps the host: connect / disconnect / receive;
//   * mk_mp_send          - one packet to one peer, reliable or unreliable, on
//                           a channel; mk_mp_broadcast sends to every peer;
//   * mk_mp_peer_*        - who is connected and what the round trip time is.
//
// What the packets *mean* is the business of std/multiplayer.mkod: it checks
// every incoming packet (size, type, sender rights) before it touches the game.
#include <enet/enet.h>

#include <algorithm>
#include <utility>
#include <vector>
#include <cstdint>
#include <string>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

std::string g_lastError;

void setError(const char* message) {
    g_lastError = message != nullptr ? message : "";
    mk_rt_set_last_error(g_lastError.c_str());
}

// ENet is initialized once per process and never torn down: enet_deinitialize
// calls WSACleanup, which would pull the socket layer out from under std.net.
bool g_enetReady = false;

bool enetReady() {
    if (g_enetReady) return true;
    if (enet_initialize() != 0) {
        setError("ENet could not be initialized");
        return false;
    }
    g_enetReady = true;
    return true;
}

struct HostState {
    ENetHost* host = nullptr;
    bool isServer = false;
    int32_t kind = 0;        // 0 none, 1 connect, 2 disconnect, 3 receive
    int32_t peerId = -1;
    int32_t channel = 0;
    std::string payload;     // the bytes of the last receive event
    // ENet 1.3.18 has no peer id field, so the runtime hands out its own small
    // numbers: one per peer slot, replaced when the slot is reused.
    std::vector<std::pair<ENetPeer*, int32_t>> ids;
    int32_t nextId = 1;
};

HostState* asHost(void* handle) {
    HostState* state = static_cast<HostState*>(handle);
    if (state == nullptr || state->host == nullptr) {
        setError("the multiplayer host is not valid");
        return nullptr;
    }
    return state;
}

// The id of a peer, assigned on first sight (and again when the slot is reused
// by a new connection).
int32_t idOf(HostState* state, ENetPeer* peer) {
    for (auto& entry : state->ids) {
        if (entry.first == peer) return entry.second;
    }
    const int32_t id = state->nextId++;
    state->ids.emplace_back(peer, id);
    return id;
}

ENetPeer* findPeer(HostState* state, int32_t id) {
    for (const auto& entry : state->ids) {
        if (entry.second == id && entry.first != nullptr &&
            entry.first->state != ENET_PEER_STATE_DISCONNECTED) {
            return entry.first;
        }
    }
    return nullptr;
}

int32_t connectedPeers(ENetHost* host) {
    int32_t count = 0;
    for (size_t i = 0; i < host->peerCount; ++i) {
        if (host->peers[i].state == ENET_PEER_STATE_CONNECTED) ++count;
    }
    return count;
}

}  // namespace

extern "C" {

void mk_mp_last_error(void* out) {
    if (out != nullptr) *static_cast<std::string*>(out) = g_lastError;
}

void* mk_mp_host_create(int32_t port, int32_t max_peers, int32_t channels, int32_t server,
                        int32_t incoming_bandwidth, int32_t outgoing_bandwidth) {
    g_lastError.clear();
    if (!enetReady()) return nullptr;
    ENetAddress address;
    address.host = ENET_HOST_ANY;
    address.port = static_cast<enet_uint16>(port);
    ENetHost* host = enet_host_create(server != 0 ? &address : nullptr,
                                      static_cast<size_t>(std::max(1, max_peers)),
                                      static_cast<size_t>(std::max(1, channels)),
                                      static_cast<enet_uint32>(incoming_bandwidth),
                                      static_cast<enet_uint32>(outgoing_bandwidth));
    if (host == nullptr) {
        setError("ENet could not create the host (is the port already in use?)");
        return nullptr;
    }
    HostState* state = new HostState();
    state->host = host;
    state->isServer = server != 0;
    return state;
}

void mk_mp_host_destroy(void* handle) {
    HostState* state = static_cast<HostState*>(handle);
    if (state == nullptr) return;
    if (state->host != nullptr) {
        enet_host_destroy(state->host);
        state->host = nullptr;
    }
    delete state;
}

int32_t mk_mp_host_port(void* handle) {
    HostState* state = asHost(handle);
    if (state == nullptr) return 0;
    return static_cast<int32_t>(state->host->address.port);
}

int32_t mk_mp_connect(void* handle, const char* address, int32_t port, int32_t channels) {
    HostState* state = asHost(handle);
    if (state == nullptr) return -1;
    if (address == nullptr || address[0] == '\0') {
        setError("the address of the server is empty");
        return -1;
    }
    ENetAddress target;
    target.port = static_cast<enet_uint16>(port);
    if (enet_address_set_host(&target, address) != 0) {
        setError("the address of the server could not be resolved");
        return -1;
    }
    ENetPeer* peer = enet_host_connect(state->host, &target,
                                       static_cast<size_t>(std::max(1, channels)), 0);
    if (peer == nullptr) {
        setError("ENet has no free peer slot for the connection");
        return -1;
    }
    return idOf(state, peer);
}

int32_t mk_mp_service(void* handle, int32_t timeout_ms) {
    HostState* state = asHost(handle);
    if (state == nullptr) return 0;
    state->kind = 0;
    state->peerId = -1;
    state->channel = 0;
    state->payload.clear();
    ENetEvent event;
    const int result = enet_host_service(state->host, &event,
                                         static_cast<enet_uint32>(std::max(0, timeout_ms)));
    if (result <= 0) return 0;
    state->peerId = event.peer != nullptr ? idOf(state, event.peer) : -1;
    switch (event.type) {
        case ENET_EVENT_TYPE_CONNECT:
            // The id stays the one `mk_mp_connect` handed out for this slot.
            state->peerId = idOf(state, event.peer);
            state->kind = 1;
            break;
        case ENET_EVENT_TYPE_DISCONNECT:
            state->kind = 2;
            break;
        case ENET_EVENT_TYPE_RECEIVE:
            state->kind = 3;
            state->channel = static_cast<int32_t>(event.channelID);
            if (event.packet != nullptr) {
                state->payload.assign(reinterpret_cast<const char*>(event.packet->data),
                                      event.packet->dataLength);
                enet_packet_destroy(event.packet);
            }
            break;
        default:
            state->kind = 0;
            break;
    }
    return state->kind;
}

int32_t mk_mp_event_kind(void* handle) {
    HostState* state = asHost(handle);
    return state == nullptr ? 0 : state->kind;
}

int32_t mk_mp_event_peer(void* handle) {
    HostState* state = asHost(handle);
    return state == nullptr ? -1 : state->peerId;
}

int32_t mk_mp_event_channel(void* handle) {
    HostState* state = asHost(handle);
    return state == nullptr ? 0 : state->channel;
}

int32_t mk_mp_event_size(void* handle) {
    HostState* state = asHost(handle);
    return state == nullptr ? 0 : static_cast<int32_t>(state->payload.size());
}

void mk_mp_event_data(void* handle, void* out) {
    HostState* state = asHost(handle);
    if (out == nullptr) return;
    *static_cast<std::string*>(out) = state == nullptr ? std::string() : state->payload;
}

int32_t mk_mp_send(void* handle, int32_t peer_id, int32_t channel, int32_t reliable,
                   const void* data, int32_t length) {
    HostState* state = asHost(handle);
    if (state == nullptr) return 0;
    if (length < 0 || length > 65536) {
        setError("the packet size is out of range");
        return 0;
    }
    if (data == nullptr && length > 0) {
        setError("the packet has no data");
        return 0;
    }
    ENetPeer* peer = findPeer(state, peer_id);
    if (peer == nullptr) {
        setError("there is no connected peer with that id");
        return 0;
    }
    ENetPacket* packet = enet_packet_create(data, static_cast<size_t>(length),
                                            reliable != 0 ? ENET_PACKET_FLAG_RELIABLE : 0);
    if (packet == nullptr) {
        setError("ENet could not allocate the packet");
        return 0;
    }
    if (enet_peer_send(peer, static_cast<enet_uint8>(channel), packet) != 0) {
        // ENet leaves the packet to the caller when it refuses it up front.
        enet_packet_destroy(packet);
        setError("ENet refused the packet (the channel is out of range?)");
        return 0;
    }
    enet_host_flush(state->host);
    return 1;
}

int32_t mk_mp_broadcast(void* handle, int32_t channel, int32_t reliable, const void* data,
                        int32_t length) {
    HostState* state = asHost(handle);
    if (state == nullptr) return 0;
    if (length < 0 || length > 65536) {
        setError("the packet size is out of range");
        return 0;
    }
    ENetPacket* packet = enet_packet_create(data, static_cast<size_t>(length),
                                            reliable != 0 ? ENET_PACKET_FLAG_RELIABLE : 0);
    if (packet == nullptr) {
        setError("ENet could not allocate the packet");
        return 0;
    }
    enet_host_broadcast(state->host, static_cast<enet_uint8>(channel), packet);
    enet_host_flush(state->host);
    return 1;
}

void mk_mp_disconnect(void* handle, int32_t peer_id) {
    HostState* state = asHost(handle);
    if (state == nullptr) return;
    ENetPeer* peer = findPeer(state, peer_id);
    if (peer == nullptr) return;
    enet_peer_disconnect(peer, 0);
    enet_host_flush(state->host);
}

int32_t mk_mp_peer_connected(void* handle, int32_t peer_id) {
    HostState* state = asHost(handle);
    if (state == nullptr) return 0;
    ENetPeer* peer = findPeer(state, peer_id);
    return peer != nullptr && peer->state == ENET_PEER_STATE_CONNECTED ? 1 : 0;
}

int32_t mk_mp_peer_count(void* handle) {
    HostState* state = asHost(handle);
    if (state == nullptr) return 0;
    return connectedPeers(state->host);
}

int32_t mk_mp_peer_at(void* handle, int32_t slot) {
    HostState* state = asHost(handle);
    if (state == nullptr) return -1;
    int32_t seen = 0;
    for (size_t i = 0; i < state->host->peerCount; ++i) {
        ENetPeer* peer = &state->host->peers[i];
        if (peer->state != ENET_PEER_STATE_CONNECTED) continue;
        if (seen == slot) return idOf(state, peer);
        ++seen;
    }
    return -1;
}

int32_t mk_mp_peer_rtt(void* handle, int32_t peer_id) {
    HostState* state = asHost(handle);
    if (state == nullptr) return -1;
    ENetPeer* peer = findPeer(state, peer_id);
    if (peer == nullptr) return -1;
    return static_cast<int32_t>(peer->roundTripTime);
}

}  // extern "C"
