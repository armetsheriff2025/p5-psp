#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::platform {

/// Persistent PlayStation 5 Oberon RDNA2 (gfx1013) Hardware Compute Runtime (M5.2+).
/// Trivially destructible so it can live safely in PS5 global BSS (no __cxa_atexit).
/// On Host builds, init() returns false cleanly so callers fall back to CPU paths.
class Ps5Rdna2Gpu {
public:
    static constexpr uint32_t kFrameWidth = 1920u;
    static constexpr uint32_t kFrameHeight = 1080u;
    static constexpr uint32_t kBlurWidth = 960u;
    static constexpr uint32_t kBlurHeight = 540u;
    static constexpr uint32_t kPicMaxWidth = 480u;
    static constexpr uint32_t kPicMaxHeight = 272u;
    static constexpr uint32_t kPspMaxSrcWidth = 960u;
    static constexpr uint32_t kPspMaxSrcHeight = 544u;

    bool init() noexcept;
    void shutdown() noexcept;

    [[nodiscard]] bool ready() const noexcept { return ready_; }

    /// Set the active PS5 VideoOut surface dimensions (1920x1080 or Native 4K 3840x2160).
    void set_videoout_dimensions(uint32_t width, uint32_t height) noexcept {
        if (width >= kFrameWidth && height >= kFrameHeight) {
            video_w_ = width;
            video_h_ = height;
        }
    }
    [[nodiscard]] uint32_t videoout_width() const noexcept { return video_w_; }
    [[nodiscard]] uint32_t videoout_height() const noexcept { return video_h_; }

    /// GPU+CPU shared 1920x1080 linear RGBA8888 surface inside the RDNA2 DMEM arena.
    [[nodiscard]] uint32_t* ui_linear_fb() noexcept;

    /// GPU+CPU shared 960x540 half-res Gaussian-blurred frosted-glass backdrop surface.
    [[nodiscard]] uint32_t* ui_blur_fb() noexcept;

    /// Upload current/previous PIC1.PNG artwork into GPU-visible memory (cached by tag; 0-copy if unchanged).
    void sync_ui_backdrop_art(const uint32_t* pic_curr,
                              uint32_t curr_w,
                              uint32_t curr_h,
                              uint64_t curr_tag,
                              const uint32_t* pic_prev,
                              uint32_t prev_w,
                              uint32_t prev_h,
                              uint64_t prev_tag) noexcept;

    /// Render the 1920x1080 Console OS backdrop (PIC1 crossfade + unsharp + Ken Burns + vignette + aurora waves)
    /// directly on the PS5's 2230 MHz RDNA2 GPU (~0.2-0.3 ms!).
    /// Writes into ui_linear_fb() (linear RGBA8888) when dst_tiled_videoout == nullptr,
    /// or directly into a PS5 VideoOut WC_GARLIC tiled buffer when dst_tiled_videoout != nullptr.
    bool render_xmb_backdrop_1080p(float time_sec,
                                   uint8_t crossfade_0_255,
                                   bool show_waves,
                                   uint32_t* dst_tiled_videoout = nullptr,
                                   uint32_t accent1_rgb = 0u,
                                   uint32_t accent2_rgb = 0u,
                                   float cam_zoom = 1.0f,
                                   float cam_pan_x = 0.0f) noexcept;

    /// Build the 960x540 frosted-glass Gaussian backdrop blur on the RDNA2 GPU (~0.25 ms).
    /// When src_1080p == nullptr, blurs ui_linear_fb() (linear). Set src_is_tiled=true to blur a live
    /// PS5 VideoOut tiled gameplay frame directly for the PS5 Control Center overlay!
    bool build_frosted_backdrop_blur(const uint32_t* src_1080p = nullptr,
                                     bool src_is_tiled = false) noexcept;

    /// Blit a 1920x1080 linear RGBA8888 buffer (from ui_linear_fb() or custom src) into PS5 VideoOut
    /// RDNA2-tiled layout on GPU (1:1 at 1080p, or hardware bilinear 2x upscale at Native 4K 3840x2160!).
    bool blit_ui_linear_to_ps5_tiled(uint32_t* dst_tiled_videoout,
                                     const uint32_t* src_1080p = nullptr) noexcept;

    /// Hardware-accelerate PSP framebuffer upscale + optional scanlines + PS5 VideoOut RDNA2 tiling on GPU.
    /// When src_already_gpu_visible is true, reads directly from GPU-mapped DMEM (zero CPU copy!).
    /// When viewport_only is true, leaves pixels outside [vp_x..vp_x+vp_w, vp_y..vp_y+vp_h) untouched (3X HUD).
    bool present_psp_frame_to_videoout(uint32_t* dst_tiled_videoout,
                                       const uint32_t* src_rgba,
                                       uint32_t src_w,
                                       uint32_t src_h,
                                       uint32_t src_stride,
                                       uint32_t vp_x,
                                       uint32_t vp_y,
                                       uint32_t vp_w,
                                       uint32_t vp_h,
                                       bool bilinear,
                                       bool scanlines,
                                       bool viewport_only = false,
                                       bool src_already_gpu_visible = false,
                                       uint8_t display_shader = 0u) noexcept;

    /// M5.3: Hardware-accelerate an entire queued PSP GE HD primitive batch on the PS5 RDNA2 GPU (gfx1013).
    bool rasterize_ge_hd_batch(uint32_t* dst_fb,
                               uint16_t* dst_zb,
                               const void* prims,
                               uint32_t prim_count,
                               const uint32_t* cluts,
                               uint32_t clut_count,
                               uint32_t dst_w,
                               uint32_t dst_h,
                               uint32_t fb_stride) noexcept;

    /// Flush/invalidate CPU cachelines for a GPU-shared DMEM buffer (parallel clflushopt on Zen 2).
    void sync_cpu_gpu_range(void* addr, size_t bytes) noexcept;

    [[nodiscard]] uint64_t last_gpu_dispatch_us() const noexcept { return last_dispatch_us_; }
    [[nodiscard]] uint64_t total_dispatches() const noexcept { return total_dispatches_; }
    [[nodiscard]] uint64_t last_ge_dispatch_us() const noexcept { return last_ge_us_; }
    [[nodiscard]] uint64_t ge_dispatches() const noexcept { return ge_dispatches_; }

private:
    bool ready_ = false;
    [[maybe_unused]] void* arena_va_ = nullptr;
    [[maybe_unused]] int64_t arena_phys_ = 0;
    [[maybe_unused]] size_t arena_bytes_ = 0u;

    [[maybe_unused]] uint32_t slot_idx_ = 0u;
    [[maybe_unused]] uint64_t fence_seq_ = 1u;
    uint64_t last_dispatch_us_ = 0u;
    uint64_t total_dispatches_ = 0u;
    uint64_t last_ge_us_ = 0u;
    uint64_t ge_dispatches_ = 0u;

    [[maybe_unused]] uint32_t video_w_ = kFrameWidth;
    [[maybe_unused]] uint32_t video_h_ = kFrameHeight;
    [[maybe_unused]] uint64_t cached_curr_tag_ = 0u;
    [[maybe_unused]] uint32_t cached_curr_w_ = 0u;
    [[maybe_unused]] uint32_t cached_curr_h_ = 0u;
    [[maybe_unused]] uint64_t cached_prev_tag_ = 0u;
    [[maybe_unused]] uint32_t cached_prev_w_ = 0u;
    [[maybe_unused]] uint32_t cached_prev_h_ = 0u;
};

}  // namespace p5psp::platform
