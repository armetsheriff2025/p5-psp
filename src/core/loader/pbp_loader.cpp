#include "core/loader/pbp_loader.hpp"

#include <array>
#include <cstring>

namespace p5psp::core {

namespace {

constexpr uint32_t kPbpMagic = 0x50425000u;  // "\0PBP"
constexpr uint32_t kSfoMagic = 0x46535000u;  // "\0PSF"

[[nodiscard]] uint16_t read_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

[[nodiscard]] uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void copy_bounded_str(char* dst, size_t dst_cap, const uint8_t* src, size_t max_bytes) noexcept {
    if (!dst || dst_cap == 0u) {
        return;
    }
    size_t i = 0u;
    while (i + 1u < dst_cap && i < max_bytes && src[i] != '\0') {
        dst[i] = static_cast<char>(src[i]);
        ++i;
    }
    dst[i] = '\0';
}

}  // namespace

bool parse_param_sfo(const uint8_t* data, size_t size, SfoMetadata& out) noexcept {
    out = SfoMetadata{};
    if (!data || size < 20u) {
        return false;
    }
    if (read_le32(data) != kSfoMagic) {
        return false;
    }

    const uint32_t key_table_start = read_le32(data + 8u);
    const uint32_t data_table_start = read_le32(data + 12u);
    const uint32_t count = read_le32(data + 16u);
    if (key_table_start > size || data_table_start > size) {
        return false;
    }
    if (static_cast<size_t>(count) > (size - 20u) / 16u) {
        return false;
    }

    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t* ent = data + 20u + static_cast<size_t>(i) * 16u;
        const uint16_t key_off = read_le16(ent + 0u);
        const uint16_t fmt = read_le16(ent + 2u);
        const uint32_t data_len = read_le32(ent + 4u);
        const uint32_t data_off = read_le32(ent + 12u);

        const size_t key_pos = static_cast<size_t>(key_table_start) + key_off;
        const size_t val_pos = static_cast<size_t>(data_table_start) + data_off;
        if (key_pos >= data_table_start || val_pos >= size) {
            continue;
        }
        const size_t max_key_len = data_table_start - key_pos;
        const char* key_ptr = reinterpret_cast<const char*>(data + key_pos);
        const size_t key_len = ::strnlen(key_ptr, max_key_len);
        if (key_len == max_key_len) {
            continue;
        }

        const size_t avail_val = size - val_pos;
        const size_t copy_len = data_len < avail_val ? data_len : avail_val;
        if (fmt == 0x0204u || fmt == 0x0004u) {
            if (std::strcmp(key_ptr, "TITLE") == 0) {
                copy_bounded_str(out.title, sizeof(out.title), data + val_pos, copy_len);
            } else if (std::strcmp(key_ptr, "DISC_ID") == 0) {
                copy_bounded_str(out.disc_id, sizeof(out.disc_id), data + val_pos, copy_len);
            } else if (std::strcmp(key_ptr, "CATEGORY") == 0) {
                copy_bounded_str(out.category, sizeof(out.category), data + val_pos, copy_len);
            } else if (std::strcmp(key_ptr, "APP_VER") == 0) {
                copy_bounded_str(out.app_ver, sizeof(out.app_ver), data + val_pos, copy_len);
            } else if (std::strcmp(key_ptr, "DISC_VERSION") == 0) {
                copy_bounded_str(out.disc_version, sizeof(out.disc_version), data + val_pos, copy_len);
            } else if (std::strcmp(key_ptr, "PSP_SYSTEM_VER") == 0) {
                copy_bounded_str(out.psp_system_ver, sizeof(out.psp_system_ver), data + val_pos, copy_len);
            } else if (std::strcmp(key_ptr, "SAVEDATA_TITLE") == 0) {
                copy_bounded_str(out.savedata_title, sizeof(out.savedata_title), data + val_pos, copy_len);
            } else if (std::strcmp(key_ptr, "SAVEDATA_DETAIL") == 0) {
                copy_bounded_str(out.savedata_detail, sizeof(out.savedata_detail), data + val_pos, copy_len);
            }
        } else if (fmt == 0x0404u && copy_len >= 4u) {
            if (std::strcmp(key_ptr, "PARENTAL_LEVEL") == 0) {
                out.parental_level = read_le32(data + val_pos);
            }
        }
    }

    out.valid = true;
    return true;
}

bool parse_pbp(const uint8_t* data, size_t size, PbpInfo& out) noexcept {
    out = PbpInfo{};
    if (!data || size < 40u) {
        return false;
    }
    if (read_le32(data) != kPbpMagic) {
        return false;
    }

    out.version = read_le32(data + 4u);
    std::array<uint32_t, 8u> offsets{};
    for (size_t i = 0u; i < 8u; ++i) {
        offsets[i] = read_le32(data + 8u + i * 4u);
        if (offsets[i] < 40u || static_cast<size_t>(offsets[i]) > size) {
            return false;
        }
        if (i > 0u && offsets[i] < offsets[i - 1u]) {
            return false;
        }
    }

    auto make_slice = [&](size_t idx) noexcept -> PbpSectionSlice {
        const uint32_t end = (idx + 1u < 8u) ? offsets[idx + 1u] : static_cast<uint32_t>(size);
        return PbpSectionSlice{offsets[idx], end - offsets[idx]};
    };

    out.param_sfo = make_slice(0u);
    out.icon0_png = make_slice(1u);
    out.icon1_pmf = make_slice(2u);
    out.pic0_png = make_slice(3u);
    out.pic1_png = make_slice(4u);
    out.snd0_at3 = make_slice(5u);
    out.data_psp = make_slice(6u);
    out.data_psar = make_slice(7u);

    if (out.param_sfo.size > 0u) {
        (void)parse_param_sfo(data + out.param_sfo.offset, out.param_sfo.size, out.sfo);
    }

    out.valid = true;
    return true;
}

}  // namespace p5psp::core