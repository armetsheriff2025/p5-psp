#include "platform/ps5/ps5_gpu_probe.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>

#include "platform/pal.hpp"

#ifdef P5PSP_PLATFORM_PS5
extern "C" {
int32_t sceKernelLoadStartModule(const char* path,
                                 size_t args,
                                 const void* argp,
                                 uint32_t flags,
                                 const void* opts,
                                 int32_t* res);
int32_t sceKernelDlsym(int32_t handle, const char* symbol, void** addrp);
}
#endif

namespace p5psp::platform {

namespace {

#ifdef P5PSP_PLATFORM_PS5
[[nodiscard]] bool contains_ci(const char* hay, const char* needle) noexcept {
    if (!hay || !needle || !needle[0]) return false;
    const size_t nlen = std::strlen(needle);
    for (size_t i = 0u; hay[i] != '\0'; ++i) {
        size_t j = 0u;
        while (j < nlen && hay[i + j] != '\0') {
            const int a = std::tolower(static_cast<unsigned char>(hay[i + j]));
            const int b = std::tolower(static_cast<unsigned char>(needle[j]));
            if (a != b) break;
            ++j;
        }
        if (j == nlen) return true;
    }
    return false;
}

void log_available_gpu_sprx(const char* dir) noexcept {
    static FileEntry entries[128]{};
    const size_t n = list_directory(dir, entries, 128u);
    char msg[256];
    std::snprintf(msg, sizeof(msg), "GPU Probe: scan %s -> %zu entries", dir, n);
    log_info(msg);
    for (size_t i = 0u; i < n; ++i) {
        const char* nm = entries[i].name;
        if (contains_ci(nm, "gl") || contains_ci(nm, "piglet") || contains_ci(nm, "shacc") ||
            contains_ci(nm, "agc") || contains_ci(nm, "gnm") || contains_ci(nm, "vulkan") ||
            contains_ci(nm, "gpu")) {
            std::snprintf(msg, sizeof(msg), "GPU Probe: found %s/%s", dir, nm);
            log_info(msg);
        }
    }
}

int32_t try_load_module_list(const char* const* paths, size_t count, const char** out_path) noexcept {
    int32_t last_rc = -1;
    for (size_t i = 0u; i < count; ++i) {
        int32_t mod_res = 0;
        const int32_t h = sceKernelLoadStartModule(paths[i], 0u, nullptr, 0u, nullptr, &mod_res);
        char msg[224];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: LoadStartModule(%s) -> rc=0x%08x res=0x%08x",
                      paths[i],
                      static_cast<uint32_t>(h),
                      static_cast<uint32_t>(mod_res));
        log_info(msg);
        if (h >= 0) {
            if (out_path) *out_path = paths[i];
            return h;
        }
        last_rc = h;
    }
    return last_rc;
}

template <typename Fn>
bool resolve_sym(int32_t handle, const char* name, Fn& out_fn) noexcept {
    void* addr = nullptr;
    const int32_t rc = sceKernelDlsym(handle, name, &addr);
    if (rc == 0 && addr != nullptr) {
        std::memcpy(&out_fn, &addr, sizeof(out_fn));
        return true;
    }
    out_fn = nullptr;
    return false;
}

void probe_gles_path(Ps5GpuProbeReport& rep) noexcept {
    const char* gl_paths[] = {
        "/system/common/lib/libSceGLSlimVSH.sprx",
        "/system/priv/lib/libSceGLSlimVSH.sprx",
        "/system/common/lib/libScePigletv2VSH.sprx",
        "/system/priv/lib/libScePigletv2VSH.sprx",
        "/system_ex/common_ex/lib/libSceGLSlimVSH.sprx",
        "/system_ex/common_ex/lib/libScePigletv2VSH.sprx",
    };
    const char* loaded_path = nullptr;
    const int32_t h = try_load_module_list(gl_paths, sizeof(gl_paths) / sizeof(gl_paths[0]), &loaded_path);
    rep.gl_load_rc = h;
    if (h < 0) {
        return;
    }
    rep.gl_module_loaded = true;

    // Also try loading Sony's VSH shader compiler SPRX if present.
    const char* shacc_paths[] = {
        "/system/common/lib/libSceShaccVSH.sprx",
        "/system/priv/lib/libSceShaccVSH.sprx",
        "/system_ex/common_ex/lib/libSceShaccVSH.sprx",
    };
    (void)try_load_module_list(shacc_paths, sizeof(shacc_paths) / sizeof(shacc_paths[0]), nullptr);

    using EglDisplay = void*;
    using EglConfig = void*;
    using EglContext = void*;
    using EglSurface = void*;

    EglDisplay (*p_eglGetDisplay)(intptr_t) = nullptr;
    int32_t (*p_eglInitialize)(EglDisplay, int32_t*, int32_t*) = nullptr;
    int32_t (*p_eglGetError)(void) = nullptr;
    int32_t (*p_eglBindAPI)(uint32_t) = nullptr;
    int32_t (*p_eglChooseConfig)(EglDisplay, const int32_t*, EglConfig*, int32_t, int32_t*) = nullptr;
    EglContext (*p_eglCreateContext)(EglDisplay, EglConfig, EglContext, const int32_t*) = nullptr;
    EglSurface (*p_eglCreatePbufferSurface)(EglDisplay, EglConfig, const int32_t*) = nullptr;
    int32_t (*p_eglMakeCurrent)(EglDisplay, EglSurface, EglSurface, EglContext) = nullptr;
    const char* (*p_glGetString)(uint32_t) = nullptr;
    uint32_t (*p_glCreateShader)(uint32_t) = nullptr;
    void (*p_glShaderSource)(uint32_t, int32_t, const char* const*, const int32_t*) = nullptr;
    void (*p_glCompileShader)(uint32_t) = nullptr;
    void (*p_glGetShaderiv)(uint32_t, uint32_t, int32_t*) = nullptr;
    uint32_t (*p_glCreateProgram)(void) = nullptr;
    void (*p_glAttachShader)(uint32_t, uint32_t) = nullptr;
    void (*p_glLinkProgram)(uint32_t) = nullptr;
    void (*p_glGetProgramiv)(uint32_t, uint32_t, int32_t*) = nullptr;
    void (*p_glUseProgram)(uint32_t) = nullptr;
    void (*p_glViewport)(int32_t, int32_t, int32_t, int32_t) = nullptr;
    void (*p_glClearColor)(float, float, float, float) = nullptr;
    void (*p_glClear)(uint32_t) = nullptr;
    void (*p_glVertexAttribPointer)(uint32_t, int32_t, uint32_t, uint8_t, int32_t, const void*) = nullptr;
    void (*p_glEnableVertexAttribArray)(uint32_t) = nullptr;
    void (*p_glDrawArrays)(uint32_t, int32_t, int32_t) = nullptr;
    void (*p_glReadPixels)(int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, void*) = nullptr;

    const bool has_egl = resolve_sym(h, "eglGetDisplay", p_eglGetDisplay) &&
                         resolve_sym(h, "eglInitialize", p_eglInitialize) &&
                         resolve_sym(h, "eglGetError", p_eglGetError) &&
                         resolve_sym(h, "eglChooseConfig", p_eglChooseConfig) &&
                         resolve_sym(h, "eglCreateContext", p_eglCreateContext) &&
                         resolve_sym(h, "eglCreatePbufferSurface", p_eglCreatePbufferSurface) &&
                         resolve_sym(h, "eglMakeCurrent", p_eglMakeCurrent);
    (void)resolve_sym(h, "eglBindAPI", p_eglBindAPI);
    (void)resolve_sym(h, "glGetString", p_glGetString);

    if (!has_egl) {
        log_info("GPU Probe: GL module loaded but EGL symbols missing");
        return;
    }

    EglDisplay dpy = p_eglGetDisplay(0);
    int32_t maj = 0, min = 0;
    if (!dpy || !p_eglInitialize(dpy, &maj, &min)) {
        rep.egl_error = p_eglGetError();
        char msg[160];
        std::snprintf(msg, sizeof(msg), "GPU Probe: eglInitialize failed err=0x%04x", rep.egl_error);
        log_info(msg);
        return;
    }
    rep.egl_initialized = true;
    {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "GPU Probe: EGL %d.%d initialized (%s)!", maj, min, loaded_path ? loaded_path : "?");
        log_info(msg);
    }

    if (p_eglBindAPI) {
        (void)p_eglBindAPI(0x30A0u);  // EGL_OPENGL_ES_API
    }
    const int32_t cfg_attrs[] = {
        0x3033, 0x0001,  // EGL_SURFACE_TYPE, EGL_PBUFFER_BIT
        0x3040, 0x0004,  // EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT
        0x3024, 8,       // EGL_RED_SIZE
        0x3023, 8,       // EGL_GREEN_SIZE
        0x3022, 8,       // EGL_BLUE_SIZE
        0x3021, 8,       // EGL_ALPHA_SIZE
        0x3038           // EGL_NONE
    };
    EglConfig cfg = nullptr;
    int32_t num_cfg = 0;
    if (!p_eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &num_cfg) || num_cfg == 0) {
        rep.egl_error = p_eglGetError();
        char msg[128];
        std::snprintf(msg, sizeof(msg), "GPU Probe: eglChooseConfig failed err=0x%04x", rep.egl_error);
        log_info(msg);
        return;
    }

    const int32_t pbuf_attrs[] = {0x3057, 64, 0x3056, 64, 0x3038};  // WIDTH=64, HEIGHT=64
    EglSurface surf = p_eglCreatePbufferSurface(dpy, cfg, pbuf_attrs);
    const int32_t ctx_attrs[] = {0x3098, 2, 0x3038};  // EGL_CONTEXT_CLIENT_VERSION=2
    EglContext ctx = p_eglCreateContext(dpy, cfg, nullptr, ctx_attrs);
    if (!surf || !ctx || !p_eglMakeCurrent(dpy, surf, surf, ctx)) {
        rep.egl_error = p_eglGetError();
        char msg[128];
        std::snprintf(msg, sizeof(msg), "GPU Probe: EGL pbuffer/ctx failed err=0x%04x", rep.egl_error);
        log_info(msg);
        return;
    }

    if (p_glGetString) {
        const char* vend = p_glGetString(0x1F00u);
        const char* rend = p_glGetString(0x1F01u);
        const char* ver = p_glGetString(0x1F02u);
        std::snprintf(rep.gl_renderer, sizeof(rep.gl_renderer), "%s", rend ? rend : "GLES2");
        char msg[256];
        std::snprintf(msg, sizeof(msg), "GPU Probe: GL_VENDOR=%s GL_RENDERER=%s GL_VERSION=%s",
                      vend ? vend : "?", rend ? rend : "?", ver ? ver : "?");
        log_info(msg);
    }

    const bool has_gl = resolve_sym(h, "glCreateShader", p_glCreateShader) &&
                        resolve_sym(h, "glShaderSource", p_glShaderSource) &&
                        resolve_sym(h, "glCompileShader", p_glCompileShader) &&
                        resolve_sym(h, "glGetShaderiv", p_glGetShaderiv) &&
                        resolve_sym(h, "glCreateProgram", p_glCreateProgram) &&
                        resolve_sym(h, "glAttachShader", p_glAttachShader) &&
                        resolve_sym(h, "glLinkProgram", p_glLinkProgram) &&
                        resolve_sym(h, "glGetProgramiv", p_glGetProgramiv) &&
                        resolve_sym(h, "glUseProgram", p_glUseProgram) &&
                        resolve_sym(h, "glViewport", p_glViewport) &&
                        resolve_sym(h, "glClearColor", p_glClearColor) &&
                        resolve_sym(h, "glClear", p_glClear) &&
                        resolve_sym(h, "glVertexAttribPointer", p_glVertexAttribPointer) &&
                        resolve_sym(h, "glEnableVertexAttribArray", p_glEnableVertexAttribArray) &&
                        resolve_sym(h, "glDrawArrays", p_glDrawArrays) &&
                        resolve_sym(h, "glReadPixels", p_glReadPixels);
    if (!has_gl) {
        log_info("GPU Probe: GL shader/draw symbols incomplete");
        return;
    }

    const char* vs_src = "attribute vec2 p; void main(){ gl_Position = vec4(p, 0.0, 1.0); }";
    const char* fs_src = "precision mediump float; void main(){ gl_FragColor = vec4(0.0, 1.0, 0.25, 1.0); }";
    const uint32_t vs = p_glCreateShader(0x8B31u);
    const uint32_t fs = p_glCreateShader(0x8B30u);
    p_glShaderSource(vs, 1, &vs_src, nullptr);
    p_glCompileShader(vs);
    p_glShaderSource(fs, 1, &fs_src, nullptr);
    p_glCompileShader(fs);
    int32_t vs_ok = 0, fs_ok = 0;
    p_glGetShaderiv(vs, 0x8B81u, &vs_ok);
    p_glGetShaderiv(fs, 0x8B81u, &fs_ok);
    rep.gl_shader_compiled = (vs_ok != 0 && fs_ok != 0);
    if (!rep.gl_shader_compiled) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "GPU Probe: glCompileShader failed (vs=%d fs=%d)", vs_ok, fs_ok);
        log_info(msg);
        return;
    }

    const uint32_t prog = p_glCreateProgram();
    p_glAttachShader(prog, vs);
    p_glAttachShader(prog, fs);
    p_glLinkProgram(prog);
    int32_t link_ok = 0;
    p_glGetProgramiv(prog, 0x8B82u, &link_ok);
    if (!link_ok) {
        log_info("GPU Probe: glLinkProgram failed");
        return;
    }

    p_glViewport(0, 0, 64, 64);
    p_glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    p_glClear(0x00004000u);
    p_glUseProgram(prog);
    static const float kTri[6] = {-1.0f, -1.0f, 1.0f, -1.0f, 0.0f, 1.0f};
    p_glVertexAttribPointer(0u, 2, 0x1406u, 0u, 0, kTri);
    p_glEnableVertexAttribArray(0u);
    p_glDrawArrays(0x0004u, 0, 3);

    uint32_t px = 0u;
    p_glReadPixels(32, 32, 1, 1, 0x1908u, 0x1401u, &px);
    rep.gl_sample_pixel = px;
    const uint32_t g = (px >> 8) & 0xFFu;
    rep.gl_triangle_verified = (g >= 240u);
    {
        char msg[160];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: GLES2 triangle render -> pixel=0x%08x verified=%d!",
                      px,
                      rep.gl_triangle_verified ? 1 : 0);
        log_info(msg);
    }
}

void probe_agc_and_gnm_paths(Ps5GpuProbeReport& rep) noexcept {
    const char* agc_drv_paths[] = {
        "/system/common/lib/libSceAgcDriver.sprx",
        "/system/priv/lib/libSceAgcDriver.sprx",
    };
    const int32_t h_drv = try_load_module_list(agc_drv_paths, 2u, nullptr);
    rep.agc_driver_rc = h_drv;
    if (h_drv >= 0) {
        rep.agc_driver_loaded = true;
        uint64_t (*p_get_clks)(void) = nullptr;
        void* p_submit_cb = nullptr;
        void* p_submit_dcb = nullptr;
        (void)resolve_sym(h_drv, "sceAgcDriverGetGpuRefClks", p_get_clks);
        (void)resolve_sym(h_drv, "sceAgcDriverSubmitCommandBuffer", p_submit_cb);
        (void)resolve_sym(h_drv, "sceAgcDriverSubmitDcb", p_submit_dcb);
        if (p_get_clks) {
            rep.agc_gpu_ref_clk = p_get_clks();
        }
        char msg[192];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: AgcDriver OK! submitCB=%d submitDCB=%d refClk=%llu",
                      p_submit_cb != nullptr ? 1 : 0,
                      p_submit_dcb != nullptr ? 1 : 0,
                      static_cast<unsigned long long>(rep.agc_gpu_ref_clk));
        log_info(msg);
    }

    const char* agc_paths[] = {
        "/system/common/lib/libSceAgc.sprx",
        "/system/priv/lib/libSceAgc.sprx",
    };
    const int32_t h_agc = try_load_module_list(agc_paths, 2u, nullptr);
    rep.agc_core_rc = h_agc;
    if (h_agc >= 0) {
        rep.agc_core_loaded = true;
        void* p_create_sh = nullptr;
        void* p_draw_auto = nullptr;
        (void)resolve_sym(h_agc, "sceAgcCreateShader", p_create_sh);
        (void)resolve_sym(h_agc, "sceAgcDcbDrawIndexAuto", p_draw_auto);
        char msg[160];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: libSceAgc OK! createShader=%d drawAuto=%d",
                      p_create_sh != nullptr ? 1 : 0,
                      p_draw_auto != nullptr ? 1 : 0);
        log_info(msg);
    }

    const char* gnm_paths[] = {
        "/system/common/lib/libSceGnmDriver.sprx",
        "/system/priv/lib/libSceGnmDriver.sprx",
    };
    const int32_t h_gnm = try_load_module_list(gnm_paths, 2u, nullptr);
    rep.gnm_load_rc = h_gnm;
    if (h_gnm >= 0) {
        rep.gnm_loaded = true;
        int32_t (*p_allowed)(void) = nullptr;
        if (resolve_sym(h_gnm, "sceGnmAreSubmitsAllowed", p_allowed) && p_allowed) {
            rep.gnm_submits_allowed = (p_allowed() != 0);
        }
        char msg[160];
        std::snprintf(msg,
                      sizeof(msg),
                      "GPU Probe: GnmDriver OK! submitsAllowed=%d",
                      rep.gnm_submits_allowed ? 1 : 0);
        log_info(msg);
    }
}
#endif

}  // namespace

void run_ps5_gpu_probe(Ps5GpuProbeReport& out_report) noexcept {
    out_report = Ps5GpuProbeReport{};
#ifdef P5PSP_PLATFORM_PS5
    log_info("GPU Probe (M5.1): starting isolated PS5 FW 13.60 RDNA2 capability probe...");
    log_available_gpu_sprx("/system/common/lib");
    log_available_gpu_sprx("/system/priv/lib");
    probe_gles_path(out_report);
    probe_agc_and_gnm_paths(out_report);

    std::snprintf(out_report.summary,
                  sizeof(out_report.summary),
                  "GLES:%s(sh=%d,tri=%d)  AGC_DRV:%s  AGC:%s  GNM:%s(ok=%d)",
                  out_report.egl_initialized ? "OK" : (out_report.gl_module_loaded ? "MOD" : "NO"),
                  out_report.gl_shader_compiled ? 1 : 0,
                  out_report.gl_triangle_verified ? 1 : 0,
                  out_report.agc_driver_loaded ? "OK" : "NO",
                  out_report.agc_core_loaded ? "OK" : "NO",
                  out_report.gnm_loaded ? "OK" : "NO",
                  out_report.gnm_submits_allowed ? 1 : 0);
    char full_log[240];
    std::snprintf(full_log, sizeof(full_log), "GPU Probe Summary: %s", out_report.summary);
    log_info(full_log);
#else
    std::snprintf(out_report.summary, sizeof(out_report.summary), "HOST (PS5 GPU probe inactive)");
#endif
}

}  // namespace p5psp::platform
