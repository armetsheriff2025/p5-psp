#include "core/loader/png_encoder.hpp"

#include <cstring>

#include "core/config/game_config.hpp"

namespace p5psp::core {

namespace {

inline void write_be32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline void write_le16(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline bool write_chunk(uint8_t* out,
                        size_t cap,
                        size_t& pos,
                        const char type[4],
                        const uint8_t* payload,
                        size_t len) noexcept {
    if (pos + 12u + len > cap) return false;
    write_be32(out + pos, static_cast<uint32_t>(len));
    pos += 4u;
    const size_t type_start = pos;
    std::memcpy(out + pos, type, 4u);
    pos += 4u;
    if (len > 0u && payload) {
        std::memcpy(out + pos, payload, len);
        pos += len;
    }
    const uint32_t crc = compute_crc32(out + type_start, 4u + len);
    write_be32(out + pos, crc);
    pos += 4u;
    return true;
}

}  // namespace

size_t encode_png_rgb24(const uint32_t* rgba_pixels,
                        uint32_t width,
                        uint32_t height,
                        uint32_t stride_pixels,
                        uint8_t* out_buf,
                        size_t out_cap) noexcept {
    if (!rgba_pixels || !out_buf || width == 0u || height == 0u || stride_pixels < width) {
        return 0u;
    }
    const size_t row_bytes = 1u + static_cast<size_t>(width) * 3u;
    const size_t raw_bytes = static_cast<size_t>(height) * row_bytes;
    const size_t num_blocks = (raw_bytes + 65534u) / 65535u;
    const size_t zlib_bytes = 2u + raw_bytes + num_blocks * 5u + 4u;
    const size_t total_needed = 8u + (12u + 13u) + (12u + zlib_bytes) + 12u;
    if (out_cap < total_needed) {
        return 0u;
    }

    size_t pos = 0u;
    // 1. PNG Signature
    static constexpr uint8_t kSig[8] = {137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u};
    std::memcpy(out_buf, kSig, 8u);
    pos = 8u;

    // 2. IHDR (8-bit Truecolor RGB, non-interlaced)
    uint8_t ihdr[13]{};
    write_be32(ihdr + 0u, width);
    write_be32(ihdr + 4u, height);
    ihdr[8] = 8u;   // bit depth
    ihdr[9] = 2u;   // color type 2 = RGB
    ihdr[10] = 0u;  // deflate
    ihdr[11] = 0u;  // adaptive filtering
    ihdr[12] = 0u;  // no interlace
    if (!write_chunk(out_buf, out_cap, pos, "IHDR", ihdr, sizeof(ihdr))) return 0u;

    // 3. IDAT (zlib header + stored RFC 1951 deflate blocks + Adler-32)
    write_be32(out_buf + pos, static_cast<uint32_t>(zlib_bytes));
    pos += 4u;
    const size_t idat_type_start = pos;
    std::memcpy(out_buf + pos, "IDAT", 4u);
    pos += 4u;

    // Zlib header (CMF=0x78, FLG=0x01: valid mod-31 checksum)
    out_buf[pos++] = 0x78u;
    out_buf[pos++] = 0x01u;

    uint32_t adler_s1 = 1u;
    uint32_t adler_s2 = 0u;
    size_t block_rem = 0u;
    size_t total_rem = raw_bytes;

    auto emit_byte = [&](uint8_t b) noexcept {
        if (block_rem == 0u) {
            const uint16_t blen = (total_rem > 65535u) ? 65535u : static_cast<uint16_t>(total_rem);
            const uint8_t bfinal = (total_rem <= 65535u) ? 1u : 0u;
            out_buf[pos++] = bfinal;
            write_le16(out_buf + pos, blen);
            pos += 2u;
            write_le16(out_buf + pos, static_cast<uint16_t>(~blen));
            pos += 2u;
            block_rem = blen;
        }
        out_buf[pos++] = b;
        --block_rem;
        --total_rem;
        adler_s1 += b;
        if (adler_s1 >= 65521u) adler_s1 -= 65521u;
        adler_s2 += adler_s1;
        if (adler_s2 >= 65521u) adler_s2 -= 65521u;
    };

    for (uint32_t y = 0u; y < height; ++y) {
        emit_byte(0u);  // Filter type 0 = None
        const uint32_t* row = rgba_pixels + static_cast<size_t>(y) * stride_pixels;
        for (uint32_t x = 0u; x < width; ++x) {
            const uint32_t px = row[x];
            emit_byte(static_cast<uint8_t>(px & 0xFFu));
            emit_byte(static_cast<uint8_t>((px >> 8) & 0xFFu));
            emit_byte(static_cast<uint8_t>((px >> 16) & 0xFFu));
        }
    }

    const uint32_t adler = (adler_s2 << 16) | adler_s1;
    write_be32(out_buf + pos, adler);
    pos += 4u;

    const uint32_t idat_crc = compute_crc32(out_buf + idat_type_start, 4u + zlib_bytes);
    write_be32(out_buf + pos, idat_crc);
    pos += 4u;

    // 4. IEND
    if (!write_chunk(out_buf, out_cap, pos, "IEND", nullptr, 0u)) return 0u;
    return pos;
}

}  // namespace p5psp::core
