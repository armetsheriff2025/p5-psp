#include "core/config/game_config.hpp"

#include <cstdio>
#include <cstring>

#include "platform/pal.hpp"

namespace p5psp::core {

namespace {

bool build_config_path(const char* disc_id, char* out_path, size_t out_cap) noexcept {
    char key[40]{};
    sanitize_config_key(disc_id, key, sizeof(key));
    if (key[0] == '\0') {
        return false;
    }
    const int n = std::snprintf(out_path, out_cap, "%s/config/%s.cfg", platform::persistent_root_dir(), key);
    return n > 0 && static_cast<size_t>(n) < out_cap;
}

uint32_t config_payload_crc(const GameConfig& cfg) noexcept {
    return compute_crc32(reinterpret_cast<const uint8_t*>(&cfg), sizeof(GameConfig) - sizeof(cfg.crc32));
}

}  // namespace

uint32_t compute_crc32(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void sanitize_config_key(const char* raw_id, char* out_key, size_t out_cap) noexcept {
    if (!out_key || out_cap == 0u) {
        return;
    }
    out_key[0] = '\0';
    if (!raw_id) {
        return;
    }
    size_t o = 0u;
    for (size_t i = 0u; raw_id[i] != '\0' && o + 1u < out_cap; ++i) {
        const char c = raw_id[i];
        const bool ok = (c >= 'A' && c <= 'Z') ||
                        (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
        if (ok) {
            out_key[o++] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
        }
    }
    out_key[o] = '\0';
    if (o == 0u && out_cap >= 8u) {
        std::snprintf(out_key, out_cap, "DEFAULT");
    }
}

bool load_game_config(const char* disc_id, GameConfig& out_cfg) noexcept {
    char path[256]{};
    if (!build_config_path(disc_id, path, sizeof(path))) {
        return false;
    }
    GameConfig raw{};
    size_t total = 0u;
    const size_t got = platform::read_file_bytes(
        path, reinterpret_cast<uint8_t*>(&raw), sizeof(raw), &total);
    if (got != sizeof(GameConfig) || total != sizeof(GameConfig)) {
        return false;
    }
    if (raw.magic != GameConfig::kMagic ||
        raw.version != GameConfig::kVersion ||
        raw.struct_size != sizeof(GameConfig)) {
        return false;
    }
    if (raw.crc32 != config_payload_crc(raw)) {
        return false;
    }
    // Clamp enum fields for safety against corrupted/out-of-range edits.
    if (raw.render_mode > 3u) raw.render_mode = 0u;
    if (raw.fullscreen_zoom > 1u) raw.fullscreen_zoom = 0u;
    if (raw.right_stick_mode > 3u) raw.right_stick_mode = 0u;
    if (raw.rumble_strength > 100u) raw.rumble_strength = 100u;
    if (raw.cpu_clock_mode > 2u) raw.cpu_clock_mode = 0u;
    if (raw.audio_filter > 2u) raw.audio_filter = 0u;
    if (raw.cheats_enabled > 1u) raw.cheats_enabled = 0u;
    out_cfg = raw;
    return true;
}

bool save_game_config(const char* disc_id, const GameConfig& cfg) noexcept {
    char path[256]{};
    if (!build_config_path(disc_id, path, sizeof(path))) {
        return false;
    }
    GameConfig clean = cfg;
    clean.magic = GameConfig::kMagic;
    clean.version = GameConfig::kVersion;
    clean.struct_size = static_cast<uint16_t>(sizeof(GameConfig));
    clean.crc32 = config_payload_crc(clean);
    return platform::write_file_atomic(
        path, reinterpret_cast<const uint8_t*>(&clean), sizeof(clean));
}

size_t export_persistent_backup(const char* explicit_dst,
                                char* out_dest,
                                size_t out_dest_cap) noexcept {
    if (out_dest && out_dest_cap > 0u) {
        out_dest[0] = '\0';
    }
    const char* target = explicit_dst;
    if (!target || target[0] == '\0') {
        bool usb_dir = false;
        if (platform::file_stat("/mnt/usb0", nullptr, &usb_dir) && usb_dir) {
            target = "/mnt/usb0/P5PSP_BACKUP";
        } else {
            target = "/data/homebrew/PPSA99201/memstick/P5PSP_BACKUP";
        }
    }
    if (out_dest && out_dest_cap > 0u) {
        std::snprintf(out_dest, out_dest_cap, "%s", target);
    }

    const char* root = platform::persistent_root_dir();
    char src_saves[256]{};
    char dst_saves[256]{};
    char src_cfg[256]{};
    char dst_cfg[256]{};
    std::snprintf(src_saves, sizeof(src_saves), "%s/memstick/PSP/SAVEDATA", root);
    std::snprintf(dst_saves, sizeof(dst_saves), "%s/PSP/SAVEDATA", target);
    std::snprintf(src_cfg, sizeof(src_cfg), "%s/config", root);
    std::snprintf(dst_cfg, sizeof(dst_cfg), "%s/config", target);

    size_t total = 0u;
    total += platform::copy_directory_tree(src_saves, dst_saves);
    total += platform::copy_directory_tree(src_cfg, dst_cfg);
    return total;
}

size_t import_persistent_backup(const char* explicit_src,
                                char* out_src,
                                size_t out_src_cap) noexcept {
    if (out_src && out_src_cap > 0u) {
        out_src[0] = '\0';
    }
    const char* source = explicit_src;
    if (!source || source[0] == '\0') {
        bool ok_dir = false;
        if (platform::file_stat("/mnt/usb0/P5PSP_BACKUP", nullptr, &ok_dir) && ok_dir) {
            source = "/mnt/usb0/P5PSP_BACKUP";
        } else {
            source = "/data/homebrew/PPSA99201/memstick/P5PSP_BACKUP";
        }
    }
    if (out_src && out_src_cap > 0u) {
        std::snprintf(out_src, out_src_cap, "%s", source);
    }

    const char* root = platform::persistent_root_dir();
    char src_saves[256]{};
    char dst_saves[256]{};
    char src_cfg[256]{};
    char dst_cfg[256]{};
    std::snprintf(src_saves, sizeof(src_saves), "%s/PSP/SAVEDATA", source);
    std::snprintf(dst_saves, sizeof(dst_saves), "%s/memstick/PSP/SAVEDATA", root);
    std::snprintf(src_cfg, sizeof(src_cfg), "%s/config", source);
    std::snprintf(dst_cfg, sizeof(dst_cfg), "%s/config", root);

    size_t total = 0u;
    total += platform::copy_directory_tree(src_saves, dst_saves);
    total += platform::copy_directory_tree(src_cfg, dst_cfg);
    return total;
}

}  // namespace p5psp::core
