// Clean-room P5PSP PlayStation 5 Oberon RDNA2 (gfx1013) Compute Kernels.
// Compiled offline with LLVM 21:
//   clang -x cl -cl-std=CL2.0 -nogpulib --target=amdgcn-amd-amdhsa -mcpu=gfx1013 -mcode-object-version=4 -O3 -c

typedef unsigned int u32;
typedef unsigned long u64;

inline u32 ps5_tiled_dword_offset(u32 x, u32 y) {
    // Verified pixel-exact PS5 VideoOut 1920x1080 RGBA8 4x4 macro-tile addressing (64 KiB macro-tiles).
    // Matches y_tile_blk/y_tile_xor/g_x_blk/g_x_xor in src/platform/ps5/ps5_video_smoke.cpp.
    const u32 y_blk = (y >> 7) * (15u << 16);
    const u32 y_xor = ((y << 4) & 0x70u) ^ ((y << 5) & 0xF00u) ^ ((y << 9) & 0x1000u) ^ ((y << 8) & 0x4000u);
    const u32 x_blk = (x >> 7) << 16;
    const u32 x_xor = ((x << 2) & 0xCu) ^ ((x << 5) & 0x380u) ^ ((x << 4) & 0x400u) ^
                      ((x << 6) & 0x800u) ^ ((x << 9) & 0xA000u);
    return (y_blk + x_blk + (y_xor ^ x_xor)) >> 2;
}

inline u32 sample_bilinear_rgba(const global u32* src, u32 sw, u32 sh, u32 stride, u32 fx8, u32 fy8) {
    const u32 x0 = fx8 >> 8;
    const u32 y0 = fy8 >> 8;
    const u32 x1 = (x0 + 1u < sw) ? (x0 + 1u) : (sw - 1u);
    const u32 y1 = (y0 + 1u < sh) ? (y0 + 1u) : (sh - 1u);
    const u32 wx = fx8 & 0xFFu;
    const u32 wy = fy8 & 0xFFu;
    const u32 iwx = 256u - wx;
    const u32 iwy = 256u - wy;

    const u32 r0_off = y0 * stride;
    const u32 r1_off = y1 * stride;
    const u32 c00 = src[r0_off + x0];
    const u32 c10 = src[r0_off + x1];
    const u32 c01 = src[r1_off + x0];
    const u32 c11 = src[r1_off + x1];

    const u32 r0 = (((c00 & 0xFFu) * iwx) + ((c10 & 0xFFu) * wx)) >> 8;
    const u32 r1 = (((c01 & 0xFFu) * iwx) + ((c11 & 0xFFu) * wx)) >> 8;
    const u32 r = (r0 * iwy + r1 * wy) >> 8;

    const u32 g0 = ((((c00 >> 8) & 0xFFu) * iwx) + (((c10 >> 8) & 0xFFu) * wx)) >> 8;
    const u32 g1 = ((((c01 >> 8) & 0xFFu) * iwx) + (((c11 >> 8) & 0xFFu) * wx)) >> 8;
    const u32 g = (g0 * iwy + g1 * wy) >> 8;

    const u32 b0 = ((((c00 >> 16) & 0xFFu) * iwx) + (((c10 >> 16) & 0xFFu) * wx)) >> 8;
    const u32 b1 = ((((c01 >> 16) & 0xFFu) * iwx) + (((c11 >> 16) & 0xFFu) * wx)) >> 8;
    const u32 b = (b0 * iwy + b1 * wy) >> 8;

    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

inline u32 add_glow_rgba(u32 dst, u32 gr, u32 gg, u32 gb, u32 a) {
    u32 r = (dst & 0xFFu) + ((gr * a) >> 8);
    u32 g = ((dst >> 8) & 0xFFu) + ((gg * a) >> 8);
    u32 b = ((dst >> 16) & 0xFFu) + ((gb * a) >> 8);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

// Kernel 0: 1080p Console OS XMB Silk Waves + Crossfading PIC1.PNG Backdrop.
// wave_lut layout (6 * 1920 floats):
//   [0..1919]     wave1_y
//   [1920..3839]  wave1_h
//   [3840..5759]  wave1_inv_h
//   [5760..7679]  wave2_y
//   [7680..9599]  wave2_h
//   [9600..11519] wave2_inv_h
__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void xmb_backdrop_1080p(global u32* dst,
                               const global u32* pic_curr,
                               const global u32* pic_prev,
                               const global float* wave_lut,
                               u32 dst_w,
                               u32 dst_h,
                               u32 curr_w,
                               u32 curr_h,
                               u32 prev_w,
                               u32 prev_h,
                               u32 crossfade,
                               u32 flags) {
    const u32 x = __builtin_amdgcn_workgroup_id_x() * 8u + __builtin_amdgcn_workitem_id_x();
    const u32 y = __builtin_amdgcn_workgroup_id_y() * 8u + __builtin_amdgcn_workitem_id_y();
    if (x >= dst_w || y >= dst_h) return;

    // Custom Obsidian & Liquid Amber/Cyan Console OS backdrop gradient
    const u32 ym = (y < (dst_h >> 1)) ? y : (dst_h - y);
    const u32 grad_r = 7u + (ym * 13u) / dst_h;
    const u32 grad_g = 8u + (ym * 14u) / dst_h;
    const u32 grad_b = 13u + (ym * 24u) / dst_h;
    u32 col = 0xFF000000u | (grad_b << 16) | (grad_g << 8) | grad_r;

    const int has_curr = (pic_curr != 0 && curr_w > 1u && curr_h > 1u);
    const int has_prev = (pic_prev != 0 && prev_w > 1u && prev_h > 1u && crossfade < 255u);

    if (has_curr || has_prev) {
        const u32 w_den = dst_w - 1u;
        const u32 h_den = dst_h - 1u;
        u32 c_curr = col;
        if (has_curr) {
            const u32 fx = (x * ((curr_w - 1u) << 8)) / w_den;
            const u32 fy = (y * ((curr_h - 1u) << 8)) / h_den;
            c_curr = sample_bilinear_rgba(pic_curr, curr_w, curr_h, curr_w, fx, fy);
        }
        if (has_prev) {
            const u32 fx = (x * ((prev_w - 1u) << 8)) / w_den;
            const u32 fy = (y * ((prev_h - 1u) << 8)) / h_den;
            const u32 c_prev = sample_bilinear_rgba(pic_prev, prev_w, prev_h, prev_w, fx, fy);
            const u32 t = crossfade;
            const u32 it = 255u - t;
            const u32 r = (((c_prev & 0xFFu) * it) + ((c_curr & 0xFFu) * t)) >> 8;
            const u32 g = ((((c_prev >> 8) & 0xFFu) * it) + (((c_curr >> 8) & 0xFFu) * t)) >> 8;
            const u32 b = ((((c_prev >> 16) & 0xFFu) * it) + (((c_curr >> 16) & 0xFFu) * t)) >> 8;
            col = 0xFF000000u | (b << 16) | (g << 8) | r;
        } else {
            col = c_curr;
        }

        // Cinematic Bottom-Dock vignette: keep upper 55% PIC1 artwork vivid, fade lower stage into matte obsidian
        const u32 y_norm = (y * 256u) / h_den;
        u32 vig = 232u;
        if (y_norm < 26u) {
            vig = 160u + (y_norm * 72u) / 26u;
        } else if (y_norm > 134u) {
            const u32 drop = ((y_norm - 134u) * 198u) / 122u;
            vig = (232u > drop) ? (232u - drop) : 34u;
        }
        u32 lv = vig;
        if (x < 720u && y > 500u) {
            const u32 lfade = ((720u - x) * 28u) >> 9;
            lv = (lv > lfade + 30u) ? (lv - lfade) : 30u;
        }
        const u32 ilv = 256u - lv;
        const u32 r = (((col & 0xFFu) * lv) + (8u * ilv)) >> 8;
        const u32 g = ((((col >> 8) & 0xFFu) * lv) + (9u * ilv)) >> 8;
        const u32 b = ((((col >> 16) & 0xFFu) * lv) + (15u * ilv)) >> 8;
        col = 0xFF000000u | (b << 16) | (g << 8) | r;
    }

    // Dual-tone Liquid Amber & Electric Cyan RDNA2 aurora ribbons
    if ((flags & 1u) != 0u && wave_lut != 0 && x < 1920u) {
        const float fy = (float)y;
        const float d1 = fy - wave_lut[x];
        const float h1 = wave_lut[1920u + x];
        if (d1 >= -4.0f && d1 <= h1) {
            if (d1 < 0.0f) {
                const u32 ea = (u32)((4.0f + d1) * 16.0f);
                col = add_glow_rgba(col, 255u, 206u, 112u, ea);
            } else {
                const float u = 1.0f - (d1 * wave_lut[3840u + x]);
                u32 a = (u32)((u * u) * 56.0f);
                if (d1 < 3.5f) a += (u32)((3.5f - d1) * 18.0f);
                col = add_glow_rgba(col, 245u, 152u, 42u, a);
            }
        }
        const float d2 = fy - wave_lut[5760u + x];
        const float h2 = wave_lut[7680u + x];
        if (d2 >= -4.0f && d2 <= h2) {
            if (d2 < 0.0f) {
                const u32 ea = (u32)((4.0f + d2) * 14.0f);
                col = add_glow_rgba(col, 128u, 236u, 255u, ea);
            } else {
                const float u = 1.0f - (d2 * wave_lut[9600u + x]);
                u32 a = (u32)((u * u) * 44.0f);
                if (d2 < 3.0f) a += (u32)((3.0f - d2) * 15.0f);
                col = add_glow_rgba(col, 42u, 198u, 236u, a);
            }
        }
    }

    if ((flags & 2u) != 0u) {
        dst[ps5_tiled_dword_offset(x, y)] = col;
    } else {
        dst[y * dst_w + x] = col;
    }
}

// Kernel 1: Linear 1920x1080 RGBA8888 -> PS5 VideoOut 4x4 RDNA2-Tiled Blitter.
__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void blit_linear_to_ps5_tiled(global u32* dst_tiled,
                                     const global u32* src_linear,
                                     u32 dst_w,
                                     u32 dst_h) {
    const u32 x = __builtin_amdgcn_workgroup_id_x() * 8u + __builtin_amdgcn_workitem_id_x();
    const u32 y = __builtin_amdgcn_workgroup_id_y() * 8u + __builtin_amdgcn_workitem_id_y();
    if (x >= dst_w || y >= dst_h) return;
    dst_tiled[ps5_tiled_dword_offset(x, y)] = src_linear[y * dst_w + x];
}

// Kernel 2: Hardware-Accelerated PSP Gameplay Upscaler + Optional Scanlines -> PS5 VideoOut RDNA2-Tiled.
// flags: bit 0 = bilinear filter (0 = crisp nearest), bit 1 = subtle CRT scanlines,
//        bit 2 = viewport-only write (leave HUD border pixels untouched for 3X mode).
__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void psp_present_upscale_tiled(global u32* dst_tiled,
                                      const global u32* src_linear,
                                      u32 dst_w,
                                      u32 dst_h,
                                      u32 vp_x,
                                      u32 vp_y,
                                      u32 vp_w,
                                      u32 vp_h,
                                      u32 src_w,
                                      u32 src_h,
                                      u32 src_stride,
                                      u32 flags) {
    const u32 x = __builtin_amdgcn_workgroup_id_x() * 8u + __builtin_amdgcn_workitem_id_x();
    const u32 y = __builtin_amdgcn_workgroup_id_y() * 8u + __builtin_amdgcn_workitem_id_y();
    if (x >= dst_w || y >= dst_h) return;

    const int in_vp = (x >= vp_x && x < (vp_x + vp_w) && y >= vp_y && y < (vp_y + vp_h));
    if (!in_vp) {
        if ((flags & 4u) != 0u) return;
        dst_tiled[ps5_tiled_dword_offset(x, y)] = 0xFF000000u;
        return;
    }

    const u32 lx = x - vp_x;
    const u32 ly = y - vp_y;
    u32 col;
    if ((flags & 1u) != 0u && src_w > 1u && src_h > 1u) {
        const u32 fx8 = (lx * ((src_w - 1u) << 8)) / (vp_w - 1u);
        const u32 fy8 = (ly * ((src_h - 1u) << 8)) / (vp_h - 1u);
        col = sample_bilinear_rgba(src_linear, src_w, src_h, src_stride, fx8, fy8);
    } else {
        const u32 sx = (lx * src_w) / vp_w;
        const u32 sy = (ly * src_h) / vp_h;
        col = src_linear[sy * src_stride + sx] | 0xFF000000u;
    }
    if ((flags & 2u) != 0u && ((y & 3u) == 3u)) {
        const u32 r = ((col & 0xFFu) * 204u) >> 8;
        const u32 g = (((col >> 8) & 0xFFu) * 204u) >> 8;
        const u32 b = (((col >> 16) & 0xFFu) * 204u) >> 8;
        col = 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    dst_tiled[ps5_tiled_dword_offset(x, y)] = col;
}

// ============================================================================
// Kernel 3 (M5.3): Full PS5 RDNA2 (gfx1013) Hardware PSP GE Tile Rasterizer
// ============================================================================

typedef struct {
    // Packed 4-byte aligned metadata words matching PspGe::HdQueuedPrim byte-for-byte.
    // Using u32 avoids LLVM merging adjacent uchar fields into unaligned global_load_ushort
    // (offset:1 / offset:5), which silently truncates to 2-byte alignment on PS5 RDNA2 (gfx1013)!
    // meta0: [7:0]=kind, [15:8]=flags, [23:16]=flags2, [31:24]=tex_fmt
    // meta1: [7:0]=ztest_func, [15:8]=alpha_test_func, [23:16]=alpha_test_ref, [31:24]=alpha_test_mask
    u32 meta0;
    u32 meta1;

    short min_x;
    short max_x;
    short min_y;
    short max_y;

    ushort tw;
    ushort th;
    ushort bufw;
    ushort clut_snap;

    u64 tex_ptr;

    u32 tex_addr;
    u32 tex_limit;
    u32 tex_func;
    u32 tex_env_color;
    u32 alpha_blend;
    u32 blend_fix_a;
    u32 blend_fix_b;
    u32 clut_format;
    u32 const_abgr;
    // clear_z_and_tl: [15:0]=clear_z16, [23:16]=tl_mask, [31:24]=pad0
    u32 clear_z_and_tl;

    float a0, b0, e0_init;
    float a1, b1, e1_init;
    float a2, b2, e2_init;

    float z_init, dz_dx, dz_dy;
    float iw_init, diw_dx, diw_dy;
    float uw_init, duw_dx, duw_dy;
    float vw_init, dvw_dx, dvw_dy;
    float r_init, dr_dx, dr_dy;
    float g_init, dg_dx, dg_dy;
    float b_init, db_dx, db_dy;
    float al_init, dal_dx, dal_dy;
    u32 pad1;
} GpuHdPrim;

#define ALWAYS_INLINE __attribute__((always_inline)) inline

ALWAYS_INLINE u32 ge_clamp_u8_i(int v) {
    return (v <= 0) ? 0u : ((v >= 255) ? 255u : (u32)v);
}

ALWAYS_INLINE u32 ge_mul255(u32 a, u32 b) {
    const u32 t = a * b + 128u;
    return (t + (t >> 8)) >> 8;
}

ALWAYS_INLINE u32 ge_exp5(u32 v) { return (v << 3) | (v >> 2); }
ALWAYS_INLINE u32 ge_exp6(u32 v) { return (v << 2) | (v >> 4); }

ALWAYS_INLINE int ge_compare_func(u32 func, u32 a, u32 b) {
    switch (func & 7u) {
        case 0u: return 0;
        case 1u: return 1;
        case 2u: return a == b;
        case 3u: return a != b;
        case 4u: return a < b;
        case 5u: return a <= b;
        case 6u: return a > b;
        case 7u: return a >= b;
        default: return 1;
    }
}

ALWAYS_INLINE u32 ge_read_tex_u8(const global uchar* ptr, u32 limit, u32 off) {
    return (ptr != 0 && off < limit) ? (u32)ptr[off] : 0u;
}

ALWAYS_INLINE u32 ge_read_tex_u16(const global uchar* ptr, u32 limit, u32 off) {
    if (ptr == 0 || off + 2u > limit) return 0u;
    return (u32)ptr[off] | ((u32)ptr[off + 1u] << 8);
}

ALWAYS_INLINE u32 ge_read_tex_u32(const global uchar* ptr, u32 limit, u32 off) {
    if (ptr == 0 || off + 4u > limit) return 0u;
    return (u32)ptr[off] | ((u32)ptr[off + 1u] << 8) | ((u32)ptr[off + 2u] << 16) | ((u32)ptr[off + 3u] << 24);
}

ALWAYS_INLINE u32 ge_decode_dxt_color(u32 bits, u32 c0, u32 c1, u32 sx, u32 sy, int dxt1) {
    const u32 r0 = ge_exp5((c0 >> 11) & 0x1Fu);
    const u32 g0 = ge_exp6((c0 >> 5) & 0x3Fu);
    const u32 b0 = ge_exp5(c0 & 0x1Fu);
    const u32 r1 = ge_exp5((c1 >> 11) & 0x1Fu);
    const u32 g1 = ge_exp6((c1 >> 5) & 0x3Fu);
    const u32 b1 = ge_exp5(c1 & 0x1Fu);
    const u32 code = (bits >> ((sy * 4u + sx) * 2u)) & 3u;
    u32 r = 0u, g = 0u, b = 0u, a = 255u;
    if (code == 0u) {
        r = r0; g = g0; b = b0;
    } else if (code == 1u) {
        r = r1; g = g1; b = b1;
    } else if (!dxt1 || c0 > c1) {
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
            a = 0u;
        }
    }
    return (a << 24) | (b << 16) | (g << 8) | r;
}

ALWAYS_INLINE int ge_wrap_coord(int t, int tmax, int clamp_en) {
    if (clamp_en) {
        return (t < 0) ? 0 : ((t > tmax) ? tmax : t);
    }
    return t & tmax;
}

ALWAYS_INLINE u32 ge_sample_texel(const global GpuHdPrim* p, u32 meta0, const global u32* clut, int tx, int ty) {
    const int tw_max = (int)p->tw - 1;
    const int th_max = (int)p->th - 1;
    const u32 f2 = (meta0 >> 16) & 0xFFu;
    const u32 ux = (u32)ge_wrap_coord(tx, tw_max, (f2 & 0x08u) != 0u);
    const u32 uy = (u32)ge_wrap_coord(ty, th_max, (f2 & 0x10u) != 0u);
    const u32 bufw = (p->bufw != 0) ? (u32)p->bufw : (u32)p->tw;
    const global uchar* tptr = (const global uchar*)p->tex_ptr;
    const u32 tlim = p->tex_limit;
    const u32 tfmt = (meta0 >> 24) & 0xFFu;

    if (tfmt == 4u || tfmt == 5u) {
        const u32 bpp = (tfmt == 4u) ? 4u : 8u;
        const u32 row_bytes = ((bufw * bpp) >> 3);
        const u32 rb = (row_bytes > 0u) ? row_bytes : 1u;
        const u32 bx = (ux * bpp) >> 3;
        u32 boff;
        if ((f2 & 0x04u) != 0u) {
            const u32 tpr = (rb >> 4) > 0u ? (rb >> 4) : 1u;
            boff = ((((uy >> 3) * tpr + (bx >> 4)) << 7) + ((uy & 7u) << 4) + (bx & 15u));
        } else {
            boff = uy * rb + bx;
        }
        const u32 byte_v = ge_read_tex_u8(tptr, tlim, boff);
        const u32 idx = (tfmt == 4u) ? ((ux & 1u) ? (byte_v >> 4) : (byte_v & 0xFu)) : byte_v;
        const u32 cf = p->clut_format;
        const u32 ci = (((idx >> ((cf >> 2) & 0x1Fu)) & ((cf >> 8) & 0xFFu)) + (((cf >> 16) & 0x1Fu) << 4)) &
                       (((cf & 3u) == 3u) ? 0xFFu : 0x1FFu);
        return clut[ci];
    }

    if (tfmt >= 8u && tfmt <= 10u) {
        const u32 bpr = (bufw >> 2) > 0u ? (bufw >> 2) : 1u;
        const u32 bsz = (tfmt == 8u) ? 8u : 16u;
        const u32 off = ((uy >> 2) * bpr + (ux >> 2)) * bsz;
        const u32 sx = ux & 3u;
        const u32 sy = uy & 3u;
        const u32 bits = ge_read_tex_u32(tptr, tlim, off);
        const u32 c0 = ge_read_tex_u16(tptr, tlim, off + 4u);
        const u32 c1 = ge_read_tex_u16(tptr, tlim, off + 6u);
        if (tfmt == 8u) return ge_decode_dxt_color(bits, c0, c1, sx, sy, 1);
        const u32 rgb = ge_decode_dxt_color(bits, c0, c1, sx, sy, 0) & 0x00FFFFFFu;
        u32 alpha = 255u;
        if (tfmt == 9u) {
            const u32 arow = ge_read_tex_u16(tptr, tlim, off + 8u + sy * 2u);
            alpha = ((arow >> (sx * 4u)) & 0xFu) * 17u;
        } else {
            const u32 alo = ge_read_tex_u32(tptr, tlim, off + 8u);
            const u32 ahi = ge_read_tex_u32(tptr, tlim, off + 12u);
            const u64 abits = ((u64)(ahi & 0xFFFFu) << 32) | (u64)alo;
            const u32 a0 = (ahi >> 16) & 0xFFu;
            const u32 a1 = (ahi >> 24) & 0xFFu;
            const u32 ac = (u32)((abits >> ((sy * 4u + sx) * 3u)) & 7u);
            if (ac == 0u) alpha = a0;
            else if (ac == 1u) alpha = a1;
            else if (a0 > a1) alpha = ((8u - ac) * a0 + (ac - 1u) * a1) / 7u;
            else if (ac == 6u) alpha = 0u;
            else if (ac == 7u) alpha = 255u;
            else alpha = ((6u - ac) * a0 + (ac - 1u) * a1) / 5u;
        }
        return (alpha << 24) | rgb;
    }

    const u32 fmt = tfmt & 7u;
    const u32 bpp = (fmt == 3u || fmt == 7u) ? 32u : 16u;
    const u32 rb = ((bufw * bpp) >> 3) > 0u ? ((bufw * bpp) >> 3) : 1u;
    const u32 bx = (ux * bpp) >> 3;
    u32 boff;
    if ((f2 & 0x04u) != 0u) {
        const u32 tpr = (rb >> 4) > 0u ? (rb >> 4) : 1u;
        boff = ((((uy >> 3) * tpr + (bx >> 4)) << 7) + ((uy & 7u) << 4) + (bx & 15u));
    } else {
        boff = uy * rb + bx;
    }
    if (fmt == 0u) {
        const u32 w = ge_read_tex_u16(tptr, tlim, boff);
        return 0xFF000000u | (ge_exp5((w >> 11) & 0x1Fu) << 16) | (ge_exp6((w >> 5) & 0x3Fu) << 8) | ge_exp5(w & 0x1Fu);
    }
    if (fmt == 1u) {
        const u32 w = ge_read_tex_u16(tptr, tlim, boff);
        return ((w & 0x8000u) ? 0xFF000000u : 0u) | (ge_exp5((w >> 10) & 0x1Fu) << 16) |
               (ge_exp5((w >> 5) & 0x1Fu) << 8) | ge_exp5(w & 0x1Fu);
    }
    if (fmt == 2u) {
        const u32 w = ge_read_tex_u16(tptr, tlim, boff);
        return ((((w >> 12) & 0xFu) * 17u) << 24) | ((((w >> 8) & 0xFu) * 17u) << 16) |
               ((((w >> 4) & 0xFu) * 17u) << 8) | ((w & 0xFu) * 17u);
    }
    if (fmt == 3u) {
        return ge_read_tex_u32(tptr, tlim, boff);
    }
    const u32 idx = (fmt == 6u) ? ge_read_tex_u16(tptr, tlim, boff) : ge_read_tex_u32(tptr, tlim, boff);
    const u32 cf = p->clut_format;
    const u32 ci = (((idx >> ((cf >> 2) & 0x1Fu)) & ((cf >> 8) & 0xFFu)) + (((cf >> 16) & 0x1Fu) << 4)) &
                   (((cf & 3u) == 3u) ? 0xFFu : 0x1FFu);
    return clut[ci];
}

ALWAYS_INLINE u32 ge_sample_texture(const global GpuHdPrim* p, u32 meta0, const global u32* clut, float u_tex, float v_tex) {
    const int bilinear = (((meta0 >> 8) & 0xFFu) & 0x08u) != 0u;
    const float uf = bilinear ? (u_tex - 0.5f) : u_tex;
    const float vf = bilinear ? (v_tex - 0.5f) : v_tex;
    const float fl_u = __builtin_floorf(uf);
    const float fl_v = __builtin_floorf(vf);
    const int tx0 = (int)fl_u;
    const int ty0 = (int)fl_v;
    if (!bilinear) {
        return ge_sample_texel(p, meta0, clut, tx0, ty0);
    }
    int fx_i = (int)((uf - fl_u) * 256.0f);
    int fy_i = (int)((vf - fl_v) * 256.0f);
    const u32 fx = (fx_i < 0) ? 0u : ((fx_i > 256) ? 256u : (u32)fx_i);
    const u32 fy = (fy_i < 0) ? 0u : ((fy_i > 256) ? 256u : (u32)fy_i);
    const u32 ifx = 256u - fx;
    const u32 ify = 256u - fy;
    u32 acc_r = 0u, acc_g = 0u, acc_b = 0u, acc_a = 0u;
    for (u32 tap = 0u; tap < 4u; ++tap) {
        const int sx = tx0 + (int)(tap & 1u);
        const int sy = ty0 + (int)(tap >> 1);
        const u32 c = ge_sample_texel(p, meta0, clut, sx, sy);
        const u32 w = ((tap & 1u) ? fx : ifx) * ((tap >> 1) ? fy : ify);
        acc_r += (c & 0xFFu) * w;
        acc_g += ((c >> 8) & 0xFFu) * w;
        acc_b += ((c >> 16) & 0xFFu) * w;
        acc_a += ((c >> 24) & 0xFFu) * w;
    }
    return ((acc_a >> 16) << 24) | ((acc_b >> 16) << 16) | ((acc_g >> 16) << 8) | (acc_r >> 16);
}

ALWAYS_INLINE u32 ge_combine_tex_func(u32 tex_abgr, u32 vert_abgr, u32 tex_func, u32 tex_env) {
    const u32 txf = tex_func & 7u;
    const int tcc = (tex_func & 0x100u) != 0u;
    const int cd = (tex_func & 0x10000u) != 0u;
    if (!cd) {
        if (txf == 3u) return tcc ? tex_abgr : ((tex_abgr & 0x00FFFFFFu) | (vert_abgr & 0xFF000000u));
        if (txf == 0u && vert_abgr == 0xFFFFFFFFu) return tcc ? tex_abgr : (tex_abgr | 0xFF000000u);
    }
    const u32 tr = tex_abgr & 0xFFu, tg = (tex_abgr >> 8) & 0xFFu, tb = (tex_abgr >> 16) & 0xFFu, ta = (tex_abgr >> 24) & 0xFFu;
    const u32 vr = vert_abgr & 0xFFu, vg = (vert_abgr >> 8) & 0xFFu, vb = (vert_abgr >> 16) & 0xFFu, va = (vert_abgr >> 24) & 0xFFu;
    u32 r = vr, g = vg, b = vb, a = va;
    if (txf == 0u) {
        r = ge_mul255(tr, vr); g = ge_mul255(tg, vg); b = ge_mul255(tb, vb);
        a = tcc ? ge_mul255(ta, va) : va;
    } else if (txf == 1u) {
        if (!tcc) { r = tr; g = tg; b = tb; }
        else {
            const u32 ita = 255u - ta;
            r = ge_mul255(vr, ita) + ge_mul255(tr, ta);
            g = ge_mul255(vg, ita) + ge_mul255(tg, ta);
            b = ge_mul255(vb, ita) + ge_mul255(tb, ta);
        }
        a = va;
    } else if (txf == 2u) {
        const u32 er = tex_env & 0xFFu, eg = (tex_env >> 8) & 0xFFu, eb = (tex_env >> 16) & 0xFFu;
        r = ge_mul255(vr, 255u - tr) + ge_mul255(er, tr);
        g = ge_mul255(vg, 255u - tg) + ge_mul255(eg, tg);
        b = ge_mul255(vb, 255u - tb) + ge_mul255(eb, tb);
        a = tcc ? ge_mul255(ta, va) : va;
    } else if (txf == 3u) {
        r = tr; g = tg; b = tb; a = tcc ? ta : va;
    } else if (txf == 4u) {
        r = (tr + vr > 255u) ? 255u : (tr + vr);
        g = (tg + vg > 255u) ? 255u : (tg + vg);
        b = (tb + vb > 255u) ? 255u : (tb + vb);
        a = tcc ? ge_mul255(ta, va) : va;
    } else {
        r = tr; g = tg; b = tb; a = tcc ? ta : va;
    }
    if (cd) {
        r = (r << 1) > 255u ? 255u : (r << 1);
        g = (g << 1) > 255u ? 255u : (g << 1);
        b = (b << 1) > 255u ? 255u : (b << 1);
    }
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    if (a > 255u) a = 255u;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

ALWAYS_INLINE u32 ge_blend_factor_rgb(u32 factor, int is_src, u32 sr, u32 sg, u32 sb, u32 sa, u32 dr, u32 dg, u32 db, u32 da, u32 fix) {
    u32 fr, fg, fb;
    switch (factor & 0xFu) {
        case 0u: fr = is_src ? dr : sr; fg = is_src ? dg : sg; fb = is_src ? db : sb; break;
        case 1u: fr = 255u - (is_src ? dr : sr); fg = 255u - (is_src ? dg : sg); fb = 255u - (is_src ? db : sb); break;
        case 2u: fr = fg = fb = sa; break;
        case 3u: fr = fg = fb = 255u - sa; break;
        case 4u: fr = fg = fb = da; break;
        case 5u: fr = fg = fb = 255u - da; break;
        case 6u: { u32 v = (sa << 1) > 255u ? 255u : (sa << 1); fr = fg = fb = v; break; }
        case 7u: { u32 v = 255u - ((sa << 1) > 255u ? 255u : (sa << 1)); fr = fg = fb = v; break; }
        case 8u: { u32 v = (da << 1) > 255u ? 255u : (da << 1); fr = fg = fb = v; break; }
        case 9u: { u32 v = 255u - ((da << 1) > 255u ? 255u : (da << 1)); fr = fg = fb = v; break; }
        default: fr = fix & 0xFFu; fg = (fix >> 8) & 0xFFu; fb = (fix >> 16) & 0xFFu; break;
    }
    return (fb << 16) | (fg << 8) | fr;
}

ALWAYS_INLINE u32 ge_apply_alpha_blend(u32 src, u32 dst, int std_blend, u32 blend_reg, u32 fix_a, u32 fix_b) {
    const u32 sa = (src >> 24) & 0xFFu;
    if (std_blend) {
        if (sa == 0u) return dst;
        if (sa == 255u) return src;
        const u32 isa = 255u - sa;
        const u32 rr = ge_mul255(src & 0xFFu, sa) + ge_mul255(dst & 0xFFu, isa);
        const u32 rg = ge_mul255((src >> 8) & 0xFFu, sa) + ge_mul255((dst >> 8) & 0xFFu, isa);
        const u32 rb = ge_mul255((src >> 16) & 0xFFu, sa) + ge_mul255((dst >> 16) & 0xFFu, isa);
        return (sa << 24) | ((rb > 255u ? 255u : rb) << 16) | ((rg > 255u ? 255u : rg) << 8) | (rr > 255u ? 255u : rr);
    }
    const u32 sr = src & 0xFFu, sg = (src >> 8) & 0xFFu, sb = (src >> 16) & 0xFFu;
    const u32 dr = dst & 0xFFu, dg = (dst >> 8) & 0xFFu, db = (dst >> 16) & 0xFFu, da = (dst >> 24) & 0xFFu;
    const u32 op = (blend_reg >> 8) & 7u;
    if (op == 3u) return (sa << 24) | ((sb < db ? sb : db) << 16) | ((sg < dg ? sg : dg) << 8) | (sr < dr ? sr : dr);
    if (op == 4u) return (sa << 24) | ((sb > db ? sb : db) << 16) | ((sg > dg ? sg : dg) << 8) | (sr > dr ? sr : dr);
    if (op == 5u) {
        return (sa << 24) | ((sb >= db ? (sb - db) : (db - sb)) << 16) |
               ((sg >= dg ? (sg - dg) : (dg - sg)) << 8) | (sr >= dr ? (sr - dr) : (dr - sr));
    }
    const u32 sf = ge_blend_factor_rgb(blend_reg & 0xFu, 1, sr, sg, sb, sa, dr, dg, db, da, fix_a);
    const u32 df = ge_blend_factor_rgb((blend_reg >> 4) & 0xFu, 0, sr, sg, sb, sa, dr, dg, db, da, fix_b);
    const int tsr = (int)ge_mul255(sr, sf & 0xFFu);
    const int tsg = (int)ge_mul255(sg, (sf >> 8) & 0xFFu);
    const int tsb = (int)ge_mul255(sb, (sf >> 16) & 0xFFu);
    const int tdr = (int)ge_mul255(dr, df & 0xFFu);
    const int tdg = (int)ge_mul255(dg, (df >> 8) & 0xFFu);
    const int tdb = (int)ge_mul255(db, (df >> 16) & 0xFFu);
    int rr, rg, rb;
    if (op == 1u) { rr = tsr - tdr; rg = tsg - tdg; rb = tsb - tdb; }
    else if (op == 2u) { rr = tdr - tsr; rg = tdg - tsg; rb = tdb - tsb; }
    else { rr = tsr + tdr; rg = tsg + tdg; rb = tsb + tdb; }
    return (sa << 24) | (ge_clamp_u8_i(rb) << 16) | (ge_clamp_u8_i(rg) << 8) | ge_clamp_u8_i(rr);
}

__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void ge_rasterize_hd_tiles(global u32* fb,
                                  global ushort* zb,
                                  const global GpuHdPrim* prims,
                                  const global u32* cluts,
                                  u32 prim_count,
                                  u32 dst_w,
                                  u32 dst_h,
                                  u32 fb_stride) {
    const u32 lx = __builtin_amdgcn_workitem_id_x();
    const u32 ly = __builtin_amdgcn_workitem_id_y();
    const u32 lid = (ly << 3) | lx;
    const u32 tile_x0 = __builtin_amdgcn_workgroup_id_x() * 8u;
    const u32 tile_y0 = __builtin_amdgcn_workgroup_id_y() * 8u;
    const int tx0 = (int)tile_x0;
    const int ty0 = (int)tile_y0;
    const int tx1 = tx0 + 7;
    const int ty1 = ty0 + 7;

    const u32 px = tile_x0 + lx;
    const u32 py = tile_y0 + ly;
    const int in_bounds = (px < dst_w && py < dst_h);
    const u32 pix_idx = py * fb_stride + px;

    u32 cur_col = in_bounds ? fb[pix_idx] : 0u;
    u32 cur_z = in_bounds ? (u32)zb[pix_idx] : 0u;

    local uint l_mask[2];
    local ushort l_list[64];
    local uint l_cnt;

    for (u32 base = 0u; base < prim_count; base += 64u) {
        if (lid < 2u) l_mask[lid] = 0u;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __builtin_amdgcn_s_barrier();
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        const u32 pi = base + lid;
        if (pi < prim_count) {
            const global GpuHdPrim* bp = prims + pi;
            if ((int)bp->max_x >= tx0 && (int)bp->min_x <= tx1 &&
                (int)bp->max_y >= ty0 && (int)bp->min_y <= ty1) {
                __sync_fetch_and_or(&l_mask[lid >> 5], 1u << (lid & 31u));
            }
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __builtin_amdgcn_s_barrier();
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        if (lid == 0u) {
            u32 c = 0u;
            u32 m0 = l_mask[0];
            while (m0 != 0u) {
                const u32 b = (u32)__builtin_ctz(m0);
                l_list[c++] = (ushort)(base + b);
                m0 &= (m0 - 1u);
            }
            u32 m1 = l_mask[1];
            while (m1 != 0u) {
                const u32 b = (u32)__builtin_ctz(m1);
                l_list[c++] = (ushort)(base + 32u + b);
                m1 &= (m1 - 1u);
            }
            l_cnt = c;
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __builtin_amdgcn_s_barrier();
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        const u32 cnt = l_cnt;
        if (cnt == 0u) continue;

        if (in_bounds) {
            const int ipx = (int)px;
            const int ipy = (int)py;
            for (u32 k = 0u; k < cnt; ++k) {
                const global GpuHdPrim* p = prims + (u32)l_list[k];
                if (ipx < (int)p->min_x || ipx > (int)p->max_x || ipy < (int)p->min_y || ipy > (int)p->max_y) {
                    continue;
                }
                const u32 meta0 = p->meta0;
                const u32 kind = meta0 & 0xFFu;
                const u32 fl = (meta0 >> 8) & 0xFFu;
                const u32 f2 = (meta0 >> 16) & 0xFFu;
                const u32 cz_tl = p->clear_z_and_tl;
                if (kind == 2u) {
                    const u32 cmask = ((f2 & 0x20u) ? 0x00FFFFFFu : 0u) | ((f2 & 0x40u) ? 0xFF000000u : 0u);
                    if (cmask != 0u) {
                        cur_col = (cur_col & ~cmask) | (p->const_abgr & cmask);
                    }
                    if ((f2 & 0x80u) != 0u) {
                        cur_z = cz_tl & 0xFFFFu;
                    }
                    continue;
                }

                const u32 meta1 = p->meta1;
                const u32 ztest_func = meta1 & 0xFFu;
                const int use_tex = (fl & 0x01u) != 0u;
                const int ztest = (fl & 0x10u) != 0u;
                const int zmask = (fl & 0x20u) != 0u;
                const int atest = (fl & 0x40u) != 0u;
                const int ablend = (fl & 0x80u) != 0u;
                const int std_blend = (f2 & 0x01u) != 0u;

                const float dx = (float)(ipx - (int)p->min_x);
                const float dy = (float)(ipy - (int)p->min_y);

                u32 z16;
                u32 vert_abgr;
                float u_tex = 0.0f;
                float v_tex = 0.0f;

                if (kind == 1u) {
                    z16 = cz_tl & 0xFFFFu;
                    if (ztest && !atest && !ge_compare_func(ztest_func, z16, cur_z)) {
                        continue;
                    }
                    vert_abgr = p->const_abgr;
                    if (use_tex) {
                        u_tex = p->uw_init + dx * p->duw_dx;
                        v_tex = p->vw_init + dy * p->dvw_dy;
                    }
                } else {
                    const float e0 = p->e0_init + dx * p->a0 + dy * p->b0;
                    const float e1 = p->e1_init + dx * p->a1 + dy * p->b1;
                    const float e2 = p->e2_init + dx * p->a2 + dy * p->b2;
                    const u32 tlm = (cz_tl >> 16) & 0xFFu;
                    if (((tlm & 1u) ? (e0 < 0.0f) : (e0 <= 0.0f)) ||
                        ((tlm & 2u) ? (e1 < 0.0f) : (e1 <= 0.0f)) ||
                        ((tlm & 4u) ? (e2 < 0.0f) : (e2 <= 0.0f))) {
                        continue;
                    }
                    float zf = p->z_init + dx * p->dz_dx + dy * p->dz_dy;
                    if (zf < 0.0f) zf = 0.0f;
                    if (zf > 65535.0f) zf = 65535.0f;
                    z16 = (u32)(int)zf;
                    if (ztest && !atest && !ge_compare_func(ztest_func, z16, cur_z)) {
                        continue;
                    }
                    if ((fl & 0x04u) != 0u) {
                        vert_abgr = p->const_abgr;
                    } else {
                        const u32 r = ge_clamp_u8_i((int)(p->r_init + dx * p->dr_dx + dy * p->dr_dy + 0.5f));
                        const u32 g = ge_clamp_u8_i((int)(p->g_init + dx * p->dg_dx + dy * p->dg_dy + 0.5f));
                        const u32 b = ge_clamp_u8_i((int)(p->b_init + dx * p->db_dx + dy * p->db_dy + 0.5f));
                        const u32 a = ge_clamp_u8_i((int)(p->al_init + dx * p->dal_dx + dy * p->dal_dy + 0.5f));
                        vert_abgr = (a << 24) | (b << 16) | (g << 8) | r;
                    }
                    if (use_tex) {
                        u_tex = p->uw_init + dx * p->duw_dx + dy * p->duw_dy;
                        v_tex = p->vw_init + dx * p->dvw_dx + dy * p->dvw_dy;
                        if ((fl & 0x02u) != 0u) {
                            const float iw = p->iw_init + dx * p->diw_dx + dy * p->diw_dy;
                            if (__builtin_fabsf(iw) > 1e-7f) {
                                const float w_corr = 1.0f / iw;
                                u_tex *= w_corr;
                                v_tex *= w_corr;
                            }
                        }
                    }
                }

                u32 frag = vert_abgr;
                if (use_tex) {
                    const global u32* clut = cluts + ((u32)p->clut_snap << 9);
                    const u32 tex_abgr = ge_sample_texture(p, meta0, clut, u_tex, v_tex);
                    frag = ge_combine_tex_func(tex_abgr, vert_abgr, p->tex_func, p->tex_env_color);
                }

                if (atest) {
                    const u32 atest_func = (meta1 >> 8) & 0xFFu;
                    const u32 atest_ref = (meta1 >> 16) & 0xFFu;
                    const u32 am = (meta1 >> 24) & 0xFFu;
                    const u32 fa = ((frag >> 24) & 0xFFu) & am;
                    const u32 ref = atest_ref & am;
                    if (!ge_compare_func(atest_func, fa, ref)) {
                        continue;
                    }
                    if (ztest && !ge_compare_func(ztest_func, z16, cur_z)) {
                        continue;
                    }
                }

                if (ztest && !zmask) {
                    cur_z = z16;
                }
                cur_col = ablend ? ge_apply_alpha_blend(frag, cur_col, std_blend, p->alpha_blend, p->blend_fix_a, p->blend_fix_b)
                                 : frag;
            }
        }
    }

    if (in_bounds) {
        fb[pix_idx] = cur_col;
        zb[pix_idx] = (ushort)cur_z;
    }
}
