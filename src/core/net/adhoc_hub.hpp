#pragma once

#include "platform/pal.hpp"

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

enum class HubMode : uint8_t {
    LocalLan = 0,
    OnlineHub = 1,
};

enum class HubConnState : uint8_t {
    Disconnected = 0,
    Connecting = 1,
    Connected = 2,
};

struct HubRoomInfo {
    uint32_t room_id = 0u;
    char disc_id[16]{};
    char game_title[48]{};
    char host_nick[24]{};
    uint8_t players = 0u;
    uint8_t max_players = 4u;
    uint8_t mode = 1u;  // 0 = Local LAN, 1 = Online Hub
    bool allow_cheats = false;
    uint32_t lan_ip_be = 0u;
    uint64_t last_seen_us = 0u;
};

struct HubSocialEntry {
    char username[24]{};
    uint8_t status = 0u;  // 0=Offline, 1=Online, 2=InGame, 3=IncomingFriendReq
    char playing[32]{};
};

struct HubChatMessage {
    uint8_t channel_type = 0u;  // 0=Global, 1=Room, 2=DM
    char sender[24]{};
    char text[120]{};
};

struct HubPeerInfo {
    uint8_t mac[6]{};
    char nickname[24]{};
    uint32_t lan_ip_be = 0u;
};

struct AdhocPacket {
    static constexpr size_t kMaxPayload = 1400u;

    uint32_t room_id = 0u;
    uint8_t src_mac[6]{};
    uint8_t dst_mac[6]{};
    uint16_t sport = 0u;
    uint16_t dport = 0u;
    uint16_t len = 0u;
    uint8_t data[kMaxPayload]{};
};

/// Clean-room zero-heap P5NH v1 Online Hub & Local LAN Ad-Hoc client.
/// Trivially destructible so it can live directly in PS5 BSS without global destructors.
class AdhocHubClient {
public:
    static constexpr uint32_t kMagic = 0x484E3550u;  // "P5NH" LE
    static constexpr uint8_t kVersion = 1u;
    static constexpr uint16_t kDefaultHubPort = 27312u;
    static constexpr uint16_t kPublicHubPort = 46999u;
    static constexpr const char* kPublicHubIp = "147.185.221.218";
    static constexpr uint16_t kLanDiscoveryPort = 27313u;
    static constexpr size_t kMaxRooms = 16u;
    static constexpr size_t kMaxPeers = 8u;
    static constexpr size_t kRxPacketCap = 32u;

    void init(const char* nickname, const char* default_hub_ip = "147.185.221.218:46999") noexcept;
    void shutdown() noexcept;

    void set_mode(HubMode mode) noexcept;
    [[nodiscard]] HubMode mode() const noexcept { return mode_; }

    void set_identity(const char* nickname, const char* disc_id, const char* game_title) noexcept;
    void set_local_mac(const uint8_t mac[6]) noexcept;
    void derive_mac_from_ip(const char* ip_str, const char* fallback_nick) noexcept;

    bool set_hub_endpoint(const char* ip_str, uint16_t port = kDefaultHubPort, bool persist = true) noexcept;
    void load_saved_endpoint() noexcept;

    void load_saved_account() noexcept;
    bool auth_register(const char* username, const char* password, const char* display_name = nullptr) noexcept;
    bool auth_login(const char* username, const char* password) noexcept;
    void auth_logout() noexcept;

    /// Drive non-blocking connect, keepalive, room discovery, and TCP/UDP packet draining.
    void poll_tick(uint64_t now_us) noexcept;

    void request_room_list(const char* disc_id_filter = nullptr) noexcept;
    void host_or_join_room(const char* disc_id,
                           const char* game_title,
                           uint32_t room_id = 0u,
                           uint8_t max_players = 4u,
                           bool allow_cheats = false) noexcept;
    void leave_room() noexcept;

    void request_social_sync() noexcept;
    bool send_chat(uint8_t channel_type, const char* target, const char* text) noexcept;
    bool send_friend_action(uint8_t action, const char* username) noexcept;

    bool send_adhoc_packet(const uint8_t dst_mac[6],
                           uint16_t sport,
                           uint16_t dport,
                           const uint8_t* data,
                           size_t len) noexcept;
    [[nodiscard]] bool pop_adhoc_packet(AdhocPacket& out_pkt) noexcept;
    [[nodiscard]] size_t queued_rx_packets() const noexcept;

    [[nodiscard]] HubConnState conn_state() const noexcept { return conn_state_; }
    [[nodiscard]] bool is_connected() const noexcept { return conn_state_ == HubConnState::Connected; }
    [[nodiscard]] uint32_t online_players() const noexcept { return online_players_; }
    [[nodiscard]] uint32_t active_hub_rooms() const noexcept { return active_hub_rooms_; }
    [[nodiscard]] uint32_t current_room_id() const noexcept { return current_room_id_; }
    [[nodiscard]] const char* current_room_disc_id() const noexcept { return current_room_disc_; }
    [[nodiscard]] const char* current_room_title() const noexcept { return current_room_title_; }
    [[nodiscard]] bool current_room_allows_cheats() const noexcept { return current_room_allows_cheats_; }
    [[nodiscard]] size_t social_count() const noexcept { return social_count_; }
    [[nodiscard]] const HubSocialEntry* social_entries() const noexcept { return social_entries_; }
    [[nodiscard]] size_t chat_count() const noexcept { return chat_count_; }
    [[nodiscard]] const HubChatMessage* chat_messages() const noexcept { return chat_messages_; }
    [[nodiscard]] const char* link_code() const noexcept { return link_code_; }
    [[nodiscard]] bool account_signed_in() const noexcept { return account_signed_in_; }
    [[nodiscard]] uint8_t account_role() const noexcept { return account_role_; }
    [[nodiscard]] uint16_t account_rooms_hosted() const noexcept { return account_rooms_hosted_; }
    [[nodiscard]] uint16_t account_rooms_joined() const noexcept { return account_rooms_joined_; }
    [[nodiscard]] uint16_t account_friends_online() const noexcept { return account_friends_online_; }
    [[nodiscard]] const char* account_username() const noexcept { return account_username_; }
    [[nodiscard]] const char* account_display_name() const noexcept { return account_display_name_; }
    [[nodiscard]] const char* account_status_msg() const noexcept { return account_status_msg_; }
    [[nodiscard]] uint32_t account_event_seq() const noexcept { return account_event_seq_; }
    [[nodiscard]] bool account_last_error() const noexcept { return account_last_error_; }
    [[nodiscard]] const char* hub_host() const noexcept { return hub_host_; }
    [[nodiscard]] uint16_t hub_port() const noexcept { return hub_port_; }
    [[nodiscard]] bool using_udp_transport() const noexcept { return use_udp_transport_; }
    void set_udp_transport(bool enabled) noexcept { use_udp_transport_ = enabled; }
    [[nodiscard]] const uint8_t* local_mac() const noexcept { return local_mac_; }
    void format_local_mac(char* out, size_t cap) const noexcept;

    [[nodiscard]] size_t room_count() const noexcept { return room_count_; }
    [[nodiscard]] const HubRoomInfo* rooms() const noexcept { return rooms_; }
    [[nodiscard]] size_t peer_count() const noexcept { return peer_count_; }
    [[nodiscard]] const HubPeerInfo* peers() const noexcept { return peers_; }
    [[nodiscard]] uint32_t packets_sent() const noexcept { return packets_sent_; }
    [[nodiscard]] uint32_t packets_recv() const noexcept { return packets_recv_; }

private:
    void reset_connection(uint64_t now_us) noexcept;
    void ensure_udp_sockets() noexcept;
    void flush_tcp_tx() noexcept;
    void poll_tcp_rx(uint64_t now_us) noexcept;
    void poll_udp_rx(uint64_t now_us) noexcept;
    void poll_lan_rx(uint64_t now_us) noexcept;
    void send_lan_beacon() noexcept;
    bool queue_tcp_packet(uint8_t opcode, const uint8_t* payload, uint16_t payload_len) noexcept;
    void send_hello() noexcept;
    void send_auth_token() noexcept;
    void save_account_token() const noexcept;
    void clear_saved_account() noexcept;
    void handle_hub_packet(uint8_t opcode, const uint8_t* payload, uint16_t payload_len, uint64_t now_us) noexcept;
    void enqueue_rx_packet(const AdhocPacket& pkt) noexcept;

    bool initialized_ = false;
    HubMode mode_ = HubMode::OnlineHub;
    HubConnState conn_state_ = HubConnState::Disconnected;

    char hub_host_[32]{};
    uint32_t hub_ip_be_ = 0u;
    uint16_t hub_port_ = kPublicHubPort;
    bool use_udp_transport_ = true;

    uint8_t local_mac_[6]{0x02u, 0x50u, 0x55u, 0x13u, 0x60u, 0x01u};
    char nickname_[24]{};
    char disc_id_[16]{};
    char game_title_[48]{};
    char link_code_[12]{};

    bool account_signed_in_ = false;
    bool account_last_error_ = false;
    uint8_t account_role_ = 0u;
    uint16_t account_rooms_hosted_ = 0u;
    uint16_t account_rooms_joined_ = 0u;
    uint16_t account_friends_online_ = 0u;
    uint32_t account_event_seq_ = 0u;
    char account_username_[24]{};
    char account_display_name_[24]{};
    char account_token_[64]{};
    char account_status_msg_[48]{};

    uint32_t online_players_ = 0u;
    uint32_t active_hub_rooms_ = 0u;
    uint32_t current_room_id_ = 0u;
    char current_room_disc_[16]{};
    char current_room_title_[48]{};
    uint8_t current_max_players_ = 4u;
    bool current_room_allows_cheats_ = false;
    bool lan_hosting_ = false;

    static constexpr size_t kMaxSocialEntries = 16u;
    static constexpr size_t kMaxChatMessages = 8u;
    HubSocialEntry social_entries_[kMaxSocialEntries]{};
    size_t social_count_ = 0u;
    HubChatMessage chat_messages_[kMaxChatMessages]{};
    size_t chat_count_ = 0u;

    uint32_t seq_ = 1u;
    uint32_t packets_sent_ = 0u;
    uint32_t packets_recv_ = 0u;

    uint64_t next_reconnect_us_ = 0u;
    uint64_t connect_started_us_ = 0u;
    uint64_t last_hello_us_ = 0u;
    uint64_t last_list_req_us_ = 0u;
    uint64_t last_rx_us_ = 0u;
    uint64_t last_lan_beacon_us_ = 0u;

    platform::NetSocket tcp_sock_{};
    platform::NetSocket udp_sock_{};
    platform::NetSocket lan_sock_{};

    static constexpr size_t kTcpBufCap = 8192u;
    uint8_t tcp_tx_buf_[kTcpBufCap]{};
    size_t tcp_tx_len_ = 0u;
    uint8_t tcp_rx_buf_[kTcpBufCap]{};
    size_t tcp_rx_len_ = 0u;

    HubRoomInfo rooms_[kMaxRooms]{};
    size_t room_count_ = 0u;
    HubPeerInfo peers_[kMaxPeers]{};
    size_t peer_count_ = 0u;

    AdhocPacket rx_queue_[kRxPacketCap]{};
    uint32_t rx_head_ = 0u;
    uint32_t rx_tail_ = 0u;
};

}  // namespace p5psp::core
