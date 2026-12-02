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
int32_t sceAgcInit(void* state, uint32_t state_size);
uint32_t sceAgcDriverGetSetFlipPacketSizeInDwords(void);
uint32_t sceAgcDriverGetWaitRenderingPacketSizeInDwords(void);
int32_t sceAgcDriverSubmitDcb(const AgcDcbSubmitDesc* desc);
int32_t sceAgcSuspendPoint(void);
}
#endif

namespace p5psp::platform {

namespace {

#ifdef P5PSP_PLATFORM_PS5
constexpr int kMemTypeMainCpu = 0x0C;  // PS5 main direct memory (CPU+GPU accessible)
constexpr int kProtCpuGpuRw = 0x33;    // CPU_RW (0x03) | GPU_RW (0x30)
constexpr size_t kProbeArenaBytes = 2u * 1024u * 1024u;
constexpr size_t kProbeArenaAlign = 2u * 1024u * 1024u;

uint64_t g_agc_init_state = 0u;

void gpu_flush_range(const volatile void* ptr, size_t bytes) noexcept {
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t{63u};
    const uintptr_t end = (reinterpret_cast<uintptr_t>(ptr) + bytes + 63u) & ~uintptr_t{63u};
    __asm__ volatile("sfence" ::: "memory");
    for (uintptr_t addr = start; addr < end; addr += 64u) {
        __asm__ volatile("clflush (%0)" : : "r"(reinterpret_cast<const void*>(addr)) : "memory");
    }
    __asm__ volatile("sfence" ::: "memory");
}

void gpu_invalidate_line(const volatile void* ptr) noexcept {
    __asm__ volatile("clflush (%0)" : : "r"(reinterpret_cast<const void*>(const_cast<const void*>(ptr))) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

// Standard AMD GFX10 (RDNA2 / gfx1013) PM4 Type-3 packet header.
// shader_type: 0 = Graphics, 1 = Compute (selects Compute SH pipe on Graphics DCB).
[[nodiscard]] constexpr uint32_t pm4_type3(uint32_t opcode, uint32_t total_dwords, uint32_t shader_type = 0u) noexcept {
    return (3u << 30) | (((total_dwords - 2u) & 0x3FFFu) << 16) | ((opcode & 0xFFu) << 8) | ((shader_type & 1u) << 1);
}

// AMD GFX10 PM4 opcodes (public AMD RDNA2 ISA & Linux amdgpu gfx_v10_0).
constexpr uint32_t kPm4Nop = 0x10u;
constexpr uint32_t kPm4DispatchDirect = 0x15u;
constexpr uint32_t kPm4EventWrite = 0x46u;
constexpr uint32_t kPm4ReleaseMem = 0x49u;
constexpr uint32_t kPm4SetShReg = 0x76u;

// AMD GFX10 Compute SH register offsets (relative to SH base 0x2C00, verified against Mesa gfx10.json).
constexpr uint32_t kShComputeStartX = 0x204u;          // 0x2E04..0x2E06 (START_X, Y, Z)
constexpr uint32_t kShComputeNumThreadX = 0x207u;      // 0x2E07..0x2E09 (NUM_THREAD_X, Y, Z)
constexpr uint32_t kShComputePgmLo = 0x20Cu;           // 0x2E0C..0x2E0D (PGM_LO, PGM_HI)
constexpr uint32_t kShComputePgmRsrc1 = 0x212u;        // 0x2E12..0x2E13 (RSRC1, RSRC2)
constexpr uint32_t kShComputeResourceLimits = 0x215u;  // 0x2E15..0x2E1A (LIMITS, SE0, SE1, TMPRING, SE2, SE3)
constexpr uint32_t kShComputePgmRsrc3 = 0x228u;        // 0x2E28 (RSRC3)
constexpr uint32_t kShComputeUserData0 = 0x240u;       // 0x2E40..0x2E4F

// Independently compiled LLVM 21 (-target amdgcn-amd-amdhsa -mcpu=gfx1013 -O3) Wave32 compute kernel:
//   kernel void probe_fill(global uint32_t* out, uint32_t magic) {
//       uint32_t tid = workitem_id_x() + workgroup_id_x() * 32u;
//       out[tid] = magic + tid;
//   }
constexpr uint32_t kProbeFillRsrc1 = 0xE0AF0040u;
constexpr uint32_t kProbeFillRsrc2 = 0x0000008Cu;
constexpr uint32_t kProbeFillRsrc3 = 0x00000000u;
// COMPUTE_SHADER_EN (bit 0) | FORCE_START_AT_000 (bit 2) | CS_W32_EN (bit 15)
constexpr uint32_t kDispatchInitiatorWave32 = 0x00008005u;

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
    alignas(256) volatile uint64_t fence_cp;
    alignas(256) volatile uint64_t fence_cs;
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

// PS5 GFX10 (gfx1013) 8-DWORD IT_RELEASE_MEM (0x49) EOP 64-bit immediate fence + GL2 writeback/invalidate.
[[nodiscard]] uint32_t* emit_release_mem_eop64(uint32_t* p, uint64_t fence_addr, uint64_t value) noexcept {
    *p++ = pm4_type3(kPm4ReleaseMem, 8u, 0u);  // 0xC0064900 (8 DWORDs total!)
    *p++ = 0x06000528u;                         // BOTTOM_OF_PIPE_TS | EOP(5) | GL2 WB+INV
    *p++ = 0x42010000u;                         // 64-bit immediate write to memory
    *p++ = static_cast<uint32_t>(fence_addr & 0xFFFFFFF8ULL);
    *p++ = static_cast<uint32_t>(fence_addr >> 32);
    *p++ = static_cast<uint32_t>(value & 0xFFFFFFFFULL);
    *p++ = static_cast<uint32_t>(value >> 32);
    *p++ = 0u;  // int_ctxid (8th DWORD required on GFX10)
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

[[nodiscard]] bool wait_fence_u64(volatile uint64_t* slot, uint64_t expected, uint32_t max_ms) noexcept {
    for (uint32_t step = 0u; step < max_ms * 10u; ++step) {
        gpu_invalidate_line(slot);
        if (*slot == expected) {
            return true;
        }
        (void)sceKernelUsleep(100u);
    }
    gpu_invalidate_line(slot);
    return (*slot == expected);
}
#endif

}  // namespace

void run_ps5_gpu_probe(Ps5GpuProbeReport& out_report) noexcept {
    out_report = Ps5GpuProbeReport{};
#ifdef P5PSP_PLATFORM_PS5
    log_info("GPU Probe (M5.1g): starting sceAgcInit + 8dw RELEASE_MEM + gfx1013 CS64 probe...");

    using AgcInitFn = int32_t (*)(void*, uint32_t);
    using SubmitDcbFn = int32_t (*)(const AgcDcbSubmitDesc*);
    using SuspendPtFn = int32_t (*)(void);
    volatile AgcInitFn agc_init_fn = &sceAgcInit;
    volatile SubmitDcbFn submit_dcb_fn = &sceAgcDriverSubmitDcb;
    volatile SuspendPtFn suspend_pt_fn = &sceAgcSuspendPoint;
    const AgcInitFn agc_init = agc_init_fn;
    const SubmitDcbFn submit_dcb = submit_dcb_fn;
    const SuspendPtFn suspend_pt = suspend_pt_fn;

    int32_t init_rc = -1;
    if (agc_init != nullptr) {
        g_agc_init_state = 0u;
        init_rc = agc_init(&g_agc_init_state, static_cast<uint32_t>(sizeof(g_agc_init_state)));
    }

    out_report.set_flip_dwords = sceAgcDriverGetSetFlipPacketSizeInDwords();
    out_report.wait_render_dwords = sceAgcDriverGetWaitRenderingPacketSizeInDwords();
    out_report.agc_driver_linked = (init_rc == 0 && out_report.set_flip_dwords > 0u);
    {
        char msg[240];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: sceAgcInit rc=0x%08x state=0x%llx setFlipDw=0x%x waitRenderDw=0x%x",
                      static_cast<uint32_t>(init_rc),
                      static_cast<unsigned long long>(g_agc_init_state),
                      out_report.set_flip_dwords,
                      out_report.wait_render_dwords);
        log_info(msg);
    }

    if (submit_dcb == nullptr || suspend_pt == nullptr) {
        std::snprintf(out_report.summary, sizeof(out_report.summary), "RDNA2 AGC:INIT=0x%08x MISSING_SYM", static_cast<uint32_t>(init_rc));
        return;
    }

    // Allocate 2 MiB main direct memory (type=0x0c, prot=0x33 = CPU_RW | GPU_RW).
    const int64_t total_dmem = sceKernelGetDirectMemorySize();
    int64_t phys = 0;
    const int32_t alloc_rc =
        sceKernelAllocateDirectMemory(0, total_dmem, kProbeArenaBytes, kProbeArenaAlign, kMemTypeMainCpu, &phys);
    if (alloc_rc != 0) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "GPU Probe: DMEM(0x0c) alloc failed rc=0x%08x", static_cast<uint32_t>(alloc_rc));
        log_info(msg);
        std::snprintf(out_report.summary, sizeof(out_report.summary), "AGC:INIT_OK DMEM_FAIL=0x%08x", static_cast<uint32_t>(alloc_rc));
        return;
    }

    void* va = nullptr;
    const int32_t map_rc = sceKernelMapDirectMemory(&va, kProbeArenaBytes, kProtCpuGpuRw, 0, phys, kProbeArenaAlign);
    if (map_rc != 0 || va == nullptr) {
        (void)sceKernelReleaseDirectMemory(phys, kProbeArenaBytes);
        char msg[160];
        std::snprintf(msg, sizeof(msg), "GPU Probe: DMEM(0x0c) map(0x33) failed rc=0x%08x", static_cast<uint32_t>(map_rc));
        log_info(msg);
        std::snprintf(out_report.summary, sizeof(out_report.summary), "AGC:INIT_OK MAP_FAIL=0x%08x", static_cast<uint32_t>(map_rc));
        return;
    }

    std::memset(va, 0, sizeof(ProbeArenaLayout));
    auto* arena = static_cast<ProbeArenaLayout*>(va);

    // Step 2: Hardware RDNA2 Command Processor test (8-DWORD GFX10 IT_RELEASE_MEM EOP fence!).
    constexpr uint64_t kFenceCpMagic = UINT64_C(0xBEEF00011337CAFE);
    arena->fence_cp = UINT64_C(0x1111111111111111);
    gpu_flush_range(&arena->fence_cp, sizeof(arena->fence_cp));

    const uint64_t fence_cp_addr = reinterpret_cast<uint64_t>(const_cast<uint64_t*>(&arena->fence_cp));
    uint32_t* p = arena->dcb_fence;
    p = emit_release_mem_eop64(p, fence_cp_addr, kFenceCpMagic);
    p = pad_dcb_8dw(arena->dcb_fence, p);
    const uint32_t cp_dwords = static_cast<uint32_t>(p - arena->dcb_fence);
    gpu_flush_range(arena->dcb_fence, static_cast<size_t>(cp_dwords) * 4u);

    const uint64_t t_cp0 = monotonic_time_us();
    AgcDcbSubmitDesc cp_desc{};
    cp_desc.command_address = reinterpret_cast<uint64_t>(arena->dcb_fence);
    cp_desc.dword_count = cp_dwords;
    cp_desc.flags = 0u;
    out_report.cp_submit_rc = submit_dcb(&cp_desc);
    const int32_t sp_cp_rc = (out_report.cp_submit_rc == 0) ? suspend_pt() : -1;
    uint64_t cp_us = 0u;
    if (out_report.cp_submit_rc == 0) {
        out_report.agc_cp_fence_verified = wait_fence_u64(&arena->fence_cp, kFenceCpMagic, 50u);
        cp_us = monotonic_time_us() - t_cp0;
    }
    {
        char msg[240];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: DCB EOP8 (%udw va=%p) rc=0x%08x sp=0x%08x verified=%d us=%llu fence=0x%016llx",
                      cp_dwords,
                      va,
                      static_cast<uint32_t>(out_report.cp_submit_rc),
                      static_cast<uint32_t>(sp_cp_rc),
                      out_report.agc_cp_fence_verified ? 1 : 0,
                      static_cast<unsigned long long>(cp_us),
                      static_cast<unsigned long long>(arena->fence_cp));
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
        gpu_flush_range(arena->cs_out, 64u * sizeof(uint32_t));

        constexpr uint64_t kFenceCsMagic = UINT64_C(0x505335301337C0DE);
        arena->fence_cs = UINT64_C(0x2222222222222222);
        gpu_flush_range(&arena->fence_cs, sizeof(arena->fence_cs));

        arena->kernarg.out_ptr = reinterpret_cast<uint64_t>(const_cast<uint32_t*>(arena->cs_out));
        arena->kernarg.magic = 0x50533500u;
        arena->kernarg.pad = 0u;
        gpu_flush_range(&arena->kernarg, sizeof(arena->kernarg));

        const uint64_t shader_addr = reinterpret_cast<uint64_t>(arena->shader_code);
        const uint64_t kernarg_addr = reinterpret_cast<uint64_t>(&arena->kernarg);
        const uint64_t fence_cs_addr = reinterpret_cast<uint64_t>(const_cast<uint64_t*>(&arena->fence_cs));

        uint32_t* c = arena->dcb_compute;
        const uint32_t start_xyz[3] = {0u, 0u, 0u};
        c = emit_set_sh_reg_compute(c, kShComputeStartX, start_xyz, 3u);

        const uint32_t num_threads[3] = {32u, 1u, 1u};
        c = emit_set_sh_reg_compute(c, kShComputeNumThreadX, num_threads, 3u);

        const uint32_t pgm_regs[2] = {
            static_cast<uint32_t>(shader_addr >> 8),
            static_cast<uint32_t>(shader_addr >> 40),
        };
        c = emit_set_sh_reg_compute(c, kShComputePgmLo, pgm_regs, 2u);

        const uint32_t rsrc12[2] = {kProbeFillRsrc1, kProbeFillRsrc2};
        c = emit_set_sh_reg_compute(c, kShComputePgmRsrc1, rsrc12, 2u);

        // RESOURCE_LIMITS=0, DESTINATION_EN_SE0=0xFFFFFFFF, SE1=0xFFFFFFFF, TMPRING_SIZE=0, SE2=0xFFFFFFFF, SE3=0xFFFFFFFF
        const uint32_t res_and_se[6] = {0u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu};
        c = emit_set_sh_reg_compute(c, kShComputeResourceLimits, res_and_se, 6u);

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

        // CS_PARTIAL_FLUSH + 8-DWORD IT_RELEASE_MEM EOP64 with GL2 WB+INV.
        *c++ = pm4_type3(kPm4EventWrite, 2u, 0u);
        *c++ = 0x07u | (4u << 8);
        c = emit_release_mem_eop64(c, fence_cs_addr, kFenceCsMagic);

        c = pad_dcb_8dw(arena->dcb_compute, c);
        const uint32_t cs_dwords = static_cast<uint32_t>(c - arena->dcb_compute);
        gpu_flush_range(arena->dcb_compute, static_cast<size_t>(cs_dwords) * 4u);

        const uint64_t t0 = monotonic_time_us();
        AgcDcbSubmitDesc cs_desc{};
        cs_desc.command_address = reinterpret_cast<uint64_t>(arena->dcb_compute);
        cs_desc.dword_count = cs_dwords;
        cs_desc.flags = 0u;
        out_report.cs_submit_rc = submit_dcb(&cs_desc);
        if (out_report.cs_submit_rc == 0) {
            (void)suspend_pt();
        }
        if (out_report.cs_submit_rc == 0 && wait_fence_u64(&arena->fence_cs, kFenceCsMagic, 50u)) {
            out_report.cs_elapsed_us = monotonic_time_us() - t0;
            gpu_flush_range(arena->cs_out, 64u * sizeof(uint32_t));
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
            gpu_flush_range(arena->cs_out, 64u * sizeof(uint32_t));
            out_report.cs_sample0 = arena->cs_out[0];
            out_report.cs_sample63 = arena->cs_out[63];
        }
        char msg[240];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: RDNA2 gfx1013 CS64 (%udw) rc=0x%08x fence=0x%016llx verified=%d us=%llu out[0]=0x%08x out[63]=0x%08x",
                      cs_dwords,
                      static_cast<uint32_t>(out_report.cs_submit_rc),
                      static_cast<unsigned long long>(arena->fence_cs),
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
