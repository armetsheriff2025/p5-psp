#include "core/loader/png_decoder.hpp"

#include <cstring>

#include "core/loader/deflate.hpp"

namespace p5psp::core {

namespace {

constexpr uint8_t kPngSignature[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
constexpr uint32_t kMaxPngDim = 2048u;

[[nodiscard]] inline uint32_t read_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

[[nodiscard]] inline uint16_t read_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

[[nodiscard]] inline uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

[[nodiscard]] bool valid_color_and_depth(uint8_t color_type, uint8_t bit_depth) noexcept {
    switch (color_type) {
        case 0u:  // Grayscale
            return bit_depth == 1u || bit_depth == 2u || bit_depth == 4u || bit_depth == 8u || bit_depth == 16u;
        case 2u:  // RGB
        case 4u:  // Grayscale + Alpha
        case 6u:  // RGBA
            return bit_depth == 8u || bit_depth == 16u;
        case 3u:  // Indexed palette
            return bit_depth == 1u || bit_depth == 2u || bit_depth == 4u || bit_depth == 8u;
        default:
            return false;
    }
}

[[nodiscard]] uint32_t channels_for_color_type(uint8_t color_type) noexcept {
    switch (color_type) {
        case 0u: return 1u;
        case 2u: return 3u;
        case 3u: return 1u;
        case 4u: return 2u;
        case 6u: return 4u;
        default: return 0u;
    }
}

[[nodiscard]] inline uint8_t paeth_predictor(uint8_t a, uint8_t b, uint8_t c) noexcept {
    const int32_t ia = static_cast<int32_t>(a);
    const int32_t ib = static_cast<int32_t>(b);
    const int32_t ic = static_cast<int32_t>(c);
    const int32_t p = ia + ib - ic;
    const int32_t pa = (p >= ia) ? (p - ia) : (ia - p);
    const int32_t pb = (p >= ib) ? (p - ib) : (ib - p);
    const int32_t pc = (p >= ic) ? (p - ic) : (ic - p);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

[[nodiscard]] inline uint8_t scale_subbyte_gray(uint8_t sample, uint8_t bit_depth) noexcept {
    switch (bit_depth) {
        case 1u: return sample ? 255u : 0u;
        case 2u: return static_cast<uint8_t>(sample * 85u);
        case 4u: return static_cast<uint8_t>(sample * 17u);
        default: return sample;
    }
}

bool unfilter_pass(uint8_t* raw, size_t pass_h, size_t stride, size_t bpp) noexcept {
    uint8_t* prev = nullptr;
    for (size_t y = 0u; y < pass_h; ++y) {
        uint8_t* row = raw + y * (stride + 1u);
        const uint8_t filter = row[0];
        uint8_t* cur = row + 1u;
        switch (filter) {
            case 0u:  // None
                break;
            case 1u:  // Sub
                for (size_t x = bpp; x < stride; ++x) {
                    cur[x] = static_cast<uint8_t>(cur[x] + cur[x - bpp]);
                }
                break;
            case 2u:  // Up
                if (prev) {
                    for (size_t x = 0u; x < stride; ++x) {
                        cur[x] = static_cast<uint8_t>(cur[x] + prev[x]);
                    }
                }
                break;
            case 3u:  // Average
                for (size_t x = 0u; x < stride; ++x) {
                    const uint32_t a = (x >= bpp) ? static_cast<uint32_t>(cur[x - bpp]) : 0u;
                    const uint32_t b = prev ? static_cast<uint32_t>(prev[x]) : 0u;
                    cur[x] = static_cast<uint8_t>(cur[x] + ((a + b) >> 1));
                }
                break;
            case 4u:  // Paeth
                for (size_t x = 0u; x < stride; ++x) {
                    const uint8_t a = (x >= bpp) ? cur[x - bpp] : 0u;
                    const uint8_t b = prev ? prev[x] : 0u;
                    const uint8_t c = (prev && x >= bpp) ? prev[x - bpp] : 0u;
                    cur[x] = static_cast<uint8_t>(cur[x] + paeth_predictor(a, b, c));
                }
                break;
            default:
                return false;
        }
        prev = cur;
    }
    return true;
}

struct PaletteAndTrns {
    uint32_t palette[256]{};
    uint32_t palette_count = 0u;
    bool has_gray_trns = false;
    uint16_t gray_trns = 0u;
    bool has_rgb_trns = false;
    uint16_t rgb_trns_r = 0u;
    uint16_t rgb_trns_g = 0u;
    uint16_t rgb_trns_b = 0u;
};

void unpack_row_to_rgba(const uint8_t* src,
                        uint32_t pass_w,
                        uint32_t img_w,
                        uint32_t dst_x0,
                        uint32_t dst_dx,
                        uint32_t dst_y,
                        uint8_t color_type,
                        uint8_t bit_depth,
                        const PaletteAndTrns& pt,
                        uint32_t* out_rgba) noexcept {
    uint32_t* dst_row = out_rgba + static_cast<size_t>(dst_y) * img_w;
    if (color_type == 6u) {
        if (bit_depth == 8u) {
            for (uint32_t x = 0u; x < pass_w; ++x) {
                const uint8_t* p = src + static_cast<size_t>(x) * 4u;
                dst_row[dst_x0 + x * dst_dx] = pack_rgba(p[0], p[1], p[2], p[3]);
            }
        } else {
            for (uint32_t x = 0u; x < pass_w; ++x) {
                const uint8_t* p = src + static_cast<size_t>(x) * 8u;
                dst_row[dst_x0 + x * dst_dx] = pack_rgba(p[0], p[2], p[4], p[6]);
            }
        }
        return;
    }

    if (color_type == 2u) {
        if (bit_depth == 8u) {
            for (uint32_t x = 0u; x < pass_w; ++x) {
                const uint8_t* p = src + static_cast<size_t>(x) * 3u;
                uint8_t a = 255u;
                if (pt.has_rgb_trns &&
                    p[0] == static_cast<uint8_t>(pt.rgb_trns_r) &&
                    p[1] == static_cast<uint8_t>(pt.rgb_trns_g) &&
                    p[2] == static_cast<uint8_t>(pt.rgb_trns_b)) {
                    a = 0u;
                }
                dst_row[dst_x0 + x * dst_dx] = pack_rgba(p[0], p[1], p[2], a);
            }
        } else {
            for (uint32_t x = 0u; x < pass_w; ++x) {
                const uint8_t* p = src + static_cast<size_t>(x) * 6u;
                const uint16_t r16 = read_be16(p);
                const uint16_t g16 = read_be16(p + 2u);
                const uint16_t b16 = read_be16(p + 4u);
                uint8_t a = 255u;
                if (pt.has_rgb_trns && r16 == pt.rgb_trns_r && g16 == pt.rgb_trns_g && b16 == pt.rgb_trns_b) {
                    a = 0u;
                }
                dst_row[dst_x0 + x * dst_dx] = pack_rgba(p[0], p[2], p[4], a);
            }
        }
        return;
    }

    if (color_type == 4u) {
        if (bit_depth == 8u) {
            for (uint32_t x = 0u; x < pass_w; ++x) {
                const uint8_t g = src[static_cast<size_t>(x) * 2u];
                const uint8_t a = src[static_cast<size_t>(x) * 2u + 1u];
                dst_row[dst_x0 + x * dst_dx] = pack_rgba(g, g, g, a);
            }
        } else {
            for (uint32_t x = 0u; x < pass_w; ++x) {
                const uint8_t g = src[static_cast<size_t>(x) * 4u];
                const uint8_t a = src[static_cast<size_t>(x) * 4u + 2u];
                dst_row[dst_x0 + x * dst_dx] = pack_rgba(g, g, g, a);
            }
        }
        return;
    }

    if (color_type == 3u) {
        const uint8_t mask = static_cast<uint8_t>((1u << bit_depth) - 1u);
        for (uint32_t x = 0u; x < pass_w; ++x) {
            uint8_t idx = 0u;
            if (bit_depth == 8u) {
                idx = src[x];
            } else {
                const size_t bit_pos = static_cast<size_t>(x) * bit_depth;
                const uint8_t byte = src[bit_pos >> 3];
                const uint32_t shift = 8u - bit_depth - static_cast<uint32_t>(bit_pos & 7u);
                idx = static_cast<uint8_t>((byte >> shift) & mask);
            }
            dst_row[dst_x0 + x * dst_dx] = (idx < pt.palette_count) ? pt.palette[idx] : 0xFF000000u;
        }
        return;
    }

    // color_type == 0 (Grayscale)
    if (bit_depth == 16u) {
        for (uint32_t x = 0u; x < pass_w; ++x) {
            const uint8_t* p = src + static_cast<size_t>(x) * 2u;
            const uint16_t g16 = read_be16(p);
            const uint8_t a = (pt.has_gray_trns && g16 == pt.gray_trns) ? 0u : 255u;
            dst_row[dst_x0 + x * dst_dx] = pack_rgba(p[0], p[0], p[0], a);
        }
    } else if (bit_depth == 8u) {
        for (uint32_t x = 0u; x < pass_w; ++x) {
            const uint8_t g = src[x];
            const uint8_t a = (pt.has_gray_trns && g == static_cast<uint8_t>(pt.gray_trns)) ? 0u : 255u;
            dst_row[dst_x0 + x * dst_dx] = pack_rgba(g, g, g, a);
        }
    } else {
        const uint8_t mask = static_cast<uint8_t>((1u << bit_depth) - 1u);
        for (uint32_t x = 0u; x < pass_w; ++x) {
            const size_t bit_pos = static_cast<size_t>(x) * bit_depth;
            const uint8_t byte = src[bit_pos >> 3];
            const uint32_t shift = 8u - bit_depth - static_cast<uint32_t>(bit_pos & 7u);
            const uint8_t raw_g = static_cast<uint8_t>((byte >> shift) & mask);
            const uint8_t g = scale_subbyte_gray(raw_g, bit_depth);
            const uint8_t a = (pt.has_gray_trns && raw_g == static_cast<uint8_t>(pt.gray_trns)) ? 0u : 255u;
            dst_row[dst_x0 + x * dst_dx] = pack_rgba(g, g, g, a);
        }
    }
}

}  // namespace

bool parse_png_header(const uint8_t* png_data, size_t png_size, PngInfo& out_info) noexcept {
    out_info = PngInfo{};
    if (!png_data || png_size < 33u) {
        return false;
    }
    if (std::memcmp(png_data, kPngSignature, sizeof(kPngSignature)) != 0) {
        return false;
    }
    const uint32_t ihdr_len = read_be32(png_data + 8u);
    if (ihdr_len != 13u || std::memcmp(png_data + 12u, "IHDR", 4u) != 0) {
        return false;
    }
    const uint8_t* ihdr = png_data + 16u;
    const uint32_t width = read_be32(ihdr + 0u);
    const uint32_t height = read_be32(ihdr + 4u);
    const uint8_t bit_depth = ihdr[8];
    const uint8_t color_type = ihdr[9];
    const uint8_t compression = ihdr[10];
    const uint8_t filter = ihdr[11];
    const uint8_t interlace = ihdr[12];

    if (width == 0u || height == 0u || width > kMaxPngDim || height > kMaxPngDim) {
        return false;
    }
    if (compression != 0u || filter != 0u || (interlace != 0u && interlace != 1u)) {
        return false;
    }
    if (!valid_color_and_depth(color_type, bit_depth)) {
        return false;
    }

    out_info.width = width;
    out_info.height = height;
    out_info.bit_depth = bit_depth;
    out_info.color_type = color_type;
    out_info.interlace = interlace;
    return true;
}

bool decode_png_rgba(const uint8_t* png_data,
                     size_t png_size,
                     uint32_t* out_rgba,
                     size_t out_pixel_cap,
                     uint8_t* scratch,
                     size_t scratch_cap,
                     PngInfo& out_info) noexcept {
    if (!parse_png_header(png_data, png_size, out_info)) {
        return false;
    }
    if (!out_rgba || !scratch || scratch_cap < 64u) {
        return false;
    }
    const size_t total_pixels = static_cast<size_t>(out_info.width) * static_cast<size_t>(out_info.height);
    if (total_pixels == 0u || total_pixels > out_pixel_cap) {
        return false;
    }

    PaletteAndTrns pt{};
    size_t idat_total = 0u;
    size_t pos = 8u;
    bool seen_iend = false;

    // Pass 1: parse PLTE/tRNS and concatenate IDAT payload into scratch[0..idat_total).
    while (pos + 12u <= png_size) {
        const uint32_t chunk_len = read_be32(png_data + pos);
        const uint8_t* type = png_data + pos + 4u;
        const uint8_t* data = png_data + pos + 8u;
        if (static_cast<size_t>(chunk_len) > png_size - (pos + 12u)) {
            return false;
        }

        if (std::memcmp(type, "PLTE", 4u) == 0) {
            if ((chunk_len % 3u) != 0u || chunk_len > 256u * 3u) {
                return false;
            }
            pt.palette_count = chunk_len / 3u;
            for (uint32_t i = 0u; i < pt.palette_count; ++i) {
                pt.palette[i] = pack_rgba(data[i * 3u + 0u], data[i * 3u + 1u], data[i * 3u + 2u], 255u);
            }
        } else if (std::memcmp(type, "tRNS", 4u) == 0) {
            if (out_info.color_type == 3u) {
                const uint32_t n = (chunk_len < pt.palette_count) ? chunk_len : pt.palette_count;
                for (uint32_t i = 0u; i < n; ++i) {
                    pt.palette[i] = (pt.palette[i] & 0x00FFFFFFu) | (static_cast<uint32_t>(data[i]) << 24);
                }
            } else if (out_info.color_type == 0u && chunk_len >= 2u) {
                pt.has_gray_trns = true;
                pt.gray_trns = read_be16(data);
            } else if (out_info.color_type == 2u && chunk_len >= 6u) {
                pt.has_rgb_trns = true;
                pt.rgb_trns_r = read_be16(data + 0u);
                pt.rgb_trns_g = read_be16(data + 2u);
                pt.rgb_trns_b = read_be16(data + 4u);
            }
        } else if (std::memcmp(type, "IDAT", 4u) == 0) {
            if (chunk_len > scratch_cap - idat_total) {
                return false;
            }
            if (chunk_len > 0u) {
                std::memcpy(scratch + idat_total, data, chunk_len);
                idat_total += chunk_len;
            }
        } else if (std::memcmp(type, "IEND", 4u) == 0) {
            seen_iend = true;
            break;
        }

        pos += 12u + static_cast<size_t>(chunk_len);
    }

    if (!seen_iend || idat_total < 6u) {
        return false;
    }
    if (out_info.color_type == 3u && pt.palette_count == 0u) {
        return false;
    }

    // Validate RFC 1950 zlib header at scratch[0..2) and inflate raw DEFLATE stream into remaining scratch.
    const uint8_t cmf = scratch[0];
    const uint8_t flg = scratch[1];
    if ((cmf & 0x0Fu) != 8u) {
        return false;
    }
    if ((((static_cast<uint32_t>(cmf) << 8) | static_cast<uint32_t>(flg)) % 31u) != 0u) {
        return false;
    }
    if ((flg & 0x20u) != 0u) {
        return false;  // Preset dictionary not supported in standard PNG.
    }

    const size_t raw_off = (idat_total + 15u) & ~static_cast<size_t>(15u);
    if (raw_off >= scratch_cap) {
        return false;
    }
    uint8_t* raw_buf = scratch + raw_off;
    const size_t raw_cap = scratch_cap - raw_off;

    size_t raw_len = 0u;
    if (!inflate_raw(scratch + 2u, idat_total - 6u, raw_buf, raw_cap, &raw_len)) {
        return false;
    }

    const uint32_t channels = channels_for_color_type(out_info.color_type);
    const size_t bits_per_px = static_cast<size_t>(channels) * static_cast<size_t>(out_info.bit_depth);
    const size_t bpp = (bits_per_px + 7u) / 8u;

    if (out_info.interlace == 0u) {
        const size_t stride = (static_cast<size_t>(out_info.width) * bits_per_px + 7u) / 8u;
        const size_t expected = static_cast<size_t>(out_info.height) * (stride + 1u);
        if (raw_len < expected) {
            return false;
        }
        if (!unfilter_pass(raw_buf, out_info.height, stride, bpp)) {
            return false;
        }
        for (uint32_t y = 0u; y < out_info.height; ++y) {
            const uint8_t* row_data = raw_buf + static_cast<size_t>(y) * (stride + 1u) + 1u;
            unpack_row_to_rgba(
                row_data, out_info.width, out_info.width, 0u, 1u, y, out_info.color_type, out_info.bit_depth, pt, out_rgba);
        }
        return true;
    }

    // Adam7 interlacing (7 progressive passes).
    constexpr uint32_t kX0[7] = {0u, 4u, 0u, 2u, 0u, 1u, 0u};
    constexpr uint32_t kY0[7] = {0u, 0u, 4u, 0u, 2u, 0u, 1u};
    constexpr uint32_t kDX[7] = {8u, 8u, 4u, 4u, 2u, 2u, 1u};
    constexpr uint32_t kDY[7] = {8u, 8u, 8u, 4u, 4u, 2u, 2u};

    size_t cursor = 0u;
    for (uint32_t pass = 0u; pass < 7u; ++pass) {
        if (out_info.width <= kX0[pass] || out_info.height <= kY0[pass]) {
            continue;
        }
        const uint32_t pass_w = (out_info.width - kX0[pass] + kDX[pass] - 1u) / kDX[pass];
        const uint32_t pass_h = (out_info.height - kY0[pass] + kDY[pass] - 1u) / kDY[pass];
        const size_t stride = (static_cast<size_t>(pass_w) * bits_per_px + 7u) / 8u;
        const size_t pass_bytes = static_cast<size_t>(pass_h) * (stride + 1u);
        if (pass_bytes > raw_len - cursor) {
            return false;
        }
        uint8_t* pass_raw = raw_buf + cursor;
        if (!unfilter_pass(pass_raw, pass_h, stride, bpp)) {
            return false;
        }
        for (uint32_t py = 0u; py < pass_h; ++py) {
            const uint8_t* row_data = pass_raw + static_cast<size_t>(py) * (stride + 1u) + 1u;
            unpack_row_to_rgba(row_data,
                               pass_w,
                               out_info.width,
                               kX0[pass],
                               kDX[pass],
                               kY0[pass] + py * kDY[pass],
                               out_info.color_type,
                               out_info.bit_depth,
                               pt,
                               out_rgba);
        }
        cursor += pass_bytes;
    }
    return true;
}

}  // namespace p5psp::core
