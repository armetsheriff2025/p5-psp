#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

/// Versioned, fixed-layout per-game configuration persisted atomically under
/// <persistent_root>/config/<DISC_ID>.cfg.
struct GameConfig {
    static constexpr uint32_t kMagic = 0x47433550u;  // "P5CG"
    static constexpr uint16_t kVersion = 1u;

    uint32_t magic = kMagic;
    uint16_t version = kVersion;
    uint16_t struct_size = 28u;

    uint8_t render_mode = 0u;       // 0=HD1.5X (720x408), 1=HD2X (960x544), 2=1XPAR (480x272), 3=HD4X (1920x1088 RDNA2)
    uint8_t fullscreen_zoom = 0u;   // 0=3X+HUD, 1=4X Fullscreen
    uint8_t right_stick_mode = 0u;  // 0=Off, 1=DPad Camera, 2=Face Camera, 3=Swap Left
    uint8_t rumble_strength = 60u;  // 0..100
    uint8_t cpu_clock_mode = 0u;    // 0=100%, 1=150%, 2=200%
    uint8_t audio_filter = 1u;      // 0=Standard, 1=Cubic, 2=Cubic+Wide
    uint8_t cheats_enabled = 0u;    // 0=Off, 1=On
    uint8_t display_shader = 0u;    // 0=Clean Bilinear, 1=Crisp Pixel, 2=PSP LCD Grid, 3=CRT Scanlines
    uint8_t perf_hud_mode = 0u;     // 0=Off, 1=Compact FPS, 2=Full Telemetry Graph
    uint8_t reserved[7]{};

    uint32_t crc32 = 0u;
};

static_assert(sizeof(GameConfig) == 28u, "GameConfig binary layout must stay fixed");

/// Compute IEEE 802.3 CRC32 over an arbitrary byte span (clean-room, zero deps).
[[nodiscard]] uint32_t compute_crc32(const uint8_t* data, size_t len) noexcept;

/// Sanitize a DISC_ID / title key into a safe filename stem (alphanumeric, '-', '_').
void sanitize_config_key(const char* raw_id, char* out_key, size_t out_cap) noexcept;

/// Load per-game config from <persistent_root>/config/<key>.cfg; returns false if missing or invalid.
[[nodiscard]] bool load_game_config(const char* disc_id, GameConfig& out_cfg) noexcept;

/// Atomically persist per-game config to <persistent_root>/config/<key>.cfg.
bool save_game_config(const char* disc_id, const GameConfig& cfg) noexcept;

/// Copy <persistent_root>/memstick/PSP/SAVEDATA and <persistent_root>/config to a backup directory.
/// When explicit_dst is null, probes /mnt/usb0/P5PSP_BACKUP first, then /data/homebrew/PPSA99201/memstick/P5PSP_BACKUP.
/// Returns total files exported; writes chosen destination path into out_dest (if non-null).
size_t export_persistent_backup(const char* explicit_dst = nullptr,
                                char* out_dest = nullptr,
                                size_t out_dest_cap = 0u) noexcept;

/// Restore SAVEDATA + configs from backup directory into <persistent_root>.
/// Returns total files imported.
size_t import_persistent_backup(const char* explicit_src = nullptr,
                                char* out_src = nullptr,
                                size_t out_src_cap = 0u) noexcept;

/// Per-title persistent playtime, launch count, recency sequence, and favorite state.
struct LibraryStatsEntry {
    char key[32]{};
    uint32_t playtime_seconds = 0u;
    uint32_t launch_count = 0u;
    uint32_t last_played_seq = 0u;
    uint8_t favorite = 0u;
    uint8_t reserved[3]{};
};
static_assert(sizeof(LibraryStatsEntry) == 48u, "LibraryStatsEntry layout must stay fixed");

struct LibraryStatsStore {
    static constexpr uint32_t kMagic = 0x534C3550u;  // "P5LS"
    static constexpr uint16_t kVersion = 1u;
    static constexpr size_t kMaxEntries = 64u;

    uint32_t magic = kMagic;
    uint16_t version = kVersion;
    uint16_t count = 0u;
    uint32_t next_seq = 1u;
    uint32_t reserved0 = 0u;
    LibraryStatsEntry entries[kMaxEntries]{};
    uint32_t crc32 = 0u;

    [[nodiscard]] const LibraryStatsEntry* find(const char* raw_id) const noexcept;
    [[nodiscard]] LibraryStatsEntry* find_or_create(const char* raw_id) noexcept;
    void record_session(const char* raw_id, uint32_t session_seconds) noexcept;
    bool toggle_favorite(const char* raw_id) noexcept;
};

[[nodiscard]] bool load_library_stats(LibraryStatsStore& out_store) noexcept;
bool save_library_stats(const LibraryStatsStore& store) noexcept;

/// Global Console OS user settings & profile persisted atomically to <persistent_root>/config/shell_settings.bin.
struct ShellProfileConfig {
    static constexpr uint32_t kMagic = 0x50533550u;  // "P5SP"
    static constexpr uint16_t kVersion = 1u;

    uint32_t magic = kMagic;
    uint16_t version = kVersion;
    uint16_t struct_size = 64u;

    uint8_t default_render_mode = 3u;       // Default HD 4X (1080p RDNA2)
    uint8_t default_fullscreen_4x = 1u;     // Default 4X Fullscreen
    uint8_t default_right_stick_mode = 0u;
    uint8_t default_rumble_strength = 60u;
    uint8_t default_audio_filter = 1u;
    uint8_t default_display_shader = 0u;    // 0=Clean Bilinear, 1=Crisp, 2=PSP LCD, 3=CRT
    uint8_t default_perf_hud_mode = 0u;     // 0=Off, 1=Compact, 2=Full
    uint8_t theme_preset = 0u;              // 0=AdaptiveArt, 1=ObsidianAmber, 2=Rdna2Cyan, 3=OledStealth
    uint8_t frosted_glass = 1u;
    uint8_t show_waves = 1u;
    uint8_t sfx_enabled = 1u;
    uint8_t hover_music_enabled = 1u;
    uint8_t ui_haptics_enabled = 1u;
    uint8_t fast_boot = 0u;
    uint8_t reserved[6]{};
    char player_nickname[24]{'P','L','A','Y','E','R','_','P','S','5','\0'};
    uint8_t pad[8]{};
    uint32_t crc32 = 0u;
};
static_assert(sizeof(ShellProfileConfig) == 64u, "ShellProfileConfig layout must stay fixed");

[[nodiscard]] bool load_shell_profile(ShellProfileConfig& out_profile) noexcept;
bool save_shell_profile(const ShellProfileConfig& profile) noexcept;

}  // namespace p5psp::core
