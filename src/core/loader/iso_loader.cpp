#include "core/loader/iso_loader.hpp"
#include "core/loader/deflate.hpp"

#include <array>
#include <cstring>

namespace p5psp::core {

namespace {

constexpr uint32_t kCsoMagic = 0x4F534943u;  // "CISO"

[[nodiscard]] uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

[[nodiscard]] uint64_t read_le64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(read_le32(p)) |
           (static_cast<uint64_t>(read_le32(p + 4u)) << 32);
}

[[nodiscard]] char ascii_upper(char c) noexcept {
    if (c >= 'a' && c <= 'z') {
        return static_cast<char>(c - ('a' - 'A'));
    }
    return c;
}

[[nodiscard]] bool iso_name_equals(const char* rec_name, size_t rec_len, const char* target, size_t target_len) noexcept {
    // Strip ISO9660 ";1" version suffix if present.
    size_t clean_len = rec_len;
    for (size_t i = 0u; i < rec_len; ++i) {
        if (rec_name[i] == ';') {
            clean_len = i;
            break;
        }
    }
    if (clean_len != target_len) {
        return false;
    }
    for (size_t i = 0u; i < target_len; ++i) {
        if (ascii_upper(rec_name[i]) != ascii_upper(target[i])) {
            return false;
        }
    }
    return true;
}

}  // namespace

DiscStream make_memory_disc_stream(const uint8_t* data, size_t size) noexcept {
    return DiscStream{
        .read = [](void* ctx, uint64_t off, uint8_t* dst, size_t len) noexcept -> bool {
            if (!ctx || !dst) {
                return false;
            }
            std::memcpy(dst, static_cast<const uint8_t*>(ctx) + off, len);
            return true;
        },
        .user_data = const_cast<uint8_t*>(data),
        .size = static_cast<uint64_t>(size),
    };
}

bool IsoImage::open(DiscStream stream) noexcept {
    valid_ = false;
    cso_ = CsoHeader{};
    volume_id_[0] = '\0';
    volume_space_size_ = 0u;
    root_lba_ = 0u;
    root_size_ = 0u;

    if (!stream.read || stream.size < kSectorSize) {
        return false;
    }
    stream_ = stream;

    uint8_t hdr[24]{};
    if (!stream_.read(stream_.user_data, 0u, hdr, sizeof(hdr))) {
        return false;
    }

    if (read_le32(hdr) == kCsoMagic) {
        const uint32_t hdr_size = read_le32(hdr + 4u);
        const uint64_t total_bytes = read_le64(hdr + 8u);
        const uint32_t block_size = read_le32(hdr + 16u);
        if (hdr_size < 24u || block_size != kSectorSize || total_bytes < kSectorSize * 17u) {
            return false;
        }
        cso_.enabled = true;
        cso_.total_bytes = total_bytes;
        cso_.block_size = block_size;
        cso_.block_count = static_cast<uint32_t>(total_bytes / block_size);
        cso_.version = hdr[20];
        cso_.align = hdr[21];
        if (cso_.align > 16u) {
            return false;
        }
    }

    // Read ISO9660 Primary Volume Descriptor (sector 16 = LBA 16).
    std::array<uint8_t, kSectorSize> pvd{};
    if (!read_sector(16u, pvd.data())) {
        return false;
    }
    if (pvd[0] != 0x01u || std::memcmp(pvd.data() + 1u, "CD001", 5u) != 0) {
        return false;
    }

    size_t vlen = 32u;
    while (vlen > 0u && pvd[40u + vlen - 1u] == ' ') {
        --vlen;
    }
    std::memcpy(volume_id_, pvd.data() + 40u, vlen);
    volume_id_[vlen] = '\0';

    volume_space_size_ = read_le32(pvd.data() + 80u);
    root_lba_ = read_le32(pvd.data() + 156u + 2u);
    root_size_ = read_le32(pvd.data() + 156u + 10u);
    if (root_size_ == 0u) {
        return false;
    }

    valid_ = true;
    return true;
}

bool IsoImage::read_sector(uint32_t lba, uint8_t* dst_2048) noexcept {
    if (!dst_2048 || !stream_.read) {
        return false;
    }
    if (!cso_.enabled) {
        const uint64_t off = static_cast<uint64_t>(lba) * kSectorSize;
        if (off + kSectorSize > stream_.size) {
            return false;
        }
        return stream_.read(stream_.user_data, off, dst_2048, kSectorSize);
    }

    if (lba >= cso_.block_count) {
        return false;
    }
    const uint64_t idx_off = 24ULL + static_cast<uint64_t>(lba) * 4ULL;
    if (idx_off + 8ULL > stream_.size) {
        return false;
    }
    uint8_t idx_bytes[8]{};
    if (!stream_.read(stream_.user_data, idx_off, idx_bytes, sizeof(idx_bytes))) {
        return false;
    }
    const uint32_t cur_raw = read_le32(idx_bytes);
    const uint32_t next_raw = read_le32(idx_bytes + 4u);
    const bool uncompressed = (cur_raw & 0x80000000u) != 0u;
    const uint64_t block_off = static_cast<uint64_t>(cur_raw & 0x7FFFFFFFu) << cso_.align;
    const uint64_t next_off = static_cast<uint64_t>(next_raw & 0x7FFFFFFFu) << cso_.align;
    if (next_off < block_off || next_off > stream_.size) {
        return false;
    }

    const size_t comp_size = static_cast<size_t>(next_off - block_off);
    if (uncompressed) {
        if (comp_size < kSectorSize && block_off + kSectorSize > stream_.size) {
            return false;
        }
        return stream_.read(stream_.user_data, block_off, dst_2048, kSectorSize);
    }

    std::array<uint8_t, kSectorSize * 2u> comp_buf{};
    if (comp_size == 0u || comp_size > comp_buf.size()) {
        return false;
    }
    if (!stream_.read(stream_.user_data, block_off, comp_buf.data(), comp_size)) {
        return false;
    }
    size_t inflated = 0u;
    return inflate_raw(comp_buf.data(), comp_size, dst_2048, kSectorSize, &inflated) && inflated == kSectorSize;
}

IsoFileLocation IsoImage::find_file(const char* path) noexcept {
    IsoFileLocation res{};
    if (!valid_ || !path) {
        return res;
    }

    uint32_t dir_lba = root_lba_;
    uint32_t dir_size = root_size_;

    const char* cursor = path;
    while (*cursor == '/' || *cursor == '\\') {
        ++cursor;
    }
    if (*cursor == '\0') {
        res.found = true;
        res.is_dir = true;
        res.extent_lba = dir_lba;
        res.size = dir_size;
        return res;
    }

    // PSP disc0:/sce_lbn[0x]<hex_lba>[_size[0x]<hex_size>] virtual sector range syntax.
    auto matches_prefix_ci = [](const char* s, const char* prefix) noexcept -> bool {
        while (*prefix != '\0') {
            if (ascii_upper(*s) != ascii_upper(*prefix)) {
                return false;
            }
            ++s;
            ++prefix;
        }
        return true;
    };
    auto parse_hex_u32 = [](const char*& p, uint32_t& out) noexcept -> bool {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
        }
        uint32_t v = 0u;
        bool any = false;
        while (*p != '\0') {
            uint32_t d = 0u;
            if (*p >= '0' && *p <= '9') d = static_cast<uint32_t>(*p - '0');
            else if (*p >= 'a' && *p <= 'f') d = static_cast<uint32_t>(*p - 'a' + 10);
            else if (*p >= 'A' && *p <= 'F') d = static_cast<uint32_t>(*p - 'A' + 10);
            else break;
            v = (v << 4) | d;
            any = true;
            ++p;
        }
        out = v;
        return any;
    };
    if (matches_prefix_ci(cursor, "sce_lbn")) {
        const char* p = cursor + 7;
        uint32_t lba = 0u;
        if (parse_hex_u32(p, lba) && lba < volume_space_size_) {
            const uint64_t max_bytes = static_cast<uint64_t>(volume_space_size_ - lba) * kSectorSize;
            uint32_t sz = static_cast<uint32_t>(max_bytes > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : max_bytes);
            if (matches_prefix_ci(p, "_size")) {
                p += 5;
                uint32_t parsed_sz = 0u;
                if (!parse_hex_u32(p, parsed_sz)) {
                    return res;
                }
                sz = static_cast<uint32_t>(static_cast<uint64_t>(parsed_sz) <= max_bytes ? parsed_sz : max_bytes);
            }
            res.found = true;
            res.is_dir = false;
            res.extent_lba = lba;
            res.size = sz;
            return res;
        }
        return res;
    }

    std::array<uint8_t, kSectorSize> sector{};
    while (*cursor != '\0') {
        const char* seg_start = cursor;
        while (*cursor != '\0' && *cursor != '/') {
            ++cursor;
        }
        const size_t seg_len = static_cast<size_t>(cursor - seg_start);
        while (*cursor == '/') {
            ++cursor;
        }
        const bool is_last = (*cursor == '\0');

        bool matched = false;
        uint32_t next_lba = 0u;
        uint32_t next_size = 0u;
        bool next_is_dir = false;

        const uint32_t dir_sectors = (dir_size + kSectorSize - 1u) / kSectorSize;
        for (uint32_t s = 0u; s < dir_sectors && !matched; ++s) {
            if (!read_sector(dir_lba + s, sector.data())) {
                return IsoFileLocation{};
            }
            size_t pos = 0u;
            while (pos < kSectorSize) {
                const uint8_t rec_len = sector[pos];
                if (rec_len == 0u) {
                    break;
                }
                if (pos + rec_len > kSectorSize || rec_len < 34u) {
                    break;
                }
                const uint8_t name_len = sector[pos + 32u];
                if (pos + 33u + name_len <= pos + rec_len) {
                    const char* name_ptr = reinterpret_cast<const char*>(sector.data() + pos + 33u);
                    if (iso_name_equals(name_ptr, name_len, seg_start, seg_len)) {
                        next_lba = read_le32(sector.data() + pos + 2u);
                        next_size = read_le32(sector.data() + pos + 10u);
                        next_is_dir = (sector[pos + 25u] & 0x02u) != 0u;
                        matched = true;
                        break;
                    }
                }
                pos += rec_len;
            }
        }

        if (!matched) {
            return IsoFileLocation{};
        }
        if (is_last) {
            res.found = true;
            res.is_dir = next_is_dir;
            res.extent_lba = next_lba;
            res.size = next_size;
            return res;
        }
        if (!next_is_dir) {
            return IsoFileLocation{};
        }
        dir_lba = next_lba;
        dir_size = next_size;
    }

    return IsoFileLocation{};
}

size_t IsoImage::read_file(const IsoFileLocation& loc, uint8_t* dst, size_t cap) noexcept {
    if (!valid_ || !loc.found || loc.is_dir || !dst || cap == 0u) {
        return 0u;
    }
    const size_t target = loc.size < cap ? loc.size : cap;
    size_t copied = 0u;
    uint32_t lba = loc.extent_lba;
    std::array<uint8_t, kSectorSize> sector{};

    while (copied < target) {
        if (!read_sector(lba++, sector.data())) {
            break;
        }
        const size_t remain = target - copied;
        const size_t chunk = remain < kSectorSize ? remain : kSectorSize;
        std::memcpy(dst + copied, sector.data(), chunk);
        copied += chunk;
    }
    return copied;
}

bool IsoImage::read_dir_entry(const IsoFileLocation& dir_loc,
                              uint32_t entry_index,
                              IsoDirEntry& out) noexcept {
    out = IsoDirEntry{};
    if (!valid_ || !dir_loc.found || !dir_loc.is_dir || dir_loc.size == 0u) {
        return false;
    }
    const uint32_t dir_sectors = (dir_loc.size + kSectorSize - 1u) / kSectorSize;
    std::array<uint8_t, kSectorSize> sector{};
    uint32_t cur_idx = 0u;
    for (uint32_t s = 0u; s < dir_sectors; ++s) {
        if (!read_sector(dir_loc.extent_lba + s, sector.data())) {
            return false;
        }
        size_t pos = 0u;
        while (pos < kSectorSize) {
            const uint8_t rec_len = sector[pos];
            if (rec_len == 0u || pos + rec_len > kSectorSize || rec_len < 34u) {
                break;
            }
            const uint8_t name_len = sector[pos + 32u];
            if (pos + 33u + name_len <= pos + rec_len) {
                if (cur_idx == entry_index) {
                    out.extent_lba = read_le32(sector.data() + pos + 2u);
                    out.size = read_le32(sector.data() + pos + 10u);
                    out.is_dir = (sector[pos + 25u] & 0x02u) != 0u;
                    const uint8_t* raw = sector.data() + pos + 33u;
                    if (name_len == 1u && raw[0] == 0x00u) {
                        out.name[0] = '.';
                        out.name[1] = '\0';
                    } else if (name_len == 1u && raw[0] == 0x01u) {
                        out.name[0] = '.';
                        out.name[1] = '.';
                        out.name[2] = '\0';
                    } else {
                        size_t n = 0u;
                        for (size_t k = 0u; k < name_len && n + 1u < sizeof(out.name); ++k) {
                            if (raw[k] == ';') break;
                            out.name[n++] = static_cast<char>(raw[k]);
                        }
                        if (n > 0u && out.name[n - 1u] == '.') {
                            --n;
                        }
                        out.name[n] = '\0';
                    }
                    return true;
                }
                ++cur_idx;
            }
            pos += rec_len;
        }
    }
    return false;
}

}  // namespace p5psp::core