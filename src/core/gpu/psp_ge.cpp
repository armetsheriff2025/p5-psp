#include "core/gpu/psp_ge.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#if defined(__AVX2__)
#include <immintrin.h>
#endif

#include "core/cpu/float_math.hpp"
#include "platform/pal.hpp"

namespace p5psp::gpu {

namespace {

[[nodiscard]] inline uint32_t expand_5_to_8(uint32_t v) noexcept {
    return (v << 3) | (v >> 2);
}

[[nodiscard]] inline uint32_t expand_6_to_8(uint32_t v) noexcept {
    return (v << 2) | (v >> 4);
}

[[nodiscard]] inline uint32_t mul255(uint32_t a, uint32_t b) noexcept {
    return (a * b * 257u + 32768u) >> 16;
}

[[nodiscard]] inline uint32_t lerp_abgr8(uint32_t a, uint32_t b, uint32_t t) noexcept {
    const uint32_t inv = 256u - t;
    const uint32_t rb = (((a & 0x00FF00FFu) * inv + (b & 0x00FF00FFu) * t) >> 8) & 0x00FF00FFu;
    const uint32_t ag = ((((a >> 8) & 0x00FF00FFu) * inv + ((b >> 8) & 0x00FF00FFu) * t) & 0xFF00FF00u);
    return rb | ag;
}

[[nodiscard]] inline uint32_t bilerp_abgr8(uint32_t c00,
                                           uint32_t c10,
                                           uint32_t c01,
                                           uint32_t c11,
                                           uint32_t fx,
                                           uint32_t fy) noexcept {
    return lerp_abgr8(lerp_abgr8(c00, c10, fx), lerp_abgr8(c01, c11, fx), fy);
}

[[nodiscard]] inline uint32_t clamp_u8(int32_t v) noexcept {
    if (v <= 0) return 0u;
    if (v >= 255) return 255u;
    return static_cast<uint32_t>(v);
}

[[nodiscard]] inline float ge_float24(uint32_t arg) noexcept {
    return std::bit_cast<float>(arg << 8);
}

[[nodiscard]] inline uint32_t rgb565_to_abgr8(uint16_t p) noexcept {
    const uint32_t r = expand_5_to_8(p & 0x1Fu);
    const uint32_t g = expand_6_to_8((p >> 5) & 0x3Fu);
    const uint32_t b = expand_5_to_8((p >> 11) & 0x1Fu);
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

[[nodiscard]] inline uint32_t rgba5551_to_abgr8(uint16_t p) noexcept {
    const uint32_t r = expand_5_to_8(p & 0x1Fu);
    const uint32_t g = expand_5_to_8((p >> 5) & 0x1Fu);
    const uint32_t b = expand_5_to_8((p >> 10) & 0x1Fu);
    const uint32_t a = (p & 0x8000u) ? 0xFFu : 0x00u;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

[[nodiscard]] inline uint32_t rgba4444_to_abgr8(uint16_t p) noexcept {
    const uint32_t r = (p & 0xFu) * 17u;
    const uint32_t g = ((p >> 4) & 0xFu) * 17u;
    const uint32_t b = ((p >> 8) & 0xFu) * 17u;
    const uint32_t a = ((p >> 12) & 0xFu) * 17u;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

[[nodiscard]] inline uint32_t abgr8_to_psp_pixel(uint32_t abgr, uint32_t fmt) noexcept {
    const uint32_t r = abgr & 0xFFu;
    const uint32_t g = (abgr >> 8) & 0xFFu;
    const uint32_t b = (abgr >> 16) & 0xFFu;
    const uint32_t a = (abgr >> 24) & 0xFFu;
    switch (fmt & 3u) {
        case 0u:  // RGB565
            return ((r >> 3) & 0x1Fu) | (((g >> 2) & 0x3Fu) << 5) | (((b >> 3) & 0x1Fu) << 11);
        case 1u:  // RGBA5551
            return ((r >> 3) & 0x1Fu) | (((g >> 3) & 0x1Fu) << 5) | (((b >> 3) & 0x1Fu) << 10) |
                   (a >= 128u ? 0x8000u : 0u);
        case 2u:  // RGBA4444
            return ((r >> 4) & 0xFu) | (((g >> 4) & 0xFu) << 4) | (((b >> 4) & 0xFu) << 8) |
                   (((a >> 4) & 0xFu) << 12);
        default:
            return abgr;
    }
}

[[nodiscard]] inline uint32_t psp_pixel_to_abgr8(uint32_t raw, uint32_t fmt) noexcept {
    switch (fmt & 3u) {
        case 0u:
            return rgb565_to_abgr8(static_cast<uint16_t>(raw));
        case 1u:
            return rgba5551_to_abgr8(static_cast<uint16_t>(raw));
        case 2u:
            return rgba4444_to_abgr8(static_cast<uint16_t>(raw));
        default:
            return raw;
    }
}

[[nodiscard]] inline bool compare_func(uint32_t func, uint32_t a, uint32_t b) noexcept {
    switch (func & 7u) {
        case 0u: return false;   // NEVER
        case 1u: return true;    // ALWAYS
        case 2u: return a == b;  // EQUAL
        case 3u: return a != b;  // NOTEQUAL
        case 4u: return a < b;   // LESS
        case 5u: return a <= b;  // LEQUAL
        case 6u: return a > b;   // GREATER
        case 7u: return a >= b;  // GEQUAL
        default: return true;
    }
}

void set_identity_4x3(float m[12]) noexcept {
    m[0] = 1.0f; m[1] = 0.0f; m[2] = 0.0f;
    m[3] = 0.0f; m[4] = 1.0f; m[5] = 0.0f;
    m[6] = 0.0f; m[7] = 0.0f; m[8] = 1.0f;
    m[9] = 0.0f; m[10] = 0.0f; m[11] = 0.0f;
}

void set_identity_4x4(float m[16]) noexcept {
    for (int i = 0; i < 16; ++i) m[i] = 0.0f;
    m[0] = 1.0f; m[5] = 1.0f; m[10] = 1.0f; m[15] = 1.0f;
}

inline void mul_4x3_point(const float m[12], float x, float y, float z,
                          float& ox, float& oy, float& oz) noexcept {
    ox = m[0] * x + m[3] * y + m[6] * z + m[9];
    oy = m[1] * x + m[4] * y + m[7] * z + m[10];
    oz = m[2] * x + m[5] * y + m[8] * z + m[11];
}

inline void mul_4x3_vec(const float m[12], float x, float y, float z,
                        float& ox, float& oy, float& oz) noexcept {
    ox = m[0] * x + m[3] * y + m[6] * z;
    oy = m[1] * x + m[4] * y + m[7] * z;
    oz = m[2] * x + m[5] * y + m[8] * z;
}

inline void mul_4x4_point(const float m[16], float x, float y, float z,
                          float& cx, float& cy, float& cz, float& cw) noexcept {
    cx = m[0] * x + m[4] * y + m[8] * z + m[12];
    cy = m[1] * x + m[5] * y + m[9] * z + m[13];
    cz = m[2] * x + m[6] * y + m[10] * z + m[14];
    cw = m[3] * x + m[7] * y + m[11] * z + m[15];
}

}  // namespace

PspGe::VertexLayout PspGe::compute_vertex_layout(uint32_t vtype) noexcept {
    static constexpr uint32_t kSizeMap[4] = {0u, 1u, 2u, 4u};
    VertexLayout l{};
    l.tex_fmt = vtype & 3u;
    l.col_fmt = (vtype >> 2) & 7u;
    l.nrm_fmt = (vtype >> 5) & 3u;
    l.pos_fmt = (vtype >> 7) & 3u;
    l.wgt_fmt = (vtype >> 9) & 3u;
    l.idx_fmt = (vtype >> 11) & 3u;
    l.wgt_cnt = ((vtype >> 14) & 7u) + 1u;
    l.morph_cnt = ((vtype >> 18) & 7u) + 1u;
    l.through_2d = ((vtype >> 23) & 1u) != 0u;

    const uint32_t wgt_sz = kSizeMap[l.wgt_fmt];
    const uint32_t tex_sz = kSizeMap[l.tex_fmt];
    const uint32_t nrm_sz = kSizeMap[l.nrm_fmt];
    const uint32_t pos_sz = kSizeMap[l.pos_fmt];

    uint32_t off = 0u;
    uint32_t max_align = 1u;
    if (wgt_sz != 0u) {
        l.wgt_off = off;
        off += wgt_sz * l.wgt_cnt;
        max_align = std::max(max_align, wgt_sz);
    }
    if (tex_sz != 0u) {
        off = (off + tex_sz - 1u) / tex_sz * tex_sz;
        l.tex_off = off;
        off += tex_sz * 2u;
        max_align = std::max(max_align, tex_sz);
    }
    if (l.col_fmt != 0u) {
        const uint32_t csize = (l.col_fmt == 7u) ? 4u : 2u;
        off = (off + csize - 1u) / csize * csize;
        l.col_off = off;
        off += csize;
        max_align = std::max(max_align, csize);
    }
    if (nrm_sz != 0u) {
        off = (off + nrm_sz - 1u) / nrm_sz * nrm_sz;
        l.nrm_off = off;
        off += nrm_sz * 3u;
        max_align = std::max(max_align, nrm_sz);
    }
    if (pos_sz != 0u) {
        off = (off + pos_sz - 1u) / pos_sz * pos_sz;
        l.pos_off = off;
        off += pos_sz * 3u;
        max_align = std::max(max_align, pos_sz);
    }
    l.single_stride = (off + max_align - 1u) / max_align * max_align;
    l.stride = l.single_stride * (l.through_2d ? 1u : l.morph_cnt);
    return l;
}

namespace {

[[nodiscard]] inline uint32_t read_vertex_color(const core::PspMemory& mem,
                                                uint32_t addr,
                                                uint32_t col_fmt,
                                                uint32_t default_abgr) noexcept {
    switch (col_fmt) {
        case 4u: return rgb565_to_abgr8(mem.read16(addr));
        case 5u: return rgba5551_to_abgr8(mem.read16(addr));
        case 6u: return rgba4444_to_abgr8(mem.read16(addr));
        case 7u: return mem.read32(addr);
        default: return default_abgr;
    }
}

[[nodiscard]] inline uint32_t read_tex_u8(const core::PspMemory& mem,
                                          const uint8_t* ptr,
                                          uint32_t limit,
                                          uint32_t base_addr,
                                          uint32_t off) noexcept {
    if (ptr && off < limit) [[likely]] {
        return ptr[off];
    }
    return mem.read8(base_addr + off);
}

[[nodiscard]] inline uint16_t read_tex_u16(const core::PspMemory& mem,
                                           const uint8_t* ptr,
                                           uint32_t limit,
                                           uint32_t base_addr,
                                           uint32_t off) noexcept {
    if (ptr && off + 2u <= limit) [[likely]] {
        uint16_t v = 0u;
        std::memcpy(&v, ptr + off, 2u);
        return v;
    }
    return mem.read16(base_addr + off);
}

[[nodiscard]] inline uint32_t read_tex_u32(const core::PspMemory& mem,
                                           const uint8_t* ptr,
                                           uint32_t limit,
                                           uint32_t base_addr,
                                           uint32_t off) noexcept {
    if (ptr && off + 4u <= limit) [[likely]] {
        uint32_t v = 0u;
        std::memcpy(&v, ptr + off, 4u);
        return v;
    }
    return mem.read32(base_addr + off);
}

[[nodiscard]] inline uint32_t decode_dxt_color_block(uint32_t color_bits,
                                                     uint16_t c0,
                                                     uint16_t c1,
                                                     uint32_t sub_x,
                                                     uint32_t sub_y,
                                                     bool dxt1_punchthrough) noexcept {
    const uint32_t r0 = expand_5_to_8((c0 >> 11) & 0x1Fu);
    const uint32_t g0 = expand_6_to_8((c0 >> 5) & 0x3Fu);
    const uint32_t b0 = expand_5_to_8(c0 & 0x1Fu);
    const uint32_t r1 = expand_5_to_8((c1 >> 11) & 0x1Fu);
    const uint32_t g1 = expand_6_to_8((c1 >> 5) & 0x3Fu);
    const uint32_t b1 = expand_5_to_8(c1 & 0x1Fu);

    const uint32_t code = (color_bits >> ((sub_y * 4u + sub_x) * 2u)) & 3u;
    uint32_t r = 0u, g = 0u, b = 0u, a = 255u;
    if (code == 0u) {
        r = r0; g = g0; b = b0;
    } else if (code == 1u) {
        r = r1; g = g1; b = b1;
    } else if (!dxt1_punchthrough || c0 > c1) {
        if (code == 2u) {
            r = (2u * r0 + r1) / 3u;
            g = (2u * g0 + g1) / 3u;
            b = (2u * b0 + b1) / 3u;
        } else {
            r = (r0 + 2u * r1) / 3u;
            g = (g0 + 2u * g1) / 3u;
            b = (b0 + 2u * b1) / 3u;
        }
    } else {
        if (code == 2u) {
            r = (r0 + r1) >> 1;
            g = (g0 + g1) >> 1;
            b = (b0 + b1) >> 1;
        } else {
            r = 0u; g = 0u; b = 0u; a = 0u;
        }
    }
    return (a << 24) | (b << 16) | (g << 8) | r;
}

[[nodiscard]] inline uint32_t combine_tex_func(uint32_t tex_abgr,
                                               uint32_t vert_abgr,
                                               uint32_t tex_func,
                                               uint32_t tex_env_color) noexcept {
    const uint32_t txf = tex_func & 7u;
    const bool tcc = (tex_func & 0x100u) != 0u;
    const bool cd = (tex_func & 0x10000u) != 0u;
    if (!cd) {
        if (txf == 3u) {
            return tcc ? tex_abgr : ((tex_abgr & 0x00FFFFFFu) | (vert_abgr & 0xFF000000u));
        }
        if (txf == 0u && vert_abgr == 0xFFFFFFFFu) {
            return tcc ? tex_abgr : (tex_abgr | 0xFF000000u);
        }
    }

    const uint32_t tr = tex_abgr & 0xFFu;
    const uint32_t tg = (tex_abgr >> 8) & 0xFFu;
    const uint32_t tb = (tex_abgr >> 16) & 0xFFu;
    const uint32_t ta = (tex_abgr >> 24) & 0xFFu;

    const uint32_t vr = vert_abgr & 0xFFu;
    const uint32_t vg = (vert_abgr >> 8) & 0xFFu;
    const uint32_t vb = (vert_abgr >> 16) & 0xFFu;
    const uint32_t va = (vert_abgr >> 24) & 0xFFu;

    uint32_t r = vr, g = vg, b = vb, a = va;
    switch (txf) {
        case 0u:  // MODULATE
            r = mul255(tr, vr);
            g = mul255(tg, vg);
            b = mul255(tb, vb);
            a = tcc ? mul255(ta, va) : va;
            break;
        case 1u:  // DECAL
            if (!tcc) {
                r = tr; g = tg; b = tb;
            } else {
                const uint32_t inv_ta = 255u - ta;
                r = mul255(vr, inv_ta) + mul255(tr, ta);
                g = mul255(vg, inv_ta) + mul255(tg, ta);
                b = mul255(vb, inv_ta) + mul255(tb, ta);
            }
            a = va;
            break;
        case 2u: {  // BLEND
            const uint32_t er = tex_env_color & 0xFFu;
            const uint32_t eg = (tex_env_color >> 8) & 0xFFu;
            const uint32_t eb = (tex_env_color >> 16) & 0xFFu;
            r = mul255(vr, 255u - tr) + mul255(er, tr);
            g = mul255(vg, 255u - tg) + mul255(eg, tg);
            b = mul255(vb, 255u - tb) + mul255(eb, tb);
            a = tcc ? mul255(ta, va) : va;
            break;
        }
        case 3u:  // REPLACE
            r = tr; g = tg; b = tb;
            a = tcc ? ta : va;
            break;
        case 4u:  // ADD
            r = std::min(255u, tr + vr);
            g = std::min(255u, tg + vg);
            b = std::min(255u, tb + vb);
            a = tcc ? mul255(ta, va) : va;
            break;
        default:
            r = tr; g = tg; b = tb;
            a = tcc ? ta : va;
            break;
    }

    if (cd) {
        r = std::min(255u, r << 1);
        g = std::min(255u, g << 1);
        b = std::min(255u, b << 1);
    }
    return (std::min(255u, a) << 24) | (std::min(255u, b) << 16) |
           (std::min(255u, g) << 8) | std::min(255u, r);
}

inline void resolve_blend_factor(uint32_t factor,
                                 bool is_src,
                                 uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa,
                                 uint32_t dr, uint32_t dg, uint32_t db, uint32_t da,
                                 uint32_t fix_rgb,
                                 uint32_t& fr, uint32_t& fg, uint32_t& fb) noexcept {
    switch (factor & 0xFu) {
        case 0u:
            if (is_src) { fr = dr; fg = dg; fb = db; }
            else { fr = sr; fg = sg; fb = sb; }
            break;
        case 1u:
            if (is_src) { fr = 255u - dr; fg = 255u - dg; fb = 255u - db; }
            else { fr = 255u - sr; fg = 255u - sg; fb = 255u - sb; }
            break;
        case 2u:
            fr = fg = fb = sa;
            break;
        case 3u:
            fr = fg = fb = 255u - sa;
            break;
        case 4u:
            fr = fg = fb = da;
            break;
        case 5u:
            fr = fg = fb = 255u - da;
            break;
        case 6u:
            fr = fg = fb = std::min(255u, sa << 1);
            break;
        case 7u:
            fr = fg = fb = 255u - std::min(255u, sa << 1);
            break;
        case 8u:
            fr = fg = fb = std::min(255u, da << 1);
            break;
        case 9u:
            fr = fg = fb = 255u - std::min(255u, da << 1);
            break;
        case 10u:
        default:
            fr = fix_rgb & 0xFFu;
            fg = (fix_rgb >> 8) & 0xFFu;
            fb = (fix_rgb >> 16) & 0xFFu;
            break;
    }
}

[[nodiscard]] inline uint32_t apply_alpha_blend(uint32_t src_abgr,
                                                uint32_t dst_abgr,
                                                uint32_t blend_reg,
                                                uint32_t fix_a,
                                                uint32_t fix_b) noexcept {
    const uint32_t sr = src_abgr & 0xFFu;
    const uint32_t sg = (src_abgr >> 8) & 0xFFu;
    const uint32_t sb = (src_abgr >> 16) & 0xFFu;
    const uint32_t sa = (src_abgr >> 24) & 0xFFu;

    const uint32_t dr = dst_abgr & 0xFFu;
    const uint32_t dg = (dst_abgr >> 8) & 0xFFu;
    const uint32_t db = (dst_abgr >> 16) & 0xFFu;
    const uint32_t da = (dst_abgr >> 24) & 0xFFu;

    const uint32_t op = (blend_reg >> 8) & 7u;
    if (op == 3u) {  // MIN
        return (sa << 24) | (std::min(sb, db) << 16) | (std::min(sg, dg) << 8) | std::min(sr, dr);
    }
    if (op == 4u) {  // MAX
        return (sa << 24) | (std::max(sb, db) << 16) | (std::max(sg, dg) << 8) | std::max(sr, dr);
    }
    if (op == 5u) {  // ABS
        const uint32_t rr = (sr >= dr) ? (sr - dr) : (dr - sr);
        const uint32_t rg = (sg >= dg) ? (sg - dg) : (dg - sg);
        const uint32_t rb = (sb >= db) ? (sb - db) : (db - sb);
        return (sa << 24) | (rb << 16) | (rg << 8) | rr;
    }

    uint32_t sfr = 255u, sfg = 255u, sfb = 255u;
    uint32_t dfr = 0u, dfg = 0u, dfb = 0u;
    resolve_blend_factor(blend_reg & 0xFu, true, sr, sg, sb, sa, dr, dg, db, da, fix_a, sfr, sfg, sfb);
    resolve_blend_factor((blend_reg >> 4) & 0xFu, false, sr, sg, sb, sa, dr, dg, db, da, fix_b, dfr, dfg, dfb);

    const int32_t ts_r = static_cast<int32_t>(mul255(sr, sfr));
    const int32_t ts_g = static_cast<int32_t>(mul255(sg, sfg));
    const int32_t ts_b = static_cast<int32_t>(mul255(sb, sfb));
    const int32_t td_r = static_cast<int32_t>(mul255(dr, dfr));
    const int32_t td_g = static_cast<int32_t>(mul255(dg, dfg));
    const int32_t td_b = static_cast<int32_t>(mul255(db, dfb));

    int32_t rr = 0, rg = 0, rb = 0;
    if (op == 1u) {  // SUBTRACT
        rr = ts_r - td_r; rg = ts_g - td_g; rb = ts_b - td_b;
    } else if (op == 2u) {  // REVERSE_SUBTRACT
        rr = td_r - ts_r; rg = td_g - ts_g; rb = td_b - ts_b;
    } else {  // ADD
        rr = ts_r + td_r; rg = ts_g + td_g; rb = ts_b + td_b;
    }
    return (sa << 24) | (clamp_u8(rb) << 16) | (clamp_u8(rg) << 8) | clamp_u8(rr);
}

[[nodiscard]] inline bool is_top_left_edge(float ax, float ay, float bx, float by) noexcept {
    // For CW winding in screen-Y-down coordinates: top edge (dy==0, dx>0) or left edge (dy<0).
    return (by < ay) || (by == ay && bx > ax);
}

}  // namespace

void PspGe::reset() noexcept {
    base_addr_ = 0u;
    offset_addr_ = 0u;
    vaddr_ = 0u;
    iaddr_ = 0u;
    vtype_ = 0u;
    vlayout_ = compute_vertex_layout(0u);
    call_depth_ = 0u;
    lists_executed_ = 0u;
    primitives_drawn_ = 0u;
    last_finish_arg_ = 0u;
    saw_finish_ = false;
    signal_count_ = 0u;
    bbox_result_ = true;

    fb_ptr_ = core::psp_mem::kVramBase;
    fb_stride_ = 512u;
    zb_ptr_ = core::psp_mem::kVramBase + 0x88000u;
    zb_stride_ = 512u;
    pixel_mode_ = 3u;
    clear_mode_ = 0u;
    pmskc_ = 0u;
    pmska_ = 0u;
    zmask_ = false;
    minz_ = 0u;
    maxz_ = 0xFFFFu;

    vp_xscale_ = 240.0f;
    vp_yscale_ = -136.0f;
    vp_zscale_ = 32767.5f;
    vp_xcenter_ = 2048.0f;
    vp_ycenter_ = 2048.0f;
    vp_zcenter_ = 32767.5f;
    offset_x_ = 1808.0f;
    offset_y_ = 1912.0f;
    region_x1_ = 0;
    region_y1_ = 0;
    region_x2_ = 479;
    region_y2_ = 271;
    scissor_x1_ = 0;
    scissor_y1_ = 0;
    scissor_x2_ = 479;
    scissor_y2_ = 271;

    lighting_enable_ = false;
    for (int i = 0; i < 4; ++i) {
        light_enable_[i] = false;
        light_pos_[i][0] = 0.0f;
        light_pos_[i][1] = 0.0f;
        light_pos_[i][2] = 1.0f;
        light_type_[i] = 0u;
        light_ambient_[i] = 0u;
        light_diffuse_[i] = 0xFFFFFFu;
    }
    clip_enable_ = false;
    cull_enable_ = false;
    texture_enable_ = false;
    fog_enable_ = false;
    dither_enable_ = false;
    alpha_blend_enable_ = false;
    alpha_test_enable_ = false;
    ztest_enable_ = false;
    stencil_test_enable_ = false;
    color_test_enable_ = false;
    logic_op_enable_ = false;

    shade_mode_ = 1u;
    front_face_ = 0u;
    material_update_ = 0u;
    material_emissive_ = 0u;
    material_ambient_ = 0xFFFFFFFFu;
    material_diffuse_ = 0xFFFFFFu;
    material_specular_ = 0u;
    ambient_color_ = 0xFFFFFFFFu;

    set_identity_4x3(world_mtx_);
    set_identity_4x3(view_mtx_);
    set_identity_4x4(proj_mtx_);
    set_identity_4x3(tgen_mtx_);
    for (int b = 0; b < 8; ++b) set_identity_4x3(bone_mtx_[b]);
    world_idx_ = 0u;
    view_idx_ = 0u;
    proj_idx_ = 0u;
    tgen_idx_ = 0u;
    bone_idx_ = 0u;

    for (int i = 0; i < 8; ++i) {
        tex_addr_[i] = 0u;
        tex_bufw_[i] = 1u;
        tex_w_[i] = 1u;
        tex_h_[i] = 1u;
    }
    tex_scale_u_ = 1.0f;
    tex_scale_v_ = 1.0f;
    tex_offset_u_ = 0.0f;
    tex_offset_v_ = 0.0f;
    tex_map_mode_ = 0u;
    tex_mode_ = 0u;
    tex_format_ = 0u;
    tex_filter_ = 0u;
    tex_wrap_ = 0u;
    tex_func_ = 0u;
    tex_env_color_ = 0u;

    clut_addr_ = 0u;
    clut_format_ = 3u;
    clut_loaded_bytes_ = 0u;
    std::memset(clut_ram_, 0, sizeof(clut_ram_));
    std::memset(clut_rgba_, 0, sizeof(clut_rgba_));
    clut_dirty_ = true;

    color_test_func_ = 1u;
    color_ref_ = 0u;
    color_mask_ = 0xFFFFFFu;
    alpha_test_func_ = 1u;
    alpha_test_ref_ = 0u;
    alpha_test_mask_ = 0xFFu;
    stencil_func_ = 1u;
    stencil_ref_ = 0u;
    stencil_mask_ = 0xFFu;
    stencil_sfail_ = 0u;
    stencil_zfail_ = 0u;
    stencil_zpass_ = 0u;
    ztest_func_ = 7u;
    alpha_blend_ = 0u;
    blend_fix_a_ = 0u;
    blend_fix_b_ = 0u;
    morph_weights_[0] = 1.0f;
    for (int i = 1; i < 8; ++i) morph_weights_[i] = 0.0f;

    trx_src_ = 0u;
    trx_src_w_ = 0u;
    trx_dst_ = 0u;
    trx_dst_w_ = 0u;
    trx_src_x_ = 0u;
    trx_src_y_ = 0u;
    trx_dst_x_ = 0u;
    trx_dst_y_ = 0u;
    trx_w_ = 1u;
    trx_h_ = 1u;

    hd_slot_fb_off_[0] = 0xFFFFFFFFu;
    hd_slot_fb_off_[1] = 0xFFFFFFFFu;
    hd_slot_valid_[0] = false;
    hd_slot_valid_[1] = false;
    hd_slot_dirty_for_vram_[0] = false;
    hd_slot_dirty_for_vram_[1] = false;
    hd_slot_age_[0] = 0u;
    hd_slot_age_[1] = 0u;
    hd_age_counter_ = 0u;
    hd_active_slot_ = 0u;
    hd_prim_count_ = 0u;
    hd_clut_count_ = 0u;
    hd_cur_clut_snap_ = 0u;
    hd_clut_snap_dirty_ = true;
    hd_trx_save_addr_[0] = 0u;
    hd_trx_save_addr_[1] = 0u;
    hd_trx_save_w_[0] = 0u;
    hd_trx_save_w_[1] = 0u;
    hd_trx_save_h_[0] = 0u;
    hd_trx_save_h_[1] = 0u;
    hd_trx_save_hw_[0] = 0u;
    hd_trx_save_hw_[1] = 0u;
    hd_trx_save_hh_[0] = 0u;
    hd_trx_save_hh_[1] = 0u;
    hd_trx_save_next_ = 0u;
    wait_hd_idle();
    rebuild_hd_edges();
    if (hd_ctx_) {
        std::memset(hd_ctx_->color, 0, sizeof(hd_ctx_->color));
        std::memset(hd_ctx_->zbuf, 0, sizeof(hd_ctx_->zbuf));
        if (hd_gpu_sync_fn_) {
            hd_gpu_sync_fn_(hd_ctx_->color, sizeof(hd_ctx_->color), hd_gpu_user_);
            hd_gpu_sync_fn_(hd_ctx_->zbuf, sizeof(hd_ctx_->zbuf), hd_gpu_user_);
        }
    }
}

void PspGe::wait_hd_idle() const noexcept {
    if (hd_async_pending_) {
        platform::parallel_wait();
        hd_async_pending_ = false;
    }
}

void PspGe::rebuild_hd_edges() noexcept {
    // PSP pixel v covers HD pixels [edge(v), edge(v+1)) where an HD pixel h belongs to the PSP pixel
    // containing its center: floor((h + 0.5) * den / num). edge(v) = ceil((2*v*num - den) / (2*den)).
    const uint32_t two_den = 2u * hd_den_;
    for (uint32_t v = 0u; v <= kScreenWidth; ++v) {
        hd_x_edge_[v] = static_cast<uint16_t>((2u * v * hd_num_ + hd_den_ - 1u) / two_den);
    }
    for (uint32_t v = 0u; v <= kScreenHeight; ++v) {
        hd_y_edge_[v] = static_cast<uint16_t>((2u * v * hd_num_ + hd_den_ - 1u) / two_den);
    }
    hd_w_ = hd_x_edge_[kScreenWidth];
    hd_h_ = hd_y_edge_[kScreenHeight];
    hd_scale_f_ = static_cast<float>(hd_num_) / static_cast<float>(hd_den_);
}

void PspGe::invalidate_hd_slots() noexcept {
    wait_hd_idle();
    hd_slot_fb_off_[0] = 0xFFFFFFFFu;
    hd_slot_fb_off_[1] = 0xFFFFFFFFu;
    hd_slot_valid_[0] = false;
    hd_slot_valid_[1] = false;
    hd_prim_count_ = 0u;
    hd_clut_count_ = 0u;
    hd_clut_snap_dirty_ = true;
    hd_trx_save_addr_[0] = 0u;
    hd_trx_save_addr_[1] = 0u;
    if (hd_ctx_) {
        std::memset(hd_ctx_->color, 0, sizeof(hd_ctx_->color));
        std::memset(hd_ctx_->zbuf, 0, sizeof(hd_ctx_->zbuf));
        if (hd_gpu_sync_fn_) {
            hd_gpu_sync_fn_(hd_ctx_->color, sizeof(hd_ctx_->color), hd_gpu_user_);
            hd_gpu_sync_fn_(hd_ctx_->zbuf, sizeof(hd_ctx_->zbuf), hd_gpu_user_);
        }
    }
}

bool PspGe::set_hd_scale(uint32_t num, uint32_t den) noexcept {
    const bool supported = (num == 8u && den == 1u) || (num == 4u && den == 1u) ||
                           (num == 2u && den == 1u) || (num == 3u && den == 2u) ||
                           (num == 1u && den == 1u);
    if (!supported) {
        return false;
    }
    if (num == hd_num_ && den == hd_den_) {
        return true;
    }
    hd_num_ = num;
    hd_den_ = den;
    rebuild_hd_edges();
    invalidate_hd_slots();
    return true;
}

void PspGe::attach_hd_context(HdRenderContext* ctx) noexcept {
    hd_ctx_ = ctx;
    invalidate_hd_slots();
}

const uint32_t* PspGe::hd_frame_for(uint32_t fb_addr) const noexcept {
    if (!hd_ctx_ || !hd_enabled_ || fb_addr == 0u) {
        return nullptr;
    }
    wait_hd_idle();
    const uint32_t off = fb_addr & 0x001FFFFFu;
    if (hd_slot_valid_[0] && hd_slot_fb_off_[0] == off) {
        return hd_ctx_->color[0];
    }
    if (hd_slot_valid_[1] && hd_slot_fb_off_[1] == off) {
        return hd_ctx_->color[1];
    }
    return nullptr;
}

bool PspGe::is_hd_target() const noexcept {
    if (!hd_ctx_ || !hd_enabled_ || fb_stride_ < kScreenWidth) {
        return false;
    }
    const uint32_t off = fb_ptr_ & 0x001FFFFFu;
    if ((hd_slot_valid_[0] && hd_slot_fb_off_[0] == off) ||
        (hd_slot_valid_[1] && hd_slot_fb_off_[1] == off)) {
        return true;
    }
    return (region_x2_ - region_x1_) >= 240 && (region_y2_ - region_y1_) >= 136;
}

uint32_t PspGe::select_hd_slot(core::PspMemory& mem) noexcept {
    wait_hd_idle();
    const uint32_t off = fb_ptr_ & 0x001FFFFFu;
    uint32_t slot = 0u;
    if (hd_slot_valid_[0] && hd_slot_fb_off_[0] == off) {
        slot = 0u;
    } else if (hd_slot_valid_[1] && hd_slot_fb_off_[1] == off) {
        slot = 1u;
    } else if (!hd_slot_valid_[0]) {
        slot = 0u;
    } else if (!hd_slot_valid_[1]) {
        slot = 1u;
    } else {
        slot = (hd_slot_age_[0] <= hd_slot_age_[1]) ? 0u : 1u;
    }
    if (hd_prim_count_ > 0u && slot != hd_active_slot_) {
        flush_hd_queue(mem);
    }
    if (hd_slot_valid_[slot] && hd_slot_fb_off_[slot] != off && hd_slot_dirty_for_vram_[slot]) {
        resolve_hd_slot_to_vram(mem, slot);
    }
    if (!hd_slot_valid_[slot] || hd_slot_fb_off_[slot] != off) {
        hd_slot_fb_off_[slot] = off;
        hd_slot_valid_[slot] = true;
    }
    hd_slot_pixel_mode_[slot] = pixel_mode_ & 3u;
    hd_slot_fb_stride_[slot] = fb_stride_;
    hd_slot_dirty_for_vram_[slot] = true;
    hd_slot_age_[slot] = ++hd_age_counter_;
    hd_active_slot_ = slot;
    return slot;
}

void PspGe::resolve_hd_slot_to_vram(core::PspMemory& mem, uint32_t slot) noexcept {
    if (!hd_ctx_ || slot >= 2u || !hd_slot_valid_[slot] || !hd_slot_dirty_for_vram_[slot]) {
        return;
    }
    if (hd_prim_count_ > 0u && slot == hd_active_slot_) {
        flush_hd_queue(mem, false);
    }
    wait_hd_idle();
    uint8_t* const vram = mem.translate(0x04000000u, core::psp_mem::kVramSize);
    if (!vram) {
        hd_slot_dirty_for_vram_[slot] = false;
        return;
    }
    const uint32_t fb_off = hd_slot_fb_off_[slot] & 0x001FFFFFu;
    const uint32_t stride = (hd_slot_fb_stride_[slot] >= kScreenWidth) ? hd_slot_fb_stride_[slot] : 512u;
    const uint32_t fmt = hd_slot_pixel_mode_[slot] & 3u;
    const uint32_t bpp = (fmt == 3u) ? 4u : 2u;
    uint32_t* const hd_src = hd_ctx_->color[slot];

    uint32_t hx_lut[kScreenWidth];
    for (uint32_t x = 0u; x < kScreenWidth; ++x) {
        hx_lut[x] = std::min<uint32_t>(hd_w_ - 1u, static_cast<uint32_t>(hd_x_edge(static_cast<int32_t>(x))));
    }

    for (uint32_t y = 0u; y < kScreenHeight; ++y) {
        const uint32_t hy = std::min<uint32_t>(hd_h_ - 1u, static_cast<uint32_t>(hd_y_edge(static_cast<int32_t>(y))));
        const uint32_t row_off = fb_off + y * stride * bpp;
        if (row_off + kScreenWidth * bpp > core::psp_mem::kVramSize) break;
        uint32_t* const src_row = hd_src + hy * kHdWidth;
        if (hd_gpu_sync_fn_) {
            // Only invalidate the 272 specific sampled rows (~8x less flushing than 33.4 MiB full buffer!).
            hd_gpu_sync_fn_(src_row, static_cast<size_t>(hd_w_) * sizeof(uint32_t), hd_gpu_user_);
        }
        uint8_t* const dst_row = vram + row_off;
        if (fmt == 3u) {
            for (uint32_t x = 0u; x < kScreenWidth; ++x) {
                const uint32_t c = src_row[hx_lut[x]];
                std::memcpy(dst_row + x * 4u, &c, 4u);
            }
        } else {
            for (uint32_t x = 0u; x < kScreenWidth; ++x) {
                const uint16_t c16 = static_cast<uint16_t>(abgr8_to_psp_pixel(src_row[hx_lut[x]], fmt));
                std::memcpy(dst_row + x * 2u, &c16, 2u);
            }
        }
    }
    hd_slot_dirty_for_vram_[slot] = false;
}

void PspGe::ensure_vram_texture_resolved(core::PspMemory& mem) noexcept {
    if (!texture_enable_ || !hd_ctx_) return;
    const uint32_t taddr = tex_addr_[0];
    if ((taddr & 0x1FC00000u) != 0x04000000u) return;
    const uint32_t toff = taddr & 0x001FFFFFu;
    for (uint32_t s = 0u; s < 2u; ++s) {
        if (!hd_slot_valid_[s] || !hd_slot_dirty_for_vram_[s]) continue;
        const uint32_t soff = hd_slot_fb_off_[s] & 0x001FFFFFu;
        const uint32_t bpp = ((hd_slot_pixel_mode_[s] & 3u) == 3u) ? 4u : 2u;
        const uint32_t sbytes = hd_slot_fb_stride_[s] * kScreenHeight * bpp;
        if (toff >= soff && toff < soff + sbytes) {
            resolve_hd_slot_to_vram(mem, s);
        }
    }
}

uint16_t PspGe::ensure_hd_clut_snapshot(core::PspMemory& mem) noexcept {
    if (!hd_clut_snap_dirty_ && hd_clut_count_ > 0u) {
        return hd_cur_clut_snap_;
    }
    if (hd_clut_count_ >= HdRenderContext::kMaxCluts) {
        flush_hd_queue(mem);
    }
    const uint16_t idx = static_cast<uint16_t>(hd_clut_count_++);
    std::memcpy(hd_ctx_->cluts[idx], clut_rgba_, sizeof(clut_rgba_));
    hd_cur_clut_snap_ = idx;
    hd_clut_snap_dirty_ = false;
    return idx;
}

void PspGe::decode_clut_cache() noexcept {
    const uint32_t fmt = clut_format_ & 3u;
    const uint32_t bytes = (clut_loaded_bytes_ > 0u) ? clut_loaded_bytes_ : 1024u;
    if (fmt == 3u) {
        const uint32_t cnt = std::min(bytes >> 2, 256u);
        for (uint32_t i = 0u; i < cnt; ++i) {
            uint32_t c = 0u;
            std::memcpy(&c, clut_ram_ + i * 4u, 4u);
            clut_rgba_[i] = c;
            clut_rgba_[i + 256u] = c;
        }
    } else {
        const uint32_t cnt = std::min(bytes >> 1, 512u);
        for (uint32_t i = 0u; i < cnt; ++i) {
            uint16_t raw = 0u;
            std::memcpy(&raw, clut_ram_ + i * 2u, 2u);
            clut_rgba_[i] = psp_pixel_to_abgr8(raw, fmt);
        }
    }
    clut_dirty_ = false;
    hd_clut_snap_dirty_ = true;
}

void PspGe::execute_trx_kick(core::PspMemory& mem, uint32_t arg) noexcept {
    wait_hd_idle();
    if (hd_prim_count_ > 0u) {
        flush_hd_queue(mem, false);
    }
    const uint32_t bpp = ((arg & 1u) != 0u) ? 4u : 2u;
    const uint32_t sw = (trx_src_w_ != 0u) ? trx_src_w_ : trx_w_;
    const uint32_t dw = (trx_dst_w_ != 0u) ? trx_dst_w_ : trx_w_;
    const uint32_t row_bytes = trx_w_ * bpp;

    // Check if TRXKICK source or destination matches an active 2x HD framebuffer slot.
    int32_t src_hd_slot = -1;
    int32_t dst_hd_slot = -1;
    if (hd_ctx_ && hd_enabled_) {
        if ((trx_src_ & 0x1FC00000u) == 0x04000000u && sw >= kScreenWidth) {
            const uint32_t src_off = trx_src_ & 0x001FFFFFu;
            if (hd_slot_valid_[0] && hd_slot_fb_off_[0] == src_off) src_hd_slot = 0;
            else if (hd_slot_valid_[1] && hd_slot_fb_off_[1] == src_off) src_hd_slot = 1;
        }
        if ((trx_dst_ & 0x1FC00000u) == 0x04000000u && dw >= kScreenWidth) {
            const uint32_t dst_off = trx_dst_ & 0x001FFFFFu;
            if (hd_slot_valid_[0] && hd_slot_fb_off_[0] == dst_off) dst_hd_slot = 0;
            else if (hd_slot_valid_[1] && hd_slot_fb_off_[1] == dst_off) dst_hd_slot = 1;
        }
    }

    if (src_hd_slot >= 0) {
        // Source is an active HD framebuffer: box-downsample the HD pixels covering each PSP pixel into guest
        // destination memory (so games doing FB-to-RAM bloom/save copies read the real rendered scene instead of
        // black VRAM!). Exact 2x2 average at 2x; 1x1/1x2/2x2 footprints at 1.5x; passthrough at 1x.
        uint32_t* const hd_src = hd_ctx_->color[src_hd_slot];
        const uint32_t fmt = (bpp == 4u) ? 3u : (pixel_mode_ & 3u);
        const uint32_t copy_w = std::min(trx_w_, (trx_src_x_ < kScreenWidth) ? (kScreenWidth - trx_src_x_) : 0u);
        const uint32_t copy_h = std::min(trx_h_, (trx_src_y_ < kScreenHeight) ? (kScreenHeight - trx_src_y_) : 0u);
        const int32_t sx0 = static_cast<int32_t>(std::min(trx_src_x_, kScreenWidth));
        const int32_t sy0 = static_cast<int32_t>(std::min(trx_src_y_, kScreenHeight));
        const uint32_t hsx0 = static_cast<uint32_t>(hd_x_edge(sx0));
        const uint32_t hsy0 = static_cast<uint32_t>(hd_y_edge(sy0));
        const uint32_t hsw = static_cast<uint32_t>(hd_x_edge(sx0 + static_cast<int32_t>(copy_w))) - hsx0;
        const uint32_t hsh = static_cast<uint32_t>(hd_y_edge(sy0 + static_cast<int32_t>(copy_h))) - hsy0;
        if (hd_gpu_sync_fn_ && hsh > 0u) {
            // Only flush the exact TRXKICK source row band instead of the entire 33.4 MiB 4K buffer!
            hd_gpu_sync_fn_(hd_src + hsy0 * kHdWidth, static_cast<size_t>(hsh) * kHdWidth * sizeof(uint32_t), hd_gpu_user_);
        }

        // Lossless HD save cache for small FB-to-RAM save/restore blocks (e.g., 64x64 bloom scratch save).
        if (dst_hd_slot < 0 && trx_dst_x_ == 0u && trx_dst_y_ == 0u &&
            copy_w > 0u && copy_h > 0u &&
            copy_w <= HdRenderContext::kMaxTrxSaveDim && copy_h <= HdRenderContext::kMaxTrxSaveDim) {
            uint32_t slot = hd_trx_save_next_ & 1u;
            if (hd_trx_save_addr_[0] == trx_dst_) slot = 0u;
            else if (hd_trx_save_addr_[1] == trx_dst_) slot = 1u;
            else hd_trx_save_next_ = (slot + 1u) & 1u;
            hd_trx_save_addr_[slot] = trx_dst_;
            hd_trx_save_w_[slot] = static_cast<uint16_t>(copy_w);
            hd_trx_save_h_[slot] = static_cast<uint16_t>(copy_h);
            hd_trx_save_hw_[slot] = static_cast<uint16_t>(hsw);
            hd_trx_save_hh_[slot] = static_cast<uint16_t>(hsh);
            uint32_t* const save_dst = hd_ctx_->trx_save[slot];
            for (uint32_t r = 0u; r < hsh; ++r) {
                std::memcpy(save_dst + r * hsw, hd_src + (hsy0 + r) * kHdWidth + hsx0, hsw * sizeof(uint32_t));
            }
        }

        for (uint32_t y = 0u; y < copy_h; ++y) {
            const int32_t sy = sy0 + static_cast<int32_t>(y);
            const uint32_t* const r0 = hd_src + static_cast<uint32_t>(hd_y_edge(sy)) * kHdWidth;
            const uint32_t* const r1 = hd_src + static_cast<uint32_t>(hd_y_edge(sy + 1) - 1) * kHdWidth;
            auto box = [&](uint32_t x) noexcept -> uint32_t {
                const int32_t sx = sx0 + static_cast<int32_t>(x);
                const uint32_t a = static_cast<uint32_t>(hd_x_edge(sx));
                const uint32_t b = static_cast<uint32_t>(hd_x_edge(sx + 1) - 1);
                const uint32_t c0 = lerp_abgr8(r0[a], r0[b], 128u);
                const uint32_t c1 = lerp_abgr8(r1[a], r1[b], 128u);
                return lerp_abgr8(c0, c1, 128u);
            };
            const uint32_t d_addr = trx_dst_ + ((trx_dst_y_ + y) * dw + trx_dst_x_) * bpp;
            uint8_t* dp = mem.translate(d_addr, copy_w * bpp);
            if (dp && fmt == 3u) {
                auto* dp32 = reinterpret_cast<uint32_t*>(dp);
                for (uint32_t x = 0u; x < copy_w; ++x) {
                    dp32[x] = box(x);
                }
            } else if (dp && fmt != 3u) {
                auto* dp16 = reinterpret_cast<uint16_t*>(dp);
                for (uint32_t x = 0u; x < copy_w; ++x) {
                    dp16[x] = static_cast<uint16_t>(abgr8_to_psp_pixel(box(x), fmt));
                }
            } else {
                for (uint32_t x = 0u; x < copy_w; ++x) {
                    const uint32_t avg = box(x);
                    if (bpp == 4u) mem.write32(d_addr + x * 4u, avg);
                    else mem.write16(d_addr + x * 2u, static_cast<uint16_t>(abgr8_to_psp_pixel(avg, fmt)));
                }
            }
        }

        // HD -> HD framebuffer copy: move the full-resolution pixels directly.
        if (dst_hd_slot >= 0 && trx_dst_x_ < kScreenWidth && trx_dst_y_ < kScreenHeight) {
            const uint32_t dx_end = std::min(copy_w, kScreenWidth - trx_dst_x_);
            const uint32_t dy_end = std::min(copy_h, kScreenHeight - trx_dst_y_);
            const int32_t dx0 = static_cast<int32_t>(trx_dst_x_);
            const int32_t dy0 = static_cast<int32_t>(trx_dst_y_);
            const uint32_t hdx0 = static_cast<uint32_t>(hd_x_edge(dx0));
            const uint32_t hdy0 = static_cast<uint32_t>(hd_y_edge(dy0));
            const uint32_t hdw = static_cast<uint32_t>(hd_x_edge(dx0 + static_cast<int32_t>(dx_end))) - hdx0;
            const uint32_t hdh = static_cast<uint32_t>(hd_y_edge(dy0 + static_cast<int32_t>(dy_end))) - hdy0;
            const uint32_t src_w = static_cast<uint32_t>(hd_x_edge(sx0 + static_cast<int32_t>(dx_end))) - hsx0;
            const uint32_t src_h = static_cast<uint32_t>(hd_y_edge(sy0 + static_cast<int32_t>(dy_end))) - hsy0;
            const uint32_t cw = std::min(hdw, src_w);
            uint32_t* const hd_dst = hd_ctx_->color[dst_hd_slot];
            for (uint32_t r = 0u; r < hdh && src_h > 0u && cw > 0u; ++r) {
                const uint32_t sr = std::min(r, src_h - 1u);
                uint32_t* const d = hd_dst + (hdy0 + r) * kHdWidth + hdx0;
                std::memmove(d, hd_src + (hsy0 + sr) * kHdWidth + hsx0, cw * sizeof(uint32_t));
                for (uint32_t x = cw; x < hdw; ++x) d[x] = d[cw - 1u];
            }
            if (hd_gpu_sync_fn_ && hdh > 0u) {
                hd_gpu_sync_fn_(hd_dst + hdy0 * kHdWidth, static_cast<size_t>(hdh) * kHdWidth * sizeof(uint32_t), hd_gpu_user_);
            }
        }
        return;
    }

    for (uint32_t y = 0u; y < trx_h_; ++y) {
        const uint32_t s_addr = trx_src_ + ((trx_src_y_ + y) * sw + trx_src_x_) * bpp;
        const uint32_t d_addr = trx_dst_ + ((trx_dst_y_ + y) * dw + trx_dst_x_) * bpp;
        const uint8_t* sp = mem.translate(s_addr, row_bytes);
        uint8_t* dp = mem.translate(d_addr, row_bytes);
        if (sp && dp) {
            std::memmove(dp, sp, row_bytes);
        } else {
            for (uint32_t x = 0u; x < row_bytes; ++x) {
                mem.write8(d_addr + x, mem.read8(s_addr + x));
            }
        }
    }
    // Mirror 2D VRAM TRXKICK uploads into any matching HD display slot (using lossless HD cache on restore!).
    if (dst_hd_slot >= 0 && trx_dst_x_ < kScreenWidth && trx_dst_y_ < kScreenHeight) {
        uint32_t* const hd_col = hd_ctx_->color[dst_hd_slot];
        const uint32_t y_end = std::min(kScreenHeight, trx_dst_y_ + trx_h_);
        const uint32_t x_end = std::min(kScreenWidth, trx_dst_x_ + trx_w_);
        int32_t save_hit = -1;
        if (trx_src_x_ == 0u && trx_src_y_ == 0u) {
            if (hd_trx_save_addr_[0] == trx_src_ && hd_trx_save_w_[0] == trx_w_ && hd_trx_save_h_[0] == trx_h_) save_hit = 0;
            else if (hd_trx_save_addr_[1] == trx_src_ && hd_trx_save_w_[1] == trx_w_ && hd_trx_save_h_[1] == trx_h_) save_hit = 1;
        }
        if (save_hit >= 0) {
            const uint32_t* const saved = hd_ctx_->trx_save[save_hit];
            const uint32_t save_stride = hd_trx_save_hw_[save_hit];
            const uint32_t save_h = hd_trx_save_hh_[save_hit];
            const uint32_t hdx0 = static_cast<uint32_t>(hd_x_edge(static_cast<int32_t>(trx_dst_x_)));
            const uint32_t hdy0 = static_cast<uint32_t>(hd_y_edge(static_cast<int32_t>(trx_dst_y_)));
            const uint32_t hdw = static_cast<uint32_t>(hd_x_edge(static_cast<int32_t>(x_end))) - hdx0;
            const uint32_t hdh = static_cast<uint32_t>(hd_y_edge(static_cast<int32_t>(y_end))) - hdy0;
            const uint32_t cw = std::min(hdw, save_stride);
            for (uint32_t r = 0u; r < hdh && save_h > 0u && cw > 0u; ++r) {
                const uint32_t sr = std::min(r, save_h - 1u);
                uint32_t* const dst_row = hd_col + (hdy0 + r) * kHdWidth + hdx0;
                std::memcpy(dst_row, saved + sr * save_stride, cw * sizeof(uint32_t));
                for (uint32_t x = cw; x < hdw; ++x) dst_row[x] = dst_row[cw - 1u];
            }
        } else {
            const uint32_t fmt = (bpp == 4u) ? 3u : (pixel_mode_ & 3u);
            for (uint32_t dy = trx_dst_y_; dy < y_end; ++dy) {
                const uint32_t hy0 = static_cast<uint32_t>(hd_y_edge(static_cast<int32_t>(dy)));
                const uint32_t hy1 = static_cast<uint32_t>(hd_y_edge(static_cast<int32_t>(dy + 1u)));
                for (uint32_t dx = trx_dst_x_; dx < x_end; ++dx) {
                    const uint32_t px = read_psp_pixel_rgba(mem, trx_dst_, dw, fmt, dx, dy);
                    const uint32_t hx0 = static_cast<uint32_t>(hd_x_edge(static_cast<int32_t>(dx)));
                    const uint32_t hx1 = static_cast<uint32_t>(hd_x_edge(static_cast<int32_t>(dx + 1u)));
                    for (uint32_t hy = hy0; hy < hy1; ++hy) {
                        uint32_t* const r = hd_col + hy * kHdWidth;
                        for (uint32_t hx = hx0; hx < hx1; ++hx) {
                            r[hx] = px;
                        }
                    }
                }
            }
        }
        if (hd_gpu_sync_fn_) {
            const uint32_t hdy0 = static_cast<uint32_t>(hd_y_edge(static_cast<int32_t>(trx_dst_y_)));
            const uint32_t hdh = static_cast<uint32_t>(hd_y_edge(static_cast<int32_t>(y_end))) - hdy0;
            if (hdh > 0u) {
                hd_gpu_sync_fn_(hd_col + hdy0 * kHdWidth, static_cast<size_t>(hdh) * kHdWidth * sizeof(uint32_t), hd_gpu_user_);
            }
        }
    }
}

uint32_t PspGe::sample_texel(const core::PspMemory& mem,
                             const uint8_t* tex_ptr,
                             uint32_t tex_limit,
                             int32_t tx,
                             int32_t ty) const noexcept {
    const uint32_t tw = tex_w_[0];
    const uint32_t th = tex_h_[0];
    const uint32_t bufw = (tex_bufw_[0] != 0u) ? tex_bufw_[0] : tw;
    const uint32_t base = tex_addr_[0];

    if ((tex_wrap_ & 1u) != 0u) {
        if (tx < 0) tx = 0;
        else if (tx >= static_cast<int32_t>(tw)) tx = static_cast<int32_t>(tw - 1u);
    } else {
        tx &= static_cast<int32_t>(tw - 1u);
    }
    if ((tex_wrap_ & 0x100u) != 0u) {
        if (ty < 0) ty = 0;
        else if (ty >= static_cast<int32_t>(th)) ty = static_cast<int32_t>(th - 1u);
    } else {
        ty &= static_cast<int32_t>(th - 1u);
    }

    const uint32_t ux = static_cast<uint32_t>(tx);
    const uint32_t uy = static_cast<uint32_t>(ty);

    // Handle DXT1/DXT3/DXT5 (formats 8, 9, 10)
    if (tex_format_ >= 8u && tex_format_ <= 10u) {
        const uint32_t block_x = ux >> 2;
        const uint32_t block_y = uy >> 2;
        const uint32_t blocks_per_row = std::max(1u, bufw >> 2);
        const uint32_t sub_x = ux & 3u;
        const uint32_t sub_y = uy & 3u;
        const uint32_t block_size = (tex_format_ == 8u) ? 8u : 16u;
        const uint32_t off = (block_y * blocks_per_row + block_x) * block_size;
        if (tex_format_ == 8u) {  // PSP DXT1: [4B color_bits][2B c0][2B c1]
            const uint32_t bits = read_tex_u32(mem, tex_ptr, tex_limit, base, off);
            const uint16_t c0 = read_tex_u16(mem, tex_ptr, tex_limit, base, off + 4u);
            const uint16_t c1 = read_tex_u16(mem, tex_ptr, tex_limit, base, off + 6u);
            return decode_dxt_color_block(bits, c0, c1, sub_x, sub_y, true);
        }
        // PSP DXT3 / DXT5: [8B color block at +0][8B alpha block at +8]
        const uint32_t bits = read_tex_u32(mem, tex_ptr, tex_limit, base, off);
        const uint16_t c0 = read_tex_u16(mem, tex_ptr, tex_limit, base, off + 4u);
        const uint16_t c1 = read_tex_u16(mem, tex_ptr, tex_limit, base, off + 6u);
        const uint32_t rgb = decode_dxt_color_block(bits, c0, c1, sub_x, sub_y, false) & 0x00FFFFFFu;
        uint32_t alpha = 255u;
        if (tex_format_ == 9u) {  // DXT3: 4-bit explicit alpha per pixel
            const uint16_t a_row = read_tex_u16(mem, tex_ptr, tex_limit, base, off + 8u + sub_y * 2u);
            alpha = ((a_row >> (sub_x * 4u)) & 0xFu) * 17u;
        } else {  // DXT5: interpolated alpha
            const uint32_t a_lo = read_tex_u32(mem, tex_ptr, tex_limit, base, off + 8u);
            const uint32_t a_hi = read_tex_u32(mem, tex_ptr, tex_limit, base, off + 12u);
            const uint64_t a_bits = (static_cast<uint64_t>(a_hi & 0xFFFFu) << 32) | a_lo;
            const uint32_t a0 = (a_hi >> 16) & 0xFFu;
            const uint32_t a1 = (a_hi >> 24) & 0xFFu;
            const uint32_t ac = static_cast<uint32_t>((a_bits >> ((sub_y * 4u + sub_x) * 3u)) & 7u);
            if (ac == 0u) alpha = a0;
            else if (ac == 1u) alpha = a1;
            else if (a0 > a1) alpha = ((8u - ac) * a0 + (ac - 1u) * a1) / 7u;
            else if (ac == 6u) alpha = 0u;
            else if (ac == 7u) alpha = 255u;
            else alpha = ((6u - ac) * a0 + (ac - 1u) * a1) / 5u;
        }
        return (alpha << 24) | rgb;
    }

    static constexpr uint32_t kBppBits[8] = {16u, 16u, 16u, 32u, 4u, 8u, 16u, 32u};
    const uint32_t fmt = tex_format_ & 7u;
    const uint32_t bpp_bits = kBppBits[fmt];
    const uint32_t row_bytes = std::max(1u, (bufw * bpp_bits) >> 3);
    const uint32_t bx = (ux * bpp_bits) >> 3;

    uint32_t byte_off = 0u;
    if ((tex_mode_ & 1u) != 0u) {
        // PSP hardware swizzle: 16-byte x 8-row tiles (128 bytes/tile)
        const uint32_t tiles_per_row = std::max(1u, row_bytes >> 4);
        const uint32_t tile_x = bx >> 4;
        const uint32_t intra_x = bx & 15u;
        const uint32_t tile_y = uy >> 3;
        const uint32_t intra_y = uy & 7u;
        byte_off = ((tile_y * tiles_per_row + tile_x) << 7) + (intra_y << 4) + intra_x;
    } else {
        byte_off = uy * row_bytes + bx;
    }

    switch (fmt) {
        case 0u:
            return rgb565_to_abgr8(read_tex_u16(mem, tex_ptr, tex_limit, base, byte_off));
        case 1u:
            return rgba5551_to_abgr8(read_tex_u16(mem, tex_ptr, tex_limit, base, byte_off));
        case 2u:
            return rgba4444_to_abgr8(read_tex_u16(mem, tex_ptr, tex_limit, base, byte_off));
        case 3u:
            return read_tex_u32(mem, tex_ptr, tex_limit, base, byte_off);
        case 4u: {  // T4 (4-bit CLUT)
            const uint32_t b = read_tex_u8(mem, tex_ptr, tex_limit, base, byte_off);
            const uint32_t idx = (ux & 1u) ? (b >> 4) : (b & 0xFu);
            const uint32_t shift = (clut_format_ >> 2) & 0x1Fu;
            const uint32_t mask = (clut_format_ >> 8) & 0xFFu;
            const uint32_t start = ((clut_format_ >> 16) & 0x1Fu) << 4;
            const uint32_t ci = (((idx >> shift) & mask) + start) & (((clut_format_ & 3u) == 3u) ? 0xFFu : 0x1FFu);
            return clut_rgba_[ci];
        }
        case 5u: {  // T8 (8-bit CLUT)
            const uint32_t idx = read_tex_u8(mem, tex_ptr, tex_limit, base, byte_off);
            const uint32_t shift = (clut_format_ >> 2) & 0x1Fu;
            const uint32_t mask = (clut_format_ >> 8) & 0xFFu;
            const uint32_t start = ((clut_format_ >> 16) & 0x1Fu) << 4;
            const uint32_t ci = (((idx >> shift) & mask) + start) & (((clut_format_ & 3u) == 3u) ? 0xFFu : 0x1FFu);
            return clut_rgba_[ci];
        }
        case 6u: {  // T16 (16-bit CLUT)
            const uint32_t idx = read_tex_u16(mem, tex_ptr, tex_limit, base, byte_off);
            const uint32_t shift = (clut_format_ >> 2) & 0x1Fu;
            const uint32_t mask = (clut_format_ >> 8) & 0xFFu;
            const uint32_t start = ((clut_format_ >> 16) & 0x1Fu) << 4;
            const uint32_t ci = (((idx >> shift) & mask) + start) & (((clut_format_ & 3u) == 3u) ? 0xFFu : 0x1FFu);
            return clut_rgba_[ci];
        }
        case 7u:
        default: {  // T32 (32-bit CLUT)
            const uint32_t idx = read_tex_u32(mem, tex_ptr, tex_limit, base, byte_off);
            const uint32_t shift = (clut_format_ >> 2) & 0x1Fu;
            const uint32_t mask = (clut_format_ >> 8) & 0xFFu;
            const uint32_t start = ((clut_format_ >> 16) & 0x1Fu) << 4;
            const uint32_t ci = (((idx >> shift) & mask) + start) & (((clut_format_ & 3u) == 3u) ? 0xFFu : 0x1FFu);
            return clut_rgba_[ci];
        }
    }
}

uint32_t PspGe::sample_texture(const core::PspMemory& mem,
                               const uint8_t* tex_ptr,
                               uint32_t tex_limit,
                               float u_texel,
                               float v_texel) const noexcept {
    if ((tex_filter_ & 0x101u) != 0u) {
        const float uf = u_texel - 0.5f;
        const float vf = v_texel - 0.5f;
        int32_t tx0 = static_cast<int32_t>(uf);
        if (uf < static_cast<float>(tx0)) --tx0;
        int32_t ty0 = static_cast<int32_t>(vf);
        if (vf < static_cast<float>(ty0)) --ty0;
        const uint32_t fx = static_cast<uint32_t>(std::clamp(static_cast<int32_t>((uf - static_cast<float>(tx0)) * 256.0f), 0, 256));
        const uint32_t fy = static_cast<uint32_t>(std::clamp(static_cast<int32_t>((vf - static_cast<float>(ty0)) * 256.0f), 0, 256));
        const uint32_t c00 = sample_texel(mem, tex_ptr, tex_limit, tx0, ty0);
        const uint32_t c10 = sample_texel(mem, tex_ptr, tex_limit, tx0 + 1, ty0);
        const uint32_t c01 = sample_texel(mem, tex_ptr, tex_limit, tx0, ty0 + 1);
        const uint32_t c11 = sample_texel(mem, tex_ptr, tex_limit, tx0 + 1, ty0 + 1);
        return bilerp_abgr8(c00, c10, c01, c11, fx, fy);
    }
    int32_t tx = static_cast<int32_t>(u_texel);
    if (u_texel < static_cast<float>(tx)) --tx;
    int32_t ty = static_cast<int32_t>(v_texel);
    if (v_texel < static_cast<float>(ty)) --ty;
    return sample_texel(mem, tex_ptr, tex_limit, tx, ty);
}

void PspGe::write_fragment(core::PspMemory& mem,
                           uint8_t* vram,
                           int32_t x,
                           int32_t y,
                           uint16_t z16,
                           uint32_t abgr) noexcept {
    if (x < scissor_x1_ || x > scissor_x2_ || y < scissor_y1_ || y > scissor_y2_ ||
        x < region_x1_ || x > region_x2_ || y < region_y1_ || y > region_y2_ ||
        x < 0 || y < 0) {
        return;
    }

    const uint32_t fb_off_base = fb_ptr_ & 0x001FFFFFu;
    const uint32_t px_idx = static_cast<uint32_t>(y) * fb_stride_ + static_cast<uint32_t>(x);
    const uint32_t fmt = pixel_mode_ & 3u;
    const uint32_t fb_bpp = (fmt == 3u) ? 4u : 2u;
    const uint32_t fb_byte_off = (fb_off_base + px_idx * fb_bpp) & 0x001FFFFFu;
    const uint32_t zb_off_base = zb_ptr_ & 0x001FFFFFu;
    const uint32_t zb_idx = static_cast<uint32_t>(y) * zb_stride_ + static_cast<uint32_t>(x);
    const uint32_t zb_byte_off = (zb_off_base + zb_idx * 2u) & 0x001FFFFEu;

    // CLEAR_MODE bypasses tests, blending, and write masks.
    if ((clear_mode_ & 1u) != 0u) {
        const bool clr_col = (clear_mode_ & 0x100u) != 0u;
        const bool clr_alp = (clear_mode_ & 0x200u) != 0u;
        const bool clr_dep = (clear_mode_ & 0x400u) != 0u;

        if (clr_col || clr_alp) {
            uint32_t final_abgr = abgr;
            if (!clr_col || !clr_alp) {
                uint32_t old_raw = 0u;
                if (vram && fb_byte_off + fb_bpp <= core::psp_mem::kVramSize) {
                    if (fb_bpp == 4u) std::memcpy(&old_raw, vram + fb_byte_off, 4u);
                    else { uint16_t t = 0u; std::memcpy(&t, vram + fb_byte_off, 2u); old_raw = t; }
                } else {
                    old_raw = (fb_bpp == 4u) ? mem.read32(core::psp_mem::kVramBase + fb_byte_off)
                                             : mem.read16(core::psp_mem::kVramBase + fb_byte_off);
                }
                const uint32_t old_abgr = psp_pixel_to_abgr8(old_raw, fmt);
                final_abgr = (clr_col ? (abgr & 0x00FFFFFFu) : (old_abgr & 0x00FFFFFFu)) |
                             (clr_alp ? (abgr & 0xFF000000u) : (old_abgr & 0xFF000000u));
            }
            if (fb_bpp == 4u) {
                if (vram && fb_byte_off + 4u <= core::psp_mem::kVramSize) {
                    std::memcpy(vram + fb_byte_off, &final_abgr, 4u);
                } else {
                    mem.write32(core::psp_mem::kVramBase + fb_byte_off, final_abgr);
                }
            } else {
                const uint16_t packed = static_cast<uint16_t>(abgr8_to_psp_pixel(final_abgr, fmt));
                if (vram && fb_byte_off + 2u <= core::psp_mem::kVramSize) {
                    std::memcpy(vram + fb_byte_off, &packed, 2u);
                } else {
                    mem.write16(core::psp_mem::kVramBase + fb_byte_off, packed);
                }
            }
        }
        if (clr_dep) {
            if (vram && zb_byte_off + 2u <= core::psp_mem::kVramSize) {
                std::memcpy(vram + zb_byte_off, &z16, 2u);
            } else {
                mem.write16(core::psp_mem::kVramBase + zb_byte_off, z16);
            }
        }
        return;
    }

    // Color test
    if (color_test_enable_) {
        const uint32_t masked_src = abgr & color_mask_ & 0x00FFFFFFu;
        const uint32_t masked_ref = color_ref_ & color_mask_ & 0x00FFFFFFu;
        const uint32_t cf = color_test_func_ & 3u;
        if (cf == 0u || (cf == 2u && masked_src != masked_ref) || (cf == 3u && masked_src == masked_ref)) {
            return;
        }
    }

    // Alpha test
    if (alpha_test_enable_) {
        const uint32_t a = ((abgr >> 24) & 0xFFu) & alpha_test_mask_;
        const uint32_t ref = alpha_test_ref_ & alpha_test_mask_;
        if (!compare_func(alpha_test_func_, a, ref)) {
            return;
        }
    }

    // Depth (Z) test
    if (ztest_enable_) {
        uint16_t cur_z = 0u;
        if (vram && zb_byte_off + 2u <= core::psp_mem::kVramSize) [[likely]] {
            std::memcpy(&cur_z, vram + zb_byte_off, 2u);
        } else {
            cur_z = mem.read16(core::psp_mem::kVramBase + zb_byte_off);
        }
        if (!compare_func(ztest_func_, z16, cur_z)) {
            return;
        }
        if (!zmask_) {
            if (vram && zb_byte_off + 2u <= core::psp_mem::kVramSize) [[likely]] {
                std::memcpy(vram + zb_byte_off, &z16, 2u);
            } else {
                mem.write16(core::psp_mem::kVramBase + zb_byte_off, z16);
            }
        }
    }

    uint32_t out_abgr = abgr;
    const bool need_dst = alpha_blend_enable_ || (pmskc_ != 0u) || (pmska_ != 0u);
    uint32_t dst_abgr = 0u;
    if (need_dst) {
        uint32_t old_raw = 0u;
        if (vram && fb_byte_off + fb_bpp <= core::psp_mem::kVramSize) [[likely]] {
            if (fb_bpp == 4u) {
                std::memcpy(&old_raw, vram + fb_byte_off, 4u);
            } else {
                uint16_t t = 0u;
                std::memcpy(&t, vram + fb_byte_off, 2u);
                old_raw = t;
            }
        } else {
            old_raw = (fb_bpp == 4u) ? mem.read32(core::psp_mem::kVramBase + fb_byte_off)
                                     : mem.read16(core::psp_mem::kVramBase + fb_byte_off);
        }
        dst_abgr = psp_pixel_to_abgr8(old_raw, fmt);
        if (alpha_blend_enable_) {
            out_abgr = apply_alpha_blend(out_abgr, dst_abgr, alpha_blend_, blend_fix_a_, blend_fix_b_);
        }
        if (pmskc_ != 0u || pmska_ != 0u) {
            const uint32_t mask = (pmska_ << 24) | (pmskc_ & 0x00FFFFFFu);
            out_abgr = (out_abgr & ~mask) | (dst_abgr & mask);
        }
    }

    if (fb_bpp == 4u) {
        if (vram && fb_byte_off + 4u <= core::psp_mem::kVramSize) [[likely]] {
            std::memcpy(vram + fb_byte_off, &out_abgr, 4u);
        } else {
            mem.write32(core::psp_mem::kVramBase + fb_byte_off, out_abgr);
        }
    } else {
        const uint16_t packed = static_cast<uint16_t>(abgr8_to_psp_pixel(out_abgr, fmt));
        if (vram && fb_byte_off + 2u <= core::psp_mem::kVramSize) [[likely]] {
            std::memcpy(vram + fb_byte_off, &packed, 2u);
        } else {
            mem.write16(core::psp_mem::kVramBase + fb_byte_off, packed);
        }
    }
}

void PspGe::decode_vertex_2d(const core::PspMemory& mem, uint32_t addr, ScreenVertex& out) const noexcept {
    const VertexLayout& l = vlayout_;

    out.u = 0.0f;
    out.v = 0.0f;
    if (l.tex_fmt == 1u) {
        out.u = static_cast<float>(mem.read8(addr + l.tex_off));
        out.v = static_cast<float>(mem.read8(addr + l.tex_off + 1u));
    } else if (l.tex_fmt == 2u) {
        out.u = static_cast<float>(mem.read16(addr + l.tex_off));
        out.v = static_cast<float>(mem.read16(addr + l.tex_off + 2u));
    } else if (l.tex_fmt == 3u) {
        out.u = std::bit_cast<float>(mem.read32(addr + l.tex_off));
        out.v = std::bit_cast<float>(mem.read32(addr + l.tex_off + 4u));
    }

    const uint32_t col = read_vertex_color(mem, addr + l.col_off, l.col_fmt, material_ambient_);
    out.r = static_cast<float>(col & 0xFFu);
    out.g = static_cast<float>((col >> 8) & 0xFFu);
    out.b = static_cast<float>((col >> 16) & 0xFFu);
    out.a = static_cast<float>((col >> 24) & 0xFFu);

    out.x = 0.0f;
    out.y = 0.0f;
    out.z = 0.0f;
    if (l.pos_fmt == 1u) {
        out.x = static_cast<float>(static_cast<int8_t>(mem.read8(addr + l.pos_off)));
        out.y = static_cast<float>(static_cast<int8_t>(mem.read8(addr + l.pos_off + 1u)));
        out.z = static_cast<float>(mem.read8(addr + l.pos_off + 2u));
    } else if (l.pos_fmt == 2u) {
        out.x = static_cast<float>(static_cast<int16_t>(mem.read16(addr + l.pos_off)));
        out.y = static_cast<float>(static_cast<int16_t>(mem.read16(addr + l.pos_off + 2u)));
        out.z = static_cast<float>(mem.read16(addr + l.pos_off + 4u));
    } else if (l.pos_fmt == 3u) {
        out.x = std::bit_cast<float>(mem.read32(addr + l.pos_off));
        out.y = std::bit_cast<float>(mem.read32(addr + l.pos_off + 4u));
        out.z = std::bit_cast<float>(mem.read32(addr + l.pos_off + 8u));
    }
    out.inv_w = 1.0f;
}

void PspGe::decode_vertex_3d(const core::PspMemory& mem, uint32_t addr, ClipVertex& out) const noexcept {
    const VertexLayout& l = vlayout_;
    const uint8_t* const vp = mem.translate(addr, l.stride);
    auto rd8 = [&](uint32_t off) noexcept -> uint8_t {
        return vp ? vp[off] : mem.read8(addr + off);
    };
    auto rd16 = [&](uint32_t off) noexcept -> uint16_t {
        if (vp) { uint16_t v = 0u; std::memcpy(&v, vp + off, 2u); return v; }
        return mem.read16(addr + off);
    };
    auto rd32 = [&](uint32_t off) noexcept -> uint32_t {
        if (vp) { uint32_t v = 0u; std::memcpy(&v, vp + off, 4u); return v; }
        return mem.read32(addr + off);
    };

    float weights[8]{};
    float u = 0.0f, v = 0.0f;
    float vr = static_cast<float>(material_ambient_ & 0xFFu);
    float vg = static_cast<float>((material_ambient_ >> 8) & 0xFFu);
    float vb = static_cast<float>((material_ambient_ >> 16) & 0xFFu);
    float va = static_cast<float>((material_ambient_ >> 24) & 0xFFu);
    uint32_t col = material_ambient_;
    float nx = 0.0f, ny = 0.0f, nz = 1.0f;
    float px = 0.0f, py = 0.0f, pz = 0.0f;

    if (l.morph_cnt <= 1u) {
        if (l.wgt_fmt != 0u) {
            for (uint32_t k = 0u; k < l.wgt_cnt; ++k) {
                if (l.wgt_fmt == 1u) {
                    weights[k] = static_cast<float>(rd8(l.wgt_off + k)) * (1.0f / 128.0f);
                } else if (l.wgt_fmt == 2u) {
                    weights[k] = static_cast<float>(rd16(l.wgt_off + k * 2u)) * (1.0f / 32768.0f);
                } else if (l.wgt_fmt == 3u) {
                    weights[k] = std::bit_cast<float>(rd32(l.wgt_off + k * 4u));
                }
            }
        }
        if (l.tex_fmt == 1u) {
            u = static_cast<float>(rd8(l.tex_off)) * (1.0f / 128.0f);
            v = static_cast<float>(rd8(l.tex_off + 1u)) * (1.0f / 128.0f);
        } else if (l.tex_fmt == 2u) {
            u = static_cast<float>(rd16(l.tex_off)) * (1.0f / 32768.0f);
            v = static_cast<float>(rd16(l.tex_off + 2u)) * (1.0f / 32768.0f);
        } else if (l.tex_fmt == 3u) {
            u = std::bit_cast<float>(rd32(l.tex_off));
            v = std::bit_cast<float>(rd32(l.tex_off + 4u));
        }
        if (l.col_fmt == 7u) col = rd32(l.col_off);
        else if (l.col_fmt == 4u) col = rgb565_to_abgr8(rd16(l.col_off));
        else if (l.col_fmt == 5u) col = rgba5551_to_abgr8(rd16(l.col_off));
        else if (l.col_fmt == 6u) col = rgba4444_to_abgr8(rd16(l.col_off));
        vr = static_cast<float>(col & 0xFFu);
        vg = static_cast<float>((col >> 8) & 0xFFu);
        vb = static_cast<float>((col >> 16) & 0xFFu);
        va = static_cast<float>((col >> 24) & 0xFFu);
        if (l.nrm_fmt == 1u) {
            nx = static_cast<float>(static_cast<int8_t>(rd8(l.nrm_off))) * (1.0f / 127.0f);
            ny = static_cast<float>(static_cast<int8_t>(rd8(l.nrm_off + 1u))) * (1.0f / 127.0f);
            nz = static_cast<float>(static_cast<int8_t>(rd8(l.nrm_off + 2u))) * (1.0f / 127.0f);
        } else if (l.nrm_fmt == 2u) {
            nx = static_cast<float>(static_cast<int16_t>(rd16(l.nrm_off))) * (1.0f / 32767.0f);
            ny = static_cast<float>(static_cast<int16_t>(rd16(l.nrm_off + 2u))) * (1.0f / 32767.0f);
            nz = static_cast<float>(static_cast<int16_t>(rd16(l.nrm_off + 4u))) * (1.0f / 32767.0f);
        } else if (l.nrm_fmt == 3u) {
            nx = std::bit_cast<float>(rd32(l.nrm_off));
            ny = std::bit_cast<float>(rd32(l.nrm_off + 4u));
            nz = std::bit_cast<float>(rd32(l.nrm_off + 8u));
        }
        if (l.pos_fmt == 1u) {
            px = static_cast<float>(static_cast<int8_t>(rd8(l.pos_off))) * (1.0f / 128.0f);
            py = static_cast<float>(static_cast<int8_t>(rd8(l.pos_off + 1u))) * (1.0f / 128.0f);
            pz = static_cast<float>(static_cast<int8_t>(rd8(l.pos_off + 2u))) * (1.0f / 128.0f);
        } else if (l.pos_fmt == 2u) {
            px = static_cast<float>(static_cast<int16_t>(rd16(l.pos_off))) * (1.0f / 32768.0f);
            py = static_cast<float>(static_cast<int16_t>(rd16(l.pos_off + 2u))) * (1.0f / 32768.0f);
            pz = static_cast<float>(static_cast<int16_t>(rd16(l.pos_off + 4u))) * (1.0f / 32768.0f);
        } else if (l.pos_fmt == 3u) {
            px = std::bit_cast<float>(rd32(l.pos_off));
            py = std::bit_cast<float>(rd32(l.pos_off + 4u));
            pz = std::bit_cast<float>(rd32(l.pos_off + 8u));
        }
    } else {
        if (l.col_fmt != 0u) { vr = vg = vb = va = 0.0f; }
        if (l.nrm_fmt != 0u) { nx = ny = nz = 0.0f; }
        for (uint32_t m = 0u; m < l.morph_cnt; ++m) {
            const float mw = morph_weights_[m];
            if (mw == 0.0f) continue;
            const uint32_t base = m * l.single_stride;
            if (l.wgt_fmt != 0u) {
                for (uint32_t k = 0u; k < l.wgt_cnt; ++k) {
                    float wk = 0.0f;
                    if (l.wgt_fmt == 1u) wk = static_cast<float>(rd8(base + l.wgt_off + k)) * (1.0f / 128.0f);
                    else if (l.wgt_fmt == 2u) wk = static_cast<float>(rd16(base + l.wgt_off + k * 2u)) * (1.0f / 32768.0f);
                    else if (l.wgt_fmt == 3u) wk = std::bit_cast<float>(rd32(base + l.wgt_off + k * 4u));
                    weights[k] += wk * mw;
                }
            }
            if (l.tex_fmt == 1u) {
                u += static_cast<float>(rd8(base + l.tex_off)) * (1.0f / 128.0f) * mw;
                v += static_cast<float>(rd8(base + l.tex_off + 1u)) * (1.0f / 128.0f) * mw;
            } else if (l.tex_fmt == 2u) {
                u += static_cast<float>(rd16(base + l.tex_off)) * (1.0f / 32768.0f) * mw;
                v += static_cast<float>(rd16(base + l.tex_off + 2u)) * (1.0f / 32768.0f) * mw;
            } else if (l.tex_fmt == 3u) {
                u += std::bit_cast<float>(rd32(base + l.tex_off)) * mw;
                v += std::bit_cast<float>(rd32(base + l.tex_off + 4u)) * mw;
            }
            if (l.col_fmt != 0u) {
                uint32_t mc = material_ambient_;
                if (l.col_fmt == 7u) mc = rd32(base + l.col_off);
                else if (l.col_fmt == 4u) mc = rgb565_to_abgr8(rd16(base + l.col_off));
                else if (l.col_fmt == 5u) mc = rgba5551_to_abgr8(rd16(base + l.col_off));
                else if (l.col_fmt == 6u) mc = rgba4444_to_abgr8(rd16(base + l.col_off));
                vr += static_cast<float>(mc & 0xFFu) * mw;
                vg += static_cast<float>((mc >> 8) & 0xFFu) * mw;
                vb += static_cast<float>((mc >> 16) & 0xFFu) * mw;
                va += static_cast<float>((mc >> 24) & 0xFFu) * mw;
            }
            if (l.nrm_fmt == 1u) {
                nx += static_cast<float>(static_cast<int8_t>(rd8(base + l.nrm_off))) * (1.0f / 127.0f) * mw;
                ny += static_cast<float>(static_cast<int8_t>(rd8(base + l.nrm_off + 1u))) * (1.0f / 127.0f) * mw;
                nz += static_cast<float>(static_cast<int8_t>(rd8(base + l.nrm_off + 2u))) * (1.0f / 127.0f) * mw;
            } else if (l.nrm_fmt == 2u) {
                nx += static_cast<float>(static_cast<int16_t>(rd16(base + l.nrm_off))) * (1.0f / 32767.0f) * mw;
                ny += static_cast<float>(static_cast<int16_t>(rd16(base + l.nrm_off + 2u))) * (1.0f / 32767.0f) * mw;
                nz += static_cast<float>(static_cast<int16_t>(rd16(base + l.nrm_off + 4u))) * (1.0f / 32767.0f) * mw;
            } else if (l.nrm_fmt == 3u) {
                nx += std::bit_cast<float>(rd32(base + l.nrm_off)) * mw;
                ny += std::bit_cast<float>(rd32(base + l.nrm_off + 4u)) * mw;
                nz += std::bit_cast<float>(rd32(base + l.nrm_off + 8u)) * mw;
            }
            if (l.pos_fmt == 1u) {
                px += static_cast<float>(static_cast<int8_t>(rd8(base + l.pos_off))) * (1.0f / 128.0f) * mw;
                py += static_cast<float>(static_cast<int8_t>(rd8(base + l.pos_off + 1u))) * (1.0f / 128.0f) * mw;
                pz += static_cast<float>(static_cast<int8_t>(rd8(base + l.pos_off + 2u))) * (1.0f / 128.0f) * mw;
            } else if (l.pos_fmt == 2u) {
                px += static_cast<float>(static_cast<int16_t>(rd16(base + l.pos_off))) * (1.0f / 32768.0f) * mw;
                py += static_cast<float>(static_cast<int16_t>(rd16(base + l.pos_off + 2u))) * (1.0f / 32768.0f) * mw;
                pz += static_cast<float>(static_cast<int16_t>(rd16(base + l.pos_off + 4u))) * (1.0f / 32768.0f) * mw;
            } else if (l.pos_fmt == 3u) {
                px += std::bit_cast<float>(rd32(base + l.pos_off)) * mw;
                py += std::bit_cast<float>(rd32(base + l.pos_off + 4u)) * mw;
                pz += std::bit_cast<float>(rd32(base + l.pos_off + 8u)) * mw;
            }
        }
        if (l.col_fmt != 0u) {
            col = (clamp_u8(static_cast<int32_t>(va + 0.5f)) << 24) |
                  (clamp_u8(static_cast<int32_t>(vb + 0.5f)) << 16) |
                  (clamp_u8(static_cast<int32_t>(vg + 0.5f)) << 8) |
                  clamp_u8(static_cast<int32_t>(vr + 0.5f));
        }
    }

    // Bone skinning
    if (l.wgt_fmt != 0u) {
        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
        float snx = 0.0f, sny = 0.0f, snz = 0.0f;
        for (uint32_t k = 0u; k < l.wgt_cnt; ++k) {
            if (weights[k] == 0.0f) continue;
            float bx = 0.0f, by = 0.0f, bz = 0.0f;
            mul_4x3_point(bone_mtx_[k], px, py, pz, bx, by, bz);
            sx += bx * weights[k];
            sy += by * weights[k];
            sz += bz * weights[k];
            if (l.nrm_fmt != 0u) {
                float bnx = 0.0f, bny = 0.0f, bnz = 0.0f;
                mul_4x3_vec(bone_mtx_[k], nx, ny, nz, bnx, bny, bnz);
                snx += bnx * weights[k];
                sny += bny * weights[k];
                snz += bnz * weights[k];
            }
        }
        px = sx; py = sy; pz = sz;
        if (l.nrm_fmt != 0u) { nx = snx; ny = sny; nz = snz; }
    }

    float wx = 0.0f, wy = 0.0f, wz = 0.0f;
    mul_4x3_point(world_mtx_, px, py, pz, wx, wy, wz);

    // Optional texture matrix / UV scale+offset
    if (tex_map_mode_ == 1u) {
        float tu = 0.0f, tv = 0.0f, tq = 0.0f;
        mul_4x3_point(tgen_mtx_, u, v, 1.0f, tu, tv, tq);
        u = tu;
        v = tv;
    } else {
        u = u * tex_scale_u_ + tex_offset_u_;
        v = v * tex_scale_v_ + tex_offset_v_;
    }

    // Optional hardware lighting in world space
    if (lighting_enable_) {
        float wnx = 0.0f, wny = 0.0f, wnz = 1.0f;
        if (l.nrm_fmt != 0u) {
            mul_4x3_vec(world_mtx_, nx, ny, nz, wnx, wny, wnz);
            const float nlen = core::fmath::sqrt_f(wnx * wnx + wny * wny + wnz * wnz);
            if (nlen > 1e-6f) {
                const float inv_n = 1.0f / nlen;
                wnx *= inv_n; wny *= inv_n; wnz *= inv_n;
            }
        }
        const uint32_t amb_src = (l.col_fmt != 0u && (material_update_ & 1u) != 0u) ? col : material_ambient_;
        const uint32_t dif_src = (l.col_fmt != 0u && (material_update_ & 2u) != 0u) ? col : material_diffuse_;
        const float mar = static_cast<float>(amb_src & 0xFFu) * (1.0f / 255.0f);
        const float mag = static_cast<float>((amb_src >> 8) & 0xFFu) * (1.0f / 255.0f);
        const float mab = static_cast<float>((amb_src >> 16) & 0xFFu) * (1.0f / 255.0f);
        const float mdr = static_cast<float>(dif_src & 0xFFu) * (1.0f / 255.0f);
        const float mdg = static_cast<float>((dif_src >> 8) & 0xFFu) * (1.0f / 255.0f);
        const float mdb = static_cast<float>((dif_src >> 16) & 0xFFu) * (1.0f / 255.0f);

        float lr = static_cast<float>(material_emissive_ & 0xFFu) +
                   static_cast<float>(ambient_color_ & 0xFFu) * mar;
        float lg = static_cast<float>((material_emissive_ >> 8) & 0xFFu) +
                   static_cast<float>((ambient_color_ >> 8) & 0xFFu) * mag;
        float lb = static_cast<float>((material_emissive_ >> 16) & 0xFFu) +
                   static_cast<float>((ambient_color_ >> 16) & 0xFFu) * mab;

        for (int li = 0; li < 4; ++li) {
            if (!light_enable_[li]) continue;
            lr += static_cast<float>(light_ambient_[li] & 0xFFu) * mar;
            lg += static_cast<float>((light_ambient_[li] >> 8) & 0xFFu) * mag;
            lb += static_cast<float>((light_ambient_[li] >> 16) & 0xFFu) * mab;

            float lx = light_pos_[li][0];
            float ly = light_pos_[li][1];
            float lz = light_pos_[li][2];
            const uint32_t ltype = (light_type_[li] >> 8) & 3u;
            if (ltype != 0u) {  // Point / Spot
                lx -= wx; ly -= wy; lz -= wz;
            }
            const float llen = core::fmath::sqrt_f(lx * lx + ly * ly + lz * lz);
            if (llen > 1e-6f) {
                const float inv_l = 1.0f / llen;
                const float ndotl = std::max(0.0f, wnx * lx * inv_l + wny * ly * inv_l + wnz * lz * inv_l);
                lr += static_cast<float>(light_diffuse_[li] & 0xFFu) * mdr * ndotl;
                lg += static_cast<float>((light_diffuse_[li] >> 8) & 0xFFu) * mdg * ndotl;
                lb += static_cast<float>((light_diffuse_[li] >> 16) & 0xFFu) * mdb * ndotl;
            }
        }
        vr = std::min(255.0f, std::max(0.0f, lr));
        vg = std::min(255.0f, std::max(0.0f, lg));
        vb = std::min(255.0f, std::max(0.0f, lb));
        va = static_cast<float>((amb_src >> 24) & 0xFFu);
    }

    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    mul_4x3_point(view_mtx_, wx, wy, wz, vx, vy, vz);
    mul_4x4_point(proj_mtx_, vx, vy, vz, out.cx, out.cy, out.cz, out.cw);

    out.u = u * static_cast<float>(tex_w_[0]);
    out.v = v * static_cast<float>(tex_h_[0]);
    out.r = vr;
    out.g = vg;
    out.b = vb;
    out.a = va;
}

PspGe::ScreenVertex PspGe::project_clip_vertex(const ClipVertex& cv) const noexcept {
    ScreenVertex sv{};
    const float inv_w = (core::fmath::fabs_f(cv.cw) > 1e-6f) ? (1.0f / cv.cw) : 1.0f;
    sv.x = (cv.cx * inv_w) * vp_xscale_ + vp_xcenter_ - offset_x_;
    sv.y = (cv.cy * inv_w) * vp_yscale_ + vp_ycenter_ - offset_y_;
    sv.z = (cv.cz * inv_w) * vp_zscale_ + vp_zcenter_;
    sv.inv_w = inv_w;
    sv.u = cv.u;
    sv.v = cv.v;
    sv.r = cv.r;
    sv.g = cv.g;
    sv.b = cv.b;
    sv.a = cv.a;
    return sv;
}

void PspGe::submit_3d_triangle(core::PspMemory& mem,
                               uint8_t* vram,
                               const uint8_t* tex_ptr,
                               uint32_t tex_limit,
                               const ClipVertex& c0,
                               const ClipVertex& c1,
                               const ClipVertex& c2,
                               bool flip_winding) noexcept {
    // Near-plane clipping in homogeneous clip space: cz + cw >= 0 (and cw > 0).
    constexpr float kEpsW = 1e-4f;
    ClipVertex in_poly[3] = {c0, c1, c2};
    if (flip_winding) {
        std::swap(in_poly[1], in_poly[2]);
    }

    ClipVertex clipped[4]{};
    int out_cnt = 0;

    auto lerp_clip = [](const ClipVertex& a, const ClipVertex& b, float t) noexcept -> ClipVertex {
        ClipVertex r{};
        r.cx = a.cx + (b.cx - a.cx) * t;
        r.cy = a.cy + (b.cy - a.cy) * t;
        r.cz = a.cz + (b.cz - a.cz) * t;
        r.cw = a.cw + (b.cw - a.cw) * t;
        r.u  = a.u  + (b.u  - a.u)  * t;
        r.v  = a.v  + (b.v  - a.v)  * t;
        r.r  = a.r  + (b.r  - a.r)  * t;
        r.g  = a.g  + (b.g  - a.g)  * t;
        r.b  = a.b  + (b.b  - a.b)  * t;
        r.a  = a.a  + (b.a  - a.a)  * t;
        return r;
    };

    for (int i = 0; i < 3; ++i) {
        const ClipVertex& cur = in_poly[i];
        const ClipVertex& nxt = in_poly[(i + 1) % 3];
        const float d_cur = cur.cz + cur.cw;
        const float d_nxt = nxt.cz + nxt.cw;
        const bool in_cur = (cur.cw > kEpsW) && (d_cur >= 0.0f);
        const bool in_nxt = (nxt.cw > kEpsW) && (d_nxt >= 0.0f);
        if (in_cur) {
            clipped[out_cnt++] = cur;
        }
        if (in_cur != in_nxt) {
            const float denom = d_cur - d_nxt;
            if (core::fmath::fabs_f(denom) > 1e-6f) {
                const float t = std::clamp(d_cur / denom, 0.0f, 1.0f);
                clipped[out_cnt++] = lerp_clip(cur, nxt, t);
            }
        }
    }

    if (out_cnt < 3) {
        return;
    }

    for (int i = 1; i + 1 < out_cnt; ++i) {
        const ScreenVertex s0 = project_clip_vertex(clipped[0]);
        const ScreenVertex s1 = project_clip_vertex(clipped[i]);
        const ScreenVertex s2 = project_clip_vertex(clipped[i + 1]);
        rasterize_triangle(mem, vram, tex_ptr, tex_limit, s0, s1, s2, true, false);
    }
}

void PspGe::rasterize_triangle(core::PspMemory& mem,
                               uint8_t* vram,
                               const uint8_t* tex_ptr,
                               uint32_t tex_limit,
                               const ScreenVertex& in0,
                               const ScreenVertex& in1,
                               const ScreenVertex& in2,
                               bool perspective,
                               bool is_2d) noexcept {
    if (is_hd_target()) {
        if (color_test_enable_ && (color_test_func_ & 3u) == 0u) {
            return;
        }
        if (enqueue_hd_triangle(mem, tex_ptr, tex_limit, in0, in1, in2, perspective, is_2d)) {
            return;
        }
    }
    ScreenVertex v0 = in0;
    ScreenVertex v1 = in1;
    ScreenVertex v2 = in2;

    float area = (v1.x - v0.x) * (v2.y - v0.y) - (v1.y - v0.y) * (v2.x - v0.x);
    if (core::fmath::fabs_f(area) < 1e-5f) {
        return;
    }

    // Backface culling applies only to 3D primitives outside CLEAR_MODE.
    // On PSP GE hardware, register 0x9B (CULL/GU_FRONTFACE) sets the culled winding in screen space
    // (+X right, +Y down): 0 (GU_CW) culls CW (area > 0) and keeps CCW (area < 0); 1 (GU_CCW) culls CCW.
    if (!is_2d && cull_enable_ && (clear_mode_ & 1u) == 0u) {
        if ((front_face_ == 0u && area > 0.0f) || (front_face_ != 0u && area < 0.0f)) {
            return;
        }
    }

    // Normalize triangle to CW (area > 0) for consistent half-space edge tests & top-left fill rule.
    if (area < 0.0f) {
        std::swap(v1, v2);
        area = -area;
    }

    const int32_t clip_x1 = std::max(0, std::max(scissor_x1_, region_x1_));
    const int32_t clip_y1 = std::max(0, std::max(scissor_y1_, region_y1_));
    const int32_t clip_x2 = std::min(scissor_x2_, region_x2_);
    const int32_t clip_y2 = std::min(scissor_y2_, region_y2_);
    if (clip_x1 > clip_x2 || clip_y1 > clip_y2) {
        return;
    }

    const int32_t min_x = std::max(clip_x1, static_cast<int32_t>(core::fmath::floor_f(std::min({v0.x, v1.x, v2.x}))));
    const int32_t max_x = std::min(clip_x2, static_cast<int32_t>(core::fmath::ceil_f(std::max({v0.x, v1.x, v2.x}))));
    const int32_t min_y = std::max(clip_y1, static_cast<int32_t>(core::fmath::floor_f(std::min({v0.y, v1.y, v2.y}))));
    const int32_t max_y = std::min(clip_y2, static_cast<int32_t>(core::fmath::ceil_f(std::max({v0.y, v1.y, v2.y}))));
    if (min_x > max_x || min_y > max_y) {
        return;
    }

    const float inv_area = 1.0f / area;

    // Edge coefficients for CW triangle (v0, v1, v2):
    // E_k(x, y) = (bx - ax) * (y - ay) - (by - ay) * (x - ax)
    // E0 is opposite v0 (edge v1->v2), E1 opposite v1 (edge v2->v0), E2 opposite v2 (edge v0->v1).
    const float a0 = -(v2.y - v1.y), b0 = (v2.x - v1.x);
    const float a1 = -(v0.y - v2.y), b1 = (v0.x - v2.x);
    const float a2 = -(v1.y - v0.y), b2 = (v1.x - v0.x);

    const bool tl0 = is_top_left_edge(v1.x, v1.y, v2.x, v2.y);
    const bool tl1 = is_top_left_edge(v2.x, v2.y, v0.x, v0.y);
    const bool tl2 = is_top_left_edge(v0.x, v0.y, v1.x, v1.y);

    const bool use_tex = texture_enable_ && ((clear_mode_ & 1u) == 0u);
    const bool flat_col = (shade_mode_ == 0u) ||
                          (v0.r == v1.r && v1.r == v2.r &&
                           v0.g == v1.g && v1.g == v2.g &&
                           v0.b == v1.b && v1.b == v2.b &&
                           v0.a == v1.a && v1.a == v2.a);
    const uint32_t const_abgr = (clamp_u8(static_cast<int32_t>(in2.a + 0.5f)) << 24) |
                                (clamp_u8(static_cast<int32_t>(in2.b + 0.5f)) << 16) |
                                (clamp_u8(static_cast<int32_t>(in2.g + 0.5f)) << 8) |
                                clamp_u8(static_cast<int32_t>(in2.r + 0.5f));

    const float u0w = perspective ? v0.u * v0.inv_w : v0.u;
    const float u1w = perspective ? v1.u * v1.inv_w : v1.u;
    const float u2w = perspective ? v2.u * v2.inv_w : v2.u;
    const float v0w = perspective ? v0.v * v0.inv_w : v0.v;
    const float v1w = perspective ? v1.v * v1.inv_w : v1.v;
    const float v2w = perspective ? v2.v * v2.inv_w : v2.v;

    const float start_x = static_cast<float>(min_x) + 0.5f;
    const float start_y = static_cast<float>(min_y) + 0.5f;
    float row_e0 = b0 * (start_y - v1.y) + a0 * (start_x - v1.x);
    float row_e1 = b1 * (start_y - v2.y) + a1 * (start_x - v2.x);
    float row_e2 = b2 * (start_y - v0.y) + a2 * (start_x - v0.x);

    // Pre-hoist direct VRAM, Z-buffer, and T4/T8 texture parameters once per triangle.
    const uint32_t fmt = pixel_mode_ & 3u;
    const uint32_t fb_bpp = (fmt == 3u) ? 4u : 2u;
    const uint32_t fb_off_base = fb_ptr_ & 0x001FFFFFu;
    const uint32_t zb_off_base = zb_ptr_ & 0x001FFFFFu;
    const uint32_t max_fb_off = fb_off_base +
        (static_cast<uint32_t>(max_y) * fb_stride_ + static_cast<uint32_t>(max_x) + 1u) * fb_bpp;
    const uint32_t max_zb_off = zb_off_base +
        (static_cast<uint32_t>(max_y) * zb_stride_ + static_cast<uint32_t>(max_x) + 1u) * 2u;
    const bool fast_fb = (vram != nullptr) && ((clear_mode_ & 1u) == 0u) && !color_test_enable_ &&
                         (pmskc_ == 0u) && (pmska_ == 0u) &&
                         (max_fb_off <= core::psp_mem::kVramSize) &&
                         (!ztest_enable_ || max_zb_off <= core::psp_mem::kVramSize);
    const bool early_z = fast_fb && ztest_enable_ && !alpha_test_enable_;
    const bool std_blend = alpha_blend_enable_ && ((alpha_blend_ & 0x7FFu) == 0x032u);

    const uint32_t tex_fmt = tex_format_ & 0xFu;
    const uint32_t tw = tex_w_[0];
    const uint32_t th = tex_h_[0];
    const uint32_t bufw = (tex_bufw_[0] != 0u) ? tex_bufw_[0] : tw;
    const bool swizzled = (tex_mode_ & 1u) != 0u;
    const bool clamp_u = (tex_wrap_ & 1u) != 0u;
    const bool clamp_v = (tex_wrap_ & 0x100u) != 0u;
    const int32_t tw_max = static_cast<int32_t>(tw - 1u);
    const int32_t th_max = static_cast<int32_t>(th - 1u);
    const uint32_t bpp_bits = (tex_fmt == 4u) ? 4u : ((tex_fmt == 5u) ? 8u : ((tex_fmt == 3u) ? 32u : 16u));
    const uint32_t row_bytes = std::max(1u, (bufw * bpp_bits) >> 3);
    const uint32_t tiles_per_row = std::max(1u, row_bytes >> 4);
    const uint32_t max_tex_needed = swizzled
        ? (((th + 7u) >> 3) * tiles_per_row * 128u)
        : (th * row_bytes);
    const bool fast_clut = use_tex && (tex_ptr != nullptr) && (tex_fmt == 4u || tex_fmt == 5u) &&
                           (tw <= bufw) && (max_tex_needed <= tex_limit);
    const bool fast_direct = use_tex && (tex_ptr != nullptr) && (tex_fmt <= 3u) &&
                             (tw <= bufw) && (max_tex_needed <= tex_limit);
    const bool fast_tex_replace = ((tex_func_ & 7u) == 3u) && ((tex_func_ & 0x100u) != 0u);
    const bool fast_tex_mod_white = ((tex_func_ & 7u) == 0u) && ((tex_func_ & 0x100u) != 0u) &&
                                    flat_col && (const_abgr == 0xFFFFFFFFu);
    const uint32_t c_shift = (clut_format_ >> 2) & 0x1Fu;
    const uint32_t c_mask = (clut_format_ >> 8) & 0xFFu;
    const uint32_t c_start = ((clut_format_ >> 16) & 0x1Fu) << 4;
    const uint32_t c_wrap = ((clut_format_ & 3u) == 3u) ? 0xFFu : 0x1FFu;

    for (int32_t y = min_y; y <= max_y; ++y) {
        float e0 = row_e0;
        float e1 = row_e1;
        float e2 = row_e2;
        uint8_t* const fb_row = fast_fb ? (vram + fb_off_base + static_cast<uint32_t>(y) * fb_stride_ * fb_bpp) : nullptr;
        uint16_t* const zb_row = (fast_fb && ztest_enable_)
            ? reinterpret_cast<uint16_t*>(vram + zb_off_base + static_cast<uint32_t>(y) * zb_stride_ * 2u)
            : nullptr;
        bool entered = false;

        for (int32_t x = min_x; x <= max_x; ++x) {
            const bool inside = (tl0 ? (e0 >= 0.0f) : (e0 > 0.0f)) &&
                                (tl1 ? (e1 >= 0.0f) : (e1 > 0.0f)) &&
                                (tl2 ? (e2 >= 0.0f) : (e2 > 0.0f));
            if (inside) {
                entered = true;
                const float w0 = e0 * inv_area;
                const float w1 = e1 * inv_area;
                const float w2 = e2 * inv_area;

                const float zf = w0 * v0.z + w1 * v1.z + w2 * v2.z;
                const uint16_t z16 = static_cast<uint16_t>(std::clamp(zf, 0.0f, 65535.0f));

                // Early-Z rejection skips perspective division, texture lookup, and shading on occluded fragments!
                if (early_z) {
                    if (!compare_func(ztest_func_, z16, zb_row[x])) {
                        e0 += a0;
                        e1 += a1;
                        e2 += a2;
                        continue;
                    }
                }

                uint32_t vert_abgr = const_abgr;
                if (!flat_col) {
                    const uint32_t cr = clamp_u8(static_cast<int32_t>(w0 * v0.r + w1 * v1.r + w2 * v2.r + 0.5f));
                    const uint32_t cg = clamp_u8(static_cast<int32_t>(w0 * v0.g + w1 * v1.g + w2 * v2.g + 0.5f));
                    const uint32_t cb = clamp_u8(static_cast<int32_t>(w0 * v0.b + w1 * v1.b + w2 * v2.b + 0.5f));
                    const uint32_t ca = clamp_u8(static_cast<int32_t>(w0 * v0.a + w1 * v1.a + w2 * v2.a + 0.5f));
                    vert_abgr = (ca << 24) | (cb << 16) | (cg << 8) | cr;
                }

                uint32_t frag_abgr = vert_abgr;
                if (use_tex) {
                    float u_tex = w0 * u0w + w1 * u1w + w2 * u2w;
                    float v_tex = w0 * v0w + w1 * v1w + w2 * v2w;
                    if (perspective) {
                        const float iw = w0 * v0.inv_w + w1 * v1.inv_w + w2 * v2.inv_w;
                        if (core::fmath::fabs_f(iw) > 1e-7f) {
                            const float w_corr = 1.0f / iw;
                            u_tex *= w_corr;
                            v_tex *= w_corr;
                        }
                    }
                    uint32_t tex_abgr = 0u;
                    if (fast_clut) {
                        int32_t tx = static_cast<int32_t>(u_tex);
                        if (u_tex < static_cast<float>(tx)) --tx;
                        int32_t ty = static_cast<int32_t>(v_tex);
                        if (v_tex < static_cast<float>(ty)) --ty;
                        if (clamp_u) { if (tx < 0) tx = 0; else if (tx > tw_max) tx = tw_max; }
                        else { tx &= tw_max; }
                        if (clamp_v) { if (ty < 0) ty = 0; else if (ty > th_max) ty = th_max; }
                        else { ty &= th_max; }
                        const uint32_t ux = static_cast<uint32_t>(tx);
                        const uint32_t uy = static_cast<uint32_t>(ty);
                        const uint32_t bx = (tex_fmt == 4u) ? (ux >> 1) : ux;
                        const uint32_t byte_off = swizzled
                            ? ((((uy >> 3) * tiles_per_row + (bx >> 4)) << 7) + ((uy & 7u) << 4) + (bx & 15u))
                            : (uy * row_bytes + bx);
                        const uint32_t raw_b = tex_ptr[byte_off];
                        const uint32_t idx = (tex_fmt == 4u) ? ((ux & 1u) ? (raw_b >> 4) : (raw_b & 0xFu)) : raw_b;
                        const uint32_t ci = (((idx >> c_shift) & c_mask) + c_start) & c_wrap;
                        tex_abgr = clut_rgba_[ci];
                    } else if (fast_direct) {
                        int32_t tx = static_cast<int32_t>(u_tex);
                        if (u_tex < static_cast<float>(tx)) --tx;
                        int32_t ty = static_cast<int32_t>(v_tex);
                        if (v_tex < static_cast<float>(ty)) --ty;
                        if (clamp_u) { if (tx < 0) tx = 0; else if (tx > tw_max) tx = tw_max; }
                        else { tx &= tw_max; }
                        if (clamp_v) { if (ty < 0) ty = 0; else if (ty > th_max) ty = th_max; }
                        else { ty &= th_max; }
                        const uint32_t ux = static_cast<uint32_t>(tx);
                        const uint32_t uy = static_cast<uint32_t>(ty);
                        const uint32_t bx = (tex_fmt == 3u) ? (ux << 2) : (ux << 1);
                        const uint32_t byte_off = swizzled
                            ? ((((uy >> 3) * tiles_per_row + (bx >> 4)) << 7) + ((uy & 7u) << 4) + (bx & 15u))
                            : (uy * row_bytes + bx);
                        if (tex_fmt == 3u) {
                            std::memcpy(&tex_abgr, tex_ptr + byte_off, 4u);
                        } else {
                            uint16_t raw16 = 0u;
                            std::memcpy(&raw16, tex_ptr + byte_off, 2u);
                            tex_abgr = psp_pixel_to_abgr8(raw16, tex_fmt);
                        }
                    } else {
                        tex_abgr = sample_texture(mem, tex_ptr, tex_limit, u_tex, v_tex);
                    }
                    if (fast_tex_replace || fast_tex_mod_white) {
                        frag_abgr = tex_abgr;
                    } else {
                        frag_abgr = combine_tex_func(tex_abgr, vert_abgr, tex_func_, tex_env_color_);
                    }
                }

                if (fast_fb) {
                    if (alpha_test_enable_) {
                        const uint32_t a = ((frag_abgr >> 24) & 0xFFu) & alpha_test_mask_;
                        const uint32_t ref = alpha_test_ref_ & alpha_test_mask_;
                        if (!compare_func(alpha_test_func_, a, ref)) {
                            e0 += a0;
                            e1 += a1;
                            e2 += a2;
                            continue;
                        }
                        if (ztest_enable_ && !compare_func(ztest_func_, z16, zb_row[x])) {
                            e0 += a0;
                            e1 += a1;
                            e2 += a2;
                            continue;
                        }
                    }
                    if (ztest_enable_ && !zmask_) {
                        zb_row[x] = z16;
                    }
                    if (!alpha_blend_enable_) {
                        if (fmt == 3u) {
                            std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &frag_abgr, 4u);
                        } else {
                            const uint16_t packed = static_cast<uint16_t>(abgr8_to_psp_pixel(frag_abgr, fmt));
                            std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &packed, 2u);
                        }
                    } else {
                        const uint32_t sa = frag_abgr >> 24;
                        if (std_blend && sa == 0u) {
                            // Fully transparent: no color write (Z already updated per PSP HW if !zmask).
                        } else if (std_blend && sa == 255u) {
                            if (fmt == 3u) {
                                std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &frag_abgr, 4u);
                            } else {
                                const uint16_t packed = static_cast<uint16_t>(abgr8_to_psp_pixel(frag_abgr, fmt));
                                std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &packed, 2u);
                            }
                        } else if (std_blend && fmt == 3u) {
                            uint32_t d32 = 0u;
                            std::memcpy(&d32, fb_row + static_cast<uint32_t>(x) * 4u, 4u);
                            const uint32_t inv_a = 255u - sa;
                            const uint32_t rr = mul255(frag_abgr & 0xFFu, sa) + mul255(d32 & 0xFFu, inv_a);
                            const uint32_t rg = mul255((frag_abgr >> 8) & 0xFFu, sa) + mul255((d32 >> 8) & 0xFFu, inv_a);
                            const uint32_t rb = mul255((frag_abgr >> 16) & 0xFFu, sa) + mul255((d32 >> 16) & 0xFFu, inv_a);
                            const uint32_t out32 = (d32 & 0xFF000000u) | (rb << 16) | (rg << 8) | rr;
                            std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &out32, 4u);
                        } else if (std_blend && fmt == 1u) {
                            uint16_t d16 = 0u;
                            std::memcpy(&d16, fb_row + static_cast<uint32_t>(x) * 2u, 2u);
                            const uint32_t inv_a = 255u - sa;
                            const uint32_t rr = mul255(frag_abgr & 0xFFu, sa) + mul255(expand_5_to_8(d16 & 0x1Fu), inv_a);
                            const uint32_t rg = mul255((frag_abgr >> 8) & 0xFFu, sa) + mul255(expand_5_to_8((d16 >> 5) & 0x1Fu), inv_a);
                            const uint32_t rb = mul255((frag_abgr >> 16) & 0xFFu, sa) + mul255(expand_5_to_8((d16 >> 10) & 0x1Fu), inv_a);
                            const uint16_t out16 = static_cast<uint16_t>(((rr >> 3) & 0x1Fu) |
                                                                         (((rg >> 3) & 0x1Fu) << 5) |
                                                                         (((rb >> 3) & 0x1Fu) << 10) |
                                                                         (sa >= 128u ? 0x8000u : 0u));
                            std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &out16, 2u);
                        } else {
                            uint32_t old_raw = 0u;
                            if (fmt == 3u) {
                                std::memcpy(&old_raw, fb_row + static_cast<uint32_t>(x) * 4u, 4u);
                            } else {
                                uint16_t t = 0u;
                                std::memcpy(&t, fb_row + static_cast<uint32_t>(x) * 2u, 2u);
                                old_raw = t;
                            }
                            const uint32_t out_abgr = apply_alpha_blend(
                                frag_abgr, psp_pixel_to_abgr8(old_raw, fmt), alpha_blend_, blend_fix_a_, blend_fix_b_);
                            if (fmt == 3u) {
                                std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &out_abgr, 4u);
                            } else {
                                const uint16_t out16 = static_cast<uint16_t>(abgr8_to_psp_pixel(out_abgr, fmt));
                                std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &out16, 2u);
                            }
                        }
                    }
                } else {
                    write_fragment(mem, vram, x, y, z16, frag_abgr);
                }
            } else if (entered) {
                break;
            }
            e0 += a0;
            e1 += a1;
            e2 += a2;
        }
        row_e0 += b0;
        row_e1 += b1;
        row_e2 += b2;
    }
    ++primitives_drawn_;
}

void PspGe::rasterize_sprite(core::PspMemory& mem,
                             uint8_t* vram,
                             const uint8_t* tex_ptr,
                             uint32_t tex_limit,
                             const ScreenVertex& v0,
                             const ScreenVertex& v1) noexcept {
    if (is_hd_target()) {
        if (color_test_enable_ && (color_test_func_ & 3u) == 0u) {
            return;
        }
        if (enqueue_hd_sprite(mem, tex_ptr, tex_limit, v0, v1)) {
            return;
        }
    }
    const float fx0 = std::min(v0.x, v1.x);
    const float fx1 = std::max(v0.x, v1.x);
    const float fy0 = std::min(v0.y, v1.y);
    const float fy1 = std::max(v0.y, v1.y);

    const int32_t clip_x1 = std::max(0, std::max(scissor_x1_, region_x1_));
    const int32_t clip_y1 = std::max(0, std::max(scissor_y1_, region_y1_));
    const int32_t clip_x2 = std::min(scissor_x2_, region_x2_);
    const int32_t clip_y2 = std::min(scissor_y2_, region_y2_);

    const int32_t x0 = std::max(clip_x1, static_cast<int32_t>(core::fmath::floor_f(fx0)));
    const int32_t y0 = std::max(clip_y1, static_cast<int32_t>(core::fmath::floor_f(fy0)));
    const int32_t x1 = std::min(clip_x2 + 1, static_cast<int32_t>(core::fmath::floor_f(fx1)));
    const int32_t y1 = std::min(clip_y2 + 1, static_cast<int32_t>(core::fmath::floor_f(fy1)));
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    // PSP SPRITES take flat color & Z from vertex 1.
    const uint32_t col = (clamp_u8(static_cast<int32_t>(v1.a + 0.5f)) << 24) |
                         (clamp_u8(static_cast<int32_t>(v1.b + 0.5f)) << 16) |
                         (clamp_u8(static_cast<int32_t>(v1.g + 0.5f)) << 8) |
                         clamp_u8(static_cast<int32_t>(v1.r + 0.5f));
    const uint16_t z16 = static_cast<uint16_t>(std::clamp(v1.z, 0.0f, 65535.0f));

    // Ultra-fast clear path for full-screen / rect clears in CLEAR_MODE.
    if ((clear_mode_ & 1u) != 0u && vram) {
        const bool clr_col = (clear_mode_ & 0x100u) != 0u;
        const bool clr_alp = (clear_mode_ & 0x200u) != 0u;
        const bool clr_dep = (clear_mode_ & 0x400u) != 0u;
        const uint32_t fmt = pixel_mode_ & 3u;
        const uint32_t fb_off_base = fb_ptr_ & 0x001FFFFFu;
        const uint32_t zb_off_base = zb_ptr_ & 0x001FFFFFu;

        if (clr_col && clr_alp) {
            if (fmt == 3u) {
                for (int32_t y = y0; y < y1; ++y) {
                    const uint32_t row_off = (fb_off_base + (static_cast<uint32_t>(y) * fb_stride_ + static_cast<uint32_t>(x0)) * 4u) & 0x001FFFFCu;
                    const uint32_t span = static_cast<uint32_t>(x1 - x0);
                    if (row_off + span * 4u <= core::psp_mem::kVramSize) {
                        uint8_t* dst = vram + row_off;
                        for (uint32_t i = 0u; i < span; ++i) {
                            std::memcpy(dst + i * 4u, &col, 4u);
                        }
                    }
                }
            } else {
                const uint16_t packed = static_cast<uint16_t>(abgr8_to_psp_pixel(col, fmt));
                for (int32_t y = y0; y < y1; ++y) {
                    const uint32_t row_off = (fb_off_base + (static_cast<uint32_t>(y) * fb_stride_ + static_cast<uint32_t>(x0)) * 2u) & 0x001FFFFEu;
                    const uint32_t span = static_cast<uint32_t>(x1 - x0);
                    if (row_off + span * 2u <= core::psp_mem::kVramSize) {
                        uint8_t* dst = vram + row_off;
                        for (uint32_t i = 0u; i < span; ++i) {
                            std::memcpy(dst + i * 2u, &packed, 2u);
                        }
                    }
                }
            }
        } else if (clr_col || clr_alp) {
            for (int32_t y = y0; y < y1; ++y) {
                for (int32_t x = x0; x < x1; ++x) {
                    write_fragment(mem, vram, x, y, z16, col);
                }
            }
            ++primitives_drawn_;
            return;
        }
        if (clr_dep) {
            for (int32_t y = y0; y < y1; ++y) {
                const uint32_t row_off = (zb_off_base + (static_cast<uint32_t>(y) * zb_stride_ + static_cast<uint32_t>(x0)) * 2u) & 0x001FFFFEu;
                const uint32_t span = static_cast<uint32_t>(x1 - x0);
                if (row_off + span * 2u <= core::psp_mem::kVramSize) {
                    uint8_t* dst = vram + row_off;
                    for (uint32_t i = 0u; i < span; ++i) {
                        std::memcpy(dst + i * 2u, &z16, 2u);
                    }
                }
            }
        }
        ++primitives_drawn_;
        return;
    }

    const bool use_tex = texture_enable_ && ((clear_mode_ & 1u) == 0u);
    const float u_left = (v0.x <= v1.x) ? v0.u : v1.u;
    const float u_right = (v0.x <= v1.x) ? v1.u : v0.u;
    const float v_top = (v0.y <= v1.y) ? v0.v : v1.v;
    const float v_bot = (v0.y <= v1.y) ? v1.v : v0.v;
    const float dx = std::max(1e-5f, fx1 - fx0);
    const float dy = std::max(1e-5f, fy1 - fy0);
    const float du_dx = (u_right - u_left) / dx;
    const float dv_dy = (v_bot - v_top) / dy;

    for (int32_t y = y0; y < y1; ++y) {
        const float v_tex = v_top + ((static_cast<float>(y) + 0.5f) - fy0) * dv_dy;
        float u_tex = u_left + ((static_cast<float>(x0) + 0.5f) - fx0) * du_dx;
        for (int32_t x = x0; x < x1; ++x) {
            uint32_t frag = col;
            if (use_tex) {
                const uint32_t tex_abgr = sample_texture(mem, tex_ptr, tex_limit, u_tex, v_tex);
                frag = combine_tex_func(tex_abgr, col, tex_func_, tex_env_color_);
            }
            write_fragment(mem, vram, x, y, z16, frag);
            u_tex += du_dx;
        }
    }
    ++primitives_drawn_;
}

bool PspGe::try_rasterize_2d_quad_fast(uint8_t* vram,
                                       const uint8_t* tex_ptr,
                                       uint32_t tex_limit,
                                       const ScreenVertex& v0,
                                       const ScreenVertex& v1,
                                       const ScreenVertex& v2,
                                       const ScreenVertex& v3) noexcept {
    if (!vram || ztest_enable_ || color_test_enable_ || pmskc_ != 0u || pmska_ != 0u ||
        (clear_mode_ & 1u) != 0u) {
        return false;
    }
    // Require uniform vertex color across all 4 corners.
    if (v0.r != v1.r || v1.r != v2.r || v2.r != v3.r ||
        v0.g != v1.g || v1.g != v2.g || v2.g != v3.g ||
        v0.b != v1.b || v1.b != v2.b || v2.b != v3.b ||
        v0.a != v1.a || v1.a != v2.a || v2.a != v3.a) {
        return false;
    }

    // Check axis-aligned rectangle + axis-aligned UV mapping (both perimeter orientations).
    float x_start = 0.0f, x_end = 0.0f, y_start = 0.0f, y_end = 0.0f;
    float u_start = 0.0f, u_end = 0.0f, v_start = 0.0f, v_end = 0.0f;
    if (v0.y == v1.y && v2.y == v3.y && v0.x == v3.x && v1.x == v2.x &&
        (!texture_enable_ || (v0.v == v1.v && v2.v == v3.v && v0.u == v3.u && v1.u == v2.u))) {
        x_start = v0.x; x_end = v1.x;
        y_start = v0.y; y_end = v3.y;
        u_start = v0.u; u_end = v1.u;
        v_start = v0.v; v_end = v3.v;
    } else if (v0.x == v1.x && v2.x == v3.x && v0.y == v3.y && v1.y == v2.y &&
               (!texture_enable_ || (v0.u == v1.u && v2.u == v3.u && v0.v == v3.v && v1.v == v2.v))) {
        x_start = v0.x; x_end = v3.x;
        y_start = v0.y; y_end = v1.y;
        u_start = v0.u; u_end = v3.u;
        v_start = v0.v; v_end = v1.v;
    } else {
        return false;
    }

    if (x_start > x_end) {
        std::swap(x_start, x_end);
        std::swap(u_start, u_end);
    }
    if (y_start > y_end) {
        std::swap(y_start, y_end);
        std::swap(v_start, v_end);
    }

    const float dx = x_end - x_start;
    const float dy = y_end - y_start;
    if (dx < 1e-5f || dy < 1e-5f) {
        return true;  // Degenerate quad: nothing to draw
    }

    const int32_t clip_x1 = std::max(0, std::max(scissor_x1_, region_x1_));
    const int32_t clip_y1 = std::max(0, std::max(scissor_y1_, region_y1_));
    const int32_t clip_x2 = std::min(scissor_x2_, region_x2_);
    const int32_t clip_y2 = std::min(scissor_y2_, region_y2_);
    const int32_t x0 = std::max(clip_x1, static_cast<int32_t>(core::fmath::ceil_f(x_start - 0.5f)));
    const int32_t x1 = std::min(clip_x2 + 1, static_cast<int32_t>(core::fmath::ceil_f(x_end - 0.5f)));
    const int32_t y0 = std::max(clip_y1, static_cast<int32_t>(core::fmath::ceil_f(y_start - 0.5f)));
    const int32_t y1 = std::min(clip_y2 + 1, static_cast<int32_t>(core::fmath::ceil_f(y_end - 0.5f)));
    if (x0 >= x1 || y0 >= y1) {
        return true;
    }

    const uint32_t fmt = pixel_mode_ & 3u;
    const uint32_t fb_bpp = (fmt == 3u) ? 4u : 2u;
    const uint32_t fb_off_base = fb_ptr_ & 0x001FFFFFu;
    const uint32_t max_fb_off = fb_off_base +
        (static_cast<uint32_t>(y1 - 1) * fb_stride_ + static_cast<uint32_t>(x1)) * fb_bpp;
    if (max_fb_off > core::psp_mem::kVramSize) {
        return false;
    }

    const uint32_t vert_abgr = (clamp_u8(static_cast<int32_t>(v0.a + 0.5f)) << 24) |
                               (clamp_u8(static_cast<int32_t>(v0.b + 0.5f)) << 16) |
                               (clamp_u8(static_cast<int32_t>(v0.g + 0.5f)) << 8) |
                               clamp_u8(static_cast<int32_t>(v0.r + 0.5f));
    const bool std_blend = alpha_blend_enable_ && ((alpha_blend_ & 0x7FFu) == 0x032u);

    auto blend_write_pixel = [&](uint8_t* fb_row, int32_t x, uint32_t src_abgr, uint16_t packed16) noexcept {
        if (!alpha_blend_enable_) {
            if (fmt == 3u) {
                std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &src_abgr, 4u);
            } else {
                std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &packed16, 2u);
            }
            return;
        }
        const uint32_t sa = src_abgr >> 24;
        if (std_blend) {
            if (sa == 0u) return;
            if (sa == 255u) {
                if (fmt == 3u) {
                    std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &src_abgr, 4u);
                } else {
                    std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &packed16, 2u);
                }
                return;
            }
            const uint32_t inv_a = 255u - sa;
            if (fmt == 1u) {  // Fast inline RGBA5551 blend
                uint16_t d16 = 0u;
                std::memcpy(&d16, fb_row + static_cast<uint32_t>(x) * 2u, 2u);
                const uint32_t dr = expand_5_to_8(d16 & 0x1Fu);
                const uint32_t dg = expand_5_to_8((d16 >> 5) & 0x1Fu);
                const uint32_t db = expand_5_to_8((d16 >> 10) & 0x1Fu);
                const uint32_t rr = mul255(src_abgr & 0xFFu, sa) + mul255(dr, inv_a);
                const uint32_t rg = mul255((src_abgr >> 8) & 0xFFu, sa) + mul255(dg, inv_a);
                const uint32_t rb = mul255((src_abgr >> 16) & 0xFFu, sa) + mul255(db, inv_a);
                const uint16_t out16 = static_cast<uint16_t>(((rr >> 3) & 0x1Fu) |
                                                             (((rg >> 3) & 0x1Fu) << 5) |
                                                             (((rb >> 3) & 0x1Fu) << 10) |
                                                             (sa >= 128u ? 0x8000u : 0u));
                std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &out16, 2u);
                return;
            }
            if (fmt == 3u) {  // Fast inline RGBA8888 blend
                uint32_t d32 = 0u;
                std::memcpy(&d32, fb_row + static_cast<uint32_t>(x) * 4u, 4u);
                const uint32_t rr = mul255(src_abgr & 0xFFu, sa) + mul255(d32 & 0xFFu, inv_a);
                const uint32_t rg = mul255((src_abgr >> 8) & 0xFFu, sa) + mul255((d32 >> 8) & 0xFFu, inv_a);
                const uint32_t rb = mul255((src_abgr >> 16) & 0xFFu, sa) + mul255((d32 >> 16) & 0xFFu, inv_a);
                const uint32_t out32 = (sa << 24) | (std::min(255u, rb) << 16) |
                                       (std::min(255u, rg) << 8) | std::min(255u, rr);
                std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &out32, 4u);
                return;
            }
        }
        uint32_t old_raw = 0u;
        if (fmt == 3u) {
            std::memcpy(&old_raw, fb_row + static_cast<uint32_t>(x) * 4u, 4u);
        } else {
            uint16_t t = 0u;
            std::memcpy(&t, fb_row + static_cast<uint32_t>(x) * 2u, 2u);
            old_raw = t;
        }
        const uint32_t out_abgr = apply_alpha_blend(
            src_abgr, psp_pixel_to_abgr8(old_raw, fmt), alpha_blend_, blend_fix_a_, blend_fix_b_);
        if (fmt == 3u) {
            std::memcpy(fb_row + static_cast<uint32_t>(x) * 4u, &out_abgr, 4u);
        } else {
            const uint16_t out16 = static_cast<uint16_t>(abgr8_to_psp_pixel(out_abgr, fmt));
            std::memcpy(fb_row + static_cast<uint32_t>(x) * 2u, &out16, 2u);
        }
    };

    // Fast path A: untextured solid/blended 2D rectangle.
    if (!texture_enable_) {
        if (alpha_test_enable_) {
            const uint32_t a = ((vert_abgr >> 24) & 0xFFu) & alpha_test_mask_;
            const uint32_t ref = alpha_test_ref_ & alpha_test_mask_;
            if (!compare_func(alpha_test_func_, a, ref)) {
                return true;
            }
        }
        const uint16_t packed16 = static_cast<uint16_t>(abgr8_to_psp_pixel(vert_abgr, fmt));
        for (int32_t y = y0; y < y1; ++y) {
            uint8_t* fb_row = vram + fb_off_base + static_cast<uint32_t>(y) * fb_stride_ * fb_bpp;
            for (int32_t x = x0; x < x1; ++x) {
                blend_write_pixel(fb_row, x, vert_abgr, packed16);
            }
        }
        primitives_drawn_ += 2u;
        return true;
    }

    // Fast path B: CLUT-indexed T4 (fmt 4) or T8 (fmt 5) textured 2D quad with pre-tinted LUT.
    const uint32_t tex_fmt = tex_format_ & 0xFu;
    if (!tex_ptr || (tex_fmt != 4u && tex_fmt != 5u)) {
        return false;
    }

    const uint32_t tw = tex_w_[0];
    const uint32_t th = tex_h_[0];
    const uint32_t bufw = (tex_bufw_[0] != 0u) ? tex_bufw_[0] : tw;
    if (tw > bufw) {
        return false;
    }
    const uint32_t bpp_bits = (tex_fmt == 4u) ? 4u : 8u;
    const uint32_t row_bytes = std::max(1u, (bufw * bpp_bits) >> 3);
    const bool swizzled = (tex_mode_ & 1u) != 0u;
    const uint32_t tiles_per_row = std::max(1u, row_bytes >> 4);
    const uint32_t max_tex_needed = swizzled
        ? (((th + 7u) >> 3) * tiles_per_row * 128u)
        : (th * row_bytes);
    if (max_tex_needed > tex_limit) {
        return false;
    }

    // Pre-compute tinted + alpha-tested + pre-packed CLUT LUT once per quad (16 entries for T4, 256 for T8)!
    const uint32_t lut_count = (tex_fmt == 4u) ? 16u : 256u;
    const uint32_t c_shift = (clut_format_ >> 2) & 0x1Fu;
    const uint32_t c_mask = (clut_format_ >> 8) & 0xFFu;
    const uint32_t c_start = ((clut_format_ >> 16) & 0x1Fu) << 4;
    const uint32_t c_wrap = ((clut_format_ & 3u) == 3u) ? 0xFFu : 0x1FFu;

    uint32_t eff_clut[256];
    uint16_t packed_clut[256];
    uint8_t pass_lut[256];
    bool any_pass = false;
    bool all_opaque = true;
    for (uint32_t i = 0u; i < lut_count; ++i) {
        const uint32_t ci = (((i >> c_shift) & c_mask) + c_start) & c_wrap;
        const uint32_t frag = combine_tex_func(clut_rgba_[ci], vert_abgr, tex_func_, tex_env_color_);
        eff_clut[i] = frag;
        packed_clut[i] = static_cast<uint16_t>(abgr8_to_psp_pixel(frag, fmt));
        bool pass = true;
        if (alpha_test_enable_) {
            const uint32_t a = ((frag >> 24) & 0xFFu) & alpha_test_mask_;
            const uint32_t ref = alpha_test_ref_ & alpha_test_mask_;
            pass = compare_func(alpha_test_func_, a, ref);
        }
        if (pass && std_blend && (frag >> 24) == 0u) {
            pass = false;
        }
        if (pass) {
            any_pass = true;
            if (alpha_blend_enable_ && !(std_blend && (frag >> 24) == 255u)) {
                all_opaque = false;
            }
        }
        pass_lut[i] = pass ? 1u : 0u;
    }
    if (!any_pass) {
        primitives_drawn_ += 2u;
        return true;
    }

    const float du_dx = (u_end - u_start) / dx;
    const float dv_dy = (v_end - v_start) / dy;
    const int32_t du_fp = static_cast<int32_t>(du_dx * 65536.0f);
    const int32_t u_fp_init = static_cast<int32_t>(
        (u_start + ((static_cast<float>(x0) + 0.5f) - x_start) * du_dx) * 65536.0f);
    const bool clamp_u = (tex_wrap_ & 1u) != 0u;
    const bool clamp_v = (tex_wrap_ & 0x100u) != 0u;
    const int32_t tw_max = static_cast<int32_t>(tw - 1u);
    const int32_t th_max = static_cast<int32_t>(th - 1u);
    const bool fast_opaque_16 = (fmt != 3u) && all_opaque;

    for (int32_t y = y0; y < y1; ++y) {
        const float v_tex = v_start + ((static_cast<float>(y) + 0.5f) - y_start) * dv_dy;
        int32_t ty = static_cast<int32_t>(v_tex);
        if (v_tex < static_cast<float>(ty)) --ty;
        if (clamp_v) {
            if (ty < 0) ty = 0;
            else if (ty > th_max) ty = th_max;
        } else {
            ty &= th_max;
        }
        const uint32_t uy = static_cast<uint32_t>(ty);
        const uint32_t row_tex_base = swizzled
            ? (((uy >> 3) * tiles_per_row) << 7) + ((uy & 7u) << 4)
            : (uy * row_bytes);
        const uint8_t* tex_row = tex_ptr + row_tex_base;
        uint8_t* fb_row = vram + fb_off_base + static_cast<uint32_t>(y) * fb_stride_ * fb_bpp;
        int32_t u_fp = u_fp_init;

        if (tex_fmt == 4u && swizzled) {
            if (fast_opaque_16) {
                auto* fb16 = reinterpret_cast<uint16_t*>(fb_row);
                for (int32_t x = x0; x < x1; ++x) {
                    int32_t tx = u_fp >> 16;
                    u_fp += du_fp;
                    if (clamp_u) { if (tx < 0) tx = 0; else if (tx > tw_max) tx = tw_max; }
                    else { tx &= tw_max; }
                    const uint32_t ux = static_cast<uint32_t>(tx);
                    const uint32_t bx = ux >> 1;
                    const uint32_t b = tex_row[((bx >> 4) << 7) + (bx & 15u)];
                    const uint32_t idx = (ux & 1u) ? (b >> 4) : (b & 0xFu);
                    if (pass_lut[idx]) fb16[x] = packed_clut[idx];
                }
            } else {
                for (int32_t x = x0; x < x1; ++x) {
                    int32_t tx = u_fp >> 16;
                    u_fp += du_fp;
                    if (clamp_u) { if (tx < 0) tx = 0; else if (tx > tw_max) tx = tw_max; }
                    else { tx &= tw_max; }
                    const uint32_t ux = static_cast<uint32_t>(tx);
                    const uint32_t bx = ux >> 1;
                    const uint32_t b = tex_row[((bx >> 4) << 7) + (bx & 15u)];
                    const uint32_t idx = (ux & 1u) ? (b >> 4) : (b & 0xFu);
                    if (!pass_lut[idx]) continue;
                    blend_write_pixel(fb_row, x, eff_clut[idx], packed_clut[idx]);
                }
            }
        } else if (tex_fmt == 5u && swizzled) {
            if (fast_opaque_16) {
                auto* fb16 = reinterpret_cast<uint16_t*>(fb_row);
                for (int32_t x = x0; x < x1; ++x) {
                    int32_t tx = u_fp >> 16;
                    u_fp += du_fp;
                    if (clamp_u) { if (tx < 0) tx = 0; else if (tx > tw_max) tx = tw_max; }
                    else { tx &= tw_max; }
                    const uint32_t ux = static_cast<uint32_t>(tx);
                    const uint32_t idx = tex_row[((ux >> 4) << 7) + (ux & 15u)];
                    if (pass_lut[idx]) fb16[x] = packed_clut[idx];
                }
            } else {
                for (int32_t x = x0; x < x1; ++x) {
                    int32_t tx = u_fp >> 16;
                    u_fp += du_fp;
                    if (clamp_u) { if (tx < 0) tx = 0; else if (tx > tw_max) tx = tw_max; }
                    else { tx &= tw_max; }
                    const uint32_t ux = static_cast<uint32_t>(tx);
                    const uint32_t idx = tex_row[((ux >> 4) << 7) + (ux & 15u)];
                    if (!pass_lut[idx]) continue;
                    blend_write_pixel(fb_row, x, eff_clut[idx], packed_clut[idx]);
                }
            }
        } else if (tex_fmt == 4u) {
            for (int32_t x = x0; x < x1; ++x) {
                int32_t tx = u_fp >> 16;
                u_fp += du_fp;
                if (clamp_u) {
                    if (tx < 0) tx = 0;
                    else if (tx > tw_max) tx = tw_max;
                } else {
                    tx &= tw_max;
                }
                const uint32_t ux = static_cast<uint32_t>(tx);
                const uint32_t b = tex_row[ux >> 1];
                const uint32_t idx = (ux & 1u) ? (b >> 4) : (b & 0xFu);
                if (!pass_lut[idx]) continue;
                blend_write_pixel(fb_row, x, eff_clut[idx], packed_clut[idx]);
            }
        } else {
            for (int32_t x = x0; x < x1; ++x) {
                int32_t tx = u_fp >> 16;
                u_fp += du_fp;
                if (clamp_u) {
                    if (tx < 0) tx = 0;
                    else if (tx > tw_max) tx = tw_max;
                } else {
                    tx &= tw_max;
                }
                const uint32_t idx = tex_row[static_cast<uint32_t>(tx)];
                if (!pass_lut[idx]) continue;
                blend_write_pixel(fb_row, x, eff_clut[idx], packed_clut[idx]);
            }
        }
    }
    primitives_drawn_ += 2u;
    return true;
}

void PspGe::rasterize_line(core::PspMemory& mem,
                           uint8_t* vram,
                           const uint8_t* tex_ptr,
                           uint32_t tex_limit,
                           const ScreenVertex& v0,
                           const ScreenVertex& v1) noexcept {
    const float dx = v1.x - v0.x;
    const float dy = v1.y - v0.y;
    const int32_t steps = std::max(1, static_cast<int32_t>(core::fmath::ceil_f(std::max(core::fmath::fabs_f(dx), core::fmath::fabs_f(dy)))));
    const float inv_steps = 1.0f / static_cast<float>(steps);
    const bool use_tex = texture_enable_ && ((clear_mode_ & 1u) == 0u);

    for (int32_t i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) * inv_steps;
        const int32_t x = static_cast<int32_t>(core::fmath::floor_f(v0.x + dx * t));
        const int32_t y = static_cast<int32_t>(core::fmath::floor_f(v0.y + dy * t));
        const uint16_t z16 = static_cast<uint16_t>(std::clamp(v0.z + (v1.z - v0.z) * t, 0.0f, 65535.0f));
        const uint32_t cr = clamp_u8(static_cast<int32_t>(v0.r + (v1.r - v0.r) * t + 0.5f));
        const uint32_t cg = clamp_u8(static_cast<int32_t>(v0.g + (v1.g - v0.g) * t + 0.5f));
        const uint32_t cb = clamp_u8(static_cast<int32_t>(v0.b + (v1.b - v0.b) * t + 0.5f));
        const uint32_t ca = clamp_u8(static_cast<int32_t>(v0.a + (v1.a - v0.a) * t + 0.5f));
        uint32_t frag = (ca << 24) | (cb << 16) | (cg << 8) | cr;
        if (use_tex) {
            const float u_tex = v0.u + (v1.u - v0.u) * t;
            const float v_tex = v0.v + (v1.v - v0.v) * t;
            frag = combine_tex_func(sample_texture(mem, tex_ptr, tex_limit, u_tex, v_tex),
                                    frag, tex_func_, tex_env_color_);
        }
        write_fragment(mem, vram, x, y, z16, frag);
    }
    ++primitives_drawn_;
}

void PspGe::draw_primitive(core::PspMemory& mem, uint32_t prim_type, uint32_t count) noexcept {
    const VertexLayout& l = vlayout_;
    if (l.stride == 0u || count == 0u) {
        return;
    }

    if (clut_dirty_ && texture_enable_) {
        decode_clut_cache();
    }

    uint8_t* vram = mem.translate(core::psp_mem::kVramBase, core::psp_mem::kVramSize);

    // Resolve contiguous texture pointer once per primitive when texture mapping is active.
    const uint8_t* tex_ptr = nullptr;
    uint32_t tex_limit = 0u;
    if (texture_enable_ && (clear_mode_ & 1u) == 0u && tex_addr_[0] != 0u) {
        const uint32_t tw = tex_w_[0];
        const uint32_t th = tex_h_[0];
        const uint32_t bufw = (tex_bufw_[0] != 0u) ? tex_bufw_[0] : tw;
        if (tex_format_ >= 8u && tex_format_ <= 10u) {
            const uint32_t bsz = (tex_format_ == 8u) ? 8u : 16u;
            tex_limit = std::max(1u, (bufw + 3u) >> 2) * std::max(1u, (th + 3u) >> 2) * bsz;
        } else {
            static constexpr uint32_t kBppBits[8] = {16u, 16u, 16u, 32u, 4u, 8u, 16u, 32u};
            const uint32_t row_bytes = std::max(1u, (bufw * kBppBits[tex_format_ & 7u]) >> 3);
            if ((tex_mode_ & 1u) != 0u) {
                const uint32_t tiles_y = std::max(1u, (th + 7u) >> 3);
                const uint32_t tiles_x = std::max(1u, row_bytes >> 4);
                tex_limit = tiles_y * tiles_x * 128u;
            } else {
                tex_limit = th * row_bytes;
            }
        }
        if (tex_limit > 0u) {
            tex_ptr = mem.translate(tex_addr_[0], tex_limit);
        }
    }

    auto fetch_vaddr = [&](uint32_t i) noexcept -> uint32_t {
        if (l.idx_fmt == 1u) {
            return vaddr_ + static_cast<uint32_t>(mem.read8(iaddr_ + i)) * l.stride;
        }
        if (l.idx_fmt == 2u) {
            return vaddr_ + static_cast<uint32_t>(mem.read16(iaddr_ + i * 2u)) * l.stride;
        }
        return vaddr_ + i * l.stride;
    };

    if (l.through_2d) {
        switch (prim_type) {
            case 0u: {  // POINTS
                const bool use_tex = texture_enable_ && ((clear_mode_ & 1u) == 0u);
                for (uint32_t i = 0u; i < count; ++i) {
                    ScreenVertex v{};
                    decode_vertex_2d(mem, fetch_vaddr(i), v);
                    uint32_t frag = (clamp_u8(static_cast<int32_t>(v.a + 0.5f)) << 24) |
                                    (clamp_u8(static_cast<int32_t>(v.b + 0.5f)) << 16) |
                                    (clamp_u8(static_cast<int32_t>(v.g + 0.5f)) << 8) |
                                    clamp_u8(static_cast<int32_t>(v.r + 0.5f));
                    if (use_tex) {
                        frag = combine_tex_func(sample_texture(mem, tex_ptr, tex_limit, v.u, v.v),
                                                frag, tex_func_, tex_env_color_);
                    }
                    write_fragment(mem, vram, static_cast<int32_t>(core::fmath::floor_f(v.x)),
                                   static_cast<int32_t>(core::fmath::floor_f(v.y)),
                                   static_cast<uint16_t>(std::clamp(v.z, 0.0f, 65535.0f)), frag);
                }
                ++primitives_drawn_;
                break;
            }
            case 1u: {  // LINES
                for (uint32_t i = 0u; i + 1u < count; i += 2u) {
                    ScreenVertex v0{}, v1{};
                    decode_vertex_2d(mem, fetch_vaddr(i), v0);
                    decode_vertex_2d(mem, fetch_vaddr(i + 1u), v1);
                    rasterize_line(mem, vram, tex_ptr, tex_limit, v0, v1);
                }
                break;
            }
            case 2u: {  // LINE_STRIP
                if (count >= 2u) {
                    ScreenVertex prev{};
                    decode_vertex_2d(mem, fetch_vaddr(0u), prev);
                    for (uint32_t i = 1u; i < count; ++i) {
                        ScreenVertex cur{};
                        decode_vertex_2d(mem, fetch_vaddr(i), cur);
                        rasterize_line(mem, vram, tex_ptr, tex_limit, prev, cur);
                        prev = cur;
                    }
                }
                break;
            }
            case 3u: {  // TRIANGLES
                for (uint32_t i = 0u; i + 2u < count; ) {
                    if (is_hd_target() && i + 5u < count) {
                        ScreenVertex q[6]{};
                        for (uint32_t k = 0u; k < 6u; ++k) {
                            decode_vertex_2d(mem, fetch_vaddr(i + k), q[k]);
                        }
                        // Detect common 2-triangle 2D UI/font quad patterns:
                        // (0,1,2)+(2,1,3), (0,1,2)+(0,2,3), or (0,1,2)+(3,2,1) sharing diagonal vertices.
                        auto same_vtx = [](const ScreenVertex& a, const ScreenVertex& b) noexcept {
                            return a.x == b.x && a.y == b.y && a.u == b.u && a.v == b.v;
                        };
                        bool quad_ok = false;
                        if (same_vtx(q[0], q[3]) && same_vtx(q[2], q[4])) {
                            quad_ok = try_enqueue_hd_2d_quad(mem, tex_ptr, tex_limit, q[0], q[1], q[2], q[5]);
                        } else if (same_vtx(q[2], q[3]) && same_vtx(q[1], q[4])) {
                            quad_ok = try_enqueue_hd_2d_quad(mem, tex_ptr, tex_limit, q[0], q[1], q[5], q[2]);
                        } else if (same_vtx(q[1], q[3]) && same_vtx(q[2], q[4])) {
                            quad_ok = try_enqueue_hd_2d_quad(mem, tex_ptr, tex_limit, q[0], q[1], q[5], q[2]);
                        }
                        if (quad_ok) {
                            i += 6u;
                            continue;
                        }
                    }
                    ScreenVertex v0{}, v1{}, v2{};
                    decode_vertex_2d(mem, fetch_vaddr(i), v0);
                    decode_vertex_2d(mem, fetch_vaddr(i + 1u), v1);
                    decode_vertex_2d(mem, fetch_vaddr(i + 2u), v2);
                    rasterize_triangle(mem, vram, tex_ptr, tex_limit, v0, v1, v2, false, true);
                    i += 3u;
                }
                break;
            }
            case 4u: {  // TRIANGLE_STRIP
                if (count == 4u) {
                    ScreenVertex v0{}, v1{}, v2{}, v3{};
                    decode_vertex_2d(mem, fetch_vaddr(0u), v0);
                    decode_vertex_2d(mem, fetch_vaddr(1u), v1);
                    decode_vertex_2d(mem, fetch_vaddr(2u), v2);
                    decode_vertex_2d(mem, fetch_vaddr(3u), v3);
                    const bool handled = is_hd_target()
                        ? try_enqueue_hd_2d_quad(mem, tex_ptr, tex_limit, v0, v1, v3, v2)
                        : try_rasterize_2d_quad_fast(vram, tex_ptr, tex_limit, v0, v1, v3, v2);
                    if (!handled) {
                        rasterize_triangle(mem, vram, tex_ptr, tex_limit, v0, v1, v2, false, true);
                        rasterize_triangle(mem, vram, tex_ptr, tex_limit, v1, v2, v3, false, true);
                    }
                } else if (count >= 3u) {
                    ScreenVertex v0{}, v1{};
                    decode_vertex_2d(mem, fetch_vaddr(0u), v0);
                    decode_vertex_2d(mem, fetch_vaddr(1u), v1);
                    for (uint32_t i = 2u; i < count; ++i) {
                        ScreenVertex v2{};
                        decode_vertex_2d(mem, fetch_vaddr(i), v2);
                        rasterize_triangle(mem, vram, tex_ptr, tex_limit, v0, v1, v2, false, true);
                        v0 = v1;
                        v1 = v2;
                    }
                }
                break;
            }
            case 5u: {  // TRIANGLE_FAN
                if (count == 4u) {
                    ScreenVertex v0{}, v1{}, v2{}, v3{};
                    decode_vertex_2d(mem, fetch_vaddr(0u), v0);
                    decode_vertex_2d(mem, fetch_vaddr(1u), v1);
                    decode_vertex_2d(mem, fetch_vaddr(2u), v2);
                    decode_vertex_2d(mem, fetch_vaddr(3u), v3);
                    const bool handled = is_hd_target()
                        ? try_enqueue_hd_2d_quad(mem, tex_ptr, tex_limit, v0, v1, v2, v3)
                        : try_rasterize_2d_quad_fast(vram, tex_ptr, tex_limit, v0, v1, v2, v3);
                    if (!handled) {
                        rasterize_triangle(mem, vram, tex_ptr, tex_limit, v0, v1, v2, false, true);
                        rasterize_triangle(mem, vram, tex_ptr, tex_limit, v0, v2, v3, false, true);
                    }
                } else if (count >= 3u) {
                    ScreenVertex v0{}, v1{};
                    decode_vertex_2d(mem, fetch_vaddr(0u), v0);
                    decode_vertex_2d(mem, fetch_vaddr(1u), v1);
                    for (uint32_t i = 2u; i < count; ++i) {
                        ScreenVertex v2{};
                        decode_vertex_2d(mem, fetch_vaddr(i), v2);
                        rasterize_triangle(mem, vram, tex_ptr, tex_limit, v0, v1, v2, false, true);
                        v1 = v2;
                    }
                }
                break;
            }
            case 6u: {  // SPRITES
                for (uint32_t i = 0u; i + 1u < count; i += 2u) {
                    ScreenVertex v0{}, v1{};
                    decode_vertex_2d(mem, fetch_vaddr(i), v0);
                    decode_vertex_2d(mem, fetch_vaddr(i + 1u), v1);
                    rasterize_sprite(mem, vram, tex_ptr, tex_limit, v0, v1);
                }
                break;
            }
            default:
                break;
        }
    } else {
        // 3D Transform Pipeline
        switch (prim_type) {
            case 0u: {  // POINTS
                const bool use_tex = texture_enable_ && ((clear_mode_ & 1u) == 0u);
                for (uint32_t i = 0u; i < count; ++i) {
                    ClipVertex c{};
                    decode_vertex_3d(mem, fetch_vaddr(i), c);
                    if (c.cw <= 1e-4f || c.cz + c.cw < 0.0f) continue;
                    const ScreenVertex v = project_clip_vertex(c);
                    uint32_t frag = (clamp_u8(static_cast<int32_t>(v.a + 0.5f)) << 24) |
                                    (clamp_u8(static_cast<int32_t>(v.b + 0.5f)) << 16) |
                                    (clamp_u8(static_cast<int32_t>(v.g + 0.5f)) << 8) |
                                    clamp_u8(static_cast<int32_t>(v.r + 0.5f));
                    if (use_tex) {
                        frag = combine_tex_func(sample_texture(mem, tex_ptr, tex_limit, v.u, v.v),
                                                frag, tex_func_, tex_env_color_);
                    }
                    write_fragment(mem, vram, static_cast<int32_t>(core::fmath::floor_f(v.x)),
                                   static_cast<int32_t>(core::fmath::floor_f(v.y)),
                                   static_cast<uint16_t>(std::clamp(v.z, 0.0f, 65535.0f)), frag);
                }
                ++primitives_drawn_;
                break;
            }
            case 1u: {  // LINES
                for (uint32_t i = 0u; i + 1u < count; i += 2u) {
                    ClipVertex c0{}, c1{};
                    decode_vertex_3d(mem, fetch_vaddr(i), c0);
                    decode_vertex_3d(mem, fetch_vaddr(i + 1u), c1);
                    if (c0.cw <= 1e-4f || c1.cw <= 1e-4f) continue;
                    rasterize_line(mem, vram, tex_ptr, tex_limit,
                                   project_clip_vertex(c0), project_clip_vertex(c1));
                }
                break;
            }
            case 2u: {  // LINE_STRIP
                if (count >= 2u) {
                    ClipVertex c0{};
                    decode_vertex_3d(mem, fetch_vaddr(0u), c0);
                    for (uint32_t i = 1u; i < count; ++i) {
                        ClipVertex c1{};
                        decode_vertex_3d(mem, fetch_vaddr(i), c1);
                        if (c0.cw > 1e-4f && c1.cw > 1e-4f) {
                            rasterize_line(mem, vram, tex_ptr, tex_limit,
                                           project_clip_vertex(c0), project_clip_vertex(c1));
                        }
                        c0 = c1;
                    }
                }
                break;
            }
            case 3u: {  // TRIANGLES
                for (uint32_t i = 0u; i + 2u < count; i += 3u) {
                    ClipVertex c0{}, c1{}, c2{};
                    decode_vertex_3d(mem, fetch_vaddr(i), c0);
                    decode_vertex_3d(mem, fetch_vaddr(i + 1u), c1);
                    decode_vertex_3d(mem, fetch_vaddr(i + 2u), c2);
                    submit_3d_triangle(mem, vram, tex_ptr, tex_limit, c0, c1, c2, false);
                }
                break;
            }
            case 4u: {  // TRIANGLE_STRIP
                if (count >= 3u) {
                    ClipVertex c0{}, c1{};
                    decode_vertex_3d(mem, fetch_vaddr(0u), c0);
                    decode_vertex_3d(mem, fetch_vaddr(1u), c1);
                    for (uint32_t i = 2u; i < count; ++i) {
                        ClipVertex c2{};
                        decode_vertex_3d(mem, fetch_vaddr(i), c2);
                        submit_3d_triangle(mem, vram, tex_ptr, tex_limit, c0, c1, c2, (i & 1u) != 0u);
                        c0 = c1;
                        c1 = c2;
                    }
                }
                break;
            }
            case 5u: {  // TRIANGLE_FAN
                if (count >= 3u) {
                    ClipVertex c0{}, c1{};
                    decode_vertex_3d(mem, fetch_vaddr(0u), c0);
                    decode_vertex_3d(mem, fetch_vaddr(1u), c1);
                    for (uint32_t i = 2u; i < count; ++i) {
                        ClipVertex c2{};
                        decode_vertex_3d(mem, fetch_vaddr(i), c2);
                        submit_3d_triangle(mem, vram, tex_ptr, tex_limit, c0, c1, c2, false);
                        c1 = c2;
                    }
                }
                break;
            }
            case 6u: {  // SPRITES in 3D mode (transformed billboard rects)
                for (uint32_t i = 0u; i + 1u < count; i += 2u) {
                    ClipVertex c0{}, c1{};
                    decode_vertex_3d(mem, fetch_vaddr(i), c0);
                    decode_vertex_3d(mem, fetch_vaddr(i + 1u), c1);
                    if (c0.cw <= 1e-4f || c1.cw <= 1e-4f) continue;
                    rasterize_sprite(mem, vram, tex_ptr, tex_limit,
                                     project_clip_vertex(c0), project_clip_vertex(c1));
                }
                break;
            }
            default:
                break;
        }
    }

    if (l.idx_fmt == 0u) {
        vaddr_ += count * l.stride;
    } else if (l.idx_fmt == 1u) {
        iaddr_ += count;
    } else if (l.idx_fmt == 2u) {
        iaddr_ += count * 2u;
    }
}

void PspGe::handle_command(core::PspMemory& mem, uint8_t cmd, uint32_t arg, uint32_t& pc, bool& done) noexcept {
    switch (cmd) {
        case 0x00u:  // NOP
            break;
        case 0x01u:  // VADDR
            vaddr_ = (base_addr_ | arg) + offset_addr_;
            break;
        case 0x02u:  // IADDR
            iaddr_ = (base_addr_ | arg) + offset_addr_;
            break;
        case 0x04u:  // PRIM
            draw_primitive(mem, (arg >> 16) & 7u, arg & 0xFFFFu);
            break;
        case 0x08u:  // JUMP
            pc = ((base_addr_ | arg) + offset_addr_) & ~3u;
            return;
        case 0x09u:  // BJUMP (conditional on last BBOX)
            if (!bbox_result_) {
                pc = ((base_addr_ | arg) + offset_addr_) & ~3u;
                return;
            }
            break;
        case 0x0Au:  // CALL
            if (call_depth_ < 8u) {
                call_stack_pc_[call_depth_] = pc;
                call_stack_base_[call_depth_] = base_addr_;
                ++call_depth_;
                pc = ((base_addr_ | arg) + offset_addr_) & ~3u;
                return;
            }
            break;
        case 0x0Bu:  // RET
            if (call_depth_ > 0u) {
                --call_depth_;
                pc = call_stack_pc_[call_depth_];
                base_addr_ = call_stack_base_[call_depth_];
            }
            break;
        case 0x0Cu:  // END
            done = true;
            break;
        case 0x0Eu:  // SIGNAL
            if (signal_count_ < 8u) {
                signal_args_[signal_count_++] = arg & 0xFFFFu;
            }
            break;
        case 0x0Fu:  // FINISH
            saw_finish_ = true;
            last_finish_arg_ = arg & 0xFFFFu;
            break;
        case 0x10u:  // BASE
            base_addr_ = (arg & 0x00FF0000u) << 8;
            break;
        case 0x12u:  // VTYPE
            vtype_ = arg;
            vlayout_ = compute_vertex_layout(arg);
            break;
        case 0x13u:  // OFFSET_ADDR
            offset_addr_ = arg << 8;
            break;
        case 0x14u:  // ORIGIN_ADDR
            offset_addr_ = pc - 4u;
            break;
        case 0x15u:  // REGION1
            region_x1_ = static_cast<int32_t>(arg & 0x3FFu);
            region_y1_ = static_cast<int32_t>((arg >> 10) & 0x3FFu);
            break;
        case 0x16u:  // REGION2
            region_x2_ = static_cast<int32_t>(arg & 0x3FFu);
            region_y2_ = static_cast<int32_t>((arg >> 10) & 0x3FFu);
            break;

        // Enables (0x17..0x28)
        case 0x17u: lighting_enable_ = (arg & 1u) != 0u; break;
        case 0x18u: light_enable_[0] = (arg & 1u) != 0u; break;
        case 0x19u: light_enable_[1] = (arg & 1u) != 0u; break;
        case 0x1Au: light_enable_[2] = (arg & 1u) != 0u; break;
        case 0x1Bu: light_enable_[3] = (arg & 1u) != 0u; break;
        case 0x1Cu: clip_enable_ = (arg & 1u) != 0u; break;
        case 0x1Du: cull_enable_ = (arg & 1u) != 0u; break;
        case 0x1Eu: texture_enable_ = (arg & 1u) != 0u; break;
        case 0x1Fu: fog_enable_ = (arg & 1u) != 0u; break;
        case 0x20u: dither_enable_ = (arg & 1u) != 0u; break;
        case 0x21u: alpha_blend_enable_ = (arg & 1u) != 0u; break;
        case 0x22u: alpha_test_enable_ = (arg & 1u) != 0u; break;
        case 0x23u: ztest_enable_ = (arg & 1u) != 0u; break;
        case 0x24u: stencil_test_enable_ = (arg & 1u) != 0u; break;
        case 0x27u: color_test_enable_ = (arg & 1u) != 0u; break;
        case 0x28u: logic_op_enable_ = (arg & 1u) != 0u; break;

        // Bone / World / View / Projection / Texture Matrices
        case 0x2Au:
            bone_idx_ = arg & 0x7Fu;
            break;
        case 0x2Bu:
            if (bone_idx_ < 96u) {
                bone_mtx_[bone_idx_ / 12u][bone_idx_ % 12u] = ge_float24(arg);
                ++bone_idx_;
            }
            break;
        case 0x2Cu: case 0x2Du: case 0x2Eu: case 0x2Fu:
        case 0x30u: case 0x31u: case 0x32u: case 0x33u:
            morph_weights_[cmd - 0x2Cu] = ge_float24(arg);
            break;
        case 0x3Au:
            world_idx_ = arg & 0xFu;
            break;
        case 0x3Bu:
            if (world_idx_ < 12u) {
                world_mtx_[world_idx_++] = ge_float24(arg);
            }
            break;
        case 0x3Cu:
            view_idx_ = arg & 0xFu;
            break;
        case 0x3Du:
            if (view_idx_ < 12u) {
                view_mtx_[view_idx_++] = ge_float24(arg);
            }
            break;
        case 0x3Eu:
            proj_idx_ = arg & 0xFu;
            break;
        case 0x3Fu:
            if (proj_idx_ < 16u) {
                proj_mtx_[proj_idx_++] = ge_float24(arg);
            }
            break;
        case 0x40u:
            tgen_idx_ = arg & 0xFu;
            break;
        case 0x41u:
            if (tgen_idx_ < 12u) {
                tgen_mtx_[tgen_idx_++] = ge_float24(arg);
            }
            break;

        // Viewport, TexScale/Offset, Screen Offset
        case 0x42u: vp_xscale_ = ge_float24(arg); break;
        case 0x43u: vp_yscale_ = ge_float24(arg); break;
        case 0x44u: vp_zscale_ = ge_float24(arg); break;
        case 0x45u: vp_xcenter_ = ge_float24(arg); break;
        case 0x46u: vp_ycenter_ = ge_float24(arg); break;
        case 0x47u: vp_zcenter_ = ge_float24(arg); break;
        case 0x48u: tex_scale_u_ = ge_float24(arg); break;
        case 0x49u: tex_scale_v_ = ge_float24(arg); break;
        case 0x4Au: tex_offset_u_ = ge_float24(arg); break;
        case 0x4Bu: tex_offset_v_ = ge_float24(arg); break;
        case 0x4Cu: offset_x_ = static_cast<float>(arg & 0xFFFFu) * (1.0f / 16.0f); break;
        case 0x4Du: offset_y_ = static_cast<float>(arg & 0xFFFFu) * (1.0f / 16.0f); break;

        // Shading, Materials & Lights
        case 0x50u: shade_mode_ = arg & 1u; break;
        case 0x53u: material_update_ = arg & 7u; break;
        case 0x54u: material_emissive_ = arg & 0x00FFFFFFu; break;
        case 0x55u: material_ambient_ = (material_ambient_ & 0xFF000000u) | (arg & 0x00FFFFFFu); break;
        case 0x56u: material_diffuse_ = arg & 0x00FFFFFFu; break;
        case 0x57u: material_specular_ = arg & 0x00FFFFFFu; break;
        case 0x58u: material_ambient_ = (material_ambient_ & 0x00FFFFFFu) | ((arg & 0xFFu) << 24); break;
        case 0x5Cu: ambient_color_ = (ambient_color_ & 0xFF000000u) | (arg & 0x00FFFFFFu); break;
        case 0x5Du: ambient_color_ = (ambient_color_ & 0x00FFFFFFu) | ((arg & 0xFFu) << 24); break;
        case 0x5Fu: case 0x60u: case 0x61u: case 0x62u:
            light_type_[cmd - 0x5Fu] = arg;
            break;
        case 0x63u: case 0x64u: case 0x65u:
        case 0x66u: case 0x67u: case 0x68u:
        case 0x69u: case 0x6Au: case 0x6Bu:
        case 0x6Cu: case 0x6Du: case 0x6Eu: {
            const uint32_t off = static_cast<uint32_t>(cmd - 0x63u);
            light_pos_[off / 3u][off % 3u] = ge_float24(arg);
            break;
        }
        case 0x8Fu: case 0x92u: case 0x95u: case 0x98u:
            light_ambient_[(cmd - 0x8Fu) / 3u] = arg & 0x00FFFFFFu;
            break;
        case 0x90u: case 0x93u: case 0x96u: case 0x99u:
            light_diffuse_[(cmd - 0x90u) / 3u] = arg & 0x00FFFFFFu;
            break;
        case 0x9Bu:  // FRONTFACE / CULL
            front_face_ = arg & 1u;
            break;

        // Framebuffer & Z-buffer pointers/strides
        case 0x9Cu:  // FRAMEBUF_PTR
            fb_ptr_ = (fb_ptr_ & 0xFF000000u) | (arg & 0x00FFFFFFu);
            break;
        case 0x9Du:  // FRAMEBUF_WIDTH
            fb_stride_ = arg & 0xFFFFu;
            fb_ptr_ = core::psp_mem::kVramBase |
                      (((fb_ptr_ & 0x00FFFFFFu) | ((arg & 0x00FF0000u) << 8)) & 0x001FFFFFu);
            break;
        case 0x9Eu:  // ZBUF_PTR
            zb_ptr_ = (zb_ptr_ & 0xFF000000u) | (arg & 0x00FFFFFFu);
            break;
        case 0x9Fu:  // ZBUF_WIDTH
            zb_stride_ = arg & 0xFFFFu;
            zb_ptr_ = core::psp_mem::kVramBase |
                      (((zb_ptr_ & 0x00FFFFFFu) | ((arg & 0x00FF0000u) << 8)) & 0x001FFFFFu);
            break;

        // Texture addresses, strides, sizes, and CLUT
        case 0xA0u: case 0xA1u: case 0xA2u: case 0xA3u:
        case 0xA4u: case 0xA5u: case 0xA6u: case 0xA7u: {
            const uint32_t lv = static_cast<uint32_t>(cmd - 0xA0u);
            tex_addr_[lv] = (tex_addr_[lv] & 0xFF000000u) | (arg & 0x00FFFFFFu);
            break;
        }
        case 0xA8u: case 0xA9u: case 0xAAu: case 0xABu:
        case 0xACu: case 0xADu: case 0xAEu: case 0xAFu: {
            const uint32_t lv = static_cast<uint32_t>(cmd - 0xA8u);
            tex_bufw_[lv] = arg & 0xFFFFu;
            tex_addr_[lv] = (tex_addr_[lv] & 0x00FFFFFFu) | ((arg & 0x00FF0000u) << 8);
            break;
        }
        case 0xB0u:  // CLUTADDR
            clut_addr_ = (clut_addr_ & 0xFF000000u) | (arg & 0x00FFFFFFu);
            break;
        case 0xB1u:  // CLUTADDRUPPER
            clut_addr_ = (clut_addr_ & 0x00FFFFFFu) | ((arg & 0x00FF0000u) << 8);
            break;
        case 0xB2u:  // TRANSFERSRC
            trx_src_ = (trx_src_ & 0xFF000000u) | (arg & 0x00FFFFFFu);
            break;
        case 0xB3u:  // TRANSFERSRCW
            trx_src_w_ = arg & 0xFFFFu;
            trx_src_ = (trx_src_ & 0x00FFFFFFu) | ((arg & 0x00FF0000u) << 8);
            break;
        case 0xB4u:  // TRANSFERDST
            trx_dst_ = (trx_dst_ & 0xFF000000u) | (arg & 0x00FFFFFFu);
            break;
        case 0xB5u:  // TRANSFERDSTW
            trx_dst_w_ = arg & 0xFFFFu;
            trx_dst_ = (trx_dst_ & 0x00FFFFFFu) | ((arg & 0x00FF0000u) << 8);
            break;
        case 0xB8u: case 0xB9u: case 0xBAu: case 0xBBu:
        case 0xBCu: case 0xBDu: case 0xBEu: case 0xBFu: {
            const uint32_t lv = static_cast<uint32_t>(cmd - 0xB8u);
            const uint32_t ew = std::min(9u, arg & 0xFu);
            const uint32_t eh = std::min(9u, (arg >> 8) & 0xFu);
            tex_w_[lv] = 1u << ew;
            tex_h_[lv] = 1u << eh;
            break;
        }
        case 0xC0u: tex_map_mode_ = arg; break;
        case 0xC2u: tex_mode_ = arg; break;
        case 0xC3u: tex_format_ = arg & 0xFu; break;
        case 0xC4u: {  // LOADCLUT (arg & 0x3F blocks of 32 bytes each)
            const uint32_t bytes = std::min((arg & 0x3Fu) * 32u, 1024u);
            if (bytes > 0u) {
                const uint8_t* src = mem.translate(clut_addr_, bytes);
                if (src) {
                    if (bytes != clut_loaded_bytes_ || std::memcmp(clut_ram_, src, bytes) != 0) {
                        std::memcpy(clut_ram_, src, bytes);
                        clut_loaded_bytes_ = bytes;
                        clut_dirty_ = true;
                    }
                } else {
                    for (uint32_t i = 0u; i < bytes; ++i) {
                        clut_ram_[i] = mem.read8(clut_addr_ + i);
                    }
                    clut_loaded_bytes_ = bytes;
                    clut_dirty_ = true;
                }
            }
            break;
        }
        case 0xC5u:  // CLUTFORMAT
            if (clut_format_ != arg) {
                const bool fmt_changed = (clut_format_ & 3u) != (arg & 3u);
                clut_format_ = arg;
                if (fmt_changed) {
                    clut_loaded_bytes_ = 1024u;
                    clut_dirty_ = true;
                }
            }
            break;
        case 0xC6u: tex_filter_ = arg; break;
        case 0xC7u: tex_wrap_ = arg; break;
        case 0xC9u: tex_func_ = arg; break;
        case 0xCAu: tex_env_color_ = arg & 0x00FFFFFFu; break;
        case 0xCBu:  // TEXFLUSH
        case 0xCCu:  // TEXSYNC
            break;

        // Pixel format, Clear, Scissor, Depth, Tests, Blending, Transfer Kick
        case 0xD2u: pixel_mode_ = arg & 3u; break;
        case 0xD3u: clear_mode_ = arg; break;
        case 0xD4u:
            scissor_x1_ = static_cast<int32_t>(arg & 0x3FFu);
            scissor_y1_ = static_cast<int32_t>((arg >> 10) & 0x3FFu);
            break;
        case 0xD5u:
            scissor_x2_ = static_cast<int32_t>(arg & 0x3FFu);
            scissor_y2_ = static_cast<int32_t>((arg >> 10) & 0x3FFu);
            break;
        case 0xD6u: minz_ = static_cast<uint16_t>(arg & 0xFFFFu); break;
        case 0xD7u: maxz_ = static_cast<uint16_t>(arg & 0xFFFFu); break;
        case 0xD8u: color_test_func_ = arg & 3u; break;
        case 0xD9u: color_ref_ = arg & 0x00FFFFFFu; break;
        case 0xDAu: color_mask_ = arg & 0x00FFFFFFu; break;
        case 0xDBu:
            alpha_test_func_ = arg & 7u;
            alpha_test_ref_ = (arg >> 8) & 0xFFu;
            alpha_test_mask_ = (arg >> 16) & 0xFFu;
            break;
        case 0xDCu:  // STST (Stencil Test: func, ref, mask)
            stencil_func_ = arg & 7u;
            stencil_ref_ = (arg >> 8) & 0xFFu;
            stencil_mask_ = (arg >> 16) & 0xFFu;
            break;
        case 0xDDu:  // SOP (Stencil Op: sfail, zfail, zpass)
            stencil_sfail_ = arg & 7u;
            stencil_zfail_ = (arg >> 8) & 7u;
            stencil_zpass_ = (arg >> 16) & 7u;
            break;
        case 0xDEu: ztest_func_ = arg & 7u; break;
        case 0xDFu: alpha_blend_ = arg; break;
        case 0xE0u: blend_fix_a_ = arg & 0x00FFFFFFu; break;
        case 0xE1u: blend_fix_b_ = arg & 0x00FFFFFFu; break;
        case 0xE7u: zmask_ = (arg & 1u) != 0u; break;
        case 0xE8u: pmskc_ = arg & 0x00FFFFFFu; break;
        case 0xE9u: pmska_ = arg & 0xFFu; break;
        case 0xEAu: execute_trx_kick(mem, arg); break;
        case 0xEBu:
            trx_src_x_ = arg & 0x3FFu;
            trx_src_y_ = (arg >> 10) & 0x3FFu;
            break;
        case 0xECu:
            trx_dst_x_ = arg & 0x3FFu;
            trx_dst_y_ = (arg >> 10) & 0x3FFu;
            break;
        case 0xEEu:
            trx_w_ = (arg & 0x3FFu) + 1u;
            trx_h_ = ((arg >> 10) & 0x3FFu) + 1u;
            break;
        default:
            break;
    }
}

uint32_t PspGe::execute_list(core::PspMemory& mem,
                             uint32_t list_addr,
                             uint32_t stall_addr,
                             uint32_t* out_next_pc,
                             bool* out_ended) noexcept {
    constexpr uint32_t kMaxCommands = 131072u;
    uint32_t pc = list_addr & ~3u;
    uint32_t count = 0u;
    bool done = false;
    saw_finish_ = false;
    last_finish_arg_ = 0u;
    signal_count_ = 0u;

    const uint32_t stall_masked = stall_addr & 0x1FFFFFFCu;
    while (!done && count < kMaxCommands) {
        if (stall_addr != 0u && (pc & 0x1FFFFFFCu) == stall_masked) {
            break;
        }
        if (!mem.is_valid_range(pc, 4u)) {
            done = true;
            break;
        }
        const uint32_t word = mem.read32(pc);
        pc += 4u;
        const uint8_t cmd = static_cast<uint8_t>((word >> 24) & 0xFFu);
        const uint32_t arg = word & 0x00FFFFFFu;
        handle_command(mem, cmd, arg, pc, done);
        ++count;
    }
    // Only flush on list END when running on CPU; when stalled mid-list (sceGeListUpdateStallAddr,
    // which games like God of War invoke 200x/frame) or on the PS5 RDNA2 GPU backend, keep batching
    // primitives across the whole frame and flush in 1 single GPU dispatch at present / slot-switch / TRXKICK!
    if (done && hd_prim_count_ > 0u && hd_gpu_flush_fn_ == nullptr) {
        flush_hd_queue(mem, /*allow_async=*/true);
    }
    if (out_next_pc) *out_next_pc = pc;
    if (out_ended) *out_ended = done;
    ++lists_executed_;
    return count;
}

uint32_t PspGe::read_psp_pixel_rgba(const core::PspMemory& mem,
                                    uint32_t fb_addr,
                                    uint32_t stride,
                                    uint32_t pixel_format,
                                    uint32_t x,
                                    uint32_t y) noexcept {
    const uint32_t index = y * stride + x;
    switch (pixel_format & 3u) {
        case 0u:
            return rgb565_to_abgr8(mem.read16(fb_addr + index * 2u)) | 0xFF000000u;
        case 1u:
            return rgba5551_to_abgr8(mem.read16(fb_addr + index * 2u)) | 0xFF000000u;
        case 2u:
            return rgba4444_to_abgr8(mem.read16(fb_addr + index * 2u)) | 0xFF000000u;
        case 3u:
        default:
            return mem.read32(fb_addr + index * 4u) | 0xFF000000u;
    }
}

void PspGe::render_row_to_rgba480(const core::PspMemory& mem,
                                  uint32_t fb_addr,
                                  uint32_t stride,
                                  uint32_t pixel_format,
                                  uint32_t y,
                                  uint32_t* out_480) noexcept {
    if (!out_480 || fb_addr == 0u || stride == 0u || y >= kScreenHeight) {
        return;
    }
    const uint32_t fmt = pixel_format & 3u;
    const uint32_t bpp = (fmt == 3u) ? 4u : 2u;
    const uint32_t row_base = fb_addr + y * stride * bpp;
    const uint8_t* raw = mem.translate(row_base, kScreenWidth * bpp);
    if (!raw) {
        for (uint32_t x = 0u; x < kScreenWidth; ++x) {
            out_480[x] = read_psp_pixel_rgba(mem, fb_addr, stride, pixel_format, x, y);
        }
        return;
    }

    if (fmt == 3u) {
        for (uint32_t x = 0u; x < kScreenWidth; ++x) {
            uint32_t px = 0u;
            std::memcpy(&px, raw + x * 4u, 4u);
            out_480[x] = px | 0xFF000000u;
        }
    } else if (fmt == 0u) {
        for (uint32_t x = 0u; x < kScreenWidth; ++x) {
            uint16_t px = 0u;
            std::memcpy(&px, raw + x * 2u, 2u);
            out_480[x] = rgb565_to_abgr8(px) | 0xFF000000u;
        }
    } else if (fmt == 1u) {
        for (uint32_t x = 0u; x < kScreenWidth; ++x) {
            uint16_t px = 0u;
            std::memcpy(&px, raw + x * 2u, 2u);
            out_480[x] = rgba5551_to_abgr8(px) | 0xFF000000u;
        }
    } else {
        for (uint32_t x = 0u; x < kScreenWidth; ++x) {
            uint16_t px = 0u;
            std::memcpy(&px, raw + x * 2u, 2u);
            out_480[x] = rgba4444_to_abgr8(px) | 0xFF000000u;
        }
    }
}

void PspGe::render_to_rgba480x272(const core::PspMemory& mem,
                                  uint32_t fb_addr,
                                  uint32_t stride,
                                  uint32_t pixel_format,
                                  uint32_t* out_480x272) noexcept {
    if (!out_480x272 || fb_addr == 0u || stride == 0u) {
        return;
    }
    for (uint32_t y = 0u; y < kScreenHeight; ++y) {
        render_row_to_rgba480(mem, fb_addr, stride, pixel_format, y, out_480x272 + y * kScreenWidth);
    }
}

namespace {

[[nodiscard]] inline int32_t wrap_tex_coord(int32_t c, int32_t max_c, bool clamp_mode) noexcept {
    if (clamp_mode) {
        if (c < 0) return 0;
        if (c > max_c) return max_c;
        return c;
    }
    return c & max_c;
}

template <bool Swizzled, bool T4>
[[nodiscard]] inline uint32_t fetch_clut_row_px(const uint8_t* row_ptr,
                                                uint32_t ux,
                                                const uint32_t* clut,
                                                uint32_t c_shift,
                                                uint32_t c_mask,
                                                uint32_t c_start,
                                                uint32_t c_wrap) noexcept {
    const uint32_t bx = T4 ? (ux >> 1) : ux;
    const uint32_t raw_b = Swizzled ? row_ptr[((bx >> 4) << 7) + (bx & 15u)] : row_ptr[bx];
    const uint32_t idx = T4 ? ((ux & 1u) ? (raw_b >> 4) : (raw_b & 0xFu)) : raw_b;
    return clut[(((idx >> c_shift) & c_mask) + c_start) & c_wrap];
}

template <bool Swizzled, bool T4>
[[nodiscard]] inline uint32_t sample_hd_fast_clut_nearest(const PspGe::HdQueuedPrim& p,
                                                          const uint32_t* clut,
                                                          float u_tex,
                                                          float v_tex,
                                                          uint32_t row_bytes,
                                                          uint32_t tiles_per_row,
                                                          uint32_t c_shift,
                                                          uint32_t c_mask,
                                                          uint32_t c_start,
                                                          uint32_t c_wrap) noexcept {
    const int32_t tx = static_cast<int32_t>(u_tex * 256.0f) >> 8;
    const int32_t ty = static_cast<int32_t>(v_tex * 256.0f) >> 8;
    const uint32_t ux = static_cast<uint32_t>(wrap_tex_coord(tx, static_cast<int32_t>(p.tw) - 1, (p.flags2 & 0x08u) != 0u));
    const uint32_t uy = static_cast<uint32_t>(wrap_tex_coord(ty, static_cast<int32_t>(p.th) - 1, (p.flags2 & 0x10u) != 0u));
    const uint32_t row_off = Swizzled ? ((((uy >> 3) * tiles_per_row) << 7) + ((uy & 7u) << 4)) : (uy * row_bytes);
    return fetch_clut_row_px<Swizzled, T4>(p.tex_ptr + row_off, ux, clut, c_shift, c_mask, c_start, c_wrap);
}

template <bool Swizzled, bool T4>
[[nodiscard]] inline uint32_t sample_hd_fast_clut_bilerp(const PspGe::HdQueuedPrim& p,
                                                         const uint32_t* clut,
                                                         float u_tex,
                                                         float v_tex,
                                                         uint32_t row_bytes,
                                                         uint32_t tiles_per_row,
                                                         uint32_t c_shift,
                                                         uint32_t c_mask,
                                                         uint32_t c_start,
                                                         uint32_t c_wrap) noexcept {
    const int32_t u_fp = static_cast<int32_t>(u_tex * 256.0f - 128.0f);
    const int32_t v_fp = static_cast<int32_t>(v_tex * 256.0f - 128.0f);
    const int32_t tx0 = u_fp >> 8;
    const int32_t ty0 = v_fp >> 8;
    const uint32_t fx = static_cast<uint32_t>(u_fp & 0xFF);
    const uint32_t fy = static_cast<uint32_t>(v_fp & 0xFF);

    const int32_t tw_max = static_cast<int32_t>(p.tw) - 1;
    const int32_t th_max = static_cast<int32_t>(p.th) - 1;
    const bool clamp_u = (p.flags2 & 0x08u) != 0u;
    const bool clamp_v = (p.flags2 & 0x10u) != 0u;
    const uint32_t ux0 = static_cast<uint32_t>(wrap_tex_coord(tx0, tw_max, clamp_u));
    const uint32_t ux1 = static_cast<uint32_t>(wrap_tex_coord(tx0 + 1, tw_max, clamp_u));
    const uint32_t uy0 = static_cast<uint32_t>(wrap_tex_coord(ty0, th_max, clamp_v));
    const uint32_t uy1 = static_cast<uint32_t>(wrap_tex_coord(ty0 + 1, th_max, clamp_v));

    const uint8_t* const r0 = p.tex_ptr + (Swizzled ? ((((uy0 >> 3) * tiles_per_row) << 7) + ((uy0 & 7u) << 4)) : (uy0 * row_bytes));
    const uint8_t* const r1 = p.tex_ptr + (Swizzled ? ((((uy1 >> 3) * tiles_per_row) << 7) + ((uy1 & 7u) << 4)) : (uy1 * row_bytes));
    const uint32_t c00 = fetch_clut_row_px<Swizzled, T4>(r0, ux0, clut, c_shift, c_mask, c_start, c_wrap);
    const uint32_t c10 = fetch_clut_row_px<Swizzled, T4>(r0, ux1, clut, c_shift, c_mask, c_start, c_wrap);
    const uint32_t c01 = fetch_clut_row_px<Swizzled, T4>(r1, ux0, clut, c_shift, c_mask, c_start, c_wrap);
    const uint32_t c11 = fetch_clut_row_px<Swizzled, T4>(r1, ux1, clut, c_shift, c_mask, c_start, c_wrap);
    return bilerp_abgr8(c00, c10, c01, c11, fx, fy);
}

[[nodiscard]] inline uint32_t sample_hd_fast_clut_dispatch(const PspGe::HdQueuedPrim& p,
                                                           const uint32_t* clut,
                                                           float u_tex,
                                                           float v_tex,
                                                           uint32_t row_bytes,
                                                           uint32_t tiles_per_row,
                                                           uint32_t c_shift,
                                                           uint32_t c_mask,
                                                           uint32_t c_start,
                                                           uint32_t c_wrap) noexcept {
    const bool bilinear = (p.flags & 0x08u) != 0u;
    const bool swizzled = (p.flags2 & 0x04u) != 0u;
    const bool t4 = (p.tex_fmt == 4u);
    if (bilinear) {
        if (swizzled) {
            return t4 ? sample_hd_fast_clut_bilerp<true, true>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap)
                      : sample_hd_fast_clut_bilerp<true, false>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap);
        }
        return t4 ? sample_hd_fast_clut_bilerp<false, true>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap)
                  : sample_hd_fast_clut_bilerp<false, false>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap);
    }
    if (swizzled) {
        return t4 ? sample_hd_fast_clut_nearest<true, true>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap)
                  : sample_hd_fast_clut_nearest<true, false>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap);
    }
    return t4 ? sample_hd_fast_clut_nearest<false, true>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap)
              : sample_hd_fast_clut_nearest<false, false>(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap);
}

[[nodiscard]] uint32_t sample_hd_generic_texel(const core::PspMemory& mem,
                                               const PspGe::HdQueuedPrim& p,
                                               const uint32_t* clut,
                                               int32_t tx,
                                               int32_t ty) noexcept {
    const int32_t tw_max = static_cast<int32_t>(p.tw) - 1;
    const int32_t th_max = static_cast<int32_t>(p.th) - 1;
    if ((p.flags2 & 0x08u) != 0u) {
        if (tx < 0) tx = 0; else if (tx > tw_max) tx = tw_max;
    } else {
        tx &= tw_max;
    }
    if ((p.flags2 & 0x10u) != 0u) {
        if (ty < 0) ty = 0; else if (ty > th_max) ty = th_max;
    } else {
        ty &= th_max;
    }
    const uint32_t ux = static_cast<uint32_t>(tx);
    const uint32_t uy = static_cast<uint32_t>(ty);
    const uint32_t bufw = (p.bufw != 0u) ? p.bufw : p.tw;

    if (p.tex_fmt >= 8u && p.tex_fmt <= 10u) {
        const uint32_t block_x = ux >> 2;
        const uint32_t block_y = uy >> 2;
        const uint32_t blocks_per_row = std::max(1u, bufw >> 2);
        const uint32_t sub_x = ux & 3u;
        const uint32_t sub_y = uy & 3u;
        const uint32_t block_size = (p.tex_fmt == 8u) ? 8u : 16u;
        const uint32_t off = (block_y * blocks_per_row + block_x) * block_size;
        const uint32_t bits = read_tex_u32(mem, p.tex_ptr, p.tex_limit, p.tex_addr, off);
        const uint16_t c0 = read_tex_u16(mem, p.tex_ptr, p.tex_limit, p.tex_addr, off + 4u);
        const uint16_t c1 = read_tex_u16(mem, p.tex_ptr, p.tex_limit, p.tex_addr, off + 6u);
        if (p.tex_fmt == 8u) {
            return decode_dxt_color_block(bits, c0, c1, sub_x, sub_y, true);
        }
        const uint32_t rgb = decode_dxt_color_block(bits, c0, c1, sub_x, sub_y, false) & 0x00FFFFFFu;
        uint32_t alpha = 255u;
        if (p.tex_fmt == 9u) {
            const uint16_t a_row = read_tex_u16(mem, p.tex_ptr, p.tex_limit, p.tex_addr, off + 8u + sub_y * 2u);
            alpha = ((a_row >> (sub_x * 4u)) & 0xFu) * 17u;
        } else {
            const uint32_t a_lo = read_tex_u32(mem, p.tex_ptr, p.tex_limit, p.tex_addr, off + 8u);
            const uint32_t a_hi = read_tex_u32(mem, p.tex_ptr, p.tex_limit, p.tex_addr, off + 12u);
            const uint64_t a_bits = (static_cast<uint64_t>(a_hi & 0xFFFFu) << 32) | a_lo;
            const uint32_t a0 = (a_hi >> 16) & 0xFFu;
            const uint32_t a1 = (a_hi >> 24) & 0xFFu;
            const uint32_t ac = static_cast<uint32_t>((a_bits >> ((sub_y * 4u + sub_x) * 3u)) & 7u);
            if (ac == 0u) alpha = a0;
            else if (ac == 1u) alpha = a1;
            else if (a0 > a1) alpha = ((8u - ac) * a0 + (ac - 1u) * a1) / 7u;
            else if (ac == 6u) alpha = 0u;
            else if (ac == 7u) alpha = 255u;
            else alpha = ((6u - ac) * a0 + (ac - 1u) * a1) / 5u;
        }
        return (alpha << 24) | rgb;
    }

    static constexpr uint32_t kBppBits[8] = {16u, 16u, 16u, 32u, 4u, 8u, 16u, 32u};
    const uint32_t fmt = p.tex_fmt & 7u;
    const uint32_t bpp_bits = kBppBits[fmt];
    const uint32_t row_bytes = std::max(1u, (bufw * bpp_bits) >> 3);
    const uint32_t bx = (ux * bpp_bits) >> 3;
    const uint32_t byte_off = ((p.flags2 & 0x04u) != 0u)
        ? ((((uy >> 3) * std::max(1u, row_bytes >> 4) + (bx >> 4)) << 7) + ((uy & 7u) << 4) + (bx & 15u))
        : (uy * row_bytes + bx);

    switch (fmt) {
        case 0u: return rgb565_to_abgr8(read_tex_u16(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off));
        case 1u: return rgba5551_to_abgr8(read_tex_u16(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off));
        case 2u: return rgba4444_to_abgr8(read_tex_u16(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off));
        case 3u: return read_tex_u32(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off);
        case 4u:
        case 5u:
        case 6u:
        case 7u: {
            uint32_t idx = 0u;
            if (fmt == 4u) {
                const uint32_t b = read_tex_u8(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off);
                idx = (ux & 1u) ? (b >> 4) : (b & 0xFu);
            } else if (fmt == 5u) {
                idx = read_tex_u8(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off);
            } else if (fmt == 6u) {
                idx = read_tex_u16(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off);
            } else {
                idx = read_tex_u32(mem, p.tex_ptr, p.tex_limit, p.tex_addr, byte_off);
            }
            const uint32_t c_shift = (p.clut_format >> 2) & 0x1Fu;
            const uint32_t c_mask = (p.clut_format >> 8) & 0xFFu;
            const uint32_t c_start = ((p.clut_format >> 16) & 0x1Fu) << 4;
            const uint32_t c_wrap = ((p.clut_format & 3u) == 3u) ? 0xFFu : 0x1FFu;
            return clut[(((idx >> c_shift) & c_mask) + c_start) & c_wrap];
        }
        default: return 0xFFFFFFFFu;
    }
}

[[nodiscard]] inline uint32_t sample_hd_texture(const core::PspMemory& mem,
                                                const PspGe::HdQueuedPrim& p,
                                                const uint32_t* clut,
                                                float u_tex,
                                                float v_tex,
                                                uint32_t row_bytes,
                                                uint32_t tiles_per_row,
                                                uint32_t c_shift,
                                                uint32_t c_mask,
                                                uint32_t c_start,
                                                uint32_t c_wrap) noexcept {
    if ((p.flags2 & 0x02u) != 0u) {
        return sample_hd_fast_clut_dispatch(p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap);
    }
    const bool bilinear = (p.flags & 0x08u) != 0u;
    if (bilinear) {
        const float uf = u_tex - 0.5f;
        const float vf = v_tex - 0.5f;
        int32_t tx0 = static_cast<int32_t>(uf);
        if (uf < static_cast<float>(tx0)) --tx0;
        int32_t ty0 = static_cast<int32_t>(vf);
        if (vf < static_cast<float>(ty0)) --ty0;
        const uint32_t fx = static_cast<uint32_t>(std::clamp(static_cast<int32_t>((uf - static_cast<float>(tx0)) * 256.0f), 0, 256));
        const uint32_t fy = static_cast<uint32_t>(std::clamp(static_cast<int32_t>((vf - static_cast<float>(ty0)) * 256.0f), 0, 256));
        const uint32_t c00 = sample_hd_generic_texel(mem, p, clut, tx0,     ty0);
        const uint32_t c10 = sample_hd_generic_texel(mem, p, clut, tx0 + 1, ty0);
        const uint32_t c01 = sample_hd_generic_texel(mem, p, clut, tx0,     ty0 + 1);
        const uint32_t c11 = sample_hd_generic_texel(mem, p, clut, tx0 + 1, ty0 + 1);
        return bilerp_abgr8(c00, c10, c01, c11, fx, fy);
    }
    int32_t tx = static_cast<int32_t>(u_tex);
    if (u_tex < static_cast<float>(tx)) --tx;
    int32_t ty = static_cast<int32_t>(v_tex);
    if (v_tex < static_cast<float>(ty)) --ty;
    return sample_hd_generic_texel(mem, p, clut, tx, ty);
}

inline uint32_t apply_stencil_op_cpu(uint32_t op, uint32_t dst_a, uint32_t ref) noexcept {
    switch (op & 7u) {
        case 0u: return dst_a;
        case 1u: return 0u;
        case 2u: return ref & 0xFFu;
        case 3u: return (~dst_a) & 0xFFu;
        case 4u: return (dst_a < 255u) ? (dst_a + 1u) : 255u;
        case 5u: return (dst_a > 0u) ? (dst_a - 1u) : 0u;
        default: return dst_a;
    }
}

inline void write_hd_pixel(uint32_t* fb_row,
                           int32_t x,
                           uint32_t frag,
                           bool ablend,
                           bool std_blend,
                           uint32_t alpha_blend,
                           uint32_t fix_a,
                           uint32_t fix_b,
                           uint32_t pmsk_rgba = 0u) noexcept {
    const uint32_t dst = fb_row[x];
    uint32_t out_col = frag;
    if (ablend) {
        const uint32_t sa = frag >> 24;
        if (std_blend) {
            if (sa == 0u) return;
            if (sa == 255u) {
                out_col = (dst & 0xFF000000u) | (frag & 0x00FFFFFFu);
            } else {
                const uint32_t t = sa + (sa >> 7);  // map 0..255 -> 0..256
                out_col = (lerp_abgr8(dst, frag, t) & 0x00FFFFFFu) | (dst & 0xFF000000u);
            }
        } else {
            out_col = (apply_alpha_blend(frag, dst, alpha_blend, fix_a, fix_b) & 0x00FFFFFFu) | (dst & 0xFF000000u);
        }
    }
    fb_row[x] = (pmsk_rgba == 0u) ? out_col : ((dst & pmsk_rgba) | (out_col & ~pmsk_rgba));
}

inline void commit_hd_fragment_full(uint32_t* fb_row,
                                    uint16_t* zb_row,
                                    int32_t x,
                                    uint16_t z16,
                                    uint32_t frag,
                                    const PspGe::HdQueuedPrim& p,
                                    bool ztest,
                                    bool zmask,
                                    bool atest,
                                    bool ablend,
                                    bool std_blend) noexcept {
    if (atest) {
        const uint32_t a = ((frag >> 24) & 0xFFu) & p.alpha_test_mask;
        const uint32_t ref = static_cast<uint32_t>(p.alpha_test_ref) & p.alpha_test_mask;
        if (!compare_func(p.alpha_test_func, a, ref)) return;
    }
    const uint32_t pmsk = p.pmsk_rgba;
    if ((p.stencil_test & 0x08u) != 0u) {
        const uint32_t sfunc = p.stencil_test & 7u;
        const uint32_t sref = (p.stencil_test >> 8) & 0xFFu;
        const uint32_t smask = (p.stencil_test >> 16) & 0xFFu;
        const uint32_t dst = fb_row[x];
        const uint32_t dst_a = (dst >> 24) & 0xFFu;
        const uint32_t amask_keep = pmsk & 0xFF000000u;
        if (!compare_func(sfunc, sref & smask, dst_a & smask)) {
            const uint32_t na = apply_stencil_op_cpu(p.stencil_op & 7u, dst_a, sref);
            fb_row[x] = (dst & (0x00FFFFFFu | amask_keep)) | ((na << 24) & ~amask_keep);
            return;
        }
        if (ztest && !compare_func(p.ztest_func, z16, zb_row[x])) {
            const uint32_t na = apply_stencil_op_cpu((p.stencil_op >> 8) & 7u, dst_a, sref);
            fb_row[x] = (dst & (0x00FFFFFFu | amask_keep)) | ((na << 24) & ~amask_keep);
            return;
        }
        if (ztest && !zmask) zb_row[x] = z16;
        uint32_t out_col = frag;
        if (ablend) {
            const uint32_t sa = frag >> 24;
            if (std_blend) {
                if (sa == 0u) out_col = dst;
                else if (sa == 255u) out_col = frag;
                else out_col = lerp_abgr8(dst, frag, sa + (sa >> 7));
            } else {
                out_col = apply_alpha_blend(frag, dst, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
            }
        }
        const uint32_t na = apply_stencil_op_cpu((p.stencil_op >> 16) & 7u, dst_a, sref);
        out_col = (out_col & 0x00FFFFFFu) | (na << 24);
        fb_row[x] = (pmsk == 0u) ? out_col : ((dst & pmsk) | (out_col & ~pmsk));
        return;
    }
    if (ztest && !compare_func(p.ztest_func, z16, zb_row[x])) return;
    if (ztest && !zmask) zb_row[x] = z16;
    write_hd_pixel(fb_row, x, frag, ablend, std_blend, p.alpha_blend, p.blend_fix_a, p.blend_fix_b, pmsk);
}

#if defined(__AVX2__)
inline void avx2_fill_u32(uint32_t* dst, int32_t count, uint32_t val) noexcept {
    int32_t i = 0;
    const __m256i v = _mm256_set1_epi32(static_cast<int>(val));
    for (; i + 8 <= count; i += 8) {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), v);
    }
    for (; i < count; ++i) {
        dst[i] = val;
    }
}

inline void avx2_masked_fill_u32(uint32_t* dst, int32_t count, uint32_t keep, uint32_t set_val) noexcept {
    int32_t i = 0;
    const __m256i vkeep = _mm256_set1_epi32(static_cast<int>(keep));
    const __m256i vset = _mm256_set1_epi32(static_cast<int>(set_val));
    for (; i + 8 <= count; i += 8) {
        const __m256i cur = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(dst + i));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_or_si256(_mm256_and_si256(cur, vkeep), vset));
    }
    for (; i < count; ++i) {
        dst[i] = (dst[i] & keep) | set_val;
    }
}

inline void avx2_fill_u16(uint16_t* dst, int32_t count, uint16_t val) noexcept {
    int32_t i = 0;
    const __m256i v = _mm256_set1_epi16(static_cast<short>(val));
    for (; i + 16 <= count; i += 16) {
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), v);
    }
    for (; i < count; ++i) {
        dst[i] = val;
    }
}

[[nodiscard]] inline __m128i avx2_pack_u16x16_to_u8x16(__m256i v16) noexcept {
    const __m256i packed = _mm256_packus_epi16(v16, v16);
    return _mm256_castsi256_si128(_mm256_permute4x64_epi64(packed, 0xD8));
}

[[nodiscard]] inline __m128i avx2_lerp_4px_const_v0_v1(uint32_t v0,
                                                       uint32_t v1,
                                                       uint32_t fx0,
                                                       uint32_t fx1,
                                                       uint32_t fx2,
                                                       uint32_t fx3) noexcept {
    const __m256i c0 = _mm256_cvtepu8_epi16(_mm_set1_epi32(static_cast<int>(v0)));
    const __m256i c1 = _mm256_cvtepu8_epi16(_mm_set1_epi32(static_cast<int>(v1)));
    const __m256i t = _mm256_setr_epi16(
        static_cast<short>(fx0), static_cast<short>(fx0), static_cast<short>(fx0), static_cast<short>(fx0),
        static_cast<short>(fx1), static_cast<short>(fx1), static_cast<short>(fx1), static_cast<short>(fx1),
        static_cast<short>(fx2), static_cast<short>(fx2), static_cast<short>(fx2), static_cast<short>(fx2),
        static_cast<short>(fx3), static_cast<short>(fx3), static_cast<short>(fx3), static_cast<short>(fx3));
    const __m256i inv = _mm256_sub_epi16(_mm256_set1_epi16(256), t);
    const __m256i sum = _mm256_add_epi16(_mm256_mullo_epi16(c0, inv), _mm256_mullo_epi16(c1, t));
    return avx2_pack_u16x16_to_u8x16(_mm256_srli_epi16(sum, 8));
}

inline void avx2_blend_4px_std(uint32_t* dst, __m128i src4) noexcept {
    const __m128i d4 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst));
    const __m256i s16 = _mm256_cvtepu8_epi16(src4);
    const __m256i d16 = _mm256_cvtepu8_epi16(d4);
    const __m256i a_lo = _mm256_shufflelo_epi16(s16, 0xFF);
    const __m256i a16 = _mm256_shufflehi_epi16(a_lo, 0xFF);
    const __m256i t16 = _mm256_add_epi16(a16, _mm256_srli_epi16(a16, 7));
    const __m256i inv16 = _mm256_sub_epi16(_mm256_set1_epi16(256), t16);
    const __m256i sum = _mm256_add_epi16(_mm256_mullo_epi16(d16, inv16), _mm256_mullo_epi16(s16, t16));
    const __m128i out4 = avx2_pack_u16x16_to_u8x16(_mm256_srli_epi16(sum, 8));
    const __m128i rgb_mask = _mm_set1_epi32(0x00FFFFFF);
    const __m128i alpha_mask = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    const __m128i res = _mm_or_si128(_mm_and_si128(out4, rgb_mask), _mm_and_si128(d4, alpha_mask));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), res);
}

inline void avx2_blend_4px_add_one(uint32_t* dst, __m128i src4) noexcept {
    const __m128i d4 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst));
    const __m128i added = _mm_adds_epu8(src4, d4);
    const __m128i rgb_mask = _mm_set1_epi32(0x00FFFFFF);
    const __m128i alpha_mask = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    const __m128i res = _mm_or_si128(_mm_and_si128(added, rgb_mask), _mm_and_si128(src4, alpha_mask));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), res);
}

inline void avx2_blend_4px_srca_add(uint32_t* dst, __m128i src4) noexcept {
    const __m128i d4 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst));
    const __m256i s16 = _mm256_cvtepu8_epi16(src4);
    const __m256i a_lo = _mm256_shufflelo_epi16(s16, 0xFF);
    const __m256i a16 = _mm256_shufflehi_epi16(a_lo, 0xFF);
    const __m256i t16 = _mm256_add_epi16(a16, _mm256_srli_epi16(a16, 7));
    const __m128i scaled = avx2_pack_u16x16_to_u8x16(_mm256_srli_epi16(_mm256_mullo_epi16(s16, t16), 8));
    const __m128i added = _mm_adds_epu8(scaled, d4);
    const __m128i rgb_mask = _mm_set1_epi32(0x00FFFFFF);
    const __m128i alpha_mask = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    const __m128i res = _mm_or_si128(_mm_and_si128(added, rgb_mask), _mm_and_si128(src4, alpha_mask));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), res);
}

// Evaluate 8 unsigned 16-bit depth tests simultaneously for zfunc in {4=LESS, 5=LEQUAL, 6=GREATER, 7=GEQUAL}.
// Returns an 8-bit lane mask (bit k == 1 iff pixel k passed) and updates zb[0..7] for passing lanes when write_z.
[[nodiscard]] inline uint32_t avx2_ztest_8px(uint16_t* zb,
                                             float zf,
                                             float dz_dx,
                                             uint8_t zfunc,
                                             bool write_z) noexcept {
    const __m256 ramp = _mm256_setr_ps(0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f);
    __m256 zv = _mm256_add_ps(_mm256_set1_ps(zf), _mm256_mul_ps(_mm256_set1_ps(dz_dx), ramp));
    zv = _mm256_max_ps(_mm256_setzero_ps(), _mm256_min_ps(_mm256_set1_ps(65535.0f), zv));
    const __m256i zi32 = _mm256_cvttps_epi32(zv);
    const __m128i zlo = _mm256_castsi256_si128(zi32);
    const __m128i zhi = _mm256_extracti128_si256(zi32, 1);
    const __m128i vz = _mm_packus_epi32(zlo, zhi);
    const __m128i vzb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(zb));
    const __m128i ones = _mm_set1_epi16(-1);
    __m128i cmp{};
    if (zfunc == 7u) {         // GEQUAL: z >= zb
        cmp = _mm_cmpeq_epi16(_mm_max_epu16(vz, vzb), vz);
    } else if (zfunc == 5u) {  // LEQUAL: z <= zb
        cmp = _mm_cmpeq_epi16(_mm_min_epu16(vz, vzb), vz);
    } else if (zfunc == 6u) {  // GREATER: z > zb
        cmp = _mm_xor_si128(_mm_cmpeq_epi16(_mm_min_epu16(vz, vzb), vz), ones);
    } else {                   // LESS (4): z < zb
        cmp = _mm_xor_si128(_mm_cmpeq_epi16(_mm_max_epu16(vz, vzb), vz), ones);
    }
    const int byte_mask = _mm_movemask_epi8(cmp);
    if (byte_mask == 0) {
        return 0u;
    }
    if (write_z) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(zb), _mm_blendv_epi8(vzb, vz, cmp));
    }
    // Extract every even bit (0,2,4,6,8,10,12,14) via PEXT (BMI2 on Zen 2) or simple shift loop.
    uint32_t lane_mask = 0u;
    for (uint32_t k = 0u; k < 8u; ++k) {
        if ((byte_mask & (1 << (k * 2u))) != 0) {
            lane_mask |= (1u << k);
        }
    }
    return lane_mask;
}
#endif

void hd_strip_worker(uint32_t strip_idx, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const PspGe::HdStripJob*>(ctx_ptr);
    const core::PspMemory& mem = *job->mem;
    PspGe::HdRenderContext* const ctx = job->ctx;
    uint32_t* const fb_base = ctx->color[job->slot];
    uint16_t* const zb_base = ctx->zbuf;

    const int32_t strip_y0 = static_cast<int32_t>((strip_idx * job->hd_height) / PspGe::kHdStrips);
    const int32_t strip_y1 = static_cast<int32_t>(((strip_idx + 1u) * job->hd_height) / PspGe::kHdStrips) - 1;
    if (strip_y0 > strip_y1) {
        return;
    }

    for (uint32_t pi = 0u; pi < job->prim_count; ++pi) {
        const PspGe::HdQueuedPrim& p = ctx->prims[pi];
        if (p.max_y < strip_y0 || p.min_y > strip_y1) {
            continue;
        }

        const int32_t y_begin = std::max<int32_t>(p.min_y, strip_y0);
        const int32_t y_end = std::min<int32_t>(p.max_y, strip_y1);

        if (p.kind == 2u) {
            // Fast 2x HD Clear Rect
            const bool clr_col = (p.flags2 & 0x20u) != 0u;
            const bool clr_alp = (p.flags2 & 0x40u) != 0u;
            const bool clr_dep = (p.flags2 & 0x80u) != 0u;
            const uint32_t col = p.const_abgr;
            const uint16_t z16 = p.clear_z16;
            const int32_t span_w = p.max_x - p.min_x + 1;
            for (int32_t y = y_begin; y <= y_end; ++y) {
                if (clr_col && clr_alp) {
                    uint32_t* row = fb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth + p.min_x;
#if defined(__AVX2__)
                    avx2_fill_u32(row, span_w, col);
#else
                    for (int32_t i = 0; i < span_w; ++i) row[i] = col;
#endif
                } else if (clr_col || clr_alp) {
                    uint32_t* row = fb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth + p.min_x;
                    const uint32_t mask = (clr_col ? 0x00FFFFFFu : 0u) | (clr_alp ? 0xFF000000u : 0u);
                    const uint32_t keep = ~mask;
                    const uint32_t set_val = col & mask;
#if defined(__AVX2__)
                    avx2_masked_fill_u32(row, span_w, keep, set_val);
#else
                    for (int32_t i = 0; i < span_w; ++i) row[i] = (row[i] & keep) | set_val;
#endif
                }
                if (clr_dep) {
                    uint16_t* zrow = zb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth + p.min_x;
#if defined(__AVX2__)
                    avx2_fill_u16(zrow, span_w, z16);
#else
                    for (int32_t i = 0; i < span_w; ++i) zrow[i] = z16;
#endif
                }
            }
            continue;
        }

        const bool use_tex = (p.flags & 0x01u) != 0u;
        const bool ztest = (p.flags & 0x10u) != 0u;
        const bool zmask = (p.flags & 0x20u) != 0u;
        const bool atest = (p.flags & 0x40u) != 0u;
        const bool ablend = (p.flags & 0x80u) != 0u;
        const bool std_blend = (p.flags2 & 0x01u) != 0u;
        const bool has_stencil_or_mask = ((p.stencil_test & 0x08u) != 0u) || (p.pmsk_rgba != 0u);
        const uint32_t* const clut = ctx->cluts[p.clut_snap];
        const uint32_t bpp_bits = (p.tex_fmt == 4u) ? 4u : 8u;
        const uint32_t row_bytes = std::max(1u, (static_cast<uint32_t>(p.bufw) * bpp_bits) >> 3);
        const uint32_t tiles_per_row = std::max(1u, row_bytes >> 4);
        const uint32_t c_shift = (p.clut_format >> 2) & 0x1Fu;
        const uint32_t c_mask = (p.clut_format >> 8) & 0xFFu;
        const uint32_t c_start = ((p.clut_format >> 16) & 0x1Fu) << 4;
        const uint32_t c_wrap = ((p.clut_format & 3u) == 3u) ? 0xFFu : 0x1FFu;

        if (p.kind == 1u) {
            // 2x HD Sprite / 2D Quad
            const uint16_t z16 = p.clear_z16;
            const uint32_t col = p.const_abgr;
            const bool fast_clut = (p.flags2 & 0x02u) != 0u;
            const bool bilinear = (p.flags & 0x08u) != 0u;
            const bool swizzled = (p.flags2 & 0x04u) != 0u;
            const bool clamp_u = (p.flags2 & 0x08u) != 0u;
            const bool clamp_v = (p.flags2 & 0x10u) != 0u;
            const bool t4 = (p.tex_fmt == 4u);

            const bool uv_clamp = (p.tl_mask & 0x80u) != 0u;
            if (!use_tex && !ztest && !atest && !has_stencil_or_mask) {
                const int32_t span_w = p.max_x - p.min_x + 1;
                for (int32_t y = y_begin; y <= y_end; ++y) {
                    uint32_t* const fb_row = fb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth;
                    if (!ablend) {
#if defined(__AVX2__)
                        avx2_fill_u32(fb_row + p.min_x, span_w, col);
#else
                        for (int32_t i = 0; i < span_w; ++i) fb_row[p.min_x + i] = col;
#endif
                    } else if (std_blend) {
                        int32_t x = p.min_x;
#if defined(__AVX2__)
                        const __m128i c4 = _mm_set1_epi32(static_cast<int>(col));
                        for (; x + 3 <= p.max_x; x += 4) {
                            avx2_blend_4px_std(fb_row + x, c4);
                        }
#endif
                        for (; x <= p.max_x; ++x) {
                            write_hd_pixel(fb_row, x, col, true, true, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
                        }
                    } else {
                        for (int32_t x = p.min_x; x <= p.max_x; ++x) {
                            write_hd_pixel(fb_row, x, col, true, false, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
                        }
                    }
                }
                continue;
            }

            if (use_tex && fast_clut && !ztest && !has_stencil_or_mask && !uv_clamp) {
                const uint32_t lut_count = t4 ? 16u : 256u;
                const uint32_t txf = p.tex_func & 7u;
                const bool can_pretint = ((p.tex_func & 0x10000u) == 0u) && (txf == 0u || txf == 3u);
                uint32_t eff_clut[256];
                for (uint32_t i = 0u; i < lut_count; ++i) {
                    const uint32_t ci = (((i >> c_shift) & c_mask) + c_start) & c_wrap;
                    eff_clut[i] = can_pretint
                        ? combine_tex_func(clut[ci], col, p.tex_func, p.tex_env_color)
                        : clut[ci];
                }
                const int32_t tw_max = static_cast<int32_t>(p.tw) - 1;
                const int32_t th_max = static_cast<int32_t>(p.th) - 1;
                const int32_t du_fp = static_cast<int32_t>(p.duw_dx * 65536.0f);
                const int32_t u_fp_start = static_cast<int32_t>((bilinear ? (p.uw_init - 0.5f) : p.uw_init) * 65536.0f);

                for (int32_t y = y_begin; y <= y_end; ++y) {
                    const float dy = static_cast<float>(y - p.min_y);
                    const float v_tex = p.vw_init + p.dvw_dy * dy;
                    uint32_t* const fb_row = fb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth;
                    int32_t u_fp = u_fp_start;

                    if (bilinear) {
                        const float vf = v_tex - 0.5f;
                        int32_t ty0 = static_cast<int32_t>(vf);
                        if (vf < static_cast<float>(ty0)) --ty0;
                        const uint32_t fy = static_cast<uint32_t>(std::clamp(static_cast<int32_t>((vf - static_cast<float>(ty0)) * 256.0f), 0, 256));
                        const uint32_t uy0 = static_cast<uint32_t>(wrap_tex_coord(ty0, th_max, clamp_v));
                        const uint32_t uy1 = static_cast<uint32_t>(wrap_tex_coord(ty0 + 1, th_max, clamp_v));
                        const uint8_t* const r0 = p.tex_ptr + (swizzled ? ((((uy0 >> 3) * tiles_per_row) << 7) + ((uy0 & 7u) << 4)) : (uy0 * row_bytes));
                        const uint8_t* const r1 = p.tex_ptr + (swizzled ? ((((uy1 >> 3) * tiles_per_row) << 7) + ((uy1 & 7u) << 4)) : (uy1 * row_bytes));

                        auto fetch_idx = [&](const uint8_t* rp, uint32_t ux) noexcept -> uint32_t {
                            const uint32_t bx = t4 ? (ux >> 1) : ux;
                            const uint32_t raw_b = swizzled ? rp[((bx >> 4) << 7) + (bx & 15u)] : rp[bx];
                            return t4 ? ((ux & 1u) ? (raw_b >> 4) : (raw_b & 0xFu)) : raw_b;
                        };
                        int32_t last_tx0 = -0x7FFFFFFF;
                        uint32_t v0 = 0u, v1 = 0u;
                        for (int32_t x = p.min_x; x <= p.max_x; ++x) {
                            const int32_t tx0 = u_fp >> 16;
                            const uint32_t fx = static_cast<uint32_t>((u_fp >> 8) & 0xFF);
                            u_fp += du_fp;
                            if (tx0 != last_tx0) {
                                last_tx0 = tx0;
                                const uint32_t ux0 = static_cast<uint32_t>(wrap_tex_coord(tx0, tw_max, clamp_u));
                                const uint32_t ux1 = static_cast<uint32_t>(wrap_tex_coord(tx0 + 1, tw_max, clamp_u));
                                const uint32_t c00 = eff_clut[fetch_idx(r0, ux0)];
                                const uint32_t c10 = eff_clut[fetch_idx(r0, ux1)];
                                const uint32_t c01 = eff_clut[fetch_idx(r1, ux0)];
                                const uint32_t c11 = eff_clut[fetch_idx(r1, ux1)];
                                v0 = lerp_abgr8(c00, c01, fy);
                                v1 = lerp_abgr8(c10, c11, fy);
                            }
                            uint32_t frag = lerp_abgr8(v0, v1, fx);
                            if (!can_pretint) {
                                frag = combine_tex_func(frag, col, p.tex_func, p.tex_env_color);
                            }
                            if (atest) {
                                const uint32_t a = ((frag >> 24) & 0xFFu) & p.alpha_test_mask;
                                const uint32_t ref = static_cast<uint32_t>(p.alpha_test_ref) & p.alpha_test_mask;
                                if (!compare_func(p.alpha_test_func, a, ref)) continue;
                            }
                            write_hd_pixel(fb_row, x, frag, ablend, std_blend, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
                        }
                    } else {
                        int32_t ty = static_cast<int32_t>(v_tex);
                        if (v_tex < static_cast<float>(ty)) --ty;
                        const uint32_t uy = static_cast<uint32_t>(wrap_tex_coord(ty, th_max, clamp_v));
                        const uint8_t* const rp = p.tex_ptr + (swizzled ? ((((uy >> 3) * tiles_per_row) << 7) + ((uy & 7u) << 4)) : (uy * row_bytes));
                        for (int32_t x = p.min_x; x <= p.max_x; ++x) {
                            const int32_t tx = u_fp >> 16;
                            u_fp += du_fp;
                            const uint32_t ux = static_cast<uint32_t>(wrap_tex_coord(tx, tw_max, clamp_u));
                            const uint32_t bx = t4 ? (ux >> 1) : ux;
                            const uint32_t raw_b = swizzled ? rp[((bx >> 4) << 7) + (bx & 15u)] : rp[bx];
                            const uint32_t idx = t4 ? ((ux & 1u) ? (raw_b >> 4) : (raw_b & 0xFu)) : raw_b;
                            uint32_t frag = eff_clut[idx];
                            if (!can_pretint) {
                                frag = combine_tex_func(frag, col, p.tex_func, p.tex_env_color);
                            }
                            if (atest) {
                                const uint32_t a = ((frag >> 24) & 0xFFu) & p.alpha_test_mask;
                                const uint32_t ref = static_cast<uint32_t>(p.alpha_test_ref) & p.alpha_test_mask;
                                if (!compare_func(p.alpha_test_func, a, ref)) continue;
                            }
                            write_hd_pixel(fb_row, x, frag, ablend, std_blend, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
                        }
                    }
                }
                continue;
            }

            // Fast path for direct-color (RGB565 / RGBA5551 / RGBA4444 / RGBA8888) linear 2D sprites/bloom passes!
            if (use_tex && !ztest && !swizzled && !has_stencil_or_mask && !uv_clamp && p.tex_ptr != nullptr && p.tex_fmt <= 3u) {
                const uint32_t dir_bpp = (p.tex_fmt == 3u) ? 4u : 2u;
                const uint32_t dir_bufw = (p.bufw != 0u) ? p.bufw : p.tw;
                const uint32_t dir_row_bytes = dir_bufw * dir_bpp;
                if (p.tw <= dir_bufw && static_cast<uint32_t>(p.th) * dir_row_bytes <= p.tex_limit) {
                    if (ablend && std_blend && !atest && ((p.tex_func & 7u) == 0u) && ((col >> 24) == 0u)) {
                        continue;  // Zero-alpha modulated standard blend is a guaranteed no-op!
                    }
                    const int32_t tw_max = static_cast<int32_t>(p.tw) - 1;
                    const int32_t th_max = static_cast<int32_t>(p.th) - 1;
                    const int32_t du_fp = static_cast<int32_t>(p.duw_dx * 65536.0f);
                    const int32_t u_fp_start = static_cast<int32_t>((bilinear ? (p.uw_init - 0.5f) : p.uw_init) * 65536.0f);
                    const uint32_t txf = p.tex_func & 7u;
                    const bool can_pretint = ((p.tex_func & 0x10000u) == 0u) && (txf == 0u || txf == 3u);

                    auto read_direct = [&](const uint8_t* rp, uint32_t ux) noexcept -> uint32_t {
                        uint32_t px = 0u;
                        if (p.tex_fmt == 3u) {
                            std::memcpy(&px, rp + ux * 4u, 4u);
                        } else {
                            uint16_t raw = 0u;
                            std::memcpy(&raw, rp + ux * 2u, 2u);
                            px = psp_pixel_to_abgr8(raw, p.tex_fmt);
                        }
                        return can_pretint ? combine_tex_func(px, col, p.tex_func, p.tex_env_color) : px;
                    };

                    for (int32_t y = y_begin; y <= y_end; ++y) {
                        const float dy = static_cast<float>(y - p.min_y);
                        const float v_tex = p.vw_init + p.dvw_dy * dy;
                        uint32_t* const fb_row = fb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth;
                        int32_t u_fp = u_fp_start;

                        if (bilinear) {
                            const float vf = v_tex - 0.5f;
                            int32_t ty0 = static_cast<int32_t>(vf);
                            if (vf < static_cast<float>(ty0)) --ty0;
                            const uint32_t fy = static_cast<uint32_t>(std::clamp(static_cast<int32_t>((vf - static_cast<float>(ty0)) * 256.0f), 0, 256));
                            const uint32_t uy0 = static_cast<uint32_t>(wrap_tex_coord(ty0, th_max, clamp_v));
                            const uint32_t uy1 = static_cast<uint32_t>(wrap_tex_coord(ty0 + 1, th_max, clamp_v));
                            const uint8_t* const r0 = p.tex_ptr + uy0 * dir_row_bytes;
                            const uint8_t* const r1 = p.tex_ptr + uy1 * dir_row_bytes;

                            int32_t last_tx0 = -0x7FFFFFFF;
                            uint32_t v0 = 0u, v1 = 0u;
#if defined(__AVX2__)
                            const bool add_one_blend = ablend && ((p.alpha_blend & 0x7FFu) == 0x0AAu) &&
                                                       ((p.blend_fix_a & 0xFFFFFFu) == 0xFFFFFFu) &&
                                                       ((p.blend_fix_b & 0xFFFFFFu) == 0xFFFFFFu);
                            const bool srca_add_blend = ablend && ((p.alpha_blend & 0x7FFu) == 0x0A2u) &&
                                                        ((p.blend_fix_b & 0xFFFFFFu) == 0xFFFFFFu);
                            const bool avx_bloom_ok = can_pretint && !atest &&
                                                      (!ablend || std_blend || add_one_blend || srca_add_blend);
#endif
                            for (int32_t x = p.min_x; x <= p.max_x; ) {
                                const int32_t tx0 = u_fp >> 16;
                                if (tx0 != last_tx0) {
                                    last_tx0 = tx0;
                                    const uint32_t ux0 = static_cast<uint32_t>(wrap_tex_coord(tx0, tw_max, clamp_u));
                                    const uint32_t ux1 = static_cast<uint32_t>(wrap_tex_coord(tx0 + 1, tw_max, clamp_u));
                                    const uint32_t c00 = read_direct(r0, ux0);
                                    const uint32_t c10 = read_direct(r0, ux1);
                                    const uint32_t c01 = read_direct(r1, ux0);
                                    const uint32_t c11 = read_direct(r1, ux1);
                                    v0 = lerp_abgr8(c00, c01, fy);
                                    v1 = lerp_abgr8(c10, c11, fy);
                                }
#if defined(__AVX2__)
                                if (avx_bloom_ok && x + 3 <= p.max_x && ((u_fp + du_fp * 3) >> 16) == tx0) {
                                    const uint32_t fx0 = static_cast<uint32_t>((u_fp >> 8) & 0xFF);
                                    const uint32_t fx1 = static_cast<uint32_t>(((u_fp + du_fp) >> 8) & 0xFF);
                                    const uint32_t fx2 = static_cast<uint32_t>(((u_fp + du_fp * 2) >> 8) & 0xFF);
                                    const uint32_t fx3 = static_cast<uint32_t>(((u_fp + du_fp * 3) >> 8) & 0xFF);
                                    const __m128i f4 = avx2_lerp_4px_const_v0_v1(v0, v1, fx0, fx1, fx2, fx3);
                                    if (!ablend) {
                                        _mm_storeu_si128(reinterpret_cast<__m128i*>(fb_row + x), f4);
                                    } else if (std_blend) {
                                        avx2_blend_4px_std(fb_row + x, f4);
                                    } else if (add_one_blend) {
                                        avx2_blend_4px_add_one(fb_row + x, f4);
                                    } else {
                                        avx2_blend_4px_srca_add(fb_row + x, f4);
                                    }
                                    u_fp += du_fp * 4;
                                    x += 4;
                                    continue;
                                }
#endif
                                const uint32_t fx = static_cast<uint32_t>((u_fp >> 8) & 0xFF);
                                u_fp += du_fp;
                                uint32_t frag = lerp_abgr8(v0, v1, fx);
                                if (!can_pretint) {
                                    frag = combine_tex_func(frag, col, p.tex_func, p.tex_env_color);
                                }
                                if (atest) {
                                    const uint32_t a = ((frag >> 24) & 0xFFu) & p.alpha_test_mask;
                                    const uint32_t ref = static_cast<uint32_t>(p.alpha_test_ref) & p.alpha_test_mask;
                                    if (!compare_func(p.alpha_test_func, a, ref)) {
                                        ++x;
                                        continue;
                                    }
                                }
                                write_hd_pixel(fb_row, x, frag, ablend, std_blend, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
                                ++x;
                            }
                        } else {
                            int32_t ty = static_cast<int32_t>(v_tex);
                            if (v_tex < static_cast<float>(ty)) --ty;
                            const uint32_t uy = static_cast<uint32_t>(wrap_tex_coord(ty, th_max, clamp_v));
                            const uint8_t* const rp = p.tex_ptr + uy * dir_row_bytes;
                            for (int32_t x = p.min_x; x <= p.max_x; ++x) {
                                const int32_t tx = u_fp >> 16;
                                u_fp += du_fp;
                                const uint32_t ux = static_cast<uint32_t>(wrap_tex_coord(tx, tw_max, clamp_u));
                                uint32_t frag = read_direct(rp, ux);
                                if (!can_pretint) {
                                    frag = combine_tex_func(frag, col, p.tex_func, p.tex_env_color);
                                }
                                if (atest) {
                                    const uint32_t a = ((frag >> 24) & 0xFFu) & p.alpha_test_mask;
                                    const uint32_t ref = static_cast<uint32_t>(p.alpha_test_ref) & p.alpha_test_mask;
                                    if (!compare_func(p.alpha_test_func, a, ref)) continue;
                                }
                                write_hd_pixel(fb_row, x, frag, ablend, std_blend, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
                            }
                        }
                    }
                    continue;
                }
            }

            for (int32_t y = y_begin; y <= y_end; ++y) {
                const float dy = static_cast<float>(y - p.min_y);
                float v_tex = p.vw_init + p.dvw_dy * dy;
                if (uv_clamp) {
                    if (v_tex < p.a1) v_tex = p.a1;
                    else if (v_tex > p.b1) v_tex = p.b1;
                }
                float u_tex = p.uw_init;
                uint32_t* const fb_row = fb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth;
                uint16_t* const zb_row = zb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth;

                for (int32_t x = p.min_x; x <= p.max_x; ++x) {
                    if (ztest && !atest && !has_stencil_or_mask && !compare_func(p.ztest_func, z16, zb_row[x])) {
                        u_tex += p.duw_dx;
                        continue;
                    }
                    uint32_t frag = col;
                    if (use_tex) {
                        float u_sample = u_tex;
                        if (uv_clamp) {
                            if (u_sample < p.a0) u_sample = p.a0;
                            else if (u_sample > p.b0) u_sample = p.b0;
                        }
                        const uint32_t tex_abgr = sample_hd_texture(
                            mem, p, clut, u_sample, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap);
                        frag = combine_tex_func(tex_abgr, col, p.tex_func, p.tex_env_color);
                    }
                    commit_hd_fragment_full(fb_row, zb_row, x, z16, frag, p, ztest, zmask, atest, ablend, std_blend);
                    u_tex += p.duw_dx;
                }
            }
            continue;
        }

        // 2x HD Triangle with analytic scanline span & pure linear incremental gradients!
        const bool perspective = (p.flags & 0x02u) != 0u;
        const bool flat_col = (p.flags & 0x04u) != 0u;
        const bool early_z = ztest && !atest && !has_stencil_or_mask;
        const bool fast_clut = (p.flags2 & 0x02u) != 0u && !has_stencil_or_mask;
        const bool fast_opaque_3d = use_tex && fast_clut && !atest && !ablend && !has_stencil_or_mask && (!ztest || !zmask);
        const bool tl0 = (p.tl_mask & 1u) != 0u;
        const bool tl1 = (p.tl_mask & 2u) != 0u;
        const bool tl2 = (p.tl_mask & 4u) != 0u;

        const float y_off0 = static_cast<float>(y_begin - p.min_y);
        float row_e0 = p.e0_init + p.b0 * y_off0;
        float row_e1 = p.e1_init + p.b1 * y_off0;
        float row_e2 = p.e2_init + p.b2 * y_off0;
        float row_z = p.z_init + p.dz_dy * y_off0;
        float row_iw = p.iw_init + p.diw_dy * y_off0;
        float row_uw = p.uw_init + p.duw_dy * y_off0;
        float row_vw = p.vw_init + p.dvw_dy * y_off0;
        float row_r = p.r_init + p.dr_dy * y_off0;
        float row_g = p.g_init + p.dg_dy * y_off0;
        float row_b = p.b_init + p.db_dy * y_off0;
        float row_a = p.al_init + p.dal_dy * y_off0;

        for (int32_t y = y_begin; y <= y_end; ++y) {
            // Analytic O(1) horizontal span narrowing with +/-1 safety margin for exact top-left watertightness.
            int32_t xs = p.min_x;
            int32_t xe = p.max_x;
            bool row_empty = false;
            auto clip_edge = [&](float re, float a, bool tl) noexcept {
                if (a > 1e-6f) {
                    if (re < 0.0f) {
                        const int32_t dx = static_cast<int32_t>((-re) / a);
                        xs = std::max(xs, p.min_x + dx - 1);
                    }
                } else if (a < -1e-6f) {
                    if (re >= 0.0f) {
                        const int32_t dx = static_cast<int32_t>((-re) / a) + 1;
                        xe = std::min(xe, p.min_x + dx);
                    } else {
                        row_empty = true;
                    }
                } else if (tl ? (re < 0.0f) : (re <= 0.0f)) {
                    row_empty = true;
                }
            };
            clip_edge(row_e0, p.a0, tl0);
            clip_edge(row_e1, p.a1, tl1);
            clip_edge(row_e2, p.a2, tl2);

            if (!row_empty && xs <= xe) {
                // Trim +/-1 safety margin at left and right ends so EVERY pixel in [xs..xe] is strictly inside the convex triangle!
                auto inside_at = [&](int32_t x) noexcept -> bool {
                    const float dx = static_cast<float>(x - p.min_x);
                    const float ev0 = row_e0 + p.a0 * dx;
                    const float ev1 = row_e1 + p.a1 * dx;
                    const float ev2 = row_e2 + p.a2 * dx;
                    return (tl0 ? (ev0 >= 0.0f) : (ev0 > 0.0f)) &&
                           (tl1 ? (ev1 >= 0.0f) : (ev1 > 0.0f)) &&
                           (tl2 ? (ev2 >= 0.0f) : (ev2 > 0.0f));
                };
                while (xs <= xe && !inside_at(xs)) ++xs;
                while (xe >= xs && !inside_at(xe)) --xe;
            }

            if (!row_empty && xs <= xe) {
                const float dx0 = static_cast<float>(xs - p.min_x);
                float zf = row_z + p.dz_dx * dx0;
                float iw = row_iw + p.diw_dx * dx0;
                float uw = row_uw + p.duw_dx * dx0;
                float vw = row_vw + p.dvw_dx * dx0;
                float cr = flat_col ? 0.0f : (row_r + p.dr_dx * dx0);
                float cg = flat_col ? 0.0f : (row_g + p.dg_dx * dx0);
                float cb = flat_col ? 0.0f : (row_b + p.db_dx * dx0);
                float ca = flat_col ? 0.0f : (row_a + p.dal_dx * dx0);

                uint32_t* const fb_row = fb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth;
                uint16_t* const zb_row = zb_base + static_cast<uint32_t>(y) * PspGe::kHdWidth;

                if (use_tex && fast_clut) {
                    const bool bilinear = (p.flags & 0x08u) != 0u;
                    const bool swizzled = (p.flags2 & 0x04u) != 0u;
                    const bool t4 = (p.tex_fmt == 4u);

                    auto run_fast_clut_span = [&](auto sampler) noexcept {
                        int32_t x = xs;
                        while (x <= xe) {
                            const int32_t chunk_end = std::min(xe, x + 7);
                            const int32_t chunk_n = chunk_end - x;
                            float u_cur = uw;
                            float v_cur = vw;
                            float du = p.duw_dx;
                            float dv = p.dvw_dx;
                            if (perspective) {
                                const float w0 = (core::fmath::fabs_f(iw) > 1e-7f) ? (1.0f / iw) : 1.0f;
                                u_cur = uw * w0;
                                v_cur = vw * w0;
                                if (chunk_n > 0) {
                                    const float cn = static_cast<float>(chunk_n);
                                    const float iw1 = iw + p.diw_dx * cn;
                                    const float w1 = (core::fmath::fabs_f(iw1) > 1e-7f) ? (1.0f / iw1) : 1.0f;
                                    const float inv_n = 1.0f / cn;
                                    du = ((uw + p.duw_dx * cn) * w1 - u_cur) * inv_n;
                                    dv = ((vw + p.dvw_dx * cn) * w1 - v_cur) * inv_n;
                                }
                            }
                            if (fast_opaque_3d) {
#if defined(__AVX2__)
                                if (ztest && chunk_n == 7 && p.ztest_func >= 4u && p.ztest_func <= 7u) {
                                    const uint32_t zmask8 = avx2_ztest_8px(zb_row + x, zf, p.dz_dx, p.ztest_func, true);
                                    if (zmask8 != 0u) {
                                        for (int32_t k = 0; k < 8; ++k) {
                                            if ((zmask8 & (1u << static_cast<uint32_t>(k))) != 0u) {
                                                const uint32_t tex_abgr = sampler(u_cur, v_cur);
                                                uint32_t vert_abgr = p.const_abgr;
                                                if (!flat_col) {
                                                    vert_abgr = (clamp_u8(static_cast<int32_t>(ca + 0.5f)) << 24) |
                                                                (clamp_u8(static_cast<int32_t>(cb + 0.5f)) << 16) |
                                                                (clamp_u8(static_cast<int32_t>(cg + 0.5f)) << 8) |
                                                                clamp_u8(static_cast<int32_t>(cr + 0.5f));
                                                }
                                                fb_row[x + k] = combine_tex_func(tex_abgr, vert_abgr, p.tex_func, p.tex_env_color);
                                            }
                                            u_cur += du;
                                            v_cur += dv;
                                            if (!flat_col) {
                                                cr += p.dr_dx; cg += p.dg_dx; cb += p.db_dx; ca += p.dal_dx;
                                            }
                                        }
                                    } else if (!flat_col) {
                                        cr += p.dr_dx * 8.0f; cg += p.dg_dx * 8.0f; cb += p.db_dx * 8.0f; ca += p.dal_dx * 8.0f;
                                    }
                                    zf += p.dz_dx * 8.0f;
                                } else
#endif
                                for (int32_t px = x; px <= chunk_end; ++px) {
                                    const uint16_t z16 = static_cast<uint16_t>(std::clamp(zf, 0.0f, 65535.0f));
                                    if (!ztest || compare_func(p.ztest_func, z16, zb_row[px])) {
                                        if (ztest) zb_row[px] = z16;
                                        const uint32_t tex_abgr = sampler(u_cur, v_cur);
                                        uint32_t vert_abgr = p.const_abgr;
                                        if (!flat_col) {
                                            vert_abgr = (clamp_u8(static_cast<int32_t>(ca + 0.5f)) << 24) |
                                                        (clamp_u8(static_cast<int32_t>(cb + 0.5f)) << 16) |
                                                        (clamp_u8(static_cast<int32_t>(cg + 0.5f)) << 8) |
                                                        clamp_u8(static_cast<int32_t>(cr + 0.5f));
                                        }
                                        fb_row[px] = combine_tex_func(tex_abgr, vert_abgr, p.tex_func, p.tex_env_color);
                                    }
                                    zf += p.dz_dx;
                                    u_cur += du;
                                    v_cur += dv;
                                    if (!flat_col) {
                                        cr += p.dr_dx; cg += p.dg_dx; cb += p.db_dx; ca += p.dal_dx;
                                    }
                                }
                            } else {
                                for (int32_t px = x; px <= chunk_end; ++px) {
                                    const uint16_t z16 = static_cast<uint16_t>(std::clamp(zf, 0.0f, 65535.0f));
                                    if (!early_z || compare_func(p.ztest_func, z16, zb_row[px])) {
                                        uint32_t vert_abgr = p.const_abgr;
                                        if (!flat_col) {
                                            vert_abgr = (clamp_u8(static_cast<int32_t>(ca + 0.5f)) << 24) |
                                                        (clamp_u8(static_cast<int32_t>(cb + 0.5f)) << 16) |
                                                        (clamp_u8(static_cast<int32_t>(cg + 0.5f)) << 8) |
                                                        clamp_u8(static_cast<int32_t>(cr + 0.5f));
                                        }
                                        const uint32_t tex_abgr = sampler(u_cur, v_cur);
                                        const uint32_t frag = combine_tex_func(tex_abgr, vert_abgr, p.tex_func, p.tex_env_color);
                                        bool pass = true;
                                        if (atest) {
                                            const uint32_t a = ((frag >> 24) & 0xFFu) & p.alpha_test_mask;
                                            const uint32_t ref = static_cast<uint32_t>(p.alpha_test_ref) & p.alpha_test_mask;
                                            pass = compare_func(p.alpha_test_func, a, ref) &&
                                                   (!ztest || compare_func(p.ztest_func, z16, zb_row[px]));
                                        }
                                        if (pass) {
                                            if (ztest && !zmask) zb_row[px] = z16;
                                            write_hd_pixel(fb_row, px, frag, ablend, std_blend, p.alpha_blend, p.blend_fix_a, p.blend_fix_b);
                                        }
                                    }
                                    zf += p.dz_dx;
                                    u_cur += du;
                                    v_cur += dv;
                                    if (!flat_col) {
                                        cr += p.dr_dx; cg += p.dg_dx; cb += p.db_dx; ca += p.dal_dx;
                                    }
                                }
                            }
                            const float step = static_cast<float>(chunk_n + 1);
                            iw += p.diw_dx * step;
                            uw += p.duw_dx * step;
                            vw += p.dvw_dx * step;
                            x = chunk_end + 1;
                        }
                    };

                    if (bilinear) {
                        if (swizzled) {
                            if (t4) run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_bilerp<true, true>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                            else    run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_bilerp<true, false>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                        } else {
                            if (t4) run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_bilerp<false, true>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                            else    run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_bilerp<false, false>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                        }
                    } else {
                        if (swizzled) {
                            if (t4) run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_nearest<true, true>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                            else    run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_nearest<true, false>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                        } else {
                            if (t4) run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_nearest<false, true>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                            else    run_fast_clut_span([&](float u, float v) noexcept { return sample_hd_fast_clut_nearest<false, false>(p, clut, u, v, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap); });
                        }
                    }
                } else {
                    for (int32_t x = xs; x <= xe; ++x) {
                        const uint16_t z16 = static_cast<uint16_t>(std::clamp(zf, 0.0f, 65535.0f));
                        if (!early_z || compare_func(p.ztest_func, z16, zb_row[x])) {
                            uint32_t vert_abgr = p.const_abgr;
                            if (!flat_col) {
                                vert_abgr = (clamp_u8(static_cast<int32_t>(ca + 0.5f)) << 24) |
                                            (clamp_u8(static_cast<int32_t>(cb + 0.5f)) << 16) |
                                            (clamp_u8(static_cast<int32_t>(cg + 0.5f)) << 8) |
                                            clamp_u8(static_cast<int32_t>(cr + 0.5f));
                            }
                            uint32_t frag = vert_abgr;
                            if (use_tex) {
                                float u_tex = uw;
                                float v_tex = vw;
                                if (perspective && core::fmath::fabs_f(iw) > 1e-7f) {
                                    const float w_corr = 1.0f / iw;
                                    u_tex *= w_corr;
                                    v_tex *= w_corr;
                                }
                                const uint32_t tex_abgr = sample_hd_texture(
                                    mem, p, clut, u_tex, v_tex, row_bytes, tiles_per_row, c_shift, c_mask, c_start, c_wrap);
                                frag = combine_tex_func(tex_abgr, vert_abgr, p.tex_func, p.tex_env_color);
                            }

                            commit_hd_fragment_full(fb_row, zb_row, x, z16, frag, p, ztest, zmask, atest, ablend, std_blend);
                        }
                        zf += p.dz_dx;
                        iw += p.diw_dx;
                        uw += p.duw_dx;
                        vw += p.dvw_dx;
                        if (!flat_col) {
                            cr += p.dr_dx; cg += p.dg_dx; cb += p.db_dx; ca += p.dal_dx;
                        }
                    }
                }
            }

            row_e0 += p.b0; row_e1 += p.b1; row_e2 += p.b2;
            row_z += p.dz_dy;
            row_iw += p.diw_dy;
            row_uw += p.duw_dy;
            row_vw += p.dvw_dy;
            if (!flat_col) {
                row_r += p.dr_dy; row_g += p.dg_dy; row_b += p.db_dy; row_a += p.dal_dy;
            }
        }
    }
}

}  // namespace

void PspGe::flush_hd_for_present(core::PspMemory& mem) noexcept {
    if (hd_prim_count_ > 0u) {
        flush_hd_queue(mem, /*allow_async=*/false);
    }
    wait_hd_idle();
}

void PspGe::flush_hd_queue(core::PspMemory& mem, bool allow_async) noexcept {
    wait_hd_idle();
    if (!hd_ctx_ || hd_prim_count_ == 0u) {
        return;
    }
    if (hd_gpu_flush_fn_ != nullptr) {
        const uint32_t pcnt = hd_prim_count_;
        const uint32_t ccnt = hd_clut_count_;
        if (hd_gpu_flush_fn_(*hd_ctx_, hd_active_slot_, pcnt, ccnt, hd_w_, hd_h_, hd_gpu_user_)) {
            hd_prim_count_ = 0u;
            hd_clut_count_ = 0u;
            hd_clut_snap_dirty_ = true;
            return;
        }
    }
    hd_async_job_.mem = &mem;
    hd_async_job_.ctx = hd_ctx_;
    hd_async_job_.slot = hd_active_slot_;
    hd_async_job_.prim_count = hd_prim_count_;
    hd_async_job_.hd_height = hd_h_;

    // Run very tiny batches inline on the main thread to avoid unnecessary worker wakeups.
    if (hd_prim_count_ <= 2u) {
        uint64_t total_area = 0u;
        int32_t min_y = static_cast<int32_t>(hd_h_) - 1;
        int32_t max_y = 0;
        for (uint32_t i = 0u; i < hd_prim_count_; ++i) {
            const HdQueuedPrim& pr = hd_ctx_->prims[i];
            const int32_t w = std::max(0, static_cast<int32_t>(pr.max_x) - static_cast<int32_t>(pr.min_x) + 1);
            const int32_t h = std::max(0, static_cast<int32_t>(pr.max_y) - static_cast<int32_t>(pr.min_y) + 1);
            total_area += static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
            min_y = std::min<int32_t>(min_y, pr.min_y);
            max_y = std::max<int32_t>(max_y, pr.max_y);
        }
        if (total_area < 24576u) {
            const int32_t clamped_min = std::max<int32_t>(0, min_y);
            const int32_t clamped_max = std::min<int32_t>(static_cast<int32_t>(hd_h_) - 1, max_y);
            const uint32_t s0 = std::min<uint32_t>(
                kHdStrips - 1u, (static_cast<uint32_t>(clamped_min + 1) * kHdStrips - 1u) / hd_h_);
            const uint32_t s1 = std::min<uint32_t>(
                kHdStrips - 1u, (static_cast<uint32_t>(clamped_max + 1) * kHdStrips - 1u) / hd_h_);
            for (uint32_t s = s0; s <= s1; ++s) {
                hd_strip_worker(s, &hd_async_job_);
            }
            hd_prim_count_ = 0u;
            hd_clut_count_ = 0u;
            hd_clut_snap_dirty_ = true;
            return;
        }
    }

    hd_prim_count_ = 0u;
    hd_clut_count_ = 0u;
    hd_clut_snap_dirty_ = true;

    if (allow_async && platform::worker_pool_size() > 1u) {
        hd_async_pending_ = true;
        platform::parallel_for_async(kHdStrips, &hd_strip_worker, &hd_async_job_);
    } else {
        platform::parallel_for(kHdStrips, &hd_strip_worker, &hd_async_job_);
    }
}

bool PspGe::enqueue_hd_triangle(core::PspMemory& mem,
                                const uint8_t* tex_ptr,
                                uint32_t tex_limit,
                                const ScreenVertex& in0,
                                const ScreenVertex& in1,
                                const ScreenVertex& in2,
                                bool perspective,
                                bool is_2d) noexcept {
    if (!hd_ctx_) return false;
    const float scale = hd_scale_f_;
    ScreenVertex v0 = in0;
    ScreenVertex v1 = in1;
    ScreenVertex v2 = in2;
    v0.x *= scale; v0.y *= scale;
    v1.x *= scale; v1.y *= scale;
    v2.x *= scale; v2.y *= scale;

    float area = (v1.x - v0.x) * (v2.y - v0.y) - (v1.y - v0.y) * (v2.x - v0.x);
    if (core::fmath::fabs_f(area) < 1e-4f) {
        return true;
    }
    if (!is_2d && cull_enable_) {
        if ((front_face_ == 0u && area > 0.0f) || (front_face_ != 0u && area < 0.0f)) {
            return true;
        }
    }
    if (area < 0.0f) {
        std::swap(v1, v2);
        area = -area;
    }

    const int32_t psp_x1 = std::max(0, std::max(scissor_x1_, region_x1_));
    const int32_t psp_y1 = std::max(0, std::max(scissor_y1_, region_y1_));
    const int32_t psp_x2 = std::min<int32_t>(static_cast<int32_t>(kScreenWidth) - 1, std::min(scissor_x2_, region_x2_));
    const int32_t psp_y2 = std::min<int32_t>(static_cast<int32_t>(kScreenHeight) - 1, std::min(scissor_y2_, region_y2_));
    if (psp_x1 > psp_x2 || psp_y1 > psp_y2) {
        return true;
    }
    const int32_t clip_x1 = hd_x_edge(psp_x1);
    const int32_t clip_y1 = hd_y_edge(psp_y1);
    const int32_t clip_x2 = hd_x_edge(psp_x2 + 1) - 1;
    const int32_t clip_y2 = hd_y_edge(psp_y2 + 1) - 1;
    if (clip_x1 > clip_x2 || clip_y1 > clip_y2) {
        return true;
    }

    const int32_t min_x = std::max(clip_x1, static_cast<int32_t>(core::fmath::floor_f(std::min({v0.x, v1.x, v2.x}))));
    const int32_t max_x = std::min(clip_x2, static_cast<int32_t>(core::fmath::ceil_f(std::max({v0.x, v1.x, v2.x}))));
    const int32_t min_y = std::max(clip_y1, static_cast<int32_t>(core::fmath::floor_f(std::min({v0.y, v1.y, v2.y}))));
    const int32_t max_y = std::min(clip_y2, static_cast<int32_t>(core::fmath::ceil_f(std::max({v0.y, v1.y, v2.y}))));
    if (min_x > max_x || min_y > max_y) {
        return true;
    }

    (void)select_hd_slot(mem);
    if ((clear_mode_ & 1u) != 0u) {
        if (hd_prim_count_ >= HdRenderContext::kMaxPrims) {
            flush_hd_queue(mem);
        }
        HdQueuedPrim& cp = hd_ctx_->prims[hd_prim_count_++];
        cp = HdQueuedPrim{};
        cp.kind = 2u;
        cp.min_x = static_cast<int16_t>(min_x);
        cp.max_x = static_cast<int16_t>(max_x);
        cp.min_y = static_cast<int16_t>(min_y);
        cp.max_y = static_cast<int16_t>(max_y);
        cp.const_abgr = (clamp_u8(static_cast<int32_t>(in2.a + 0.5f)) << 24) |
                        (clamp_u8(static_cast<int32_t>(in2.b + 0.5f)) << 16) |
                        (clamp_u8(static_cast<int32_t>(in2.g + 0.5f)) << 8) |
                        clamp_u8(static_cast<int32_t>(in2.r + 0.5f));
        cp.clear_z16 = static_cast<uint16_t>(std::clamp(in2.z, 0.0f, 65535.0f));
        cp.flags2 = ((clear_mode_ & 0x100u) ? 0x20u : 0u) |
                    ((clear_mode_ & 0x200u) ? 0x40u : 0u) |
                    ((clear_mode_ & 0x400u) ? 0x80u : 0u);
        ++primitives_drawn_;
        return true;
    }

    ensure_vram_texture_resolved(mem);
    if (hd_prim_count_ >= HdRenderContext::kMaxPrims) {
        flush_hd_queue(mem);
    }

    const bool use_tex = texture_enable_;
    const uint16_t clut_snap = use_tex ? ensure_hd_clut_snapshot(mem) : 0u;
    HdQueuedPrim& p = hd_ctx_->prims[hd_prim_count_++];
    p.kind = 0u;

    const bool flat_col = (shade_mode_ == 0u) ||
                          (v0.r == v1.r && v1.r == v2.r &&
                           v0.g == v1.g && v1.g == v2.g &&
                           v0.b == v1.b && v1.b == v2.b &&
                           v0.a == v1.a && v1.a == v2.a);
    const bool bilinear = use_tex && ((tex_filter_ & 0x101u) != 0u);
    const uint32_t tex_fmt = tex_format_ & 0xFu;
    const uint32_t tw = tex_w_[0];
    const uint32_t th = tex_h_[0];
    const uint32_t bufw = (tex_bufw_[0] != 0u) ? tex_bufw_[0] : tw;
    const bool swizzled = (tex_mode_ & 1u) != 0u;
    const uint32_t bpp_bits = (tex_fmt == 4u) ? 4u : 8u;
    const uint32_t row_bytes = std::max(1u, (bufw * bpp_bits) >> 3);
    const uint32_t tiles_per_row = std::max(1u, row_bytes >> 4);
    const uint32_t max_tex_needed = swizzled ? (((th + 7u) >> 3) * tiles_per_row * 128u) : (th * row_bytes);
    const bool fast_clut = use_tex && (tex_ptr != nullptr) && (tex_fmt == 4u || tex_fmt == 5u) &&
                           (tw <= bufw) && (max_tex_needed <= tex_limit);
    const bool std_blend = alpha_blend_enable_ && ((alpha_blend_ & 0x7FFu) == 0x032u);

    p.flags = (use_tex ? 0x01u : 0u) |
              (perspective ? 0x02u : 0u) |
              (flat_col ? 0x04u : 0u) |
              (bilinear ? 0x08u : 0u) |
              (ztest_enable_ ? 0x10u : 0u) |
              (zmask_ ? 0x20u : 0u) |
              (alpha_test_enable_ ? 0x40u : 0u) |
              (alpha_blend_enable_ ? 0x80u : 0u);
    p.flags2 = (std_blend ? 0x01u : 0u) |
               (fast_clut ? 0x02u : 0u) |
               (swizzled ? 0x04u : 0u) |
               ((tex_wrap_ & 1u) ? 0x08u : 0u) |
               ((tex_wrap_ & 0x100u) ? 0x10u : 0u);
    p.tex_fmt = static_cast<uint8_t>(tex_fmt);
    p.ztest_func = static_cast<uint8_t>(ztest_func_);
    p.alpha_test_func = static_cast<uint8_t>(alpha_test_func_);
    p.alpha_test_ref = static_cast<uint8_t>(alpha_test_ref_);
    p.alpha_test_mask = static_cast<uint8_t>(alpha_test_mask_);
    p.min_x = static_cast<int16_t>(min_x);
    p.max_x = static_cast<int16_t>(max_x);
    p.min_y = static_cast<int16_t>(min_y);
    p.max_y = static_cast<int16_t>(max_y);
    p.tw = static_cast<uint16_t>(tw);
    p.th = static_cast<uint16_t>(th);
    p.bufw = static_cast<uint16_t>(bufw);
    p.clut_snap = clut_snap;
    p.tex_addr = tex_addr_[0];
    p.tex_ptr = tex_ptr;
    p.tex_limit = tex_limit;
    p.tex_func = tex_func_;
    p.tex_env_color = tex_env_color_;
    p.alpha_blend = alpha_blend_;
    p.blend_fix_a = blend_fix_a_;
    p.blend_fix_b = blend_fix_b_;
    p.clut_format = clut_format_;
    p.const_abgr = (clamp_u8(static_cast<int32_t>(in2.a + 0.5f)) << 24) |
                   (clamp_u8(static_cast<int32_t>(in2.b + 0.5f)) << 16) |
                   (clamp_u8(static_cast<int32_t>(in2.g + 0.5f)) << 8) |
                   clamp_u8(static_cast<int32_t>(in2.r + 0.5f));

    const float inv_area = 1.0f / area;
    const float a0 = v1.y - v2.y;
    const float b0 = v2.x - v1.x;
    const float a1 = v2.y - v0.y;
    const float b1 = v0.x - v2.x;
    const float a2 = v0.y - v1.y;
    const float b2 = v1.x - v0.x;

    const bool tl0 = (v1.y > v2.y) || (v1.y == v2.y && v1.x < v2.x);
    const bool tl1 = (v2.y > v0.y) || (v2.y == v0.y && v2.x < v0.x);
    const bool tl2 = (v0.y > v1.y) || (v0.y == v1.y && v0.x < v1.x);
    p.tl_mask = (tl0 ? 1u : 0u) | (tl1 ? 2u : 0u) | (tl2 ? 4u : 0u);

    const float start_x = static_cast<float>(min_x) + 0.5f;
    const float start_y = static_cast<float>(min_y) + 0.5f;
    p.a0 = a0; p.b0 = b0; p.e0_init = b0 * (start_y - v1.y) + a0 * (start_x - v1.x);
    p.a1 = a1; p.b1 = b1; p.e1_init = b1 * (start_y - v2.y) + a1 * (start_x - v2.x);
    p.a2 = a2; p.b2 = b2; p.e2_init = b2 * (start_y - v0.y) + a2 * (start_x - v0.x);

    const float w0 = p.e0_init * inv_area;
    const float w1 = p.e1_init * inv_area;
    const float w2 = p.e2_init * inv_area;

    p.z_init = w0 * v0.z + w1 * v1.z + w2 * v2.z;
    p.dz_dx = (a0 * v0.z + a1 * v1.z + a2 * v2.z) * inv_area;
    p.dz_dy = (b0 * v0.z + b1 * v1.z + b2 * v2.z) * inv_area;

    const float u0w = perspective ? v0.u * v0.inv_w : v0.u;
    const float u1w = perspective ? v1.u * v1.inv_w : v1.u;
    const float u2w = perspective ? v2.u * v2.inv_w : v2.u;
    const float v0w = perspective ? v0.v * v0.inv_w : v0.v;
    const float v1w = perspective ? v1.v * v1.inv_w : v1.v;
    const float v2w = perspective ? v2.v * v2.inv_w : v2.v;

    p.iw_init = w0 * v0.inv_w + w1 * v1.inv_w + w2 * v2.inv_w;
    p.diw_dx = (a0 * v0.inv_w + a1 * v1.inv_w + a2 * v2.inv_w) * inv_area;
    p.diw_dy = (b0 * v0.inv_w + b1 * v1.inv_w + b2 * v2.inv_w) * inv_area;

    p.uw_init = w0 * u0w + w1 * u1w + w2 * u2w;
    p.duw_dx = (a0 * u0w + a1 * u1w + a2 * u2w) * inv_area;
    p.duw_dy = (b0 * u0w + b1 * u1w + b2 * u2w) * inv_area;

    p.vw_init = w0 * v0w + w1 * v1w + w2 * v2w;
    p.dvw_dx = (a0 * v0w + a1 * v1w + a2 * v2w) * inv_area;
    p.dvw_dy = (b0 * v0w + b1 * v1w + b2 * v2w) * inv_area;

    if (!flat_col) {
        p.r_init = w0 * v0.r + w1 * v1.r + w2 * v2.r;
        p.dr_dx = (a0 * v0.r + a1 * v1.r + a2 * v2.r) * inv_area;
        p.dr_dy = (b0 * v0.r + b1 * v1.r + b2 * v2.r) * inv_area;
        p.g_init = w0 * v0.g + w1 * v1.g + w2 * v2.g;
        p.dg_dx = (a0 * v0.g + a1 * v1.g + a2 * v2.g) * inv_area;
        p.dg_dy = (b0 * v0.g + b1 * v1.g + b2 * v2.g) * inv_area;
        p.b_init = w0 * v0.b + w1 * v1.b + w2 * v2.b;
        p.db_dx = (a0 * v0.b + a1 * v1.b + a2 * v2.b) * inv_area;
        p.db_dy = (b0 * v0.b + b1 * v1.b + b2 * v2.b) * inv_area;
        p.al_init = w0 * v0.a + w1 * v1.a + w2 * v2.a;
        p.dal_dx = (a0 * v0.a + a1 * v1.a + a2 * v2.a) * inv_area;
        p.dal_dy = (b0 * v0.a + b1 * v1.a + b2 * v2.a) * inv_area;
    }

    p.pmsk_rgba = (pmska_ << 24) | (pmskc_ & 0x00FFFFFFu);
    p.stencil_test = (stencil_test_enable_ ? 0x08u : 0u) | (stencil_func_ & 7u) |
                     ((stencil_ref_ & 0xFFu) << 8) | ((stencil_mask_ & 0xFFu) << 16);
    p.stencil_op = (stencil_sfail_ & 7u) | ((stencil_zfail_ & 7u) << 8) | ((stencil_zpass_ & 7u) << 16);

    ++primitives_drawn_;
    return true;
}

bool PspGe::enqueue_hd_sprite(core::PspMemory& mem,
                              const uint8_t* tex_ptr,
                              uint32_t tex_limit,
                              const ScreenVertex& v0,
                              const ScreenVertex& v1) noexcept {
    if (!hd_ctx_) return false;
    const float scale = hd_scale_f_;
    const float fx0 = std::min(v0.x, v1.x) * scale;
    const float fx1 = std::max(v0.x, v1.x) * scale;
    const float fy0 = std::min(v0.y, v1.y) * scale;
    const float fy1 = std::max(v0.y, v1.y) * scale;

    const int32_t psp_x1 = std::max(0, std::max(scissor_x1_, region_x1_));
    const int32_t psp_y1 = std::max(0, std::max(scissor_y1_, region_y1_));
    const int32_t psp_x2 = std::min<int32_t>(static_cast<int32_t>(kScreenWidth) - 1, std::min(scissor_x2_, region_x2_));
    const int32_t psp_y2 = std::min<int32_t>(static_cast<int32_t>(kScreenHeight) - 1, std::min(scissor_y2_, region_y2_));
    if (psp_x1 > psp_x2 || psp_y1 > psp_y2) {
        return true;
    }
    const int32_t clip_x1 = hd_x_edge(psp_x1);
    const int32_t clip_y1 = hd_y_edge(psp_y1);
    const int32_t clip_x2 = hd_x_edge(psp_x2 + 1) - 1;
    const int32_t clip_y2 = hd_y_edge(psp_y2 + 1) - 1;

    const int32_t x0 = std::max(clip_x1, static_cast<int32_t>(core::fmath::floor_f(fx0)));
    const int32_t y0 = std::max(clip_y1, static_cast<int32_t>(core::fmath::floor_f(fy0)));
    const int32_t x1 = std::min(clip_x2 + 1, static_cast<int32_t>(core::fmath::floor_f(fx1)));
    const int32_t y1 = std::min(clip_y2 + 1, static_cast<int32_t>(core::fmath::floor_f(fy1)));
    if (x0 >= x1 || y0 >= y1) {
        return true;
    }

    (void)select_hd_slot(mem);
    if (hd_prim_count_ >= HdRenderContext::kMaxPrims) {
        flush_hd_queue(mem);
    }

    const uint32_t col = (clamp_u8(static_cast<int32_t>(v1.a + 0.5f)) << 24) |
                         (clamp_u8(static_cast<int32_t>(v1.b + 0.5f)) << 16) |
                         (clamp_u8(static_cast<int32_t>(v1.g + 0.5f)) << 8) |
                         clamp_u8(static_cast<int32_t>(v1.r + 0.5f));
    const uint16_t z16 = static_cast<uint16_t>(std::clamp(v1.z, 0.0f, 65535.0f));

    if ((clear_mode_ & 1u) != 0u) {
        HdQueuedPrim& p = hd_ctx_->prims[hd_prim_count_++];
        p = HdQueuedPrim{};
        p.kind = 2u;
        p.min_x = static_cast<int16_t>(x0);
        p.max_x = static_cast<int16_t>(x1 - 1);
        p.min_y = static_cast<int16_t>(y0);
        p.max_y = static_cast<int16_t>(y1 - 1);
        p.const_abgr = col;
        p.clear_z16 = z16;
        p.flags2 = ((clear_mode_ & 0x100u) ? 0x20u : 0u) |
                   ((clear_mode_ & 0x200u) ? 0x40u : 0u) |
                   ((clear_mode_ & 0x400u) ? 0x80u : 0u);
        ++primitives_drawn_;
        return true;
    }

    ensure_vram_texture_resolved(mem);
    const bool use_tex = texture_enable_;
    const uint16_t clut_snap = use_tex ? ensure_hd_clut_snapshot(mem) : 0u;
    HdQueuedPrim& p = hd_ctx_->prims[hd_prim_count_++];
    p.kind = 1u;

    const bool bilinear = use_tex && ((tex_filter_ & 0x101u) != 0u);
    const uint32_t tex_fmt = tex_format_ & 0xFu;
    const uint32_t tw = tex_w_[0];
    const uint32_t th = tex_h_[0];
    const uint32_t bufw = (tex_bufw_[0] != 0u) ? tex_bufw_[0] : tw;
    const bool swizzled = (tex_mode_ & 1u) != 0u;
    const uint32_t bpp_bits = (tex_fmt == 4u) ? 4u : 8u;
    const uint32_t row_bytes = std::max(1u, (bufw * bpp_bits) >> 3);
    const uint32_t tiles_per_row = std::max(1u, row_bytes >> 4);
    const uint32_t max_tex_needed = swizzled ? (((th + 7u) >> 3) * tiles_per_row * 128u) : (th * row_bytes);
    const bool fast_clut = use_tex && (tex_ptr != nullptr) && (tex_fmt == 4u || tex_fmt == 5u) &&
                           (tw <= bufw) && (max_tex_needed <= tex_limit);
    const bool std_blend = alpha_blend_enable_ && ((alpha_blend_ & 0x7FFu) == 0x032u);

    p.flags = (use_tex ? 0x01u : 0u) |
              0x04u |
              (bilinear ? 0x08u : 0u) |
              (ztest_enable_ ? 0x10u : 0u) |
              (zmask_ ? 0x20u : 0u) |
              (alpha_test_enable_ ? 0x40u : 0u) |
              (alpha_blend_enable_ ? 0x80u : 0u);
    p.flags2 = (std_blend ? 0x01u : 0u) |
               (fast_clut ? 0x02u : 0u) |
               (swizzled ? 0x04u : 0u) |
               ((tex_wrap_ & 1u) ? 0x08u : 0u) |
               ((tex_wrap_ & 0x100u) ? 0x10u : 0u);
    p.tex_fmt = static_cast<uint8_t>(tex_fmt);
    p.ztest_func = static_cast<uint8_t>(ztest_func_);
    p.alpha_test_func = static_cast<uint8_t>(alpha_test_func_);
    p.alpha_test_ref = static_cast<uint8_t>(alpha_test_ref_);
    p.alpha_test_mask = static_cast<uint8_t>(alpha_test_mask_);
    p.min_x = static_cast<int16_t>(x0);
    p.max_x = static_cast<int16_t>(x1 - 1);
    p.min_y = static_cast<int16_t>(y0);
    p.max_y = static_cast<int16_t>(y1 - 1);
    p.tw = static_cast<uint16_t>(tw);
    p.th = static_cast<uint16_t>(th);
    p.bufw = static_cast<uint16_t>(bufw);
    p.clut_snap = clut_snap;
    p.tex_addr = tex_addr_[0];
    p.tex_ptr = tex_ptr;
    p.tex_limit = tex_limit;
    p.tex_func = tex_func_;
    p.tex_env_color = tex_env_color_;
    p.alpha_blend = alpha_blend_;
    p.blend_fix_a = blend_fix_a_;
    p.blend_fix_b = blend_fix_b_;
    p.clut_format = clut_format_;
    p.const_abgr = col;
    p.clear_z16 = z16;

    const float u_left = (v0.x <= v1.x) ? v0.u : v1.u;
    const float u_right = (v0.x <= v1.x) ? v1.u : v0.u;
    const float v_top = (v0.y <= v1.y) ? v0.v : v1.v;
    const float v_bot = (v0.y <= v1.y) ? v1.v : v0.v;
    const float dx = std::max(1e-5f, fx1 - fx0);
    const float dy = std::max(1e-5f, fy1 - fy0);
    p.duw_dx = (u_right - u_left) / dx;
    p.dvw_dy = (v_bot - v_top) / dy;
    p.uw_init = u_left + ((static_cast<float>(x0) + 0.5f) - fx0) * p.duw_dx;
    p.vw_init = v_top + ((static_cast<float>(y0) + 0.5f) - fy0) * p.dvw_dy;
    p.tl_mask = 0u;
    if (use_tex && bilinear) {
        const float u_lo = std::min(u_left, u_right);
        const float u_hi = std::max(u_left, u_right);
        const float v_lo = std::min(v_top, v_bot);
        const float v_hi = std::max(v_top, v_bot);
        // Clamp bilinear 2x2 taps strictly inside the sprite's own texel sub-rect to eliminate
        // 2D font/UI texture-atlas bleed (vertical glyph seams and dashed sprite edge lines).
        if (u_lo >= 0.0f && u_hi <= static_cast<float>(tw) &&
            v_lo >= 0.0f && v_hi <= static_cast<float>(th)) {
            p.a0 = (u_hi - u_lo >= 1.0f) ? (u_lo + 0.5f) : ((u_lo + u_hi) * 0.5f);
            p.b0 = (u_hi - u_lo >= 1.0f) ? (u_hi - 0.5f) : ((u_lo + u_hi) * 0.5f);
            p.a1 = (v_hi - v_lo >= 1.0f) ? (v_lo + 0.5f) : ((v_lo + v_hi) * 0.5f);
            p.b1 = (v_hi - v_lo >= 1.0f) ? (v_hi - 0.5f) : ((v_lo + v_hi) * 0.5f);
            p.tl_mask = 0x80u;
        }
    }
    p.pmsk_rgba = (pmska_ << 24) | (pmskc_ & 0x00FFFFFFu);
    p.stencil_test = (stencil_test_enable_ ? 0x08u : 0u) | (stencil_func_ & 7u) |
                     ((stencil_ref_ & 0xFFu) << 8) | ((stencil_mask_ & 0xFFu) << 16);
    p.stencil_op = (stencil_sfail_ & 7u) | ((stencil_zfail_ & 7u) << 8) | ((stencil_zpass_ & 7u) << 16);

    ++primitives_drawn_;
    return true;
}

bool PspGe::try_enqueue_hd_2d_quad(core::PspMemory& mem,
                                   const uint8_t* tex_ptr,
                                   uint32_t tex_limit,
                                   const ScreenVertex& v0,
                                   const ScreenVertex& v1,
                                   const ScreenVertex& v2,
                                   const ScreenVertex& v3) noexcept {
    if (!hd_ctx_ || (clear_mode_ & 1u) != 0u) {
        return false;
    }
    if (color_test_enable_ && (color_test_func_ & 3u) == 0u) {
        return true;
    }
    if (v0.r != v1.r || v1.r != v2.r || v2.r != v3.r ||
        v0.g != v1.g || v1.g != v2.g || v2.g != v3.g ||
        v0.b != v1.b || v1.b != v2.b || v2.b != v3.b ||
        v0.a != v1.a || v1.a != v2.a || v2.a != v3.a ||
        (ztest_enable_ && (v0.z != v1.z || v1.z != v2.z || v2.z != v3.z))) {
        return false;
    }

    float x_start = 0.0f, x_end = 0.0f, y_start = 0.0f, y_end = 0.0f;
    float u_start = 0.0f, u_end = 0.0f, v_start = 0.0f, v_end = 0.0f;
    if (v0.y == v1.y && v2.y == v3.y && v0.x == v3.x && v1.x == v2.x &&
        (!texture_enable_ || (v0.v == v1.v && v2.v == v3.v && v0.u == v3.u && v1.u == v2.u))) {
        x_start = v0.x; x_end = v1.x;
        y_start = v0.y; y_end = v3.y;
        u_start = v0.u; u_end = v1.u;
        v_start = v0.v; v_end = v3.v;
    } else if (v0.x == v1.x && v2.x == v3.x && v0.y == v3.y && v1.y == v2.y &&
               (!texture_enable_ || (v0.u == v1.u && v2.u == v3.u && v0.v == v3.v && v1.v == v2.v))) {
        x_start = v0.x; x_end = v3.x;
        y_start = v0.y; y_end = v1.y;
        u_start = v0.u; u_end = v3.u;
        v_start = v0.v; v_end = v1.v;
    } else {
        return false;
    }

    if (x_start > x_end) {
        std::swap(x_start, x_end);
        std::swap(u_start, u_end);
    }
    if (y_start > y_end) {
        std::swap(y_start, y_end);
        std::swap(v_start, v_end);
    }

    const float scale = hd_scale_f_;
    const float fx0 = x_start * scale;
    const float fx1 = x_end * scale;
    const float fy0 = y_start * scale;
    const float fy1 = y_end * scale;
    const float dx = fx1 - fx0;
    const float dy = fy1 - fy0;
    if (dx < 1e-5f || dy < 1e-5f) {
        primitives_drawn_ += 2u;
        return true;
    }

    const int32_t psp_x1 = std::max(0, std::max(scissor_x1_, region_x1_));
    const int32_t psp_y1 = std::max(0, std::max(scissor_y1_, region_y1_));
    const int32_t psp_x2 = std::min<int32_t>(static_cast<int32_t>(kScreenWidth) - 1, std::min(scissor_x2_, region_x2_));
    const int32_t psp_y2 = std::min<int32_t>(static_cast<int32_t>(kScreenHeight) - 1, std::min(scissor_y2_, region_y2_));
    if (psp_x1 > psp_x2 || psp_y1 > psp_y2) {
        primitives_drawn_ += 2u;
        return true;
    }
    const int32_t clip_x1 = hd_x_edge(psp_x1);
    const int32_t clip_y1 = hd_y_edge(psp_y1);
    const int32_t clip_x2 = hd_x_edge(psp_x2 + 1) - 1;
    const int32_t clip_y2 = hd_y_edge(psp_y2 + 1) - 1;
    const int32_t x0 = std::max(clip_x1, static_cast<int32_t>(core::fmath::ceil_f(fx0 - 0.5f)));
    const int32_t x1 = std::min(clip_x2 + 1, static_cast<int32_t>(core::fmath::ceil_f(fx1 - 0.5f)));
    const int32_t y0 = std::max(clip_y1, static_cast<int32_t>(core::fmath::ceil_f(fy0 - 0.5f)));
    const int32_t y1 = std::min(clip_y2 + 1, static_cast<int32_t>(core::fmath::ceil_f(fy1 - 0.5f)));
    if (x0 >= x1 || y0 >= y1) {
        primitives_drawn_ += 2u;
        return true;
    }

    ScreenVertex sv0 = v0;
    ScreenVertex sv1 = v0;
    sv0.x = x_start; sv0.y = y_start; sv0.u = u_start; sv0.v = v_start;
    sv1.x = x_end;   sv1.y = y_end;   sv1.u = u_end;   sv1.v = v_end;
    (void)enqueue_hd_sprite(mem, tex_ptr, tex_limit, sv0, sv1);
    ++primitives_drawn_;  // 2 triangles total
    return true;
}

}  // namespace p5psp::gpu
