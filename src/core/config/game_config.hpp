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
    uint8_t reserved[9]{};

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

}  // namespace p5psp::core
