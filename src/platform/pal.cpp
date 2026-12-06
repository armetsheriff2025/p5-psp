#include "platform/pal.hpp"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef P5PSP_PLATFORM_PS5
extern "C" {
int32_t sceKernelDebugOutText(int channel, const char* text);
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

int32_t sceKernelOpen(const char* path, int flags, int mode);
int64_t sceKernelRead(int fd, void* buf, size_t nbytes);
int64_t sceKernelWrite(int fd, const void* buf, size_t nbytes);
int64_t sceKernelLseek(int fd, int64_t offset, int whence);
int32_t sceKernelClose(int fd);
int32_t sceKernelFsync(int fd);
int32_t sceKernelGetdents(int fd, char* buf, int nbytes);
int32_t sceKernelMkdir(const char* path, int mode);
int32_t sceKernelRmdir(const char* path);
int32_t sceKernelUnlink(const char* path);
int32_t sceKernelRename(const char* from, const char* to);

struct Ps5PadTouch {
    uint16_t x;
    uint16_t y;
    uint8_t finger;
    uint8_t pad[3];
};

struct Ps5PadTouchData {
    uint8_t fingers;
    uint8_t pad1[3];
    uint32_t pad2;
    Ps5PadTouch touch[2];
};

struct Ps5PadData {
    uint32_t buttons;
    struct {
        uint8_t x;
        uint8_t y;
    } leftStick;
    struct {
        uint8_t x;
        uint8_t y;
    } rightStick;
    struct {
        uint8_t l2;
        uint8_t r2;
    } analogButtons;
    uint16_t padding;
    struct {
        float x;
        float y;
        float z;
        float w;
    } quat;
    struct {
        float x;
        float y;
        float z;
    } vel;
    struct {
        float x;
        float y;
        float z;
    } accel;
    Ps5PadTouchData touch;
    uint8_t connected;
    uint64_t timestamp;
    uint8_t ext[16];
    uint8_t count;
    uint8_t unknown[15];
};

int32_t sceUserServiceInitialize(void* params);
int32_t sceUserServiceGetInitialUser(int32_t* user_id);
int32_t sceUserServiceGetLoginUserIdList(int32_t user_ids[4]);

struct Ps5PadVibrationParam {
    uint8_t largeMotor;
    uint8_t smallMotor;
};

struct Ps5PadLightBarParam {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t reserved;
};

int32_t scePadInit(void);
int32_t scePadOpen(int32_t user_id, int32_t type, int32_t index, void* param);
int32_t scePadGetHandle(int32_t user_id, int32_t type, int32_t index);
int32_t scePadReadState(int32_t handle, Ps5PadData* data);
int32_t scePadSetVibration(int32_t handle, const Ps5PadVibrationParam* param);
int32_t scePadSetLightBar(int32_t handle, const Ps5PadLightBarParam* param);
int32_t scePadResetLightBar(int32_t handle);
int32_t scePadClose(int32_t handle);

int32_t sceAudioOutInit(void);
int32_t sceAudioOutOpen(int32_t user_id,
                        int32_t type,
                        int32_t index,
                        uint32_t len,
                        uint32_t freq,
                        uint32_t param);
int32_t sceAudioOutSetVolume(int32_t handle, int32_t flag, int32_t* vol);
int32_t sceAudioOutOutput(int32_t handle, const void* ptr);
int32_t sceAudioOutClose(int32_t handle);

int32_t scePthreadCreate(void** thread,
                         const void* attr,
                         void* (*entry)(void*),
                         void* arg,
                         const char* name);
int32_t scePthreadJoin(void* thread, void** ret);
int32_t scePthreadMutexInit(void** mutex, const void* attr, const char* name);
int32_t scePthreadMutexDestroy(void** mutex);
int32_t scePthreadMutexLock(void** mutex);
int32_t scePthreadMutexUnlock(void** mutex);
int32_t scePthreadCondInit(void** cond, const void* attr, const char* name);
int32_t scePthreadCondDestroy(void** cond);
int32_t scePthreadCondWait(void** cond, void** mutex);
int32_t scePthreadCondBroadcast(void** cond);
int32_t sceKernelUsleep(uint32_t microseconds);

uint64_t sceKernelGetProcessTime(void);
int32_t sceKernelJitCreateSharedMemory(int32_t flags,
                                       size_t size,
                                       int32_t max_protection,
                                       int32_t* executable_handle);
}
#else
#include <chrono>
#include <condition_variable>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#endif

namespace p5psp::platform {

namespace {

[[nodiscard]] char ascii_lower(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c + ('a' - 'A'));
    }
    return c;
}

[[nodiscard]] bool ends_with_icase(const char* str, const char* suffix) noexcept {
    if (!str || !suffix) {
        return false;
    }
    const size_t slen = std::strlen(str);
    const size_t tlen = std::strlen(suffix);
    if (slen < tlen) {
        return false;
    }
    const char* tail = str + (slen - tlen);
    for (size_t i = 0; i < tlen; ++i) {
        if (ascii_lower(tail[i]) != ascii_lower(suffix[i])) {
            return false;
        }
    }
    return true;
}

void copy_cstr(char* dst, size_t dst_cap, const char* src) noexcept {
    if (!dst || dst_cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    while (i + 1u < dst_cap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

void join_path(char* dst, size_t dst_cap, const char* dir, const char* name) noexcept {
    if (!dst || dst_cap == 0) {
        return;
    }
    const size_t dir_len = dir ? std::strlen(dir) : 0u;
    const bool need_slash = dir_len > 0u && dir[dir_len - 1u] != '/';
    const int written = need_slash
                            ? std::snprintf(dst, dst_cap, "%s/%s", dir, name ? name : "")
                            : std::snprintf(dst, dst_cap, "%s%s", dir ? dir : "", name ? name : "");
    if (written < 0) {
        dst[0] = '\0';
    }
}

#ifdef P5PSP_PLATFORM_PS5
static_assert(sizeof(Ps5PadData) == 0x78u, "Ps5PadData ABI size mismatch");

constexpr uintptr_t kGpuWindowLow = static_cast<uintptr_t>(0x200000000ULL);
constexpr uintptr_t kGpuWindowHigh = static_cast<uintptr_t>(0x300000000ULL);
constexpr uintptr_t kViewAreaStart = static_cast<uintptr_t>(0x400000000ULL);
constexpr uintptr_t kViewAreaStep = static_cast<uintptr_t>(0x100000000ULL);
constexpr uintptr_t kViewAreaEnd = static_cast<uintptr_t>(0x10000000000ULL);
constexpr size_t kDirectAlign = 0x10000u;  // 64 KiB direct memory unit
constexpr int kMemTypeCpu = 12;            // PS5_KERNEL_DIRECT_TYPE_CPU
constexpr int kMemTypeOnion = 0;           // Fallback WB Onion
constexpr int kProtCpuRw = 0x03;           // CPU Read | CPU Write

constexpr int kKernelOrdOnly = 0x0000;
constexpr int kKernelOwrOnly = 0x0001;
constexpr int kKernelOrdWr = 0x0002;
constexpr int kKernelOappend = 0x0008;
constexpr int kKernelOcreat = 0x0200;
constexpr int kKernelOtrunc = 0x0400;
constexpr int kKernelOdirectory = 0x00020000;
constexpr int kSeekEnd = 2;
constexpr int kSeekSet = 0;

constexpr uint32_t kUserServiceAlreadyInitialized = 0x80960003u;
constexpr uint32_t kPadAlreadyOpened = 0x80920004u;
constexpr int32_t kPadPortStandard = 0;

constexpr uint32_t kAudioOutAlreadyInit = 0x80260004u;
constexpr int32_t kAudioUserSystem = 0xFF;
constexpr int32_t kAudioPortMain = 0;
constexpr uint32_t kAudioFormatS16Stereo = 1u;
constexpr int32_t kAudioVolFlagStereo = 0x03;
constexpr int32_t kAudioVol0dB = 0x8000;

struct FreeBsdDirent {
    uint32_t d_fileno;
    uint16_t d_reclen;
    uint8_t d_type;
    uint8_t d_namlen;
    char d_name[256];
};
static_assert(offsetof(FreeBsdDirent, d_name) == 8u, "FreeBsdDirent layout mismatch");

constexpr uint8_t kDtUnknown = 0u;
constexpr uint8_t kDtDir = 4u;
constexpr uint8_t kDtLnk = 10u;

// PS5 UFS2/PFS/exFAT mounts can have 16 KiB - 64 KiB block sizes; sceKernelGetdents
// returns EINVAL if nbytes < st_blksize, so keep a 64 KiB BSS buffer.
alignas(16) char g_getdents_buf[65536];

bool g_pad_subsystem_ready = false;
int32_t g_pad_user_id = -1;
int32_t g_pad_handle = -1;
bool g_pad_vib_valid = false;
uint8_t g_pad_vib_small = 0u;
uint8_t g_pad_vib_large = 0u;
bool g_pad_light_valid = false;
uint8_t g_pad_light_r = 0u;
uint8_t g_pad_light_g = 0u;
uint8_t g_pad_light_b = 0u;

[[nodiscard]] constexpr size_t round_up_align(size_t value, size_t align) noexcept {
    return ((value + align - 1u) / align) * align;
}

[[nodiscard]] constexpr bool outside_gpu_window(uintptr_t base, size_t bytes) noexcept {
    return base >= kGpuWindowHigh || (base <= kGpuWindowLow && (kGpuWindowLow - base) >= bytes);
}

bool try_open_pad_handle() noexcept {
    if (g_pad_handle >= 0) {
        return true;
    }

    int32_t users[4] = {-1, -1, -1, -1};
    int32_t candidate = -1;
    if (sceUserServiceGetLoginUserIdList(users) == 0) {
        for (int i = 0; i < 4; ++i) {
            if (users[i] != -1) {
                candidate = users[i];
                break;
            }
        }
    }
    if (candidate == -1) {
        (void)sceUserServiceGetInitialUser(&candidate);
    }
    if (candidate == -1) {
        return false;
    }

    g_pad_user_id = candidate;
    const int32_t rc = scePadOpen(g_pad_user_id, kPadPortStandard, 0, nullptr);
    if (rc >= 0) {
        g_pad_handle = rc;
        return true;
    }
    if (static_cast<uint32_t>(rc) == kPadAlreadyOpened) {
        const int32_t existing = scePadGetHandle(g_pad_user_id, kPadPortStandard, 0);
        if (existing >= 0) {
            g_pad_handle = existing;
            return true;
        }
    }
    return false;
}
#endif

constexpr uint32_t kAudioRingCapacity = 16384u;     // Power of 2: ~341 ms @ 48 kHz
constexpr uint32_t kAudioRingMask = kAudioRingCapacity - 1u;
#ifdef P5PSP_PLATFORM_PS5
constexpr uint32_t kAudioMaxLatencyFrames = 4096u;  // Cap queued latency at ~85 ms
#endif

alignas(16) int16_t g_audio_ring[kAudioRingCapacity * 2u]{};
std::atomic<uint32_t> g_audio_read{0u};
std::atomic<uint32_t> g_audio_write{0u};
std::atomic<bool> g_audio_clear_req{false};
std::atomic<uint64_t> g_audio_submitted{0u};
bool g_audio_ready = false;

#ifdef P5PSP_PLATFORM_PS5
alignas(16) int16_t g_audio_grains[2][kAudioGrainFrames * 2u]{};
std::atomic<bool> g_audio_running{false};
int32_t g_audio_handle = -1;
void* g_audio_thread = nullptr;

void* ps5_audio_thread_entry(void*) noexcept {
    uint32_t buf_idx = 0u;
    while (g_audio_running.load(std::memory_order_acquire)) {
        if (g_audio_clear_req.exchange(false, std::memory_order_acquire)) {
            const uint32_t w = g_audio_write.load(std::memory_order_acquire);
            g_audio_read.store(w, std::memory_order_release);
        }

        int16_t* dst = g_audio_grains[buf_idx];
        const uint32_t r = g_audio_read.load(std::memory_order_relaxed);
        const uint32_t w = g_audio_write.load(std::memory_order_acquire);
        const uint32_t avail = w - r;
        const uint32_t take = avail < kAudioGrainFrames ? avail : kAudioGrainFrames;

        for (uint32_t i = 0u; i < take; ++i) {
            const uint32_t idx = ((r + i) & kAudioRingMask) * 2u;
            dst[i * 2u + 0u] = g_audio_ring[idx + 0u];
            dst[i * 2u + 1u] = g_audio_ring[idx + 1u];
        }
        if (take > 0u) {
            g_audio_read.store(r + take, std::memory_order_release);
        }
        if (take < kAudioGrainFrames) {
            std::memset(dst + take * 2u, 0, (kAudioGrainFrames - take) * 2u * sizeof(int16_t));
        }

        (void)sceAudioOutOutput(g_audio_handle, dst);
        buf_idx ^= 1u;
    }

    // Drain any in-flight hardware buffer before closing.
    (void)sceAudioOutOutput(g_audio_handle, nullptr);
    return nullptr;
}
#endif

}  // namespace

PlatformCapabilities query_capabilities() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    return PlatformCapabilities{
        .name = "PS5-Prospero-13.60",
        .page_size_bytes = 16384u,  // PS5 uses 16 KiB virtual memory pages (0x4000).
        .supports_direct_rwx_jit = true,
        .default_memstick_dir = "/app0/memstick/PSP/GAME",
        .default_usb_dir = "/mnt/usb0/PSP/GAME",
    };
#else
    return PlatformCapabilities{
        .name = "Host-Portable",
        .page_size_bytes = 4096u,
        .supports_direct_rwx_jit = true,
        .default_memstick_dir = "./memstick/PSP/GAME",
        .default_usb_dir = "./roms",
    };
#endif
}

GuestMemoryBlock allocate_guest_memory(size_t bytes) noexcept {
    GuestMemoryBlock block{};
    if (bytes == 0) {
        return block;
    }

#ifdef P5PSP_PLATFORM_PS5
    const size_t rounded = round_up_align(bytes, kDirectAlign);
    const int64_t dmem_total = sceKernelGetDirectMemorySize();
    if (dmem_total <= 0) {
        return block;
    }

    int64_t phys_start = -1;
    int32_t rc = sceKernelAllocateDirectMemory(0, dmem_total, rounded, kDirectAlign, kMemTypeCpu, &phys_start);
    if (rc != 0) {
        rc = sceKernelAllocateDirectMemory(0, dmem_total, rounded, kDirectAlign, kMemTypeOnion, &phys_start);
    }
    if (rc != 0) {
        return block;
    }

    // Place guest memory above 0x400000000 so it never collides with RADV's 0x200000000..0x300000000 GPU window.
    void* mapped = nullptr;
    for (uintptr_t hint = kViewAreaStart; hint < kViewAreaEnd; hint += kViewAreaStep) {
        if (!outside_gpu_window(hint, rounded)) {
            continue;
        }
        void* candidate = reinterpret_cast<void*>(hint);
        // Map CPU_RW | GPU_RW (0x33) so PS5 RDNA2 (gfx1013) compute kernels can read PSP textures,
        // prim lists, and render targets zero-copy in unified GDDR6; fall back to CPU_RW (0x03).
        if (sceKernelMapDirectMemory(&candidate, rounded, 0x33, 0, phys_start, kDirectAlign) == 0 ||
            sceKernelMapDirectMemory(&candidate, rounded, kProtCpuRw, 0, phys_start, kDirectAlign) == 0) {
            if (outside_gpu_window(reinterpret_cast<uintptr_t>(candidate), rounded)) {
                mapped = candidate;
                break;
            }
            (void)sceKernelMunmap(candidate, rounded);
        }
    }

    if (!mapped) {
        (void)sceKernelReleaseDirectMemory(phys_start, rounded);
        return block;
    }

    // Direct memory retains prior physical contents; zero explicitly before handing to guest.
    std::memset(mapped, 0, rounded);
    block.data = mapped;
    block.size = bytes;
    block.mapped_size = rounded;
    block.physical_start = phys_start;
    return block;
#else
    void* ptr = std::calloc(1u, bytes);
    if (!ptr) {
        return block;
    }
    block.data = ptr;
    block.size = bytes;
    block.mapped_size = bytes;
    block.physical_start = 0;
    return block;
#endif
}

void free_guest_memory(GuestMemoryBlock& block) noexcept {
    if (!block.data) {
        block = GuestMemoryBlock{};
        return;
    }

#ifdef P5PSP_PLATFORM_PS5
    (void)sceKernelMunmap(block.data, block.mapped_size);
    if (block.physical_start >= 0) {
        (void)sceKernelReleaseDirectMemory(block.physical_start, block.mapped_size);
    }
#else
    std::free(block.data);
#endif
    block = GuestMemoryBlock{};
}

bool init_pad() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (g_pad_subsystem_ready) {
        return g_pad_handle >= 0 || try_open_pad_handle();
    }

    const int32_t user_rc = sceUserServiceInitialize(nullptr);
    if (user_rc != 0 && static_cast<uint32_t>(user_rc) != kUserServiceAlreadyInitialized) {
        log_info("Pad init: sceUserServiceInitialize failed");
        return false;
    }

    const int32_t pad_rc = scePadInit();
    if (pad_rc != 0 && static_cast<uint32_t>(pad_rc) != kPadAlreadyOpened) {
        log_info("Pad init: scePadInit failed");
        return false;
    }

    g_pad_subsystem_ready = true;
    const bool opened = try_open_pad_handle();
    log_info(opened ? "Pad init: DualSense handle opened" : "Pad init: awaiting DualSense user");
    return opened;
#else
    return false;
#endif
}

PadState poll_pad() noexcept {
    PadState state{};
#ifdef P5PSP_PLATFORM_PS5
    if (!g_pad_subsystem_ready && !init_pad()) {
        return state;
    }
    if (g_pad_handle < 0 && !try_open_pad_handle()) {
        return state;
    }

    Ps5PadData raw{};
    const int32_t rc = scePadReadState(g_pad_handle, &raw);
    if (rc != 0) {
        g_pad_handle = -1;
        g_pad_vib_valid = false;
        g_pad_light_valid = false;
        return state;
    }

    state.connected = (raw.connected != 0);
    state.handle = g_pad_handle;
    state.buttons = raw.buttons;
    state.lx = raw.leftStick.x;
    state.ly = raw.leftStick.y;
    state.rx = raw.rightStick.x;
    state.ry = raw.rightStick.y;
    state.l2 = raw.analogButtons.l2;
    state.r2 = raw.analogButtons.r2;
#endif
    return state;
}

void shutdown_pad() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (g_pad_handle >= 0) {
        const Ps5PadVibrationParam stop_vib{0u, 0u};
        (void)scePadSetVibration(g_pad_handle, &stop_vib);
        (void)scePadResetLightBar(g_pad_handle);
        (void)scePadClose(g_pad_handle);
        g_pad_handle = -1;
    }
    g_pad_user_id = -1;
    g_pad_vib_valid = false;
    g_pad_light_valid = false;
#endif
}

void set_pad_vibration(uint8_t small_motor, uint8_t large_motor) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (g_pad_handle < 0) {
        return;
    }
    if (g_pad_vib_valid && g_pad_vib_small == small_motor && g_pad_vib_large == large_motor) {
        return;
    }
    const Ps5PadVibrationParam param{large_motor, small_motor};
    if (scePadSetVibration(g_pad_handle, &param) == 0) {
        g_pad_vib_small = small_motor;
        g_pad_vib_large = large_motor;
        g_pad_vib_valid = true;
    }
#else
    (void)small_motor;
    (void)large_motor;
#endif
}

void set_pad_lightbar(uint8_t r, uint8_t g, uint8_t b) noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (g_pad_handle < 0) {
        return;
    }
    if (g_pad_light_valid && g_pad_light_r == r && g_pad_light_g == g && g_pad_light_b == b) {
        return;
    }
    const Ps5PadLightBarParam param{r, g, b, 0u};
    if (scePadSetLightBar(g_pad_handle, &param) == 0) {
        g_pad_light_r = r;
        g_pad_light_g = g;
        g_pad_light_b = b;
        g_pad_light_valid = true;
    }
#else
    (void)r;
    (void)g;
    (void)b;
#endif
}

void reset_pad_lightbar() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (g_pad_handle < 0) {
        return;
    }
    (void)scePadResetLightBar(g_pad_handle);
    g_pad_light_valid = false;
#endif
}

bool init_audio() noexcept {
    if (g_audio_ready) {
        return true;
    }
    g_audio_read.store(0u, std::memory_order_relaxed);
    g_audio_write.store(0u, std::memory_order_relaxed);
    g_audio_clear_req.store(false, std::memory_order_relaxed);
    g_audio_submitted.store(0u, std::memory_order_relaxed);

#ifdef P5PSP_PLATFORM_PS5
    const int32_t user_rc = sceUserServiceInitialize(nullptr);
    if (user_rc != 0 && static_cast<uint32_t>(user_rc) != kUserServiceAlreadyInitialized) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Audio init: sceUserServiceInitialize rc=0x%08x", static_cast<uint32_t>(user_rc));
        log_info(msg);
    }

    const int32_t init_rc = sceAudioOutInit();
    if (init_rc != 0 && static_cast<uint32_t>(init_rc) != kAudioOutAlreadyInit) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Audio init: sceAudioOutInit failed rc=0x%08x", static_cast<uint32_t>(init_rc));
        log_info(msg);
        return false;
    }

    int32_t handle = sceAudioOutOpen(
        kAudioUserSystem, kAudioPortMain, 0, kAudioGrainFrames, kAudioSampleRate, kAudioFormatS16Stereo);
    if (handle < 0 && g_pad_user_id >= 0) {
        handle = sceAudioOutOpen(
            g_pad_user_id, kAudioPortMain, 0, kAudioGrainFrames, kAudioSampleRate, kAudioFormatS16Stereo);
    }
    if (handle < 0) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Audio init: sceAudioOutOpen failed rc=0x%08x", static_cast<uint32_t>(handle));
        log_info(msg);
        return false;
    }

    int32_t vols[2] = {kAudioVol0dB, kAudioVol0dB};
    (void)sceAudioOutSetVolume(handle, kAudioVolFlagStereo, vols);

    g_audio_handle = handle;
    g_audio_running.store(true, std::memory_order_release);
    const int32_t th_rc = scePthreadCreate(&g_audio_thread, nullptr, &ps5_audio_thread_entry, nullptr, "P5PSP_Audio");
    if (th_rc != 0) {
        g_audio_running.store(false, std::memory_order_release);
        (void)sceAudioOutClose(handle);
        g_audio_handle = -1;
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Audio init: scePthreadCreate failed rc=0x%08x", static_cast<uint32_t>(th_rc));
        log_info(msg);
        return false;
    }

    g_audio_ready = true;
    char ok_msg[128];
    std::snprintf(ok_msg,
                  sizeof(ok_msg),
                  "Audio init: libSceAudioOut ready (handle=%d, %uHz S16 stereo, grain=%u)",
                  handle,
                  kAudioSampleRate,
                  kAudioGrainFrames);
    log_info(ok_msg);
    return true;
#else
    g_audio_ready = true;
    return true;
#endif
}

bool is_audio_ready() noexcept {
    return g_audio_ready;
}

size_t push_audio_frames(const int16_t* stereo_pcm, size_t frame_count) noexcept {
    if (!stereo_pcm || frame_count == 0u) {
        return 0u;
    }
    if (!g_audio_ready && !init_audio()) {
        return 0u;
    }

    const uint32_t r = g_audio_read.load(std::memory_order_acquire);
    const uint32_t w = g_audio_write.load(std::memory_order_relaxed);
    const uint32_t used = w - r;
#ifdef P5PSP_PLATFORM_PS5
    const uint32_t cap = kAudioMaxLatencyFrames;
#else
    const uint32_t cap = kAudioRingCapacity;
#endif
    if (used >= cap) {
        return 0u;
    }
    const uint32_t space = cap - used;
    const uint32_t write_n = frame_count < space ? static_cast<uint32_t>(frame_count) : space;
    for (uint32_t i = 0u; i < write_n; ++i) {
        const uint32_t idx = ((w + i) & kAudioRingMask) * 2u;
        g_audio_ring[idx + 0u] = stereo_pcm[i * 2u + 0u];
        g_audio_ring[idx + 1u] = stereo_pcm[i * 2u + 1u];
    }
    g_audio_write.store(w + write_n, std::memory_order_release);
    g_audio_submitted.fetch_add(write_n, std::memory_order_relaxed);
    return write_n;
}

size_t pop_audio_frames(int16_t* out_stereo_pcm, size_t max_frames) noexcept {
    if (!out_stereo_pcm || max_frames == 0u) {
        return 0u;
    }
    const uint32_t r = g_audio_read.load(std::memory_order_relaxed);
    const uint32_t w = g_audio_write.load(std::memory_order_acquire);
    const uint32_t avail = w - r;
    const uint32_t take = max_frames < avail ? static_cast<uint32_t>(max_frames) : avail;
    for (uint32_t i = 0u; i < take; ++i) {
        const uint32_t idx = ((r + i) & kAudioRingMask) * 2u;
        out_stereo_pcm[i * 2u + 0u] = g_audio_ring[idx + 0u];
        out_stereo_pcm[i * 2u + 1u] = g_audio_ring[idx + 1u];
    }
    if (take > 0u) {
        g_audio_read.store(r + take, std::memory_order_release);
    }
    return take;
}

void clear_audio_queue() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    if (g_audio_running.load(std::memory_order_acquire)) {
        g_audio_clear_req.store(true, std::memory_order_release);
        return;
    }
#endif
    const uint32_t w = g_audio_write.load(std::memory_order_acquire);
    g_audio_read.store(w, std::memory_order_release);
}

size_t queued_audio_frames() noexcept {
    const uint32_t r = g_audio_read.load(std::memory_order_acquire);
    const uint32_t w = g_audio_write.load(std::memory_order_acquire);
    return static_cast<size_t>(w - r);
}

uint64_t total_audio_frames_submitted() noexcept {
    return g_audio_submitted.load(std::memory_order_relaxed);
}

void shutdown_audio() noexcept {
    if (!g_audio_ready) {
        return;
    }
#ifdef P5PSP_PLATFORM_PS5
    if (g_audio_running.exchange(false, std::memory_order_acq_rel)) {
        if (g_audio_thread != nullptr) {
            (void)scePthreadJoin(g_audio_thread, nullptr);
            g_audio_thread = nullptr;
        }
    }
    if (g_audio_handle >= 0) {
        (void)sceAudioOutClose(g_audio_handle);
        g_audio_handle = -1;
    }
#endif
    g_audio_ready = false;
}

uint64_t monotonic_time_us() noexcept {
#ifdef P5PSP_PLATFORM_PS5
    return sceKernelGetProcessTime();
#else
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
#endif
}

bool probe_jit_support(uint32_t* out_error_code) noexcept {
    if (out_error_code) {
        *out_error_code = 0u;
    }
#ifdef P5PSP_PLATFORM_PS5
    int32_t handle = -1;
    const int32_t rc = sceKernelJitCreateSharedMemory(0, 0x4000u, 0x07, &handle);
    if (rc == 0 && handle >= 0) {
        (void)sceKernelClose(handle);
        log_info("JIT probe: sceKernelJitCreateSharedMemory ALLOWED");
        return true;
    }
    if (out_error_code) {
        *out_error_code = static_cast<uint32_t>(rc);
    }
    char msg[160];
    std::snprintf(msg,
                  sizeof(msg),
                  "JIT probe: blocked by sandbox (rc=0x%08x) -> Fastmem+ThreadedBlockCache active",
                  static_cast<uint32_t>(rc));
    log_info(msg);
    return false;
#else
    return false;
#endif
}

bool is_psp_game_filename(const char* name) noexcept {
    return ends_with_icase(name, ".iso") ||
           ends_with_icase(name, ".cso") ||
           ends_with_icase(name, ".pbp") ||
           ends_with_icase(name, ".elf") ||
           ends_with_icase(name, ".prx");
}

size_t scan_psp_games(const char* const* root_dirs,
                      size_t root_count,
                      GameEntry* out_games,
                      size_t max_games) noexcept {
    if (!root_dirs || root_count == 0u || !out_games || max_games == 0u) {
        return 0u;
    }

    size_t found = 0u;
    FileEntry dir_entries[48];
    FileEntry sub_entries[24];

    for (size_t r = 0u; r < root_count && found < max_games; ++r) {
        const char* root = root_dirs[r];
        if (!root || root[0] == '\0') {
            continue;
        }
        const size_t n = list_directory(root, dir_entries, sizeof(dir_entries) / sizeof(dir_entries[0]));
        for (size_t i = 0u; i < n && found < max_games; ++i) {
            const FileEntry& ent = dir_entries[i];
            if (ent.is_dir) {
                const size_t sn = list_directory(ent.full_path, sub_entries, sizeof(sub_entries) / sizeof(sub_entries[0]));
                for (size_t j = 0u; j < sn && found < max_games; ++j) {
                    const FileEntry& sub = sub_entries[j];
                    if (!sub.is_dir && ends_with_icase(sub.name, "eboot.pbp")) {
                        GameEntry& g = out_games[found++];
                        copy_cstr(g.title, sizeof(g.title), ent.name);
                        copy_cstr(g.path, sizeof(g.path), sub.full_path);
                        g.from_eboot_dir = true;
                        break;
                    }
                }
            } else if (ent.is_game) {
                GameEntry& g = out_games[found++];
                copy_cstr(g.title, sizeof(g.title), ent.name);
                copy_cstr(g.path, sizeof(g.path), ent.full_path);
                g.from_eboot_dir = false;
            }
        }
    }
    return found;
}

size_t list_directory(const char* dir_path, FileEntry* out_entries, size_t max_entries) noexcept {
    if (!dir_path || !out_entries || max_entries == 0u) {
        return 0u;
    }

    size_t count = 0u;
#ifdef P5PSP_PLATFORM_PS5
    int32_t fd = sceKernelOpen(dir_path, kKernelOrdOnly | kKernelOdirectory, 0);
    if (fd < 0) {
        fd = sceKernelOpen(dir_path, kKernelOrdOnly, 0);
    }
    if (fd < 0) {
        char dbg[256];
        std::snprintf(dbg, sizeof(dbg), "Dir open fail: %s (rc=0x%08x)", dir_path, static_cast<uint32_t>(fd));
        log_info(dbg);
        return 0u;
    }

    int32_t first_nread = 0;
    bool got_first = false;
    for (;;) {
        const int32_t nread = sceKernelGetdents(fd, g_getdents_buf, static_cast<int>(sizeof(g_getdents_buf)));
        if (!got_first) {
            first_nread = nread;
            got_first = true;
        }
        if (nread <= 0) {
            break;
        }
        int32_t offset = 0;
        while (offset + 8 <= nread && count < max_entries) {
            const auto* ent = reinterpret_cast<const FreeBsdDirent*>(g_getdents_buf + offset);
            if (ent->d_reclen < 8u || offset + static_cast<int32_t>(ent->d_reclen) > nread) {
                break;
            }
            const size_t max_in_rec = static_cast<size_t>(ent->d_reclen) - 8u;
            size_t nlen = ent->d_namlen;
            if (nlen > max_in_rec) {
                nlen = max_in_rec;
            }
            char name_buf[FileEntry::kMaxNameLen]{};
            const size_t copy_n = nlen < (sizeof(name_buf) - 1u) ? nlen : (sizeof(name_buf) - 1u);
            for (size_t k = 0u; k < copy_n && ent->d_name[k] != '\0'; ++k) {
                name_buf[k] = ent->d_name[k];
            }
            if (ent->d_fileno != 0u && name_buf[0] != '\0' &&
                std::strcmp(name_buf, ".") != 0 && std::strcmp(name_buf, "..") != 0) {
                FileEntry& dst = out_entries[count++];
                copy_cstr(dst.name, FileEntry::kMaxNameLen, name_buf);
                join_path(dst.full_path, FileEntry::kMaxPathLen, dir_path, name_buf);
                bool is_dir = (ent->d_type == kDtDir);
                if (!is_dir && (ent->d_type == kDtUnknown || ent->d_type == kDtLnk)) {
                    const int32_t probe_fd = sceKernelOpen(dst.full_path, kKernelOrdOnly | kKernelOdirectory, 0);
                    if (probe_fd >= 0) {
                        is_dir = true;
                        (void)sceKernelClose(probe_fd);
                    }
                }
                dst.is_dir = is_dir;
                dst.is_game = !dst.is_dir && is_psp_game_filename(name_buf);
            }
            offset += static_cast<int32_t>(ent->d_reclen);
        }
        if (count >= max_entries) {
            break;
        }
    }
    (void)sceKernelClose(fd);
    {
        char dbg[256];
        std::snprintf(dbg,
                      sizeof(dbg),
                      "Dir scan: %s -> first_nread=%d (0x%08x) entries=%zu",
                      dir_path,
                      first_nread,
                      static_cast<uint32_t>(first_nread),
                      count);
        log_info(dbg);
    }
#else
    DIR* dir = ::opendir(dir_path);
    if (!dir) {
        return 0u;
    }
    while (count < max_entries) {
        const struct dirent* ent = ::readdir(dir);
        if (!ent) {
            break;
        }
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        FileEntry& dst = out_entries[count++];
        copy_cstr(dst.name, FileEntry::kMaxNameLen, ent->d_name);
        join_path(dst.full_path, FileEntry::kMaxPathLen, dir_path, ent->d_name);

        struct stat st{};
        bool is_dir = false;
        if (::stat(dst.full_path, &st) == 0) {
            is_dir = S_ISDIR(st.st_mode);
        }
        dst.is_dir = is_dir;
        dst.is_game = !is_dir && is_psp_game_filename(ent->d_name);
    }
    (void)::closedir(dir);
#endif
    return count;
}

size_t read_file_bytes(const char* path, uint8_t* dst, size_t max_bytes, size_t* out_total_size) noexcept {
    if (out_total_size) {
        *out_total_size = 0u;
    }
    if (!path || (!dst && max_bytes > 0u)) {
        return 0u;
    }

#ifdef P5PSP_PLATFORM_PS5
    const int32_t fd = sceKernelOpen(path, kKernelOrdOnly, 0);
    if (fd < 0) {
        return 0u;
    }
    const int64_t end_pos = sceKernelLseek(fd, 0, kSeekEnd);
    if (end_pos < 0) {
        (void)sceKernelClose(fd);
        return 0u;
    }
    if (out_total_size) {
        *out_total_size = static_cast<size_t>(end_pos);
    }
    (void)sceKernelLseek(fd, 0, kSeekSet);

    const size_t target = static_cast<size_t>(end_pos) < max_bytes ? static_cast<size_t>(end_pos) : max_bytes;
    size_t total_read = 0u;
    while (total_read < target) {
        const int64_t chunk = sceKernelRead(fd, dst + total_read, target - total_read);
        if (chunk <= 0) {
            break;
        }
        total_read += static_cast<size_t>(chunk);
    }
    (void)sceKernelClose(fd);
    return total_read;
#else
    std::FILE* fh = std::fopen(path, "rb");
    if (!fh) {
        return 0u;
    }
    if (std::fseek(fh, 0, SEEK_END) != 0) {
        (void)std::fclose(fh);
        return 0u;
    }
    const long end_pos = std::ftell(fh);
    if (end_pos < 0) {
        (void)std::fclose(fh);
        return 0u;
    }
    if (out_total_size) {
        *out_total_size = static_cast<size_t>(end_pos);
    }
    (void)std::fseek(fh, 0, SEEK_SET);
    const size_t target = static_cast<size_t>(end_pos) < max_bytes ? static_cast<size_t>(end_pos) : max_bytes;
    const size_t read_bytes = target > 0u ? std::fread(dst, 1u, target, fh) : 0u;
    (void)std::fclose(fh);
    return read_bytes;
#endif
}

FileStream open_file_stream(const char* path) noexcept {
    FileStream fs{};
    if (!path) {
        return fs;
    }
#ifdef P5PSP_PLATFORM_PS5
    const int32_t fd = sceKernelOpen(path, kKernelOrdOnly, 0);
    if (fd < 0) {
        return fs;
    }
    const int64_t end_pos = sceKernelLseek(fd, 0, kSeekEnd);
    if (end_pos < 0) {
        (void)sceKernelClose(fd);
        return fs;
    }
    (void)sceKernelLseek(fd, 0, kSeekSet);
    fs.handle = static_cast<intptr_t>(fd);
    fs.size = static_cast<uint64_t>(end_pos);
    return fs;
#else
    std::FILE* fh = std::fopen(path, "rb");
    if (!fh) {
        return fs;
    }
    if (std::fseek(fh, 0, SEEK_END) != 0) {
        (void)std::fclose(fh);
        return fs;
    }
    const long end_pos = std::ftell(fh);
    if (end_pos < 0) {
        (void)std::fclose(fh);
        return fs;
    }
    (void)std::fseek(fh, 0, SEEK_SET);
    fs.handle = reinterpret_cast<intptr_t>(fh);
    fs.size = static_cast<uint64_t>(end_pos);
    return fs;
#endif
}

bool read_file_stream_at(void* file_stream_ptr,
                         uint64_t offset,
                         uint8_t* dst,
                         size_t len) noexcept {
    const auto* fs = static_cast<const FileStream*>(file_stream_ptr);
    if (!fs || fs->handle < 0 || !dst || offset > fs->size || len > fs->size - offset) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
#ifdef P5PSP_PLATFORM_PS5
    const int32_t fd = static_cast<int32_t>(fs->handle);
    if (sceKernelLseek(fd, static_cast<int64_t>(offset), kSeekSet) < 0) {
        return false;
    }
    size_t done = 0u;
    while (done < len) {
        const int64_t n = sceKernelRead(fd, dst + done, len - done);
        if (n <= 0) {
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
#else
    auto* fh = reinterpret_cast<std::FILE*>(fs->handle);
    if (std::fseek(fh, static_cast<long>(offset), SEEK_SET) != 0) {
        return false;
    }
    return std::fread(dst, 1u, len, fh) == len;
#endif
}

void close_file_stream(FileStream& fs) noexcept {
    if (fs.handle >= 0) {
#ifdef P5PSP_PLATFORM_PS5
        (void)sceKernelClose(static_cast<int32_t>(fs.handle));
#else
        (void)std::fclose(reinterpret_cast<std::FILE*>(fs.handle));
#endif
    }
    fs = FileStream{};
}

namespace {

#ifdef P5PSP_PLATFORM_PS5
char g_persistent_root[256] = "/download0";
#else
char g_persistent_root[256] = "./p5psp_data";
#endif

void ensure_parent_dirs(const char* file_path) noexcept {
    if (!file_path) {
        return;
    }
    const char* last_slash = nullptr;
    for (const char* p = file_path; *p != '\0'; ++p) {
        if (*p == '/') {
            last_slash = p;
        }
    }
    if (!last_slash || last_slash == file_path) {
        return;
    }
    char parent[256]{};
    const size_t len = static_cast<size_t>(last_slash - file_path);
    if (len == 0u || len >= sizeof(parent)) {
        return;
    }
    std::memcpy(parent, file_path, len);
    parent[len] = '\0';
    (void)make_directory_recursive(parent);
}

}  // namespace

const char* persistent_root_dir() noexcept {
    return g_persistent_root;
}

void set_persistent_root_dir(const char* dir) noexcept {
    if (!dir || dir[0] == '\0') {
        return;
    }
    copy_cstr(g_persistent_root, sizeof(g_persistent_root), dir);
    // Strip trailing slashes (except root "/").
    size_t len = std::strlen(g_persistent_root);
    while (len > 1u && g_persistent_root[len - 1u] == '/') {
        g_persistent_root[--len] = '\0';
    }
}

bool make_directory_recursive(const char* dir_path) noexcept {
    if (!dir_path || dir_path[0] == '\0') {
        return false;
    }
    char cur[256]{};
    copy_cstr(cur, sizeof(cur), dir_path);
    const size_t len = std::strlen(cur);
    if (len == 0u) {
        return false;
    }
    for (size_t i = 1u; i <= len; ++i) {
        if (cur[i] == '/' || cur[i] == '\0') {
            const char saved = cur[i];
            cur[i] = '\0';
            if (cur[0] != '\0' && std::strcmp(cur, "/") != 0) {
#ifdef P5PSP_PLATFORM_PS5
                (void)sceKernelMkdir(cur, 0777);
#else
                (void)::mkdir(cur, 0755);
#endif
            }
            cur[i] = saved;
        }
    }
    bool is_dir = false;
    return file_stat(dir_path, nullptr, &is_dir) && is_dir;
}

bool file_stat(const char* path, uint64_t* out_size, bool* out_is_dir) noexcept {
    if (out_size) *out_size = 0u;
    if (out_is_dir) *out_is_dir = false;
    if (!path || path[0] == '\0') {
        return false;
    }
#ifdef P5PSP_PLATFORM_PS5
    const int32_t dfd = sceKernelOpen(path, kKernelOrdOnly | kKernelOdirectory, 0);
    if (dfd >= 0) {
        (void)sceKernelClose(dfd);
        if (out_is_dir) *out_is_dir = true;
        return true;
    }
    const int32_t fd = sceKernelOpen(path, kKernelOrdOnly, 0);
    if (fd < 0) {
        return false;
    }
    const int64_t end_pos = sceKernelLseek(fd, 0, kSeekEnd);
    (void)sceKernelClose(fd);
    if (end_pos < 0) {
        return false;
    }
    if (out_size) *out_size = static_cast<uint64_t>(end_pos);
    return true;
#else
    struct stat st{};
    if (::stat(path, &st) != 0) {
        return false;
    }
    const bool is_dir = S_ISDIR(st.st_mode);
    if (out_is_dir) *out_is_dir = is_dir;
    if (out_size) *out_size = is_dir ? 0u : static_cast<uint64_t>(st.st_size);
    return true;
#endif
}

bool write_file_atomic(const char* path, const uint8_t* data, size_t size) noexcept {
    if (!path || path[0] == '\0' || (!data && size > 0u)) {
        return false;
    }
    ensure_parent_dirs(path);
    char tmp_path[272]{};
    const int n = std::snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(tmp_path)) {
        return false;
    }

#ifdef P5PSP_PLATFORM_PS5
    const int32_t fd = sceKernelOpen(tmp_path, kKernelOwrOnly | kKernelOcreat | kKernelOtrunc, 0666);
    if (fd < 0) {
        return false;
    }
    size_t done = 0u;
    while (done < size) {
        const int64_t w = sceKernelWrite(fd, data + done, size - done);
        if (w <= 0) {
            (void)sceKernelClose(fd);
            (void)sceKernelUnlink(tmp_path);
            return false;
        }
        done += static_cast<size_t>(w);
    }
    (void)sceKernelFsync(fd);
    (void)sceKernelClose(fd);
    if (sceKernelRename(tmp_path, path) != 0) {
        (void)sceKernelUnlink(tmp_path);
        return false;
    }
    return true;
#else
    const int fd = ::open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return false;
    }
    size_t done = 0u;
    while (done < size) {
        const ssize_t w = ::write(fd, data + done, size - done);
        if (w <= 0) {
            (void)::close(fd);
            (void)::unlink(tmp_path);
            return false;
        }
        done += static_cast<size_t>(w);
    }
    (void)::fsync(fd);
    (void)::close(fd);
    if (::rename(tmp_path, path) != 0) {
        (void)::unlink(tmp_path);
        return false;
    }
    return true;
#endif
}

bool delete_file(const char* path) noexcept {
    if (!path || path[0] == '\0') {
        return false;
    }
#ifdef P5PSP_PLATFORM_PS5
    return sceKernelUnlink(path) == 0;
#else
    return ::unlink(path) == 0;
#endif
}

bool remove_directory(const char* path) noexcept {
    if (!path || path[0] == '\0') {
        return false;
    }
#ifdef P5PSP_PLATFORM_PS5
    return sceKernelRmdir(path) == 0;
#else
    return ::rmdir(path) == 0;
#endif
}

bool rename_file(const char* old_path, const char* new_path) noexcept {
    if (!old_path || !new_path || old_path[0] == '\0' || new_path[0] == '\0') {
        return false;
    }
    ensure_parent_dirs(new_path);
#ifdef P5PSP_PLATFORM_PS5
    return sceKernelRename(old_path, new_path) == 0;
#else
    return ::rename(old_path, new_path) == 0;
#endif
}

FileStream open_rw_file_stream(const char* path, uint32_t open_flags) noexcept {
    FileStream fs{};
    if (!path || path[0] == '\0') {
        return fs;
    }
    const bool want_r = (open_flags & kFileOpenRead) != 0u;
    const bool want_w = (open_flags & kFileOpenWrite) != 0u;
    if (want_w && (open_flags & kFileOpenCreate) != 0u) {
        ensure_parent_dirs(path);
    }

#ifdef P5PSP_PLATFORM_PS5
    int kflags = (want_r && want_w) ? kKernelOrdWr : (want_w ? kKernelOwrOnly : kKernelOrdOnly);
    if ((open_flags & kFileOpenCreate) != 0u) kflags |= kKernelOcreat;
    if ((open_flags & kFileOpenTrunc) != 0u) kflags |= kKernelOtrunc;
    if ((open_flags & kFileOpenAppend) != 0u) kflags |= kKernelOappend;
    const int32_t fd = sceKernelOpen(path, kflags, 0666);
    if (fd < 0) {
        return fs;
    }
    const int64_t end_pos = sceKernelLseek(fd, 0, kSeekEnd);
    (void)sceKernelLseek(fd, 0, kSeekSet);
    fs.handle = static_cast<intptr_t>(fd);
    fs.size = (end_pos > 0) ? static_cast<uint64_t>(end_pos) : 0u;
    return fs;
#else
    int pflags = (want_r && want_w) ? O_RDWR : (want_w ? O_WRONLY : O_RDONLY);
    if ((open_flags & kFileOpenCreate) != 0u) pflags |= O_CREAT;
    if ((open_flags & kFileOpenTrunc) != 0u) pflags |= O_TRUNC;
    if ((open_flags & kFileOpenAppend) != 0u) pflags |= O_APPEND;
    const int fd = ::open(path, pflags, 0644);
    if (fd < 0) {
        return fs;
    }
    const char* fmode = (want_r && want_w) ? "r+b" : (want_w ? "wb" : "rb");
    // Note: fdopen("wb") does not truncate an already-opened fd.
    std::FILE* fh = ::fdopen(fd, fmode);
    if (!fh) {
        (void)::close(fd);
        return fs;
    }
    if (std::fseek(fh, 0, SEEK_END) == 0) {
        const long end_pos = std::ftell(fh);
        fs.size = (end_pos > 0) ? static_cast<uint64_t>(end_pos) : 0u;
        (void)std::fseek(fh, 0, SEEK_SET);
    }
    fs.handle = reinterpret_cast<intptr_t>(fh);
    return fs;
#endif
}

size_t write_file_stream_at(FileStream& fs, uint64_t offset, const uint8_t* src, size_t len) noexcept {
    if (fs.handle < 0 || (!src && len > 0u)) {
        return 0u;
    }
    if (len == 0u) {
        return 0u;
    }
#ifdef P5PSP_PLATFORM_PS5
    const int32_t fd = static_cast<int32_t>(fs.handle);
    if (sceKernelLseek(fd, static_cast<int64_t>(offset), kSeekSet) < 0) {
        return 0u;
    }
    size_t done = 0u;
    while (done < len) {
        const int64_t w = sceKernelWrite(fd, src + done, len - done);
        if (w <= 0) {
            break;
        }
        done += static_cast<size_t>(w);
    }
    if (offset + done > fs.size) {
        fs.size = offset + done;
    }
    return done;
#else
    auto* fh = reinterpret_cast<std::FILE*>(fs.handle);
    if (std::fseek(fh, static_cast<long>(offset), SEEK_SET) != 0) {
        return 0u;
    }
    const size_t done = std::fwrite(src, 1u, len, fh);
    (void)std::fflush(fh);
    if (offset + done > fs.size) {
        fs.size = offset + done;
    }
    return done;
#endif
}

size_t copy_directory_tree(const char* src_dir, const char* dst_dir, uint32_t max_depth) noexcept {
    if (!src_dir || !dst_dir || max_depth == 0u) {
        return 0u;
    }
    bool src_is_dir = false;
    if (!file_stat(src_dir, nullptr, &src_is_dir) || !src_is_dir) {
        return 0u;
    }
    if (!make_directory_recursive(dst_dir)) {
        return 0u;
    }

    FileEntry entries[32];
    const size_t count = list_directory(src_dir, entries, sizeof(entries) / sizeof(entries[0]));
    size_t copied = 0u;
    uint8_t buf[4096];

    for (size_t i = 0u; i < count; ++i) {
        char dst_path[FileEntry::kMaxPathLen]{};
        join_path(dst_path, sizeof(dst_path), dst_dir, entries[i].name);
        if (entries[i].is_dir) {
            copied += copy_directory_tree(entries[i].full_path, dst_path, max_depth - 1u);
            continue;
        }
        FileStream in = open_file_stream(entries[i].full_path);
        if (in.handle < 0) {
            continue;
        }
        char tmp_path[272]{};
        const int n = std::snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(tmp_path)) {
            close_file_stream(in);
            continue;
        }
        FileStream out = open_rw_file_stream(tmp_path, kFileOpenWrite | kFileOpenCreate | kFileOpenTrunc);
        if (out.handle < 0) {
            close_file_stream(in);
            continue;
        }
        uint64_t off = 0u;
        bool ok = true;
        while (off < in.size) {
            const size_t chunk = static_cast<size_t>(
                (in.size - off < sizeof(buf)) ? (in.size - off) : sizeof(buf));
            if (!read_file_stream_at(&in, off, buf, chunk) ||
                write_file_stream_at(out, off, buf, chunk) != chunk) {
                ok = false;
                break;
            }
            off += chunk;
        }
        close_file_stream(in);
        close_file_stream(out);
        if (ok && rename_file(tmp_path, dst_path)) {
            ++copied;
        } else {
            (void)delete_file(tmp_path);
        }
    }
    return copied;
}

void log_info(const char* message) noexcept {
    if (!message) {
        return;
    }
#ifdef P5PSP_PLATFORM_PS5
    char line[512];
    const int n = std::snprintf(line, sizeof(line), "[P5PSP] %s\n", message);
    if (n > 0) {
        (void)sceKernelDebugOutText(0, line);
    }
#else
    std::printf("[P5PSP] %s\n", message);
#endif
}

namespace {

constexpr uint32_t kMaxPoolWorkers = 6u;

struct alignas(64) WorkerSlot {
    std::atomic<uint32_t> done_epoch{0u};
};

struct alignas(64) WorkerPoolState {
    std::atomic<uint32_t> epoch{0u};
    std::atomic<uint32_t> next_item{0u};
    std::atomic<uint32_t> parked_workers{0u};
    std::atomic<bool> stop{false};
    ParallelJobFn fn = nullptr;
    void* ctx = nullptr;
    uint32_t count = 0u;
    uint32_t worker_count = 0u;
    uint32_t host_epoch = 0u;
    bool async_in_flight = false;
    WorkerSlot slots[kMaxPoolWorkers]{};
#ifdef P5PSP_PLATFORM_PS5
    void* threads[kMaxPoolWorkers]{};
    void* wake_mutex = nullptr;
    void* wake_cond = nullptr;
#else
    std::thread threads[kMaxPoolWorkers]{};
    std::mutex wake_mutex{};
    std::condition_variable wake_cond{};
#endif
};

WorkerPoolState g_pool{};

inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#endif
}

void worker_loop(uint32_t worker_id) noexcept {
    uint32_t seen_epoch = 0u;
    for (;;) {
        uint32_t cur_epoch = g_pool.epoch.load(std::memory_order_acquire);
        if (cur_epoch == seen_epoch) {
            for (uint32_t spin = 0u; spin < 4096u && cur_epoch == seen_epoch; ++spin) {
                if (g_pool.stop.load(std::memory_order_acquire)) {
                    return;
                }
                cpu_relax();
                cur_epoch = g_pool.epoch.load(std::memory_order_acquire);
            }
            if (cur_epoch == seen_epoch) {
#ifdef P5PSP_PLATFORM_PS5
                (void)scePthreadMutexLock(&g_pool.wake_mutex);
                g_pool.parked_workers.fetch_add(1u, std::memory_order_seq_cst);
                while ((cur_epoch = g_pool.epoch.load(std::memory_order_seq_cst)) == seen_epoch &&
                       !g_pool.stop.load(std::memory_order_acquire)) {
                    (void)scePthreadCondWait(&g_pool.wake_cond, &g_pool.wake_mutex);
                }
                g_pool.parked_workers.fetch_sub(1u, std::memory_order_seq_cst);
                (void)scePthreadMutexUnlock(&g_pool.wake_mutex);
#else
                std::unique_lock<std::mutex> lock(g_pool.wake_mutex);
                g_pool.parked_workers.fetch_add(1u, std::memory_order_seq_cst);
                g_pool.wake_cond.wait(lock, [&]() {
                    cur_epoch = g_pool.epoch.load(std::memory_order_seq_cst);
                    return cur_epoch != seen_epoch || g_pool.stop.load(std::memory_order_acquire);
                });
                g_pool.parked_workers.fetch_sub(1u, std::memory_order_seq_cst);
#endif
            }
        }
        if (g_pool.stop.load(std::memory_order_acquire)) {
            return;
        }
        seen_epoch = cur_epoch;

        const uint32_t total = g_pool.count;
        const ParallelJobFn fn = g_pool.fn;
        void* const ctx = g_pool.ctx;
        for (;;) {
            const uint32_t idx = g_pool.next_item.fetch_add(1u, std::memory_order_relaxed);
            if (idx >= total) {
                break;
            }
            fn(idx, ctx);
        }
        g_pool.slots[worker_id].done_epoch.store(seen_epoch, std::memory_order_release);
    }
}

#ifdef P5PSP_PLATFORM_PS5
void* ps5_worker_entry(void* arg) {
    worker_loop(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg)));
    return nullptr;
}
#endif

}  // namespace

uint32_t init_worker_pool(uint32_t max_workers) noexcept {
    if (g_pool.worker_count > 0u) {
        return g_pool.worker_count + 1u;
    }
    const uint32_t want = (max_workers > kMaxPoolWorkers) ? kMaxPoolWorkers : max_workers;
    if (want == 0u) {
        return 1u;
    }
#ifdef P5PSP_PLATFORM_PS5
    if (scePthreadMutexInit(&g_pool.wake_mutex, nullptr, "P5PSP_PoolMtx") != 0) {
        g_pool.wake_mutex = nullptr;
        return 1u;
    }
    if (scePthreadCondInit(&g_pool.wake_cond, nullptr, "P5PSP_PoolCond") != 0) {
        (void)scePthreadMutexDestroy(&g_pool.wake_mutex);
        g_pool.wake_mutex = nullptr;
        g_pool.wake_cond = nullptr;
        return 1u;
    }
#endif
    g_pool.stop.store(false, std::memory_order_release);
    g_pool.epoch.store(0u, std::memory_order_release);
    g_pool.parked_workers.store(0u, std::memory_order_release);
    g_pool.host_epoch = 0u;
    uint32_t created = 0u;
    for (uint32_t i = 0u; i < want; ++i) {
        g_pool.slots[created].done_epoch.store(0u, std::memory_order_release);
#ifdef P5PSP_PLATFORM_PS5
        char name[32];
        std::snprintf(name, sizeof(name), "P5PSP_GE_%u", i);
        void* thr = nullptr;
        if (scePthreadCreate(&thr, nullptr, &ps5_worker_entry,
                             reinterpret_cast<void*>(static_cast<uintptr_t>(created)), name) == 0 &&
            thr != nullptr) {
            g_pool.threads[created++] = thr;
        }
#else
        g_pool.threads[created] = std::thread(&worker_loop, created);
        ++created;
#endif
    }
    g_pool.worker_count = created;
#ifdef P5PSP_PLATFORM_PS5
    if (created == 0u) {
        (void)scePthreadCondDestroy(&g_pool.wake_cond);
        (void)scePthreadMutexDestroy(&g_pool.wake_mutex);
        g_pool.wake_cond = nullptr;
        g_pool.wake_mutex = nullptr;
    }
#endif
    return created + 1u;
}

uint32_t worker_pool_size() noexcept {
    return g_pool.worker_count + 1u;
}

namespace {

void dispatch_pool_wave(uint32_t count, ParallelJobFn fn, void* ctx) noexcept {
    g_pool.fn = fn;
    g_pool.ctx = ctx;
    g_pool.count = count;
    g_pool.next_item.store(0u, std::memory_order_relaxed);
    const uint32_t next_ep = ++g_pool.host_epoch;
    g_pool.epoch.store(next_ep, std::memory_order_seq_cst);
    if (g_pool.parked_workers.load(std::memory_order_seq_cst) > 0u) {
#ifdef P5PSP_PLATFORM_PS5
        (void)scePthreadMutexLock(&g_pool.wake_mutex);
        (void)scePthreadCondBroadcast(&g_pool.wake_cond);
        (void)scePthreadMutexUnlock(&g_pool.wake_mutex);
#else
        {
            std::lock_guard<std::mutex> lock(g_pool.wake_mutex);
        }
        g_pool.wake_cond.notify_all();
#endif
    }
}

void finish_pool_wave() noexcept {
    const uint32_t total = g_pool.count;
    const ParallelJobFn fn = g_pool.fn;
    void* const ctx = g_pool.ctx;
    const uint32_t target_ep = g_pool.host_epoch;
    for (;;) {
        const uint32_t idx = g_pool.next_item.fetch_add(1u, std::memory_order_relaxed);
        if (idx >= total) {
            break;
        }
        fn(idx, ctx);
    }
    for (uint32_t w = 0u; w < g_pool.worker_count; ++w) {
        while (g_pool.slots[w].done_epoch.load(std::memory_order_acquire) != target_ep) {
            cpu_relax();
        }
    }
}

}  // namespace

void parallel_for(uint32_t count, ParallelJobFn fn, void* ctx) noexcept {
    if (g_pool.async_in_flight) {
        parallel_wait();
    }
    if (!fn || count == 0u) {
        return;
    }
    if (g_pool.worker_count == 0u || count == 1u) {
        for (uint32_t i = 0u; i < count; ++i) {
            fn(i, ctx);
        }
        return;
    }
    dispatch_pool_wave(count, fn, ctx);
    finish_pool_wave();
}

void parallel_for_async(uint32_t count, ParallelJobFn fn, void* ctx) noexcept {
    if (g_pool.async_in_flight) {
        parallel_wait();
    }
    if (!fn || count == 0u) {
        return;
    }
    if (g_pool.worker_count == 0u || count == 1u) {
        for (uint32_t i = 0u; i < count; ++i) {
            fn(i, ctx);
        }
        return;
    }
    dispatch_pool_wave(count, fn, ctx);
    g_pool.async_in_flight = true;
}

void parallel_wait() noexcept {
    if (!g_pool.async_in_flight) {
        return;
    }
    finish_pool_wave();
    g_pool.async_in_flight = false;
}

bool parallel_is_busy() noexcept {
    return g_pool.async_in_flight;
}

void shutdown_worker_pool() noexcept {
    if (g_pool.async_in_flight) {
        parallel_wait();
    }
    if (g_pool.worker_count == 0u) {
        return;
    }
    g_pool.stop.store(true, std::memory_order_seq_cst);
    g_pool.epoch.fetch_add(1u, std::memory_order_seq_cst);
#ifdef P5PSP_PLATFORM_PS5
    if (g_pool.wake_mutex && g_pool.wake_cond) {
        (void)scePthreadMutexLock(&g_pool.wake_mutex);
        (void)scePthreadCondBroadcast(&g_pool.wake_cond);
        (void)scePthreadMutexUnlock(&g_pool.wake_mutex);
    }
#else
    {
        std::lock_guard<std::mutex> lock(g_pool.wake_mutex);
    }
    g_pool.wake_cond.notify_all();
#endif
    for (uint32_t i = 0u; i < g_pool.worker_count; ++i) {
#ifdef P5PSP_PLATFORM_PS5
        if (g_pool.threads[i]) {
            (void)scePthreadJoin(g_pool.threads[i], nullptr);
            g_pool.threads[i] = nullptr;
        }
#else
        if (g_pool.threads[i].joinable()) {
            g_pool.threads[i].join();
        }
#endif
    }
#ifdef P5PSP_PLATFORM_PS5
    if (g_pool.wake_cond) {
        (void)scePthreadCondDestroy(&g_pool.wake_cond);
        g_pool.wake_cond = nullptr;
    }
    if (g_pool.wake_mutex) {
        (void)scePthreadMutexDestroy(&g_pool.wake_mutex);
        g_pool.wake_mutex = nullptr;
    }
#endif
    g_pool.worker_count = 0u;
}

}  // namespace p5psp::platform