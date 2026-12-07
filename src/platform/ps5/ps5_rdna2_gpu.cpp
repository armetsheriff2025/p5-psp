#include "platform/ps5/ps5_rdna2_gpu.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "core/cpu/float_math.hpp"
#include "platform/pal.hpp"
#include "platform/ps5/ps5_rdna2_shaders.hpp"

#ifdef P5PSP_PLATFORM_PS5
extern "C" {
struct Rdna2DcbSubmitDesc {
    uint64_t command_address;
    uint32_t dword_count;
    uint32_t flags;
};
static_assert(sizeof(Rdna2DcbSubmitDesc) == 0x10u, "Rdna2DcbSubmitDesc ABI size mismatch");

int64_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelAllocateDirectMemory(int64_t search_start,
                                      int64_t search_end,
                                      size_t length,
                                      size_t alignment,
                                      int memory_type,
                                      int64_t* physical_start);
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
int32_t sceKernelMapDirectMemory(void** address,
                                 size_t length,
                                 int protection,
                                 int flags,
                                 int64_t direct_start,
                                 size_t alignment);
int32_t sceKernelMunmap(void* address, size_t length);
int32_t sceKernelUsleep(uint32_t microseconds);

int32_t sceAgcInit(void* state, uint32_t state_size);
int32_t sceAgcDriverSubmitDcb(const Rdna2DcbSubmitDesc* desc);
int32_t sceAgcSuspendPoint(void);
}
#endif

namespace p5psp::platform {

namespace {

#ifdef P5PSP_PLATFORM_PS5
constexpr int kMemTypeMainCpu = 0x0C;
constexpr int kProtCpuGpuRw = 0x33;
constexpr size_t kArenaAlign = 2u * 1024u * 1024u;
constexpr uint32_t kShaderSlotDwords = 8192u;  // 32 KiB per compiled gfx1013 kernel

constexpr uint32_t kPm4Nop = 0x10u;
constexpr uint32_t kPm4DispatchDirect = 0x15u;
constexpr uint32_t kPm4EventWrite = 0x46u;
constexpr uint32_t kPm4ReleaseMem = 0x49u;
constexpr uint32_t kPm4SetShReg = 0x76u;

constexpr uint32_t kShComputeStartX = 0x204u;
constexpr uint32_t kShComputeNumThreadX = 0x207u;
constexpr uint32_t kShComputePgmLo = 0x20Cu;
constexpr uint32_t kShComputePgmRsrc1 = 0x212u;
constexpr uint32_t kShComputeResourceLimits = 0x215u;
constexpr uint32_t kShComputePgmRsrc3 = 0x228u;
constexpr uint32_t kShComputeUserData0 = 0x240u;

// COMPUTE_SHADER_EN | FORCE_START_AT_000 | CS_W32_EN
constexpr uint32_t kDispatchInitiatorWave32 = 0x00008005u;

enum KernelSlot : uint32_t {
    kKernelXmbBackdrop = 0u,
    kKernelUiBlurDownH = 1u,
    kKernelUiBlurV = 2u,
    kKernelBlitLinearToTiled = 3u,
    kKernelPspPresentUpscale = 4u,
    kKernelGeBinCoarse = 5u,
    kKernelGeRasterizeHd = 6u,
    kKernelCount = 7u,
};

struct alignas(16) XmbBackdropKernarg {
    uint64_t dst;
    uint64_t pic_curr;
    uint64_t pic_prev;
    uint64_t wave_lut;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t curr_w;
    uint32_t curr_h;
    uint32_t prev_w;
    uint32_t prev_h;
    uint32_t crossfade;
    uint32_t flags;
    uint32_t accent1_rgb;
    uint32_t accent2_rgb;
    float cam_zoom;
    float cam_pan_x;
};
static_assert(sizeof(XmbBackdropKernarg) == 80u, "XmbBackdropKernarg ABI mismatch");

struct alignas(8) UiBlurDownHKernarg {
    uint64_t dst_half;
    uint64_t src_full;
    uint32_t src_w;
    uint32_t src_h;
    uint32_t src_is_tiled;
    uint32_t pad0;
};
static_assert(sizeof(UiBlurDownHKernarg) == 32u, "UiBlurDownHKernarg ABI mismatch");

struct alignas(8) UiBlurVKernarg {
    uint64_t dst_half;
    uint64_t src_half;
    uint32_t half_w;
    uint32_t half_h;
};
static_assert(sizeof(UiBlurVKernarg) == 24u, "UiBlurVKernarg ABI mismatch");

struct alignas(8) BlitTiledKernarg {
    uint64_t dst_tiled;
    uint64_t src_linear;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t src_w;
    uint32_t src_h;
};
static_assert(sizeof(BlitTiledKernarg) == 32u, "BlitTiledKernarg ABI mismatch");

struct alignas(8) PspPresentKernarg {
    uint64_t dst_tiled;
    uint64_t src_linear;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t vp_x;
    uint32_t vp_y;
    uint32_t vp_w;
    uint32_t vp_h;
    uint32_t src_w;
    uint32_t src_h;
    uint32_t src_stride;
    uint32_t flags;
};
static_assert(sizeof(PspPresentKernarg) == 56u, "PspPresentKernarg ABI mismatch");

struct alignas(8) GeBinKernarg {
    uint64_t prims;
    uint64_t bin_counts;
    uint64_t bin_prims;
    uint32_t prim_count;
    uint32_t bins_x;
    uint32_t bin_x_off;
    uint32_t bin_y_off;
};
static_assert(sizeof(GeBinKernarg) == 40u, "GeBinKernarg ABI mismatch");

struct alignas(8) GeRasterKernarg {
    uint64_t fb;
    uint64_t zb;
    uint64_t prims;
    uint64_t cluts;
    uint64_t bin_counts;
    uint64_t bin_prims;
    uint32_t prim_count;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t fb_stride;
    uint32_t tile_x_off;
    uint32_t tile_y_off;
    uint32_t bins_x;
    uint32_t use_bins;
};
static_assert(sizeof(GeRasterKernarg) == 80u, "GeRasterKernarg ABI mismatch");

struct GePrimHeaderView {
    uint8_t kind;
    uint8_t flags;
    uint8_t flags2;
    uint8_t tex_fmt;
    uint8_t pad_a[4];
    int16_t min_x;
    int16_t max_x;
    int16_t min_y;
    int16_t max_y;
    uint16_t tw;
    uint16_t th;
    uint16_t bufw;
    uint16_t clut_snap;
    const uint8_t* tex_ptr;
    uint32_t tex_addr;
    uint32_t tex_limit;
};
static_assert(sizeof(GePrimHeaderView) == 40u, "GePrimHeaderView layout mismatch");
constexpr size_t kGpuHdPrimStrideBytes = 216u;
constexpr uint32_t kMaxCoarseBins = 2048u;
constexpr uint32_t kMaxPrimsPerBin = 512u;

struct Rdna2Arena {
    alignas(256) uint32_t dcb[2][512];
    alignas(256) uint8_t kernarg[2][256];
    alignas(256) volatile uint64_t fence[2][32];
    alignas(256) uint32_t shaders[kKernelCount][kShaderSlotDwords];
    alignas(256) float wave_lut[6u * Ps5Rdna2Gpu::kFrameWidth];
    alignas(256) uint32_t pic_curr[Ps5Rdna2Gpu::kPicMaxWidth * Ps5Rdna2Gpu::kPicMaxHeight];
    alignas(256) uint32_t pic_prev[Ps5Rdna2Gpu::kPicMaxWidth * Ps5Rdna2Gpu::kPicMaxHeight];
    alignas(4096) uint32_t ui_linear_fb[Ps5Rdna2Gpu::kFrameWidth * Ps5Rdna2Gpu::kFrameHeight];
    alignas(4096) uint32_t ui_blur_tmp[Ps5Rdna2Gpu::kBlurWidth * Ps5Rdna2Gpu::kBlurHeight];
    alignas(4096) uint32_t ui_blur_fb[Ps5Rdna2Gpu::kBlurWidth * Ps5Rdna2Gpu::kBlurHeight];
    alignas(4096) uint32_t psp_fb_staging[Ps5Rdna2Gpu::kPspMaxSrcWidth * Ps5Rdna2Gpu::kPspMaxSrcHeight];
    alignas(4096) uint32_t ge_bin_counts[kMaxCoarseBins];
    alignas(4096) uint16_t ge_bin_prims[kMaxCoarseBins * kMaxPrimsPerBin];
};

[[nodiscard]] constexpr size_t round_up_2m(size_t bytes) noexcept {
    return (bytes + kArenaAlign - 1u) & ~(kArenaAlign - 1u);
}

[[nodiscard]] constexpr uint32_t pm4_type3(uint32_t opcode, uint32_t total_dwords, uint32_t shader_type = 0u) noexcept {
    return (3u << 30) | (((total_dwords - 2u) & 0x3FFFu) << 16) | ((opcode & 0xFFu) << 8) | ((shader_type & 1u) << 1);
}

void flush_range(const volatile void* ptr, size_t bytes) noexcept {
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t{63u};
    const uintptr_t end = (reinterpret_cast<uintptr_t>(ptr) + bytes + 63u) & ~uintptr_t{63u};
    __asm__ volatile("sfence" ::: "memory");
    for (uintptr_t addr = start; addr < end; addr += 64u) {
        __asm__ volatile("clflushopt (%0)" : : "r"(reinterpret_cast<const void*>(addr)) : "memory");
    }
    __asm__ volatile("sfence" ::: "memory");
}

struct GpuFlushJob {
    uintptr_t start = 0u;
    size_t length = 0u;
    size_t chunk = 0u;
};

void flush_range_gpu_worker(uint32_t idx, void* ctx) noexcept {
    const auto* job = static_cast<const GpuFlushJob*>(ctx);
    const size_t begin = static_cast<size_t>(idx) * job->chunk;
    if (begin >= job->length) return;
    const size_t end_off = (begin + job->chunk < job->length) ? (begin + job->chunk) : job->length;
    const uintptr_t a0 = job->start + begin;
    const uintptr_t a1 = job->start + end_off;
    for (uintptr_t addr = a0; addr < a1; addr += 64u) {
        __asm__ volatile("clflushopt (%0)" : : "r"(reinterpret_cast<const void*>(addr)) : "memory");
    }
    __asm__ volatile("sfence" ::: "memory");
}

void flush_range_nofence(const volatile void* ptr, size_t bytes) noexcept {
    if (!ptr || bytes == 0u) return;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t{63u};
    const uintptr_t end = (reinterpret_cast<uintptr_t>(ptr) + bytes + 63u) & ~uintptr_t{63u};
    for (uintptr_t addr = start; addr < end; addr += 64u) {
        __asm__ volatile("clflushopt (%0)" : : "r"(reinterpret_cast<const void*>(addr)) : "memory");
    }
}

void flush_range_parallel_gpu(const volatile void* ptr, size_t bytes) noexcept {
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t{63u};
    const uintptr_t end = (reinterpret_cast<uintptr_t>(ptr) + bytes + 63u) & ~uintptr_t{63u};
    const size_t aligned_len = end - start;
    if (worker_pool_size() <= 1u || aligned_len < 262144u) {
        flush_range(ptr, bytes);
        return;
    }
    __asm__ volatile("sfence" ::: "memory");
    const size_t chunk = (((aligned_len + 15u) / 16u) + 63u) & ~size_t{63u};
    GpuFlushJob job{start, aligned_len, chunk};
    parallel_for(16u, &flush_range_gpu_worker, &job);
    __asm__ volatile("mfence" ::: "memory");
}

void invalidate_line(const volatile void* ptr) noexcept {
    __asm__ volatile("clflushopt (%0)" : : "r"(reinterpret_cast<const void*>(const_cast<const void*>(ptr))) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

[[nodiscard]] uint32_t* emit_sh_compute(uint32_t* p, uint32_t reg_off, const uint32_t* vals, uint32_t count) noexcept {
    *p++ = pm4_type3(kPm4SetShReg, 2u + count, 1u);
    *p++ = reg_off;
    for (uint32_t i = 0u; i < count; ++i) {
        *p++ = vals[i];
    }
    return p;
}

[[nodiscard]] uint32_t* emit_release_mem_eop64(uint32_t* p, uint64_t fence_addr, uint64_t value) noexcept {
    *p++ = pm4_type3(kPm4ReleaseMem, 8u, 0u);  // 0xC0064900
    *p++ = 0x06000528u;                         // BOTTOM_OF_PIPE_TS | EOP(5) | GL2 WB+INV
    *p++ = 0x42010000u;                         // 64-bit immediate write to memory
    *p++ = static_cast<uint32_t>(fence_addr & 0xFFFFFFF8ULL);
    *p++ = static_cast<uint32_t>(fence_addr >> 32);
    *p++ = static_cast<uint32_t>(value & 0xFFFFFFFFULL);
    *p++ = static_cast<uint32_t>(value >> 32);
    *p++ = 0u;
    return p;
}

[[nodiscard]] uint32_t* pad_8dw(uint32_t* base, uint32_t* cur) noexcept {
    while (((cur - base) & 7) != 0) {
        if (((cur - base) & 7) == 7) {
            *cur++ = 0xFFFF1000u;
        } else {
            *cur++ = pm4_type3(kPm4Nop, 2u, 0u);
            *cur++ = 0u;
        }
    }
    return cur;
}

[[nodiscard]] const rdna2_shaders::KernelBinary& kernel_meta(KernelSlot slot) noexcept {
    switch (slot) {
        case kKernelXmbBackdrop:
            return rdna2_shaders::kKernel_xmb_backdrop_1080p;
        case kKernelUiBlurDownH:
            return rdna2_shaders::kKernel_ui_blur_downsample_h;
        case kKernelUiBlurV:
            return rdna2_shaders::kKernel_ui_blur_v;
        case kKernelBlitLinearToTiled:
            return rdna2_shaders::kKernel_blit_linear_to_ps5_tiled;
        case kKernelGeBinCoarse:
            return rdna2_shaders::kKernel_ge_bin_coarse_tiles;
        case kKernelGeRasterizeHd:
            return rdna2_shaders::kKernel_ge_rasterize_hd_tiles;
        case kKernelPspPresentUpscale:
        default:
            return rdna2_shaders::kKernel_psp_present_upscale_tiled;
    }
}

bool submit_compute_2d_sync(Rdna2Arena* arena,
                            uint32_t& slot_idx,
                            uint64_t& fence_seq,
                            KernelSlot kslot,
                            uint32_t grid_x,
                            uint32_t grid_y,
                            const void* kernarg_src,
                            size_t kernarg_bytes,
                            uint64_t& out_elapsed_us) noexcept {
    const uint32_t s = slot_idx & 1u;
    slot_idx ^= 1u;
    const uint64_t target_fence = ++fence_seq;

    std::memcpy(arena->kernarg[s], kernarg_src, kernarg_bytes);
    flush_range(arena->kernarg[s], kernarg_bytes);

    arena->fence[s][0] = 0u;
    flush_range(&arena->fence[s][0], 64u);

    const auto& km = kernel_meta(kslot);
    const uint64_t shader_addr = reinterpret_cast<uint64_t>(arena->shaders[kslot]);
    const uint64_t kernarg_addr = reinterpret_cast<uint64_t>(arena->kernarg[s]);
    const uint64_t fence_addr = reinterpret_cast<uint64_t>(const_cast<uint64_t*>(&arena->fence[s][0]));

    uint32_t* c = arena->dcb[s];
    const uint32_t start_xyz[3] = {0u, 0u, 0u};
    c = emit_sh_compute(c, kShComputeStartX, start_xyz, 3u);

    const uint32_t num_threads[3] = {km.group_x, km.group_y, km.group_z};
    c = emit_sh_compute(c, kShComputeNumThreadX, num_threads, 3u);

    const uint32_t pgm_regs[2] = {
        static_cast<uint32_t>(shader_addr >> 8),
        static_cast<uint32_t>(shader_addr >> 40),
    };
    c = emit_sh_compute(c, kShComputePgmLo, pgm_regs, 2u);

    const uint32_t rsrc12[2] = {km.pgm_rsrc1, km.pgm_rsrc2};
    c = emit_sh_compute(c, kShComputePgmRsrc1, rsrc12, 2u);

    const uint32_t res_and_se[6] = {0u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu};
    c = emit_sh_compute(c, kShComputeResourceLimits, res_and_se, 6u);

    const uint32_t rsrc3 = km.pgm_rsrc3;
    c = emit_sh_compute(c, kShComputePgmRsrc3, &rsrc3, 1u);

    const uint32_t user_data[6] = {
        0u,
        0u,
        0u,
        0u,
        static_cast<uint32_t>(kernarg_addr & 0xFFFFFFFFULL),
        static_cast<uint32_t>(kernarg_addr >> 32),
    };
    c = emit_sh_compute(c, kShComputeUserData0, user_data, 6u);

    *c++ = pm4_type3(kPm4DispatchDirect, 5u, 1u);
    *c++ = grid_x;
    *c++ = grid_y;
    *c++ = 1u;
    *c++ = kDispatchInitiatorWave32;

    *c++ = pm4_type3(kPm4EventWrite, 2u, 0u);
    *c++ = 0x07u | (4u << 8);  // CS_PARTIAL_FLUSH

    c = emit_release_mem_eop64(c, fence_addr, target_fence);
    c = pad_8dw(arena->dcb[s], c);

    const uint32_t dwords = static_cast<uint32_t>(c - arena->dcb[s]);
    flush_range(arena->dcb[s], static_cast<size_t>(dwords) * 4u);

    const uint64_t t0 = monotonic_time_us();
    Rdna2DcbSubmitDesc desc{};
    desc.command_address = reinterpret_cast<uint64_t>(arena->dcb[s]);
    desc.dword_count = dwords;
    desc.flags = 0u;
    if (sceAgcDriverSubmitDcb(&desc) != 0) {
        return false;
    }
    (void)sceAgcSuspendPoint();

    // Tight spin first (~2-3 ms at 2230 MHz GPU finishes in 100-1500 us without OS timer quantization!), then short sleep fallback.
    for (uint32_t spin = 0u; spin < 32000u; ++spin) {
        invalidate_line(&arena->fence[s][0]);
        if (arena->fence[s][0] == target_fence) {
            out_elapsed_us = monotonic_time_us() - t0;
            return true;
        }
        __asm__ volatile("pause" ::: "memory");
    }
    for (uint32_t wait = 0u; wait < 200u; ++wait) {
        invalidate_line(&arena->fence[s][0]);
        if (arena->fence[s][0] == target_fence) {
            out_elapsed_us = monotonic_time_us() - t0;
            return true;
        }
        (void)sceKernelUsleep(100u);
    }
    out_elapsed_us = monotonic_time_us() - t0;
    return false;
}
#endif

}  // namespace

bool Ps5Rdna2Gpu::init() noexcept {
    if (ready_) {
        return true;
    }
#ifdef P5PSP_PLATFORM_PS5
    static uint64_t s_agc_state = 0u;
    using AgcInitFn = int32_t (*)(void*, uint32_t);
    using SubmitDcbFn = int32_t (*)(const Rdna2DcbSubmitDesc*);
    using SuspendPtFn = int32_t (*)(void);
    volatile AgcInitFn p_init = &sceAgcInit;
    volatile SubmitDcbFn p_submit = &sceAgcDriverSubmitDcb;
    volatile SuspendPtFn p_suspend = &sceAgcSuspendPoint;
    if (!p_init || !p_submit || !p_suspend) {
        log_info("RDNA2 GPU: missing AGC driver symbols; staying on CPU backend");
        return false;
    }

    // sceAgcInit is idempotent (already called by probe or initialized here).
    (void)sceAgcInit(&s_agc_state, static_cast<uint32_t>(sizeof(s_agc_state)));

    const size_t bytes = round_up_2m(sizeof(Rdna2Arena));
    const int64_t total_dmem = sceKernelGetDirectMemorySize();
    int64_t phys = 0;
    const int32_t alloc_rc =
        sceKernelAllocateDirectMemory(0, total_dmem, bytes, kArenaAlign, kMemTypeMainCpu, &phys);
    if (alloc_rc != 0) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "RDNA2 GPU: DMEM alloc (%zu MiB) failed rc=0x%08x", bytes >> 20, static_cast<uint32_t>(alloc_rc));
        log_info(msg);
        return false;
    }

    void* va = nullptr;
    const int32_t map_rc = sceKernelMapDirectMemory(&va, bytes, kProtCpuGpuRw, 0, phys, kArenaAlign);
    if (map_rc != 0 || va == nullptr) {
        (void)sceKernelReleaseDirectMemory(phys, bytes);
        char msg[160];
        std::snprintf(msg, sizeof(msg), "RDNA2 GPU: DMEM map(0x33) failed rc=0x%08x", static_cast<uint32_t>(map_rc));
        log_info(msg);
        return false;
    }

    std::memset(va, 0, sizeof(Rdna2Arena));
    auto* arena = static_cast<Rdna2Arena*>(va);

    // Upload all 3 compiled gfx1013 Wave32 compute kernels once with s_code_end I$ padding.
    for (uint32_t k = 0u; k < kKernelCount; ++k) {
        const auto& km = kernel_meta(static_cast<KernelSlot>(k));
        if (km.isa_dword_count + 32u > kShaderSlotDwords) {
            (void)sceKernelMunmap(va, bytes);
            (void)sceKernelReleaseDirectMemory(phys, bytes);
            return false;
        }
        for (uint32_t i = 0u; i < kShaderSlotDwords; ++i) {
            arena->shaders[k][i] = 0xBF9F0000u;  // s_code_end
        }
        std::memcpy(arena->shaders[k], km.isa_dwords, km.isa_dword_count * sizeof(uint32_t));
        flush_range(arena->shaders[k], kShaderSlotDwords * sizeof(uint32_t));
    }

    arena_va_ = va;
    arena_phys_ = phys;
    arena_bytes_ = bytes;
    slot_idx_ = 0u;
    fence_seq_ = 1u;
    cached_curr_tag_ = 0u;
    cached_prev_tag_ = 0u;
    ready_ = true;

    char msg[192];
    std::snprintf(msg,
                  sizeof(msg),
                  "RDNA2 GPU (M5.3): LIVE! arena=%zu MiB va=%p kernels=%u (gfx1013 Wave32 + HW GE)",
                  bytes >> 20,
                  va,
                  kKernelCount);
    log_info(msg);
    return true;
#else
    return false;
#endif
}

void Ps5Rdna2Gpu::shutdown() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (arena_va_ != nullptr && arena_bytes_ > 0u) {
        (void)sceKernelMunmap(arena_va_, arena_bytes_);
        (void)sceKernelReleaseDirectMemory(arena_phys_, arena_bytes_);
    }
#endif
    arena_va_ = nullptr;
    arena_phys_ = 0;
    arena_bytes_ = 0u;
    ready_ = false;
}

uint32_t* Ps5Rdna2Gpu::ui_linear_fb() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_) return nullptr;
    return static_cast<Rdna2Arena*>(arena_va_)->ui_linear_fb;
#else
    return nullptr;
#endif
}

uint32_t* Ps5Rdna2Gpu::ui_blur_fb() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_) return nullptr;
    return static_cast<Rdna2Arena*>(arena_va_)->ui_blur_fb;
#else
    return nullptr;
#endif
}

void Ps5Rdna2Gpu::sync_ui_backdrop_art(const uint32_t* pic_curr,
                                       uint32_t curr_w,
                                       uint32_t curr_h,
                                       uint64_t curr_tag,
                                       const uint32_t* pic_prev,
                                       uint32_t prev_w,
                                       uint32_t prev_h,
                                       uint64_t prev_tag) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_) return;
    auto* arena = static_cast<Rdna2Arena*>(arena_va_);

    if (pic_curr && curr_w > 1u && curr_h > 1u && curr_w <= kPicMaxWidth && curr_h <= kPicMaxHeight) {
        if (curr_tag != cached_curr_tag_ || curr_w != cached_curr_w_ || curr_h != cached_curr_h_) {
            const size_t bytes = static_cast<size_t>(curr_w) * curr_h * sizeof(uint32_t);
            std::memcpy(arena->pic_curr, pic_curr, bytes);
            flush_range(arena->pic_curr, bytes);
            cached_curr_tag_ = curr_tag;
            cached_curr_w_ = curr_w;
            cached_curr_h_ = curr_h;
        }
    } else {
        cached_curr_tag_ = 0u;
        cached_curr_w_ = 0u;
        cached_curr_h_ = 0u;
    }

    if (pic_prev && prev_w > 1u && prev_h > 1u && prev_w <= kPicMaxWidth && prev_h <= kPicMaxHeight) {
        if (prev_tag != cached_prev_tag_ || prev_w != cached_prev_w_ || prev_h != cached_prev_h_) {
            const size_t bytes = static_cast<size_t>(prev_w) * prev_h * sizeof(uint32_t);
            std::memcpy(arena->pic_prev, pic_prev, bytes);
            flush_range(arena->pic_prev, bytes);
            cached_prev_tag_ = prev_tag;
            cached_prev_w_ = prev_w;
            cached_prev_h_ = prev_h;
        }
    } else {
        cached_prev_tag_ = 0u;
        cached_prev_w_ = 0u;
        cached_prev_h_ = 0u;
    }
#else
    (void)pic_curr;
    (void)curr_w;
    (void)curr_h;
    (void)curr_tag;
    (void)pic_prev;
    (void)prev_w;
    (void)prev_h;
    (void)prev_tag;
#endif
}

bool Ps5Rdna2Gpu::render_xmb_backdrop_1080p(float time_sec,
                                            uint8_t crossfade_0_255,
                                            bool show_waves,
                                            uint32_t* dst_tiled_videoout,
                                            uint32_t accent1_rgb,
                                            uint32_t accent2_rgb,
                                            float cam_zoom,
                                            float cam_pan_x) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_) return false;
    auto* arena = static_cast<Rdna2Arena*>(arena_va_);

    if (show_waves) {
        const float t1 = time_sec * 0.42f;
        const float t2 = time_sec * 0.29f;
        constexpr float inv_w = 1.0f / static_cast<float>(kFrameWidth);
        constexpr float hf = static_cast<float>(kFrameHeight);
        for (uint32_t x = 0u; x < kFrameWidth; ++x) {
            const float u = static_cast<float>(x) * inv_w;
            const float s1 = core::fmath::vfpu_sin_f(u * 3.4f + t1) * 0.65f +
                             core::fmath::vfpu_sin_f(u * 6.2f - t1 * 0.7f) * 0.35f;
            const float s2 = core::fmath::vfpu_sin_f(u * 2.8f - t2 + 1.3f) * 0.70f +
                             core::fmath::vfpu_sin_f(u * 5.4f + t2 * 0.8f) * 0.30f;
            const float h1 = hf * (0.14f + 0.045f * core::fmath::vfpu_sin_f(u * 2.2f + t1 * 0.5f));
            const float h2 = hf * (0.16f + 0.050f * core::fmath::vfpu_sin_f(u * 1.9f - t2 * 0.6f));
            arena->wave_lut[x] = hf * (0.43f + 0.085f * s1);
            arena->wave_lut[1920u + x] = h1;
            arena->wave_lut[3840u + x] = (h1 > 1.0f) ? (1.0f / h1) : 0.0f;
            arena->wave_lut[5760u + x] = hf * (0.50f + 0.095f * s2);
            arena->wave_lut[7680u + x] = h2;
            arena->wave_lut[9600u + x] = (h2 > 1.0f) ? (1.0f / h2) : 0.0f;
        }
        flush_range(arena->wave_lut, sizeof(arena->wave_lut));
    }

    // Evict any prior CPU-cached lines of ui_linear_fb before GPU writes to it,
    // preventing both stale CPU writebacks and stale CPU reads after GPU completion.
    if (dst_tiled_videoout == nullptr) {
        flush_range_parallel_gpu(arena->ui_linear_fb, sizeof(arena->ui_linear_fb));
    }

    XmbBackdropKernarg ka{};
    ka.dst = reinterpret_cast<uint64_t>(dst_tiled_videoout ? dst_tiled_videoout : arena->ui_linear_fb);
    ka.pic_curr = (cached_curr_tag_ != 0u) ? reinterpret_cast<uint64_t>(arena->pic_curr) : 0u;
    ka.pic_prev = (cached_prev_tag_ != 0u && crossfade_0_255 < 255u) ? reinterpret_cast<uint64_t>(arena->pic_prev) : 0u;
    ka.wave_lut = show_waves ? reinterpret_cast<uint64_t>(arena->wave_lut) : 0u;
    ka.dst_w = kFrameWidth;
    ka.dst_h = kFrameHeight;
    ka.curr_w = cached_curr_w_;
    ka.curr_h = cached_curr_h_;
    ka.prev_w = cached_prev_w_;
    ka.prev_h = cached_prev_h_;
    ka.crossfade = static_cast<uint32_t>(crossfade_0_255);
    ka.flags = (show_waves ? 1u : 0u) | (dst_tiled_videoout != nullptr ? 2u : 0u);
    ka.accent1_rgb = accent1_rgb;
    ka.accent2_rgb = accent2_rgb;
    ka.cam_zoom = cam_zoom;
    ka.cam_pan_x = cam_pan_x;

    const bool ok = submit_compute_2d_sync(arena,
                                           slot_idx_,
                                           fence_seq_,
                                           kKernelXmbBackdrop,
                                           (kFrameWidth + 7u) / 8u,
                                           (kFrameHeight + 7u) / 8u,
                                           &ka,
                                           sizeof(ka),
                                           last_dispatch_us_);
    if (ok) {
        ++total_dispatches_;
    }
    return ok;
#else
    (void)time_sec;
    (void)crossfade_0_255;
    (void)show_waves;
    (void)dst_tiled_videoout;
    (void)accent1_rgb;
    (void)accent2_rgb;
    (void)cam_zoom;
    (void)cam_pan_x;
    return false;
#endif
}

bool Ps5Rdna2Gpu::build_frosted_backdrop_blur(const uint32_t* src_1080p,
                                              bool src_is_tiled) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_) return false;
    auto* arena = static_cast<Rdna2Arena*>(arena_va_);

    const uint32_t* src_ptr = src_1080p ? src_1080p : arena->ui_linear_fb;
    // Evict CPU cachelines for ui_blur_fb so CPU UiCanvas reads fresh GPU-blurred pixels.
    flush_range_parallel_gpu(arena->ui_blur_fb, sizeof(arena->ui_blur_fb));

    UiBlurDownHKernarg ka_h{};
    ka_h.dst_half = reinterpret_cast<uint64_t>(arena->ui_blur_tmp);
    ka_h.src_full = reinterpret_cast<uint64_t>(src_ptr);
    ka_h.src_w = src_is_tiled ? video_w_ : kFrameWidth;
    ka_h.src_h = src_is_tiled ? video_h_ : kFrameHeight;
    ka_h.src_is_tiled = src_is_tiled ? 1u : 0u;

    uint64_t us_h = 0u;
    if (!submit_compute_2d_sync(arena,
                                slot_idx_,
                                fence_seq_,
                                kKernelUiBlurDownH,
                                (kBlurWidth + 7u) / 8u,
                                (kBlurHeight + 7u) / 8u,
                                &ka_h,
                                28u,
                                us_h)) {
        return false;
    }

    UiBlurVKernarg ka_v{};
    ka_v.dst_half = reinterpret_cast<uint64_t>(arena->ui_blur_fb);
    ka_v.src_half = reinterpret_cast<uint64_t>(arena->ui_blur_tmp);
    ka_v.half_w = kBlurWidth;
    ka_v.half_h = kBlurHeight;

    uint64_t us_v = 0u;
    const bool ok = submit_compute_2d_sync(arena,
                                           slot_idx_,
                                           fence_seq_,
                                           kKernelUiBlurV,
                                           (kBlurWidth + 7u) / 8u,
                                           (kBlurHeight + 7u) / 8u,
                                           &ka_v,
                                           sizeof(ka_v),
                                           us_v);
    if (ok) {
        last_dispatch_us_ = us_h + us_v;
        total_dispatches_ += 2u;
    }
    return ok;
#else
    (void)src_1080p;
    (void)src_is_tiled;
    return false;
#endif
}

bool Ps5Rdna2Gpu::blit_ui_linear_to_ps5_tiled(uint32_t* dst_tiled_videoout,
                                              const uint32_t* src_1080p) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_ || !dst_tiled_videoout) return false;
    auto* arena = static_cast<Rdna2Arena*>(arena_va_);
    if (src_1080p != nullptr && src_1080p != arena->ui_linear_fb) {
        std::memcpy(arena->ui_linear_fb, src_1080p, sizeof(arena->ui_linear_fb));
    }
    flush_range_parallel_gpu(arena->ui_linear_fb, sizeof(arena->ui_linear_fb));

    BlitTiledKernarg ka{};
    ka.dst_tiled = reinterpret_cast<uint64_t>(dst_tiled_videoout);
    ka.src_linear = reinterpret_cast<uint64_t>(arena->ui_linear_fb);
    ka.dst_w = video_w_;
    ka.dst_h = video_h_;
    ka.src_w = kFrameWidth;
    ka.src_h = kFrameHeight;

    const bool ok = submit_compute_2d_sync(arena,
                                           slot_idx_,
                                           fence_seq_,
                                           kKernelBlitLinearToTiled,
                                           (video_w_ + 7u) / 8u,
                                           (video_h_ + 7u) / 8u,
                                           &ka,
                                           sizeof(ka),
                                           last_dispatch_us_);
    if (ok) {
        ++total_dispatches_;
    }
    return ok;
#else
    (void)dst_tiled_videoout;
    (void)src_1080p;
    return false;
#endif
}

bool Ps5Rdna2Gpu::present_psp_frame_to_videoout(uint32_t* dst_tiled_videoout,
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
                                                bool viewport_only,
                                                bool src_already_gpu_visible,
                                                uint8_t display_shader) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_ || !dst_tiled_videoout || !src_rgba) return false;
    if (src_w == 0u || src_h == 0u) return false;
    if (!src_already_gpu_visible && (src_w > kPspMaxSrcWidth || src_h > kPspMaxSrcHeight)) return false;
    if (src_already_gpu_visible && (src_w > 3840u || src_h > 2176u)) return false;
    auto* arena = static_cast<Rdna2Arena*>(arena_va_);

    uint64_t gpu_src_va = reinterpret_cast<uint64_t>(src_rgba);
    uint32_t gpu_src_stride = src_stride;
    if (!src_already_gpu_visible) {
        if (src_stride == src_w) {
            const size_t bytes = static_cast<size_t>(src_w) * src_h * sizeof(uint32_t);
            std::memcpy(arena->psp_fb_staging, src_rgba, bytes);
            flush_range_parallel_gpu(arena->psp_fb_staging, bytes);
        } else {
            for (uint32_t y = 0u; y < src_h; ++y) {
                std::memcpy(arena->psp_fb_staging + static_cast<size_t>(y) * src_w,
                            src_rgba + static_cast<size_t>(y) * src_stride,
                            static_cast<size_t>(src_w) * sizeof(uint32_t));
            }
            flush_range_parallel_gpu(arena->psp_fb_staging, static_cast<size_t>(src_w) * src_h * sizeof(uint32_t));
        }
        gpu_src_va = reinterpret_cast<uint64_t>(arena->psp_fb_staging);
        gpu_src_stride = src_w;
    }

    PspPresentKernarg ka{};
    ka.dst_tiled = reinterpret_cast<uint64_t>(dst_tiled_videoout);
    ka.src_linear = gpu_src_va;
    ka.dst_w = video_w_;
    ka.dst_h = video_h_;
    ka.vp_x = vp_x;
    ka.vp_y = vp_y;
    ka.vp_w = vp_w;
    ka.vp_h = vp_h;
    ka.src_w = src_w;
    ka.src_h = src_h;
    ka.src_stride = gpu_src_stride;
    ka.flags = (bilinear ? 1u : 0u) | (scanlines ? 2u : 0u) | (viewport_only ? 4u : 0u) |
               ((static_cast<uint32_t>(display_shader) & 3u) << 4);

    const bool ok = submit_compute_2d_sync(arena,
                                           slot_idx_,
                                           fence_seq_,
                                           kKernelPspPresentUpscale,
                                           (video_w_ + 7u) / 8u,
                                           (video_h_ + 7u) / 8u,
                                           &ka,
                                           sizeof(ka),
                                           last_dispatch_us_);
    if (ok) {
        ++total_dispatches_;
    }
    return ok;
#else
    (void)dst_tiled_videoout;
    (void)src_rgba;
    (void)src_w;
    (void)src_h;
    (void)src_stride;
    (void)vp_x;
    (void)vp_y;
    (void)vp_w;
    (void)vp_h;
    (void)bilinear;
    (void)scanlines;
    (void)viewport_only;
    (void)src_already_gpu_visible;
    (void)display_shader;
    return false;
#endif
}

bool Ps5Rdna2Gpu::rasterize_ge_hd_batch(uint32_t* dst_fb,
                                        uint16_t* dst_zb,
                                        const void* prims,
                                        uint32_t prim_count,
                                        const uint32_t* cluts,
                                        uint32_t clut_count,
                                        uint32_t dst_w,
                                        uint32_t dst_h,
                                        uint32_t fb_stride) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (!ready_ || !arena_va_ || !dst_fb || !dst_zb || !prims || prim_count == 0u || dst_w == 0u || dst_h == 0u) {
        return false;
    }
    auto* arena = static_cast<Rdna2Arena*>(arena_va_);

    // 1. Flush CPU-written primitive batch and CLUT snapshots to unified GDDR6.
    flush_range_parallel_gpu(prims, static_cast<size_t>(prim_count) * kGpuHdPrimStrideBytes);
    if (cluts && clut_count > 0u) {
        flush_range_parallel_gpu(cluts, static_cast<size_t>(clut_count) * 512u * sizeof(uint32_t));
    }

    // 2. Compute batch dirty bounding box + deduplicate/flush guest PSP texture footprints.
    int32_t bmin_x = static_cast<int32_t>(dst_w);
    int32_t bmax_x = -1;
    int32_t bmin_y = static_cast<int32_t>(dst_h);
    int32_t bmax_y = -1;

    struct TexFlushEntry {
        const uint8_t* ptr;
        size_t bytes;
    };
    TexFlushEntry tex_list[512]{};
    uint32_t tex_count = 0u;
    const auto* prim_bytes = static_cast<const uint8_t*>(prims);
    for (uint32_t i = 0u; i < prim_count; ++i) {
        GePrimHeaderView h{};
        std::memcpy(&h, prim_bytes + static_cast<size_t>(i) * kGpuHdPrimStrideBytes, sizeof(h));
        if (h.min_x < bmin_x) bmin_x = h.min_x;
        if (h.max_x > bmax_x) bmax_x = h.max_x;
        if (h.min_y < bmin_y) bmin_y = h.min_y;
        if (h.max_y > bmax_y) bmax_y = h.max_y;
        if (h.kind == 2u || (h.flags & 0x01u) == 0u || h.tex_ptr == nullptr || h.tex_limit == 0u) {
            continue;
        }
        const uint32_t bufw = (h.bufw != 0u) ? h.bufw : h.tw;
        size_t need = 0u;
        if (h.tex_fmt >= 8u && h.tex_fmt <= 10u) {
            const uint32_t bpr = std::max(1u, bufw >> 2);
            const uint32_t rows = (h.th + 3u) >> 2;
            need = static_cast<size_t>(rows) * bpr * ((h.tex_fmt == 8u) ? 8u : 16u);
        } else {
            static constexpr uint32_t kBppBits[8] = {16u, 16u, 16u, 32u, 4u, 8u, 16u, 32u};
            const uint32_t bpp = kBppBits[h.tex_fmt & 7u];
            const uint32_t row_bytes = std::max(1u, (bufw * bpp) >> 3);
            if ((h.flags2 & 0x04u) != 0u) {
                const uint32_t tpr = std::max(1u, row_bytes >> 4);
                need = static_cast<size_t>((h.th + 7u) >> 3) * tpr * 128u;
            } else {
                need = static_cast<size_t>(h.th) * row_bytes;
            }
        }
        if (need > h.tex_limit) need = h.tex_limit;
        if (need == 0u) continue;

        bool merged = false;
        for (uint32_t t = 0u; t < tex_count; ++t) {
            if (tex_list[t].ptr == h.tex_ptr) {
                if (need > tex_list[t].bytes) tex_list[t].bytes = need;
                merged = true;
                break;
            }
        }
        if (!merged) {
            if (tex_count < 512u) {
                tex_list[tex_count++] = TexFlushEntry{h.tex_ptr, need};
            } else {
                flush_range(h.tex_ptr, need);
            }
        }
    }

    bmin_x = std::max<int32_t>(0, bmin_x);
    bmin_y = std::max<int32_t>(0, bmin_y);
    bmax_x = std::min<int32_t>(static_cast<int32_t>(dst_w) - 1, bmax_x);
    bmax_y = std::min<int32_t>(static_cast<int32_t>(dst_h) - 1, bmax_y);
    if (bmin_x > bmax_x || bmin_y > bmax_y) {
        return true;
    }

    if (tex_count > 0u) {
        size_t total_tex_bytes = 0u;
        for (uint32_t t = 0u; t < tex_count; ++t) {
            total_tex_bytes += tex_list[t].bytes;
        }
        __asm__ volatile("sfence" ::: "memory");
        if (worker_pool_size() > 1u && tex_count >= 4u && total_tex_bytes >= 262144u) {
            struct BatchTexFlushJob {
                const TexFlushEntry* entries;
            };
            BatchTexFlushJob batch_job{tex_list};
            parallel_for(
                tex_count,
                [](uint32_t idx, void* ctx) noexcept {
                    const auto* j = static_cast<const BatchTexFlushJob*>(ctx);
                    flush_range_nofence(j->entries[idx].ptr, j->entries[idx].bytes);
                },
                &batch_job);
        } else {
            for (uint32_t t = 0u; t < tex_count; ++t) {
                flush_range_nofence(tex_list[t].ptr, tex_list[t].bytes);
            }
        }
        __asm__ volatile("mfence" ::: "memory");
    }

    const uint32_t tile_x0 = static_cast<uint32_t>(bmin_x) >> 3;
    const uint32_t tile_x1 = static_cast<uint32_t>(bmax_x) >> 3;
    const uint32_t tile_y0 = static_cast<uint32_t>(bmin_y) >> 3;
    const uint32_t tile_y1 = static_cast<uint32_t>(bmax_y) >> 3;
    const uint32_t tiles_w = tile_x1 - tile_x0 + 1u;
    const uint32_t tiles_h = tile_y1 - tile_y0 + 1u;

    const uint32_t bins_x = (dst_w + 31u) >> 5;
    const uint32_t bins_y = (dst_h + 31u) >> 5;
    const bool use_bins = (prim_count > 24u) && (bins_x * bins_y <= kMaxCoarseBins);

    GeBinKernarg bka{};
    uint32_t bin_grid_x = 0u;
    uint32_t bin_grid_y = 0u;
    if (use_bins) {
        const uint32_t bin_x0 = static_cast<uint32_t>(bmin_x) >> 5;
        const uint32_t bin_x1 = static_cast<uint32_t>(bmax_x) >> 5;
        const uint32_t bin_y0 = static_cast<uint32_t>(bmin_y) >> 5;
        const uint32_t bin_y1 = static_cast<uint32_t>(bmax_y) >> 5;
        bka.prims = reinterpret_cast<uint64_t>(prims);
        bka.bin_counts = reinterpret_cast<uint64_t>(arena->ge_bin_counts);
        bka.bin_prims = reinterpret_cast<uint64_t>(arena->ge_bin_prims);
        bka.prim_count = prim_count;
        bka.bins_x = bins_x;
        bka.bin_x_off = bin_x0;
        bka.bin_y_off = bin_y0;
        bin_grid_x = bin_x1 - bin_x0 + 1u;
        bin_grid_y = bin_y1 - bin_y0 + 1u;
    }

    GeRasterKernarg ka{};
    ka.fb = reinterpret_cast<uint64_t>(dst_fb);
    ka.zb = reinterpret_cast<uint64_t>(dst_zb);
    ka.prims = reinterpret_cast<uint64_t>(prims);
    ka.cluts = reinterpret_cast<uint64_t>(cluts);
    ka.bin_counts = reinterpret_cast<uint64_t>(arena->ge_bin_counts);
    ka.bin_prims = reinterpret_cast<uint64_t>(arena->ge_bin_prims);
    ka.prim_count = prim_count;
    ka.dst_w = dst_w;
    ka.dst_h = dst_h;
    ka.fb_stride = fb_stride;
    ka.tile_x_off = tile_x0;
    ka.tile_y_off = tile_y0;
    ka.bins_x = bins_x;
    ka.use_bins = use_bins ? 1u : 0u;

    uint64_t elapsed_us = 0u;
    bool ok = false;
    if (use_bins) {
        // Single-DCB chained dispatch: Stage 1 (32x32 binner) -> CS_PARTIAL_FLUSH -> Stage 2 (8x8 rasterizer) -> EOP!
        // Eliminates the mid-batch CPU spin-wait and second kernel DCB submission.
        const uint32_t s_bin = slot_idx_ & 1u;
        const uint32_t s_rast = s_bin ^ 1u;
        const uint64_t target_fence = ++fence_seq_;

        std::memcpy(arena->kernarg[s_bin], &bka, sizeof(bka));
        flush_range(arena->kernarg[s_bin], sizeof(bka));
        std::memcpy(arena->kernarg[s_rast], &ka, sizeof(ka));
        flush_range(arena->kernarg[s_rast], sizeof(ka));

        arena->fence[s_bin][0] = 0u;
        flush_range(&arena->fence[s_bin][0], 64u);

        const auto emit_stage = [&](uint32_t* c, KernelSlot kslot, uint64_t ka_addr, uint32_t gx, uint32_t gy) -> uint32_t* {
            const auto& km = kernel_meta(kslot);
            const uint64_t shader_addr = reinterpret_cast<uint64_t>(arena->shaders[kslot]);
            const uint32_t start_xyz[3] = {0u, 0u, 0u};
            c = emit_sh_compute(c, kShComputeStartX, start_xyz, 3u);
            const uint32_t num_threads[3] = {km.group_x, km.group_y, km.group_z};
            c = emit_sh_compute(c, kShComputeNumThreadX, num_threads, 3u);
            const uint32_t pgm_regs[2] = {
                static_cast<uint32_t>(shader_addr >> 8),
                static_cast<uint32_t>(shader_addr >> 40),
            };
            c = emit_sh_compute(c, kShComputePgmLo, pgm_regs, 2u);
            const uint32_t rsrc12[2] = {km.pgm_rsrc1, km.pgm_rsrc2};
            c = emit_sh_compute(c, kShComputePgmRsrc1, rsrc12, 2u);
            const uint32_t res_and_se[6] = {0u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu};
            c = emit_sh_compute(c, kShComputeResourceLimits, res_and_se, 6u);
            const uint32_t rsrc3 = km.pgm_rsrc3;
            c = emit_sh_compute(c, kShComputePgmRsrc3, &rsrc3, 1u);
            const uint32_t user_data[6] = {
                0u, 0u, 0u, 0u,
                static_cast<uint32_t>(ka_addr & 0xFFFFFFFFULL),
                static_cast<uint32_t>(ka_addr >> 32),
            };
            c = emit_sh_compute(c, kShComputeUserData0, user_data, 6u);
            *c++ = pm4_type3(kPm4DispatchDirect, 5u, 1u);
            *c++ = gx;
            *c++ = gy;
            *c++ = 1u;
            *c++ = kDispatchInitiatorWave32;
            *c++ = pm4_type3(kPm4EventWrite, 2u, 0u);
            *c++ = 0x07u | (4u << 8);  // CS_PARTIAL_FLUSH
            return c;
        };

        uint32_t* c = arena->dcb[s_bin];
        c = emit_stage(c, kKernelGeBinCoarse, reinterpret_cast<uint64_t>(arena->kernarg[s_bin]), bin_grid_x, bin_grid_y);
        // Invalidate GFX10 L0/L1 vector caches (GLV_INV | GL1_INV) while keeping bin tables HOT in GL2!
        *c++ = pm4_type3(0x58u, 8u, 0u);  // ACQUIRE_MEM
        *c++ = 0u;
        *c++ = 0xFFFFFFFFu;
        *c++ = 0x00FFFFFFu;
        *c++ = 0u;
        *c++ = 0u;
        *c++ = 0x0000000Au;
        *c++ = 0x00000600u;  // GLV_INV | GL1_INV
        c = emit_stage(c, kKernelGeRasterizeHd, reinterpret_cast<uint64_t>(arena->kernarg[s_rast]), tiles_w, tiles_h);
        const uint64_t fence_addr = reinterpret_cast<uint64_t>(const_cast<uint64_t*>(&arena->fence[s_bin][0]));
        c = emit_release_mem_eop64(c, fence_addr, target_fence);
        c = pad_8dw(arena->dcb[s_bin], c);

        const uint32_t dwords = static_cast<uint32_t>(c - arena->dcb[s_bin]);
        flush_range(arena->dcb[s_bin], static_cast<size_t>(dwords) * 4u);

        const uint64_t t0 = monotonic_time_us();
        Rdna2DcbSubmitDesc desc{};
        desc.command_address = reinterpret_cast<uint64_t>(arena->dcb[s_bin]);
        desc.dword_count = dwords;
        desc.flags = 0u;
        if (sceAgcDriverSubmitDcb(&desc) == 0) {
            (void)sceAgcSuspendPoint();
            for (uint32_t spin = 0u; spin < 32000u; ++spin) {
                invalidate_line(&arena->fence[s_bin][0]);
                if (arena->fence[s_bin][0] == target_fence) {
                    elapsed_us = monotonic_time_us() - t0;
                    ok = true;
                    break;
                }
                __asm__ volatile("pause" ::: "memory");
            }
            if (!ok) {
                for (uint32_t wait = 0u; wait < 200u; ++wait) {
                    invalidate_line(&arena->fence[s_bin][0]);
                    if (arena->fence[s_bin][0] == target_fence) {
                        elapsed_us = monotonic_time_us() - t0;
                        ok = true;
                        break;
                    }
                    (void)sceKernelUsleep(100u);
                }
            }
        }
    } else {
        ok = submit_compute_2d_sync(arena,
                                    slot_idx_,
                                    fence_seq_,
                                    kKernelGeRasterizeHd,
                                    tiles_w,
                                    tiles_h,
                                    &ka,
                                    sizeof(ka),
                                    elapsed_us);
    }
    if (ok) {
        last_ge_us_ = elapsed_us;
        last_dispatch_us_ = last_ge_us_;
        ++total_dispatches_;
        ++ge_dispatches_;
    }
    return ok;
#else
    (void)dst_fb;
    (void)dst_zb;
    (void)prims;
    (void)prim_count;
    (void)cluts;
    (void)clut_count;
    (void)dst_w;
    (void)dst_h;
    (void)fb_stride;
    return false;
#endif
}

void Ps5Rdna2Gpu::sync_cpu_gpu_range(void* addr, size_t bytes) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (ready_ && addr && bytes > 0u) {
        flush_range_parallel_gpu(addr, bytes);
    }
#else
    (void)addr;
    (void)bytes;
#endif
}

}  // namespace p5psp::platform
