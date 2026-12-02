#include "core/loader/deflate.hpp"

#include <array>
#include <cstring>

namespace p5psp::core {

namespace {

constexpr size_t kMaxCodes = 320u;
constexpr size_t kMaxBits = 15u;

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0u;
    size_t byte_pos = 0u;
    uint32_t bit_buf = 0u;
    int bit_count = 0;

    bool ensure(int n) noexcept {
        while (bit_count < n) {
            if (byte_pos >= size) {
                return false;
            }
            bit_buf |= static_cast<uint32_t>(data[byte_pos++]) << bit_count;
            bit_count += 8;
        }
        return true;
    }

    bool read_bits(int n, uint32_t& out) noexcept {
        if (!ensure(n)) {
            return false;
        }
        out = bit_buf & ((1u << n) - 1u);
        bit_buf >>= n;
        bit_count -= n;
        return true;
    }

    void align_byte() noexcept {
        const int drop = bit_count & 7;
        bit_buf >>= drop;
        bit_count -= drop;
    }

    bool read_bytes(uint8_t* dst, size_t n) noexcept {
        align_byte();
        while (n > 0u && bit_count >= 8) {
            *dst++ = static_cast<uint8_t>(bit_buf & 0xFFu);
            bit_buf >>= 8;
            bit_count -= 8;
            --n;
        }
        if (byte_pos + n > size) {
            return false;
        }
        if (n > 0u) {
            std::memcpy(dst, data + byte_pos, n);
            byte_pos += n;
        }
        return true;
    }
};

struct HuffmanTree {
    std::array<uint16_t, kMaxBits + 1u> count{};
    std::array<uint16_t, kMaxCodes> symbols{};

    bool build(const uint8_t* lengths, size_t num_syms) noexcept {
        if (num_syms > kMaxCodes) {
            return false;
        }
        count.fill(0u);
        for (size_t i = 0u; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits) {
                return false;
            }
            ++count[lengths[i]];
        }
        if (count[0] == num_syms) {
            return true;
        }

        int left = 1;
        for (size_t len = 1u; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= static_cast<int>(count[len]);
            if (left < 0) {
                return false;
            }
        }

        std::array<uint16_t, kMaxBits + 1u> offs{};
        for (size_t len = 1u; len < kMaxBits; ++len) {
            offs[len + 1u] = static_cast<uint16_t>(offs[len] + count[len]);
        }
        for (size_t sym = 0u; sym < num_syms; ++sym) {
            if (lengths[sym] != 0u) {
                symbols[offs[lengths[sym]]++] = static_cast<uint16_t>(sym);
            }
        }
        return true;
    }

    bool decode(BitReader& br, uint16_t& out_sym) const noexcept {
        int code = 0;
        int first = 0;
        int index = 0;
        for (size_t len = 1u; len <= kMaxBits; ++len) {
            uint32_t bit = 0u;
            if (!br.read_bits(1, bit)) {
                return false;
            }
            code |= static_cast<int>(bit);
            const int c = static_cast<int>(count[len]);
            if (code - c < first) {
                out_sym = symbols[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

void build_fixed_trees(HuffmanTree& litlen, HuffmanTree& dist) noexcept {
    std::array<uint8_t, 288u> lit_lengths{};
    for (size_t i = 0u; i <= 143u; ++i) lit_lengths[i] = 8u;
    for (size_t i = 144u; i <= 255u; ++i) lit_lengths[i] = 9u;
    for (size_t i = 256u; i <= 279u; ++i) lit_lengths[i] = 7u;
    for (size_t i = 280u; i <= 287u; ++i) lit_lengths[i] = 8u;
    (void)litlen.build(lit_lengths.data(), lit_lengths.size());

    std::array<uint8_t, 32u> dist_lengths{};
    dist_lengths.fill(5u);
    (void)dist.build(dist_lengths.data(), dist_lengths.size());
}

bool decode_dynamic_trees(BitReader& br, HuffmanTree& litlen, HuffmanTree& dist) noexcept {
    static constexpr std::array<uint8_t, 19u> kCodeOrder{{
        16u, 17u, 18u, 0u, 8u, 7u, 9u, 6u, 10u, 5u, 11u, 4u, 12u, 3u, 13u, 2u, 14u, 1u, 15u
    }};

    uint32_t hlit = 0u;
    uint32_t hdist = 0u;
    uint32_t hclen = 0u;
    if (!br.read_bits(5, hlit) || !br.read_bits(5, hdist) || !br.read_bits(4, hclen)) {
        return false;
    }
    const size_t nlit = static_cast<size_t>(hlit) + 257u;
    const size_t ndist = static_cast<size_t>(hdist) + 1u;
    const size_t nclen = static_cast<size_t>(hclen) + 4u;
    if (nlit > 286u || ndist > 30u || nclen > 19u) {
        return false;
    }

    std::array<uint8_t, 19u> clen_lens{};
    for (size_t i = 0u; i < nclen; ++i) {
        uint32_t v = 0u;
        if (!br.read_bits(3, v)) {
            return false;
        }
        clen_lens[kCodeOrder[i]] = static_cast<uint8_t>(v);
    }

    HuffmanTree clen_tree{};
    if (!clen_tree.build(clen_lens.data(), 19u)) {
        return false;
    }

    std::array<uint8_t, 320u> lens{};
    size_t idx = 0u;
    const size_t total = nlit + ndist;
    while (idx < total) {
        uint16_t sym = 0u;
        if (!clen_tree.decode(br, sym)) {
            return false;
        }
        if (sym < 16u) {
            lens[idx++] = static_cast<uint8_t>(sym);
        } else {
            uint8_t rep_val = 0u;
            uint32_t extra = 0u;
            size_t rep_count = 0u;
            if (sym == 16u) {
                if (idx == 0u || !br.read_bits(2, extra)) {
                    return false;
                }
                rep_val = lens[idx - 1u];
                rep_count = 3u + extra;
            } else if (sym == 17u) {
                if (!br.read_bits(3, extra)) {
                    return false;
                }
                rep_count = 3u + extra;
            } else if (sym == 18u) {
                if (!br.read_bits(7, extra)) {
                    return false;
                }
                rep_count = 11u + extra;
            } else {
                return false;
            }
            if (idx + rep_count > total) {
                return false;
            }
            for (size_t k = 0u; k < rep_count; ++k) {
                lens[idx++] = rep_val;
            }
        }
    }
    return litlen.build(lens.data(), nlit) && dist.build(lens.data() + nlit, ndist);
}

bool decode_huffman_block(BitReader& br,
                          const HuffmanTree& litlen,
                          const HuffmanTree& dist,
                          uint8_t* dst,
                          size_t dst_cap,
                          size_t& out_pos) noexcept {
    static constexpr std::array<uint16_t, 29u> kLenBase{{
        3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 13u, 15u, 17u, 19u, 23u, 27u, 31u,
        35u, 43u, 51u, 59u, 67u, 83u, 99u, 115u, 131u, 163u, 195u, 227u, 258u
    }};
    static constexpr std::array<uint8_t, 29u> kLenExtra{{
        0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 1u, 1u, 1u, 2u, 2u, 2u, 2u,
        3u, 3u, 3u, 3u, 4u, 4u, 4u, 4u, 5u, 5u, 5u, 5u, 0u
    }};
    static constexpr std::array<uint16_t, 30u> kDistBase{{
        1u, 2u, 3u, 4u, 5u, 7u, 9u, 13u, 17u, 25u, 33u, 49u, 65u, 97u, 129u, 193u,
        257u, 385u, 513u, 769u, 1025u, 1537u, 2049u, 3073u, 4097u, 6145u, 8193u, 12289u, 16385u, 24577u
    }};
    static constexpr std::array<uint8_t, 30u> kDistExtra{{
        0u, 0u, 0u, 0u, 1u, 1u, 2u, 2u, 3u, 3u, 4u, 4u, 5u, 5u, 6u, 6u,
        7u, 7u, 8u, 8u, 9u, 9u, 10u, 10u, 11u, 11u, 12u, 12u, 13u, 13u
    }};

    for (;;) {
        uint16_t sym = 0u;
        if (!litlen.decode(br, sym)) {
            return false;
        }
        if (sym < 256u) {
            if (out_pos >= dst_cap) {
                return false;
            }
            dst[out_pos++] = static_cast<uint8_t>(sym);
        } else if (sym == 256u) {
            return true;
        } else {
            const size_t lidx = static_cast<size_t>(sym - 257u);
            if (lidx >= kLenBase.size()) {
                return false;
            }
            uint32_t extra = 0u;
            if (kLenExtra[lidx] > 0u && !br.read_bits(kLenExtra[lidx], extra)) {
                return false;
            }
            const size_t length = static_cast<size_t>(kLenBase[lidx]) + extra;

            uint16_t dsym = 0u;
            if (!dist.decode(br, dsym) || dsym >= kDistBase.size()) {
                return false;
            }
            uint32_t dextra = 0u;
            if (kDistExtra[dsym] > 0u && !br.read_bits(kDistExtra[dsym], dextra)) {
                return false;
            }
            const size_t distance = static_cast<size_t>(kDistBase[dsym]) + dextra;
            if (distance == 0u || distance > out_pos || out_pos + length > dst_cap) {
                return false;
            }
            for (size_t k = 0u; k < length; ++k) {
                dst[out_pos] = dst[out_pos - distance];
                ++out_pos;
            }
        }
    }
}

}  // namespace

bool inflate_raw(const uint8_t* src,
                 size_t src_len,
                 uint8_t* dst,
                 size_t dst_cap,
                 size_t* out_len) noexcept {
    if (out_len) {
        *out_len = 0u;
    }
    if (!src || !dst) {
        return false;
    }

    BitReader br{src, src_len};
    size_t out_pos = 0u;

    uint32_t bfinal = 0u;
    do {
        uint32_t btype = 0u;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) {
            return false;
        }
        if (btype == 0u) {
            uint8_t hdr[4]{};
            if (!br.read_bytes(hdr, 4u)) {
                return false;
            }
            const uint16_t len = static_cast<uint16_t>(hdr[0]) | (static_cast<uint16_t>(hdr[1]) << 8);
            const uint16_t nlen = static_cast<uint16_t>(hdr[2]) | (static_cast<uint16_t>(hdr[3]) << 8);
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen || out_pos + len > dst_cap) {
                return false;
            }
            if (!br.read_bytes(dst + out_pos, len)) {
                return false;
            }
            out_pos += len;
        } else if (btype == 1u) {
            HuffmanTree litlen{};
            HuffmanTree dist{};
            build_fixed_trees(litlen, dist);
            if (!decode_huffman_block(br, litlen, dist, dst, dst_cap, out_pos)) {
                return false;
            }
        } else if (btype == 2u) {
            HuffmanTree litlen{};
            HuffmanTree dist{};
            if (!decode_dynamic_trees(br, litlen, dist)) {
                return false;
            }
            if (!decode_huffman_block(br, litlen, dist, dst, dst_cap, out_pos)) {
                return false;
            }
        } else {
            return false;
        }
    } while (bfinal == 0u);

    if (out_len) {
        *out_len = out_pos;
    }
    return true;
}

bool inflate_gzip(const uint8_t* src,
                  size_t src_len,
                  uint8_t* dst,
                  size_t dst_cap,
                  size_t* out_len) noexcept {
    if (!src || src_len < 18u || src[0] != 0x1Fu || src[1] != 0x8Bu || src[2] != 0x08u) {
        return false;
    }
    const uint8_t flags = src[3];
    size_t pos = 10u;
    if (flags & 0x04u) {
        if (pos + 2u > src_len) return false;
        const uint16_t xlen = static_cast<uint16_t>(src[pos]) | (static_cast<uint16_t>(src[pos + 1u]) << 8);
        pos += 2u + xlen;
    }
    if (flags & 0x08u) {
        while (pos < src_len && src[pos] != 0u) ++pos;
        ++pos;
    }
    if (flags & 0x10u) {
        while (pos < src_len && src[pos] != 0u) ++pos;
        ++pos;
    }
    if (flags & 0x02u) {
        pos += 2u;
    }
    if (pos + 8u > src_len) {
        return false;
    }
    return inflate_raw(src + pos, src_len - pos - 8u, dst, dst_cap, out_len);
}

}  // namespace p5psp::core