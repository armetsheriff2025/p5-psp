// Clean-room P5PSP PlayStation 5 Oberon RDNA2 (gfx1013) Compute Kernels.
// Compiled offline with LLVM 21:
//   clang -x cl -cl-std=CL2.0 -nogpulib --target=amdgcn-amd-amdhsa -mcpu=gfx1013 -mcode-object-version=4 -O3 -c

typedef unsigned int u32;
typedef unsigned long u64;

inline u32 ps5_tiled_dword_offset(u32 x, u32 y) {
    // Verified pixel-exact PS5 VideoOut 1920x1080 RGBA8 4x4 macro-tile addressing (64 KiB macro-tiles).
    const u32 y_blk = (y >> 7) * (15u << 16);
    const u32 y_xor = ((y << 4) & 0x30u) ^ ((y << 3) & 0x40u) ^ ((y << 8) & 0x1000u) ^ ((y << 9) & 0x4000u);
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

    const u32 ym = (y < (dst_h >> 1)) ? y : (dst_h - y);
    const u32 grad_r = 7u + (ym * 18u) / dst_h;
    const u32 grad_g = 11u + (ym * 32u) / dst_h;
    const u32 grad_b = 22u + (ym * 74u) / dst_h;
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

        const u32 y_norm = (y * 256u) / h_den;
        u32 vig = 212u;
        if (y_norm < 32u) {
            vig = 148u + (y_norm * 2u);
        } else if (y_norm > 110u) {
            const u32 drop = ((y_norm - 110u) * 164u) / 146u;
            vig = (212u > drop) ? (212u - drop) : 48u;
        }
        u32 lv = vig;
        if (x < 640u && y > 460u) {
            const u32 lfade = ((640u - x) * 35u) >> 9;
            lv = (lv > lfade + 38u) ? (lv - lfade) : 38u;
        }
        const u32 ilv = 256u - lv;
        const u32 r = (((col & 0xFFu) * lv) + (8u * ilv)) >> 8;
        const u32 g = ((((col >> 8) & 0xFFu) * lv) + (13u * ilv)) >> 8;
        const u32 b = ((((col >> 16) & 0xFFu) * lv) + (26u * ilv)) >> 8;
        col = 0xFF000000u | (b << 16) | (g << 8) | r;
    }

    if ((flags & 1u) != 0u && wave_lut != 0 && x < 1920u) {
        const float fy = (float)y;
        const float d1 = fy - wave_lut[x];
        const float h1 = wave_lut[1920u + x];
        if (d1 >= -4.0f && d1 <= h1) {
            if (d1 < 0.0f) {
                const u32 ea = (u32)((4.0f + d1) * 18.0f);
                col = add_glow_rgba(col, 130u, 210u, 255u, ea);
            } else {
                const float u = 1.0f - (d1 * wave_lut[3840u + x]);
                u32 a = (u32)((u * u) * 68.0f);
                if (d1 < 3.5f) a += (u32)((3.5f - d1) * 20.0f);
                col = add_glow_rgba(col, 58u, 158u, 255u, a);
            }
        }
        const float d2 = fy - wave_lut[5760u + x];
        const float h2 = wave_lut[7680u + x];
        if (d2 >= -4.0f && d2 <= h2) {
            if (d2 < 0.0f) {
                const u32 ea = (u32)((4.0f + d2) * 14.0f);
                col = add_glow_rgba(col, 180u, 145u, 255u, ea);
            } else {
                const float u = 1.0f - (d2 * wave_lut[9600u + x]);
                u32 a = (u32)((u * u) * 50.0f);
                if (d2 < 3.0f) a += (u32)((3.0f - d2) * 16.0f);
                col = add_glow_rgba(col, 128u, 92u, 255u, a);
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
// flags: bit 0 = bilinear filter (0 = crisp nearest), bit 1 = subtle CRT scanlines.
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

    u32 col = 0xFF000000u;
    if (x >= vp_x && x < (vp_x + vp_w) && y >= vp_y && y < (vp_y + vp_h)) {
        const u32 lx = x - vp_x;
        const u32 ly = y - vp_y;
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
    }
    dst_tiled[ps5_tiled_dword_offset(x, y)] = col;
}
