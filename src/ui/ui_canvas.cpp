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
    const uint32_t curr_fx_step = has_curr ? (((job->curr_w - 1u) << 16) / w_den) : 0u;
    const uint32_t prev_fx_step = has_prev ? (((job->prev_w - 1u) << 16) / w_den) : 0u;

    for (uint32_t y = y0; y < y1; ++y) {
        const uint32_t yb = tiled ? ps5_y_blk(y) : 0u;
        const uint32_t yx = tiled ? ps5_y_xor(y) : 0u;
        uint32_t* linear_row = tiled ? nullptr : (reinterpret_cast<uint32_t*>(job->dst_bytes) + static_cast<size_t>(y) * w);

        // Midnight PlayStation fallback gradient (top #080E1E -> mid #101D3D -> bottom #070B16).
        const uint32_t grad_r = 7u + ((y < h / 2u ? y : (h - y)) * 18u) / h;
        const uint32_t grad_g = 11u + ((y < h / 2u ? y : (h - y)) * 32u) / h;
        const uint32_t grad_b = 22u + ((y < h / 2u ? y : (h - y)) * 74u) / h;
        const uint32_t base_grad = rgba(static_cast<uint8_t>(grad_r),
                                        static_cast<uint8_t>(grad_g),
                                        static_cast<uint8_t>(grad_b));

        // Vertical cinematic vignette: keeps top bright for artwork, deepens smoothly toward bottom action bar.
        const uint32_t y_norm = (y * 256u) / h_den;
        uint32_t vig = 212u;
        if (y_norm < 32u) {
            vig = 148u + (y_norm * 2u);
        } else if (y_norm > 110u) {
            const uint32_t t = y_norm - 110u;  // 0..146
            const uint32_t drop = (t * 164u) / 146u;
            vig = (212u > drop) ? (212u - drop) : 48u;
        }

        const uint32_t curr_fy = has_curr ? ((y * ((job->curr_h - 1u) << 8)) / h_den) : 0u;
        const uint32_t prev_fy = has_prev ? ((y * ((job->prev_h - 1u) << 8)) / h_den) : 0u;
        const float fy = static_cast<float>(y);
        uint32_t curr_fx16 = 0u;
        uint32_t prev_fx16 = 0u;

        for (uint32_t x = 0u; x < w; ++x) {
            uint32_t col = base_grad;
            if (has_curr || has_prev) {
                uint32_t c_curr = base_grad;
                if (has_curr) {
                    c_curr = sample_bilinear(job->pic_curr, job->curr_w, job->curr_h, curr_fx16 >> 8, curr_fy);
                    curr_fx16 += curr_fx_step;
                }
                if (has_prev) {
                    const uint32_t c_prev = sample_bilinear(job->pic_prev, job->prev_w, job->prev_h, prev_fx16 >> 8, prev_fy);
                    prev_fx16 += prev_fx_step;
                    col = lerp_rgba(c_prev, c_curr, job->crossfade);
                } else {
                    col = c_curr;
                }
                // Apply cinematic vignette + slight left-edge darkening for Hero Title legibility.
                uint32_t lv = vig;
                if (x < 640u && y > 460u) {
                    const uint32_t lfade = ((640u - x) * 35u) >> 9;
                    lv = (lv > lfade + 38u) ? (lv - lfade) : 38u;
                }
                const uint32_t ilv = 256u - lv;
                const uint32_t r = (((col & 0xFFu) * lv) + (8u * ilv)) >> 8;
                const uint32_t g = ((((col >> 8) & 0xFFu) * lv) + (13u * ilv)) >> 8;
                const uint32_t b = ((((col >> 16) & 0xFFu) * lv) + (26u * ilv)) >> 8;
                col = 0xFF000000u | (b << 16) | (g << 8) | r;
            }

            // PSP XMB flowing silk waves overlay (2 counter-phase translucent ribbons with bright crest).
            if (job->show_waves && x < UiCanvas::kDefaultWidth) {
                const float d1 = fy - job->wave1_y[x];
                const float h1 = job->wave1_h[x];
                if (d1 >= -4.0f && d1 <= h1) {
                    if (d1 < 0.0f) {
                        const uint32_t edge_a = static_cast<uint32_t>((4.0f + d1) * 18.0f);
                        col = add_glow(col, rgba(130, 210, 255), edge_a);
                    } else {
                        const float u = 1.0f - (d1 * job->wave1_inv_h[x]);
                        const float falloff = u * u;
                        uint32_t a = static_cast<uint32_t>(falloff * 68.0f);
                        if (d1 < 3.5f) {
                            a += static_cast<uint32_t>((3.5f - d1) * 20.0f);
                        }
                        col = add_glow(col, rgba(58, 158, 255), a);
                    }
                }
                const float d2 = fy - job->wave2_y[x];
                const float h2 = job->wave2_h[x];
                if (d2 >= -4.0f && d2 <= h2) {
                    if (d2 < 0.0f) {
                        const uint32_t edge_a = static_cast<uint32_t>((4.0f + d2) * 14.0f);
                        col = add_glow(col, rgba(180, 145, 255), edge_a);
                    } else {
                        const float u = 1.0f - (d2 * job->wave2_inv_h[x]);
                        const float falloff = u * u;
                        uint32_t a = static_cast<uint32_t>(falloff * 50.0f);
                        if (d2 < 3.0f) {
                            a += static_cast<uint32_t>((3.0f - d2) * 16.0f);
                        }
                        col = add_glow(col, rgba(128, 92, 255), a);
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

}  // namespace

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
    // Soft 2-layer feathered shadow offset slightly downward (+4px) for natural elevation.
    constexpr int32_t kLayers = 2;
    for (int32_t i = kLayers; i >= 1; --i) {
        const int32_t pad = (spread * i) / kLayers;
        const uint8_t a = static_cast<uint8_t>((static_cast<uint32_t>(max_alpha) * (kLayers + 1 - i)) / (kLayers * 2));
        fill_rounded_rect(x - pad, y - pad / 2 + 4, w + pad * 2, h + pad * 2, radius + pad / 2, rgba(0, 0, 0, a));
    }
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

void UiCanvas::draw_xmb_backdrop_parallel(float time_sec,
                                          const uint32_t* pic_curr,
                                          uint32_t curr_w,
                                          uint32_t curr_h,
                                          const uint32_t* pic_prev,
                                          uint32_t prev_w,
                                          uint32_t prev_h,
                                          uint8_t crossfade_0_255,
                                          bool show_waves) noexcept {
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
