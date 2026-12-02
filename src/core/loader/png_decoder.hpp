#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

struct PngInfo {
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint8_t bit_depth = 0u;
    uint8_t color_type = 0u;
    uint8_t interlace = 0u;
};

/// Parse PNG file signature and IHDR metadata without decompressing image data.
[[nodiscard]] bool parse_png_header(const uint8_t* png_data, size_t png_size, PngInfo& out_info) noexcept;

/// Clean-room zero-heap PNG decoder built on inflate_raw (RFC 1951).
/// Supports Grayscale, RGB, Indexed (PLTE + tRNS), Gray+Alpha, and RGBA across 1/2/4/8/16-bit depths,
/// all 5 PNG scanline filters, and non-interlaced + Adam7 interlaced images.
/// Output pixels are packed little-endian RGBA8888 (R=bits 0..7, G=8..15, B=16..23, A=24..31).
/// Caller supplies scratch memory (needs >= total IDAT bytes + inflated scanline bytes).
[[nodiscard]] bool decode_png_rgba(const uint8_t* png_data,
                                   size_t png_size,
                                   uint32_t* out_rgba,
                                   size_t out_pixel_cap,
                                   uint8_t* scratch,
                                   size_t scratch_cap,
                                   PngInfo& out_info) noexcept;

}  // namespace p5psp::core
