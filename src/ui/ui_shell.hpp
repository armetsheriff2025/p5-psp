#pragma once

#include <cstddef>
#include <cstdint>

#include "core/config/game_config.hpp"
#include "core/net/adhoc_hub.hpp"
#include "platform/pal.hpp"
#include "ui/ui_anim.hpp"
#include "ui/ui_canvas.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_sfx.hpp"

namespace p5psp::ui {

enum class ConsoleHub : uint8_t {
    Games       = 0u,
    Saves       = 1u,  // "Media"
    Library     = 2u,  // "Library" (5th dedicated top tab — full 4-column grid + filters)
    Multiplayer = 3u,  // "Network"
    System      = 4u,  // "Settings"
    Count       = 5u,
};

enum class LibraryFilter : uint8_t {
    All       = 0u,
    Recent    = 1u,
    Favorites = 2u,
    Retail    = 3u,
    Homebrew  = 4u,
    Count     = 5u,
};

struct ShellGameItem {
    char title[64]{};
    char disc_id[32]{};
    char path[256]{};
    char disc_version[16]{};
    char psp_system_ver[16]{};
    char region_tag[8]{};
    uint64_t file_size_bytes = 0u;
    uint32_t playtime_seconds = 0u;
    uint32_t launch_count = 0u;
    uint32_t last_played_seq = 0u;
    const uint32_t* icon_rgba = nullptr;
    uint32_t icon_w = 0u;
    uint32_t icon_h = 0u;
    bool has_icon = false;
    bool has_save = false;
    bool has_cfg = false;
    bool favorite = false;
    bool is_builtin = false;
};

struct ShellSaveItem {
    char folder[64]{};
    char disc_id[32]{};
    char savedata_title[64]{};
    char savedata_detail[128]{};
    uint64_t total_bytes = 0u;
    const uint32_t* icon_rgba = nullptr;
    uint32_t icon_w = 0u;
    uint32_t icon_h = 0u;
};

struct ShellScreenshotItem {
    char path[256]{};
    char disc_id[32]{};
    char label[64]{};
    const uint32_t* thumb_rgba = nullptr;
    uint32_t thumb_w = 0u;
    uint32_t thumb_h = 0u;
};

struct ShellSaveStateItem {
    bool occupied = false;
    uint8_t slot_index = 0u;  // 0..4 (Slot 1..5)
    char disc_id[32]{};
    char game_title[64]{};
    uint64_t vblank_count = 0u;
    uint64_t file_size_bytes = 0u;
    const uint32_t* thumb_rgba = nullptr;
    uint32_t thumb_w = 0u;
    uint32_t thumb_h = 0u;
};

struct ShellDiagnostics {
    bool memory_ready = false;
    bool mirror_ok = false;
    bool cpu_ok = false;
    bool fpu_vfpu_ok = false;
    bool loader_ok = false;
    bool hle_ge_ok = false;
    bool audio_ready = false;
    bool pad_connected = false;
    bool rdna2_active = false;
    bool frosted_blur_active = false;
    uint32_t worker_lanes = 1u;
    uint64_t bus_faults = 0u;
    uint32_t pad_buttons = 0u;
    uint8_t pad_lx = 128u;
    uint8_t pad_ly = 128u;
    uint8_t pad_rx = 128u;
    uint8_t pad_ry = 128u;
    uint8_t pad_l2 = 0u;
    uint8_t pad_r2 = 0u;
    uint8_t pad_battery_bars = 3u;
    bool pad_charging = false;
    bool net_connected = false;
    bool net_is_wifi = true;
    uint8_t net_signal_percent = 100u;
    char net_ip[24]{};
    // Live Launcher / UI performance telemetry
    uint32_t ui_gpu_bg_us = 0u;
    uint32_t ui_cpu_us = 0u;
    uint32_t ui_blit_us = 0u;
    float ui_fps = 60.0f;
    uint64_t ui_frame_count = 0u;
    uint32_t audio_queued_frames = 0u;
    // Last / Active PSP emulation session debug snapshot
    char last_game_title[64]{};
    char last_game_disc_id[32]{};
    float last_emu_fps = 0.0f;
    uint32_t last_emu_us = 0u;
    uint32_t last_blit_us = 0u;
    uint64_t last_ge_gpu_dispatches = 0u;
    uint32_t last_ge_gpu_us = 0u;
    uint32_t last_cycles_per_frame = 0u;
    uint32_t last_compiled_blocks = 0u;
    uint32_t last_unresolved_nids = 0u;
    uint64_t last_session_frames = 0u;
    uint8_t last_render_mode = 0u;
    uint8_t last_display_shader = 0u;
    char gpu_probe_summary[192]{};

    [[nodiscard]] bool self_test_passed() const noexcept {
        return memory_ready && mirror_ok && cpu_ok && fpu_vfpu_ok && loader_ok && hle_ge_ok && bus_faults == 0u;
    }
};

struct ShellSettings {
    uint8_t default_render_mode = 3u;       // 0=HD1.5X, 1=HD2X, 2=1XPAR, 3=HD4X (1080p RDNA2)
    uint8_t default_fullscreen_4x = 1u;     // 0=3X+HUD, 1=4X Fullscreen
    uint8_t default_right_stick_mode = 0u;  // 0..3
    uint8_t default_rumble_strength = 60u;  // 0/30/60/100
    uint8_t default_audio_filter = 1u;      // 0=Standard, 1=Cubic, 2=Cubic+Wide
    uint8_t default_display_shader = 0u;    // 0=Clean Bilinear, 1=Crisp, 2=PSP LCD Grid, 3=CRT
    uint8_t default_perf_hud_mode = 0u;     // 0=Off, 1=Compact FPS, 2=Full Telemetry
    uint8_t theme_preset = 0u;              // 0=AdaptiveArt, 1=ObsidianAmber, 2=Rdna2Cyan, 3=OledStealth
    bool frosted_glass = true;
    bool show_waves = true;
    bool sfx_enabled = true;
    bool hover_music_enabled = true;
    bool ui_haptics_enabled = true;
    bool fast_boot = false;
    char player_nickname[24]{'P','L','A','Y','E','R','_','P','S','5','\0'};

    void from_profile(const core::ShellProfileConfig& p) noexcept;
    void to_profile(core::ShellProfileConfig& out) const noexcept;
};

enum class ShellActionKind : uint8_t {
    None = 0u,
    LaunchGame,
    LaunchSaveState,
    DeleteSaveState,
    DeleteGame,
    RescanLibrary,
    ExportBackup,
    ImportBackup,
    DeleteScreenshot,
    ExportDebugReport,
    HubSetModeLan,
    HubSetModeOnline,
    HubHostRoom,
    HubJoinRoom,
    HubLeaveRoom,
    HubRefreshRooms,
    HubSetEndpoint,
    HubAuthLogin,
    HubAuthRegister,
    HubAuthLogout,
    HubSocialSync,
    HubSendChat,
    HubFriendAction,
};

struct ShellHubState {
    static constexpr size_t kMaxVisibleRooms = 8u;
    static constexpr size_t kMaxSocialEntries = 12u;
    static constexpr size_t kMaxChatMessages = 6u;
    bool connected = false;
    bool connecting = false;
    bool online_mode = true;
    uint32_t online_players = 0u;
    uint32_t active_room_id = 0u;
    uint8_t active_room_peers = 0u;
    bool active_room_allow_cheats = false;
    char active_room_disc[16]{};
    char active_room_title[48]{};
    char hub_host[32]{};
    uint16_t hub_port = 27312u;
    char local_mac[24]{};
    char discord_link_code[12]{};
    bool account_signed_in = false;
    uint16_t account_rooms_hosted = 0u;
    uint16_t account_rooms_joined = 0u;
    uint16_t account_friends_online = 0u;
    char account_username[24]{};
    char account_display_name[24]{};
    char account_status_msg[48]{};
    uint32_t packets_sent = 0u;
    uint32_t packets_recv = 0u;
    core::HubRoomInfo rooms[kMaxVisibleRooms]{};
    size_t room_count = 0u;
    core::HubSocialEntry social_entries[kMaxSocialEntries]{};
    size_t social_count = 0u;
    core::HubChatMessage chat_messages[kMaxChatMessages]{};
    size_t chat_count = 0u;
};

struct ShellStepResult {
    ShellActionKind action = ShellActionKind::None;
    size_t game_index = 0u;
    size_t screenshot_index = 0u;
    uint8_t state_slot = 0u;
    uint32_t hub_room_id = 0u;
    bool hub_allow_cheats = false;
    uint8_t friend_action = 0u;
    char hub_endpoint[32]{};
    char auth_username[24]{};
    char auth_password[32]{};
    char social_target[24]{};
    char chat_text[96]{};
    bool need_pic1_refresh = false;
    bool need_snd0_load = false;
    bool favorite_toggled = false;
    bool settings_changed = false;
};

/// Clean-room 60 fps Flagship Console OS Shell (zero heap, zero libm, trivially destructible).
/// Features real frosted glass, adaptive key-art lighting, specular focus sweeps, two-depth Home +
/// Per-Game Hub, 4-column Glass Grid View, filter/sort tabs, Saves & Media Gallery, OSK, and live DualSense tester.
class UiShell {
public:
    static constexpr size_t kMaxGames = 64u;
    static constexpr size_t kMaxSaves = 32u;
    static constexpr size_t kMaxScreenshots = 24u;
    static constexpr size_t kMaxSaveStates = 5u;

    UiShell() = default;

    void init(const ShellSettings& settings, bool play_boot_splash = true) noexcept;

    void set_games(const ShellGameItem* items, size_t count) noexcept;
    void set_saves(const ShellSaveItem* items, size_t count) noexcept;
    void set_screenshots(const ShellScreenshotItem* items, size_t count) noexcept;
    void set_save_states(const ShellSaveStateItem* items, size_t count) noexcept;
    void set_avatar(const uint32_t* rgba, uint32_t w, uint32_t h) noexcept;
    void set_hub_state(const ShellHubState& hub) noexcept { hub_state_ = hub; }
    void set_diagnostics(const ShellDiagnostics& diag) noexcept { diag_ = diag; }

    /// Supply current & previous full-bleed PIC1.PNG pointers + optional PIC0.PNG floating logo overlay.
    void set_backdrop_art(const uint32_t* curr_rgba,
                          uint32_t curr_w,
                          uint32_t curr_h,
                          const uint32_t* prev_rgba,
                          uint32_t prev_w,
                          uint32_t prev_h,
                          const uint32_t* pic0_rgba = nullptr,
                          uint32_t pic0_w = 0u,
                          uint32_t pic0_h = 0u) noexcept;

    void show_toast(const char* title, const char* subtitle, uint32_t accent_color) noexcept;

    /// Advance 60 Hz animations, input handling, soundscape, adaptive accents, and DualSense lightbar.
    [[nodiscard]] ShellStepResult update_60hz(const platform::PadState& pad, UiSoundscape* sfx) noexcept;

    /// Render the complete 1920x1080 Console OS frame onto canvas (Host linear or PS5 RDNA2-tiled).
    /// Set backdrop_prerendered=true when the PS5 RDNA2 GPU already rendered the 1080p backdrop (and blur) into canvas.
    void render(UiCanvas& canvas,
                const UiFontAtlas& font,
                const UiSoundscape* sfx,
                bool backdrop_prerendered = false) const noexcept;

    [[nodiscard]] ConsoleHub active_hub() const noexcept { return hub_; }
    void set_active_hub(ConsoleHub h) noexcept;
    [[nodiscard]] size_t selected_game() const noexcept { return selected_game_; }
    [[nodiscard]] LibraryFilter active_filter() const noexcept { return filter_; }
    [[nodiscard]] bool in_grid_view() const noexcept { return hub_ == ConsoleHub::Library || grid_view_open_; }
    [[nodiscard]] bool in_game_hub() const noexcept { return game_hub_open_; }
    [[nodiscard]] bool in_tab_panel() const noexcept { return tab_panel_open_; }
    [[nodiscard]] bool in_controller_test() const noexcept { return controller_test_active_; }
    [[nodiscard]] bool in_options_menu() const noexcept { return game_drawer_open_; }
    [[nodiscard]] bool in_debug_panel() const noexcept { return debug_panel_open_; }
    [[nodiscard]] bool debug_hud_enabled() const noexcept { return debug_hud_enabled_; }
    [[nodiscard]] bool in_osk() const noexcept { return osk_open_; }
    [[nodiscard]] bool in_search() const noexcept { return osk_open_ && osk_search_mode_; }
    [[nodiscard]] const char* search_query() const noexcept { return search_query_; }
    [[nodiscard]] const ShellSettings& settings() const noexcept { return settings_; }
    [[nodiscard]] ShellSettings& settings_mut() noexcept { return settings_; }
    [[nodiscard]] bool in_boot_splash() const noexcept { return boot_frames_ > 0u; }
    [[nodiscard]] float time_sec() const noexcept { return time_sec_; }
    [[nodiscard]] uint8_t pic_fade_u8() const noexcept;
    [[nodiscard]] bool wants_pic_backdrop() const noexcept { return boot_frames_ == 0u && hub_ == ConsoleHub::Games; }
    [[nodiscard]] bool wants_waves() const noexcept { return boot_frames_ > 0u || (settings_.show_waves && hub_ != ConsoleHub::Games); }
    [[nodiscard]] bool wants_frosted_glass() const noexcept {
        if (!settings_.frosted_glass) return false;
        return tab_panel_open_ || controller_test_active_ || game_drawer_open_ || debug_panel_open_ ||
               game_hub_open_ || grid_view_open_ || osk_open_ || toast_active_ || hub_ != ConsoleHub::Games;
    }

    /// Live adaptive/theme uniforms for both PS5 RDNA2 backdrop shader & CPU fallback parity.
    [[nodiscard]] uint32_t active_accent1_rgb() const noexcept;
    [[nodiscard]] uint32_t active_accent2_rgb() const noexcept;
    [[nodiscard]] float cam_zoom() const noexcept;
    [[nodiscard]] float cam_pan_x() const noexcept;

private:
    void rebuild_filtered_list() noexcept;
    void sync_selected_game_config() noexcept;
    void update_adaptive_accent_target() noexcept;
    void apply_hub_lightbar() const noexcept;
    void sync_tab_indicator(bool snap) noexcept;
    void persist_shell_settings() const noexcept;
    void draw_top_bar(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_games_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept;
    void draw_game_detail_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept;
    void draw_games_grid_view(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_game_settings_drawer(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_saves_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_multiplayer_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_system_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_controller_test_modal(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_debug_panel(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept;
    void draw_live_debug_hud(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept;
    void draw_dualsense_diagram(UiCanvas& canvas, const UiFontAtlas& font, int32_t x, int32_t y, int32_t w, int32_t h) const noexcept;
    void draw_osk_modal(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_screenshot_lightbox(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_toast(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_boot_splash(UiCanvas& canvas, const UiFontAtlas& font, bool backdrop_prerendered) const noexcept;

    ConsoleHub hub_ = ConsoleHub::Games;
    ShellSettings settings_{};
    ShellDiagnostics diag_{};

    ShellGameItem games_[kMaxGames]{};
    size_t game_count_ = 0u;
    size_t selected_game_ = 0u;

    // Library Filter & Sort view indices (indexes into games_[])
    LibraryFilter filter_ = LibraryFilter::All;
    size_t filtered_indices_[kMaxGames]{};
    size_t filtered_count_ = 0u;
    size_t filtered_cursor_ = 0u;

    ShellSaveItem saves_[kMaxSaves]{};
    size_t save_count_ = 0u;
    size_t selected_save_ = 0u;
    uint8_t media_menu_idx_ = 0u;    // 0=Saved Data, 1=Captures Gallery, 2=USB Backup, 3=Save States
    uint8_t media_backup_row_ = 0u;  // 0=Export, 1=Import
    ShellSaveStateItem save_states_[kMaxSaveStates]{};
    uint8_t selected_state_slot_ = 0u;

    // Optional custom circular profile avatar (/download0/avatar.png)
    const uint32_t* avatar_rgba_ = nullptr;
    uint32_t avatar_w_ = 0u;
    uint32_t avatar_h_ = 0u;

    // Live Triangle Search filter
    char search_query_[24]{};
    bool osk_search_mode_ = false;

    ShellScreenshotItem screenshots_[kMaxScreenshots]{};
    size_t screenshot_count_ = 0u;
    size_t selected_shot_ = 0u;
    bool lightbox_open_ = false;

    // Games hub focus, two-depth Game Hub, Grid View & Drawer
    uint8_t games_row_ = 0u;         // 0=Carousel, 1=Hero Action Bar
    uint8_t hero_btn_ = 0u;          // 0=Play, 1=Hub, 2=Settings, 3=Favorite, 4=Grid
    bool game_hub_open_ = false;     // Layer 1: Dedicated Per-Game Hub (Down scroll)
    uint8_t game_hub_card_ = 0u;     // 0=Overview, 1=Enhancements, 2=Saves & Captures
    uint8_t game_hub_row_ = 0u;      // Inner row inside active Game Hub card
    bool grid_view_open_ = false;    // 4-Column Library Grid View
    bool game_drawer_open_ = false;  // PS5-style Options context menu
    bool delete_armed_ = false;      // 2-step confirmation for deleting selected game
    uint8_t options_page_ = 0u;      // 0=Root Options, 1=Game Settings, 2=Console Settings
    uint8_t game_drawer_row_ = 0u;   // Active row in current Options page
    bool tab_panel_open_ = false;    // Media / Network / Settings open only once selected (X)
    bool debug_panel_open_ = false;  // Custom Emulator Debug Console modal
    uint8_t debug_tab_ = 0u;         // 0=Overview/Perf, 1=Emulation Session, 2=Live Log Console
    uint8_t debug_log_scroll_ = 0u;
    bool debug_hud_enabled_ = false; // Toggleable live UI perf/debug bar in top-left
    core::GameConfig active_game_cfg_{};

    // System hub focus (6 categories)
    uint8_t sys_category_ = 0u;      // 0..5
    uint8_t sys_item_ = 0u;
    bool controller_test_active_ = false;
    uint16_t controller_test_exit_hold_ = 0u;

    // Multiplayer hub & On-Screen Keyboard (OSK)
    ShellHubState hub_state_{};
    uint8_t net_menu_idx_ = 0u;      // 0=Player Profile, 1=Social/Friends/Chat, 2=Local LAN, 3=Online Hub
    uint8_t net_room_cursor_ = 0u;   // 0=Host New Room, 1..N=Discovered Rooms
    uint8_t social_cursor_ = 0u;     // Selected friend / pending request in Social panel
    uint8_t profile_btn_idx_ = 0u;   // 0..2 action buttons in Player Profile / Account
    bool host_allow_cheats_ = false; // Toggle for hosting Fair Play vs Cheats Allowed rooms
    bool osk_open_ = false;
    bool osk_hub_mode_ = false;      // true when editing Hub Server IP:Port
    uint8_t osk_account_mode_ = 0u;  // 0=Off, 1=LoginUser, 2=LoginPass, 3=RegUser, 4=RegPass, 5=AddFriend, 6=Chat
    char osk_auth_user_[24]{};
    uint8_t osk_row_ = 0u;           // 0..3
    uint8_t osk_col_ = 0u;           // 0..9
    bool osk_upper_ = true;
    char osk_buf_[80]{};

    // Backdrop crossfade & PIC0 logo state
    const uint32_t* pic_curr_ = nullptr;
    uint32_t pic_curr_w_ = 0u;
    uint32_t pic_curr_h_ = 0u;
    const uint32_t* pic_prev_ = nullptr;
    uint32_t pic_prev_w_ = 0u;
    uint32_t pic_prev_h_ = 0u;
    const uint32_t* pic0_curr_ = nullptr;
    uint32_t pic0_curr_w_ = 0u;
    uint32_t pic0_curr_h_ = 0u;
    float pic_fade_ = 1.0f;

    // Adaptive color engine
    SmoothColor accent1_{};
    SmoothColor accent2_{};

    // 60 Hz animation & hover timers
    float time_sec_ = 0.0f;
    uint32_t boot_frames_ = 0u;
    uint32_t hover_frames_ = 0u;
    bool snd0_requested_for_sel_ = false;
    SpringValue carousel_scroll_{};
    SpringValue focus_scale_{};
    SpringValue drawer_slide_{};
    SpringValue game_hub_scroll_{};
    SpringValue grid_blend_{};
    SpringValue hub_slide_offset_{};
    SpringValue tab_indicator_x_{};
    SpringValue tab_indicator_w_{};

    // Notification toast
    bool toast_active_ = false;
    uint32_t toast_frames_left_ = 0u;
    SpringValue toast_slide_{};
    char toast_title_[64]{};
    char toast_sub_[96]{};
    uint32_t toast_accent_ = theme::kAccentAmber;

    // Input edge/repeat tracking
    uint32_t prev_buttons_ = 0u;
    uint8_t stick_dir_prev_ = 0u;  // bit0=L, bit1=R, bit2=U, bit3=D
    uint32_t repeat_timer_ = 0u;
    uint32_t held_nav_mask_ = 0u;
};

}  // namespace p5psp::ui
