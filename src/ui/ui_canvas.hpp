#pragma once

#include <cstddef>
#include <cstdint>

#include "ui/ui_anim.hpp"

namespace p5psp::ui {

enum class SurfaceLayout : uint8_t {
    LinearRgba8 = 0u,    // Standard row-major RGBA8888 (Host tests & 1080p visual previews)
    Ps5TiledRgba8 = 1u,  // PS5 RDNA2 64 KiB macro-tile / 4x4 micro-tile 1920x1080 RGBA8
};

struct Rect {
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
};

/// Dual-target clean-room 2D Console OS compositor (zero heap, zero libm, trivially destructible).
/// Operates identically on PS5 RDNA2-tiled 1080p VideoOut buffers and Host linear RGBA8888 buffers.
class UiCanvas {
public:
    static constexpr uint32_t kDefaultWidth = 1920u;
    static constexpr uint32_t kDefaultHeight = 1080u;

    UiCanvas() = default;

    void attach(uint32_t* pixels,
                uint32_t width,
                uint32_t height,
                SurfaceLayout layout) noexcept;

    /// Attach a 960x540 (half-res) Gaussian-blurred backdrop buffer so fill_frosted_glass()
    /// composites real optical frosted glass over PIC1.PNG or live paused gameplay!
    void attach_blur_backdrop(const uint32_t* blur_pixels, uint32_t blur_w, uint32_t blur_h) noexcept;
    void detach_blur_backdrop() noexcept { blur_pixels_ = nullptr; blur_w_ = 0u; blur_h_ = 0u; }
    [[nodiscard]] bool has_blur_backdrop() const noexcept { return blur_pixels_ != nullptr && blur_w_ > 1u && blur_h_ > 1u; }

    /// 16-strip parallel CPU half-res Gaussian frosted-glass blur (exact parity with PS5 RDNA2 blur kernels).
    /// dst_half and tmp_half must each hold (width/2) * (height/2) RGBA8888 pixels.
    void compute_frosted_blur_cpu(uint32_t* dst_half, uint32_t* tmp_half) const noexcept;

    [[nodiscard]] uint32_t width() const noexcept { return width_; }
    [[nodiscard]] uint32_t height() const noexcept { return height_; }
    [[nodiscard]] uint32_t* pixels() const noexcept { return pixels_; }
    [[nodiscard]] SurfaceLayout layout() const noexcept { return layout_; }
    [[nodiscard]] bool valid() const noexcept { return pixels_ != nullptr && width_ > 0u && height_ > 0u; }

    void set_scissor(int32_t x, int32_t y, int32_t w, int32_t h) noexcept;
    void reset_scissor() noexcept;
    [[nodiscard]] Rect scissor() const noexcept { return scissor_; }

    /// Direct single-pixel read/write respecting active surface layout (bounds-checked against scissor).
    void put_pixel_blend(int32_t x, int32_t y, uint32_t color) noexcept;
    void put_pixel_alpha(int32_t x, int32_t y, uint32_t rgb_color, uint8_t alpha) noexcept;
    [[nodiscard]] uint32_t get_pixel(int32_t x, int32_t y) const noexcept;

    void fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) noexcept;
    void fill_gradient_v(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t top_col, uint32_t bot_col) noexcept;
    void fill_gradient_h(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t left_col, uint32_t right_col) noexcept;

    /// Anti-aliased rounded rectangle fill, stroke, pill badge, soft drop shadow, and AA circle.
    void fill_rounded_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius, uint32_t color) noexcept;
    void stroke_rounded_rect(int32_t x,
                             int32_t y,
                             int32_t w,
                             int32_t h,
                             int32_t radius,
                             int32_t thickness,
                             uint32_t color) noexcept;
    void draw_drop_shadow(int32_t x,
                          int32_t y,
                          int32_t w,
                          int32_t h,
                          int32_t radius,
                          int32_t spread,
                          uint8_t max_alpha = 96u) noexcept;
    void fill_pill(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) noexcept;
    void fill_circle(float cx, float cy, float radius, uint32_t color) noexcept;

    /// Real frosted-glass rounded panel: samples attached blurred backdrop (or falls back to tinted glass),
    /// blends obsidian acrylic tint, subtle vertical glass sheen, and a crisp 1px top specular edge.
    void fill_frosted_glass(int32_t x,
                            int32_t y,
                            int32_t w,
                            int32_t h,
                            int32_t radius,
                            uint32_t tint_rgba,
                            uint8_t specular_top_alpha = 56u) noexcept;

    /// Soft multi-ring outer bloom halo around focused tiles and primary buttons.
    void draw_focus_glow(int32_t x,
                         int32_t y,
                         int32_t w,
                         int32_t h,
                         int32_t radius,
                         uint32_t glow_rgb,
                         float intensity_0_1 = 1.0f) noexcept;

    /// Clipped diagonal PlayStation-style specular light sweep gliding across active buttons/cards.
    void draw_specular_sweep(int32_t x,
                             int32_t y,
                             int32_t w,
                             int32_t h,
                             int32_t radius,
                             float phase_0_1,
                             uint8_t max_alpha = 72u) noexcept;

    /// Anti-aliased line segment & frame-time sparkline chart (for live Perf HUD & DualSense tester).
    void draw_line(float x0, float y0, float x1, float y1, float thickness, uint32_t color) noexcept;
    void draw_sparkline(int32_t x,
                        int32_t y,
                        int32_t w,
                        int32_t h,
                        const float* samples,
                        size_t count,
                        float max_val,
                        uint32_t line_col,
                        uint32_t fill_col) noexcept;

    /// Bilinear image blit with anti-aliased rounded corners & optional global opacity (for ICON0.PNG cards).
    void blit_image_rounded(int32_t dst_x,
                            int32_t dst_y,
                            int32_t dst_w,
                            int32_t dst_h,
                            const uint32_t* src,
                            uint32_t src_w,
                            uint32_t src_h,
                            int32_t radius,
                            uint8_t opacity = 255u) noexcept;

    /// Aspect-preserving cover-art rounded square blit:
    /// - Square/portrait artwork fills edge-to-edge via center-crop ("object-fit: cover").
    /// - Wide PSP ICON0.PNG (e.g. 144x80) composites a rich darkened full-bleed cover fill
    ///   with the crisp un-squished icon seamlessly feathered in the center.
    void blit_image_cover_rounded(int32_t dst_x,
                                  int32_t dst_y,
                                  int32_t dst_w,
                                  int32_t dst_h,
                                  const uint32_t* src,
                                  uint32_t src_w,
                                  uint32_t src_h,
                                  int32_t radius,
                                  uint8_t opacity = 255u) noexcept;

    /// 16-strip parallel PS5 + PSP XMB Fusion full-screen backdrop:
    /// cross-fading full-bleed PIC1.PNG (with Ken Burns zoom/parallax & unsharp boost), bottom-dock vignette,
    /// and 60 fps adaptive dual-tone aurora silk wave ribbons.
    void draw_xmb_backdrop_parallel(float time_sec,
                                    const uint32_t* pic_curr,
                                    uint32_t curr_w,
                                    uint32_t curr_h,
                                    const uint32_t* pic_prev,
                                    uint32_t prev_w,
                                    uint32_t prev_h,
                                    uint8_t crossfade_0_255,
                                    bool show_waves = true,
                                    uint32_t accent1_rgb = 0u,
                                    uint32_t accent2_rgb = 0u,
                                    float cam_zoom = 1.0f,
                                    float cam_pan_x = 0.0f) noexcept;

    /// Fast tiled-safe darken copy for freezing live gameplay behind the Control Center overlay.
    static void darken_buffer_copy(uint32_t* dst, const uint32_t* src, size_t word_count, uint8_t keep_256 = 110u) noexcept;

private:
    static void ensure_ps5_tile_lut() noexcept;
    [[nodiscard]] size_t pixel_byte_offset(uint32_t x, uint32_t y) const noexcept;

    uint32_t* pixels_ = nullptr;
    uint32_t width_ = 0u;
    uint32_t height_ = 0u;
    SurfaceLayout layout_ = SurfaceLayout::LinearRgba8;
    Rect scissor_{};
    const uint32_t* blur_pixels_ = nullptr;
    uint32_t blur_w_ = 0u;
    uint32_t blur_h_ = 0u;
};

}  // namespace p5psp::ui
