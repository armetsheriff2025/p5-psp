#pragma once

#include <cstddef>
#include <cstdint>

#include "core/memory/psp_memory.hpp"

namespace p5psp::gpu {

/// Clean-room PSP Graphics Engine (GE) command list processor & 480x272 software 2D/3D rasterizer.
/// Zero dynamic heap allocation: all hardware registers, matrices, and CLUT RAM live inline.
class PspGe {
public:
    static constexpr uint32_t kScreenWidth = 480u;
    static constexpr uint32_t kScreenHeight = 272u;
    /// Maximum HD scale (backing-store geometry). The active scale is runtime-selectable
    /// (8x = 3840x2176 Native 4K + 8K-class RGSS on RDNA2, 4x = 1920x1088, 2x = 960x544, 1.5x = 720x408, 1x = 480x272)
    /// via set_hd_scale(); HD buffers always use a fixed row stride of kHdWidth pixels regardless of the active scale.
    static constexpr uint32_t kHdScale = 8u;
    static constexpr uint32_t kHdWidth = kScreenWidth * kHdScale;    // 3840 (row stride)
    static constexpr uint32_t kHdHeight = kScreenHeight * kHdScale;  // 2176 (max rows)
    static constexpr uint32_t kHdStrips = 16u;                       // parallel strip count

    /// Compact queued primitive for parallel 16-strip 2x HD (960x544 RGBA8888) rasterization.
    struct HdQueuedPrim {
        // Primitive type: 0 = triangle, 1 = sprite/2D quad, 2 = clear rect
        uint8_t kind = 0u;
        uint8_t flags = 0u;  // bit0=use_tex, bit1=perspective, bit2=flat_col, bit3=bilinear, bit4=ztest, bit5=zmask, bit6=atest, bit7=ablend
        uint8_t flags2 = 0u; // bit0=std_blend, bit1=fast_clut, bit2=swizzled, bit3=clamp_u, bit4=clamp_v, bit5=clr_col, bit6=clr_alp, bit7=clr_dep
        uint8_t tex_fmt = 0u;
        uint8_t ztest_func = 7u;
        uint8_t alpha_test_func = 1u;
        uint8_t alpha_test_ref = 0u;
        uint8_t alpha_test_mask = 0xFFu;

        int16_t min_x = 0;
        int16_t max_x = 0;
        int16_t min_y = 0;
        int16_t max_y = 0;

        uint16_t tw = 1u;
        uint16_t th = 1u;
        uint16_t bufw = 1u;
        uint16_t clut_snap = 0u;

        // Offset 24 (8-byte aligned; matches GpuHdPrim::tex_ptr in ps5/shaders/p5psp_rdna2_kernels.cl).
        const uint8_t* tex_ptr = nullptr;
        uint32_t tex_addr = 0u;
        uint32_t tex_limit = 0u;
        uint32_t tex_func = 0u;
        uint32_t tex_env_color = 0u;
        uint32_t alpha_blend = 0u;
        uint32_t blend_fix_a = 0u;
        uint32_t blend_fix_b = 0u;
        uint32_t clut_format = 3u;
        uint32_t const_abgr = 0xFFFFFFFFu;
        uint16_t clear_z16 = 0u;
        uint8_t tl_mask = 0u;  // bit0=tl0, bit1=tl1, bit2=tl2
        uint8_t pad0 = 0u;

        // Triangle edges & linear gradients (evaluated at (min_x + 0.5, min_y + 0.5))
        float a0 = 0.0f, b0 = 0.0f, e0_init = 0.0f;
        float a1 = 0.0f, b1 = 0.0f, e1_init = 0.0f;
        float a2 = 0.0f, b2 = 0.0f, e2_init = 0.0f;

        float z_init = 0.0f, dz_dx = 0.0f, dz_dy = 0.0f;
        float iw_init = 1.0f, diw_dx = 0.0f, diw_dy = 0.0f;
        float uw_init = 0.0f, duw_dx = 0.0f, duw_dy = 0.0f;
        float vw_init = 0.0f, dvw_dx = 0.0f, dvw_dy = 0.0f;
        float r_init = 255.0f, dr_dx = 0.0f, dr_dy = 0.0f;
        float g_init = 255.0f, dg_dx = 0.0f, dg_dy = 0.0f;
        float b_init = 255.0f, db_dx = 0.0f, db_dy = 0.0f;
        float al_init = 255.0f, dal_dx = 0.0f, dal_dy = 0.0f;
        uint32_t pmsk_rgba = 0u;     // bit=1 masks (preserves) destination bit: [23:0]=PMSKC, [31:24]=PMSKA
        uint32_t stencil_test = 0u;  // [2:0]=func, [3]=enable, [15:8]=ref, [23:16]=mask
        uint32_t stencil_op = 0u;    // [2:0]=sfail, [10:8]=zfail, [18:16]=zpass
    };
    static_assert(sizeof(HdQueuedPrim) == 216u, "HdQueuedPrim ABI must match GpuHdPrim (216 bytes)");
    static_assert(offsetof(HdQueuedPrim, tex_ptr) == 24u, "HdQueuedPrim::tex_ptr offset mismatch");
    static_assert(offsetof(HdQueuedPrim, a0) == 72u, "HdQueuedPrim::a0 offset mismatch");
    static_assert(offsetof(HdQueuedPrim, pmsk_rgba) == 204u, "HdQueuedPrim::pmsk_rgba offset mismatch");
    static_assert(offsetof(HdQueuedPrim, stencil_test) == 208u, "HdQueuedPrim::stencil_test offset mismatch");
    static_assert(offsetof(HdQueuedPrim, stencil_op) == 212u, "HdQueuedPrim::stencil_op offset mismatch");

    /// Caller-owned backing store for 2x HD (960x544 RGBA8888) double-buffered rendering + deferred queue.
    struct HdRenderContext {
        static constexpr uint32_t kMaxPrims = 16384u;
        static constexpr uint32_t kMaxCluts = 512u;
        static constexpr uint32_t kMaxTrxSaveDim = 64u;  // up to 64x64 PSP -> 256x256 HD lossless TRXKICK save/restore
        uint32_t color[2][kHdWidth * kHdHeight]{};
        uint16_t zbuf[kHdWidth * kHdHeight]{};
        uint32_t cluts[kMaxCluts][512]{};
        uint32_t trx_save[2][(kMaxTrxSaveDim * kHdScale) * (kMaxTrxSaveDim * kHdScale)]{};
        HdQueuedPrim prims[kMaxPrims]{};
    };

    /// Job descriptor passed to the 16-strip parallel HD rasterizer (member-owned for async dispatch).
    struct HdStripJob {
        const core::PspMemory* mem = nullptr;
        HdRenderContext* ctx = nullptr;
        uint32_t slot = 0u;
        uint32_t prim_count = 0u;
        uint32_t hd_height = kHdHeight;
    };

    /// Optional hardware GPU flush callback for zero-copy RDNA2 (gfx1013) compute rasterization (M5.3).
    using HdGpuFlushFn = bool (*)(HdRenderContext& ctx,
                                  uint32_t slot,
                                  uint32_t prim_count,
                                  uint32_t clut_count,
                                  uint32_t hd_w,
                                  uint32_t hd_h,
                                  void* user) noexcept;
    /// Optional cache coherency callback invoked whenever CPU reads/writes HD slots directly (e.g. TRXKICK).
    using HdGpuSyncFn = void (*)(void* addr, size_t bytes, void* user) noexcept;

    PspGe() noexcept { reset(); }
    ~PspGe() = default;
    void reset() noexcept;

    /// Wait for any in-flight asynchronous HD rasterization job to finish before reading or mutating HD buffers.
    void wait_hd_idle() const noexcept;

    /// Flush any deferred GPU/HD primitive batch immediately (call before presenting hd_frame_for()).
    void flush_hd_for_present(core::PspMemory& mem) noexcept;

    /// Attach external zero-heap HD backing buffers (nullable to run purely in 1x native VRAM mode).
    void attach_hd_context(HdRenderContext* ctx) noexcept;
    /// Attach an optional hardware GPU backend (e.g., PS5 RDNA2) to rasterize queued HD batches.
    void set_hd_gpu_backend(HdGpuFlushFn flush_fn, HdGpuSyncFn sync_fn, void* user) noexcept {
        hd_gpu_flush_fn_ = flush_fn;
        hd_gpu_sync_fn_ = sync_fn;
        hd_gpu_user_ = user;
    }
    void set_hd_enabled(bool enabled) noexcept { hd_enabled_ = enabled; }
    [[nodiscard]] bool hd_enabled() const noexcept { return hd_ctx_ != nullptr && hd_enabled_; }

    /// Select the active HD render scale as a ratio num/den. Supported: 2/1 (960x544), 3/2 (720x408),
    /// 1/1 (480x272, parallel deferred). Returns false (and leaves the scale unchanged) otherwise.
    /// Changing the scale discards any queued HD primitives and invalidates both HD slots.
    bool set_hd_scale(uint32_t num, uint32_t den) noexcept;
    [[nodiscard]] uint32_t hd_scale_num() const noexcept { return hd_num_; }
    [[nodiscard]] uint32_t hd_scale_den() const noexcept { return hd_den_; }
    /// Active HD frame dimensions (row stride is always kHdWidth).
    [[nodiscard]] uint32_t hd_width() const noexcept { return hd_w_; }
    [[nodiscard]] uint32_t hd_height() const noexcept { return hd_h_; }

    /// Return pointer to the active-scale RGBA8888 HD framebuffer (hd_width() x hd_height(), stride kHdWidth)
    /// if GE rendered to fb_addr in HD mode, else nullptr.
    [[nodiscard]] const uint32_t* hd_frame_for(uint32_t fb_addr) const noexcept;

    /// Execute a PSP GE display list in PspMemory (handling BASE, OFFSET, JUMP, CALL, RET,
    /// textures/CLUT, 2D & 3D primitives, Z-buffer, alpha blend/test, TRXKICK, FINISH/END).
    uint32_t execute_list(core::PspMemory& mem,
                          uint32_t list_addr,
                          uint32_t stall_addr = 0u,
                          uint32_t* out_next_pc = nullptr,
                          bool* out_ended = nullptr) noexcept;

    /// Decode one PSP pixel into RGBA8888 (R in low byte, A=0xFF in high byte, matching PS5 RGBA8).
    [[nodiscard]] static uint32_t read_psp_pixel_rgba(const core::PspMemory& mem,
                                                      uint32_t fb_addr,
                                                      uint32_t stride,
                                                      uint32_t pixel_format,
                                                      uint32_t x,
                                                      uint32_t y) noexcept;

    /// Render one scanline (480 pixels) of the PSP framebuffer into RGBA8888 (R in low byte, A=0xFF).
    static void render_row_to_rgba480(const core::PspMemory& mem,
                                      uint32_t fb_addr,
                                      uint32_t stride,
                                      uint32_t pixel_format,
                                      uint32_t y,
                                      uint32_t* out_480) noexcept;

    /// Render the active 480x272 PSP framebuffer linearly into a 480x272 RGBA8 host buffer (for tests/CLI).
    static void render_to_rgba480x272(const core::PspMemory& mem,
                                      uint32_t fb_addr,
                                      uint32_t stride,
                                      uint32_t pixel_format,
                                      uint32_t* out_480x272) noexcept;

    struct RuntimeBindings {
        HdRenderContext* hd_ctx = nullptr;
        HdGpuFlushFn hd_gpu_flush_fn = nullptr;
        HdGpuSyncFn hd_gpu_sync_fn = nullptr;
        void* hd_gpu_user = nullptr;
        bool hd_enabled = true;
        uint32_t hd_num = 4u;
        uint32_t hd_den = 1u;
    };

    [[nodiscard]] RuntimeBindings get_runtime_bindings() const noexcept {
        return RuntimeBindings{hd_ctx_, hd_gpu_flush_fn_, hd_gpu_sync_fn_, hd_gpu_user_, hd_enabled_, hd_num_, hd_den_};
    }
    void clear_runtime_bindings() noexcept {
        hd_ctx_ = nullptr;
        hd_gpu_flush_fn_ = nullptr;
        hd_gpu_sync_fn_ = nullptr;
        hd_gpu_user_ = nullptr;
        hd_async_pending_ = false;
    }
    void restore_runtime_bindings(const RuntimeBindings& b) noexcept {
        hd_ctx_ = b.hd_ctx;
        hd_gpu_flush_fn_ = b.hd_gpu_flush_fn;
        hd_gpu_sync_fn_ = b.hd_gpu_sync_fn;
        hd_gpu_user_ = b.hd_gpu_user;
        hd_enabled_ = b.hd_enabled;
        hd_async_pending_ = false;
        (void)set_hd_scale(b.hd_num, b.hd_den);
        invalidate_hd_slots();
    }

    [[nodiscard]] uint32_t framebuf_ptr() const noexcept { return fb_ptr_; }
    [[nodiscard]] uint32_t framebuf_stride() const noexcept { return fb_stride_; }
    [[nodiscard]] uint32_t zbuf_ptr() const noexcept { return zb_ptr_; }
    [[nodiscard]] uint32_t zbuf_stride() const noexcept { return zb_stride_; }
    [[nodiscard]] uint32_t pixel_mode() const noexcept { return pixel_mode_; }
    [[nodiscard]] uint32_t lists_executed() const noexcept { return lists_executed_; }
    [[nodiscard]] uint64_t primitives_drawn() const noexcept { return primitives_drawn_; }
    [[nodiscard]] bool saw_finish() const noexcept { return saw_finish_; }
    [[nodiscard]] uint32_t last_finish_arg() const noexcept { return last_finish_arg_; }
    [[nodiscard]] uint32_t signal_count() const noexcept { return signal_count_; }
    [[nodiscard]] uint32_t signal_arg(uint32_t i) const noexcept { return (i < 8u) ? signal_args_[i] : 0u; }

private:
    struct VertexLayout {
        uint32_t tex_fmt = 0u;
        uint32_t col_fmt = 0u;
        uint32_t nrm_fmt = 0u;
        uint32_t pos_fmt = 0u;
        uint32_t wgt_fmt = 0u;
        uint32_t idx_fmt = 0u;
        uint32_t wgt_cnt = 1u;
        uint32_t morph_cnt = 1u;
        uint32_t wgt_off = 0u;
        uint32_t tex_off = 0u;
        uint32_t col_off = 0u;
        uint32_t nrm_off = 0u;
        uint32_t pos_off = 0u;
        uint32_t single_stride = 0u;
        uint32_t stride = 0u;
        bool through_2d = false;
    };

    static VertexLayout compute_vertex_layout(uint32_t vtype) noexcept;

    struct ScreenVertex {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float inv_w = 1.0f;
        float u = 0.0f;
        float v = 0.0f;
        float r = 255.0f;
        float g = 255.0f;
        float b = 255.0f;
        float a = 255.0f;
    };

    struct ClipVertex {
        float cx = 0.0f;
        float cy = 0.0f;
        float cz = 0.0f;
        float cw = 1.0f;
        float u = 0.0f;
        float v = 0.0f;
        float r = 255.0f;
        float g = 255.0f;
        float b = 255.0f;
        float a = 255.0f;
    };

    void handle_command(core::PspMemory& mem, uint8_t cmd, uint32_t arg, uint32_t& pc, bool& done) noexcept;
    void decode_clut_cache() noexcept;
    void execute_trx_kick(core::PspMemory& mem, uint32_t arg) noexcept;
    void draw_primitive(core::PspMemory& mem, uint32_t prim_type, uint32_t count) noexcept;
    void decode_vertex_2d(const core::PspMemory& mem, uint32_t addr, ScreenVertex& out) const noexcept;
    void decode_vertex_3d(const core::PspMemory& mem, uint32_t addr, ClipVertex& out) const noexcept;
    [[nodiscard]] ScreenVertex project_clip_vertex(const ClipVertex& cv) const noexcept;
    void submit_3d_triangle(core::PspMemory& mem,
                            uint8_t* vram,
                            const uint8_t* tex_ptr,
                            uint32_t tex_limit,
                            const ClipVertex& c0,
                            const ClipVertex& c1,
                            const ClipVertex& c2,
                            bool flip_winding) noexcept;
    void rasterize_triangle(core::PspMemory& mem,
                            uint8_t* vram,
                            const uint8_t* tex_ptr,
                            uint32_t tex_limit,
                            const ScreenVertex& v0,
                            const ScreenVertex& v1,
                            const ScreenVertex& v2,
                            bool perspective,
                            bool is_2d) noexcept;
    void rasterize_sprite(core::PspMemory& mem,
                          uint8_t* vram,
                          const uint8_t* tex_ptr,
                          uint32_t tex_limit,
                          const ScreenVertex& v0,
                          const ScreenVertex& v1) noexcept;
    [[nodiscard]] bool try_rasterize_2d_quad_fast(uint8_t* vram,
                                                  const uint8_t* tex_ptr,
                                                  uint32_t tex_limit,
                                                  const ScreenVertex& v0,
                                                  const ScreenVertex& v1,
                                                  const ScreenVertex& v2,
                                                  const ScreenVertex& v3) noexcept;
    void rasterize_line(core::PspMemory& mem,
                        uint8_t* vram,
                        const uint8_t* tex_ptr,
                        uint32_t tex_limit,
                        const ScreenVertex& v0,
                        const ScreenVertex& v1) noexcept;
    [[nodiscard]] uint32_t sample_texel(const core::PspMemory& mem,
                                        const uint8_t* tex_ptr,
                                        uint32_t tex_limit,
                                        int32_t tx,
                                        int32_t ty) const noexcept;
    [[nodiscard]] uint32_t sample_texture(const core::PspMemory& mem,
                                          const uint8_t* tex_ptr,
                                          uint32_t tex_limit,
                                          float u_texel,
                                          float v_texel) const noexcept;
    void write_fragment(core::PspMemory& mem,
                        uint8_t* vram,
                        int32_t x,
                        int32_t y,
                        uint16_t z16,
                        uint32_t abgr) noexcept;

    // Display list control
    uint32_t base_addr_ = 0u;
    uint32_t offset_addr_ = 0u;
    uint32_t vaddr_ = 0u;
    uint32_t iaddr_ = 0u;
    uint32_t vtype_ = 0u;
    VertexLayout vlayout_{};
    uint32_t call_stack_pc_[8]{};
    uint32_t call_stack_base_[8]{};
    uint32_t call_depth_ = 0u;
    uint32_t lists_executed_ = 0u;
    uint64_t primitives_drawn_ = 0u;
    uint32_t last_finish_arg_ = 0u;
    bool saw_finish_ = false;
    uint32_t signal_args_[8]{};
    uint32_t signal_count_ = 0u;
    bool bbox_result_ = true;

    // Framebuffer & Z-buffer
    uint32_t fb_ptr_ = 0x04000000u;
    uint32_t fb_stride_ = 512u;
    uint32_t zb_ptr_ = 0x04088000u;
    uint32_t zb_stride_ = 512u;
    uint32_t pixel_mode_ = 3u;
    uint32_t clear_mode_ = 0u;
    uint32_t pmskc_ = 0u;
    uint32_t pmska_ = 0u;
    bool zmask_ = false;
    uint16_t minz_ = 0u;
    uint16_t maxz_ = 0xFFFFu;

    // Viewport, offset, region, scissor
    float vp_xscale_ = 240.0f;
    float vp_yscale_ = -136.0f;
    float vp_zscale_ = 32767.5f;
    float vp_xcenter_ = 2048.0f;
    float vp_ycenter_ = 2048.0f;
    float vp_zcenter_ = 32767.5f;
    float offset_x_ = 1808.0f;
    float offset_y_ = 1912.0f;
    int32_t region_x1_ = 0;
    int32_t region_y1_ = 0;
    int32_t region_x2_ = 479;
    int32_t region_y2_ = 271;
    int32_t scissor_x1_ = 0;
    int32_t scissor_y1_ = 0;
    int32_t scissor_x2_ = 479;
    int32_t scissor_y2_ = 271;

    // Enable flags
    bool lighting_enable_ = false;
    bool light_enable_[4]{};
    bool clip_enable_ = false;
    bool cull_enable_ = false;
    bool texture_enable_ = false;
    bool fog_enable_ = false;
    bool dither_enable_ = false;
    bool alpha_blend_enable_ = false;
    bool alpha_test_enable_ = false;
    bool ztest_enable_ = false;
    bool stencil_test_enable_ = false;
    bool color_test_enable_ = false;
    bool logic_op_enable_ = false;

    // Shading, culling, material & lighting
    uint32_t shade_mode_ = 1u;
    uint32_t front_face_ = 0u;  // 0=CW, 1=CCW
    uint32_t material_update_ = 0u;
    uint32_t material_emissive_ = 0u;
    uint32_t material_ambient_ = 0xFFFFFFFFu;  // RGB from 0x55, A from 0x58
    uint32_t material_diffuse_ = 0xFFFFFFu;
    uint32_t material_specular_ = 0u;
    uint32_t ambient_color_ = 0xFFFFFFFFu;     // Global scene ambient (0x5C/0x5D)
    float light_pos_[4][3]{};
    uint32_t light_type_[4]{};
    uint32_t light_ambient_[4]{};
    uint32_t light_diffuse_[4]{};

    // Matrices (3x4 column-major = 12 floats; proj is 4x4 column-major = 16 floats)
    float world_mtx_[12]{};
    float view_mtx_[12]{};
    float proj_mtx_[16]{};
    float tgen_mtx_[12]{};
    float bone_mtx_[8][12]{};
    uint32_t world_idx_ = 0u;
    uint32_t view_idx_ = 0u;
    uint32_t proj_idx_ = 0u;
    uint32_t tgen_idx_ = 0u;
    uint32_t bone_idx_ = 0u;

    // Texture & CLUT state
    uint32_t tex_addr_[8]{};
    uint32_t tex_bufw_[8]{};
    uint32_t tex_w_[8]{};
    uint32_t tex_h_[8]{};
    float tex_scale_u_ = 1.0f;
    float tex_scale_v_ = 1.0f;
    float tex_offset_u_ = 0.0f;
    float tex_offset_v_ = 0.0f;
    uint32_t tex_map_mode_ = 0u;
    uint32_t tex_mode_ = 0u;       // bit 0 = swizzled
    uint32_t tex_format_ = 0u;     // 0=565, 1=5551, 2=4444, 3=8888, 4=T4, 5=T8, 6=T16, 7=T32, 8..10=DXT1/3/5
    uint32_t tex_filter_ = 0u;
    uint32_t tex_wrap_ = 0u;       // bit 0 = clamp U, bit 8 = clamp V
    uint32_t tex_func_ = 0u;       // bits[2:0]=op, bit8=tcc(rgba), bit16=cd(2x)
    uint32_t tex_env_color_ = 0u;

    uint32_t clut_addr_ = 0u;
    uint32_t clut_format_ = 3u;
    uint32_t clut_loaded_bytes_ = 0u;
    uint8_t clut_ram_[1024]{};
    uint32_t clut_rgba_[512]{};
    bool clut_dirty_ = true;

    // Tests & Blending
    uint32_t color_test_func_ = 1u;
    uint32_t color_ref_ = 0u;
    uint32_t color_mask_ = 0xFFFFFFu;
    uint32_t alpha_test_func_ = 1u;
    uint32_t alpha_test_ref_ = 0u;
    uint32_t alpha_test_mask_ = 0xFFu;
    uint32_t stencil_func_ = 1u;
    uint32_t stencil_ref_ = 0u;
    uint32_t stencil_mask_ = 0xFFu;
    uint32_t stencil_sfail_ = 0u;
    uint32_t stencil_zfail_ = 0u;
    uint32_t stencil_zpass_ = 0u;
    uint32_t ztest_func_ = 7u;  // GEQUAL default
    uint32_t alpha_blend_ = 0u;
    uint32_t blend_fix_a_ = 0u;
    uint32_t blend_fix_b_ = 0u;
    float morph_weights_[8]{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

    // Block transfer (TRXKICK)
    uint32_t trx_src_ = 0u;
    uint32_t trx_src_w_ = 0u;
    uint32_t trx_dst_ = 0u;
    uint32_t trx_dst_w_ = 0u;
    uint32_t trx_src_x_ = 0u;
    uint32_t trx_src_y_ = 0u;
    uint32_t trx_dst_x_ = 0u;
    uint32_t trx_dst_y_ = 0u;
    uint32_t trx_w_ = 1u;
    uint32_t trx_h_ = 1u;

    // Optional multi-scale HD parallel deferred rasterizer state
    [[nodiscard]] bool is_hd_target() const noexcept;
    [[nodiscard]] uint32_t select_hd_slot(core::PspMemory& mem) noexcept;
    [[nodiscard]] uint16_t ensure_hd_clut_snapshot(core::PspMemory& mem) noexcept;
    void flush_hd_queue(core::PspMemory& mem, bool allow_async = false) noexcept;
    bool enqueue_hd_triangle(core::PspMemory& mem,
                             const uint8_t* tex_ptr,
                             uint32_t tex_limit,
                             const ScreenVertex& v0,
                             const ScreenVertex& v1,
                             const ScreenVertex& v2,
                             bool perspective,
                             bool is_2d) noexcept;
    bool enqueue_hd_sprite(core::PspMemory& mem,
                           const uint8_t* tex_ptr,
                           uint32_t tex_limit,
                           const ScreenVertex& v0,
                           const ScreenVertex& v1) noexcept;
    [[nodiscard]] bool try_enqueue_hd_2d_quad(core::PspMemory& mem,
                                              const uint8_t* tex_ptr,
                                              uint32_t tex_limit,
                                              const ScreenVertex& v0,
                                              const ScreenVertex& v1,
                                              const ScreenVertex& v2,
                                              const ScreenVertex& v3) noexcept;

    /// First HD pixel covered by PSP pixel v along X/Y (v in [0, 480] / [0, 272]); PSP pixel v
    /// covers HD [edge(v), edge(v+1)). Uses HD pixel-center sampling: edge(v) = ceil((2*v*num - den) / (2*den)).
    [[nodiscard]] int32_t hd_x_edge(int32_t v) const noexcept {
        return hd_x_edge_[v < 0 ? 0 : (v > static_cast<int32_t>(kScreenWidth) ? static_cast<int32_t>(kScreenWidth) : v)];
    }
    [[nodiscard]] int32_t hd_y_edge(int32_t v) const noexcept {
        return hd_y_edge_[v < 0 ? 0 : (v > static_cast<int32_t>(kScreenHeight) ? static_cast<int32_t>(kScreenHeight) : v)];
    }
    void rebuild_hd_edges() noexcept;
    void invalidate_hd_slots() noexcept;
    void resolve_hd_slot_to_vram(core::PspMemory& mem, uint32_t slot) noexcept;
    void ensure_vram_texture_resolved(core::PspMemory& mem) noexcept;

    HdRenderContext* hd_ctx_ = nullptr;
    bool hd_enabled_ = true;
    uint32_t hd_num_ = 2u;
    uint32_t hd_den_ = 1u;
    uint32_t hd_w_ = kScreenWidth * 2u;
    uint32_t hd_h_ = kScreenHeight * 2u;
    float hd_scale_f_ = 2.0f;
    uint16_t hd_x_edge_[kScreenWidth + 1u]{};
    uint16_t hd_y_edge_[kScreenHeight + 1u]{};
    uint32_t hd_slot_fb_off_[2]{0xFFFFFFFFu, 0xFFFFFFFFu};
    bool hd_slot_valid_[2]{false, false};
    bool hd_slot_dirty_for_vram_[2]{false, false};
    uint32_t hd_slot_pixel_mode_[2]{3u, 3u};
    uint32_t hd_slot_fb_stride_[2]{512u, 512u};
    uint32_t hd_slot_age_[2]{0u, 0u};
    uint32_t hd_age_counter_ = 0u;
    uint32_t hd_active_slot_ = 0u;
    uint32_t hd_prim_count_ = 0u;
    uint32_t hd_clut_count_ = 0u;
    uint16_t hd_cur_clut_snap_ = 0u;
    bool hd_clut_snap_dirty_ = true;
    uint32_t hd_trx_save_addr_[2]{0u, 0u};
    uint16_t hd_trx_save_w_[2]{0u, 0u};
    uint16_t hd_trx_save_h_[2]{0u, 0u};
    uint16_t hd_trx_save_hw_[2]{0u, 0u};  // saved block extent in HD pixels
    uint16_t hd_trx_save_hh_[2]{0u, 0u};
    uint32_t hd_trx_save_next_ = 0u;
    HdStripJob hd_async_job_{};
    mutable bool hd_async_pending_ = false;
    HdGpuFlushFn hd_gpu_flush_fn_ = nullptr;
    HdGpuSyncFn hd_gpu_sync_fn_ = nullptr;
    void* hd_gpu_user_ = nullptr;
};

}  // namespace p5psp::gpu
