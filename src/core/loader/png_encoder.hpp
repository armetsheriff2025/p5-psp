#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

/// Clean-room zero-heap PNG encoder (RGB24, RFC 1951 stored deflate blocks, valid CRC32 + Adler32).
/// Input pixels are packed RGBA8888 (R=bits 0..7, G=8..15, B=16..23; alpha ignored).
/// Returns encoded PNG byte size written into out_buf, or 0 if out_cap is insufficient.
[[nodiscard]] size_t encode_png_rgb24(const uint32_t* rgba_pixels,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t stride_pixels,
                                      uint8_t* out_buf,
                                      size_t out_cap) noexcept;

/// Conservative upper-bound byte capacity required for encode_png_rgb24(width, height).
[[nodiscard]] constexpr size_t max_encoded_png_bytes(uint32_t width, uint32_t height) noexcept {
    const size_t raw_bytes = static_cast<size_t>(height) * (1u + static_cast<size_t>(width) * 3u);
    const size_t blocks = (raw_bytes + 65534u) / 65535u;
    return 128u + raw_bytes + blocks * 5u;
}

}  // namespace p5psp::core
