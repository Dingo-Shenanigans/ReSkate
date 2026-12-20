#include "Extension/Multiplayer/Net/local_loopback_transport.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <thread>
#include <vector>

using dingosdk::multiplayer::LocalLoopbackTransport;
using Token = LocalLoopbackTransport::AuthToken;

namespace {

constexpr std::uint64_t kHostId = 1001;
constexpr std::size_t kMaxPacket = 65536;

void check(bool condition, const char* what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        std::exit(1);
    }
}

void pump(std::uint64_t now_ms, int rounds,
          std::vector<std::pair<LocalLoopbackTransport*, std::uint64_t>> nodes) {
    for (int i = 0; i < rounds; ++i) {
        for (auto& [node, id] : nodes) node->poll(id, kMaxPacket, now_ms);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

SOCKET connect_raw_loopback(std::uint16_t port) {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);
    if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::closesocket(s);
        return INVALID_SOCKET;
    }
    u_long nb = 1;
    ::ioctlsocket(s, FIONBIO, &nb);
    return s;
}

bool send_raw_handshake(SOCKET s, std::uint32_t magic, std::uint32_t version,
                        std::uint64_t peer_id, const Token& token) {
    std::uint8_t buf[LocalLoopbackTransport::kHandshakeBytes]{};
    std::memcpy(buf, &magic, 4);
    std::memcpy(buf + 4, &version, 4);
    std::memcpy(buf + 8, &peer_id, 8);
    std::memcpy(buf + 16, token.data(), token.size());
    return ::send(s, reinterpret_cast<const char*>(buf), sizeof(buf), 0) == static_cast<int>(sizeof(buf));
}

std::vector<std::uint8_t> bytes_of(std::string_view s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()),
            reinterpret_cast<const std::uint8_t*>(s.data() + s.size())};
}

void test_four_player_authenticated_messaging() {
    Token token{};
    check(LocalLoopbackTransport::generate_token(token), "token generation succeeds");
    LocalLoopbackTransport host, g1, g2, g3;
    check(host.listen(0, token, 3), "host listens on ephemeral loopback port");
    const std::uint16_t port = host.bound_port();
    check(port != 0, "ephemeral bound port is non-zero");

    check(g1.connect(kHostId, port, 2001, token), "guest 1 connects");
    check(g2.connect(kHostId, port, 2002, token), "guest 2 connects");
    check(g3.connect(kHostId, port, 2003, token), "guest 3 connects");

    pump(1000, 30, {{&host, kHostId}, {&g1, 2001}, {&g2, 2002}, {&g3, 2003}});
    check(host.peers().size() == 3, "host accepted all 3 authenticated guests");

    const auto payload = bytes_of("hello-from-guest-2");
    check(g2.send(kHostId, payload, true), "guest 2 sends reliable message");
    const auto reply = bytes_of("reply-from-host");
    check(host.send(2002, reply, false), "host sends unreliable message");

    pump(1000, 20, {{&host, kHostId}, {&g1, 2001}, {&g2, 2002}, {&g3, 2003}});
    const auto host_in = host.take_inbox();
    check(host_in.size() == 1 && host_in[0].peer == 2002 && host_in[0].bytes == payload,
          "host received exact message from guest 2");
    const auto g2_in = g2.take_inbox();
    check(g2_in.size() == 1 && g2_in[0].peer == kHostId && g2_in[0].bytes == reply,
          "guest 2 received exact reply from host");
}

void test_wrong_token_rejected() {
    Token token{}, wrong{};
    check(LocalLoopbackTransport::generate_token(token), "token generation");
    wrong = token;
    wrong[15] ^= 0x01;

    LocalLoopbackTransport host, bad;
    check(host.listen(0, token, 3), "host listens");
    check(bad.connect(kHostId, host.bound_port(), 2001, wrong), "bad guest initiates connect");
    pump(1000, 25, {{&host, kHostId}, {&bad, 2001}});
    check(host.peers().empty(), "host rejects wrong token");
    check(bad.peers().empty(), "bad guest socket closed by host");
}

void test_invalid_handshake_fields_rejected() {
    Token token{};
    check(LocalLoopbackTransport::generate_token(token), "token generation");
    LocalLoopbackTransport host;
    check(host.listen(0, token, 3), "host listens");
    const std::uint16_t port = host.bound_port();

    struct Case { std::uint32_t magic; std::uint32_t version; std::uint64_t id; };
    const Case cases[] = {
        {0xDEADBEEFu, LocalLoopbackTransport::kHandshakeVersion, 2001}, // bad magic
        {LocalLoopbackTransport::kHandshakeMagic, 2u, 2001},            // bad version
        {LocalLoopbackTransport::kHandshakeMagic, LocalLoopbackTransport::kHandshakeVersion, 0}, // peer_id == 0
        {LocalLoopbackTransport::kHandshakeMagic, LocalLoopbackTransport::kHandshakeVersion, kHostId}, // peer_id == local_id
    };
    for (const auto& c : cases) {
        SOCKET s = connect_raw_loopback(port);
        check(s != INVALID_SOCKET, "raw socket connected");
        check(send_raw_handshake(s, c.magic, c.version, c.id, token), "raw handshake sent");
        pump(1000, 10, {{&host, kHostId}});
        ::closesocket(s);
    }
    check(host.peers().empty(), "all invalid handshake cases rejected");
}

void test_exclusive_addr_use() {
    Token token{};
    check(LocalLoopbackTransport::generate_token(token), "token generation");
    LocalLoopbackTransport first, second;
    check(first.listen(0, token, 3), "first listener binds");
    const std::uint16_t port = first.bound_port();
    check(!second.listen(port, token, 3), "second listener fails due to SO_EXCLUSIVEADDRUSE");
}

void test_pending_accept_cap() {
    Token token{};
    check(LocalLoopbackTransport::generate_token(token), "token generation");
    LocalLoopbackTransport host;
    check(host.listen(0, token, 3), "host listens");
    const std::uint16_t port = host.bound_port();

    std::vector<SOCKET> raw;
    for (int i = 0; i < 14; ++i) {
        SOCKET s = connect_raw_loopback(port);
        if (s != INVALID_SOCKET) raw.push_back(s);
        host.poll(kHostId, kMaxPacket, 1000);
    }
    pump(1000, 10, {{&host, kHostId}});
    check(host.pending_accept_count() <= LocalLoopbackTransport::kMaxPendingAccepts,
          "pending_accepts_ never exceeds kMaxPendingAccepts");
    for (SOCKET s : raw) ::closesocket(s);
}

void test_handshake_timeout() {
    Token token{};
    check(LocalLoopbackTransport::generate_token(token), "token generation");
    LocalLoopbackTransport host;
    check(host.listen(0, token, 3), "host listens");

    SOCKET s = connect_raw_loopback(host.bound_port());
    check(s != INVALID_SOCKET, "raw stalled socket connected");
    // Send partial handshake (only 8 bytes).
    const std::uint8_t partial[8]{1, 2, 3, 4, 5, 6, 7, 8};
    (void)::send(s, reinterpret_cast<const char*>(partial), sizeof(partial), 0);
    pump(5000, 10, {{&host, kHostId}});
    check(host.pending_accept_count() == 1, "partial handshake waits before timeout");
    host.poll(kHostId, kMaxPacket, 5000 + LocalLoopbackTransport::kHandshakeTimeoutMs);
    check(host.pending_accept_count() == 0, "stalled handshake dropped after 2s timeout");
    ::closesocket(s);
}

void test_reliable_out_buf_cap() {
    Token token{};
    check(LocalLoopbackTransport::generate_token(token), "token generation");
    LocalLoopbackTransport host, slow;
    check(host.listen(0, token, 3), "host listens");
    check(slow.connect(kHostId, host.bound_port(), 2001, token), "slow guest connects");
    pump(1000, 25, {{&host, kHostId}, {&slow, 2001}});
    check(host.peers().size() == 1, "slow guest connected");

    // Blast 64 KiB reliable messages without polling `slow` to drain its TCP receive window.
    std::vector<std::uint8_t> big(65536u, 0xAB);
    bool disconnected = false;
    for (int i = 0; i < 400; ++i) {
        if (!host.send(2001, big, true)) {
            disconnected = true;
            break;
        }
    }
    check(disconnected, "host capped reliable out_buf and disconnected stalled peer");
    check(host.peers().empty(), "stalled peer removed after backlog cap hit");
    check(!host.take_closed(2001).empty(), "close reason recorded for stalled peer");
}

void test_invalid_frame_length_disconnect() {
    Token token{};
    check(LocalLoopbackTransport::generate_token(token), "token generation");
    LocalLoopbackTransport host;
    check(host.listen(0, token, 3), "host listens");

    // Case 1: length == 0
    {
        SOCKET s = connect_raw_loopback(host.bound_port());
        check(s != INVALID_SOCKET, "raw socket connected");
        check(send_raw_handshake(s, LocalLoopbackTransport::kHandshakeMagic,
            LocalLoopbackTransport::kHandshakeVersion, 2001, token), "handshake sent");
        pump(1000, 10, {{&host, kHostId}});
        check(host.peers().size() == 1, "peer connected before bad frame");
        const std::uint32_t zero_len = 0;
        (void)::send(s, reinterpret_cast<const char*>(&zero_len), 4, 0);
        pump(1000, 10, {{&host, kHostId}});
        check(host.peers().empty(), "zero-length frame disconnects peer");
        ::closesocket(s);
    }
    // Case 2: length > max_packet_size
    {
        SOCKET s = connect_raw_loopback(host.bound_port());
        check(s != INVALID_SOCKET, "raw socket connected");
        check(send_raw_handshake(s, LocalLoopbackTransport::kHandshakeMagic,
            LocalLoopbackTransport::kHandshakeVersion, 2002, token), "handshake sent");
        pump(1000, 10, {{&host, kHostId}});
        check(host.peers().size() == 1, "peer connected before oversize frame");
        const std::uint32_t huge_len = static_cast<std::uint32_t>(kMaxPacket + 1);
        (void)::send(s, reinterpret_cast<const char*>(&huge_len), 4, 0);
        pump(1000, 10, {{&host, kHostId}});
        check(host.peers().empty(), "oversize frame length disconnects peer");
        ::closesocket(s);
    }
}

} // namespace

int main() {
    check(LocalLoopbackTransport::ensure_wsa(), "WSAStartup");
    test_four_player_authenticated_messaging();
    test_wrong_token_rejected();
    test_invalid_handshake_fields_rejected();
    test_exclusive_addr_use();
    test_pending_accept_cap();
    test_handshake_timeout();
    test_reliable_out_buf_cap();
    test_invalid_frame_length_disconnect();
    std::cout << "local loopback transport tests passed\n";
    return 0;
}
