// Clean-room P5PSP PlayStation 5 Oberon RDNA2 (gfx1013) Compute Kernels.
// Compiled offline with LLVM 21:
//   clang -x cl -cl-std=CL2.0 -nogpulib --target=amdgcn-amd-amdhsa -mcpu=gfx1013 -mcode-object-version=4 -O3 -c

typedef unsigned int u32;
typedef unsigned long u64;

inline u32 ps5_tiled_dword_offset_w(u32 x, u32 y, u32 dst_w) {
    // Verified pixel-exact PS5 VideoOut RGBA8 4x4 macro-tile addressing (64 KiB = 128x128 macro-tiles).
    // Supports both 1920x1080 (15 tiles/row) and Native 4K 3840x2160 (30 tiles/row).
    const u32 tiles_x = dst_w >> 7;
    const u32 y_blk = (y >> 7) * (tiles_x << 16);
    const u32 y_xor = ((y << 4) & 0x70u) ^ ((y << 5) & 0xF00u) ^ ((y << 9) & 0x1000u) ^ ((y << 8) & 0x4000u);
    const u32 x_blk = (x >> 7) << 16;
    const u32 x_xor = ((x << 2) & 0xCu) ^ ((x << 5) & 0x380u) ^ ((x << 4) & 0x400u) ^
                      ((x << 6) & 0x800u) ^ ((x << 9) & 0xA000u);
    return (y_blk + x_blk + (y_xor ^ x_xor)) >> 2;
}

inline u32 ps5_tiled_dword_offset(u32 x, u32 y) {
    return ps5_tiled_dword_offset_w(x, y, 1920u);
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
                               u32 flags,
                               u32 accent1_rgb,
                               u32 accent2_rgb,
                               float cam_zoom,
                               float cam_pan_x) {
    const u32 x = __builtin_amdgcn_workgroup_id_x() * 8u + __builtin_amdgcn_workitem_id_x();
    const u32 y = __builtin_amdgcn_workgroup_id_y() * 8u + __builtin_amdgcn_workitem_id_y();
    if (x >= dst_w || y >= dst_h) return;

    // Sleek PS5 deep slate-charcoal fallback gradient
    const u32 ym = (y < (dst_h >> 1)) ? y : (dst_h - y);
    const u32 grad_r = 9u + (ym * 10u) / dst_h;
    const u32 grad_g = 11u + (ym * 13u) / dst_h;
    const u32 grad_b = 16u + (ym * 22u) / dst_h;
    u32 col = 0xFF000000u | (grad_b << 16) | (grad_g << 8) | grad_r;

    const u32 a1 = (accent1_rgb != 0u) ? accent1_rgb : 0x00FF723Au;  // Default PS5 royal blue
    const u32 a2 = (accent2_rgb != 0u) ? accent2_rgb : 0x00FFA882u;  // Soft PS5 atmospheric blue
    const u32 a1_r = a1 & 0xFFu;
    const u32 a1_g = (a1 >> 8) & 0xFFu;
    const u32 a1_b = (a1 >> 16) & 0xFFu;
    const u32 a2_r = a2 & 0xFFu;
    const u32 a2_g = (a2 >> 8) & 0xFFu;
    const u32 a2_b = (a2 >> 16) & 0xFFu;

    const int has_curr = (pic_curr != 0 && curr_w > 1u && curr_h > 1u);
    const int has_prev = (pic_prev != 0 && prev_w > 1u && prev_h > 1u && crossfade < 255u);

    if (has_curr || has_prev) {
        const float zoom = (cam_zoom >= 1.0f && cam_zoom <= 1.25f) ? cam_zoom : 1.0f;
        const float inv_z = 1.0f / zoom;
        float nu = ((float)x / (float)(dst_w - 1u) - 0.5f) * inv_z + 0.5f + cam_pan_x;
        float nv = ((float)y / (float)(dst_h - 1u) - 0.5f) * inv_z + 0.5f;
        if (nu < 0.0f) nu = 0.0f;
        if (nu > 1.0f) nu = 1.0f;
        if (nv < 0.0f) nv = 0.0f;
        if (nv > 1.0f) nv = 1.0f;

        u32 c_curr = col;
        if (has_curr) {
            const u32 max_fx = (curr_w - 1u) << 8;
            const u32 max_fy = (curr_h - 1u) << 8;
            const u32 fx = (u32)(nu * (float)max_fx);
            const u32 fy = (u32)(nv * (float)max_fy);
            const u32 cc = sample_bilinear_rgba(pic_curr, curr_w, curr_h, curr_w, fx, fy);
            const u32 fx_l = (fx > 192u) ? (fx - 192u) : 0u;
            const u32 fx_r = (fx + 192u < max_fx) ? (fx + 192u) : max_fx;
            const u32 fy_u = (fy > 192u) ? (fy - 192u) : 0u;
            const u32 fy_d = (fy + 192u < max_fy) ? (fy + 192u) : max_fy;
            const u32 c0 = sample_bilinear_rgba(pic_curr, curr_w, curr_h, curr_w, fx_l, fy);
            const u32 c1 = sample_bilinear_rgba(pic_curr, curr_w, curr_h, curr_w, fx_r, fy);
            const u32 c2 = sample_bilinear_rgba(pic_curr, curr_w, curr_h, curr_w, fx, fy_u);
            const u32 c3 = sample_bilinear_rgba(pic_curr, curr_w, curr_h, curr_w, fx, fy_d);
            const int sr = (int)(cc & 0xFFu);
            const int sg = (int)((cc >> 8) & 0xFFu);
            const int sb = (int)((cc >> 16) & 0xFFu);
            const int ar = (int)(((c0 & 0xFFu) + (c1 & 0xFFu) + (c2 & 0xFFu) + (c3 & 0xFFu)) >> 2);
            const int ag = (int)((((c0 >> 8) & 0xFFu) + ((c1 >> 8) & 0xFFu) + ((c2 >> 8) & 0xFFu) + ((c3 >> 8) & 0xFFu)) >> 2);
            const int ab = (int)((((c0 >> 16) & 0xFFu) + ((c1 >> 16) & 0xFFu) + ((c2 >> 16) & 0xFFu) + ((c3 >> 16) & 0xFFu)) >> 2);
            int ur = sr + ((sr - ar) * 3) / 8;
            int ug = sg + ((sg - ag) * 3) / 8;
            int ub = sb + ((sb - ab) * 3) / 8;
            ur = (ur < 0) ? 0 : ((ur > 255) ? 255 : ur);
            ug = (ug < 0) ? 0 : ((ug > 255) ? 255 : ug);
            ub = (ub < 0) ? 0 : ((ub > 255) ? 255 : ub);
            c_curr = 0xFF000000u | ((u32)ub << 16) | ((u32)ug << 8) | (u32)ur;
        }
        if (has_prev) {
            const u32 fx = (u32)(nu * (float)((prev_w - 1u) << 8));
            const u32 fy = (u32)(nv * (float)((prev_h - 1u) << 8));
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

        // PS5 Hero Vignette: seamless top fade for navbar, bright center/right art, deep bottom fade for cover row & prompts
        const u32 h_den = dst_h - 1u;
        const u32 y_norm = (y * 256u) / h_den;
        u32 vig = 244u;
        if (y_norm < 38u) {
            vig = 86u + (y_norm * 158u) / 38u;
        } else if (y_norm > 148u) {
            const u32 drop = ((y_norm - 148u) * 204u) / 108u;
            vig = (244u > drop) ? (244u - drop) : 34u;
        }
        u32 lv = vig;
        if (x < 920u) {
            const u32 lfade = ((920u - x) * 92u) / 920u;
            lv = (lv > lfade + 42u) ? (lv - lfade) : 42u;
        }
        const u32 ilv = 256u - lv;
        const u32 r = (((col & 0xFFu) * lv) + (9u * ilv)) >> 8;
        const u32 g = ((((col >> 8) & 0xFFu) * lv) + (11u * ilv)) >> 8;
        const u32 b = ((((col >> 16) & 0xFFu) * lv) + (16u * ilv)) >> 8;
        col = 0xFF000000u | (b << 16) | (g << 8) | r;
    } else {
        // Soft ambient horizon glow on non-artwork hubs
        if (y < 600u) {
            const int dx = (int)x - (int)((dst_w * 3u) / 5u);
            const int dy = (int)y - 180;
            const u32 d2 = (u32)(dx * dx) / 2800u + (u32)(dy * dy) / 620u;
            if (d2 < 256u) {
                const u32 ga = ((256u - d2) * 26u) >> 8;
                col = add_glow_rgba(col, a1_r, a1_g, a1_b, ga);
            }
        }
    }

    // Ultra-subtle ambient silk ribbons ONLY when no full-bleed hero artwork is active
    if ((flags & 1u) != 0u && !has_curr && !has_prev && wave_lut != 0 && x < 1920u) {
        const float fy = (float)y;
        const float d1 = fy - wave_lut[x];
        const float h1 = wave_lut[1920u + x];
        if (d1 >= -4.0f && d1 <= h1) {
            const u32 hi_r = (a1_r + 255u) >> 1;
            const u32 hi_g = (a1_g + 255u) >> 1;
            const u32 hi_b = (a1_b + 255u) >> 1;
            if (d1 < 0.0f) {
                const u32 ea = (u32)((4.0f + d1) * 7.0f);
                col = add_glow_rgba(col, hi_r, hi_g, hi_b, ea);
            } else {
                const float u = 1.0f - (d1 * wave_lut[3840u + x]);
                u32 a = (u32)((u * u) * 24.0f);
                if (d1 < 3.0f) a += (u32)((3.0f - d1) * 8.0f);
                col = add_glow_rgba(col, a1_r, a1_g, a1_b, a);
            }
        }
        const float d2 = fy - wave_lut[5760u + x];
        const float h2 = wave_lut[7680u + x];
        if (d2 >= -4.0f && d2 <= h2) {
            const u32 hi_r = (a2_r + 255u) >> 1;
            const u32 hi_g = (a2_g + 255u) >> 1;
            const u32 hi_b = (a2_b + 255u) >> 1;
            if (d2 < 0.0f) {
                const u32 ea = (u32)((4.0f + d2) * 5.0f);
                col = add_glow_rgba(col, hi_r, hi_g, hi_b, ea);
            } else {
                const float u = 1.0f - (d2 * wave_lut[9600u + x]);
                u32 a = (u32)((u * u) * 18.0f);
                if (d2 < 2.5f) a += (u32)((2.5f - d2) * 6.0f);
                col = add_glow_rgba(col, a2_r, a2_g, a2_b, a);
            }
        }
    }

    if ((flags & 2u) != 0u) {
        dst[ps5_tiled_dword_offset_w(x, y, dst_w)] = col;
    } else {
        dst[y * dst_w + x] = col;
    }
}

// Kernel 1b: RDNA2 Frosted-Glass Horizontal Gaussian Blur (1920x1080 or Native 4K 3840x2160 -> 960x540).
// Supports both linear RGBA8888 (ui_linear_fb) and PS5 RDNA2-tiled VideoOut frames (Control Center!).
__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void ui_blur_downsample_h(global u32* dst_half,
                                 const global u32* src_full,
                                 u32 src_w,
                                 u32 src_h,
                                 u32 src_is_tiled) {
    const u32 hx = __builtin_amdgcn_workgroup_id_x() * 8u + __builtin_amdgcn_workitem_id_x();
    const u32 hy = __builtin_amdgcn_workgroup_id_y() * 8u + __builtin_amdgcn_workitem_id_y();
    const u32 step = (src_w >= 3840u) ? 4u : 2u;
    const u32 hw = (src_w >= 3840u) ? (src_w >> 2) : (src_w >> 1);
    const u32 hh = (src_h >= 2160u) ? (src_h >> 2) : (src_h >> 1);
    if (hx >= hw || hy >= hh) return;

    // 9-tap wide Gaussian kernel spanning +-16 logical pixels horizontally (sum of weights = 256)
    const int scale = (src_w >= 3840u) ? 2 : 1;
    const int offs[9] = {-16, -12, -8, -4, 0, 4, 8, 12, 16};
    const u32 wts[9] = {8u, 18u, 32u, 46u, 48u, 46u, 32u, 18u, 8u};
    const int cx = (int)(hx * step);
    const u32 cy = hy * step;
    const int max_x = (int)src_w - 1;

    u32 sr = 0u, sg = 0u, sb = 0u;
    for (int i = 0; i < 9; ++i) {
        int sx = cx + offs[i] * scale;
        if (sx < 0) sx = 0;
        if (sx > max_x) sx = max_x;
        const u32 px = (src_is_tiled != 0u) ? src_full[ps5_tiled_dword_offset_w((u32)sx, cy, src_w)]
                                            : src_full[cy * src_w + (u32)sx];
        const u32 wt = wts[i];
        sr += (px & 0xFFu) * wt;
        sg += ((px >> 8) & 0xFFu) * wt;
        sb += ((px >> 16) & 0xFFu) * wt;
    }
    dst_half[hy * hw + hx] = 0xFF000000u | ((sb >> 8) << 16) | ((sg >> 8) << 8) | (sr >> 8);
}

// Kernel 1c: RDNA2 Frosted-Glass Vertical Gaussian Blur + Subtle Acrylic Vibrancy Lift (960x540 -> 960x540).
__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void ui_blur_v(global u32* dst_half,
                      const global u32* src_half,
                      u32 half_w,
                      u32 half_h) {
    const u32 hx = __builtin_amdgcn_workgroup_id_x() * 8u + __builtin_amdgcn_workitem_id_x();
    const u32 hy = __builtin_amdgcn_workgroup_id_y() * 8u + __builtin_amdgcn_workitem_id_y();
    if (hx >= half_w || hy >= half_h) return;

    const int offs[9] = {-8, -6, -4, -2, 0, 2, 4, 6, 8};
    const u32 wts[9] = {8u, 18u, 32u, 46u, 48u, 46u, 32u, 18u, 8u};
    const int cy = (int)hy;
    const int max_y = (int)half_h - 1;

    u32 sr = 0u, sg = 0u, sb = 0u;
    for (int i = 0; i < 9; ++i) {
        int sy = cy + offs[i];
        if (sy < 0) sy = 0;
        if (sy > max_y) sy = max_y;
        const u32 px = src_half[(u32)sy * half_w + hx];
        const u32 wt = wts[i];
        sr += (px & 0xFFu) * wt;
        sg += ((px >> 8) & 0xFFu) * wt;
        sb += ((px >> 16) & 0xFFu) * wt;
    }
    int r = (int)(sr >> 8);
    int g = (int)(sg >> 8);
    int b = (int)(sb >> 8);
    // Gentle Acrylic saturation boost (1.16x around luma) so frosted glass feels vivid & luminous
    const int luma = (r * 77 + g * 150 + b * 29) >> 8;
    r = luma + ((r - luma) * 37) / 32;
    g = luma + ((g - luma) * 37) / 32;
    b = luma + ((b - luma) * 37) / 32;
    r = (r < 0) ? 0 : ((r > 255) ? 255 : r);
    g = (g < 0) ? 0 : ((g > 255) ? 255 : g);
    b = (b < 0) ? 0 : ((b > 255) ? 255 : b);
    dst_half[hy * half_w + hx] = 0xFF000000u | ((u32)b << 16) | ((u32)g << 8) | (u32)r;
}

// Kernel 1: Linear 1920x1080 RGBA8888 -> PS5 VideoOut 4x4 RDNA2-Tiled Blitter (supports 1080p & Native 4K 3840x2160!).
__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void blit_linear_to_ps5_tiled(global u32* dst_tiled,
                                     const global u32* src_linear,
                                     u32 dst_w,
                                     u32 dst_h,
                                     u32 src_w,
                                     u32 src_h) {
    const u32 x = __builtin_amdgcn_workgroup_id_x() * 8u + __builtin_amdgcn_workitem_id_x();
    const u32 y = __builtin_amdgcn_workgroup_id_y() * 8u + __builtin_amdgcn_workitem_id_y();
    if (x >= dst_w || y >= dst_h) return;
    u32 col;
    if (dst_w == src_w && dst_h == src_h) {
        col = src_linear[y * src_w + x];
    } else {
        const u32 fx8 = (x * ((src_w - 1u) << 8)) / (dst_w - 1u);
        const u32 fy8 = (y * ((src_h - 1u) << 8)) / (dst_h - 1u);
        col = sample_bilinear_rgba(src_linear, src_w, src_h, src_w, fx8, fy8);
    }
    dst_tiled[ps5_tiled_dword_offset_w(x, y, dst_w)] = col;
}

// Kernel 2: Hardware-Accelerated PSP Gameplay Upscaler + Live Presentation Shaders -> PS5 VideoOut RDNA2-Tiled.
// flags:
//   bit 0 = bilinear filter (0 = crisp nearest)
//   bit 1 = legacy scanlines toggle
//   bit 2 = viewport-only write (leave HUD border pixels untouched for 3X mode)
//   bits [5:4] = display_shader (0=Clean Bilinear/default, 1=Crisp Sharp Pixel, 2=PSP LCD Subpixel Grid, 3=Retro CRT Scanlines)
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
        dst_tiled[ps5_tiled_dword_offset_w(x, y, dst_w)] = 0xFF000000u;
        return;
    }

    const u32 lx = x - vp_x;
    const u32 ly = y - vp_y;
    const u32 shader_mode = (flags >> 4) & 3u;
    const int use_bilinear = (shader_mode == 1u) ? 0 : (((flags & 1u) != 0u || shader_mode != 0u) ? 1 : 0);

    u32 col;
    if (src_w == vp_w && (src_h == vp_h || src_h == vp_h + 16u || src_h == vp_h + 8u)) {
        // Zero-division 1:1 fast path for Native 4K (3840x2176 -> 3840x2160) & 1080p (1920x1088 -> 1920x1080)
        const u32 crop_y = (src_h - vp_h) >> 1;
        col = src_linear[(ly + crop_y) * src_stride + lx] | 0xFF000000u;
    } else if (use_bilinear && src_w > 1u && src_h > 1u) {
        const u32 fx8 = (lx * ((src_w - 1u) << 8)) / (vp_w - 1u);
        const u32 fy8 = (ly * ((src_h - 1u) << 8)) / (vp_h - 1u);
        col = sample_bilinear_rgba(src_linear, src_w, src_h, src_stride, fx8, fy8);
    } else {
        const u32 sx = (lx * src_w) / vp_w;
        const u32 sy = (ly * src_h) / vp_h;
        col = src_linear[sy * src_stride + sx] | 0xFF000000u;
    }

    if (shader_mode == 2u) {
        // PSP LCD Subpixel Grid: subtle 4x4 cell micro-border + gentle RGB subpixel phosphor emphasis
        u32 r = col & 0xFFu;
        u32 g = (col >> 8) & 0xFFu;
        u32 b = (col >> 16) & 0xFFu;
        const u32 gx = lx & 3u;
        const u32 gy = ly & 3u;
        const u32 cell_mul = (gy == 3u) ? 216u : ((gx == 3u) ? 228u : 264u);
        const u32 sub_r = (gx == 0u) ? 268u : 248u;
        const u32 sub_g = (gx == 1u) ? 268u : 248u;
        const u32 sub_b = (gx == 2u) ? 268u : 248u;
        r = (r * cell_mul * sub_r) >> 16;
        g = (g * cell_mul * sub_g) >> 16;
        b = (b * cell_mul * sub_b) >> 16;
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
        col = 0xFF000000u | (b << 16) | (g << 8) | r;
    } else if (shader_mode == 3u || (flags & 2u) != 0u) {
        // Retro CRT Scanlines: smooth weighted scanline mask + brightness compensation
        const u32 line_phase = ly & 3u;
        const u32 mask = (line_phase == 0u) ? 276u : ((line_phase == 1u) ? 264u : ((line_phase == 2u) ? 216u : 178u));
        u32 r = ((col & 0xFFu) * mask) >> 8;
        u32 g = (((col >> 8) & 0xFFu) * mask) >> 8;
        u32 b = (((col >> 16) & 0xFFu) * mask) >> 8;
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
        col = 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    dst_tiled[ps5_tiled_dword_offset_w(x, y, dst_w)] = col;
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
    u32 pmsk_rgba;
    u32 stencil_test;
    u32 stencil_op;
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
    int fx_i = bilinear ? (int)((uf - fl_u) * 256.0f) : 0;
    int fy_i = bilinear ? (int)((vf - fl_v) * 256.0f) : 0;
    const u32 fx = (fx_i < 0) ? 0u : ((fx_i > 256) ? 256u : (u32)fx_i);
    const u32 fy = (fy_i < 0) ? 0u : ((fy_i > 256) ? 256u : (u32)fy_i);
    const u32 ifx = 256u - fx;
    const u32 ify = 256u - fy;
    const u32 taps = bilinear ? 4u : 1u;
    u32 acc_r = 0u, acc_g = 0u, acc_b = 0u, acc_a = 0u;
    #pragma clang loop unroll(disable)
    for (u32 tap = 0u; tap < taps; ++tap) {
        const int sx = tx0 + (int)(tap & 1u);
        const int sy = ty0 + (int)(tap >> 1);
        const u32 c = ge_sample_texel(p, meta0, clut, sx, sy);
        if (!bilinear) {
            return c;
        }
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

ALWAYS_INLINE u32 ge_apply_stencil_op(u32 op, u32 dst_a, u32 ref) {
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

ALWAYS_INLINE u32 ge_apply_alpha_blend(u32 src, u32 dst, int std_blend, u32 blend_reg, u32 fix_a, u32 fix_b) {
    const u32 sa = (src >> 24) & 0xFFu;
    const u32 da = (dst >> 24) & 0xFFu;
    if (std_blend) {
        if (sa == 0u) return dst;
        if (sa == 255u) return (da << 24) | (src & 0x00FFFFFFu);
        const u32 isa = 255u - sa;
        const u32 rr = ge_mul255(src & 0xFFu, sa) + ge_mul255(dst & 0xFFu, isa);
        const u32 rg = ge_mul255((src >> 8) & 0xFFu, sa) + ge_mul255((dst >> 8) & 0xFFu, isa);
        const u32 rb = ge_mul255((src >> 16) & 0xFFu, sa) + ge_mul255((dst >> 16) & 0xFFu, isa);
        return (da << 24) | ((rb > 255u ? 255u : rb) << 16) | ((rg > 255u ? 255u : rg) << 8) | (rr > 255u ? 255u : rr);
    }
    const u32 sr = src & 0xFFu, sg = (src >> 8) & 0xFFu, sb = (src >> 16) & 0xFFu;
    const u32 dr = dst & 0xFFu, dg = (dst >> 8) & 0xFFu, db = (dst >> 16) & 0xFFu;
    const u32 op = (blend_reg >> 8) & 7u;
    if (op == 3u) return (da << 24) | ((sb < db ? sb : db) << 16) | ((sg < dg ? sg : dg) << 8) | (sr < dr ? sr : dr);
    if (op == 4u) return (da << 24) | ((sb > db ? sb : db) << 16) | ((sg > dg ? sg : dg) << 8) | (sr > dr ? sr : dr);
    if (op == 5u) {
        return (da << 24) | ((sb >= db ? (sb - db) : (db - sb)) << 16) |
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
    return (da << 24) | (ge_clamp_u8_i(rb) << 16) | (ge_clamp_u8_i(rg) << 8) | ge_clamp_u8_i(rr);
}

// Stage 1: RDNA2 64x64 Coarse Tile Binner (64x fewer workgroups than 8x8 fine tiles!).
// Writes strict draw-order primitive indices into bin_prims[bin_id * 512 + k] (sentinel 0xFFFFFFFFu on overflow).
__attribute__((reqd_work_group_size(64, 1, 1)))
kernel void ge_bin_coarse_tiles(const global GpuHdPrim* prims,
                                global u32* bin_counts,
                                global ushort* bin_prims,
                                u32 prim_count,
                                u32 bins_x,
                                u32 bin_x_off,
                                u32 bin_y_off) {
    const u32 lid = __builtin_amdgcn_workitem_id_x();
    const u32 bx = bin_x_off + __builtin_amdgcn_workgroup_id_x();
    const u32 by = bin_y_off + __builtin_amdgcn_workgroup_id_y();
    const u32 bin_id = by * bins_x + bx;
    const int x0 = (int)(bx << 6);
    const int y0 = (int)(by << 6);
    const int x1 = x0 + 63;
    const int y1 = y0 + 63;

    local uint l_mask[2];
    local uint l_out;
    if (lid == 0u) l_out = 0u;

    global ushort* dst = bin_prims + (bin_id << 9);

    for (u32 base = 0u; base < prim_count; base += 64u) {
        if (lid < 2u) l_mask[lid] = 0u;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __builtin_amdgcn_s_barrier();
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        const u32 pi = base + lid;
        if (pi < prim_count) {
            const global GpuHdPrim* bp = prims + pi;
            if ((int)bp->max_x >= x0 && (int)bp->min_x <= x1 &&
                (int)bp->max_y >= y0 && (int)bp->min_y <= y1) {
                __sync_fetch_and_or(&l_mask[lid >> 5], 1u << (lid & 31u));
            }
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __builtin_amdgcn_s_barrier();
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        if (lid == 0u) {
            u32 cnt = l_out;
            if (cnt != 0xFFFFFFFFu) {
                u32 m0 = l_mask[0];
                while (m0 != 0u) {
                    const u32 b = (u32)__builtin_ctz(m0);
                    m0 &= (m0 - 1u);
                    if (cnt < 512u) {
                        dst[cnt++] = (ushort)(base + b);
                    } else {
                        cnt = 0xFFFFFFFFu;
                        break;
                    }
                }
            }
            if (cnt != 0xFFFFFFFFu) {
                u32 m1 = l_mask[1];
                while (m1 != 0u) {
                    const u32 b = (u32)__builtin_ctz(m1);
                    m1 &= (m1 - 1u);
                    if (cnt < 512u) {
                        dst[cnt++] = (ushort)(base + 32u + b);
                    } else {
                        cnt = 0xFFFFFFFFu;
                        break;
                    }
                }
            }
            l_out = cnt;
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __builtin_amdgcn_s_barrier();
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        if (l_out == 0xFFFFFFFFu) break;
    }

    if (lid == 0u) {
        bin_counts[bin_id] = l_out;
    }
}

__attribute__((reqd_work_group_size(8, 8, 1)))
kernel void ge_rasterize_hd_tiles(global u32* fb,
                                  global ushort* zb,
                                  const global GpuHdPrim* prims,
                                  const global u32* cluts,
                                  const global u32* bin_counts,
                                  const global ushort* bin_prims,
                                  u32 prim_count,
                                  u32 dst_w,
                                  u32 dst_h,
                                  u32 fb_stride,
                                  u32 tile_x_off,
                                  u32 tile_y_off,
                                  u32 bins_x,
                                  u32 use_bins) {
    const u32 lx = __builtin_amdgcn_workitem_id_x();
    const u32 ly = __builtin_amdgcn_workitem_id_y();
    const u32 lid = (ly << 3) | lx;
    const u32 tile_x = tile_x_off + __builtin_amdgcn_workgroup_id_x();
    const u32 tile_y = tile_y_off + __builtin_amdgcn_workgroup_id_y();
    const u32 tile_x0 = tile_x << 3;
    const u32 tile_y0 = tile_y << 3;
    const int tx0 = (int)tile_x0;
    const int ty0 = (int)tile_y0;
    const int tx1 = tx0 + 7;
    const int ty1 = ty0 + 7;

    u32 iter_count = prim_count;
    int binned_active = 0;
    const global ushort* my_bin = 0;
    if (use_bins != 0u) {
        const u32 bin_id = (tile_y >> 3) * bins_x + (tile_x >> 3);
        const u32 bcnt = bin_counts[bin_id];
        if (bcnt == 0u) {
            return;
        }
        if (bcnt <= 512u) {
            iter_count = bcnt;
            binned_active = 1;
            my_bin = bin_prims + (bin_id << 9);
        }
    }

    const u32 px = tile_x0 + lx;
    const u32 py = tile_y0 + ly;
    const int in_bounds = (px < dst_w && py < dst_h);
    const u32 pix_idx = py * fb_stride + px;

    u32 cur_col = 0u;
    u32 cur_z = 0u;
    int tile_loaded = 0;

    local uint l_mask[2];
    local ushort l_list[64];
    local uint l_cnt;

    for (u32 base = 0u; base < iter_count; base += 64u) {
        if (lid < 2u) l_mask[lid] = 0u;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __builtin_amdgcn_s_barrier();
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        const u32 idx = base + lid;
        if (idx < iter_count) {
            const u32 pi = binned_active ? (u32)my_bin[idx] : idx;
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
                const u32 id = base + b;
                l_list[c++] = binned_active ? my_bin[id] : (ushort)id;
                m0 &= (m0 - 1u);
            }
            u32 m1 = l_mask[1];
            while (m1 != 0u) {
                const u32 b = (u32)__builtin_ctz(m1);
                const u32 id = base + 32u + b;
                l_list[c++] = binned_active ? my_bin[id] : (ushort)id;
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
            if (!tile_loaded) {
                cur_col = fb[pix_idx];
                cur_z = (u32)zb[pix_idx];
                tile_loaded = 1;
            }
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
                const u32 st_test = p->stencil_test;
                const int stencil_en = (st_test & 0x08u) != 0u;
                const u32 pmsk = p->pmsk_rgba;

                const float dx = (float)(ipx - (int)p->min_x);
                const float dy = (float)(ipy - (int)p->min_y);

                u32 z16;
                u32 vert_abgr;
                float u_tex = 0.0f;
                float v_tex = 0.0f;
                u32 ssaa_cov = 4u;

                if (kind == 1u) {
                    z16 = cz_tl & 0xFFFFu;
                    if (ztest && !atest && !stencil_en && !ge_compare_func(ztest_func, z16, cur_z)) {
                        continue;
                    }
                    vert_abgr = p->const_abgr;
                    if (use_tex) {
                        u_tex = p->uw_init + dx * p->duw_dx;
                        v_tex = p->vw_init + dy * p->dvw_dy;
                        if ((cz_tl & 0x00800000u) != 0u) {
                            if (u_tex < p->a0) u_tex = p->a0;
                            else if (u_tex > p->b0) u_tex = p->b0;
                            if (v_tex < p->a1) v_tex = p->a1;
                            else if (v_tex > p->b1) v_tex = p->b1;
                        }
                    }
                } else {
                    const float e0 = p->e0_init + dx * p->a0 + dy * p->b0;
                    const float e1 = p->e1_init + dx * p->a1 + dy * p->b1;
                    const float e2 = p->e2_init + dx * p->a2 + dy * p->b2;
                    const u32 tlm = (cz_tl >> 16) & 0xFFu;
                    // On-chip 8K-class (7680x4352) 2x2 Rotated-Grid Supersampling (RGSS) for 3D geometry
                    // at Native 4K (3840w): fast-rejects interior/exterior pixels (99% of pixels skip all 4 taps!)
                    // and evaluates 4 sub-samples strictly on silhouette edge pixels in VGPRs!
                    if (dst_w >= 3840u && (fl & 0x02u) != 0u && !ablend && !stencil_en && !atest) {
                        const float m0 = 0.4f * (__builtin_fabsf(p->a0) + __builtin_fabsf(p->b0));
                        const float m1 = 0.4f * (__builtin_fabsf(p->a1) + __builtin_fabsf(p->b1));
                        const float m2 = 0.4f * (__builtin_fabsf(p->a2) + __builtin_fabsf(p->b2));
                        if (e0 < -m0 || e1 < -m1 || e2 < -m2) {
                            continue;
                        }
                        if (e0 >= m0 && e1 >= m1 && e2 >= m2) {
                            ssaa_cov = 4u;
                        } else {
                            u32 cov = 0u;
                            const float e0_0 = e0 - 0.125f * p->a0 - 0.375f * p->b0;
                            const float e1_0 = e1 - 0.125f * p->a1 - 0.375f * p->b1;
                            const float e2_0 = e2 - 0.125f * p->a2 - 0.375f * p->b2;
                            if (((tlm & 1u) ? (e0_0 >= 0.0f) : (e0_0 > 0.0f)) &&
                                ((tlm & 2u) ? (e1_0 >= 0.0f) : (e1_0 > 0.0f)) &&
                                ((tlm & 4u) ? (e2_0 >= 0.0f) : (e2_0 > 0.0f))) ++cov;
                            const float e0_1 = e0 + 0.375f * p->a0 - 0.125f * p->b0;
                            const float e1_1 = e1 + 0.375f * p->a1 - 0.125f * p->b1;
                            const float e2_1 = e2 + 0.375f * p->a2 - 0.125f * p->b2;
                            if (((tlm & 1u) ? (e0_1 >= 0.0f) : (e0_1 > 0.0f)) &&
                                ((tlm & 2u) ? (e1_1 >= 0.0f) : (e1_1 > 0.0f)) &&
                                ((tlm & 4u) ? (e2_1 >= 0.0f) : (e2_1 > 0.0f))) ++cov;
                            const float e0_2 = e0 + 0.125f * p->a0 + 0.375f * p->b0;
                            const float e1_2 = e1 + 0.125f * p->a1 + 0.375f * p->b1;
                            const float e2_2 = e2 + 0.125f * p->a2 + 0.375f * p->b2;
                            if (((tlm & 1u) ? (e0_2 >= 0.0f) : (e0_2 > 0.0f)) &&
                                ((tlm & 2u) ? (e1_2 >= 0.0f) : (e1_2 > 0.0f)) &&
                                ((tlm & 4u) ? (e2_2 >= 0.0f) : (e2_2 > 0.0f))) ++cov;
                            const float e0_3 = e0 - 0.375f * p->a0 + 0.125f * p->b0;
                            const float e1_3 = e1 - 0.375f * p->a1 + 0.125f * p->b1;
                            const float e2_3 = e2 - 0.375f * p->a2 + 0.125f * p->b2;
                            if (((tlm & 1u) ? (e0_3 >= 0.0f) : (e0_3 > 0.0f)) &&
                                ((tlm & 2u) ? (e1_3 >= 0.0f) : (e1_3 > 0.0f)) &&
                                ((tlm & 4u) ? (e2_3 >= 0.0f) : (e2_3 > 0.0f))) ++cov;
                            if (cov == 0u) continue;
                            ssaa_cov = cov;
                        }
                    } else if (((tlm & 1u) ? (e0 < 0.0f) : (e0 <= 0.0f)) ||
                               ((tlm & 2u) ? (e1 < 0.0f) : (e1 <= 0.0f)) ||
                               ((tlm & 4u) ? (e2 < 0.0f) : (e2 <= 0.0f))) {
                        continue;
                    }
                    float zf = p->z_init + dx * p->dz_dx + dy * p->dz_dy;
                    if (zf < 0.0f) zf = 0.0f;
                    if (zf > 65535.0f) zf = 65535.0f;
                    z16 = (u32)(int)zf;
                    if (ztest && !atest && !stencil_en && !ge_compare_func(ztest_func, z16, cur_z)) {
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
                }

                if (stencil_en) {
                    const u32 sfunc = st_test & 7u;
                    const u32 sref = (st_test >> 8) & 0xFFu;
                    const u32 smask = (st_test >> 16) & 0xFFu;
                    const u32 sop = p->stencil_op;
                    const u32 dst_a = (cur_col >> 24) & 0xFFu;
                    const u32 amask_keep = pmsk & 0xFF000000u;
                    if (!ge_compare_func(sfunc, sref & smask, dst_a & smask)) {
                        const u32 na = ge_apply_stencil_op(sop & 7u, dst_a, sref);
                        cur_col = (cur_col & (0x00FFFFFFu | amask_keep)) | ((na << 24) & ~amask_keep);
                        continue;
                    }
                    if (ztest && !ge_compare_func(ztest_func, z16, cur_z)) {
                        const u32 na = ge_apply_stencil_op((sop >> 8) & 7u, dst_a, sref);
                        cur_col = (cur_col & (0x00FFFFFFu | amask_keep)) | ((na << 24) & ~amask_keep);
                        continue;
                    }
                    if (ztest && !zmask) {
                        cur_z = z16;
                    }
                    u32 out_col = ablend ? ge_apply_alpha_blend(frag, cur_col, std_blend, p->alpha_blend, p->blend_fix_a, p->blend_fix_b)
                                         : frag;
                    const u32 na = ge_apply_stencil_op((sop >> 16) & 7u, dst_a, sref);
                    out_col = (out_col & 0x00FFFFFFu) | (na << 24);
                    cur_col = (pmsk == 0u) ? out_col : ((cur_col & pmsk) | (out_col & ~pmsk));
                    continue;
                }

                if (ztest && atest && !ge_compare_func(ztest_func, z16, cur_z)) {
                    continue;
                }

                if (ztest && !zmask && ssaa_cov >= 2u) {
                    cur_z = z16;
                }
                u32 out_col = ablend ? ge_apply_alpha_blend(frag, cur_col, std_blend, p->alpha_blend, p->blend_fix_a, p->blend_fix_b)
                                     : frag;
                if (ssaa_cov < 4u) {
                    const u32 wt = ssaa_cov << 6;  // 64, 128, or 192 out of 256
                    const u32 iwt = 256u - wt;
                    const u32 rr = ((out_col & 0xFFu) * wt + (cur_col & 0xFFu) * iwt) >> 8;
                    const u32 rg = (((out_col >> 8) & 0xFFu) * wt + ((cur_col >> 8) & 0xFFu) * iwt) >> 8;
                    const u32 rb = (((out_col >> 16) & 0xFFu) * wt + ((cur_col >> 16) & 0xFFu) * iwt) >> 8;
                    out_col = (cur_col & 0xFF000000u) | (rb << 16) | (rg << 8) | rr;
                }
                cur_col = (pmsk == 0u) ? out_col : ((cur_col & pmsk) | (out_col & ~pmsk));
            }
        }
    }

    if (in_bounds && tile_loaded) {
        fb[pix_idx] = cur_col;
        zb[pix_idx] = (ushort)cur_z;
    }
}
