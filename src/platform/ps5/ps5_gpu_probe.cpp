#include "platform/ps5/ps5_gpu_probe.hpp"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "platform/pal.hpp"

#ifdef P5PSP_PLATFORM_PS5
extern "C" {
struct AgcDcbSubmitDesc {
    uint64_t command_address;
    uint32_t dword_count;
    uint32_t flags;
};
static_assert(sizeof(AgcDcbSubmitDesc) == 0x10u, "AgcDcbSubmitDesc ABI size mismatch");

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

// Direct DT_NEEDED imports resolved from /<sandbox>/common/lib/libSceAgcDriver.sprx & libSceAgc.sprx
uint32_t sceAgcDriverGetSetFlipPacketSizeInDwords(void);
uint32_t sceAgcDriverGetWaitRenderingPacketSizeInDwords(void);
int32_t sceAgcDriverSubmitDcb(const AgcDcbSubmitDesc* desc);
int32_t sceAgcSuspendPoint(void);
}
#endif

namespace p5psp::platform {

namespace {

#ifdef P5PSP_PLATFORM_PS5
constexpr int kMemTypeWcGarlic = 3;  // Write-combining GPU GDDR6 (matches VideoOut buffers)
constexpr int kProtCpuGpuRw = 0x33;  // CPU_RW (0x03) | GPU_RW (0x30)
constexpr size_t kProbeArenaBytes = 2u * 1024u * 1024u;
constexpr size_t kProbeArenaAlign = 2u * 1024u * 1024u;

void gpu_flush_range(const volatile void* ptr, size_t bytes) noexcept {
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t{63u};
    const uintptr_t end = (reinterpret_cast<uintptr_t>(ptr) + bytes + 63u) & ~uintptr_t{63u};
    __asm__ volatile("sfence" ::: "memory");
    for (uintptr_t addr = start; addr < end; addr += 64u) {
        __asm__ volatile("clflush (%0)" : : "r"(reinterpret_cast<const void*>(addr)) : "memory");
    }
    __asm__ volatile("sfence" ::: "memory");
}

// Standard AMD GFX10 (RDNA2 / gfx1013) PM4 Type-3 packet header.
// shader_type: 0 = Graphics, 1 = Compute (selects Compute SH pipe on Graphics DCB).
[[nodiscard]] constexpr uint32_t pm4_type3(uint32_t opcode, uint32_t total_dwords, uint32_t shader_type = 0u) noexcept {
    return (3u << 30) | (((total_dwords - 2u) & 0x3FFFu) << 16) | ((opcode & 0xFFu) << 8) | ((shader_type & 1u) << 1);
}

// AMD GFX10 PM4 opcodes (public AMD RDNA2 ISA & Linux amdgpu gfx_v10_0).
constexpr uint32_t kPm4Nop = 0x10u;
constexpr uint32_t kPm4DispatchDirect = 0x15u;
constexpr uint32_t kPm4WriteData = 0x37u;
constexpr uint32_t kPm4EventWrite = 0x46u;
constexpr uint32_t kPm4ReleaseMem = 0x49u;
constexpr uint32_t kPm4SetShReg = 0x76u;

// AMD GFX10 Compute SH register offsets (relative to SH base 0x2C00).
constexpr uint32_t kShComputePgmLo = 0x200u;           // 0x2E00
constexpr uint32_t kShComputeNumThreadX = 0x207u;      // 0x2E07..0x2E09 (X, Y, Z)
constexpr uint32_t kShComputePgmRsrc1 = 0x212u;        // 0x2E12..0x2E13 (RSRC1, RSRC2)
constexpr uint32_t kShComputeResourceLimits = 0x215u;  // 0x2E15
constexpr uint32_t kShComputePgmRsrc3 = 0x228u;        // 0x2E28
constexpr uint32_t kShComputeUserData0 = 0x240u;       // 0x2E40..0x2E4F

// Independently compiled LLVM 21 (-target amdgcn-amd-amdhsa -mcpu=gfx1013 -O3) Wave32 compute kernel:
//   kernel void probe_fill(global uint32_t* out, uint32_t magic) {
//       uint32_t tid = workitem_id_x() + workgroup_id_x() * 32u;
//       out[tid] = magic + tid;
//   }
constexpr uint32_t kProbeFillRsrc1 = 0xE0AF0040u;
constexpr uint32_t kProbeFillRsrc2 = 0x0000008Cu;
constexpr uint32_t kProbeFillRsrc3 = 0x00000000u;
constexpr uint32_t kDispatchInitiatorWave32 = 0x00008001u;

constexpr uint32_t kGfx1013ProbeFillIsa[18] = {
    0xBFA10001u,               // s_clause 0x1
    0xF4000082u, 0xFA000008u,  // s_load_dword s2, s[4:5], 0x8
    0xF4040002u, 0xFA000000u,  // s_load_dwordx2 s[0:1], s[4:5], 0x0
    0x7E020280u,               // v_mov_b32_e32 v1, 0
    0xD7460000u, 0x04010A06u,  // v_lshl_add_u32 v0, s6, 5, v0
    0xD6FF0001u, 0x00020082u,  // v_lshlrev_b64 v[1:2], 2, v[0:1]
    0xBF8CC07Fu,               // s_waitcnt lgkmcnt(0)
    0x4A060002u,               // v_add_nc_u32_e32 v3, s2, v0
    0xD70F6A00u, 0x00020200u,  // v_add_co_u32 v0, vcc_lo, s0, v1
    0x50020401u,               // v_add_co_ci_u32_e32 v1, vcc_lo, s1, v2, vcc_lo
    0xDC708000u, 0x007D0300u,  // global_store_dword v[0:1], v3, off
    0xBF810000u,               // s_endpgm
};

struct ProbeKernarg {
    uint64_t out_ptr;
    uint32_t magic;
    uint32_t pad;
};

struct ProbeArenaLayout {
    alignas(256) uint32_t dcb_fence[256];
    alignas(256) uint32_t dcb_compute[256];
    alignas(256) uint32_t shader_code[64];
    alignas(256) ProbeKernarg kernarg;
    alignas(256) volatile uint32_t fence_cp[8];
    alignas(256) volatile uint32_t fence_cs[8];
    alignas(256) volatile uint32_t cs_out[256];
};

[[nodiscard]] uint32_t* emit_set_sh_reg_compute(uint32_t* p,
                                                uint32_t reg_off,
                                                const uint32_t* vals,
                                                uint32_t count) noexcept {
    *p++ = pm4_type3(kPm4SetShReg, 2u + count, 1u);
    *p++ = reg_off;
    for (uint32_t i = 0u; i < count; ++i) {
        *p++ = vals[i];
    }
    return p;
}

[[nodiscard]] uint32_t* pad_dcb_8dw(uint32_t* base, uint32_t* cur) noexcept {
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

[[nodiscard]] bool wait_either_fence(volatile uint32_t* a,
                                     uint32_t exp_a,
                                     volatile uint32_t* b,
                                     uint32_t exp_b,
                                     uint32_t max_ms) noexcept {
    for (uint32_t step = 0u; step < max_ms * 10u; ++step) {
        __asm__ volatile("lfence" ::: "memory");
        if (*a == exp_a || *b == exp_b) {
            return true;
        }
        (void)sceKernelUsleep(100u);
    }
    __asm__ volatile("lfence" ::: "memory");
    return (*a == exp_a || *b == exp_b);
}
#endif

}  // namespace

void run_ps5_gpu_probe(Ps5GpuProbeReport& out_report) noexcept {
    out_report = Ps5GpuProbeReport{};
#ifdef P5PSP_PLATFORM_PS5
    log_info("GPU Probe (M5.1e): starting WC_GARLIC + clflush PS5 RDNA2 (gfx1013) AGC probe...");

    out_report.set_flip_dwords = sceAgcDriverGetSetFlipPacketSizeInDwords();
    out_report.wait_render_dwords = sceAgcDriverGetWaitRenderingPacketSizeInDwords();
    out_report.agc_driver_linked = (out_report.set_flip_dwords > 0u && out_report.wait_render_dwords > 0u);

    using SubmitDcbFn = int32_t (*)(const AgcDcbSubmitDesc*);
    using SuspendPtFn = int32_t (*)(void);
    volatile SubmitDcbFn submit_dcb_fn = &sceAgcDriverSubmitDcb;
    volatile SuspendPtFn suspend_pt_fn = &sceAgcSuspendPoint;
    const SubmitDcbFn submit_dcb = submit_dcb_fn;
    const SuspendPtFn suspend_pt = suspend_pt_fn;
    {
        char msg[224];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: AgcDriver OK! setFlipDw=0x%x waitRenderDw=0x%x submitDcb=%p suspendPt=%p",
                      out_report.set_flip_dwords,
                      out_report.wait_render_dwords,
                      reinterpret_cast<const void*>(submit_dcb),
                      reinterpret_cast<const void*>(suspend_pt));
        log_info(msg);
    }

    if (submit_dcb == nullptr) {
        std::snprintf(out_report.summary, sizeof(out_report.summary), "RDNA2 AGC:LINKED SUBMIT_NULL");
        return;
    }

    // Allocate a 2 MiB WC_GARLIC GPU-visible DMEM arena (identical to VideoOut framebuffers).
    const int64_t total_dmem = sceKernelGetDirectMemorySize();
    int64_t phys = 0;
    const int32_t alloc_rc =
        sceKernelAllocateDirectMemory(0, total_dmem, kProbeArenaBytes, kProbeArenaAlign, kMemTypeWcGarlic, &phys);
    if (alloc_rc != 0) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "GPU Probe: WC_GARLIC DMEM alloc failed rc=0x%08x", static_cast<uint32_t>(alloc_rc));
        log_info(msg);
        std::snprintf(out_report.summary, sizeof(out_report.summary), "AGC:LINKED DMEM_FAIL=0x%08x", static_cast<uint32_t>(alloc_rc));
        return;
    }

    void* va = nullptr;
    const int32_t map_rc = sceKernelMapDirectMemory(&va, kProbeArenaBytes, kProtCpuGpuRw, 0, phys, kProbeArenaAlign);
    if (map_rc != 0 || va == nullptr) {
        (void)sceKernelReleaseDirectMemory(phys, kProbeArenaBytes);
        char msg[160];
        std::snprintf(msg, sizeof(msg), "GPU Probe: WC_GARLIC DMEM map(0x33) failed rc=0x%08x", static_cast<uint32_t>(map_rc));
        log_info(msg);
        std::snprintf(out_report.summary, sizeof(out_report.summary), "AGC:LINKED MAP_FAIL=0x%08x", static_cast<uint32_t>(map_rc));
        return;
    }

    std::memset(va, 0, sizeof(ProbeArenaLayout));
    auto* arena = static_cast<ProbeArenaLayout*>(va);

    // Step 2: Hardware RDNA2 Command Processor test (IT_WRITE_DATA DST_SEL=MEMORY_SYNC + IT_RELEASE_MEM EOP).
    for (size_t i = 0u; i < 8u; ++i) {
        arena->fence_cp[i] = 0u;
    }
    const uint64_t fence_wd_addr = reinterpret_cast<uint64_t>(const_cast<uint32_t*>(&arena->fence_cp[0]));
    const uint64_t fence_rm_addr = reinterpret_cast<uint64_t>(const_cast<uint32_t*>(&arena->fence_cp[2]));

    uint32_t* p = arena->dcb_fence;
    // Packet A: IT_WRITE_DATA with ENGINE_SEL=ME(1), WR_CONFIRM=1 (bit 20), DST_SEL=2 (MEMORY_SYNC).
    *p++ = pm4_type3(kPm4WriteData, 6u, 0u);
    *p++ = (1u << 30) | (1u << 20) | (2u << 8);
    *p++ = static_cast<uint32_t>(fence_wd_addr & 0xFFFFFFFCULL);
    *p++ = static_cast<uint32_t>(fence_wd_addr >> 32);
    *p++ = 0x1337CAFEu;
    *p++ = 0xBEEF0001u;

    // Packet B: IT_RELEASE_MEM EOP (CACHE_FLUSH_AND_INV_TS_EVENT + GL2_WB|GL2_INV, 64-bit immediate).
    *p++ = pm4_type3(kPm4ReleaseMem, 7u, 0u);
    *p++ = 0x14u | (5u << 8) | (1u << 12) | (1u << 14) | (1u << 15) | (1u << 20) | (1u << 21);
    *p++ = (2u << 29);
    *p++ = static_cast<uint32_t>(fence_rm_addr & 0xFFFFFFF8ULL);
    *p++ = static_cast<uint32_t>(fence_rm_addr >> 32);
    *p++ = 0xCAFEBABEu;
    *p++ = 0x12345678u;

    p = pad_dcb_8dw(arena->dcb_fence, p);
    const uint32_t cp_dwords = static_cast<uint32_t>(p - arena->dcb_fence);
    gpu_flush_range(arena->dcb_fence, static_cast<size_t>(cp_dwords) * 4u);

    AgcDcbSubmitDesc cp_desc{};
    cp_desc.command_address = reinterpret_cast<uint64_t>(arena->dcb_fence);
    cp_desc.dword_count = cp_dwords;
    cp_desc.flags = 0u;
    out_report.cp_submit_rc = submit_dcb(&cp_desc);
    int32_t sp_rc = -1;
    bool cp_hit = false;
    if (out_report.cp_submit_rc == 0) {
        cp_hit = wait_either_fence(&arena->fence_cp[0], 0x1337CAFEu, &arena->fence_cp[2], 0xCAFEBABEu, 15u);
        if (!cp_hit && suspend_pt != nullptr) {
            sp_rc = suspend_pt();
            cp_hit = wait_either_fence(&arena->fence_cp[0], 0x1337CAFEu, &arena->fence_cp[2], 0xCAFEBABEu, 25u);
        }
        out_report.agc_cp_fence_verified = cp_hit;
    }
    {
        char msg[240];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: DCB CP (%udw va=%p) rc=0x%08x sp=0x%08x hit=%d wd=(0x%08x,0x%08x) rm=(0x%08x,0x%08x)",
                      cp_dwords,
                      va,
                      static_cast<uint32_t>(out_report.cp_submit_rc),
                      static_cast<uint32_t>(sp_rc),
                      cp_hit ? 1 : 0,
                      static_cast<uint32_t>(arena->fence_cp[0]),
                      static_cast<uint32_t>(arena->fence_cp[1]),
                      static_cast<uint32_t>(arena->fence_cp[2]),
                      static_cast<uint32_t>(arena->fence_cp[3]));
        log_info(msg);
    }

    // Step 3: Live 2230 MHz RDNA2 (gfx1013) Wave32 Compute Shader Dispatch (64 threads)!
    if (out_report.agc_cp_fence_verified) {
        for (size_t i = 0u; i < 64u; ++i) {
            arena->shader_code[i] = 0xBF9F0000u;  // s_code_end I$ padding
        }
        std::memcpy(arena->shader_code, kGfx1013ProbeFillIsa, sizeof(kGfx1013ProbeFillIsa));
        gpu_flush_range(arena->shader_code, sizeof(arena->shader_code));

        for (size_t i = 0u; i < 64u; ++i) {
            arena->cs_out[i] = 0u;
        }
        for (size_t i = 0u; i < 8u; ++i) {
            arena->fence_cs[i] = 0u;
        }

        arena->kernarg.out_ptr = reinterpret_cast<uint64_t>(const_cast<uint32_t*>(arena->cs_out));
        arena->kernarg.magic = 0x50533500u;
        arena->kernarg.pad = 0u;
        gpu_flush_range(&arena->kernarg, sizeof(arena->kernarg));

        const uint64_t shader_addr = reinterpret_cast<uint64_t>(arena->shader_code);
        const uint64_t kernarg_addr = reinterpret_cast<uint64_t>(&arena->kernarg);
        const uint64_t fence_cs_addr = reinterpret_cast<uint64_t>(const_cast<uint32_t*>(&arena->fence_cs[0]));

        uint32_t* c = arena->dcb_compute;
        const uint32_t pgm_regs[2] = {
            static_cast<uint32_t>(shader_addr >> 8),
            static_cast<uint32_t>(shader_addr >> 40),
        };
        c = emit_set_sh_reg_compute(c, kShComputePgmLo, pgm_regs, 2u);

        const uint32_t num_threads[3] = {32u, 1u, 1u};
        c = emit_set_sh_reg_compute(c, kShComputeNumThreadX, num_threads, 3u);

        const uint32_t rsrc12[2] = {kProbeFillRsrc1, kProbeFillRsrc2};
        c = emit_set_sh_reg_compute(c, kShComputePgmRsrc1, rsrc12, 2u);

        const uint32_t res_limits = 0u;
        c = emit_set_sh_reg_compute(c, kShComputeResourceLimits, &res_limits, 1u);

        const uint32_t rsrc3 = kProbeFillRsrc3;
        c = emit_set_sh_reg_compute(c, kShComputePgmRsrc3, &rsrc3, 1u);

        const uint32_t user_data[6] = {
            0u,
            0u,
            0u,
            0u,
            static_cast<uint32_t>(kernarg_addr & 0xFFFFFFFFULL),
            static_cast<uint32_t>(kernarg_addr >> 32),
        };
        c = emit_set_sh_reg_compute(c, kShComputeUserData0, user_data, 6u);

        // Dispatch 2 Wave32 workgroups (64 threads) with CS_W32_EN | COMPUTE_SHADER_EN.
        *c++ = pm4_type3(kPm4DispatchDirect, 5u, 1u);
        *c++ = 2u;
        *c++ = 1u;
        *c++ = 1u;
        *c++ = kDispatchInitiatorWave32;

        // CS_PARTIAL_FLUSH + IT_RELEASE_MEM with full GL2/GL1/GLV writeback+invalidate.
        *c++ = pm4_type3(kPm4EventWrite, 2u, 0u);
        *c++ = 0x07u | (4u << 8);

        *c++ = pm4_type3(kPm4ReleaseMem, 7u, 0u);
        *c++ = 0x14u | (5u << 8) | (1u << 12) | (1u << 14) | (1u << 15) | (1u << 20) | (1u << 21);
        *c++ = (2u << 29);
        *c++ = static_cast<uint32_t>(fence_cs_addr & 0xFFFFFFF8ULL);
        *c++ = static_cast<uint32_t>(fence_cs_addr >> 32);
        *c++ = 0x1337C0DEu;
        *c++ = 0x50533530u;

        c = pad_dcb_8dw(arena->dcb_compute, c);
        const uint32_t cs_dwords = static_cast<uint32_t>(c - arena->dcb_compute);
        gpu_flush_range(arena->dcb_compute, static_cast<size_t>(cs_dwords) * 4u);

        const uint64_t t0 = monotonic_time_us();
        AgcDcbSubmitDesc cs_desc{};
        cs_desc.command_address = reinterpret_cast<uint64_t>(arena->dcb_compute);
        cs_desc.dword_count = cs_dwords;
        cs_desc.flags = 0u;
        out_report.cs_submit_rc = submit_dcb(&cs_desc);
        if (out_report.cs_submit_rc == 0 && suspend_pt != nullptr && sp_rc == 0) {
            (void)suspend_pt();
        }
        if (out_report.cs_submit_rc == 0 &&
            wait_either_fence(&arena->fence_cs[0], 0x1337C0DEu, &arena->fence_cs[1], 0x50533530u, 50u)) {
            out_report.cs_elapsed_us = monotonic_time_us() - t0;
            __asm__ volatile("lfence" ::: "memory");
            bool all_ok = true;
            for (uint32_t i = 0u; i < 64u; ++i) {
                if (arena->cs_out[i] != (0x50533500u + i)) {
                    all_ok = false;
                    break;
                }
            }
            out_report.cs_sample0 = arena->cs_out[0];
            out_report.cs_sample63 = arena->cs_out[63];
            out_report.agc_compute_verified = all_ok;
        } else {
            out_report.cs_elapsed_us = monotonic_time_us() - t0;
            out_report.cs_sample0 = arena->cs_out[0];
            out_report.cs_sample63 = arena->cs_out[63];
        }
        char msg[240];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: RDNA2 gfx1013 CS64 (%udw) rc=0x%08x fence=0x%08x verified=%d us=%llu out[0]=0x%08x out[63]=0x%08x",
                      cs_dwords,
                      static_cast<uint32_t>(out_report.cs_submit_rc),
                      static_cast<uint32_t>(arena->fence_cs[0]),
                      out_report.agc_compute_verified ? 1 : 0,
                      static_cast<unsigned long long>(out_report.cs_elapsed_us),
                      out_report.cs_sample0,
                      out_report.cs_sample63);
        log_info(msg);
    }

    (void)sceKernelMunmap(va, kProbeArenaBytes);
    (void)sceKernelReleaseDirectMemory(phys, kProbeArenaBytes);

    std::snprintf(out_report.summary,
                  sizeof(out_report.summary),
                  "RDNA2 AGC:%s  CP:%s  GFX1013_CS:%s (%lluus)",
                  out_report.agc_driver_linked ? "OK" : "NO",
                  out_report.agc_cp_fence_verified ? "OK" : "NO",
                  out_report.agc_compute_verified ? "LIVE!" : "NO",
                  static_cast<unsigned long long>(out_report.cs_elapsed_us));
    char full_log[240];
    std::snprintf(full_log, sizeof(full_log), "GPU Probe Summary: %s", out_report.summary);
    log_info(full_log);
#else
    std::snprintf(out_report.summary, sizeof(out_report.summary), "HOST (PS5 RDNA2 AGC probe inactive)");
#endif
}

}  // namespace p5psp::platform
