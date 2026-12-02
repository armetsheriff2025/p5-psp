#pragma once

#include <cstdint>

namespace p5psp::platform {

struct Ps5GpuProbeReport {
    bool agc_driver_linked = false;
    bool agc_sdma_verified = false;
    bool agc_cp_fence_verified = false;
    bool agc_compute_verified = false;

    uint32_t set_flip_dwords = 0u;
    uint32_t wait_render_dwords = 0u;
    int32_t sdma_rc = 0;
    int32_t cp_submit_rc = 0;
    int32_t cs_submit_rc = 0;
    uint32_t cs_sample0 = 0u;
    uint32_t cs_sample63 = 0u;
    uint64_t cs_elapsed_us = 0u;

    char summary[192]{};
};

/// Isolated, crash-safe PS5 FW 13.60 RDNA2 (gfx1013) AGC hardware capability probe (M5.1c).
/// Directly exercises libSceAgcDriver via DT_NEEDED: packet size queries, hardware SDMA copy,
/// PM4 Command Processor WRITE_DATA fence, and a live 64-thread gfx1013 Wave32 compute shader.
void run_ps5_gpu_probe(Ps5GpuProbeReport& out_report) noexcept;

}  // namespace p5psp::platform
