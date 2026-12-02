#pragma once

#include <cstdint>

namespace p5psp::platform {

struct Ps5GpuProbeReport {
    bool gl_module_loaded = false;
    bool egl_initialized = false;
    bool gl_shader_compiled = false;
    bool gl_triangle_verified = false;
    uint32_t gl_sample_pixel = 0u;
    int32_t gl_load_rc = 0;
    int32_t egl_error = 0;

    bool agc_driver_loaded = false;
    bool agc_core_loaded = false;
    int32_t agc_driver_rc = 0;
    int32_t agc_core_rc = 0;
    uint64_t agc_gpu_ref_clk = 0u;

    bool gnm_loaded = false;
    bool gnm_submits_allowed = false;
    int32_t gnm_load_rc = 0;

    char gl_renderer[96]{};
    char summary[192]{};
};

/// Isolated, crash-safe PS5 FW 13.60 GPU capability probe (M5.1).
/// Uses dynamic sceKernelLoadStartModule + sceKernelDlsym so startup can never fail on sandbox restrictions.
/// Logs detailed diagnostics to klog and populates out_report.
void run_ps5_gpu_probe(Ps5GpuProbeReport& out_report) noexcept;

}  // namespace p5psp::platform
