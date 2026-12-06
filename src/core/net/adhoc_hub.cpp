#include "core/net/adhoc_hub.hpp"

#include <cstdio>
#include <cstring>

namespace p5psp::core {

namespace {

constexpr uint8_t kOpHello = 0x01u;
constexpr uint8_t kOpHelloAck = 0x02u;
constexpr uint8_t kOpListRooms = 0x03u;
constexpr uint8_t kOpRoomList = 0x04u;
constexpr uint8_t kOpJoinOrHost = 0x05u;
constexpr uint8_t kOpRoomJoined = 0x06u;
constexpr uint8_t kOpLeaveRoom = 0x07u;
constexpr uint8_t kOpAdhocData = 0x10u;
constexpr uint8_t kOpLanBeacon = 0x20u;
constexpr uint8_t kOpAuthRegister = 0x30u;
constexpr uint8_t kOpAuthLogin = 0x31u;
constexpr uint8_t kOpAuthToken = 0x32u;
constexpr uint8_t kOpAuthLogout = 0x33u;
constexpr uint8_t kOpAuthResult = 0x34u;
constexpr uint8_t kOpChatSend = 0x35u;
constexpr uint8_t kOpChatMsg = 0x36u;
constexpr uint8_t kOpSocialSync = 0x37u;
constexpr uint8_t kOpSocialState = 0x38u;
constexpr uint8_t kOpFriendAction = 0x39u;
constexpr size_t kHeaderSize = 16u;

void copy_cstr(char* dst, size_t cap, const char* src) noexcept {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0u;
    while (i + 1u < cap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

void write_u16_le(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

void write_u32_le(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

[[nodiscard]] uint16_t read_u16_le(const uint8_t* src) noexcept {
    return static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8u);
}

[[nodiscard]] uint32_t read_u32_le(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) |
           (static_cast<uint32_t>(src[3]) << 24u);
}

void write_padded_str(uint8_t* dst, size_t len, const char* src) noexcept {
    std::memset(dst, 0, len);
    if (!src) return;
    for (size_t i = 0u; i < len && src[i] != '\0'; ++i) {
        dst[i] = static_cast<uint8_t>(src[i]);
    }
}

void read_padded_str(char* dst, size_t dst_cap, const uint8_t* src, size_t src_len) noexcept {
    if (!dst || dst_cap == 0u) return;
    size_t i = 0u;
    while (i + 1u < dst_cap && i < src_len && src[i] != 0u) {
        const uint8_t ch = src[i];
        dst[i] = (ch >= 32u && ch <= 126u) ? static_cast<char>(ch) : ' ';
        ++i;
    }
    dst[i] = '\0';
}

void build_hub_host_path(char* out, size_t cap) noexcept {
    std::snprintf(out, cap, "%s/hub_host.txt", platform::persistent_root_dir());
}

void build_account_path(char* out, size_t cap) noexcept {
    std::snprintf(out, cap, "%s/p5psp_account.txt", platform::persistent_root_dir());
}

}  // namespace

void AdhocHubClient::init(const char* nickname, const char* default_hub_ip) noexcept {
    if (initialized_) return;
    initialized_ = true;
    (void)platform::net_init();

    copy_cstr(nickname_, sizeof(nickname_), (nickname && nickname[0] != '\0') ? nickname : "PLAYER_PS5");
    const char* def_ep = (default_hub_ip && default_hub_ip[0] != '\0') ? default_hub_ip : "147.185.221.218:46999";
    const uint16_t def_port = std::strchr(def_ep, ':') ? kPublicHubPort : kDefaultHubPort;
    (void)set_hub_endpoint(def_ep, def_port, false);
    load_saved_endpoint();
    load_saved_account();

    const platform::NetworkStatus net = platform::query_network_status();
    derive_mac_from_ip(net.ip_address, nickname_);
    ensure_udp_sockets();
}

void AdhocHubClient::shutdown() noexcept {
    if (current_room_id_ != 0u && conn_state_ == HubConnState::Connected) {
        leave_room();
        flush_tcp_tx();
    }
    platform::net_close(tcp_sock_);
    platform::net_close(udp_sock_);
    platform::net_close(lan_sock_);
    conn_state_ = HubConnState::Disconnected;
    current_room_id_ = 0u;
    lan_hosting_ = false;
    room_count_ = 0u;
    peer_count_ = 0u;
    tcp_tx_len_ = 0u;
    tcp_rx_len_ = 0u;
    initialized_ = false;
}

void AdhocHubClient::set_mode(HubMode mode) noexcept {
    if (mode_ == mode) return;
    mode_ = mode;
    room_count_ = 0u;
    peer_count_ = 0u;
    current_room_id_ = 0u;
    lan_hosting_ = false;
    if (mode_ == HubMode::LocalLan) {
        platform::net_close(tcp_sock_);
        conn_state_ = HubConnState::Disconnected;
        tcp_tx_len_ = 0u;
        tcp_rx_len_ = 0u;
        ensure_udp_sockets();
    } else {
        next_reconnect_us_ = 0u;
    }
}

void AdhocHubClient::set_identity(const char* nickname, const char* disc_id, const char* game_title) noexcept {
    bool changed = false;
    if (nickname && nickname[0] != '\0' && std::strncmp(nickname_, nickname, sizeof(nickname_)) != 0) {
        copy_cstr(nickname_, sizeof(nickname_), nickname);
        changed = true;
    }
    if (disc_id && std::strncmp(disc_id_, disc_id, sizeof(disc_id_)) != 0) {
        copy_cstr(disc_id_, sizeof(disc_id_), disc_id);
        changed = true;
    }
    if (game_title && std::strncmp(game_title_, game_title, sizeof(game_title_)) != 0) {
        copy_cstr(game_title_, sizeof(game_title_), game_title);
        changed = true;
    }
    if (changed && conn_state_ == HubConnState::Connected) {
        send_hello();
    }
}

void AdhocHubClient::set_local_mac(const uint8_t mac[6]) noexcept {
    if (!mac) return;
    std::memcpy(local_mac_, mac, 6u);
}

void AdhocHubClient::derive_mac_from_ip(const char* ip_str, const char* fallback_nick) noexcept {
    uint32_t ip_be = 0u;
    local_mac_[0] = 0x02u;  // Locally administered unicast
    local_mac_[1] = 0x50u;  // 'P'
    local_mac_[2] = 0x55u;  // '5'
    if (ip_str && platform::net_parse_ipv4(ip_str, ip_be)) {
        uint8_t b[4]{};
        std::memcpy(b, &ip_be, 4u);
        local_mac_[3] = b[1];
        local_mac_[4] = b[2];
        local_mac_[5] = b[3];
        return;
    }
    uint32_t h = 2166136261u;
    const char* s = (fallback_nick && fallback_nick[0] != '\0') ? fallback_nick : "P5PSP";
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        h ^= static_cast<uint8_t>(s[i]);
        h *= 16777619u;
    }
    local_mac_[3] = static_cast<uint8_t>((h >> 16u) & 0xFFu);
    local_mac_[4] = static_cast<uint8_t>((h >> 8u) & 0xFFu);
    local_mac_[5] = static_cast<uint8_t>(h & 0xFFu);
}

void AdhocHubClient::format_local_mac(char* out, size_t cap) const noexcept {
    if (!out || cap == 0u) return;
    std::snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X:%02X",
                  static_cast<unsigned>(local_mac_[0]),
                  static_cast<unsigned>(local_mac_[1]),
                  static_cast<unsigned>(local_mac_[2]),
                  static_cast<unsigned>(local_mac_[3]),
                  static_cast<unsigned>(local_mac_[4]),
                  static_cast<unsigned>(local_mac_[5]));
}

bool AdhocHubClient::set_hub_endpoint(const char* ip_str, uint16_t port, bool persist) noexcept {
    if (!ip_str || ip_str[0] == '\0') return false;
    char host_only[32]{};
    uint16_t parsed_port = (port != 0u) ? port : kDefaultHubPort;
    const char* colon = std::strchr(ip_str, ':');
    if (colon) {
        const size_t hlen = static_cast<size_t>(colon - ip_str);
        const size_t copy_n = hlen < (sizeof(host_only) - 1u) ? hlen : (sizeof(host_only) - 1u);
        std::memcpy(host_only, ip_str, copy_n);
        host_only[copy_n] = '\0';
        uint32_t pval = 0u;
        for (const char* p = colon + 1; *p >= '0' && *p <= '9'; ++p) {
            pval = pval * 10u + static_cast<uint32_t>(*p - '0');
        }
        if (pval >= 1u && pval <= 65535u) {
            parsed_port = static_cast<uint16_t>(pval);
        }
    } else {
        copy_cstr(host_only, sizeof(host_only), ip_str);
    }

    uint32_t ip_be = 0u;
    if (!platform::net_parse_ipv4(host_only, ip_be)) {
        return false;
    }

    copy_cstr(hub_host_, sizeof(hub_host_), host_only);
    hub_ip_be_ = ip_be;
    hub_port_ = parsed_port;
    use_udp_transport_ = (parsed_port == kPublicHubPort);

    if (persist) {
        char path[256];
        build_hub_host_path(path, sizeof(path));
        char line[64];
        const int n = std::snprintf(line, sizeof(line), "%s:%u\n", hub_host_, static_cast<unsigned>(hub_port_));
        if (n > 0) {
            (void)platform::write_file_atomic(path, reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n));
        }
    }

    // Reconnect cleanly to the new server
    platform::net_close(tcp_sock_);
    conn_state_ = HubConnState::Disconnected;
    tcp_tx_len_ = 0u;
    tcp_rx_len_ = 0u;
    current_room_id_ = 0u;
    room_count_ = 0u;
    peer_count_ = 0u;
    link_code_[0] = '\0';
    next_reconnect_us_ = 0u;
    return true;
}

void AdhocHubClient::load_saved_endpoint() noexcept {
    char path[256];
    build_hub_host_path(path, sizeof(path));
    uint8_t buf[64]{};
    const size_t n = platform::read_file_bytes(path, buf, sizeof(buf) - 1u, nullptr);
    if (n == 0u) return;
    buf[n] = 0u;
    for (size_t i = 0u; i < n; ++i) {
        if (buf[i] == '\r' || buf[i] == '\n') {
            buf[i] = 0u;
            break;
        }
    }
    const char* saved = reinterpret_cast<const char*>(buf);
    if (std::strncmp(saved, "192.168.12.157", 14u) == 0) {
        (void)set_hub_endpoint(kPublicHubIp, kPublicHubPort, true);
        return;
    }
    (void)set_hub_endpoint(saved, kDefaultHubPort, false);
}

void AdhocHubClient::load_saved_account() noexcept {
    account_signed_in_ = false;
    account_token_[0] = '\0';
    account_username_[0] = '\0';
    account_display_name_[0] = '\0';
    char path[256];
    build_account_path(path, sizeof(path));
    uint8_t buf[128]{};
    const size_t n = platform::read_file_bytes(path, buf, sizeof(buf) - 1u, nullptr);
    if (n == 0u) return;
    buf[n] = 0u;
    for (size_t i = 0u; i < n; ++i) {
        if (buf[i] == '\r' || buf[i] == '\n') {
            buf[i] = 0u;
            break;
        }
    }
    copy_cstr(account_token_, sizeof(account_token_), reinterpret_cast<const char*>(buf));
}

void AdhocHubClient::save_account_token() const noexcept {
    if (account_token_[0] == '\0') return;
    char path[256];
    build_account_path(path, sizeof(path));
    char line[80];
    const int n = std::snprintf(line, sizeof(line), "%s\n", account_token_);
    if (n > 0) {
        (void)platform::write_file_atomic(path, reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n));
    }
}

void AdhocHubClient::clear_saved_account() noexcept {
    account_signed_in_ = false;
    account_role_ = 0u;
    account_rooms_hosted_ = 0u;
    account_rooms_joined_ = 0u;
    account_friends_online_ = 0u;
    account_username_[0] = '\0';
    account_display_name_[0] = '\0';
    account_token_[0] = '\0';
    char path[256];
    build_account_path(path, sizeof(path));
    (void)platform::delete_file(path);
}

void AdhocHubClient::send_auth_token() noexcept {
    if (conn_state_ != HubConnState::Connected || account_token_[0] == '\0') return;
    uint8_t payload[64]{};
    write_padded_str(payload, 64u, account_token_);
    (void)queue_tcp_packet(kOpAuthToken, payload, sizeof(payload));
}

bool AdhocHubClient::auth_register(const char* username, const char* password, const char* display_name) noexcept {
    if (conn_state_ != HubConnState::Connected || !username || !password || username[0] == '\0' || password[0] == '\0') {
        return false;
    }
    uint8_t payload[80]{};
    write_padded_str(payload + 0u, 24u, username);
    write_padded_str(payload + 24u, 32u, password);
    write_padded_str(payload + 56u, 24u, (display_name && display_name[0] != '\0') ? display_name : nickname_);
    return queue_tcp_packet(kOpAuthRegister, payload, sizeof(payload));
}

bool AdhocHubClient::auth_login(const char* username, const char* password) noexcept {
    if (conn_state_ != HubConnState::Connected || !username || !password || username[0] == '\0' || password[0] == '\0') {
        return false;
    }
    uint8_t payload[56]{};
    write_padded_str(payload + 0u, 24u, username);
    write_padded_str(payload + 24u, 32u, password);
    return queue_tcp_packet(kOpAuthLogin, payload, sizeof(payload));
}

void AdhocHubClient::auth_logout() noexcept {
    if (conn_state_ == HubConnState::Connected) {
        (void)queue_tcp_packet(kOpAuthLogout, nullptr, 0u);
    }
    clear_saved_account();
    copy_cstr(account_status_msg_, sizeof(account_status_msg_), "Signed out");
    account_last_error_ = false;
    ++account_event_seq_;
}

void AdhocHubClient::ensure_udp_sockets() noexcept {
    if (!udp_sock_.valid()) {
        udp_sock_ = platform::net_udp_open_nb(0u, false);
    }
    if (!lan_sock_.valid()) {
        lan_sock_ = platform::net_udp_open_nb(kLanDiscoveryPort, true);
    }
}

void AdhocHubClient::reset_connection(uint64_t now_us) noexcept {
    platform::net_close(tcp_sock_);
    conn_state_ = HubConnState::Disconnected;
    tcp_tx_len_ = 0u;
    tcp_rx_len_ = 0u;
    current_room_id_ = 0u;
    peer_count_ = 0u;
    online_players_ = 0u;
    active_hub_rooms_ = 0u;
    next_reconnect_us_ = now_us + 4000000ULL;  // retry every 4s
}

bool AdhocHubClient::queue_tcp_packet(uint8_t opcode, const uint8_t* payload, uint16_t payload_len) noexcept {
    const size_t total = kHeaderSize + payload_len;
    if (use_udp_transport_) {
        if (total > (kHeaderSize + 22u + AdhocPacket::kMaxPayload) || hub_ip_be_ == 0u) return false;
        ensure_udp_sockets();
        if (!udp_sock_.valid()) return false;
        uint8_t pkt[kHeaderSize + 22u + AdhocPacket::kMaxPayload];
        write_u32_le(pkt + 0u, kMagic);
        pkt[4] = kVersion;
        pkt[5] = opcode;
        write_u16_le(pkt + 6u, payload_len);
        write_u32_le(pkt + 8u, seq_++);
        write_u32_le(pkt + 12u, 0u);
        if (payload && payload_len > 0u) {
            std::memcpy(pkt + kHeaderSize, payload, payload_len);
        }
        return platform::net_udp_send_to(udp_sock_, hub_ip_be_, hub_port_, pkt, total) == platform::NetIoResult::Ok;
    }
    if (tcp_tx_len_ + total > kTcpBufCap) return false;
    uint8_t* dst = tcp_tx_buf_ + tcp_tx_len_;
    write_u32_le(dst + 0u, kMagic);
    dst[4] = kVersion;
    dst[5] = opcode;
    write_u16_le(dst + 6u, payload_len);
    write_u32_le(dst + 8u, seq_++);
    write_u32_le(dst + 12u, 0u);
    if (payload && payload_len > 0u) {
        std::memcpy(dst + kHeaderSize, payload, payload_len);
    }
    tcp_tx_len_ += total;
    return true;
}

void AdhocHubClient::send_hello() noexcept {
    uint8_t payload[95]{};
    std::memcpy(payload + 0u, local_mac_, 6u);
    write_padded_str(payload + 6u, 24u, nickname_);
    write_padded_str(payload + 30u, 16u, disc_id_);
    write_padded_str(payload + 46u, 48u, game_title_);
    payload[94] = 0u;
    (void)queue_tcp_packet(kOpHello, payload, sizeof(payload));
}

void AdhocHubClient::request_room_list(const char* disc_id_filter) noexcept {
    if (mode_ == HubMode::LocalLan) {
        send_lan_beacon();
        return;
    }
    if (conn_state_ != HubConnState::Connected) return;
    uint8_t payload[16]{};
    if (disc_id_filter && disc_id_filter[0] != '\0') {
        write_padded_str(payload, 16u, disc_id_filter);
    }
    (void)queue_tcp_packet(kOpListRooms, payload, sizeof(payload));
}

void AdhocHubClient::host_or_join_room(const char* disc_id,
                                       const char* game_title,
                                       uint32_t room_id,
                                       uint8_t max_players,
                                       bool allow_cheats) noexcept {
    const char* did = (disc_id && disc_id[0] != '\0') ? disc_id : "PSP";
    const char* gtitle = (game_title && game_title[0] != '\0') ? game_title : did;
    copy_cstr(current_room_disc_, sizeof(current_room_disc_), did);
    copy_cstr(current_room_title_, sizeof(current_room_title_), gtitle);
    current_max_players_ = (max_players >= 2u && max_players <= 8u) ? max_players : 4u;
    current_room_allows_cheats_ = allow_cheats;

    if (mode_ == HubMode::LocalLan) {
        lan_hosting_ = true;
        current_room_id_ = (room_id != 0u) ? room_id : 1u;
        send_lan_beacon();
        return;
    }

    if (conn_state_ != HubConnState::Connected) return;
    uint8_t payload[69]{};
    write_padded_str(payload + 0u, 16u, did);
    write_padded_str(payload + 16u, 48u, gtitle);
    write_u32_le(payload + 64u, room_id);
    payload[68] = static_cast<uint8_t>((current_max_players_ & 0x7Fu) | (allow_cheats ? 0x80u : 0x00u));
    (void)queue_tcp_packet(kOpJoinOrHost, payload, sizeof(payload));
}

void AdhocHubClient::request_social_sync() noexcept {
    if (conn_state_ != HubConnState::Connected) return;
    (void)queue_tcp_packet(kOpSocialSync, nullptr, 0u);
}

bool AdhocHubClient::send_chat(uint8_t channel_type, const char* target, const char* text) noexcept {
    if (conn_state_ != HubConnState::Connected || !text || text[0] == '\0') return false;
    uint8_t payload[145]{};
    payload[0] = channel_type;
    write_padded_str(payload + 1u, 24u, target ? target : "");
    write_padded_str(payload + 25u, 120u, text);
    return queue_tcp_packet(kOpChatSend, payload, sizeof(payload));
}

bool AdhocHubClient::send_friend_action(uint8_t action, const char* username) noexcept {
    if (conn_state_ != HubConnState::Connected || !username || username[0] == '\0') return false;
    uint8_t payload[25]{};
    payload[0] = action;
    write_padded_str(payload + 1u, 24u, username);
    return queue_tcp_packet(kOpFriendAction, payload, sizeof(payload));
}

void AdhocHubClient::leave_room() noexcept {
    if (mode_ == HubMode::LocalLan) {
        lan_hosting_ = false;
        current_room_id_ = 0u;
        peer_count_ = 0u;
        return;
    }
    if (current_room_id_ == 0u) return;
    uint8_t payload[4]{};
    write_u32_le(payload, current_room_id_);
    if (conn_state_ == HubConnState::Connected) {
        (void)queue_tcp_packet(kOpLeaveRoom, payload, sizeof(payload));
    }
    current_room_id_ = 0u;
    peer_count_ = 0u;
}

bool AdhocHubClient::send_adhoc_packet(const uint8_t dst_mac[6],
                                       uint16_t sport,
                                       uint16_t dport,
                                       const uint8_t* data,
                                       size_t len) noexcept {
    if (!initialized_ || !data || len == 0u || len > AdhocPacket::kMaxPayload) return false;
    if (current_room_id_ == 0u) return false;

    uint8_t packet[kHeaderSize + 22u + AdhocPacket::kMaxPayload];
    const uint16_t payload_len = static_cast<uint16_t>(22u + len);
    write_u32_le(packet + 0u, kMagic);
    packet[4] = kVersion;
    packet[5] = kOpAdhocData;
    write_u16_le(packet + 6u, payload_len);
    write_u32_le(packet + 8u, seq_++);
    write_u32_le(packet + 12u, 0u);

    uint8_t* p = packet + kHeaderSize;
    write_u32_le(p + 0u, current_room_id_);
    std::memcpy(p + 4u, local_mac_, 6u);
    if (dst_mac) {
        std::memcpy(p + 10u, dst_mac, 6u);
    } else {
        std::memset(p + 10u, 0xFF, 6u);
    }
    write_u16_le(p + 16u, sport);
    write_u16_le(p + 18u, dport);
    write_u16_le(p + 20u, static_cast<uint16_t>(len));
    std::memcpy(p + 22u, data, len);

    const size_t total = kHeaderSize + payload_len;

    if (mode_ == HubMode::LocalLan) {
        ensure_udp_sockets();
        if (!lan_sock_.valid()) return false;
        const uint32_t bcast = 0xFFFFFFFFu;
        const auto res = platform::net_udp_send_to(lan_sock_, bcast, kLanDiscoveryPort, packet, total);
        if (res == platform::NetIoResult::Ok) {
            ++packets_sent_;
            return true;
        }
        return false;
    }

    // Online Hub: prefer low-latency UDP relay (with automatic TCP fallback if UDP socket unavailable)
    ensure_udp_sockets();
    if (udp_sock_.valid() && hub_ip_be_ != 0u) {
        if (platform::net_udp_send_to(udp_sock_, hub_ip_be_, hub_port_, packet, total) == platform::NetIoResult::Ok) {
            ++packets_sent_;
            return true;
        }
    }
    if (conn_state_ == HubConnState::Connected && queue_tcp_packet(kOpAdhocData, p, payload_len)) {
        flush_tcp_tx();
        ++packets_sent_;
        return true;
    }
    return false;
}

void AdhocHubClient::enqueue_rx_packet(const AdhocPacket& pkt) noexcept {
    const uint32_t next_tail = (rx_tail_ + 1u) % static_cast<uint32_t>(kRxPacketCap);
    if (next_tail == rx_head_) {
        // Drop oldest packet on overflow to keep latency fresh
        rx_head_ = (rx_head_ + 1u) % static_cast<uint32_t>(kRxPacketCap);
    }
    rx_queue_[rx_tail_] = pkt;
    rx_tail_ = next_tail;
    ++packets_recv_;
}

bool AdhocHubClient::pop_adhoc_packet(AdhocPacket& out_pkt) noexcept {
    if (rx_head_ == rx_tail_) return false;
    out_pkt = rx_queue_[rx_head_];
    rx_head_ = (rx_head_ + 1u) % static_cast<uint32_t>(kRxPacketCap);
    return true;
}

size_t AdhocHubClient::queued_rx_packets() const noexcept {
    return (rx_tail_ + static_cast<uint32_t>(kRxPacketCap) - rx_head_) % static_cast<uint32_t>(kRxPacketCap);
}

void AdhocHubClient::flush_tcp_tx() noexcept {
    if (!tcp_sock_.valid() || tcp_tx_len_ == 0u) return;
    size_t sent = 0u;
    const auto rc = platform::net_tcp_send(tcp_sock_, tcp_tx_buf_, tcp_tx_len_, sent);
    if (rc == platform::NetIoResult::Ok && sent > 0u) {
        if (sent < tcp_tx_len_) {
            std::memmove(tcp_tx_buf_, tcp_tx_buf_ + sent, tcp_tx_len_ - sent);
        }
        tcp_tx_len_ -= sent;
    }
}

void AdhocHubClient::handle_hub_packet(uint8_t opcode,
                                       const uint8_t* payload,
                                       uint16_t payload_len,
                                       uint64_t now_us) noexcept {
    if (opcode == kOpHelloAck && payload_len >= 20u) {
        conn_state_ = HubConnState::Connected;
        last_rx_us_ = now_us;
        online_players_ = read_u32_le(payload + 0u);
        active_hub_rooms_ = read_u32_le(payload + 4u);
        read_padded_str(link_code_, sizeof(link_code_), payload + 12u, 8u);
        if (account_token_[0] != '\0' && !account_signed_in_) {
            send_auth_token();
        }
        // Immediately request live room list after HELLO_ACK
        request_room_list(nullptr);
        last_list_req_us_ = now_us;
        return;
    }

    if (opcode == kOpAuthResult && payload_len >= 168u) {
        const uint8_t st = payload[0];
        const uint8_t role = payload[1];
        const uint16_t hosted = read_u16_le(payload + 2u);
        const uint16_t joined = read_u16_le(payload + 4u);
        const uint16_t friends_on = read_u16_le(payload + 6u);
        char uname[24]{};
        char dname[24]{};
        char tok[64]{};
        char msg[48]{};
        read_padded_str(uname, sizeof(uname), payload + 8u, 24u);
        read_padded_str(dname, sizeof(dname), payload + 32u, 24u);
        read_padded_str(tok, sizeof(tok), payload + 56u, 64u);
        read_padded_str(msg, sizeof(msg), payload + 120u, 48u);

        copy_cstr(account_status_msg_, sizeof(account_status_msg_), msg);
        if (st == 1u) {
            account_signed_in_ = true;
            account_last_error_ = false;
            account_role_ = role;
            account_rooms_hosted_ = hosted;
            account_rooms_joined_ = joined;
            account_friends_online_ = friends_on;
            copy_cstr(account_username_, sizeof(account_username_), uname);
            copy_cstr(account_display_name_, sizeof(account_display_name_), dname[0] ? dname : uname);
            if (tok[0] != '\0') {
                copy_cstr(account_token_, sizeof(account_token_), tok);
                save_account_token();
            }
            if (account_display_name_[0] != '\0') {
                copy_cstr(nickname_, sizeof(nickname_), account_display_name_);
            }
        } else if (st == 0u) {
            account_last_error_ = false;
            clear_saved_account();
        } else {
            account_last_error_ = true;
        }
        ++account_event_seq_;
        return;
    }

    if (opcode == kOpRoomList && payload_len >= 2u) {
        const uint16_t count = read_u16_le(payload);
        size_t out_n = 0u;
        size_t off = 2u;
        for (uint16_t i = 0u; i < count && out_n < kMaxRooms && off + 96u <= payload_len; ++i) {
            HubRoomInfo& r = rooms_[out_n++];
            r = HubRoomInfo{};
            r.room_id = read_u32_le(payload + off + 0u);
            read_padded_str(r.disc_id, sizeof(r.disc_id), payload + off + 4u, 16u);
            read_padded_str(r.game_title, sizeof(r.game_title), payload + off + 20u, 48u);
            read_padded_str(r.host_nick, sizeof(r.host_nick), payload + off + 68u, 24u);
            r.players = payload[off + 92u];
            r.max_players = payload[off + 93u];
            r.mode = payload[off + 94u];
            r.allow_cheats = (payload[off + 95u] & 1u) != 0u;
            r.last_seen_us = now_us;
            off += 96u;
        }
        room_count_ = out_n;
        active_hub_rooms_ = static_cast<uint32_t>(out_n);
        return;
    }

    if (opcode == kOpSocialState && payload_len >= 2u) {
        size_t out_n = 0u;
        size_t off = 2u;
        while (out_n < kMaxSocialEntries && off + 57u <= payload_len) {
            HubSocialEntry& e = social_entries_[out_n++];
            e = HubSocialEntry{};
            read_padded_str(e.username, sizeof(e.username), payload + off, 24u);
            e.status = payload[off + 24u];
            read_padded_str(e.playing, sizeof(e.playing), payload + off + 25u, 32u);
            off += 57u;
        }
        social_count_ = out_n;
        return;
    }

    if (opcode == kOpChatMsg && payload_len >= 145u) {
        HubChatMessage m{};
        m.channel_type = payload[0];
        read_padded_str(m.sender, sizeof(m.sender), payload + 1u, 24u);
        read_padded_str(m.text, sizeof(m.text), payload + 25u, 120u);
        if (chat_count_ < kMaxChatMessages) {
            chat_messages_[chat_count_++] = m;
        } else {
            for (size_t i = 1u; i < kMaxChatMessages; ++i) {
                chat_messages_[i - 1u] = chat_messages_[i];
            }
            chat_messages_[kMaxChatMessages - 1u] = m;
        }
        return;
    }

    if (opcode == kOpRoomJoined && payload_len >= 5u) {
        current_room_id_ = read_u32_le(payload + 0u);
        const uint8_t pcount = payload[4];
        size_t out_n = 0u;
        size_t off = 5u;
        for (uint8_t i = 0u; i < pcount && out_n < kMaxPeers && off + 30u <= payload_len; ++i) {
            HubPeerInfo& peer = peers_[out_n++];
            peer = HubPeerInfo{};
            std::memcpy(peer.mac, payload + off, 6u);
            read_padded_str(peer.nickname, sizeof(peer.nickname), payload + off + 6u, 24u);
            off += 30u;
        }
        peer_count_ = out_n;
        // Register UDP endpoint with Hub immediately by sending a tiny 1-byte noop or waiting for data
        // and refresh rooms so UI shows updated player counts immediately.
        request_room_list(nullptr);
        return;
    }

    if (opcode == kOpAdhocData && payload_len >= 22u) {
        const uint16_t dlen = read_u16_le(payload + 20u);
        if (dlen == 0u || dlen > AdhocPacket::kMaxPayload || 22u + dlen > payload_len) return;
        // Ignore our own echoed frames
        if (std::memcmp(payload + 4u, local_mac_, 6u) == 0) return;

        AdhocPacket pkt{};
        pkt.room_id = read_u32_le(payload + 0u);
        std::memcpy(pkt.src_mac, payload + 4u, 6u);
        std::memcpy(pkt.dst_mac, payload + 10u, 6u);
        pkt.sport = read_u16_le(payload + 16u);
        pkt.dport = read_u16_le(payload + 18u);
        pkt.len = dlen;
        std::memcpy(pkt.data, payload + 22u, dlen);
        enqueue_rx_packet(pkt);
    }
}

void AdhocHubClient::poll_tcp_rx(uint64_t now_us) noexcept {
    if (!tcp_sock_.valid()) return;
    for (int iter = 0; iter < 8; ++iter) {
        if (tcp_rx_len_ >= kTcpBufCap) break;
        size_t got = 0u;
        const auto rc = platform::net_tcp_recv(tcp_sock_, tcp_rx_buf_ + tcp_rx_len_, kTcpBufCap - tcp_rx_len_, got);
        if (rc == platform::NetIoResult::Ok && got > 0u) {
            tcp_rx_len_ += got;
        } else if (rc == platform::NetIoResult::WouldBlock) {
            break;
        } else {
            reset_connection(now_us);
            return;
        }
    }

    while (tcp_rx_len_ >= kHeaderSize) {
        const uint32_t magic = read_u32_le(tcp_rx_buf_ + 0u);
        const uint8_t ver = tcp_rx_buf_[4];
        const uint8_t opcode = tcp_rx_buf_[5];
        const uint16_t plen = read_u16_le(tcp_rx_buf_ + 6u);
        if (magic != kMagic || ver != kVersion || kHeaderSize + plen > kTcpBufCap) {
            reset_connection(now_us);
            return;
        }
        const size_t total = kHeaderSize + plen;
        if (tcp_rx_len_ < total) break;

        handle_hub_packet(opcode, tcp_rx_buf_ + kHeaderSize, plen, now_us);
        if (total < tcp_rx_len_) {
            std::memmove(tcp_rx_buf_, tcp_rx_buf_ + total, tcp_rx_len_ - total);
        }
        tcp_rx_len_ -= total;
    }
}

void AdhocHubClient::poll_udp_rx(uint64_t now_us) noexcept {
    if (!udp_sock_.valid()) return;
    uint8_t buf[kHeaderSize + 22u + AdhocPacket::kMaxPayload];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = 0u;
        uint32_t src_ip = 0u;
        uint16_t src_port = 0u;
        const auto rc = platform::net_udp_recv_from(udp_sock_, buf, sizeof(buf), got, src_ip, src_port);
        if (rc != platform::NetIoResult::Ok) break;
        if (got < kHeaderSize) continue;
        const uint32_t magic = read_u32_le(buf + 0u);
        const uint8_t ver = buf[4];
        const uint8_t opcode = buf[5];
        const uint16_t plen = read_u16_le(buf + 6u);
        if (magic != kMagic || ver != kVersion || kHeaderSize + plen > got) continue;
        last_rx_us_ = now_us;
        handle_hub_packet(opcode, buf + kHeaderSize, plen, now_us);
    }
}

void AdhocHubClient::send_lan_beacon() noexcept {
    ensure_udp_sockets();
    if (!lan_sock_.valid() || !lan_hosting_) return;
    uint8_t packet[kHeaderSize + 98u]{};
    write_u32_le(packet + 0u, kMagic);
    packet[4] = kVersion;
    packet[5] = kOpLanBeacon;
    write_u16_le(packet + 6u, 98u);
    write_u32_le(packet + 8u, seq_++);
    write_u32_le(packet + 12u, 0u);

    uint8_t* p = packet + kHeaderSize;
    std::memcpy(p + 0u, local_mac_, 6u);
    write_padded_str(p + 6u, 24u, nickname_);
    write_padded_str(p + 30u, 16u, current_room_disc_[0] ? current_room_disc_ : disc_id_);
    write_padded_str(p + 46u, 48u, current_room_title_[0] ? current_room_title_ : game_title_);
    p[94] = static_cast<uint8_t>(peer_count_ + 1u);
    p[95] = current_max_players_;
    write_u16_le(p + 96u, kLanDiscoveryPort);

    (void)platform::net_udp_send_to(lan_sock_, 0xFFFFFFFFu, kLanDiscoveryPort, packet, sizeof(packet));
}

void AdhocHubClient::poll_lan_rx(uint64_t now_us) noexcept {
    if (!lan_sock_.valid()) return;
    uint8_t buf[kHeaderSize + 22u + AdhocPacket::kMaxPayload];
    for (int iter = 0; iter < 16; ++iter) {
        size_t got = 0u;
        uint32_t src_ip = 0u;
        uint16_t src_port = 0u;
        const auto rc = platform::net_udp_recv_from(lan_sock_, buf, sizeof(buf), got, src_ip, src_port);
        if (rc != platform::NetIoResult::Ok) break;
        if (got < kHeaderSize) continue;
        const uint32_t magic = read_u32_le(buf + 0u);
        const uint8_t ver = buf[4];
        const uint8_t opcode = buf[5];
        const uint16_t plen = read_u16_le(buf + 6u);
        if (magic != kMagic || ver != kVersion || kHeaderSize + plen > got) continue;

        if (opcode == kOpAdhocData) {
            handle_hub_packet(opcode, buf + kHeaderSize, plen, now_us);
            continue;
        }
        if (opcode == kOpLanBeacon && plen >= 98u && mode_ == HubMode::LocalLan) {
            const uint8_t* p = buf + kHeaderSize;
            if (std::memcmp(p + 0u, local_mac_, 6u) == 0) continue;

            char host_nick[24]{};
            char did[16]{};
            char title[48]{};
            read_padded_str(host_nick, sizeof(host_nick), p + 6u, 24u);
            read_padded_str(did, sizeof(did), p + 30u, 16u);
            read_padded_str(title, sizeof(title), p + 46u, 48u);

            // Upsert into discovered LAN room list
            size_t slot = room_count_;
            for (size_t i = 0u; i < room_count_; ++i) {
                if (rooms_[i].mode == 0u && rooms_[i].lan_ip_be == src_ip &&
                    std::strncmp(rooms_[i].disc_id, did, sizeof(did)) == 0) {
                    slot = i;
                    break;
                }
            }
            if (slot < kMaxRooms) {
                HubRoomInfo& r = rooms_[slot];
                r.room_id = static_cast<uint32_t>(slot + 1u);
                copy_cstr(r.disc_id, sizeof(r.disc_id), did);
                copy_cstr(r.game_title, sizeof(r.game_title), title);
                copy_cstr(r.host_nick, sizeof(r.host_nick), host_nick);
                r.players = p[94];
                r.max_players = p[95];
                r.mode = 0u;
                r.lan_ip_be = src_ip;
                r.last_seen_us = now_us;
                if (slot == room_count_) ++room_count_;
            }
        }
    }

    // Expire stale LAN rooms (>8s without beacon)
    if (mode_ == HubMode::LocalLan && room_count_ > 0u) {
        size_t write_idx = 0u;
        for (size_t i = 0u; i < room_count_; ++i) {
            if (rooms_[i].mode == 0u && (now_us - rooms_[i].last_seen_us) > 8000000ULL) continue;
            if (write_idx != i) rooms_[write_idx] = rooms_[i];
            ++write_idx;
        }
        room_count_ = write_idx;
    }
}

void AdhocHubClient::poll_tick(uint64_t now_us) noexcept {
    if (!initialized_) return;

    if (mode_ == HubMode::LocalLan) {
        ensure_udp_sockets();
        poll_lan_rx(now_us);
        if (lan_hosting_ && (now_us - last_lan_beacon_us_) >= 2000000ULL) {
            last_lan_beacon_us_ = now_us;
            send_lan_beacon();
        }
        return;
    }

    // Online Hub mode — UDP Full Hub Transport (Playit.gg Free UDP)
    if (use_udp_transport_) {
        ensure_udp_sockets();
        if (conn_state_ == HubConnState::Disconnected) {
            if (hub_ip_be_ != 0u && now_us >= next_reconnect_us_ && udp_sock_.valid()) {
                conn_state_ = HubConnState::Connecting;
                connect_started_us_ = now_us;
                last_hello_us_ = now_us;
                last_rx_us_ = now_us;
                send_hello();
            }
            return;
        }
        poll_udp_rx(now_us);
        if (conn_state_ == HubConnState::Connecting) {
            if ((now_us - last_hello_us_) >= 2500000ULL) {
                last_hello_us_ = now_us;
                send_hello();
            }
            if ((now_us - connect_started_us_) > 10000000ULL) {
                reset_connection(now_us);
            }
            return;
        }
        // Connected over UDP
        if (last_rx_us_ != 0u && (now_us - last_rx_us_) > 35000000ULL) {
            reset_connection(now_us);
            return;
        }
        if ((now_us - last_list_req_us_) >= 3000000ULL) {
            last_list_req_us_ = now_us;
            request_room_list(nullptr);
        }
        if ((now_us - last_hello_us_) >= 15000000ULL) {
            last_hello_us_ = now_us;
            send_hello();
        }
        return;
    }

    // Online Hub mode — TCP Control + UDP Relay (Direct LAN / Self-hosted)
    if (conn_state_ == HubConnState::Disconnected) {
        if (hub_ip_be_ != 0u && now_us >= next_reconnect_us_) {
            tcp_sock_ = platform::net_tcp_connect_nb(hub_ip_be_, hub_port_);
            if (tcp_sock_.valid()) {
                conn_state_ = HubConnState::Connecting;
                connect_started_us_ = now_us;
            } else {
                next_reconnect_us_ = now_us + 4000000ULL;
            }
        }
        return;
    }

    if (conn_state_ == HubConnState::Connecting) {
        const auto rc = platform::net_tcp_poll_connect(tcp_sock_, hub_ip_be_, hub_port_);
        if (rc == platform::NetIoResult::Ok) {
            conn_state_ = HubConnState::Connected;
            last_hello_us_ = now_us;
            last_list_req_us_ = now_us;
            send_hello();
            flush_tcp_tx();
        } else if (rc == platform::NetIoResult::Error || (now_us - connect_started_us_) > 3000000ULL) {
            reset_connection(now_us);
        }
        return;
    }

    // Connected
    flush_tcp_tx();
    poll_tcp_rx(now_us);
    if (conn_state_ != HubConnState::Connected) return;
    poll_udp_rx(now_us);

    if ((now_us - last_list_req_us_) >= 3000000ULL) {
        last_list_req_us_ = now_us;
        request_room_list(nullptr);
        flush_tcp_tx();
    }
    if ((now_us - last_hello_us_) >= 20000000ULL) {
        last_hello_us_ = now_us;
        send_hello();
        flush_tcp_tx();
    }
}

}  // namespace p5psp::core
