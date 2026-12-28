#pragma once

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace dingosdk::multiplayer {

// Hardened local-only WinSock2 TCP transport bound strictly to 127.0.0.1 (INADDR_LOOPBACK)
// for multi-instance local co-op sessions on a single PC.
//
// Wire format on 127.0.0.1:
//   1. Client -> Host handshake (32 bytes):
//        [uint32 magic "RSLB"][uint32 version = 1][uint64 client_id][uint8 token[16]]
//   2. Bidirectional framed messages:
//        [uint32 payload_len][payload_len bytes]
class LocalLoopbackTransport {
  public:
    using AuthToken = std::array<std::uint8_t, 16>;

    static constexpr std::uint32_t kHandshakeMagic = 0x52534C42u; // "RSLB"
    static constexpr std::uint32_t kHandshakeVersion = 1u;
    static constexpr std::size_t kHandshakeBytes = 32u;
    static constexpr std::size_t kMaxPendingAccepts = 8u;
    static constexpr std::uint64_t kHandshakeTimeoutMs = 2000ull;
    static constexpr std::size_t kMaxUnreliableBacklog = 256u * 1024u;
    static constexpr std::size_t kMaxReliableBacklog = 4u * 1024u * 1024u;

    struct Message {
        std::uint64_t peer{};
        std::vector<std::uint8_t> bytes;
    };

    struct PeerInfo {
        std::uint64_t id{};
        bool connected{};
        std::size_t pending_bytes{};
    };

    LocalLoopbackTransport() = default;
    ~LocalLoopbackTransport() { stop(); }

    LocalLoopbackTransport(const LocalLoopbackTransport&) = delete;
    LocalLoopbackTransport& operator=(const LocalLoopbackTransport&) = delete;

    static bool ensure_wsa() noexcept {
        static const bool ok = []() noexcept {
            WSADATA wsa{};
            return ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
        }();
        return ok;
    }

    static bool generate_token(AuthToken& out) noexcept {
        ::SecureZeroMemory(out.data(), out.size());
        const NTSTATUS status = ::BCryptGenRandom(
            nullptr, out.data(), static_cast<ULONG>(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (!BCRYPT_SUCCESS(status)) {
            ::SecureZeroMemory(out.data(), out.size());
            return false;
        }
        return true;
    }

    static bool tokens_equal_constant_time(const AuthToken& a, const std::uint8_t* b) noexcept {
        volatile std::uint8_t diff = 0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            diff = static_cast<std::uint8_t>(diff | (a[i] ^ b[i]));
        }
        return diff == 0;
    }

    bool listen(std::uint16_t port, const AuthToken& token, std::size_t max_peers = 3) noexcept {
        if (!ensure_wsa()) return false;
        stop();
        SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) return false;
        const int exclusive = 1;
        if (::setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0 ||
            !configure_socket(sock)) {
            ::closesocket(sock);
            return false;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK); // strictly 127.0.0.1
        addr.sin_port = ::htons(port);
        if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(sock, static_cast<int>(kMaxPendingAccepts)) != 0) {
            ::closesocket(sock);
            return false;
        }
        sockaddr_in bound{};
        int bound_len = sizeof(bound);
        if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
            bound_port_ = ::ntohs(bound.sin_port);
        } else {
            bound_port_ = port;
        }
        listen_sock_ = sock;
        auth_token_ = token;
        max_peers_ = max_peers;
        return true;
    }

    bool connect(std::uint64_t host_id, std::uint16_t port, std::uint64_t local_id, const AuthToken& token) {
        if (!host_id || !port || !local_id || host_id == local_id || !ensure_wsa()) return false;
        stop();
        closed_.erase(host_id);
        SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) return false;
        if (!configure_socket(sock)) {
            ::closesocket(sock);
            return false;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        addr.sin_port = ::htons(port);
        const int res = ::connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        if (res != 0) {
            const int err = ::WSAGetLastError();
            if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
                ::closesocket(sock);
                return false;
            }
        }
        Peer peer{};
        peer.sock = sock;
        peer.connected = (res == 0);
        // Queue the 32-byte authenticated handshake so it flushes immediately once connected.
        peer.out_buf.resize(kHandshakeBytes);
        const std::uint32_t magic = kHandshakeMagic;
        const std::uint32_t version = kHandshakeVersion;
        std::memcpy(peer.out_buf.data(), &magic, 4);
        std::memcpy(peer.out_buf.data() + 4, &version, 4);
        std::memcpy(peer.out_buf.data() + 8, &local_id, 8);
        std::memcpy(peer.out_buf.data() + 16, token.data(), token.size());
        peers_[host_id] = std::move(peer);
        if (peers_[host_id].connected) {
            flush_peer(peers_[host_id]);
        }
        return true;
    }

    void poll(std::uint64_t local_id, std::size_t max_packet_size, std::uint64_t now_ms = ::GetTickCount64()) {
        const std::size_t max_in_buf = max_packet_size + 65536u;

        // 1. Accept pending incoming connections on loopback listener up to kMaxPendingAccepts.
        if (listen_sock_ != INVALID_SOCKET) {
            for (std::size_t n = 0; n < kMaxPendingAccepts; ++n) {
                SOCKET client = ::accept(listen_sock_, nullptr, nullptr);
                if (client == INVALID_SOCKET) break;
                if (pending_accepts_.size() >= kMaxPendingAccepts || !configure_socket(client)) {
                    ::closesocket(client);
                    continue;
                }
                PendingAccept pending{};
                pending.sock = client;
                pending.accepted_at_ms = now_ms;
                pending_accepts_.push_back(std::move(pending));
            }
        }

        // 2. Complete 32-byte authenticated client handshake for pending accepts.
        for (auto it = pending_accepts_.begin(); it != pending_accepts_.end();) {
            bool drop = (now_ms >= it->accepted_at_ms && (now_ms - it->accepted_at_ms) >= kHandshakeTimeoutMs);
            if (!drop) {
                std::uint8_t buf[kHandshakeBytes]{};
                const std::size_t need = kHandshakeBytes - it->buf.size();
                const int got = ::recv(it->sock, reinterpret_cast<char*>(buf), static_cast<int>(need), 0);
                if (got > 0) {
                    it->buf.insert(it->buf.end(), buf, buf + got);
                } else if (got == 0) {
                    drop = true;
                } else if (::WSAGetLastError() != WSAEWOULDBLOCK) {
                    drop = true;
                }
            }

            if (!drop && it->buf.size() == kHandshakeBytes) {
                std::uint32_t magic = 0;
                std::uint32_t version = 0;
                std::uint64_t peer_id = 0;
                std::memcpy(&magic, it->buf.data(), 4);
                std::memcpy(&version, it->buf.data() + 4, 4);
                std::memcpy(&peer_id, it->buf.data() + 8, 8);
                const bool auth_ok = tokens_equal_constant_time(auth_token_, it->buf.data() + 16);
                if (magic == kHandshakeMagic && version == kHandshakeVersion &&
                    peer_id != 0 && peer_id != local_id && auth_ok) {
                    // Reject duplicate connections for an already-active peer_id (matching SteamTransport::poll())
                    // so Session always observes a clean disconnect before admitting a reconnect.
                    if (peers_.find(peer_id) == peers_.end() && peers_.size() < max_peers_) {
                        Peer peer{};
                        peer.sock = it->sock;
                        peer.connected = true;
                        peers_[peer_id] = std::move(peer);
                        closed_.erase(peer_id);
                        it = pending_accepts_.erase(it);
                        continue;
                    }
                }
                drop = true;
            }

            if (drop) {
                close_socket(it->sock);
                it = pending_accepts_.erase(it);
            } else {
                ++it;
            }
        }

        // 3. Drive connecting, flushing, and receiving for all active peers.
        for (auto it = peers_.begin(); it != peers_.end();) {
            const auto peer_id = it->first;
            auto& peer = it->second;
            bool dead = false;
            const char* dead_reason = "Loopback peer disconnected.";

            if (!peer.connected) {
                fd_set wfds{};
                fd_set efds{};
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(peer.sock, &wfds);
                FD_SET(peer.sock, &efds);
                timeval tv{0, 0};
                const int ready = ::select(0, nullptr, &wfds, &efds, &tv);
                if (ready > 0) {
                    if (FD_ISSET(peer.sock, &efds)) {
                        dead = true;
                        dead_reason = "Loopback connection refused.";
                    } else if (FD_ISSET(peer.sock, &wfds)) {
                        int so_err = 0;
                        int err_len = sizeof(so_err);
                        if (::getsockopt(peer.sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &err_len) != 0 || so_err != 0) {
                            dead = true;
                            dead_reason = "Loopback connection failed.";
                        } else {
                            peer.connected = true;
                        }
                    }
                }
            }

            if (!dead && peer.connected) {
                if (!flush_peer(peer)) {
                    dead = true;
                    dead_reason = "Loopback send error.";
                }
            }

            if (!dead && peer.connected) {
                std::uint8_t chunk[16384];
                for (int reads = 0; reads < 16 && !dead; ++reads) {
                    const std::size_t headroom = (peer.in_buf.size() < max_in_buf) ? (max_in_buf - peer.in_buf.size()) : 0u;
                    if (headroom == 0) {
                        dead = true;
                        dead_reason = "Loopback receive buffer limit exceeded.";
                        break;
                    }
                    const int want = static_cast<int>(std::min<std::size_t>(sizeof(chunk), headroom));
                    const int got = ::recv(peer.sock, reinterpret_cast<char*>(chunk), want, 0);
                    if (got > 0) {
                        peer.in_buf.insert(peer.in_buf.end(), chunk, chunk + got);
                        // Drain complete frames immediately inside the read loop so bursts > max_in_buf succeed.
                        std::size_t cursor = 0;
                        while (!dead && peer.in_buf.size() - cursor >= 4) {
                            std::uint32_t len = 0;
                            std::memcpy(&len, peer.in_buf.data() + cursor, 4);
                            if (len == 0 || len > max_packet_size) {
                                dead = true;
                                dead_reason = "Loopback invalid frame length.";
                                break;
                            }
                            if (peer.in_buf.size() - cursor < 4u + static_cast<std::size_t>(len)) {
                                break;
                            }
                            const auto* payload = peer.in_buf.data() + cursor + 4;
                            inbox_.push_back({peer_id, {payload, payload + len}});
                            cursor += 4u + static_cast<std::size_t>(len);
                        }
                        if (cursor > 0) {
                            peer.in_buf.erase(peer.in_buf.begin(), peer.in_buf.begin() + static_cast<std::ptrdiff_t>(cursor));
                        }
                    } else if (got == 0) {
                        dead = true;
                        dead_reason = "Loopback peer closed connection.";
                        break;
                    } else {
                        const int err = ::WSAGetLastError();
                        if (err != WSAEWOULDBLOCK) {
                            dead = true;
                            dead_reason = "Loopback receive error.";
                        }
                        break;
                    }
                }
            }

            if (dead) {
                close_socket(peer.sock);
                record_closed(peer_id, dead_reason);
                it = peers_.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool send(std::uint64_t peer_id, std::span<const std::uint8_t> bytes, bool reliable) {
        if (bytes.empty() || bytes.size() > 0x7FFFFFFFu) return false;
        const auto found = peers_.find(peer_id);
        if (found == peers_.end() || !found->second.connected) return false;
        auto& peer = found->second;
        const std::size_t needed = 4u + bytes.size();
        if (!reliable) {
            if (peer.out_buf.size() > kMaxUnreliableBacklog ||
                needed > kMaxUnreliableBacklog - peer.out_buf.size()) {
                return false;
            }
        } else {
            if (peer.out_buf.size() > kMaxReliableBacklog ||
                needed > kMaxReliableBacklog - peer.out_buf.size()) {
                close_socket(peer.sock);
                peers_.erase(found);
                record_closed(peer_id, "Loopback reliable send backlog exceeded.");
                return false;
            }
        }
        const auto len = static_cast<std::uint32_t>(bytes.size());
        const auto old_size = peer.out_buf.size();
        peer.out_buf.resize(old_size + needed);
        std::memcpy(peer.out_buf.data() + old_size, &len, 4);
        std::memcpy(peer.out_buf.data() + old_size + 4, bytes.data(), bytes.size());
        if (!flush_peer(peer)) {
            close_socket(peer.sock);
            peers_.erase(found);
            record_closed(peer_id, "Loopback send error.");
            return false;
        }
        return true;
    }

    std::vector<Message> take_inbox() noexcept {
        std::vector<Message> out;
        out.swap(inbox_);
        return out;
    }

    void disconnect(std::uint64_t peer_id, const char* reason = nullptr) {
        const auto found = peers_.find(peer_id);
        if (found == peers_.end()) return;
        close_socket(found->second.sock);
        peers_.erase(found);
        record_closed(peer_id, reason ? reason : "Disconnected.");
    }

    void stop() noexcept {
        close_listener();
        for (auto& pending : pending_accepts_) close_socket(pending.sock);
        pending_accepts_.clear();
        for (auto& [_, peer] : peers_) close_socket(peer.sock);
        peers_.clear();
        inbox_.clear();
        closed_.clear();
        ::SecureZeroMemory(auth_token_.data(), auth_token_.size());
        bound_port_ = 0;
    }

    [[nodiscard]] bool is_listening() const noexcept { return listen_sock_ != INVALID_SOCKET; }
    [[nodiscard]] std::uint16_t bound_port() const noexcept { return bound_port_; }
    [[nodiscard]] std::size_t pending_accept_count() const noexcept { return pending_accepts_.size(); }

    [[nodiscard]] std::vector<PeerInfo> peers() const {
        std::vector<PeerInfo> out;
        out.reserve(peers_.size());
        for (const auto& [id, peer] : peers_) {
            out.push_back({id, peer.connected, peer.out_buf.size()});
        }
        return out;
    }

    [[nodiscard]] bool any_connected() const noexcept {
        for (const auto& [_, peer] : peers_) {
            if (peer.connected) return true;
        }
        return false;
    }

    [[nodiscard]] std::int64_t pending_bytes(std::uint64_t peer_id) const noexcept {
        const auto found = peers_.find(peer_id);
        return found != peers_.end() ? static_cast<std::int64_t>(found->second.out_buf.size()) : 0;
    }

    std::string take_closed(std::uint64_t peer_id) {
        const auto found = closed_.find(peer_id);
        if (found == closed_.end()) return {};
        auto text = std::move(found->second);
        closed_.erase(found);
        return text;
    }

    [[nodiscard]] std::size_t closed_count() const noexcept { return closed_.size(); }

  private:
    static constexpr std::size_t kMaxClosedEntries = 256u;

    void record_closed(std::uint64_t peer_id, std::string reason) {
        if (closed_.find(peer_id) == closed_.end() && closed_.size() >= kMaxClosedEntries) {
            closed_.erase(closed_.begin());
        }
        closed_[peer_id] = std::move(reason);
    }

    struct PendingAccept {
        SOCKET sock{INVALID_SOCKET};
        std::uint64_t accepted_at_ms{};
        std::vector<std::uint8_t> buf;
    };

    struct Peer {
        SOCKET sock{INVALID_SOCKET};
        bool connected{};
        std::vector<std::uint8_t> in_buf;
        std::vector<std::uint8_t> out_buf;
    };

    static bool configure_socket(SOCKET sock) noexcept {
        u_long non_blocking = 1;
        if (::ioctlsocket(sock, FIONBIO, &non_blocking) != 0) return false;
        const int nodelay = 1;
        ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        return true;
    }

    static void close_socket(SOCKET& sock) noexcept {
        if (sock != INVALID_SOCKET) {
            ::closesocket(sock);
            sock = INVALID_SOCKET;
        }
    }

    void close_listener() noexcept { close_socket(listen_sock_); }

    static bool flush_peer(Peer& peer) noexcept {
        while (!peer.out_buf.empty()) {
            const int chunk = static_cast<int>(std::min<std::size_t>(peer.out_buf.size(), 65536u));
            const int sent = ::send(peer.sock, reinterpret_cast<const char*>(peer.out_buf.data()), chunk, 0);
            if (sent > 0) {
                peer.out_buf.erase(peer.out_buf.begin(), peer.out_buf.begin() + sent);
            } else {
                const int err = ::WSAGetLastError();
                if (err == WSAEWOULDBLOCK) return true;
                return false;
            }
        }
        return true;
    }

    SOCKET listen_sock_{INVALID_SOCKET};
    std::uint16_t bound_port_{0};
    std::size_t max_peers_{3};
    AuthToken auth_token_{};
    std::vector<PendingAccept> pending_accepts_;
    std::map<std::uint64_t, Peer> peers_;
    std::vector<Message> inbox_;
    std::map<std::uint64_t, std::string> closed_;
};

} // namespace dingosdk::multiplayer

#endif // _WIN32
