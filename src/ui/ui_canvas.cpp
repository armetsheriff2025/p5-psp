#include "ui/ui_canvas.hpp"

#include <algorithm>

#include "core/cpu/float_math.hpp"
#include "platform/pal.hpp"

namespace p5psp::ui {

namespace {

bool g_tile_lut_ready = false;
uint32_t g_tile_x_blk[UiCanvas::kDefaultWidth]{};
uint32_t g_tile_x_xor[UiCanvas::kDefaultWidth]{};

[[nodiscard]] constexpr uint32_t ps5_y_blk(uint32_t y) noexcept {
    constexpr uint32_t kBlocksPerRow = (UiCanvas::kDefaultWidth + 127u) >> 7;
    return ((y >> 7) * kBlocksPerRow) << 16;
}

[[nodiscard]] constexpr uint32_t ps5_y_xor(uint32_t y) noexcept {
    return ((y << 4) & 0x70u) ^ ((y << 5) & 0xf00u) ^ ((y << 9) & 0x1000u) ^ ((y << 8) & 0x4000u);
}

[[nodiscard]] inline uint32_t blend_over(uint32_t dst, uint32_t src_rgb, uint32_t alpha) noexcept {
    if (alpha == 0u) return dst;
    if (alpha >= 255u) return src_rgb | 0xFF000000u;
    const uint32_t ia = 255u - alpha;
    const uint32_t r = (((src_rgb & 0xFFu) * alpha) + ((dst & 0xFFu) * ia) + 127u) / 255u;
    const uint32_t g = ((((src_rgb >> 8) & 0xFFu) * alpha) + (((dst >> 8) & 0xFFu) * ia) + 127u) / 255u;
    const uint32_t b = ((((src_rgb >> 16) & 0xFFu) * alpha) + (((dst >> 16) & 0xFFu) * ia) + 127u) / 255u;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

[[nodiscard]] inline uint32_t add_glow(uint32_t dst, uint32_t add_rgb, uint32_t alpha) noexcept {
    if (alpha == 0u) return dst;
    uint32_t r = (dst & 0xFFu) + (((add_rgb & 0xFFu) * alpha) >> 8);
    uint32_t g = ((dst >> 8) & 0xFFu) + ((((add_rgb >> 8) & 0xFFu) * alpha) >> 8);
    uint32_t b = ((dst >> 16) & 0xFFu) + ((((add_rgb >> 16) & 0xFFu) * alpha) >> 8);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

// Fast smooth anti-aliased signed-distance coverage for rounded rectangle corners.
[[nodiscard]] inline uint8_t rounded_box_coverage(float px,
                                                  float py,
                                                  float cx,
                                                  float cy,
                                                  float half_w,
                                                  float half_h,
                                                  float r) noexcept {
    const float qx = core::fmath::fabs_f(px - cx) - (half_w - r);
    const float qy = core::fmath::fabs_f(py - cy) - (half_h - r);
    const float ox = (qx > 0.0f) ? qx : 0.0f;
    const float oy = (qy > 0.0f) ? qy : 0.0f;
    const float outside = core::fmath::sqrt_f(ox * ox + oy * oy);
    const float inside = (qx > qy ? qx : qy);
    const float sdf = outside + (inside < 0.0f ? inside : 0.0f) - r;
    const float cov = clamp_01(0.5f - sdf);
    return static_cast<uint8_t>(cov * 255.0f + 0.5f);
}

[[nodiscard]] inline uint32_t sample_bilinear(const uint32_t* src,
                                              uint32_t sw,
                                              uint32_t sh,
                                              uint32_t fx8,
                                              uint32_t fy8) noexcept {
    const uint32_t x0 = fx8 >> 8;
    const uint32_t y0 = fy8 >> 8;
    const uint32_t x1 = (x0 + 1u < sw) ? (x0 + 1u) : (sw - 1u);
    const uint32_t y1 = (y0 + 1u < sh) ? (y0 + 1u) : (sh - 1u);
    const uint32_t wx = fx8 & 0xFFu;
    const uint32_t wy = fy8 & 0xFFu;
    const uint32_t iwx = 256u - wx;
    const uint32_t iwy = 256u - wy;

    const uint32_t* r0 = src + static_cast<size_t>(y0) * sw;
    const uint32_t* r1 = src + static_cast<size_t>(y1) * sw;
    const uint32_t c00 = r0[x0];
    const uint32_t c10 = r0[x1];
    const uint32_t c01 = r1[x0];
    const uint32_t c11 = r1[x1];

    auto ch = [&](unsigned shift) noexcept -> uint32_t {
        const uint32_t t0 = (((c00 >> shift) & 0xFFu) * iwx + ((c10 >> shift) & 0xFFu) * wx) >> 8;
        const uint32_t t1 = (((c01 >> shift) & 0xFFu) * iwx + ((c11 >> shift) & 0xFFu) * wx) >> 8;
        return (t0 * iwy + t1 * wy) >> 8;
    };
    return ch(0u) | (ch(8u) << 8) | (ch(16u) << 16) | (ch(24u) << 24);
}

struct XmbBackdropJob {
    uint8_t* dst_bytes = nullptr;
    uint32_t width = 0u;
    uint32_t height = 0u;
    SurfaceLayout layout = SurfaceLayout::LinearRgba8;
    const uint32_t* pic_curr = nullptr;
    uint32_t curr_w = 0u;
    uint32_t curr_h = 0u;
    const uint32_t* pic_prev = nullptr;
    uint32_t prev_w = 0u;
    uint32_t prev_h = 0u;
    uint8_t crossfade = 255u;
    bool show_waves = true;
    uint32_t accent1_rgb = 0u;
    uint32_t accent2_rgb = 0u;
    float cam_zoom = 1.0f;
    float cam_pan_x = 0.0f;
    // Precomputed per-column wave centers, heights, and reciprocals (0 divisions per pixel!).
    float wave1_y[UiCanvas::kDefaultWidth]{};
    float wave2_y[UiCanvas::kDefaultWidth]{};
    float wave1_h[UiCanvas::kDefaultWidth]{};
    float wave2_h[UiCanvas::kDefaultWidth]{};
    float wave1_inv_h[UiCanvas::kDefaultWidth]{};
    float wave2_inv_h[UiCanvas::kDefaultWidth]{};
};

void xmb_backdrop_strip_worker(uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const XmbBackdropJob*>(ctx_ptr);
    const uint32_t w = job->width;
    const uint32_t h = job->height;
    const uint32_t y0 = (strip * h) / 16u;
    const uint32_t y1 = ((strip + 1u) * h) / 16u;
    const bool tiled = (job->layout == SurfaceLayout::Ps5TiledRgba8);

    const bool has_curr = (job->pic_curr != nullptr && job->curr_w > 1u && job->curr_h > 1u);
    const bool has_prev = (job->pic_prev != nullptr && job->prev_w > 1u && job->prev_h > 1u && job->crossfade < 255u);
    const uint32_t w_den = (w > 1u) ? (w - 1u) : 1u;
    const uint32_t h_den = (h > 1u) ? (h - 1u) : 1u;
    const uint32_t a1 = (job->accent1_rgb != 0u) ? job->accent1_rgb : rgba(58, 114, 255);
    const uint32_t a2 = (job->accent2_rgb != 0u) ? job->accent2_rgb : rgba(130, 168, 255);
    const uint32_t a1_hi = rgba(static_cast<uint8_t>(((a1 & 0xFFu) + 255u) >> 1),
                                static_cast<uint8_t>((((a1 >> 8) & 0xFFu) + 255u) >> 1),
                                static_cast<uint8_t>((((a1 >> 16) & 0xFFu) + 255u) >> 1));
    const uint32_t a2_hi = rgba(static_cast<uint8_t>(((a2 & 0xFFu) + 255u) >> 1),
                                static_cast<uint8_t>((((a2 >> 8) & 0xFFu) + 255u) >> 1),
                                static_cast<uint8_t>((((a2 >> 16) & 0xFFu) + 255u) >> 1));
    const float zoom = (job->cam_zoom >= 1.0f && job->cam_zoom <= 1.25f) ? job->cam_zoom : 1.0f;
    const float inv_z = 1.0f / zoom;
    const float inv_w_den = 1.0f / static_cast<float>(w_den);
    const float inv_h_den = 1.0f / static_cast<float>(h_den);

    for (uint32_t y = y0; y < y1; ++y) {
        const uint32_t yb = tiled ? ps5_y_blk(y) : 0u;
        const uint32_t yx = tiled ? ps5_y_xor(y) : 0u;
        uint32_t* linear_row = tiled ? nullptr : (reinterpret_cast<uint32_t*>(job->dst_bytes) + static_cast<size_t>(y) * w);

        // Sleek PS5 deep slate-charcoal fallback gradient
        const uint32_t ym = (y < h / 2u) ? y : (h - y);
        const uint32_t grad_r = 9u + (ym * 10u) / h;
        const uint32_t grad_g = 11u + (ym * 13u) / h;
        const uint32_t grad_b = 16u + (ym * 22u) / h;
        const uint32_t base_grad = rgba(static_cast<uint8_t>(grad_r),
                                        static_cast<uint8_t>(grad_g),
                                        static_cast<uint8_t>(grad_b));

        // PS5 Hero Vignette: seamless top fade for navbar, bright center/right art, deep bottom fade for cover row & prompts
        const uint32_t y_norm = (y * 256u) / h_den;
        uint32_t vig = 244u;
        if (y_norm < 38u) {
            vig = 86u + (y_norm * 158u) / 38u;
        } else if (y_norm > 148u) {
            const uint32_t t = y_norm - 148u;
            const uint32_t drop = (t * 204u) / 108u;
            vig = (244u > drop) ? (244u - drop) : 34u;
        }

        const float nv = clamp_01((static_cast<float>(y) * inv_h_den - 0.5f) * inv_z + 0.5f);
        const uint32_t curr_max_fx = has_curr ? ((job->curr_w - 1u) << 8) : 0u;
        const uint32_t curr_max_fy = has_curr ? ((job->curr_h - 1u) << 8) : 0u;
        const uint32_t curr_fy = has_curr ? static_cast<uint32_t>(nv * static_cast<float>(curr_max_fy)) : 0u;
        const uint32_t prev_fy = has_prev ? static_cast<uint32_t>(nv * static_cast<float>((job->prev_h - 1u) << 8)) : 0u;
        const float fy = static_cast<float>(y);

        for (uint32_t x = 0u; x < w; ++x) {
            uint32_t col = base_grad;
            if (has_curr || has_prev) {
                const float nu = clamp_01((static_cast<float>(x) * inv_w_den - 0.5f) * inv_z + 0.5f + job->cam_pan_x);
                uint32_t c_curr = base_grad;
                if (has_curr) {
                    const uint32_t fx = static_cast<uint32_t>(nu * static_cast<float>(curr_max_fx));
                    const uint32_t cc = sample_bilinear(job->pic_curr, job->curr_w, job->curr_h, fx, curr_fy);
                    const uint32_t fx_l = (fx > 192u) ? (fx - 192u) : 0u;
                    const uint32_t fx_r = (fx + 192u < curr_max_fx) ? (fx + 192u) : curr_max_fx;
                    const uint32_t fy_u = (curr_fy > 192u) ? (curr_fy - 192u) : 0u;
                    const uint32_t fy_d = (curr_fy + 192u < curr_max_fy) ? (curr_fy + 192u) : curr_max_fy;
                    const uint32_t c0 = sample_bilinear(job->pic_curr, job->curr_w, job->curr_h, fx_l, curr_fy);
                    const uint32_t c1 = sample_bilinear(job->pic_curr, job->curr_w, job->curr_h, fx_r, curr_fy);
                    const uint32_t c2 = sample_bilinear(job->pic_curr, job->curr_w, job->curr_h, fx, fy_u);
                    const uint32_t c3 = sample_bilinear(job->pic_curr, job->curr_w, job->curr_h, fx, fy_d);
                    const int32_t sr = static_cast<int32_t>(cc & 0xFFu);
                    const int32_t sg = static_cast<int32_t>((cc >> 8) & 0xFFu);
                    const int32_t sb = static_cast<int32_t>((cc >> 16) & 0xFFu);
                    const int32_t ar = static_cast<int32_t>(((c0 & 0xFFu) + (c1 & 0xFFu) + (c2 & 0xFFu) + (c3 & 0xFFu)) >> 2);
                    const int32_t ag = static_cast<int32_t>((((c0 >> 8) & 0xFFu) + ((c1 >> 8) & 0xFFu) + ((c2 >> 8) & 0xFFu) + ((c3 >> 8) & 0xFFu)) >> 2);
                    const int32_t ab = static_cast<int32_t>((((c0 >> 16) & 0xFFu) + ((c1 >> 16) & 0xFFu) + ((c2 >> 16) & 0xFFu) + ((c3 >> 16) & 0xFFu)) >> 2);
                    const int32_t ur = std::clamp(sr + ((sr - ar) * 3) / 8, 0, 255);
                    const int32_t ug = std::clamp(sg + ((sg - ag) * 3) / 8, 0, 255);
                    const int32_t ub = std::clamp(sb + ((sb - ab) * 3) / 8, 0, 255);
                    c_curr = 0xFF000000u | (static_cast<uint32_t>(ub) << 16) | (static_cast<uint32_t>(ug) << 8) | static_cast<uint32_t>(ur);
                }
                if (has_prev) {
                    const uint32_t pfx = static_cast<uint32_t>(nu * static_cast<float>((job->prev_w - 1u) << 8));
                    const uint32_t c_prev = sample_bilinear(job->pic_prev, job->prev_w, job->prev_h, pfx, prev_fy);
                    col = lerp_rgba(c_prev, c_curr, job->crossfade);
                } else {
                    col = c_curr;
                }
                // Subtle left-side atmospheric vignette so hero title & stats read crisply over bright art
                uint32_t lv = vig;
                if (x < 920u) {
                    const uint32_t lfade = ((920u - x) * 92u) / 920u;
                    lv = (lv > lfade + 42u) ? (lv - lfade) : 42u;
                }
                const uint32_t ilv = 256u - lv;
                const uint32_t r = (((col & 0xFFu) * lv) + (9u * ilv)) >> 8;
                const uint32_t g = ((((col >> 8) & 0xFFu) * lv) + (11u * ilv)) >> 8;
                const uint32_t b = ((((col >> 16) & 0xFFu) * lv) + (16u * ilv)) >> 8;
                col = 0xFF000000u | (b << 16) | (g << 8) | r;
            } else if (y < 600u) {
                const int32_t dx = static_cast<int32_t>(x) - static_cast<int32_t>((w * 3u) / 5u);
                const int32_t dy = static_cast<int32_t>(y) - 180;
                const uint32_t d2 = static_cast<uint32_t>(dx * dx) / 2800u + static_cast<uint32_t>(dy * dy) / 620u;
                if (d2 < 256u) {
                    const uint32_t ga = ((256u - d2) * 26u) >> 8;
                    col = add_glow(col, a1, ga);
                }
            }

            // Ultra-subtle ambient silk ribbons ONLY when no full-bleed hero artwork is active
            if (job->show_waves && !has_curr && !has_prev && x < UiCanvas::kDefaultWidth) {
                const float d1 = fy - job->wave1_y[x];
                const float h1 = job->wave1_h[x];
                if (d1 >= -4.0f && d1 <= h1) {
                    if (d1 < 0.0f) {
                        const uint32_t edge_a = static_cast<uint32_t>((4.0f + d1) * 7.0f);
                        col = add_glow(col, a1_hi, edge_a);
                    } else {
                        const float u = 1.0f - (d1 * job->wave1_inv_h[x]);
                        const float falloff = u * u;
                        uint32_t a = static_cast<uint32_t>(falloff * 24.0f);
                        if (d1 < 3.0f) {
                            a += static_cast<uint32_t>((3.0f - d1) * 8.0f);
                        }
                        col = add_glow(col, a1, a);
                    }
                }
                const float d2 = fy - job->wave2_y[x];
                const float h2 = job->wave2_h[x];
                if (d2 >= -4.0f && d2 <= h2) {
                    if (d2 < 0.0f) {
                        const uint32_t edge_a = static_cast<uint32_t>((4.0f + d2) * 5.0f);
                        col = add_glow(col, a2_hi, edge_a);
                    } else {
                        const float u = 1.0f - (d2 * job->wave2_inv_h[x]);
                        const float falloff = u * u;
                        uint32_t a = static_cast<uint32_t>(falloff * 18.0f);
                        if (d2 < 2.5f) {
                            a += static_cast<uint32_t>((2.5f - d2) * 6.0f);
                        }
                        col = add_glow(col, a2, a);
                    }
                }
            }

            if (tiled) {
                *reinterpret_cast<uint32_t*>(
                    job->dst_bytes + static_cast<size_t>(yb + g_tile_x_blk[x] + (yx ^ g_tile_x_xor[x]))) = col;
            } else {
                linear_row[x] = col;
            }
        }
    }
}

struct CpuBlurJob {
    const UiCanvas* canvas = nullptr;
    uint32_t* tmp_half = nullptr;
    uint32_t* dst_half = nullptr;
    uint32_t hw = 0u;
    uint32_t hh = 0u;
};

void cpu_blur_h_worker(uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const CpuBlurJob*>(ctx_ptr);
    const uint32_t y0 = (strip * job->hh) / 16u;
    const uint32_t y1 = ((strip + 1u) * job->hh) / 16u;
    const int32_t max_x = static_cast<int32_t>(job->canvas->width()) - 1;
    static constexpr int32_t kOffs[9] = {-16, -12, -8, -4, 0, 4, 8, 12, 16};
    static constexpr uint32_t kWts[9] = {8u, 18u, 32u, 46u, 48u, 46u, 32u, 18u, 8u};
    const bool linear = (job->canvas->layout() == SurfaceLayout::LinearRgba8);
    const uint32_t* src_lin = job->canvas->pixels();
    const uint32_t sw = job->canvas->width();

    for (uint32_t hy = y0; hy < y1; ++hy) {
        const uint32_t cy = hy * 2u;
        const uint32_t* row = linear ? (src_lin + static_cast<size_t>(cy) * sw) : nullptr;
        uint32_t* out_row = job->tmp_half + static_cast<size_t>(hy) * job->hw;
        for (uint32_t hx = 0u; hx < job->hw; ++hx) {
            const int32_t cx = static_cast<int32_t>(hx * 2u);
            uint32_t sr = 0u, sg = 0u, sb = 0u;
            for (int i = 0; i < 9; ++i) {
                const int32_t sx = std::clamp(cx + kOffs[i], 0, max_x);
                const uint32_t px = linear ? row[sx] : job->canvas->get_pixel(sx, static_cast<int32_t>(cy));
                const uint32_t wt = kWts[i];
                sr += (px & 0xFFu) * wt;
                sg += ((px >> 8) & 0xFFu) * wt;
                sb += ((px >> 16) & 0xFFu) * wt;
            }
            out_row[hx] = 0xFF000000u | ((sb >> 8) << 16) | ((sg >> 8) << 8) | (sr >> 8);
        }
    }
}

void cpu_blur_v_worker(uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const CpuBlurJob*>(ctx_ptr);
    const uint32_t y0 = (strip * job->hh) / 16u;
    const uint32_t y1 = ((strip + 1u) * job->hh) / 16u;
    const int32_t max_y = static_cast<int32_t>(job->hh) - 1;
    static constexpr int32_t kOffs[9] = {-8, -6, -4, -2, 0, 2, 4, 6, 8};
    static constexpr uint32_t kWts[9] = {8u, 18u, 32u, 46u, 48u, 46u, 32u, 18u, 8u};

    for (uint32_t hy = y0; hy < y1; ++hy) {
        uint32_t* out_row = job->dst_half + static_cast<size_t>(hy) * job->hw;
        for (uint32_t hx = 0u; hx < job->hw; ++hx) {
            uint32_t sr = 0u, sg = 0u, sb = 0u;
            for (int i = 0; i < 9; ++i) {
                const int32_t sy = std::clamp(static_cast<int32_t>(hy) + kOffs[i], 0, max_y);
                const uint32_t px = job->tmp_half[static_cast<size_t>(sy) * job->hw + hx];
                const uint32_t wt = kWts[i];
                sr += (px & 0xFFu) * wt;
                sg += ((px >> 8) & 0xFFu) * wt;
                sb += ((px >> 16) & 0xFFu) * wt;
            }
            int32_t r = static_cast<int32_t>(sr >> 8);
            int32_t g = static_cast<int32_t>(sg >> 8);
            int32_t b = static_cast<int32_t>(sb >> 8);
            const int32_t luma = (r * 77 + g * 150 + b * 29) >> 8;
            r = std::clamp(luma + ((r - luma) * 37) / 32, 0, 255);
            g = std::clamp(luma + ((g - luma) * 37) / 32, 0, 255);
            b = std::clamp(luma + ((b - luma) * 37) / 32, 0, 255);
            out_row[hx] = 0xFF000000u | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(r);
        }
    }
}

}  // namespace

void UiCanvas::attach_blur_backdrop(const uint32_t* blur_pixels, uint32_t blur_w, uint32_t blur_h) noexcept {
    blur_pixels_ = blur_pixels;
    blur_w_ = blur_w;
    blur_h_ = blur_h;
}

void UiCanvas::compute_frosted_blur_cpu(uint32_t* dst_half, uint32_t* tmp_half) const noexcept {
    if (!valid() || !dst_half || !tmp_half || width_ < 2u || height_ < 2u) return;
    CpuBlurJob job{this, tmp_half, dst_half, width_ >> 1, height_ >> 1};
    platform::parallel_for(16u, &cpu_blur_h_worker, &job);
    platform::parallel_for(16u, &cpu_blur_v_worker, &job);
}

void UiCanvas::ensure_ps5_tile_lut() noexcept {
    if (g_tile_lut_ready) return;
    for (uint32_t x = 0u; x < kDefaultWidth; ++x) {
        g_tile_x_blk[x] = (x >> 7) << 16;
        g_tile_x_xor[x] = ((x << 2) & 0xcu) ^ ((x << 5) & 0x380u) ^ ((x << 4) & 0x400u) ^
                          ((x << 6) & 0x800u) ^ ((x << 9) & 0xa000u);
    }
    g_tile_lut_ready = true;
}

void UiCanvas::attach(uint32_t* pixels, uint32_t width, uint32_t height, SurfaceLayout layout) noexcept {
    pixels_ = pixels;
    width_ = width;
    height_ = height;
    layout_ = layout;
    if (layout_ == SurfaceLayout::Ps5TiledRgba8) {
        ensure_ps5_tile_lut();
    }
    reset_scissor();
}

void UiCanvas::set_scissor(int32_t x, int32_t y, int32_t w, int32_t h) noexcept {
    const int32_t x0 = std::clamp<int32_t>(x, 0, static_cast<int32_t>(width_));
    const int32_t y0 = std::clamp<int32_t>(y, 0, static_cast<int32_t>(height_));
    const int32_t x1 = std::clamp<int32_t>(x + w, x0, static_cast<int32_t>(width_));
    const int32_t y1 = std::clamp<int32_t>(y + h, y0, static_cast<int32_t>(height_));
    scissor_ = Rect{x0, y0, x1 - x0, y1 - y0};
}

void UiCanvas::reset_scissor() noexcept {
    scissor_ = Rect{0, 0, static_cast<int32_t>(width_), static_cast<int32_t>(height_)};
}

size_t UiCanvas::pixel_byte_offset(uint32_t x, uint32_t y) const noexcept {
    if (layout_ == SurfaceLayout::Ps5TiledRgba8) {
        return static_cast<size_t>(ps5_y_blk(y) + g_tile_x_blk[x] + (ps5_y_xor(y) ^ g_tile_x_xor[x]));
    }
    return (static_cast<size_t>(y) * width_ + x) * sizeof(uint32_t);
}

void UiCanvas::put_pixel_blend(int32_t x, int32_t y, uint32_t color) noexcept {
    const uint8_t a = static_cast<uint8_t>(color >> 24);
    put_pixel_alpha(x, y, color, a);
}

void UiCanvas::put_pixel_alpha(int32_t x, int32_t y, uint32_t rgb_color, uint8_t alpha) noexcept {
    if (!pixels_ || alpha == 0u) return;
    if (x < scissor_.x || y < scissor_.y ||
        x >= scissor_.x + scissor_.w || y >= scissor_.y + scissor_.h) {
        return;
    }
    auto* bytes = reinterpret_cast<uint8_t*>(pixels_);
    auto* px = reinterpret_cast<uint32_t*>(
        bytes + pixel_byte_offset(static_cast<uint32_t>(x), static_cast<uint32_t>(y)));
    *px = (alpha == 255u) ? (rgb_color | 0xFF000000u) : blend_over(*px, rgb_color, alpha);
}

uint32_t UiCanvas::get_pixel(int32_t x, int32_t y) const noexcept {
    if (!pixels_ || x < 0 || y < 0 ||
        x >= static_cast<int32_t>(width_) || y >= static_cast<int32_t>(height_)) {
        return 0u;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(pixels_);
    return *reinterpret_cast<const uint32_t*>(
        bytes + pixel_byte_offset(static_cast<uint32_t>(x), static_cast<uint32_t>(y)));
}

void UiCanvas::fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) noexcept {
    if (!pixels_ || w <= 0 || h <= 0) return;
    const uint32_t alpha = color >> 24;
    if (alpha == 0u) return;

    const int32_t x0 = std::max(x, scissor_.x);
    const int32_t y0 = std::max(y, scissor_.y);
    const int32_t x1 = std::min(x + w, scissor_.x + scissor_.w);
    const int32_t y1 = std::min(y + h, scissor_.y + scissor_.h);
    if (x0 >= x1 || y0 >= y1) return;

    auto* bytes = reinterpret_cast<uint8_t*>(pixels_);
    const uint32_t opaque = color | 0xFF000000u;
    if (layout_ == SurfaceLayout::Ps5TiledRgba8) {
        for (int32_t row = y0; row < y1; ++row) {
            const uint32_t yb = ps5_y_blk(static_cast<uint32_t>(row));
            const uint32_t yx = ps5_y_xor(static_cast<uint32_t>(row));
            for (int32_t col = x0; col < x1; ++col) {
                auto* px = reinterpret_cast<uint32_t*>(
                    bytes + static_cast<size_t>(yb + g_tile_x_blk[col] + (yx ^ g_tile_x_xor[col])));
                *px = (alpha == 255u) ? opaque : blend_over(*px, color, alpha);
            }
        }
    } else {
        for (int32_t row = y0; row < y1; ++row) {
            uint32_t* dst = pixels_ + static_cast<size_t>(row) * width_ + x0;
            const int32_t span = x1 - x0;
            if (alpha == 255u) {
                for (int32_t i = 0; i < span; ++i) dst[i] = opaque;
            } else {
                for (int32_t i = 0; i < span; ++i) dst[i] = blend_over(dst[i], color, alpha);
            }
        }
    }
}

void UiCanvas::fill_gradient_v(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t top_col, uint32_t bot_col) noexcept {
    if (!pixels_ || w <= 0 || h <= 0) return;
    const int32_t y0 = std::max(y, scissor_.y);
    const int32_t y1 = std::min(y + h, scissor_.y + scissor_.h);
    const int32_t denom = (h > 1) ? (h - 1) : 1;
    for (int32_t row = y0; row < y1; ++row) {
        const uint8_t t = static_cast<uint8_t>(((row - y) * 255) / denom);
        fill_rect(x, row, w, 1, lerp_rgba(top_col, bot_col, t));
    }
}

void UiCanvas::fill_gradient_h(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t left_col, uint32_t right_col) noexcept {
    if (!pixels_ || w <= 0 || h <= 0) return;
    const int32_t x0 = std::max(x, scissor_.x);
    const int32_t x1 = std::min(x + w, scissor_.x + scissor_.w);
    const int32_t denom = (w > 1) ? (w - 1) : 1;
    for (int32_t col = x0; col < x1; ++col) {
        const uint8_t t = static_cast<uint8_t>(((col - x) * 255) / denom);
        fill_rect(col, y, 1, h, lerp_rgba(left_col, right_col, t));
    }
}

void UiCanvas::fill_rounded_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius, uint32_t color) noexcept {
    if (!pixels_ || w <= 0 || h <= 0) return;
    const uint32_t base_a = color >> 24;
    if (base_a == 0u) return;

    const int32_t max_r = std::min(w, h) / 2;
    const int32_t r = std::clamp(radius, 0, max_r);
    if (r <= 0) {
        fill_rect(x, y, w, h, color);
        return;
    }

    // Fast path for non-corner interior bands (zero sqrt!).
    fill_rect(x + r, y, w - 2 * r, h, color);
    fill_rect(x, y + r, r, h - 2 * r, color);
    fill_rect(x + w - r, y + r, r, h - 2 * r, color);

    // Anti-aliased 4 corner quadrants (only 4 * r * r pixels!).
    const float cx = static_cast<float>(x) + static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    const float hw = static_cast<float>(w) * 0.5f;
    const float hh = static_cast<float>(h) * 0.5f;
    const float rf = static_cast<float>(r);

    auto draw_corner = [&](int32_t bx, int32_t by) noexcept {
        for (int32_t py = by; py < by + r; ++py) {
            for (int32_t px = bx; px < bx + r; ++px) {
                const uint8_t cov = rounded_box_coverage(
                    static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, hw, hh, rf);
                if (cov > 0u) {
                    const uint8_t a = static_cast<uint8_t>((base_a * static_cast<uint32_t>(cov) + 127u) / 255u);
                    put_pixel_alpha(px, py, color, a);
                }
            }
        }
    };
    draw_corner(x, y);
    draw_corner(x + w - r, y);
    draw_corner(x, y + h - r);
    draw_corner(x + w - r, y + h - r);
}

void UiCanvas::stroke_rounded_rect(int32_t x,
                                   int32_t y,
                                   int32_t w,
                                   int32_t h,
                                   int32_t radius,
                                   int32_t thickness,
                                   uint32_t color) noexcept {
    if (!pixels_ || w <= 0 || h <= 0 || thickness <= 0) return;
    const uint32_t base_a = color >> 24;
    if (base_a == 0u) return;

    const int32_t max_r = std::min(w, h) / 2;
    const int32_t r = std::clamp(radius, 0, max_r);
    const int32_t t = std::min(thickness, max_r);
    if (r <= 0) {
        fill_rect(x, y, w, t, color);
        fill_rect(x, y + h - t, w, t, color);
        fill_rect(x, y + t, t, h - 2 * t, color);
        fill_rect(x + w - t, y + t, t, h - 2 * t, color);
        return;
    }

    // Straight edges between corners
    const int32_t band = std::max(r, t);
    fill_rect(x + band, y, w - 2 * band, t, color);
    fill_rect(x + band, y + h - t, w - 2 * band, t, color);
    fill_rect(x, y + band, t, h - 2 * band, color);
    fill_rect(x + w - t, y + band, t, h - 2 * band, color);

    const float cx = static_cast<float>(x) + static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    const float hw = static_cast<float>(w) * 0.5f;
    const float hh = static_cast<float>(h) * 0.5f;
    const float rf = static_cast<float>(r);
    const float tf = static_cast<float>(t);
    const float inner_r = (rf > tf) ? (rf - tf) : 0.0f;

    auto draw_corner = [&](int32_t bx, int32_t by) noexcept {
        for (int32_t py = by; py < by + band; ++py) {
            for (int32_t px = bx; px < bx + band; ++px) {
                const float fx = static_cast<float>(px) + 0.5f;
                const float fy = static_cast<float>(py) + 0.5f;
                const uint8_t outer = rounded_box_coverage(fx, fy, cx, cy, hw, hh, rf);
                if (outer == 0u) continue;
                const uint8_t inner = rounded_box_coverage(fx, fy, cx, cy, hw - tf, hh - tf, inner_r);
                const uint32_t ring = (outer > inner) ? static_cast<uint32_t>(outer - inner) : 0u;
                if (ring > 0u) {
                    const uint8_t a = static_cast<uint8_t>((base_a * ring + 127u) / 255u);
                    put_pixel_alpha(px, py, color, a);
                }
            }
        }
    };
    draw_corner(x, y);
    draw_corner(x + w - band, y);
    draw_corner(x, y + h - band);
    draw_corner(x + w - band, y + h - band);
}

void UiCanvas::draw_drop_shadow(int32_t x,
                                int32_t y,
                                int32_t w,
                                int32_t h,
                                int32_t radius,
                                int32_t spread,
                                uint8_t max_alpha) noexcept {
    if (!pixels_ || w <= 0 || h <= 0 || spread <= 0 || max_alpha == 0u) return;
    // Fast perimeter-only soft drop shadow: only strokes the visible outer skirt instead of
    // alpha-blending hundreds of thousands of pixels hidden underneath opaque tiles!
    const int32_t pad1 = std::max(2, spread / 2);
    const int32_t pad2 = std::max(4, spread);
    const uint8_t a_outer = static_cast<uint8_t>((static_cast<uint32_t>(max_alpha) * 3u) / 10u);
    const uint8_t a_inner = static_cast<uint8_t>((static_cast<uint32_t>(max_alpha) * 5u) / 10u);
    stroke_rounded_rect(x - pad2, y - pad2 / 2 + 6, w + pad2 * 2, h + pad2 * 2, radius + pad2 / 2, pad2 - pad1 + 2, rgba(0, 0, 0, a_outer));
    stroke_rounded_rect(x - pad1, y - pad1 / 2 + 4, w + pad1 * 2, h + pad1 * 2, radius + pad1 / 2, pad1 + 3, rgba(0, 0, 0, a_inner));
}

void UiCanvas::fill_pill(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) noexcept {
    fill_rounded_rect(x, y, w, h, h / 2, color);
}

void UiCanvas::fill_circle(float cx, float cy, float radius, uint32_t color) noexcept {
    if (!pixels_ || radius <= 0.0f) return;
    const uint32_t base_a = color >> 24;
    if (base_a == 0u) return;

    const int32_t x0 = std::max<int32_t>(scissor_.x, static_cast<int32_t>(core::fmath::floor_f(cx - radius - 1.0f)));
    const int32_t y0 = std::max<int32_t>(scissor_.y, static_cast<int32_t>(core::fmath::floor_f(cy - radius - 1.0f)));
    const int32_t x1 = std::min<int32_t>(scissor_.x + scissor_.w, static_cast<int32_t>(core::fmath::ceil_f(cx + radius + 1.0f)));
    const int32_t y1 = std::min<int32_t>(scissor_.y + scissor_.h, static_cast<int32_t>(core::fmath::ceil_f(cy + radius + 1.0f)));

    for (int32_t py = y0; py < y1; ++py) {
        const float dy = (static_cast<float>(py) + 0.5f) - cy;
        for (int32_t px = x0; px < x1; ++px) {
            const float dx = (static_cast<float>(px) + 0.5f) - cx;
            const float d = core::fmath::sqrt_f(dx * dx + dy * dy);
            const float cov = clamp_01(radius + 0.5f - d);
            if (cov > 0.0f) {
                const uint8_t a = static_cast<uint8_t>((base_a * static_cast<uint32_t>(cov * 255.0f + 0.5f) + 127u) / 255u);
                put_pixel_alpha(px, py, color, a);
            }
        }
    }
}

void UiCanvas::fill_frosted_glass(int32_t x,
                                  int32_t y,
                                  int32_t w,
                                  int32_t h,
                                  int32_t radius,
                                  uint32_t tint_rgba,
                                  uint8_t specular_top_alpha) noexcept {
    if (!pixels_ || w <= 0 || h <= 0) return;
    if (!has_blur_backdrop()) {
        fill_rounded_rect(x, y, w, h, radius, tint_rgba);
        if (specular_top_alpha > 0u && w > radius * 2 + 8) {
            fill_rect(x + radius + 4, y + 1, w - radius * 2 - 8, 1, with_alpha(theme::kSpecularTop, specular_top_alpha));
        }
        return;
    }

    const int32_t x0 = std::max(x, scissor_.x);
    const int32_t y0 = std::max(y, scissor_.y);
    const int32_t x1 = std::min(x + w, scissor_.x + scissor_.w);
    const int32_t y1 = std::min(y + h, scissor_.y + scissor_.h);
    if (x0 >= x1 || y0 >= y1) return;

    const int32_t r = std::clamp(radius, 0, std::min(w, h) / 2);
    const float cx = static_cast<float>(x) + static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    const float hw = static_cast<float>(w) * 0.5f;
    const float hh = static_cast<float>(h) * 0.5f;
    const float rf = static_cast<float>(r);

    const uint32_t tr = tint_rgba & 0xFFu;
    const uint32_t tg = (tint_rgba >> 8) & 0xFFu;
    const uint32_t tb = (tint_rgba >> 16) & 0xFFu;
    // Keep frosted glass genuinely translucent so the real blurred art gleams through!
    const uint32_t ta = std::min<uint32_t>((tint_rgba >> 24), 214u);
    const uint32_t ita = 256u - ta;
    const uint32_t tr_ta = tr * ta;
    const uint32_t tg_ta = tg * ta;
    const uint32_t tb_ta = tb * ta;
    const uint32_t bw = blur_w_;
    const uint32_t bh = blur_h_;
    const bool linear = (layout_ == SurfaceLayout::LinearRgba8);
    const bool exact_half = (bw == (width_ >> 1)) && (bh == (height_ >> 1));

    for (int32_t py = y0; py < y1; ++py) {
        const uint32_t by = exact_half
                                ? std::min<uint32_t>(bh - 1u, static_cast<uint32_t>(py) >> 1)
                                : std::min<uint32_t>(bh - 1u, (static_cast<uint32_t>(py) * bh) / height_);
        const uint32_t* blur_row = blur_pixels_ + static_cast<size_t>(by) * bw;
        uint32_t* dst_row = linear ? (pixels_ + static_cast<size_t>(py) * width_) : nullptr;
        const bool y_in_corner = (r > 0) && ((py < y + r) || (py >= y + h - r));
        const uint32_t rel_y = static_cast<uint32_t>(py - y);
        const uint32_t sheen = (rel_y < 36u) ? ((36u - rel_y) * 12u) / 36u : 0u;
        const bool is_top_edge = (py == y + 1 && specular_top_alpha > 0u);
        const uint32_t spec_r = is_top_edge ? ((255u * specular_top_alpha) >> 8) : 0u;
        const uint32_t spec_g = is_top_edge ? ((250u * specular_top_alpha) >> 8) : 0u;
        const uint32_t spec_b = is_top_edge ? ((244u * specular_top_alpha) >> 8) : 0u;

        for (int32_t px = x0; px < x1; ++px) {
            uint8_t cov = 255u;
            if (y_in_corner && ((px < x + r) || (px >= x + w - r))) {
                cov = rounded_box_coverage(
                    static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, hw, hh, rf);
                if (cov == 0u) continue;
            }
            const uint32_t bx = exact_half
                                    ? std::min<uint32_t>(bw - 1u, static_cast<uint32_t>(px) >> 1)
                                    : std::min<uint32_t>(bw - 1u, (static_cast<uint32_t>(px) * bw) / width_);
            const uint32_t bpx = blur_row[bx];
            uint32_t gr = (((bpx & 0xFFu) * ita + tr_ta) >> 8) + sheen;
            uint32_t gg = ((((bpx >> 8) & 0xFFu) * ita + tg_ta) >> 8) + sheen;
            uint32_t gb = ((((bpx >> 16) & 0xFFu) * ita + tb_ta) >> 8) + sheen;
            if (is_top_edge && px >= x + r + 2 && px < x + w - r - 2) {
                gr += spec_r;
                gg += spec_g;
                gb += spec_b;
            }
            if (gr > 255u) gr = 255u;
            if (gg > 255u) gg = 255u;
            if (gb > 255u) gb = 255u;
            const uint32_t glass_col = 0xFF000000u | (gb << 16) | (gg << 8) | gr;
            if (linear) {
                dst_row[px] = (cov >= 255u) ? glass_col : blend_over(dst_row[px], glass_col, cov);
            } else {
                put_pixel_alpha(px, py, glass_col, cov);
            }
        }
    }
}

void UiCanvas::draw_focus_glow(int32_t x,
                               int32_t y,
                               int32_t w,
                               int32_t h,
                               int32_t radius,
                               uint32_t glow_rgb,
                               float intensity_0_1) noexcept {
    if (!pixels_ || w <= 0 || h <= 0 || intensity_0_1 <= 0.01f) return;
    const float inten = clamp_01(intensity_0_1);
    // 4 expanding soft rings create a rich PS5/OLED luminous outer halo with zero artifacts
    for (int32_t ring = 4; ring >= 1; --ring) {
        const int32_t pad = ring * 4;
        const float falloff = static_cast<float>(5 - ring) / 4.0f;
        const uint8_t a = static_cast<uint8_t>(falloff * falloff * inten * 58.0f);
        if (a > 0u) {
            stroke_rounded_rect(x - pad, y - pad, w + pad * 2, h + pad * 2, radius + pad, 5, with_alpha(glow_rgb, a));
        }
    }
}

void UiCanvas::draw_specular_sweep(int32_t x,
                                   int32_t y,
                                   int32_t w,
                                   int32_t h,
                                   int32_t radius,
                                   float phase_0_1,
                                   uint8_t max_alpha) noexcept {
    if (!pixels_ || w <= 0 || h <= 0 || max_alpha == 0u) return;
    // Sweep travels cleanly across [-0.35 .. +1.35] so it enters and exits smoothly with breathing pause.
    const float p = phase_0_1 * 1.9f - 0.35f;
    if (p < -0.30f || p > 1.30f) return;

    const int32_t x0 = std::max(x, scissor_.x);
    const int32_t y0 = std::max(y, scissor_.y);
    const int32_t x1 = std::min(x + w, scissor_.x + scissor_.w);
    const int32_t y1 = std::min(y + h, scissor_.y + scissor_.h);
    if (x0 >= x1 || y0 >= y1) return;

    const int32_t r = std::clamp(radius, 0, std::min(w, h) / 2);
    const float cx = static_cast<float>(x) + static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    const float hw = static_cast<float>(w) * 0.5f;
    const float hh = static_cast<float>(h) * 0.5f;
    const float rf = static_cast<float>(r);
    const float center_x = static_cast<float>(x) + p * static_cast<float>(w);
    const float half_band = std::max(36.0f, static_cast<float>(w) * 0.16f);
    const float inv_band = 1.0f / half_band;

    for (int32_t py = y0; py < y1; ++py) {
        const float slant = (static_cast<float>(py - y) - hh) * 0.42f;
        const float band_cx = center_x - slant;
        const int32_t bx0 = std::max(x0, static_cast<int32_t>(band_cx - half_band));
        const int32_t bx1 = std::min(x1, static_cast<int32_t>(band_cx + half_band) + 1);
        if (bx0 >= bx1) continue;
        const bool y_in_corner = (r > 0) && ((py < y + r) || (py >= y + h - r));
        for (int32_t px = bx0; px < bx1; ++px) {
            const float dist = core::fmath::fabs_f(static_cast<float>(px) - band_cx) * inv_band;
            if (dist >= 1.0f) continue;
            float u = 1.0f - dist;
            u = u * u;
            uint32_t a = static_cast<uint32_t>(u * static_cast<float>(max_alpha));
            if (y_in_corner && ((px < x + r) || (px >= x + w - r))) {
                const uint8_t cov = rounded_box_coverage(
                    static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, hw, hh, rf);
                a = (a * cov) / 255u;
            }
            if (a > 0u) {
                put_pixel_alpha(px, py, rgba(255, 252, 240), static_cast<uint8_t>(a));
            }
        }
    }
}

void UiCanvas::draw_line(float x0, float y0, float x1, float y1, float thickness, uint32_t color) noexcept {
    if (!pixels_ || thickness <= 0.0f) return;
    const uint32_t base_a = color >> 24;
    if (base_a == 0u) return;
    const float rad = thickness * 0.5f;
    const int32_t min_x = std::max<int32_t>(scissor_.x, static_cast<int32_t>(core::fmath::floor_f(std::min(x0, x1) - rad - 1.0f)));
    const int32_t max_x = std::min<int32_t>(scissor_.x + scissor_.w, static_cast<int32_t>(core::fmath::ceil_f(std::max(x0, x1) + rad + 1.0f)));
    const int32_t min_y = std::max<int32_t>(scissor_.y, static_cast<int32_t>(core::fmath::floor_f(std::min(y0, y1) - rad - 1.0f)));
    const int32_t max_y = std::min<int32_t>(scissor_.y + scissor_.h, static_cast<int32_t>(core::fmath::ceil_f(std::max(y0, y1) + rad + 1.0f)));
    const float vx = x1 - x0;
    const float vy = y1 - y0;
    const float len2 = vx * vx + vy * vy;

    for (int32_t py = min_y; py < max_y; ++py) {
        const float fy = static_cast<float>(py) + 0.5f;
        for (int32_t px = min_x; px < max_x; ++px) {
            const float fx = static_cast<float>(px) + 0.5f;
            float t = 0.0f;
            if (len2 > 1e-6f) {
                t = clamp_01(((fx - x0) * vx + (fy - y0) * vy) / len2);
            }
            const float dx = fx - (x0 + vx * t);
            const float dy = fy - (y0 + vy * t);
            const float d = core::fmath::sqrt_f(dx * dx + dy * dy);
            const float cov = clamp_01(rad + 0.5f - d);
            if (cov > 0.0f) {
                const uint8_t a = static_cast<uint8_t>((base_a * static_cast<uint32_t>(cov * 255.0f + 0.5f) + 127u) / 255u);
                put_pixel_alpha(px, py, color, a);
            }
        }
    }
}

void UiCanvas::draw_sparkline(int32_t x,
                              int32_t y,
                              int32_t w,
                              int32_t h,
                              const float* samples,
                              size_t count,
                              float max_val,
                              uint32_t line_col,
                              uint32_t fill_col) noexcept {
    if (!pixels_ || !samples || count < 2u || w <= 2 || h <= 2 || max_val <= 0.001f) return;
    const float inv_max = 1.0f / max_val;
    const float step_x = static_cast<float>(w - 1) / static_cast<float>(count - 1u);
    for (size_t i = 0u; i + 1u < count; ++i) {
        const float n0 = clamp_01(samples[i] * inv_max);
        const float n1 = clamp_01(samples[i + 1u] * inv_max);
        const float px0 = static_cast<float>(x) + static_cast<float>(i) * step_x;
        const float px1 = static_cast<float>(x) + static_cast<float>(i + 1u) * step_x;
        const float py0 = static_cast<float>(y + h - 1) - n0 * static_cast<float>(h - 2);
        const float py1 = static_cast<float>(y + h - 1) - n1 * static_cast<float>(h - 2);
        if ((fill_col >> 24) > 0u) {
            const int32_t ix0 = static_cast<int32_t>(px0);
            const int32_t ix1 = std::max(ix0 + 1, static_cast<int32_t>(px1));
            const int32_t top_y = static_cast<int32_t>((py0 + py1) * 0.5f);
            fill_rect(ix0, top_y, ix1 - ix0, (y + h) - top_y, fill_col);
        }
        draw_line(px0, py0, px1, py1, 2.0f, line_col);
    }
}

void UiCanvas::blit_image_rounded(int32_t dst_x,
                                  int32_t dst_y,
                                  int32_t dst_w,
                                  int32_t dst_h,
                                  const uint32_t* src,
                                  uint32_t src_w,
                                  uint32_t src_h,
                                  int32_t radius,
                                  uint8_t opacity) noexcept {
    if (!pixels_ || !src || src_w == 0u || src_h == 0u || dst_w <= 0 || dst_h <= 0 || opacity == 0u) {
        return;
    }
    const int32_t x0 = std::max(dst_x, scissor_.x);
    const int32_t y0 = std::max(dst_y, scissor_.y);
    const int32_t x1 = std::min(dst_x + dst_w, scissor_.x + scissor_.w);
    const int32_t y1 = std::min(dst_y + dst_h, scissor_.y + scissor_.h);
    if (x0 >= x1 || y0 >= y1) return;

    const int32_t r = std::clamp(radius, 0, std::min(dst_w, dst_h) / 2);
    const float cx = static_cast<float>(dst_x) + static_cast<float>(dst_w) * 0.5f;
    const float cy = static_cast<float>(dst_y) + static_cast<float>(dst_h) * 0.5f;
    const float hw = static_cast<float>(dst_w) * 0.5f;
    const float hh = static_cast<float>(dst_h) * 0.5f;
    const float rf = static_cast<float>(r);

    const uint32_t sx_max = (src_w > 1u) ? ((src_w - 1u) << 8) : 0u;
    const uint32_t sy_max = (src_h > 1u) ? ((src_h - 1u) << 8) : 0u;
    const uint32_t dw_den = (dst_w > 1) ? static_cast<uint32_t>(dst_w - 1) : 1u;
    const uint32_t dh_den = (dst_h > 1) ? static_cast<uint32_t>(dst_h - 1) : 1u;

    for (int32_t py = y0; py < y1; ++py) {
        const uint32_t fy8 = (static_cast<uint32_t>(py - dst_y) * sy_max) / dh_den;
        const bool y_in_corner = (r > 0) && ((py < dst_y + r) || (py >= dst_y + dst_h - r));
        for (int32_t px = x0; px < x1; ++px) {
            uint32_t mask = opacity;
            if (y_in_corner && ((px < dst_x + r) || (px >= dst_x + dst_w - r))) {
                const uint8_t cov = rounded_box_coverage(
                    static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, hw, hh, rf);
                if (cov == 0u) continue;
                mask = (mask * static_cast<uint32_t>(cov) + 127u) / 255u;
            }
            const uint32_t fx8 = (static_cast<uint32_t>(px - dst_x) * sx_max) / dw_den;
            const uint32_t spx = (src_w > 1u && src_h > 1u)
                                     ? sample_bilinear(src, src_w, src_h, fx8, fy8)
                                     : src[0];
            const uint32_t sa = ((spx >> 24) * mask + 127u) / 255u;
            if (sa > 0u) {
                put_pixel_alpha(px, py, spx, static_cast<uint8_t>(sa));
            }
        }
    }
}

void UiCanvas::blit_image_cover_rounded(int32_t dst_x,
                                        int32_t dst_y,
                                        int32_t dst_w,
                                        int32_t dst_h,
                                        const uint32_t* src,
                                        uint32_t src_w,
                                        uint32_t src_h,
                                        int32_t radius,
                                        uint8_t opacity) noexcept {
    if (!pixels_ || !src || src_w == 0u || src_h == 0u || dst_w <= 0 || dst_h <= 0 || opacity == 0u) {
        return;
    }
    const int32_t x0 = std::max(dst_x, scissor_.x);
    const int32_t y0 = std::max(dst_y, scissor_.y);
    const int32_t x1 = std::min(dst_x + dst_w, scissor_.x + scissor_.w);
    const int32_t y1 = std::min(dst_y + dst_h, scissor_.y + scissor_.h);
    if (x0 >= x1 || y0 >= y1) return;

    const int32_t r = std::clamp(radius, 0, std::min(dst_w, dst_h) / 2);
    const float cx = static_cast<float>(dst_x) + static_cast<float>(dst_w) * 0.5f;
    const float cy = static_cast<float>(dst_y) + static_cast<float>(dst_h) * 0.5f;
    const float hw = static_cast<float>(dst_w) * 0.5f;
    const float hh = static_cast<float>(dst_h) * 0.5f;
    const float rf = static_cast<float>(r);

    const float src_aspect = static_cast<float>(src_w) / static_cast<float>(src_h);
    const float dst_aspect = static_cast<float>(dst_w) / static_cast<float>(dst_h);
    const bool wide_psp_icon = (src_aspect > dst_aspect * 1.38f);

    // Compute cover-crop UV bounds [u0..u1] x [v0..v1] in source pixel space (fixed-point << 8)
    float crop_u0 = 0.0f, crop_u1 = static_cast<float>(src_w - 1u);
    float crop_v0 = 0.0f, crop_v1 = static_cast<float>(src_h - 1u);
    if (src_aspect > dst_aspect) {
        const float keep_w = static_cast<float>(src_h) * dst_aspect;
        const float margin = (static_cast<float>(src_w) - keep_w) * 0.5f;
        crop_u0 = margin;
        crop_u1 = static_cast<float>(src_w - 1u) - margin;
    } else if (src_aspect < dst_aspect) {
        const float keep_h = static_cast<float>(src_w) / dst_aspect;
        const float margin = (static_cast<float>(src_h) - keep_h) * 0.5f;
        crop_v0 = margin;
        crop_v1 = static_cast<float>(src_h - 1u) - margin;
    }

    // Fixed-point 16.16 horizontal stepping for blazing-fast inner loop (zero floats/divisions per pixel!)
    const uint32_t bg_u0_16 = static_cast<uint32_t>(crop_u0 * 65536.0f);
    const uint32_t bg_du_16 = (dst_w > 1)
                                  ? static_cast<uint32_t>(((crop_u1 - crop_u0) * 65536.0f) / static_cast<float>(dst_w - 1))
                                  : 0u;
    const uint32_t fg_du_16 = (dst_w > 1 && src_w > 1u)
                                  ? static_cast<uint32_t>((static_cast<uint64_t>(src_w - 1u) << 16) / static_cast<uint64_t>(dst_w - 1))
                                  : 0u;
    const float inv_dh = (dst_h > 1) ? (1.0f / static_cast<float>(dst_h - 1)) : 0.0f;
    const uint32_t max_sx8 = (src_w > 1u) ? ((src_w - 1u) << 8) : 0u;
    const uint32_t max_sy8 = (src_h > 1u) ? ((src_h - 1u) << 8) : 0u;

    const float fit_h = static_cast<float>(dst_w) / src_aspect;
    const float fit_y0 = (static_cast<float>(dst_h) - fit_h) * 0.5f;
    const float fit_y1 = fit_y0 + fit_h;
    const float feather = std::max(28.0f, fit_h * 0.28f);
    const bool linear = (layout_ == SurfaceLayout::LinearRgba8);
    const bool sample_ok = (src_w > 1u && src_h > 1u);

    for (int32_t py = y0; py < y1; ++py) {
        const float ly = static_cast<float>(py - dst_y);
        const float tv = ly * inv_dh;
        const uint32_t bg_fy8 = std::min<uint32_t>(
            max_sy8, static_cast<uint32_t>((crop_v0 + tv * (crop_v1 - crop_v0)) * 256.0f));
        const bool y_in_corner = (r > 0) && ((py < dst_y + r) || (py >= dst_y + dst_h - r));

        uint8_t fg_t = 0u;
        uint32_t fg_fy8 = 0u;
        if (wide_psp_icon && ly >= fit_y0 && ly <= fit_y1 && fit_h > 1.0f) {
            const float ftv = clamp_01((ly - fit_y0) / fit_h);
            fg_fy8 = std::min<uint32_t>(max_sy8, static_cast<uint32_t>(ftv * static_cast<float>(max_sy8)));
            const float d_top = (ly - fit_y0) / feather;
            const float d_bot = (fit_y1 - ly) / feather;
            fg_t = static_cast<uint8_t>(ease_in_out_cubic(clamp_01(std::min(d_top, d_bot))) * 255.0f + 0.5f);
        }

        uint32_t* dst_row = linear ? (pixels_ + static_cast<size_t>(py) * width_) : nullptr;
        uint32_t bg_u16 = bg_u0_16 + static_cast<uint32_t>(x0 - dst_x) * bg_du_16;
        uint32_t fg_u16 = static_cast<uint32_t>(x0 - dst_x) * fg_du_16;

        for (int32_t px = x0; px < x1; ++px, bg_u16 += bg_du_16, fg_u16 += fg_du_16) {
            uint32_t mask = opacity;
            if (y_in_corner && ((px < dst_x + r) || (px >= dst_x + dst_w - r))) {
                const uint8_t cov = rounded_box_coverage(
                    static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, hw, hh, rf);
                if (cov == 0u) continue;
                mask = (mask * static_cast<uint32_t>(cov) + 127u) / 255u;
            }
            uint32_t spx;
            if (!sample_ok) {
                spx = src[0];
            } else if (!wide_psp_icon) {
                const uint32_t fx8 = std::min<uint32_t>(max_sx8, bg_u16 >> 8);
                spx = sample_bilinear(src, src_w, src_h, fx8, bg_fy8);
            } else if (fg_t == 255u) {
                // Fast path: pure crisp center icon (single bilinear sample, zero lerp!)
                const uint32_t fx8 = std::min<uint32_t>(max_sx8, fg_u16 >> 8);
                spx = sample_bilinear(src, src_w, src_h, fx8, fg_fy8) | 0xFF000000u;
            } else if (fg_t == 0u) {
                // Fast path: top/bottom darkened ambient cover fill (single bilinear sample!)
                const uint32_t fx8 = std::min<uint32_t>(max_sx8, bg_u16 >> 8);
                const uint32_t bpx = sample_bilinear(src, src_w, src_h, fx8, bg_fy8);
                const uint32_t br = ((bpx & 0xFFu) * 168u) >> 8;
                const uint32_t bg = (((bpx >> 8) & 0xFFu) * 168u) >> 8;
                const uint32_t bb = (((bpx >> 16) & 0xFFu) * 168u) >> 8;
                spx = 0xFF000000u | (bb << 16) | (bg << 8) | br;
            } else {
                const uint32_t bfx8 = std::min<uint32_t>(max_sx8, bg_u16 >> 8);
                const uint32_t ffx8 = std::min<uint32_t>(max_sx8, fg_u16 >> 8);
                const uint32_t bpx = sample_bilinear(src, src_w, src_h, bfx8, bg_fy8);
                const uint32_t br = ((bpx & 0xFFu) * 168u) >> 8;
                const uint32_t bg = (((bpx >> 8) & 0xFFu) * 168u) >> 8;
                const uint32_t bb = (((bpx >> 16) & 0xFFu) * 168u) >> 8;
                const uint32_t dark_bg = 0xFF000000u | (bb << 16) | (bg << 8) | br;
                const uint32_t fpx = sample_bilinear(src, src_w, src_h, ffx8, fg_fy8) | 0xFF000000u;
                spx = lerp_rgba(dark_bg, fpx, fg_t);
            }

            if (linear) {
                const uint32_t sa = (spx >= 0xFF000000u) ? mask : (((spx >> 24) * mask + 127u) / 255u);
                if (sa >= 255u) {
                    dst_row[px] = spx | 0xFF000000u;
                } else if (sa > 0u) {
                    dst_row[px] = blend_over(dst_row[px], spx, sa);
                }
            } else {
                const uint32_t sa = ((spx >> 24) * mask + 127u) / 255u;
                if (sa > 0u) {
                    put_pixel_alpha(px, py, spx, static_cast<uint8_t>(sa));
                }
            }
        }
    }
}

void UiCanvas::draw_xmb_backdrop_parallel(float time_sec,
                                          const uint32_t* pic_curr,
                                          uint32_t curr_w,
                                          uint32_t curr_h,
                                          const uint32_t* pic_prev,
                                          uint32_t prev_w,
                                          uint32_t prev_h,
                                          uint8_t crossfade_0_255,
                                          bool show_waves,
                                          uint32_t accent1_rgb,
                                          uint32_t accent2_rgb,
                                          float cam_zoom,
                                          float cam_pan_x) noexcept {
    if (!valid()) return;
    XmbBackdropJob job{};
    job.dst_bytes = reinterpret_cast<uint8_t*>(pixels_);
    job.width = width_;
    job.height = height_;
    job.layout = layout_;
    job.pic_curr = pic_curr;
    job.curr_w = curr_w;
    job.curr_h = curr_h;
    job.pic_prev = pic_prev;
    job.prev_w = prev_w;
    job.prev_h = prev_h;
    job.crossfade = crossfade_0_255;
    job.show_waves = show_waves;
    job.accent1_rgb = accent1_rgb;
    job.accent2_rgb = accent2_rgb;
    job.cam_zoom = cam_zoom;
    job.cam_pan_x = cam_pan_x;

    if (show_waves) {
        // Precompute flowing PSP XMB silk wave curves once per frame (1920 columns -> < 0.05 ms!).
        // vfpu_sin_f takes quadrants (1.0f == pi/2 rad, 4.0f == full 2*pi cycle).
        const float t1 = time_sec * 0.42f;
        const float t2 = time_sec * 0.29f;
        const uint32_t xlim = std::min(width_, kDefaultWidth);
        const float inv_w = 1.0f / static_cast<float>(width_ > 0u ? width_ : 1u);
        const float hf = static_cast<float>(height_);
        for (uint32_t x = 0u; x < xlim; ++x) {
            const float u = static_cast<float>(x) * inv_w;
            const float s1 = core::fmath::vfpu_sin_f(u * 3.4f + t1) * 0.65f +
                             core::fmath::vfpu_sin_f(u * 6.2f - t1 * 0.7f) * 0.35f;
            const float s2 = core::fmath::vfpu_sin_f(u * 2.8f - t2 + 1.3f) * 0.70f +
                             core::fmath::vfpu_sin_f(u * 5.4f + t2 * 0.8f) * 0.30f;
            job.wave1_y[x] = hf * (0.43f + 0.085f * s1);
            job.wave1_h[x] = hf * (0.14f + 0.045f * core::fmath::vfpu_sin_f(u * 2.2f + t1 * 0.5f));
            job.wave1_inv_h[x] = (job.wave1_h[x] > 1.0f) ? (1.0f / job.wave1_h[x]) : 0.0f;
            job.wave2_y[x] = hf * (0.50f + 0.095f * s2);
            job.wave2_h[x] = hf * (0.16f + 0.050f * core::fmath::vfpu_sin_f(u * 1.9f - t2 * 0.6f));
            job.wave2_inv_h[x] = (job.wave2_h[x] > 1.0f) ? (1.0f / job.wave2_h[x]) : 0.0f;
        }
    }

    platform::parallel_for(16u, &xmb_backdrop_strip_worker, &job);
}

void UiCanvas::darken_buffer_copy(uint32_t* dst, const uint32_t* src, size_t word_count, uint8_t keep_256) noexcept {
    if (!dst || !src) return;
    const uint32_t k = static_cast<uint32_t>(keep_256);
    for (size_t i = 0u; i < word_count; ++i) {
        const uint32_t px = src[i];
        const uint32_t r = ((px & 0xFFu) * k) >> 8;
        const uint32_t g = (((px >> 8) & 0xFFu) * k) >> 8;
        const uint32_t b = (((px >> 16) & 0xFFu) * k) >> 8;
        dst[i] = 0xFF000000u | (b << 16) | (g << 8) | r;
    }
}

}  // namespace p5psp::ui
