#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

/// Clean-room RFC 1951 raw DEFLATE decompressor (stored, fixed Huffman, dynamic Huffman)
/// plus optional gzip wrapper support, with zero dynamic heap allocation.
[[nodiscard]] bool inflate_raw(const uint8_t* src,
                               size_t src_len,
                               uint8_t* dst,
                               size_t dst_cap,
                               size_t* out_len) noexcept;

[[nodiscard]] bool inflate_gzip(const uint8_t* src,
                                size_t src_len,
                                uint8_t* dst,
                                size_t dst_cap,
                                size_t* out_len) noexcept;

}  // namespace p5psp::core