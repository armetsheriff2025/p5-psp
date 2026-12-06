#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "core/cheats/cwcheat.hpp"
#include "core/config/game_config.hpp"
#include "core/state/save_state.hpp"
#include "core/cpu/allegrex.hpp"
#include "core/gpu/psp_ge.hpp"
#include "core/hle/psp_hle.hpp"
#include "core/loader/disc_cache.hpp"
#include "core/loader/elf_loader.hpp"
#include "core/loader/iso_loader.hpp"
#include "core/loader/pbp_loader.hpp"
#include "core/loader/png_decoder.hpp"
#include "core/loader/png_encoder.hpp"
#include "core/memory/psp_memory.hpp"
#include "core/net/adhoc_hub.hpp"
#include "platform/pal.hpp"
#include "platform/ps5/ps5_gpu_probe.hpp"
#include "platform/ps5/ps5_rdna2_gpu.hpp"
#include "ui/ui_canvas.hpp"
#include "ui/ui_control_center.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_sfx.hpp"
#include "ui/ui_shell.hpp"

extern "C" {
std::size_t sceKernelGetDirectMemorySize();
int sceKernelAllocateDirectMemory(std::int64_t search_start,
                                  std::int64_t search_end,
                                  std::size_t length,
                                  std::size_t alignment,
                                  int memory_type,
                                  std::int64_t* physical_address);
int sceKernelMapDirectMemory(void** address,
                             std::size_t length,
                             int protection,
                             int flags,
                             std::int64_t physical_address,
                             std::size_t alignment);
int sceKernelSendNotificationRequest(std::uint32_t device,
                                     void* request,
                                     std::size_t size,
                                     int blocking);
int sceKernelDebugOutText(int channel, const char* text);
int sceKernelUsleep(std::uint32_t microseconds);
int sceSystemServiceHideSplashScreen();
int sceVideoOutOpen(std::int32_t user_id,
                    std::int32_t bus_type,
                    std::int32_t index,
                    const void* param);
int sceVideoOutSetFlipRate(std::int32_t handle, std::int32_t rate);
int sceVideoOutSubmitFlip(std::int32_t handle,
                          std::int32_t buffer_index,
                          std::uint32_t flip_mode,
                          std::int64_t flip_argument);
int sceVideoOutIsFlipPending(std::int32_t handle);
int sceVideoOutWaitVblank(std::int32_t handle);

struct VideoBuffer {
    void* data;
    void* metadata;
    void* reserved0;
    void* reserved1;
};

struct VideoAttribute {
    std::uint8_t reserved[80];
};

void sceVideoOutSetBufferAttribute2(VideoAttribute* attribute,
                                    std::uint64_t pixel_format,
                                    std::uint32_t tiling_mode,
                                    std::uint32_t width,
                                    std::uint32_t height,
                                    std::uint64_t option,
                                    std::uint32_t dcc_control,
                                    std::uint64_t dcc_clear_color);
int sceVideoOutRegisterBuffers2(std::int32_t handle,
                                std::int32_t set_index,
                                std::int32_t buffer_index_start,
                                VideoBuffer* buffers,
                                std::int32_t buffer_count,
                                VideoAttribute* attribute,
                                std::int32_t category,
                                void* option);
}

namespace {

constexpr unsigned kFrameWidth = 1920u;
constexpr unsigned kFrameHeight = 1080u;
constexpr unsigned kVideo4kWidth = 3840u;
constexpr unsigned kVideo4kHeight = 2160u;
constexpr std::size_t kFrameBytes = 0x2000000u;        // 32 MiB per buffer (fits Native 4K 30x17 64KiB tiles = 0x1FE0000)
constexpr std::size_t kActiveFrameBytes = 0x870000u;   // 9 x 15 64KiB macro-tiles covering 1920x1080
constexpr std::size_t kVideoBufCount = 3u;             // Triple-buffered tear-free PS5 VideoOut!
constexpr std::size_t kMemoryBytes = kFrameBytes * kVideoBufCount;  // 96 MiB triple-buffered WC_GARLIC VideoOut
constexpr std::size_t kMemoryAlign = 0x200000u;
constexpr int kMemTypeWcGarlic = 3;
constexpr int kMapProtRwGpu = 0x33;
constexpr std::uint64_t kPixelFormatRgba8Srgb = UINT64_C(0x8000000022000000);

unsigned g_video_w = kFrameWidth;
unsigned g_video_h = kFrameHeight;
bool g_is_4k_videoout = false;
std::uint32_t* g_video_frames[kVideoBufCount]{};

// Keep large emulator/blitter state in BSS instead of the PS5 main thread stack.
p5psp::hle::PspHleKernel g_hle{};
p5psp::core::AdhocHubClient g_adhoc_hub{};
p5psp::core::CwCheatEngine g_cheats{};
p5psp::core::DiscCache g_disc_cache{};
p5psp::platform::GuestMemoryBlock g_hd_mem{};
p5psp::gpu::PspGe::HdRenderContext* g_hd_ctx = nullptr;

struct LauncherArtCache {
    static constexpr std::size_t kMaxGames = p5psp::ui::UiShell::kMaxGames;
    static constexpr std::uint32_t kIconMaxW = 384u;   // Full PS5 square box-art resolution!
    static constexpr std::uint32_t kIconMaxH = 384u;
    static constexpr std::uint32_t kSaveIconMaxW = 144u;
    static constexpr std::uint32_t kSaveIconMaxH = 80u;
    static constexpr std::uint32_t kAvatarMaxW = 128u;
    static constexpr std::uint32_t kAvatarMaxH = 128u;
    static constexpr std::uint32_t kPicMaxW = 480u;
    static constexpr std::uint32_t kPicMaxH = 272u;
    static constexpr std::uint32_t kTempDecodeCap = 512u * 512u;
    static constexpr std::size_t kPngFileCap = 1024u * 1024u;
    static constexpr std::size_t kScratchCap = 4u * 1024u * 1024u;

    struct GameMeta {
        char disc_id[32]{};
        char clean_title[64]{};
        char disc_version[16]{};
        char psp_system_ver[16]{};
        char region_tag[8]{};
        std::uint64_t file_size_bytes = 0u;
        bool has_icon = false;
        bool has_save = false;
        bool has_cfg = false;
        std::uint32_t icon_w = 0u;
        std::uint32_t icon_h = 0u;
        std::uint32_t icon_rgba[kIconMaxW * kIconMaxH]{};
    };

    GameMeta meta[kMaxGames]{};
    bool has_avatar = false;
    std::uint32_t avatar_w = 0u;
    std::uint32_t avatar_h = 0u;
    std::uint32_t avatar_rgba[kAvatarMaxW * kAvatarMaxH]{};
    int pic1_game_idx = -1;
    bool has_pic1 = false;
    std::uint32_t pic1_w = 0u;
    std::uint32_t pic1_h = 0u;
    std::uint32_t pic1_rgba[kPicMaxW * kPicMaxH]{};
    bool has_pic0 = false;
    std::uint32_t pic0_w = 0u;
    std::uint32_t pic0_h = 0u;
    std::uint32_t pic0_rgba[kPicMaxW * kPicMaxH]{};
    std::uint32_t temp_decode_rgba[kTempDecodeCap]{};
    std::uint8_t png_file_buf[kPngFileCap]{};
    std::uint8_t decode_scratch[kScratchCap]{};

    // Per-save decoded ICON0.PNG thumbnails + parsed PARAM.SFO titles/details
    struct SaveMeta {
        char savedata_title[64]{};
        char savedata_detail[128]{};
        bool has_icon = false;
        std::uint32_t icon_w = 0u;
        std::uint32_t icon_h = 0u;
        std::uint32_t icon_rgba[kSaveIconMaxW * kSaveIconMaxH]{};
    };
    SaveMeta save_meta[p5psp::ui::UiShell::kMaxSaves]{};
};

struct ConsoleOsRuntime {
    static constexpr std::uint32_t kShotW = 480u;
    static constexpr std::uint32_t kShotH = 272u;
    static constexpr std::size_t kShotPngCap = 512u * 1024u;

    struct ShotSlot {
        char path[256]{};
        char disc_id[32]{};
        char label[64]{};
        std::uint32_t w = 0u;
        std::uint32_t h = 0u;
        std::uint32_t rgba[kShotW * kShotH]{};
    };

    struct LastSessionDebug {
        char title[64]{};
        char disc_id[32]{};
        float fps = 0.0f;
        std::uint32_t avg_emu_us = 0u;
        std::uint32_t avg_blit_us = 0u;
        std::uint64_t ge_gpu_dispatches = 0u;
        std::uint32_t ge_gpu_us = 0u;
        std::uint32_t cycles_per_frame = 0u;
        std::uint32_t compiled_blocks = 0u;
        std::uint32_t unresolved_nids = 0u;
        std::uint64_t session_frames = 0u;
        std::uint8_t render_mode = 0u;
        std::uint8_t display_shader = 0u;
    };

    p5psp::ui::UiFontAtlas font{};
    p5psp::ui::UiSoundscape sfx{};
    p5psp::ui::UiShell shell{};
    p5psp::ui::UiControlCenter control_center{};
    p5psp::core::LibraryStatsStore lib_stats{};
    LastSessionDebug last_session{};
    char debug_report_buf[32u * 1024u]{};
    char debug_log_scratch[p5psp::platform::kDebugLogMaxEntries][p5psp::platform::kDebugLogLineCap]{};
    bool has_prev_pic1 = false;
    std::uint32_t prev_pic1_w = 0u;
    std::uint32_t prev_pic1_h = 0u;
    std::uint32_t prev_pic1_rgba[LauncherArtCache::kPicMaxW * LauncherArtCache::kPicMaxH]{};
    std::uint8_t snd0_buf[p5psp::ui::UiSoundscape::kMaxSnd0Bytes]{};
    // Screenshot capture + gallery storage + 5-slot Instant Save State thumbnails (zero heap, lives in DMEM)
    std::uint32_t shot_capture_rgba[kShotW * kShotH]{};
    std::uint8_t shot_png_buf[kShotPngCap]{};
    ShotSlot shots[p5psp::ui::UiShell::kMaxScreenshots]{};
    std::size_t shot_count = 0u;
    std::uint32_t state_thumbs[p5psp::core::kSaveStateSlotCount][p5psp::core::kSaveStateThumbW * p5psp::core::kSaveStateThumbH]{};
    std::uint32_t state_capture_thumb[p5psp::core::kSaveStateThumbW * p5psp::core::kSaveStateThumbH]{};
    // CPU-cached WB_ONION 1080p shadow surface + half-res CPU blur fallback buffers
    alignas(64) std::uint32_t ui_shadow_fb[kFrameWidth * kFrameHeight]{};
    alignas(64) std::uint32_t ui_blur_fallback[960u * 540u]{};
    alignas(64) std::uint32_t ui_blur_tmp[960u * 540u]{};
};

p5psp::platform::GuestMemoryBlock g_art_mem{};
LauncherArtCache* g_art_cache = nullptr;
p5psp::platform::GuestMemoryBlock g_os_mem{};
ConsoleOsRuntime* g_os = nullptr;
p5psp::platform::Ps5Rdna2Gpu g_rdna2_gpu{};

bool ps5_rdna2_ge_flush_cb(p5psp::gpu::PspGe::HdRenderContext& ctx,
                           std::uint32_t slot,
                           std::uint32_t prim_count,
                           std::uint32_t clut_count,
                           std::uint32_t hd_w,
                           std::uint32_t hd_h,
                           void*) noexcept {
    return g_rdna2_gpu.rasterize_ge_hd_batch(
        ctx.color[slot],
        ctx.zbuf,
        ctx.prims,
        prim_count,
        &ctx.cluts[0][0],
        clut_count,
        hd_w,
        hd_h,
        p5psp::gpu::PspGe::kHdWidth);
}

void ps5_rdna2_ge_sync_cb(void* addr, std::size_t bytes, void*) noexcept {
    g_rdna2_gpu.sync_cpu_gpu_range(addr, bytes);
}
std::uint64_t g_pic_curr_gen = 0u;
std::uint64_t g_pic_prev_gen = 0u;
std::array<std::uint32_t, kFrameWidth> g_x_blk{};
std::array<std::uint32_t, kFrameWidth> g_x_xor{};
std::array<std::array<std::uint32_t, p5psp::gpu::PspGe::kScreenWidth>, 2u> g_row_pair{};
std::array<std::array<std::uint32_t, kFrameWidth>, 2u> g_hrow_4x{};

constexpr std::uint32_t rgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) noexcept {
    return (static_cast<std::uint32_t>(a) << 24) | (static_cast<std::uint32_t>(b) << 16) |
           (static_cast<std::uint32_t>(g) << 8) | static_cast<std::uint32_t>(r);
}

struct NotificationRequest {
    std::uint8_t reserved[45];
    char message[3075];
};

struct SelfTestReport {
    bool memory_ready = false;
    bool mirror_ok = false;
    bool cpu_ok = false;
    bool fpu_vfpu_ok = false;
    bool loader_ok = false;
    bool hle_ge_ok = false;
    std::uint32_t v0 = 0;
    std::uint64_t cycles = 0;
    std::uint64_t bus_faults = 0;

    [[nodiscard]] bool passed() const noexcept {
        return memory_ready && mirror_ok && cpu_ok && fpu_vfpu_ok && loader_ok && hle_ge_ok && bus_faults == 0;
    }
};

[[nodiscard]] constexpr std::uint32_t y_tile_blk(unsigned y) noexcept {
    constexpr std::uint32_t kBlocksPerRow = (kFrameWidth + 127u) >> 7;
    return ((y >> 7) * kBlocksPerRow) << 16;
}

[[nodiscard]] constexpr std::uint32_t y_tile_xor(unsigned y) noexcept {
    return ((y << 4) & 0x70u) ^ ((y << 5) & 0xf00u) ^ ((y << 9) & 0x1000u) ^ ((y << 8) & 0x4000u);
}

[[nodiscard]] inline std::size_t ps5_tiled_byte_offset_live(unsigned x, unsigned y) noexcept {
    const std::uint32_t blocks_per_row = (g_video_w + 127u) >> 7;
    const std::uint32_t yb = ((y >> 7) * blocks_per_row) << 16;
    const std::uint32_t yx = y_tile_xor(y);
    const std::uint32_t xb = (x >> 7) << 16;
    const std::uint32_t xx = ((x << 2) & 0xcu) ^ ((x << 5) & 0x380u) ^ ((x << 4) & 0x400u) ^
                             ((x << 6) & 0x800u) ^ ((x << 9) & 0xa000u);
    return static_cast<std::size_t>(yb + xb + (yx ^ xx));
}

void init_tile_lut() noexcept {
    for (unsigned x = 0u; x < kFrameWidth; ++x) {
        g_x_blk[x] = (x >> 7) << 16;
        g_x_xor[x] = ((x << 2) & 0xcu) ^ ((x << 5) & 0x380u) ^ ((x << 4) & 0x400u) ^
                     ((x << 6) & 0x800u) ^ ((x << 9) & 0xa000u);
    }
}

void fill_rect(std::uint32_t* pixels, unsigned x, unsigned y, unsigned w, unsigned h, std::uint32_t color) noexcept {
    if (x >= kFrameWidth || y >= kFrameHeight) {
        return;
    }
    const unsigned right = w > kFrameWidth - x ? kFrameWidth : x + w;
    const unsigned bottom = h > kFrameHeight - y ? kFrameHeight : y + h;
    auto* bytes = reinterpret_cast<std::uint8_t*>(pixels);
    for (unsigned row = y; row < bottom; ++row) {
        const std::uint32_t yb = y_tile_blk(row);
        const std::uint32_t yx = y_tile_xor(row);
        for (unsigned col = x; col < right; ++col) {
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[col] + (yx ^ g_x_xor[col]));
            *reinterpret_cast<std::uint32_t*>(bytes + off) = color;
        }
    }
}

void flush_range(void* address, std::size_t length) noexcept {
    auto* at = static_cast<std::uint8_t*>(address);
    const auto* end = at + length;
    for (; at < end; at += 64) {
        __asm__ volatile("clflush (%0)" : : "r"(at) : "memory");
    }
    __asm__ volatile("mfence" ::: "memory");
}

struct FlushRangeJob {
    std::uint8_t* base = nullptr;
    std::size_t length = 0u;
    std::size_t chunk = 0u;
};

void flush_range_worker(std::uint32_t idx, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const FlushRangeJob*>(ctx_ptr);
    const std::size_t begin = static_cast<std::size_t>(idx) * job->chunk;
    if (begin >= job->length) {
        return;
    }
    const std::size_t end_off = (begin + job->chunk < job->length) ? (begin + job->chunk) : job->length;
    std::uint8_t* at = job->base + begin;
    const std::uint8_t* end = job->base + end_off;
    for (; at < end; at += 64u) {
        __asm__ volatile("clflush (%0)" : : "r"(at) : "memory");
    }
    __asm__ volatile("mfence" ::: "memory");
}

void flush_range_parallel(void* address, std::size_t length) noexcept {
    if (p5psp::platform::worker_pool_size() <= 1u || length < 65536u) {
        flush_range(address, length);
        return;
    }
    const std::size_t chunk = (((length + 15u) / 16u) + 63u) & ~static_cast<std::size_t>(63u);
    FlushRangeJob job{static_cast<std::uint8_t*>(address), length, chunk};
    p5psp::platform::parallel_for(16u, &flush_range_worker, &job);
}

void notify(std::string_view message) noexcept {
    NotificationRequest req{};
    const std::size_t len = message.size() < sizeof(req.message) - 1 ? message.size() : sizeof(req.message) - 1;
    std::memcpy(req.message, message.data(), len);
    req.message[len] = '\0';
    (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

void wait_until_flip_complete(int video) noexcept {
    // Triple-buffered tear-free guard: with 3 VideoOut buffers (0,1,2), at most 1 is actively scanning out
    // and at most 1 flip is pending when IsFlipPending < 2, guaranteeing the next buffer is 100% idle!
    for (int tries = 0; tries < 8 && sceVideoOutIsFlipPending(video) >= 2; ++tries) {
        (void)sceVideoOutWaitVblank(video);
    }
}

[[noreturn]] void halt_forever(std::string_view reason) noexcept {
    char msg[256];
    std::snprintf(msg, sizeof(msg), "FATAL: %.*s", static_cast<int>(reason.size()), reason.data());
    p5psp::platform::log_info(msg);
    notify(reason);
    for (;;) {
        (void)sceKernelUsleep(1000000u);
    }
}

void ps5_hle_log_cb(const char* line, void*) noexcept {
    p5psp::platform::log_info(line);
}

void write_le32_buf(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

void write_le16_buf(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void demo_syscall_cb(p5psp::core::AllegrexState& st, p5psp::core::PspMemory&, std::uint32_t code, void*) {
    if (code == 0x00010000u) {
        st.set_reg(2u, 20u);
    }
}

bool run_builtin_elf_demo(char* out_status, std::size_t out_cap) noexcept {
    // Clean-room relocatable MIPS PRX in stack buffer:
    // JAL to stub -> SYSCALL returns 20 -> ADDIU +22 -> V0 = 42.
    std::array<std::uint8_t, 512u> elf{};
    const std::uint32_t seg_off = 52u + 2u * 32u;
    const std::uint32_t seg_size = 0x98u;
    const std::uint32_t reloc_off = seg_off + seg_size;
    const std::uint32_t reloc_size = 32u;

    write_le32_buf(&elf[0x00u], 0x464C457Fu);
    elf[4] = 1u;
    elf[5] = 1u;
    elf[6] = 1u;
    write_le16_buf(&elf[0x10u], 0xFFA0u);
    write_le16_buf(&elf[0x12u], 8u);
    write_le32_buf(&elf[0x14u], 1u);
    write_le32_buf(&elf[0x1Cu], 52u);
    write_le16_buf(&elf[0x28u], 52u);
    write_le16_buf(&elf[0x2Au], 32u);
    write_le16_buf(&elf[0x2Cu], 2u);

    // Phdr 0: PT_LOAD
    write_le32_buf(&elf[52u + 0x00u], 1u);
    write_le32_buf(&elf[52u + 0x04u], seg_off);
    write_le32_buf(&elf[52u + 0x0Cu], seg_off + 0x50u);
    write_le32_buf(&elf[52u + 0x10u], seg_size);
    write_le32_buf(&elf[52u + 0x14u], seg_size);

    // Phdr 1: PRX Type-A Reloc
    write_le32_buf(&elf[84u + 0x00u], 0x700000A0u);
    write_le32_buf(&elf[84u + 0x04u], reloc_off);
    write_le32_buf(&elf[84u + 0x10u], reloc_size);

    write_le32_buf(&elf[seg_off + 0x00u], 0x0C00000Cu);  // jal 0x30
    write_le32_buf(&elf[seg_off + 0x08u], 0x24420016u);  // addiu v0, v0, 22
    write_le32_buf(&elf[seg_off + 0x0Cu], 0x0000000Du);  // break
    write_le32_buf(&elf[seg_off + 0x30u], 0x03E00008u);  // jr ra
    std::memcpy(&elf[seg_off + 0x38u], "IoFileMgrForUser", 17u);
    write_le32_buf(&elf[seg_off + 0x4Cu], 0x109F50BCu);
    std::memcpy(&elf[seg_off + 0x54u], "CleanRoomPrx", 13u);
    write_le32_buf(&elf[seg_off + 0x50u + 0x2Cu], 0x84u);
    write_le32_buf(&elf[seg_off + 0x50u + 0x30u], 0x98u);
    write_le32_buf(&elf[seg_off + 0x84u + 0x00u], 0x38u);
    write_le32_buf(&elf[seg_off + 0x84u + 0x08u], (1u << 16) | 5u);
    write_le32_buf(&elf[seg_off + 0x84u + 0x0Cu], 0x4Cu);
    write_le32_buf(&elf[seg_off + 0x84u + 0x10u], 0x30u);

    write_le32_buf(&elf[reloc_off + 0x00u], 0x00u);
    write_le32_buf(&elf[reloc_off + 0x04u], 4u);
    write_le32_buf(&elf[reloc_off + 0x08u], 0x84u);
    write_le32_buf(&elf[reloc_off + 0x0Cu], 2u);
    write_le32_buf(&elf[reloc_off + 0x10u], 0x90u);
    write_le32_buf(&elf[reloc_off + 0x14u], 2u);
    write_le32_buf(&elf[reloc_off + 0x18u], 0x94u);
    write_le32_buf(&elf[reloc_off + 0x1Cu], 2u);

    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    if (!mem.is_ready()) {
        std::snprintf(out_status, out_cap, "BUILTIN FAIL: DMEM");
        return false;
    }

    const auto loaded = p5psp::core::load_psp_elf(elf.data(), reloc_off + reloc_size, mem, 0x08804000u);
    if (loaded.status != p5psp::core::ElfLoadStatus::Ok) {
        std::snprintf(out_status, out_cap, "BUILTIN FAIL: ELF STATUS %d", static_cast<int>(loaded.status));
        return false;
    }

    const std::uint32_t patched = p5psp::core::patch_import_stubs_with_syscalls(loaded, mem, 0x00010000u);
    p5psp::core::AllegrexCpu cpu(mem);
    cpu.set_syscall_handler(&demo_syscall_cb, nullptr);
    cpu.reset(loaded.entry_pc);
    cpu.run(64);

    const std::uint32_t v0 = cpu.state().reg(2u);
    std::snprintf(out_status,
                  out_cap,
                  "MOD:%s ENTRY=0X%08X RELOC=%u STUBS=%u V0=%u",
                  loaded.mod_name,
                  loaded.entry_pc,
                  loaded.reloc_count,
                  patched,
                  v0);
    return v0 == 42u && mem.bus_fault_count() == 0u;
}

bool run_ge_self_check(p5psp::core::PspMemory& mem) noexcept {
    p5psp::gpu::PspGe ge;
    ge.reset();
    constexpr std::uint32_t kVertAddr = 0x08900000u;
    constexpr std::uint32_t kListAddr = 0x08901000u;
    constexpr std::uint32_t kVtype = (1u << 23) | (2u << 7) | (7u << 2);

    mem.write32(kVertAddr + 0u, 0xFF000000u);
    mem.write16(kVertAddr + 4u, 4u);
    mem.write16(kVertAddr + 6u, 4u);
    mem.write16(kVertAddr + 8u, 0u);
    mem.write16(kVertAddr + 10u, 0u);

    mem.write32(kVertAddr + 12u, 0xFF8CE042u);
    mem.write16(kVertAddr + 16u, 12u);
    mem.write16(kVertAddr + 18u, 12u);
    mem.write16(kVertAddr + 20u, 0u);
    mem.write16(kVertAddr + 22u, 0u);

    const std::uint32_t cmds[] = {
        (0x9Cu << 24) | 0x000000u,
        (0x9Du << 24) | (0x04u << 16) | 512u,
        (0xD2u << 24) | 3u,
        (0x10u << 24) | ((kVertAddr >> 24) << 16),
        (0x12u << 24) | kVtype,
        (0x01u << 24) | (kVertAddr & 0xFFFFFFu),
        (0x04u << 24) | (6u << 16) | 2u,
        (0x0Fu << 24),
        (0x0Cu << 24),
    };
    for (std::uint32_t i = 0u; i < sizeof(cmds) / sizeof(cmds[0]); ++i) {
        mem.write32(kListAddr + i * 4u, cmds[i]);
    }
    (void)ge.execute_list(mem, kListAddr);
    return p5psp::gpu::PspGe::read_psp_pixel_rgba(mem, 0x04000000u, 512u, 3u, 8u, 8u) == 0xFF8CE042u;
}

SelfTestReport run_emulator_self_test() noexcept {
    SelfTestReport report{};
    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    report.memory_ready = mem.is_ready();
    if (!report.memory_ready) {
        p5psp::platform::log_info("Self-test: PspMemory allocation failed");
        return report;
    }

    mem.write32(0x00010010u, 0x11223344u);
    mem.write32(0x04000100u, 0xCAFEBABEu);
    report.mirror_ok = (mem.read32(0x80010010u) == 0x11223344u) &&
                       (mem.read32(0x44200100u) == 0xCAFEBABEu);

    constexpr std::uint32_t kEntry = 0x08800000u;
    const std::uint32_t check_prog[] = {
        0x3C041234u,                                  // lui   $a0, 0x1234
        0x34845678u,                                  // ori   $a0, $a0, 0x5678
        0x7C0418E0u,                                  // wsbw  $v1, $a0 -> 0x78563412
        0x2405FFFCu,                                  // addiu $a1, $zero, -4
        0x0065102Cu,                                  // max   $v0, $v1, $a1 -> 0x78563412
        0x24060009u,                                  // addiu $a2, $zero, 9
        0x44860000u,                                  // mtc1  $a2, $f0
        0x468000A0u,                                  // cvt.s.w $f2, $f0
        0x46001104u,                                  // sqrt.s $f4, $f2 -> 3.0f
        0x4600218Du,                                  // trunc.w.s $f6, $f4 -> 3
        0x44033000u,                                  // mfc1  $v1, $f6 -> 3
        (0x37u << 26) | (6u << 23) | (0u << 16) | 7u, // viim.s S000, 7
        (0x12u << 26) | (3u << 21) | (7u << 16) | 0u, // mfv $a3, S000 -> 7.0f
        0x0000000Du,                                  // break
    };
    for (std::uint32_t i = 0; i < sizeof(check_prog) / sizeof(check_prog[0]); ++i) {
        mem.write32(kEntry + i * 4u, check_prog[i]);
    }

    p5psp::core::AllegrexCpu cpu(mem);
    cpu.reset(kEntry);
    cpu.run(64);

    report.v0 = cpu.state().reg(2u);
    report.cycles = cpu.state().cycles;
    report.cpu_ok = (report.v0 == 0x78563412u);
    report.fpu_vfpu_ok = (cpu.state().reg(3u) == 3u) &&
                         (cpu.state().reg(7u) == std::bit_cast<std::uint32_t>(7.0f));
    report.hle_ge_ok = run_ge_self_check(mem);
    report.bus_faults = mem.bus_fault_count();

    char loader_msg[160]{};
    report.loader_ok = run_builtin_elf_demo(loader_msg, sizeof(loader_msg));

    char msg[320];
    std::snprintf(msg,
                  sizeof(msg),
                  "Self-test: ready=%d mir=%d cpu=%d vfpu=%d ldr=%d ge=%d v0=0x%08x cycles=%llu faults=%llu",
                  report.memory_ready ? 1 : 0,
                  report.mirror_ok ? 1 : 0,
                  report.cpu_ok ? 1 : 0,
                  report.fpu_vfpu_ok ? 1 : 0,
                  report.loader_ok ? 1 : 0,
                  report.hle_ge_ok ? 1 : 0,
                  report.v0,
                  static_cast<unsigned long long>(report.cycles),
                  static_cast<unsigned long long>(report.bus_faults));
    p5psp::platform::log_info(msg);
    return report;
}

bool ends_with_ci(std::string_view s, std::string_view suffix) noexcept {
    if (s.size() < suffix.size()) {
        return false;
    }
    const std::size_t off = s.size() - suffix.size();
    for (std::size_t i = 0u; i < suffix.size(); ++i) {
        const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(s[off + i])));
        const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i])));
        if (a != b) {
            return false;
        }
    }
    return true;
}

// Exact SWAR 50/50 RGBA8888 channel blend (zero cross-channel carry/borrow, forces A=0xFF).
[[nodiscard]] inline std::uint32_t mix50(std::uint32_t a, std::uint32_t b) noexcept {
    return ((a | b) - (((a ^ b) & 0xFEFEFEFEu) >> 1)) | 0xFF000000u;
}

// Exact SWAR 75/25 RGBA8888 blend favoring `a`.
[[nodiscard]] inline std::uint32_t mix75_25(std::uint32_t a, std::uint32_t b) noexcept {
    return mix50(a, mix50(a, b));
}

void expand_row_4x_bilinear(const std::uint32_t* src480, std::uint32_t* dst1920) noexcept {
    for (std::uint32_t sx = 0u; sx < 480u; ++sx) {
        const std::uint32_t c0 = src480[sx];
        const std::uint32_t c1 = src480[(sx + 1u < 480u) ? (sx + 1u) : 479u];
        const std::uint32_t base = sx * 4u;
        if (c0 == c1) {
            dst1920[base + 0u] = c0;
            dst1920[base + 1u] = c0;
            dst1920[base + 2u] = c0;
            dst1920[base + 3u] = c0;
        } else {
            const std::uint32_t m = mix50(c0, c1);
            dst1920[base + 0u] = c0;
            dst1920[base + 1u] = mix50(c0, m);
            dst1920[base + 2u] = m;
            dst1920[base + 3u] = mix50(c1, m);
        }
    }
}

// Fast 4x smooth bilinear fullscreen blitter: maps PSP rows y=1..270 -> 1920x1080 via 64-byte WC 4x4 cache-line bursts.
void blit_psp_4x_fullscreen_smooth(std::uint32_t* ps5_fb,
                                   const p5psp::core::PspMemory& mem,
                                   const p5psp::hle::DisplayState& disp) noexcept {
    auto* bytes = reinterpret_cast<std::uint8_t*>(ps5_fb);
    p5psp::gpu::PspGe::render_row_to_rgba480(
        mem, disp.framebuf_addr, disp.buffer_width, disp.pixel_format, 1u, g_row_pair[0].data());
    expand_row_4x_bilinear(g_row_pair[0].data(), g_hrow_4x[0].data());

    for (std::uint32_t sy = 0u; sy < 270u; ++sy) {
        const std::uint32_t cur_slot = sy & 1u;
        const std::uint32_t nxt_slot = cur_slot ^ 1u;
        const std::uint32_t nxt_psp_y = (sy + 2u < p5psp::gpu::PspGe::kScreenHeight)
                                            ? (sy + 2u)
                                            : (p5psp::gpu::PspGe::kScreenHeight - 1u);
        p5psp::gpu::PspGe::render_row_to_rgba480(
            mem, disp.framebuf_addr, disp.buffer_width, disp.pixel_format, nxt_psp_y, g_row_pair[nxt_slot].data());
        expand_row_4x_bilinear(g_row_pair[nxt_slot].data(), g_hrow_4x[nxt_slot].data());

        const std::uint32_t* r0_src = g_row_pair[cur_slot].data();
        const std::uint32_t* r1_src = g_row_pair[nxt_slot].data();
        const std::uint32_t* h0 = g_hrow_4x[cur_slot].data();
        const std::uint32_t* h1 = g_hrow_4x[nxt_slot].data();

        const unsigned dst_y = sy * 4u;
        const std::uint32_t yb = y_tile_blk(dst_y);
        const std::uint32_t yx = y_tile_xor(dst_y);
        for (std::uint32_t sx = 0u; sx < 480u; ++sx) {
            const unsigned dst_x = sx * 4u;
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[dst_x] + (yx ^ g_x_xor[dst_x]));
            auto* block = reinterpret_cast<std::uint32_t*>(bytes + off);

            const std::uint32_t nx = (sx + 1u < 480u) ? (sx + 1u) : 479u;
            const std::uint32_t c00 = r0_src[sx];
            if (c00 == r0_src[nx] && c00 == r1_src[sx] && c00 == r1_src[nx]) {
                for (unsigned k = 0u; k < 16u; ++k) {
                    block[k] = c00;
                }
                continue;
            }

            // Inside every aligned 4x4 RDNA2 tile cache line, block[dy*4 + dx] is exact row-major (dx, dy).
            for (unsigned dx = 0u; dx < 4u; ++dx) {
                const std::uint32_t top = h0[dst_x + dx];
                const std::uint32_t bot = h1[dst_x + dx];
                if (top == bot) {
                    block[0u + dx] = top;
                    block[4u + dx] = top;
                    block[8u + dx] = top;
                    block[12u + dx] = top;
                } else {
                    const std::uint32_t mid = mix50(top, bot);
                    block[0u + dx] = top;
                    block[4u + dx] = mix50(top, mid);
                    block[8u + dx] = mid;
                    block[12u + dx] = mix50(bot, mid);
                }
            }
        }
    }
}

enum class RenderMode : std::uint8_t {
    Hd15x = 0u,     // 720x408 HD
    Hd2x = 1u,      // 960x544 HD
    Native1x = 2u,  // 480x272 1x
    Hd4x = 3u,      // 1920x1088 Native PS5 1080p RDNA2 Hardware GE!
};

void apply_audio_filter(p5psp::hle::PspHleKernel& hle, std::uint8_t mode) noexcept {
    switch (mode) {
        case 0u: hle.set_audio_filter_mode(p5psp::hle::AudioFilterMode::Standard); break;
        case 2u: hle.set_audio_filter_mode(p5psp::hle::AudioFilterMode::CubicWide); break;
        default: hle.set_audio_filter_mode(p5psp::hle::AudioFilterMode::Cubic); break;
    }
}

void apply_render_mode(p5psp::gpu::PspGe& ge, RenderMode mode) noexcept {
    ge.set_hd_enabled(true);
    switch (mode) {
        case RenderMode::Hd15x: (void)ge.set_hd_scale(3u, 2u); break;
        case RenderMode::Hd2x: (void)ge.set_hd_scale(2u, 1u); break;
        case RenderMode::Native1x: (void)ge.set_hd_scale(1u, 1u); break;
        case RenderMode::Hd4x:
            // Locked 60 FPS 4x HD (1920x1088) internal rendering, presented natively to 4K (3840x2160) VideoOut via RDNA2.
            (void)ge.set_hd_scale(4u, 1u);
            break;
    }
}

const char* render_mode_tag(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "HD1.5X";
        case RenderMode::Hd2x: return "HD2X";
        case RenderMode::Native1x: return "1XPAR";
        case RenderMode::Hd4x: return g_is_4k_videoout ? "4X->4K" : "HD4X";
    }
    return "HD4X";
}

struct HdBlitJob {
    std::uint8_t* ps5_bytes = nullptr;
    const std::uint32_t* hd_pixels = nullptr;
};

// Parallel 16-strip 2x HD (960x544) -> 1080p (1920x1080) tiled blitter via 64-byte WC 4x4 cache-line bursts.
// Maps centered 960x540 HD rows (hy = 2..541) exactly 2x -> 1920x1080 across Zen 2 worker threads.
void blit_hd_2x_1080p_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const HdBlitJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const std::uint32_t* const hd = job->hd_pixels;
    const std::uint32_t ty0 = strip * 17u;
    const std::uint32_t ty1 = (ty0 + 17u < 270u) ? (ty0 + 17u) : 270u;

    for (std::uint32_t ty = ty0; ty < ty1; ++ty) {
        const std::uint32_t hy = 2u + ty * 2u;
        const std::uint32_t* const r0 = hd + hy * p5psp::gpu::PspGe::kHdWidth;
        const std::uint32_t* const r1 = r0 + p5psp::gpu::PspGe::kHdWidth;
        const unsigned dst_y = ty * 4u;
        const std::uint32_t yb = y_tile_blk(dst_y);
        const std::uint32_t yx = y_tile_xor(dst_y);

        for (std::uint32_t tx = 0u; tx < 480u; ++tx) {
            const unsigned dst_x = tx * 4u;
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[dst_x] + (yx ^ g_x_xor[dst_x]));
            auto* block = reinterpret_cast<std::uint32_t*>(bytes + off);
            const std::uint32_t hx = tx * 2u;
            const std::uint32_t c00 = r0[hx] | 0xFF000000u;
            const std::uint32_t c10 = r0[hx + 1u] | 0xFF000000u;
            const std::uint32_t c01 = r1[hx] | 0xFF000000u;
            const std::uint32_t c11 = r1[hx + 1u] | 0xFF000000u;
            block[0] = c00; block[1] = c00; block[2] = c10; block[3] = c10;
            block[4] = c00; block[5] = c00; block[6] = c10; block[7] = c10;
            block[8] = c01; block[9] = c01; block[10] = c11; block[11] = c11;
            block[12] = c01; block[13] = c01; block[14] = c11; block[15] = c11;
        }
    }
}

// Parallel 16-strip 1.5x HD (720x408) -> 1080p (1920x1080) tiled blitter via 3->8 symmetric SWAR interpolation
// in aligned 4x4 RDNA2 cache-line bursts. Maps centered 720x405 rows (hy = 1..405) exactly 8/3x -> 1920x1080.
void blit_hd_15x_1080p_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const HdBlitJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const std::uint32_t* const hd = job->hd_pixels;
    const std::uint32_t g0 = (strip * 135u) / 16u;
    const std::uint32_t g1 = ((strip + 1u) * 135u) / 16u;

    auto expand3to8 = [](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t out[8]) noexcept {
        out[0] = a;
        out[1] = a;
        out[2] = (a == b) ? a : mix50(a, b);
        out[3] = (a == b) ? b : mix75_25(b, a);
        out[4] = (b == c) ? b : mix75_25(b, c);
        out[5] = (b == c) ? c : mix50(b, c);
        out[6] = c;
        out[7] = c;
    };

    for (std::uint32_t g = g0; g < g1; ++g) {
        const std::uint32_t hy = 1u + g * 3u;
        const std::uint32_t* const r0 = hd + hy * p5psp::gpu::PspGe::kHdWidth;
        const std::uint32_t* const r1 = r0 + p5psp::gpu::PspGe::kHdWidth;
        const std::uint32_t* const r2 = r1 + p5psp::gpu::PspGe::kHdWidth;

        const unsigned dst_y0 = g * 8u;
        const unsigned dst_y1 = dst_y0 + 4u;
        const std::uint32_t yb0 = y_tile_blk(dst_y0);
        const std::uint32_t yx0 = y_tile_xor(dst_y0);
        const std::uint32_t yb1 = y_tile_blk(dst_y1);
        const std::uint32_t yx1 = y_tile_xor(dst_y1);

        for (std::uint32_t gx = 0u; gx < 240u; ++gx) {
            const std::uint32_t sx = gx * 3u;
            const std::uint32_t a0 = r0[sx + 0u] | 0xFF000000u;
            const std::uint32_t b0 = r0[sx + 1u] | 0xFF000000u;
            const std::uint32_t c0 = r0[sx + 2u] | 0xFF000000u;
            const std::uint32_t a1 = r1[sx + 0u] | 0xFF000000u;
            const std::uint32_t b1 = r1[sx + 1u] | 0xFF000000u;
            const std::uint32_t c1 = r1[sx + 2u] | 0xFF000000u;
            const std::uint32_t a2 = r2[sx + 0u] | 0xFF000000u;
            const std::uint32_t b2 = r2[sx + 1u] | 0xFF000000u;
            const std::uint32_t c2 = r2[sx + 2u] | 0xFF000000u;

            const unsigned dst_x0 = gx * 8u;
            const unsigned dst_x1 = dst_x0 + 4u;
            auto* top0 = reinterpret_cast<std::uint32_t*>(
                bytes + static_cast<std::size_t>(yb0 + g_x_blk[dst_x0] + (yx0 ^ g_x_xor[dst_x0])));
            auto* top1 = reinterpret_cast<std::uint32_t*>(
                bytes + static_cast<std::size_t>(yb0 + g_x_blk[dst_x1] + (yx0 ^ g_x_xor[dst_x1])));
            auto* bot0 = reinterpret_cast<std::uint32_t*>(
                bytes + static_cast<std::size_t>(yb1 + g_x_blk[dst_x0] + (yx1 ^ g_x_xor[dst_x0])));
            auto* bot1 = reinterpret_cast<std::uint32_t*>(
                bytes + static_cast<std::size_t>(yb1 + g_x_blk[dst_x1] + (yx1 ^ g_x_xor[dst_x1])));

            if (a0 == b0 && a0 == c0 && a0 == a1 && a0 == b1 && a0 == c1 && a0 == a2 && a0 == b2 && a0 == c2) {
                for (unsigned k = 0u; k < 16u; ++k) top0[k] = a0;
                for (unsigned k = 0u; k < 16u; ++k) top1[k] = a0;
                for (unsigned k = 0u; k < 16u; ++k) bot0[k] = a0;
                for (unsigned k = 0u; k < 16u; ++k) bot1[k] = a0;
                continue;
            }

            std::uint32_t h0[8];
            std::uint32_t h1[8];
            std::uint32_t h2[8];
            expand3to8(a0, b0, c0, h0);
            expand3to8(a1, b1, c1, h1);
            expand3to8(a2, b2, c2, h2);

            for (unsigned dx = 0u; dx < 4u; ++dx) {
                const std::uint32_t u0 = h0[dx];
                const std::uint32_t u1 = h1[dx];
                top0[0u + dx] = u0;
                top0[4u + dx] = u0;
                top0[8u + dx] = (u0 == u1) ? u0 : mix50(u0, u1);
                top0[12u + dx] = (u0 == u1) ? u1 : mix75_25(u1, u0);
            }
            for (unsigned dx = 0u; dx < 4u; ++dx) {
                const std::uint32_t u0 = h0[4u + dx];
                const std::uint32_t u1 = h1[4u + dx];
                top1[0u + dx] = u0;
                top1[4u + dx] = u0;
                top1[8u + dx] = (u0 == u1) ? u0 : mix50(u0, u1);
                top1[12u + dx] = (u0 == u1) ? u1 : mix75_25(u1, u0);
            }
            for (unsigned dx = 0u; dx < 4u; ++dx) {
                const std::uint32_t u1 = h1[dx];
                const std::uint32_t u2 = h2[dx];
                bot0[0u + dx] = (u1 == u2) ? u1 : mix75_25(u1, u2);
                bot0[4u + dx] = (u1 == u2) ? u2 : mix50(u1, u2);
                bot0[8u + dx] = u2;
                bot0[12u + dx] = u2;
            }
            for (unsigned dx = 0u; dx < 4u; ++dx) {
                const std::uint32_t u1 = h1[4u + dx];
                const std::uint32_t u2 = h2[4u + dx];
                bot1[0u + dx] = (u1 == u2) ? u1 : mix75_25(u1, u2);
                bot1[4u + dx] = (u1 == u2) ? u2 : mix50(u1, u2);
                bot1[8u + dx] = u2;
                bot1[12u + dx] = u2;
            }
        }
    }
}

// Parallel 16-strip 1x (480x272 parallel HD buffer) -> 1080p (1920x1080) tiled blitter via 4x4 WC bursts.
void blit_hd_1x_1080p_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const HdBlitJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const std::uint32_t* const hd = job->hd_pixels;
    const std::uint32_t sy0 = (strip * 270u) / 16u;
    const std::uint32_t sy1 = ((strip + 1u) * 270u) / 16u;

    for (std::uint32_t sy = sy0; sy < sy1; ++sy) {
        const std::uint32_t* const r0 = hd + (sy + 1u) * p5psp::gpu::PspGe::kHdWidth;
        const unsigned dst_y = sy * 4u;
        const std::uint32_t yb = y_tile_blk(dst_y);
        const std::uint32_t yx = y_tile_xor(dst_y);

        for (std::uint32_t sx = 0u; sx < 480u; ++sx) {
            const unsigned dst_x = sx * 4u;
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[dst_x] + (yx ^ g_x_xor[dst_x]));
            auto* block = reinterpret_cast<std::uint32_t*>(bytes + off);
            const std::uint32_t c = r0[sx] | 0xFF000000u;
            for (unsigned k = 0u; k < 16u; ++k) {
                block[k] = c;
            }
        }
    }
}

void blit_hd_to_1080p_parallel(std::uint32_t* ps5_fb, const std::uint32_t* hd_pixels, std::uint32_t hd_w) noexcept {
    HdBlitJob job{reinterpret_cast<std::uint8_t*>(ps5_fb), hd_pixels};
    if (hd_w == 960u) {
        p5psp::platform::parallel_for(16u, &blit_hd_2x_1080p_worker, &job);
    } else if (hd_w == 720u) {
        p5psp::platform::parallel_for(16u, &blit_hd_15x_1080p_worker, &job);
    } else {
        p5psp::platform::parallel_for(16u, &blit_hd_1x_1080p_worker, &job);
    }
}

void blit_linear_1080p_to_ps5_tiled_parallel(std::uint32_t* ps5_fb, const std::uint32_t* linear_src) noexcept;

void present_ui_linear_to_videoout(std::uint32_t* back_ptr, const std::uint32_t* linear_1080p) noexcept {
    if (g_rdna2_gpu.ready() && g_rdna2_gpu.blit_ui_linear_to_ps5_tiled(back_ptr, linear_1080p)) {
        return;
    }
    blit_linear_1080p_to_ps5_tiled_parallel(back_ptr, linear_1080p);
    flush_range_parallel(back_ptr, kActiveFrameBytes);
}

// Capture a clean 480x272 PNG screenshot from the live RDNA2-tiled PS5 VideoOut buffer (1080p or 4K).
bool capture_gameplay_screenshot(const std::uint32_t* front_tiled,
                                 const char* disc_id,
                                 char* out_name,
                                 std::size_t out_cap) noexcept {
    if (!g_os || !front_tiled) return false;
    const auto* src_bytes = reinterpret_cast<const std::uint8_t*>(front_tiled);
    for (std::uint32_t sy = 0u; sy < ConsoleOsRuntime::kShotH; ++sy) {
        const unsigned y = (sy * g_video_h) / ConsoleOsRuntime::kShotH;
        for (std::uint32_t sx = 0u; sx < ConsoleOsRuntime::kShotW; ++sx) {
            const unsigned x = (sx * g_video_w) / ConsoleOsRuntime::kShotW;
            const std::size_t off = ps5_tiled_byte_offset_live(x, y);
            g_os->shot_capture_rgba[sy * ConsoleOsRuntime::kShotW + sx] =
                (*reinterpret_cast<const std::uint32_t*>(src_bytes + off)) | 0xFF000000u;
        }
    }
    const std::size_t png_len = p5psp::core::encode_png_rgb24(g_os->shot_capture_rgba,
                                                              ConsoleOsRuntime::kShotW,
                                                              ConsoleOsRuntime::kShotH,
                                                              ConsoleOsRuntime::kShotW,
                                                              g_os->shot_png_buf,
                                                              ConsoleOsRuntime::kShotPngCap);
    if (png_len == 0u) return false;

    char key[32]{};
    p5psp::core::sanitize_config_key(disc_id, key, sizeof(key));
    char dir[256]{};
    std::snprintf(dir, sizeof(dir), "%s/screenshots", p5psp::platform::persistent_root_dir());
    (void)p5psp::platform::make_directory_recursive(dir);

    char path[320]{};
    for (unsigned idx = 1u; idx <= 999u; ++idx) {
        std::snprintf(path, sizeof(path), "%s/%s_%03u.png", dir, key, idx);
        if (!p5psp::platform::file_stat(path)) {
            if (p5psp::platform::write_file_atomic(path, g_os->shot_png_buf, png_len)) {
                if (out_name && out_cap > 0u) {
                    std::snprintf(out_name, out_cap, "%s_%03u.png", key, idx);
                }
                return true;
            }
            return false;
        }
    }
    return false;
}

// 60 fps Frosted-Glass PS5 Control Center In-Game Overlay (replaces legacy bitmap pause box).
// Returns true if user chose "Return to P5PSP Home".
bool run_ingame_pause_overlay(int video,
                              std::uint32_t* frame0,
                              std::uint32_t* frame1,
                              std::uint32_t& active_buf,
                              std::int64_t& flip_arg,
                              p5psp::core::PspMemory& mem,
                              p5psp::core::AllegrexCpu& cpu,
                              const char* title,
                              const char* disc_id,
                              p5psp::core::GameConfig& game_cfg,
                              bool& fullscreen_4x,
                              RenderMode& render_mode,
                              const p5psp::ui::PerfHudTelemetry& perf) noexcept {
    if (!g_os) return false;
    p5psp::platform::clear_audio_queue();
    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(255u, 168u, 42u);

    // Freeze & blur the live currently-displayed PS5 VideoOut gameplay frame!
    (void)frame0;
    (void)frame1;
    // Wait for any pending flip to land before reading the frozen live gameplay front buffer.
    for (int tries = 0; tries < 4 && sceVideoOutIsFlipPending(video) > 0; ++tries) {
        (void)sceVideoOutWaitVblank(video);
    }
    std::uint32_t* const frozen_front = g_video_frames[active_buf % kVideoBufCount];
    bool blur_ready = false;
    if (g_rdna2_gpu.ready()) {
        blur_ready = g_rdna2_gpu.build_frosted_backdrop_blur(frozen_front, /*src_is_tiled=*/true);
    }

    p5psp::ui::UiCanvas cc_canvas{};
    cc_canvas.attach(g_os->ui_shadow_fb, kFrameWidth, kFrameHeight, p5psp::ui::SurfaceLayout::LinearRgba8);
    if (blur_ready) {
        cc_canvas.attach_blur_backdrop(g_rdna2_gpu.ui_blur_fb(),
                                       p5psp::platform::Ps5Rdna2Gpu::kBlurWidth,
                                       p5psp::platform::Ps5Rdna2Gpu::kBlurHeight);
    } else {
        // CPU fallback blur directly from tiled gameplay frame
        p5psp::ui::UiCanvas src_view{};
        src_view.attach(frozen_front, kFrameWidth, kFrameHeight, p5psp::ui::SurfaceLayout::Ps5TiledRgba8);
        src_view.compute_frosted_blur_cpu(g_os->ui_blur_fallback, g_os->ui_blur_tmp);
        cc_canvas.attach_blur_backdrop(g_os->ui_blur_fallback, 960u, 540u);
    }

    g_os->control_center.open(title, disc_id, game_cfg, perf);
    for (std::uint8_t s = 0u; s < p5psp::core::kSaveStateSlotCount; ++s) {
        p5psp::core::SaveStateSlotInfo sinfo{};
        g_os->control_center.set_slot_occupied(s, p5psp::core::probe_save_state_slot(disc_id, s, sinfo));
    }
    auto sync_cc_cheats = [&]() noexcept {
        const bool mp_locked = (g_adhoc_hub.current_room_id() != 0u && !g_adhoc_hub.current_room_allows_cheats());
        const std::uint8_t idx = g_os->control_center.selected_cheat_index();
        const auto* cur = g_cheats.cheat(idx);
        g_os->control_center.set_cheat_info(g_cheats.cheat_count(),
                                            g_cheats.enabled_count(),
                                            cur ? cur->name : nullptr,
                                            cur ? cur->enabled : false,
                                            mp_locked);
    };
    sync_cc_cheats();
    g_os->sfx.play(p5psp::ui::UiSound::OverlayOpen);

    std::uint32_t test_rumble_frames = 0u;
    bool exit_to_launcher = false;

    for (;;) {
        const auto pad = p5psp::platform::poll_pad();
        if (test_rumble_frames > 0u) {
            --test_rumble_frames;
            if (test_rumble_frames == 0u) {
                p5psp::platform::set_pad_vibration(0u, 0u);
            }
        }

        const auto st = g_os->control_center.update_60hz(pad, game_cfg, &g_os->sfx);
        // Always lock to maximum HD 4X resolution & fullscreen output.
        game_cfg.render_mode = 3u;
        game_cfg.fullscreen_zoom = 1u;
        render_mode = RenderMode::Hd4x;
        fullscreen_4x = true;
        if (st.audio_filter_changed) {
            apply_audio_filter(g_hle, game_cfg.audio_filter);
        }
        if (st.rumble_test_pulse > 0u) {
            p5psp::platform::set_pad_vibration(st.rumble_test_pulse, 0u);
            test_rumble_frames = 8u;
        }
        if (st.config_changed) {
            (void)p5psp::core::save_game_config(disc_id, game_cfg);
        }

        if (st.action == p5psp::ui::ControlCenterAction::ResumeGame) {
            exit_to_launcher = false;
            break;
        } else if (st.action == p5psp::ui::ControlCenterAction::ReturnToHome) {
            exit_to_launcher = true;
            break;
        } else if (st.action == p5psp::ui::ControlCenterAction::CaptureScreenshot) {
            char shot_name[64]{};
            if (capture_gameplay_screenshot(frozen_front, disc_id, shot_name, sizeof(shot_name))) {
                char msg[96];
                std::snprintf(msg, sizeof(msg), "Captured Screenshot -> %s", shot_name);
                g_os->control_center.set_status_message(msg, p5psp::ui::theme::kAccentEmerald);
            } else {
                g_os->control_center.set_status_message("Screenshot capture failed", p5psp::ui::theme::kAccentRose);
            }
        } else if (st.action == p5psp::ui::ControlCenterAction::SaveState) {
            // Capture 160x90 RGBA thumbnail directly from the frozen live PS5 frame (1080p or 4K)!
            const auto* src_bytes = reinterpret_cast<const std::uint8_t*>(frozen_front);
            for (std::uint32_t ty = 0u; ty < p5psp::core::kSaveStateThumbH; ++ty) {
                const unsigned y = (ty * g_video_h) / p5psp::core::kSaveStateThumbH;
                for (std::uint32_t tx = 0u; tx < p5psp::core::kSaveStateThumbW; ++tx) {
                    const unsigned x = (tx * g_video_w) / p5psp::core::kSaveStateThumbW;
                    const std::size_t off = ps5_tiled_byte_offset_live(x, y);
                    g_os->state_capture_thumb[ty * p5psp::core::kSaveStateThumbW + tx] =
                        (*reinterpret_cast<const std::uint32_t*>(src_bytes + off)) | 0xFF000000u;
                }
            }
            const bool saved = p5psp::core::save_state_to_slot(
                disc_id, title, st.state_slot, mem, cpu, g_hle, g_os->state_capture_thumb);
            char msg[96];
            if (saved) {
                g_os->control_center.set_slot_occupied(st.state_slot, true);
                std::snprintf(msg, sizeof(msg), "Saved Instant State -> Slot %u", static_cast<unsigned>(st.state_slot + 1u));
                g_os->control_center.set_status_message(msg, p5psp::ui::theme::kAccentEmerald);
            } else {
                std::snprintf(msg, sizeof(msg), "Failed to save state to Slot %u", static_cast<unsigned>(st.state_slot + 1u));
                g_os->control_center.set_status_message(msg, p5psp::ui::theme::kAccentRose);
            }
            p5psp::platform::log_info(msg);
        } else if (st.action == p5psp::ui::ControlCenterAction::LoadState) {
            if (p5psp::core::load_state_from_slot(disc_id, st.state_slot, mem, cpu, g_hle)) {
                char msg[96];
                std::snprintf(msg, sizeof(msg), "Loaded Instant State <- Slot %u", static_cast<unsigned>(st.state_slot + 1u));
                p5psp::platform::log_info(msg);
                exit_to_launcher = false;
                break;
            } else {
                g_os->control_center.set_status_message("Failed to load save state", p5psp::ui::theme::kAccentRose);
            }
        } else if (st.action == p5psp::ui::ControlCenterAction::ExportBackup) {
            char dst[128]{};
            const std::size_t n = p5psp::core::export_persistent_backup(nullptr, dst, sizeof(dst));
            char msg[160];
            std::snprintf(msg, sizeof(msg), "Exported %zu files -> %s", n, dst);
            g_os->control_center.set_status_message(msg, p5psp::ui::theme::kAccentEmerald);
            p5psp::platform::log_info(msg);
        } else if (st.action == p5psp::ui::ControlCenterAction::ToggleCheat) {
            if (g_cheats.toggle_cheat(st.cheat_index, true)) {
                const auto* cur = g_cheats.cheat(st.cheat_index);
                char msg[96];
                std::snprintf(msg, sizeof(msg), "Cheat %s (Saved): %s",
                              (cur && cur->enabled) ? "ON" : "OFF",
                              cur ? cur->name : "Code");
                g_os->control_center.set_status_message(msg,
                    (cur && cur->enabled) ? p5psp::ui::theme::kAccentEmerald : p5psp::ui::theme::kAccentAmber);
                p5psp::platform::log_info(msg);
            }
        }
        sync_cc_cheats();

        // Render Control Center at silky 60 fps into shadow FB -> back VideoOut buffer
        g_os->control_center.render(cc_canvas, g_os->font, game_cfg);
        wait_until_flip_complete(video);
        const std::uint32_t back_buf = (active_buf + 1u) % static_cast<std::uint32_t>(kVideoBufCount);
        std::uint32_t* back_ptr = g_video_frames[back_buf];
        present_ui_linear_to_videoout(back_ptr, g_os->ui_shadow_fb);
        if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
            active_buf = back_buf;
        }
        (void)sceVideoOutWaitVblank(video);
    }

    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::clear_audio_queue();
    for (int i = 0; i < 15; ++i) {
        const auto p = p5psp::platform::poll_pad();
        if ((p.buttons & (p5psp::platform::kPadCross | p5psp::platform::kPadCircle |
                          p5psp::platform::kPadTouchPad)) == 0u) {
            break;
        }
        (void)sceVideoOutWaitVblank(video);
    }
    if (!exit_to_launcher) {
        p5psp::platform::set_pad_lightbar(32u, 210u, 120u);
    }
    return exit_to_launcher;
}

struct InGameDialogCtx {
    int video = -1;
    std::uint32_t* frame0 = nullptr;
    std::uint32_t* frame1 = nullptr;
    std::uint32_t* active_buf = nullptr;
    std::int64_t* flip_arg = nullptr;
    const char* game_title = nullptr;
};

void wait_dialog_release(int video) noexcept {
    for (int i = 0; i < 18; ++i) {
        const auto p = p5psp::platform::poll_pad();
        if ((p.buttons & (p5psp::platform::kPadCross | p5psp::platform::kPadCircle |
                          p5psp::platform::kPadOptions | p5psp::platform::kPadSquare)) == 0u) {
            break;
        }
        (void)sceVideoOutWaitVblank(video);
    }
}

bool ps5_in_game_osk_dialog(const char* prompt_title,
                            const char* initial_text,
                            char* out_text,
                            std::size_t out_cap,
                            void* user_data) noexcept {
    auto* ctx = static_cast<InGameDialogCtx*>(user_data);
    if (!ctx || !g_os || !out_text || out_cap == 0u) return true;

    static constexpr const char* kRowsUpper[4] = {
        "1234567890",
        "QWERTYUIOP",
        "ASDFGHJKL_",
        "ZXCVBNM-<+",
    };
    static constexpr const char* kRowsLower[4] = {
        "1234567890",
        "qwertyuiop",
        "asdfghjkl_",
        "zxcvbnm-<+",
    };

    char buf[28]{};
    if (initial_text && initial_text[0] != '\0') {
        std::snprintf(buf, sizeof(buf), "%s", initial_text);
    }
    std::uint8_t row = 1u;
    std::uint8_t col = 0u;
    bool upper = true;
    std::uint32_t prev_b = p5psp::platform::poll_pad().buttons;
    std::uint32_t tick = 0u;
    bool accepted = false;

    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(58u, 114u, 255u);
    wait_dialog_release(ctx->video);
    prev_b = p5psp::platform::poll_pad().buttons;

    p5psp::ui::UiCanvas canvas{};
    canvas.attach(g_os->ui_shadow_fb, kFrameWidth, kFrameHeight, p5psp::ui::SurfaceLayout::LinearRgba8);

    for (;;) {
        const auto pad = p5psp::platform::poll_pad();
        const std::uint32_t pressed = pad.buttons & ~prev_b;
        prev_b = pad.buttons;

        if ((pressed & p5psp::platform::kPadCircle) != 0u) {
            accepted = false;
            g_os->sfx.play(p5psp::ui::UiSound::OverlayClose);
            break;
        }
        if ((pressed & p5psp::platform::kPadLeft) != 0u) {
            col = (col == 0u) ? 9u : static_cast<std::uint8_t>(col - 1u);
            g_os->sfx.play(p5psp::ui::UiSound::Move);
        } else if ((pressed & p5psp::platform::kPadRight) != 0u) {
            col = static_cast<std::uint8_t>((col + 1u) % 10u);
            g_os->sfx.play(p5psp::ui::UiSound::Move);
        } else if ((pressed & p5psp::platform::kPadUp) != 0u) {
            row = (row == 0u) ? 3u : static_cast<std::uint8_t>(row - 1u);
            g_os->sfx.play(p5psp::ui::UiSound::Move);
        } else if ((pressed & p5psp::platform::kPadDown) != 0u) {
            row = static_cast<std::uint8_t>((row + 1u) % 4u);
            g_os->sfx.play(p5psp::ui::UiSound::Move);
        } else if ((pressed & p5psp::platform::kPadSquare) != 0u) {
            const std::size_t n = std::strlen(buf);
            if (n > 0u) buf[n - 1u] = '\0';
            g_os->sfx.play(p5psp::ui::UiSound::Back);
        } else if ((pressed & p5psp::platform::kPadTriangle) != 0u) {
            upper = !upper;
            g_os->sfx.play(p5psp::ui::UiSound::Move);
        } else if ((pressed & (p5psp::platform::kPadCross | p5psp::platform::kPadOptions)) != 0u) {
            const char ch = (upper ? kRowsUpper : kRowsLower)[row][col];
            if ((pressed & p5psp::platform::kPadOptions) != 0u || ch == '+') {
                if (buf[0] != '\0') {
                    accepted = true;
                    g_os->sfx.play(p5psp::ui::UiSound::Confirm);
                    break;
                }
                g_os->sfx.play(p5psp::ui::UiSound::Bump);
            } else if (ch == '<') {
                const std::size_t n = std::strlen(buf);
                if (n > 0u) buf[n - 1u] = '\0';
                g_os->sfx.play(p5psp::ui::UiSound::Back);
            } else {
                const std::size_t n = std::strlen(buf);
                if (n + 1u < sizeof(buf) && n + 1u < out_cap && n < 16u) {
                    buf[n] = (ch == '_') ? ' ' : ch;
                    buf[n + 1u] = '\0';
                    g_os->sfx.play(p5psp::ui::UiSound::Confirm);
                } else {
                    g_os->sfx.play(p5psp::ui::UiSound::Bump);
                }
            }
        }
        g_os->sfx.tick_60hz();

        canvas.fill_rect(0, 0, kFrameWidth, kFrameHeight, p5psp::ui::rgba(8, 11, 18, 255));
        constexpr std::int32_t kW = 940;
        constexpr std::int32_t kH = 540;
        constexpr std::int32_t kX = (kFrameWidth - kW) / 2;
        constexpr std::int32_t kY = (kFrameHeight - kH) / 2;
        canvas.draw_drop_shadow(kX, kY, kW, kH, 24, 18, 160u);
        canvas.fill_rounded_rect(kX, kY, kW, kH, 24, p5psp::ui::rgba(19, 24, 36, 248));
        canvas.stroke_rounded_rect(kX, kY, kW, kH, 24, 1, p5psp::ui::rgba(255, 255, 255, 52));

        g_os->font.draw_text(canvas, kX + 38, kY + 28,
                             (prompt_title && prompt_title[0]) ? prompt_title : "Enter Name",
                             p5psp::ui::FontSize::Heading, p5psp::ui::theme::kTextPrimary);
        if (ctx->game_title && ctx->game_title[0]) {
            g_os->font.draw_text_ellipsis(canvas, kX + 38, kY + 64, kW - 76, ctx->game_title,
                                          p5psp::ui::FontSize::Caption, p5psp::ui::theme::kTextSecondary, true);
        }

        canvas.fill_rounded_rect(kX + 38, kY + 96, kW - 76, 62, 14, p5psp::ui::rgba(9, 12, 18, 250));
        canvas.stroke_rounded_rect(kX + 38, kY + 96, kW - 76, 62, 14, 2, p5psp::ui::theme::kAccentPsBlue);
        char preview[36];
        std::snprintf(preview, sizeof(preview), "%s%s", buf, ((tick / 20u) & 1u) ? "_" : "");
        g_os->font.draw_text(canvas, kX + 58, kY + 114, preview, p5psp::ui::FontSize::Heading, p5psp::ui::theme::kTextPrimary);

        const char* const* rows = upper ? kRowsUpper : kRowsLower;
        for (std::uint8_t r = 0u; r < 4u; ++r) {
            for (std::uint8_t c = 0u; c < 10u; ++c) {
                const std::int32_t kx = kX + 44 + static_cast<std::int32_t>(c) * 86;
                const std::int32_t ky = kY + 180 + static_cast<std::int32_t>(r) * 72;
                const bool sel = (r == row && c == col);
                const char ch = rows[r][c];
                std::uint32_t fill = sel ? p5psp::ui::theme::kTextPrimary : p5psp::ui::rgba(255, 255, 255, 18);
                if (ch == '+' && !sel) fill = p5psp::ui::with_alpha(p5psp::ui::theme::kAccentPsBlue, 200u);
                canvas.fill_rounded_rect(kx, ky, 78, 60, 12, fill);

                char one[2]{ch == '_' ? ' ' : ch, '\0'};
                const char* lbl = (ch == '<') ? "DEL" : (ch == '+') ? "OK" : (ch == '_') ? "SPC" : one;
                const std::int32_t tw = g_os->font.measure_text(lbl, p5psp::ui::FontSize::BodyBold);
                g_os->font.draw_text(canvas, kx + (78 - tw) / 2, ky + 19, lbl, p5psp::ui::FontSize::BodyBold,
                                     sel ? p5psp::ui::theme::kBgAbyss : p5psp::ui::theme::kTextPrimary);
            }
        }

        std::int32_t bx = kX + 44;
        bx += g_os->font.draw_face_badge(canvas, bx, kY + kH - 52, p5psp::ui::UiIcon::Cross, "Type", p5psp::ui::theme::kTextPrimary);
        bx += g_os->font.draw_face_badge(canvas, bx, kY + kH - 52, p5psp::ui::UiIcon::Square, "Backspace", p5psp::ui::theme::kTextSecondary);
        bx += g_os->font.draw_face_badge(canvas, bx, kY + kH - 52, p5psp::ui::UiIcon::Triangle, upper ? "abc" : "ABC", p5psp::ui::theme::kTextSecondary);
        bx += g_os->font.draw_options_badge(canvas, bx, kY + kH - 52, "Confirm", p5psp::ui::theme::kTextPrimary);
        (void)g_os->font.draw_face_badge(canvas, bx, kY + kH - 52, p5psp::ui::UiIcon::Circle, "Cancel", p5psp::ui::theme::kTextSecondary);

        wait_until_flip_complete(ctx->video);
        const std::uint32_t back_buf = (*ctx->active_buf + 1u) % static_cast<std::uint32_t>(kVideoBufCount);
        std::uint32_t* back_ptr = g_video_frames[back_buf];
        present_ui_linear_to_videoout(back_ptr, g_os->ui_shadow_fb);
        if (sceVideoOutSubmitFlip(ctx->video, static_cast<std::int32_t>(back_buf), 1, (*ctx->flip_arg)++) == 0) {
            *ctx->active_buf = back_buf;
        }
        (void)sceVideoOutWaitVblank(ctx->video);
        ++tick;
    }

    wait_dialog_release(ctx->video);
    p5psp::platform::set_pad_lightbar(32u, 210u, 120u);

    if (accepted) {
        std::snprintf(out_text, out_cap, "%s", buf);
        // Persist the player's chosen username across console restarts until changed!
        std::snprintf(g_os->shell.settings_mut().player_nickname,
                      sizeof(g_os->shell.settings_mut().player_nickname), "%s", buf);
        p5psp::core::ShellProfileConfig prof{};
        g_os->shell.settings().to_profile(prof);
        (void)p5psp::core::save_shell_profile(prof);
    }
    return accepted;
}

bool ps5_in_game_save_picker_dialog(p5psp::hle::HleSavePickerKind kind,
                                    const char* game_name,
                                    const p5psp::hle::HleSaveSlotOption* slots,
                                    std::size_t slot_count,
                                    std::size_t& in_out_selected,
                                    void* user_data) noexcept {
    auto* ctx = static_cast<InGameDialogCtx*>(user_data);
    if (!ctx || !g_os || !slots || slot_count == 0u) return true;

    std::size_t sel = (in_out_selected < slot_count) ? in_out_selected : 0u;
    std::uint32_t prev_b = p5psp::platform::poll_pad().buttons;
    bool confirmed = false;

    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(58u, 114u, 255u);
    wait_dialog_release(ctx->video);
    prev_b = p5psp::platform::poll_pad().buttons;

    p5psp::ui::UiCanvas canvas{};
    canvas.attach(g_os->ui_shadow_fb, kFrameWidth, kFrameHeight, p5psp::ui::SurfaceLayout::LinearRgba8);

    const char* heading = (kind == p5psp::hle::HleSavePickerKind::Save)
                              ? "Save Game Data"
                              : ((kind == p5psp::hle::HleSavePickerKind::Delete) ? "Delete Saved Data" : "Load Saved Data");
    const char* action_lbl = (kind == p5psp::hle::HleSavePickerKind::Save)
                                 ? "Save to Slot"
                                 : ((kind == p5psp::hle::HleSavePickerKind::Delete) ? "Delete Slot" : "Load Save");

    for (;;) {
        const auto pad = p5psp::platform::poll_pad();
        const std::uint32_t pressed = pad.buttons & ~prev_b;
        prev_b = pad.buttons;

        if ((pressed & p5psp::platform::kPadCircle) != 0u) {
            confirmed = false;
            g_os->sfx.play(p5psp::ui::UiSound::Back);
            break;
        }
        if ((pressed & p5psp::platform::kPadUp) != 0u && slot_count > 1u) {
            sel = (sel == 0u) ? (slot_count - 1u) : (sel - 1u);
            g_os->sfx.play(p5psp::ui::UiSound::Move);
        } else if ((pressed & p5psp::platform::kPadDown) != 0u && slot_count > 1u) {
            sel = (sel + 1u) % slot_count;
            g_os->sfx.play(p5psp::ui::UiSound::Move);
        } else if ((pressed & p5psp::platform::kPadCross) != 0u) {
            if (kind == p5psp::hle::HleSavePickerKind::Load && !slots[sel].exists) {
                g_os->sfx.play(p5psp::ui::UiSound::Bump);
            } else {
                confirmed = true;
                g_os->sfx.play(p5psp::ui::UiSound::Confirm);
                break;
            }
        }
        g_os->sfx.tick_60hz();

        canvas.fill_rect(0, 0, kFrameWidth, kFrameHeight, p5psp::ui::rgba(8, 11, 18, 255));
        constexpr std::int32_t kW = 1120;
        constexpr std::int32_t kH = 720;
        constexpr std::int32_t kX = (kFrameWidth - kW) / 2;
        constexpr std::int32_t kY = (kFrameHeight - kH) / 2;
        canvas.draw_drop_shadow(kX, kY, kW, kH, 24, 18, 160u);
        canvas.fill_rounded_rect(kX, kY, kW, kH, 24, p5psp::ui::rgba(19, 24, 36, 248));
        canvas.stroke_rounded_rect(kX, kY, kW, kH, 24, 1, p5psp::ui::rgba(255, 255, 255, 52));

        g_os->font.draw_text(canvas, kX + 42, kY + 32, heading, p5psp::ui::FontSize::Heading, p5psp::ui::theme::kTextPrimary);
        char sub[96];
        std::snprintf(sub, sizeof(sub), "%s  [%s]  -  Select a save slot",
                      (ctx->game_title && ctx->game_title[0]) ? ctx->game_title : "PSP Game",
                      (game_name && game_name[0]) ? game_name : "SAVEDATA");
        g_os->font.draw_text_ellipsis(canvas, kX + 42, kY + 74, kW - 84, sub,
                                      p5psp::ui::FontSize::Body, p5psp::ui::theme::kTextSecondary, true);
        canvas.fill_rect(kX + 42, kY + 114, kW - 84, 1, p5psp::ui::theme::kGlassBorder);

        constexpr std::size_t kMaxVis = 5u;
        const std::size_t first = (sel >= kMaxVis) ? (sel - kMaxVis + 1u) : 0u;
        const std::size_t end = (first + kMaxVis < slot_count) ? (first + kMaxVis) : slot_count;
        for (std::size_t i = first; i < end; ++i) {
            const std::int32_t ry = kY + 136 + static_cast<std::int32_t>(i - first) * 98;
            const bool is_sel = (i == sel);
            canvas.fill_rounded_rect(kX + 42, ry, kW - 84, 84, 16,
                                     is_sel ? p5psp::ui::theme::kGlassFocus : p5psp::ui::rgba(255, 255, 255, 10));
            if (is_sel) {
                canvas.stroke_rounded_rect(kX + 42, ry, kW - 84, 84, 16, 2, p5psp::ui::theme::kFocusRing);
                canvas.fill_pill(kX + 42, ry + 16, 4, 52, p5psp::ui::theme::kAccentPsBlue);
            }

            const auto& s = slots[i];
            char row_title[96];
            if (s.exists) {
                std::snprintf(row_title, sizeof(row_title), "Slot %s  -  %s",
                              s.save_name[0] ? s.save_name : "0000",
                              s.savedata_title[0] ? s.savedata_title : "Saved Data");
            } else {
                std::snprintf(row_title, sizeof(row_title), "Slot %s  -  Empty Slot (New Save)",
                              s.save_name[0] ? s.save_name : "0000");
            }
            g_os->font.draw_text_ellipsis(canvas, kX + 68, ry + 14, kW - 280, row_title,
                                          is_sel ? p5psp::ui::FontSize::BodyBold : p5psp::ui::FontSize::Body,
                                          p5psp::ui::theme::kTextPrimary, true);

            const char* row_det = s.exists
                                      ? (s.detail[0] ? s.detail : "Existing PSP save file ready")
                                      : "No save file in this slot yet";
            g_os->font.draw_text_ellipsis(canvas, kX + 68, ry + 48, kW - 280, row_det,
                                          p5psp::ui::FontSize::Caption, p5psp::ui::theme::kTextSecondary, true);

            char sz_lbl[32];
            if (s.exists) {
                std::snprintf(sz_lbl, sizeof(sz_lbl), "%llu KB",
                              static_cast<unsigned long long>((s.size_bytes + 1023u) / 1024u));
            } else {
                std::snprintf(sz_lbl, sizeof(sz_lbl), "EMPTY");
            }
            const std::int32_t sw = g_os->font.measure_text(sz_lbl, p5psp::ui::FontSize::BodyBold);
            g_os->font.draw_text(canvas, kX + kW - 68 - sw, ry + 28, sz_lbl, p5psp::ui::FontSize::BodyBold,
                                 s.exists ? p5psp::ui::theme::kAccentEmerald : p5psp::ui::theme::kTextMuted);
        }

        std::int32_t bx = kX + 44;
        bx += g_os->font.draw_face_badge(canvas, bx, kY + kH - 54, p5psp::ui::UiIcon::Cross, action_lbl, p5psp::ui::theme::kTextPrimary);
        (void)g_os->font.draw_face_badge(canvas, bx, kY + kH - 54, p5psp::ui::UiIcon::Circle, "Cancel", p5psp::ui::theme::kTextSecondary);

        wait_until_flip_complete(ctx->video);
        const std::uint32_t back_buf = (*ctx->active_buf + 1u) % static_cast<std::uint32_t>(kVideoBufCount);
        std::uint32_t* back_ptr = g_video_frames[back_buf];
        present_ui_linear_to_videoout(back_ptr, g_os->ui_shadow_fb);
        if (sceVideoOutSubmitFlip(ctx->video, static_cast<std::int32_t>(back_buf), 1, (*ctx->flip_arg)++) == 0) {
            *ctx->active_buf = back_buf;
        }
        (void)sceVideoOutWaitVblank(ctx->video);
    }

    wait_dialog_release(ctx->video);
    p5psp::platform::set_pad_lightbar(32u, 210u, 120u);
    if (confirmed) in_out_selected = sel;
    return confirmed;
}

void run_live_hle_loop(int video,
                       std::uint32_t* frame0,
                       std::uint32_t* frame1,
                       std::uint32_t& active_buf,
                       std::int64_t& flip_arg,
                       p5psp::core::PspMemory& mem,
                       p5psp::core::AllegrexCpu& cpu,
                       const char* title,
                       const char* disc_id,
                       p5psp::core::GameConfig& game_cfg,
                       bool& fullscreen_4x,
                       RenderMode& render_mode,
                       char* out_status,
                       std::size_t out_cap) noexcept {
    // Always enforce maximum HD 4X resolution and full-screen output (no 3X HUD bezel, no R3/L3 toggles).
    fullscreen_4x = true;
    render_mode = RenderMode::Hd4x;
    game_cfg.fullscreen_zoom = 1u;
    game_cfg.render_mode = 3u;
    p5psp::platform::clear_audio_queue();
    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(32u, 210u, 120u);
    apply_render_mode(g_hle.ge_mut(), render_mode);
    apply_audio_filter(g_hle, game_cfg.audio_filter);
    (void)g_cheats.load_for_disc(disc_id, title);
    InGameDialogCtx dlg_ctx{video, frame0, frame1, &active_buf, &flip_arg, title};
    if (g_os) {
        g_hle.set_system_nickname(g_os->shell.settings().player_nickname);
        g_hle.set_osk_prompt_callback(&ps5_in_game_osk_dialog, &dlg_ctx);
        g_hle.set_save_picker_callback(&ps5_in_game_save_picker_dialog, &dlg_ctx);
    }
    char toast[160];
    std::snprintf(toast, sizeof(toast), "P5PSP: %s (Touchpad: Menu, L2+Opt: Select)", title);
    notify(toast);

    std::uint8_t chrome_dirty = 0x07u;
    bool wait_release_cross = true;
    bool prev_touchpad = true;
    bool manual_exit = false;
    std::uint64_t played_frames = 0u;
    std::uint32_t avg_emu_us = 0u;
    std::uint32_t avg_blit_us = 0u;
    std::uint32_t rumble_env = 0u;
    float frame_ms_hist[60]{};
    std::size_t frame_ms_pos = 0u;
    float smooth_frame_ms = 16.67f;
    std::uint64_t prev_loop_us = p5psp::platform::monotonic_time_us();
    constexpr std::uint64_t kFramePeriodUs = 16667u;
    std::uint64_t next_deadline_us = prev_loop_us + kFramePeriodUs;

    for (;;) {
        const std::uint64_t loop_now_us = p5psp::platform::monotonic_time_us();
        const float dt_ms = static_cast<float>(loop_now_us - prev_loop_us) * 0.001f;
        prev_loop_us = loop_now_us;
        if (dt_ms > 0.5f && dt_ms < 250.0f) {
            smooth_frame_ms = smooth_frame_ms * 0.88f + dt_ms * 0.12f;
            frame_ms_hist[frame_ms_pos] = dt_ms;
            frame_ms_pos = (frame_ms_pos + 1u) % 60u;
        }
        const float live_fps = (smooth_frame_ms > 0.5f) ? (1000.0f / smooth_frame_ms) : 60.0f;

        const auto pad = p5psp::platform::poll_pad();
        if (wait_release_cross && (pad.buttons & p5psp::platform::kPadCross) == 0u) {
            wait_release_cross = false;
        }

        // Emergency return-to-launcher chord: L1 + R1 + Options only (L3+R3 removed to prevent accidental exits).
        const bool l1_r1_opt = (pad.buttons & p5psp::platform::kPadL1) != 0u &&
                               (pad.buttons & p5psp::platform::kPadR1) != 0u &&
                               (pad.buttons & p5psp::platform::kPadOptions) != 0u;
        const bool touchpad_now = (pad.buttons & p5psp::platform::kPadTouchPad) != 0u;
        if (l1_r1_opt) {
            manual_exit = true;
            break;
        }

        if (touchpad_now && !prev_touchpad) {
            p5psp::ui::PerfHudTelemetry cc_perf{};
            cc_perf.fps = live_fps;
            cc_perf.frame_ms = smooth_frame_ms;
            cc_perf.emu_us = avg_emu_us;
            cc_perf.blit_us = avg_blit_us;
            cc_perf.jit_blocks = static_cast<std::uint32_t>(cpu.compiled_block_count());
            cc_perf.bus_faults = mem.bus_fault_count();
            cc_perf.render_mode = static_cast<std::uint8_t>(render_mode);
            cc_perf.display_shader = game_cfg.display_shader;
            const bool exit_now = run_ingame_pause_overlay(video,
                                                           frame0,
                                                           frame1,
                                                           active_buf,
                                                           flip_arg,
                                                           mem,
                                                           cpu,
                                                           title,
                                                           disc_id,
                                                           game_cfg,
                                                           fullscreen_4x,
                                                           render_mode,
                                                           cc_perf);
            if (exit_now) {
                manual_exit = true;
                break;
            }
            chrome_dirty = 0x07u;
            rumble_env = 0u;
            prev_touchpad = true;
            prev_loop_us = p5psp::platform::monotonic_time_us();
            next_deadline_us = prev_loop_us + kFramePeriodUs;
            continue;
        }
        prev_touchpad = touchpad_now;

        p5psp::platform::PadState guest_pad = pad;
        if (wait_release_cross) {
            guest_pad.buttons &= ~p5psp::platform::kPadCross;
        }
        p5psp::hle::CtrlRemapConfig remap_cfg{};
        remap_cfg.right_stick_mode = static_cast<p5psp::hle::RightStickMode>(
            game_cfg.right_stick_mode <= 3u ? game_cfg.right_stick_mode : 0u);
        remap_cfg.left_deadzone = 14u;
        remap_cfg.right_threshold = 48u;
        remap_cfg.reserve_touchpad_for_overlay = true;
        const auto mapped_ctrl = p5psp::hle::map_pad_to_psp_ctrl(guest_pad, remap_cfg);
        g_hle.set_ctrl_input(mapped_ctrl);

        const std::uint64_t t0 = p5psp::platform::monotonic_time_us();
        g_adhoc_hub.poll_tick(t0);
        const bool running = g_hle.run_frame(mem, cpu, 5550000u);
        if (g_cheats.enabled_count() > 0u &&
            (g_adhoc_hub.current_room_id() == 0u || g_adhoc_hub.current_room_allows_cheats())) {
            g_cheats.apply_frame(mem, mapped_ctrl.buttons);
        }
        const std::uint64_t t1 = p5psp::platform::monotonic_time_us();
        const std::uint32_t emu_us = static_cast<std::uint32_t>(t1 - t0);
        avg_emu_us = (played_frames == 0u) ? emu_us : ((avg_emu_us * 7u + emu_us) >> 3);
        ++played_frames;

        // DualSense SFX-envelope haptics & subtle lightbar pulse from hardware SAS voice peaks.
        const std::uint16_t sas_peak = g_hle.sas_mut().consume_peak_amplitude();
        if (game_cfg.rumble_strength == 0u) {
            rumble_env = 0u;
            p5psp::platform::set_pad_vibration(0u, 0u);
            p5psp::platform::set_pad_lightbar(32u, 210u, 120u);
        } else {
            constexpr std::uint32_t kRumbleThreshold = 7500u;
            if (sas_peak > kRumbleThreshold) {
                std::uint32_t target =
                    ((static_cast<std::uint32_t>(sas_peak) - kRumbleThreshold) * 255u) / (32767u - kRumbleThreshold);
                if (target > 255u) target = 255u;
                if (target > rumble_env) {
                    rumble_env = target;
                }
            }
            const std::uint32_t scaled = (rumble_env * static_cast<std::uint32_t>(game_cfg.rumble_strength)) / 100u;
            const std::uint8_t small_motor = static_cast<std::uint8_t>(scaled > 255u ? 255u : scaled);
            const std::uint8_t large_motor =
                (scaled > 90u) ? static_cast<std::uint8_t>(((scaled - 90u) * 200u) / 165u) : 0u;
            p5psp::platform::set_pad_vibration(small_motor, large_motor);
            if (scaled >= 120u) {
                p5psp::platform::set_pad_lightbar(190u, 180u, 45u);
            } else {
                p5psp::platform::set_pad_lightbar(32u, 210u, 120u);
            }
            rumble_env = (rumble_env * 13u) >> 4;
        }

        // Triple-buffered tear-free VSync present: wait only if 2 flips are already queued so
        // back_ptr is ALWAYS physically idle (never being scanned out by HDMI!).
        wait_until_flip_complete(video);
        const std::uint32_t back_buf = (active_buf + 1u) % static_cast<std::uint32_t>(kVideoBufCount);
        std::uint32_t* back_ptr = g_video_frames[back_buf];
        const std::uint8_t buf_bit = static_cast<std::uint8_t>(1u << back_buf);
        const std::uint32_t* hd_fb = nullptr;

        {
            g_hle.ge_mut().flush_hd_for_present(mem);
            hd_fb = g_hle.ge().hd_frame_for(g_hle.display().framebuf_addr);
            const std::uint32_t hd_w = g_hle.ge().hd_width();
            const std::uint32_t hd_h = g_hle.ge().hd_height();

            if ((chrome_dirty & buf_bit) != 0u) {
                if (!g_is_4k_videoout) {
                    fill_rect(back_ptr, 0u, 0u, kFrameWidth, kFrameHeight, rgba(0, 0, 0));
                }
                chrome_dirty &= static_cast<std::uint8_t>(~buf_bit);
            }

            bool gpu_presented = false;
            if (hd_fb && g_rdna2_gpu.ready()) {
                gpu_presented = g_rdna2_gpu.present_psp_frame_to_videoout(
                    back_ptr,
                    hd_fb,
                    hd_w,
                    hd_h,
                    p5psp::gpu::PspGe::kHdWidth,
                    0u,
                    0u,
                    g_video_w,
                    g_video_h,
                    true,
                    false,
                    false,
                    /*src_already_gpu_visible=*/true,
                    game_cfg.display_shader);
            }
            if (!gpu_presented) {
                if (g_is_4k_videoout && g_rdna2_gpu.ready()) {
                    static std::uint32_t s_vram_rgba[p5psp::gpu::PspGe::kScreenWidth * p5psp::gpu::PspGe::kScreenHeight]{};
                    p5psp::gpu::PspGe::render_to_rgba480x272(
                        mem, g_hle.display().framebuf_addr, g_hle.display().buffer_width, g_hle.display().pixel_format, s_vram_rgba);
                    (void)g_rdna2_gpu.present_psp_frame_to_videoout(
                        back_ptr, s_vram_rgba, p5psp::gpu::PspGe::kScreenWidth, p5psp::gpu::PspGe::kScreenHeight,
                        p5psp::gpu::PspGe::kScreenWidth, 0u, 0u, g_video_w, g_video_h, true, false, false, false, game_cfg.display_shader);
                } else {
                    if (hd_fb) {
                        blit_hd_to_1080p_parallel(back_ptr, hd_fb, hd_w);
                    } else {
                        blit_psp_4x_fullscreen_smooth(back_ptr, mem, g_hle.display());
                    }
                    flush_range_parallel(back_ptr, kActiveFrameBytes);
                }
            }

            const std::uint64_t t2 = p5psp::platform::monotonic_time_us();
            const std::uint32_t blit_us = static_cast<std::uint32_t>(t2 - t1);
            avg_blit_us = (played_frames == 1u) ? blit_us : ((avg_blit_us * 7u + blit_us) >> 3);

            // SteamOS-style Live Performance HUD (drawn cleanly in top-left corner when enabled)
            if (game_cfg.perf_hud_mode > 0u && g_os && !g_is_4k_videoout) {
                float ordered_hist[60]{};
                for (std::size_t k = 0u; k < 60u; ++k) {
                    ordered_hist[k] = frame_ms_hist[(frame_ms_pos + k) % 60u];
                }
                p5psp::ui::PerfHudTelemetry hud{};
                hud.fps = live_fps;
                hud.frame_ms = smooth_frame_ms;
                hud.emu_us = avg_emu_us;
                hud.blit_us = avg_blit_us;
                hud.jit_blocks = static_cast<std::uint32_t>(cpu.compiled_block_count());
                hud.bus_faults = mem.bus_fault_count();
                hud.render_mode = static_cast<std::uint8_t>(render_mode);
                hud.display_shader = game_cfg.display_shader;
                hud.frame_ms_history = ordered_hist;
                hud.history_count = 60u;
                p5psp::ui::UiCanvas hud_canvas{};
                hud_canvas.attach(back_ptr, kFrameWidth, kFrameHeight, p5psp::ui::SurfaceLayout::Ps5TiledRgba8);
                p5psp::ui::UiControlCenter::draw_perf_hud(hud_canvas, g_os->font, game_cfg.perf_hud_mode, hud);
                flush_range_parallel(back_ptr, 0x1E0000u);
            }

            if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
                active_buf = back_buf;
            }
        }

        if (played_frames == 60u || (played_frames % 300u) == 0u) {
            char perf_msg[224];
            std::snprintf(perf_msg,
                          sizeof(perf_msg),
                          "Perf @%lluF (4X/%s): emu=%uus blit=%uus ge_gpu=%llu(%uus) cyc/f=%u aud=%llu sas=%llu blocks=%llu",
                          static_cast<unsigned long long>(played_frames),
                          (hd_fb != nullptr || g_hle.ge().hd_enabled()) ? render_mode_tag(render_mode) : "SMOOTH",
                          avg_emu_us,
                          avg_blit_us,
                          static_cast<unsigned long long>(g_rdna2_gpu.ge_dispatches()),
                          static_cast<unsigned>(g_rdna2_gpu.last_ge_dispatch_us()),
                          g_hle.last_frame_cycles(),
                          static_cast<unsigned long long>(g_hle.audio_frames_emitted()),
                          static_cast<unsigned long long>(g_hle.sas().samples_rendered()),
                          static_cast<unsigned long long>(cpu.compiled_block_count()));
            p5psp::platform::log_info(perf_msg);
        }

        // Smooth 60 Hz frame pacing via triple-buffered VSync: sleep until next VBlank if ahead of 16.67 ms.
        const std::uint64_t now_us = p5psp::platform::monotonic_time_us();
        if (now_us < next_deadline_us) {
            (void)sceVideoOutWaitVblank(video);
            next_deadline_us = p5psp::platform::monotonic_time_us() + kFramePeriodUs;
        } else {
            next_deadline_us = now_us + kFramePeriodUs;
        }

        if (!running) {
            break;
        }
    }

    if (g_os) {
        auto& ls = g_os->last_session;
        ls = ConsoleOsRuntime::LastSessionDebug{};
        std::snprintf(ls.title, sizeof(ls.title), "%s", title);
        std::snprintf(ls.disc_id, sizeof(ls.disc_id), "%s", disc_id);
        ls.fps = (smooth_frame_ms > 0.5f) ? (1000.0f / smooth_frame_ms) : 60.0f;
        ls.avg_emu_us = avg_emu_us;
        ls.avg_blit_us = avg_blit_us;
        ls.ge_gpu_dispatches = g_rdna2_gpu.ge_dispatches();
        ls.ge_gpu_us = static_cast<std::uint32_t>(g_rdna2_gpu.last_ge_dispatch_us());
        ls.cycles_per_frame = g_hle.last_frame_cycles();
        ls.compiled_blocks = static_cast<std::uint32_t>(cpu.compiled_block_count());
        ls.unresolved_nids = g_hle.unresolved_nid_count();
        ls.session_frames = played_frames;
        ls.render_mode = static_cast<std::uint8_t>(render_mode);
        ls.display_shader = game_cfg.display_shader;

        char kdbg[256];
        std::snprintf(kdbg,
                      sizeof(kdbg),
                      "[P5PSP-DBG] Session=%s(%s) Frames=%llu FPS=%.1f emu=%uus blit=%uus ge_gpu=%llu(%uus) cyc=%u blk=%u unres=%u\n",
                      ls.title, ls.disc_id,
                      static_cast<unsigned long long>(ls.session_frames),
                      ls.fps, ls.avg_emu_us, ls.avg_blit_us,
                      static_cast<unsigned long long>(ls.ge_gpu_dispatches), ls.ge_gpu_us,
                      ls.cycles_per_frame, ls.compiled_blocks, ls.unresolved_nids);
        (void)sceKernelDebugOutText(0, kdbg);
    }

    p5psp::platform::clear_audio_queue();
    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(30u, 110u, 255u);
    if (manual_exit) {
        std::snprintf(out_status,
                      out_cap,
                      "MENU EXIT: %s (%llu FRAMES, FLT=%llu)",
                      title,
                      static_cast<unsigned long long>(played_frames),
                      static_cast<unsigned long long>(mem.bus_fault_count()));
    } else if (g_hle.cpu_halted()) {
        std::snprintf(out_status,
                      out_cap,
                      "CPU HALT %s PC=0X%08X OP=0X%08X (%lluF)",
                      title,
                      g_hle.halt_pc(),
                      g_hle.halt_instr(),
                      static_cast<unsigned long long>(played_frames));
        notify(out_status);
    } else {
        std::snprintf(out_status,
                      out_cap,
                      "EXITED %s (%lluF, STUB=%u, FLT=%llu)",
                      title,
                      static_cast<unsigned long long>(played_frames),
                      g_hle.unresolved_nid_count(),
                      static_cast<unsigned long long>(mem.bus_fault_count()));
    }
    p5psp::platform::log_info(out_status);

    // Wait briefly for Options/Cross release so returning to launcher doesn't trigger immediately.
    for (int i = 0; i < 15; ++i) {
        const auto p = p5psp::platform::poll_pad();
        if ((p.buttons & (p5psp::platform::kPadCross | p5psp::platform::kPadOptions)) == 0u) {
            break;
        }
        (void)sceVideoOutWaitVblank(video);
    }
}

bool launch_selected_game(int video,
                          std::uint32_t* frame0,
                          std::uint32_t* frame1,
                          std::uint32_t& active_buf,
                          std::int64_t& flip_arg,
                          const p5psp::platform::GameEntry& game,
                          bool& fullscreen_4x,
                          RenderMode& render_mode,
                          char* out_status,
                          std::size_t out_cap,
                          int autoload_state_slot = -1) noexcept {
    if (std::strcmp(game.path, "__BUILTIN__") == 0) {
        (void)run_builtin_elf_demo(out_status, out_cap);
        p5psp::platform::log_info(out_status);
        return false;
    }

    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    if (!mem.is_ready()) {
        std::snprintf(out_status, out_cap, "GUEST DMEM ALLOC FAIL");
        p5psp::platform::log_info(out_status);
        return false;
    }

    constexpr std::size_t kMaxElfLoad = 16u * 1024u * 1024u;
    p5psp::platform::FileStream iso_fs{};
    struct DiscCleanupGuard {
        p5psp::platform::FileStream* fs = nullptr;
        ~DiscCleanupGuard() noexcept {
            g_disc_cache.close();
            if (fs && fs->handle >= 0) {
                p5psp::platform::close_file_stream(*fs);
            }
        }
    } disc_guard{&iso_fs};
    p5psp::core::IsoImage iso;
    p5psp::core::LoadedElfInfo loaded{};
    char display_title[64]{};
    char disc_id[32]{};
    std::snprintf(display_title, sizeof(display_title), "%s", game.title);
    const char* guest_arg = "ms0:/PSP/GAME/EBOOT/EBOOT.PBP";
    bool has_iso = false;

    const std::string_view pview(game.path);
    if (ends_with_ci(pview, ".iso") || ends_with_ci(pview, ".cso")) {
        iso_fs = p5psp::platform::open_file_stream(game.path);
        if (iso_fs.handle < 0) {
            std::snprintf(out_status, out_cap, "OPEN FAILED: %s", game.title);
            p5psp::platform::log_info(out_status);
            return false;
        }
        const p5psp::core::DiscStream raw_ds{
            .read = &p5psp::platform::read_file_stream_at,
            .user_data = &iso_fs,
            .size = iso_fs.size,
        };
        (void)g_disc_cache.open(raw_ds);
        char cache_log[128];
        std::snprintf(cache_log,
                      sizeof(cache_log),
                      "DiscCache: mode=%s cache=%zu MiB iso=%llu MiB",
                      g_disc_cache.mode_name(),
                      g_disc_cache.cache_bytes() / (1024u * 1024u),
                      static_cast<unsigned long long>(iso_fs.size / (1024u * 1024u)));
        p5psp::platform::log_info(cache_log);
        if (!iso.open(g_disc_cache.stream())) {
            std::snprintf(out_status, out_cap, "INVALID ISO/CSO: %s", game.title);
            p5psp::platform::log_info(out_status);
            return false;
        }

        const auto sfo_loc = iso.find_file("PSP_GAME/PARAM.SFO");
        if (sfo_loc.found && sfo_loc.size >= 20u && sfo_loc.size <= 4096u) {
            std::array<std::uint8_t, 4096u> sfo_buf{};
            if (iso.read_file(sfo_loc, sfo_buf.data(), sfo_loc.size) == sfo_loc.size) {
                p5psp::core::SfoMetadata sfo{};
                if (p5psp::core::parse_param_sfo(sfo_buf.data(), sfo_loc.size, sfo) && sfo.valid) {
                    if (sfo.title[0] != '\0') {
                        std::snprintf(display_title, sizeof(display_title), "%s", sfo.title);
                    }
                    if (sfo.disc_id[0] != '\0') {
                        std::snprintf(disc_id, sizeof(disc_id), "%s", sfo.disc_id);
                    }
                }
            }
        }

        auto loc = iso.find_file("PSP_GAME/SYSDIR/BOOT.BIN");
        bool use_boot = false;
        if (loc.found && loc.size >= 52u && loc.size <= kMaxElfLoad) {
            std::uint8_t probe[4]{};
            if (iso.read_file(loc, probe, sizeof(probe)) == sizeof(probe) &&
                p5psp::core::is_runnable_psp_binary(probe, sizeof(probe))) {
                use_boot = true;
            }
        }
        if (!use_boot) {
            loc = iso.find_file("PSP_GAME/SYSDIR/EBOOT.BIN");
        }
        if (!loc.found || loc.size == 0u || loc.size > kMaxElfLoad) {
            std::snprintf(out_status,
                          out_cap,
                          "%s VOL:%s NO RUNNABLE BOOT.BIN/EBOOT.BIN",
                          iso.is_cso() ? "CSO" : "ISO",
                          iso.volume_id());
            p5psp::platform::close_file_stream(iso_fs);
            p5psp::platform::log_info(out_status);
            return false;
        }

        auto buf = p5psp::platform::allocate_guest_memory(loc.size);
        if (!buf.data) {
            p5psp::platform::close_file_stream(iso_fs);
            std::snprintf(out_status, out_cap, "DMEM TEMP BUFFER FAIL");
            p5psp::platform::log_info(out_status);
            return false;
        }

        const std::size_t got = iso.read_file(loc, static_cast<std::uint8_t*>(buf.data), loc.size);
        loaded = p5psp::core::load_psp_elf(
            static_cast<const std::uint8_t*>(buf.data), got, mem, 0x08804000u);
        p5psp::platform::free_guest_memory(buf);

        if (loaded.status == p5psp::core::ElfLoadStatus::EncryptedPspPrx) {
            std::snprintf(out_status,
                          out_cap,
                          "%s %s: ~PSP DECRYPT FAIL (TAG=0X%08X)",
                          iso.is_cso() ? "CSO" : "ISO",
                          display_title,
                          loaded.prx_tag);
            p5psp::platform::close_file_stream(iso_fs);
            p5psp::platform::log_info(out_status);
            return false;
        }
        if (loaded.status != p5psp::core::ElfLoadStatus::Ok) {
            std::snprintf(out_status, out_cap, "ISO ELF ERROR=%d", static_cast<int>(loaded.status));
            p5psp::platform::close_file_stream(iso_fs);
            p5psp::platform::log_info(out_status);
            return false;
        }
        if (display_title[0] == '\0' && iso.volume_id()[0] != '\0') {
            std::snprintf(display_title, sizeof(display_title), "%s", iso.volume_id());
        }
        guest_arg = use_boot ? "disc0:/PSP_GAME/SYSDIR/BOOT.BIN" : "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";
        has_iso = true;
    } else {
        auto buf = p5psp::platform::allocate_guest_memory(kMaxElfLoad);
        if (!buf.data) {
            std::snprintf(out_status, out_cap, "DMEM TEMP BUFFER FAIL");
            p5psp::platform::log_info(out_status);
            return false;
        }
        std::size_t total_size = 0u;
        const std::size_t got = p5psp::platform::read_file_bytes(
            game.path, static_cast<std::uint8_t*>(buf.data), kMaxElfLoad, &total_size);
        if (got == 0u) {
            p5psp::platform::free_guest_memory(buf);
            std::snprintf(out_status, out_cap, "READ FAILED: %s", game.title);
            p5psp::platform::log_info(out_status);
            return false;
        }

        const auto* bytes = static_cast<const std::uint8_t*>(buf.data);
        p5psp::core::PbpInfo pbp{};
        const std::uint8_t* elf_ptr = bytes;
        std::size_t elf_size = got;
        if (p5psp::core::parse_pbp(bytes, got, pbp)) {
            if (pbp.sfo.valid) {
                if (pbp.sfo.title[0] != '\0') {
                    std::snprintf(display_title, sizeof(display_title), "%s", pbp.sfo.title);
                }
                if (pbp.sfo.disc_id[0] != '\0') {
                    std::snprintf(disc_id, sizeof(disc_id), "%s", pbp.sfo.disc_id);
                }
            }
            if (pbp.data_psp.offset + pbp.data_psp.size <= got) {
                elf_ptr = bytes + pbp.data_psp.offset;
                elf_size = pbp.data_psp.size;
            }
        }

        loaded = p5psp::core::load_psp_elf(elf_ptr, elf_size, mem, 0x08804000u);
        p5psp::platform::free_guest_memory(buf);

        if (loaded.status == p5psp::core::ElfLoadStatus::EncryptedPspPrx) {
            std::snprintf(out_status,
                          out_cap,
                          "PBP %s: ~PSP DECRYPT FAIL (TAG=0X%08X)",
                          display_title,
                          loaded.prx_tag);
            p5psp::platform::log_info(out_status);
            return false;
        }
        if (loaded.status != p5psp::core::ElfLoadStatus::Ok) {
            std::snprintf(out_status, out_cap, "ELF LOAD ERROR=%d", static_cast<int>(loaded.status));
            p5psp::platform::log_info(out_status);
            return false;
        }
    }

    p5psp::core::AllegrexCpu cpu(mem);
    g_hle.set_log_callback(&ps5_hle_log_cb, nullptr);
    g_hle.set_disc_image(has_iso ? &iso : nullptr);
    if (!g_hle.start_program(mem, cpu, loaded, guest_arg)) {
        if (has_iso) {
            p5psp::platform::close_file_stream(iso_fs);
        }
        std::snprintf(out_status, out_cap, "HLE START FAILED");
        p5psp::platform::log_info(out_status);
        return false;
    }

    if (disc_id[0] == '\0') {
        p5psp::core::sanitize_config_key(display_title, disc_id, sizeof(disc_id));
    }
    p5psp::core::GameConfig game_cfg{};
    bool game_zoom = true;
    RenderMode game_mode = RenderMode::Hd4x;
    if (p5psp::core::load_game_config(disc_id, game_cfg)) {
        // Always override legacy saved zoom/resolution so games always run HD 4X Fullscreen.
        game_cfg.fullscreen_zoom = 1u;
        game_cfg.render_mode = static_cast<std::uint8_t>(RenderMode::Hd4x);
        char cfg_log[128];
        std::snprintf(cfg_log,
                      sizeof(cfg_log),
                      "GameConfig loaded: %s (enforced 4X Fullscreen / HD4X)",
                      disc_id);
        p5psp::platform::log_info(cfg_log);
    } else {
        game_cfg.fullscreen_zoom = 1u;
        game_cfg.render_mode = static_cast<std::uint8_t>(RenderMode::Hd4x);
    }
    (void)fullscreen_4x;
    (void)render_mode;

    char launch_log[160];
    std::snprintf(launch_log,
                  sizeof(launch_log),
                  "Launching %s [%s] (mod=%s entry=0x%08x gp=0x%08x imports=%u)",
                  display_title,
                  disc_id,
                  loaded.mod_name,
                  loaded.entry_pc,
                  loaded.gp_value,
                  g_hle.bound_import_count());
    p5psp::platform::log_info(launch_log);

    if (autoload_state_slot >= 0 && autoload_state_slot < static_cast<int>(p5psp::core::kSaveStateSlotCount)) {
        if (p5psp::core::load_state_from_slot(disc_id, static_cast<std::uint8_t>(autoload_state_slot), mem, cpu, g_hle)) {
            char st_log[96];
            std::snprintf(st_log, sizeof(st_log), "Resumed Save State Slot %d for %s", autoload_state_slot + 1, disc_id);
            p5psp::platform::log_info(st_log);
        }
    }

    run_live_hle_loop(video,
                      frame0,
                      frame1,
                      active_buf,
                      flip_arg,
                      mem,
                      cpu,
                      display_title,
                      disc_id,
                      game_cfg,
                      game_zoom,
                      game_mode,
                      out_status,
                      out_cap);

    g_hle.set_osk_prompt_callback(nullptr, nullptr);
    g_hle.set_save_picker_callback(nullptr, nullptr);
    g_hle.set_disc_image(nullptr);
    if (has_iso) {
        char stats_log[128];
        std::snprintf(stats_log,
                      sizeof(stats_log),
                      "DiscCache stats: mode=%s hits=%llu misses=%llu",
                      g_disc_cache.mode_name(),
                      static_cast<unsigned long long>(g_disc_cache.hit_count()),
                      static_cast<unsigned long long>(g_disc_cache.miss_count()));
        p5psp::platform::log_info(stats_log);
    }
    return true;
}

bool starts_with_ci(const char* str, const char* prefix) noexcept {
    if (!str || !prefix || prefix[0] == '\0') {
        return false;
    }
    for (std::size_t i = 0u; prefix[i] != '\0'; ++i) {
        if (str[i] == '\0') return false;
        const int a = std::tolower(static_cast<unsigned char>(str[i]));
        const int b = std::tolower(static_cast<unsigned char>(prefix[i]));
        if (a != b) return false;
    }
    return true;
}

void refresh_game_badges(std::size_t game_count) noexcept {
    if (!g_art_cache) return;
    char save_dir[256]{};
    std::snprintf(save_dir, sizeof(save_dir), "%s/memstick/PSP/SAVEDATA", p5psp::platform::persistent_root_dir());
    std::array<p5psp::platform::FileEntry, 64u> save_entries{};
    const std::size_t save_count = p5psp::platform::list_directory(save_dir, save_entries.data(), save_entries.size());

    const std::size_t limit = (game_count < LauncherArtCache::kMaxGames) ? game_count : LauncherArtCache::kMaxGames;
    for (std::size_t i = 0u; i < limit; ++i) {
        auto& m = g_art_cache->meta[i];
        m.has_cfg = false;
        m.has_save = false;
        if (m.disc_id[0] == '\0') continue;
        p5psp::core::GameConfig tmp{};
        m.has_cfg = p5psp::core::load_game_config(m.disc_id, tmp);
        for (std::size_t s = 0u; s < save_count; ++s) {
            if (starts_with_ci(save_entries[s].name, m.disc_id)) {
                m.has_save = true;
                break;
            }
        }
    }
}

std::size_t read_game_png_bytes(const char* game_path,
                                const char* iso_member_path,
                                bool is_pic1,
                                std::uint8_t* dst,
                                std::size_t dst_cap) noexcept {
    if (!game_path || !dst || dst_cap == 0u || std::strcmp(game_path, "__BUILTIN__") == 0) {
        return 0u;
    }
    if (ends_with_ci(game_path, ".iso") || ends_with_ci(game_path, ".cso")) {
        auto fs = p5psp::platform::open_file_stream(game_path);
        if (fs.handle < 0) return 0u;
        std::size_t got = 0u;
        p5psp::core::IsoImage iso;
        const p5psp::core::DiscStream ds{&p5psp::platform::read_file_stream_at, &fs, fs.size};
        if (iso.open(ds)) {
            const auto loc = iso.find_file(iso_member_path);
            if (loc.found && loc.size >= 33u && loc.size <= dst_cap) {
                got = iso.read_file(loc, dst, loc.size);
            }
        }
        p5psp::platform::close_file_stream(fs);
        return got;
    }
    if (ends_with_ci(game_path, ".pbp")) {
        auto fs = p5psp::platform::open_file_stream(game_path);
        if (fs.handle < 0 || fs.size < 40u) {
            p5psp::platform::close_file_stream(fs);
            return 0u;
        }
        std::uint8_t hdr[40]{};
        if (!p5psp::platform::read_file_stream_at(&fs, 0u, hdr, sizeof(hdr))) {
            p5psp::platform::close_file_stream(fs);
            return 0u;
        }
        auto rd32 = [&](std::size_t off) noexcept -> std::uint32_t {
            return static_cast<std::uint32_t>(hdr[off]) |
                   (static_cast<std::uint32_t>(hdr[off + 1u]) << 8) |
                   (static_cast<std::uint32_t>(hdr[off + 2u]) << 16) |
                   (static_cast<std::uint32_t>(hdr[off + 3u]) << 24);
        };
        std::size_t got = 0u;
        if (rd32(0u) == 0x50425000u) {
            // PBP section offsets: [0]=param.sfo(8), [1]=icon0.png(12), [2]=icon1(16), [3]=pic0(20), [4]=pic1.png(24), [5]=snd0(28)
            const std::uint32_t off = is_pic1 ? rd32(24u) : rd32(12u);
            const std::uint32_t end = is_pic1 ? rd32(28u) : rd32(16u);
            if (end > off && static_cast<std::uint64_t>(end) <= fs.size) {
                const std::size_t len = static_cast<std::size_t>(end - off);
                if (len >= 33u && len <= dst_cap &&
                    p5psp::platform::read_file_stream_at(&fs, off, dst, len)) {
                    got = len;
                }
            }
        }
        p5psp::platform::close_file_stream(fs);
        return got;
    }
    return 0u;
}

void infer_region_tag(const char* disc_id, bool is_builtin, char* out, std::size_t cap) noexcept {
    if (!out || cap == 0u) return;
    if (is_builtin) {
        std::snprintf(out, cap, "BREW");
        return;
    }
    if (!disc_id || std::strlen(disc_id) < 4u) {
        std::snprintf(out, cap, "PSP");
        return;
    }
    if (starts_with_ci(disc_id, "ULUS") || starts_with_ci(disc_id, "UCUS") || starts_with_ci(disc_id, "NPUG") || starts_with_ci(disc_id, "NPUH")) {
        std::snprintf(out, cap, "USA");
    } else if (starts_with_ci(disc_id, "ULES") || starts_with_ci(disc_id, "UCES") || starts_with_ci(disc_id, "NPEG") || starts_with_ci(disc_id, "NPEH")) {
        std::snprintf(out, cap, "EUR");
    } else if (starts_with_ci(disc_id, "ULJM") || starts_with_ci(disc_id, "ULJS") || starts_with_ci(disc_id, "UCJS") || starts_with_ci(disc_id, "NPJH")) {
        std::snprintf(out, cap, "JPN");
    } else if (starts_with_ci(disc_id, "ULAS") || starts_with_ci(disc_id, "UCAS")) {
        std::snprintf(out, cap, "ASIA");
    } else {
        std::snprintf(out, cap, "PSP");
    }
}

void ensure_selected_pic1(const p5psp::platform::GameEntry* games,
                          std::size_t game_count,
                          std::size_t selected) noexcept {
    if (!g_art_cache || selected >= game_count) {
        return;
    }
    if (g_art_cache->pic1_game_idx == static_cast<int>(selected)) {
        return;
    }
    g_art_cache->pic1_game_idx = static_cast<int>(selected);
    g_art_cache->has_pic1 = false;
    g_art_cache->pic1_w = 0u;
    g_art_cache->pic1_h = 0u;
    g_art_cache->has_pic0 = false;
    g_art_cache->pic0_w = 0u;
    g_art_cache->pic0_h = 0u;

    const std::size_t png_len = read_game_png_bytes(games[selected].path,
                                                    "PSP_GAME/PIC1.PNG",
                                                    true,
                                                    g_art_cache->png_file_buf,
                                                    LauncherArtCache::kPngFileCap);
    if (png_len >= 33u) {
        p5psp::core::PngInfo info{};
        if (p5psp::core::decode_png_rgba(g_art_cache->png_file_buf,
                                         png_len,
                                         g_art_cache->pic1_rgba,
                                         LauncherArtCache::kPicMaxW * LauncherArtCache::kPicMaxH,
                                         g_art_cache->decode_scratch,
                                         LauncherArtCache::kScratchCap,
                                         info)) {
            g_art_cache->has_pic1 = true;
            g_art_cache->pic1_w = info.width;
            g_art_cache->pic1_h = info.height;
        }
    }

    // Also extract official PSP_GAME/PIC0.PNG floating logo overlay when present (ISO/CSO).
    if (ends_with_ci(games[selected].path, ".iso") || ends_with_ci(games[selected].path, ".cso")) {
        auto fs = p5psp::platform::open_file_stream(games[selected].path);
        if (fs.handle >= 0) {
            p5psp::core::IsoImage iso;
            const p5psp::core::DiscStream ds{&p5psp::platform::read_file_stream_at, &fs, fs.size};
            if (iso.open(ds)) {
                const auto p0_loc = iso.find_file("PSP_GAME/PIC0.PNG");
                if (p0_loc.found && p0_loc.size >= 33u && p0_loc.size <= LauncherArtCache::kPngFileCap) {
                    const std::size_t got = iso.read_file(p0_loc, g_art_cache->png_file_buf, p0_loc.size);
                    p5psp::core::PngInfo p0_info{};
                    if (got == p0_loc.size &&
                        p5psp::core::decode_png_rgba(g_art_cache->png_file_buf,
                                                     got,
                                                     g_art_cache->pic0_rgba,
                                                     LauncherArtCache::kPicMaxW * LauncherArtCache::kPicMaxH,
                                                     g_art_cache->decode_scratch,
                                                     LauncherArtCache::kScratchCap,
                                                     p0_info)) {
                        g_art_cache->has_pic0 = true;
                        g_art_cache->pic0_w = p0_info.width;
                        g_art_cache->pic0_h = p0_info.height;
                    }
                }
            }
            p5psp::platform::close_file_stream(fs);
        }
    }
}

std::size_t read_game_snd0_bytes(const char* game_path, std::uint8_t* dst, std::size_t dst_cap) noexcept {
    if (!game_path || !dst || dst_cap < 64u || std::strcmp(game_path, "__BUILTIN__") == 0) {
        return 0u;
    }
    if (ends_with_ci(game_path, ".iso") || ends_with_ci(game_path, ".cso")) {
        auto fs = p5psp::platform::open_file_stream(game_path);
        if (fs.handle < 0) return 0u;
        std::size_t got = 0u;
        p5psp::core::IsoImage iso;
        const p5psp::core::DiscStream ds{&p5psp::platform::read_file_stream_at, &fs, fs.size};
        if (iso.open(ds)) {
            const auto loc = iso.find_file("PSP_GAME/SND0.AT3");
            if (loc.found && loc.size >= 64u && loc.size <= dst_cap) {
                got = iso.read_file(loc, dst, loc.size);
            }
        }
        p5psp::platform::close_file_stream(fs);
        return got;
    }
    if (ends_with_ci(game_path, ".pbp")) {
        auto fs = p5psp::platform::open_file_stream(game_path);
        if (fs.handle < 0 || fs.size < 40u) {
            p5psp::platform::close_file_stream(fs);
            return 0u;
        }
        std::uint8_t hdr[40]{};
        std::size_t got = 0u;
        if (p5psp::platform::read_file_stream_at(&fs, 0u, hdr, sizeof(hdr))) {
            auto rd32 = [&](std::size_t off) noexcept -> std::uint32_t {
                return static_cast<std::uint32_t>(hdr[off]) |
                       (static_cast<std::uint32_t>(hdr[off + 1u]) << 8) |
                       (static_cast<std::uint32_t>(hdr[off + 2u]) << 16) |
                       (static_cast<std::uint32_t>(hdr[off + 3u]) << 24);
            };
            if (rd32(0u) == 0x50425000u) {
                const std::uint32_t off = rd32(28u);
                const std::uint32_t end = rd32(32u);
                if (end > off && static_cast<std::uint64_t>(end) <= fs.size) {
                    const std::size_t len = static_cast<std::size_t>(end - off);
                    if (len >= 64u && len <= dst_cap &&
                        p5psp::platform::read_file_stream_at(&fs, off, dst, len)) {
                        got = len;
                    }
                }
            }
        }
        p5psp::platform::close_file_stream(fs);
        return got;
    }
    return 0u;
}

void sync_shell_library_and_saves(const p5psp::platform::GameEntry* games, std::size_t game_count) noexcept {
    if (!g_os) return;
    std::array<p5psp::ui::ShellGameItem, p5psp::ui::UiShell::kMaxGames> items{};
    const std::size_t n = (game_count < items.size()) ? game_count : items.size();
    for (std::size_t i = 0u; i < n; ++i) {
        auto& dst = items[i];
        const auto* meta = (g_art_cache && i < LauncherArtCache::kMaxGames) ? &g_art_cache->meta[i] : nullptr;
        std::snprintf(dst.title, sizeof(dst.title), "%s", (meta && meta->clean_title[0]) ? meta->clean_title : games[i].title);
        if (meta && meta->disc_id[0]) {
            std::snprintf(dst.disc_id, sizeof(dst.disc_id), "%s", meta->disc_id);
        }
        std::snprintf(dst.path, sizeof(dst.path), "%s", games[i].path);
        dst.is_builtin = (std::strcmp(games[i].path, "__BUILTIN__") == 0);
        if (meta) {
            std::snprintf(dst.disc_version, sizeof(dst.disc_version), "%s", meta->disc_version);
            std::snprintf(dst.psp_system_ver, sizeof(dst.psp_system_ver), "%s", meta->psp_system_ver);
            std::snprintf(dst.region_tag, sizeof(dst.region_tag), "%s", meta->region_tag);
            dst.file_size_bytes = meta->file_size_bytes;
            dst.has_icon = meta->has_icon;
            dst.icon_rgba = meta->has_icon ? meta->icon_rgba : nullptr;
            dst.icon_w = meta->icon_w;
            dst.icon_h = meta->icon_h;
            dst.has_save = meta->has_save;
            dst.has_cfg = meta->has_cfg;
        }
        const char* stat_key = dst.disc_id[0] ? dst.disc_id : dst.title;
        if (const auto* st = g_os->lib_stats.find(stat_key)) {
            dst.playtime_seconds = st->playtime_seconds;
            dst.launch_count = st->launch_count;
            dst.last_played_seq = st->last_played_seq;
            dst.favorite = (st->favorite != 0u);
        }
    }
    g_os->shell.set_games(items.data(), n);

    char save_dir[256]{};
    std::snprintf(save_dir, sizeof(save_dir), "%s/memstick/PSP/SAVEDATA", p5psp::platform::persistent_root_dir());
    std::array<p5psp::platform::FileEntry, 32u> entries{};
    const std::size_t sc = p5psp::platform::list_directory(save_dir, entries.data(), entries.size());
    std::array<p5psp::ui::ShellSaveItem, p5psp::ui::UiShell::kMaxSaves> save_items{};
    std::size_t out_sc = 0u;
    for (std::size_t s = 0u; s < sc && out_sc < save_items.size(); ++s) {
        if (!entries[s].is_dir) continue;
        const std::size_t slot = out_sc++;
        auto& si = save_items[slot];
        std::snprintf(si.folder, sizeof(si.folder), "%s", entries[s].name);
        for (std::size_t g = 0u; g < n; ++g) {
            if (items[g].disc_id[0] != '\0' && starts_with_ci(entries[s].name, items[g].disc_id)) {
                std::snprintf(si.disc_id, sizeof(si.disc_id), "%s", items[g].disc_id);
                si.icon_rgba = items[g].icon_rgba;
                si.icon_w = items[g].icon_w;
                si.icon_h = items[g].icon_h;
                break;
            }
        }
        // Parse per-save PARAM.SFO (SAVEDATA_TITLE / SAVEDATA_DETAIL) + save-specific ICON0.PNG!
        if (g_art_cache && slot < p5psp::ui::UiShell::kMaxSaves) {
            auto& sm = g_art_cache->save_meta[slot];
            sm = LauncherArtCache::SaveMeta{};
            char sfo_path[320]{};
            std::snprintf(sfo_path, sizeof(sfo_path), "%s/%s/PARAM.SFO", save_dir, entries[s].name);
            std::array<std::uint8_t, 4096u> sfo_buf{};
            const std::size_t sfo_len = p5psp::platform::read_file_bytes(sfo_path, sfo_buf.data(), sfo_buf.size());
            if (sfo_len >= 20u) {
                p5psp::core::SfoMetadata sfo{};
                if (p5psp::core::parse_param_sfo(sfo_buf.data(), sfo_len, sfo) && sfo.valid) {
                    const char* st = sfo.savedata_title[0] ? sfo.savedata_title : sfo.title;
                    std::snprintf(sm.savedata_title, sizeof(sm.savedata_title), "%s", st);
                    std::snprintf(sm.savedata_detail, sizeof(sm.savedata_detail), "%s", sfo.savedata_detail);
                    std::snprintf(si.savedata_title, sizeof(si.savedata_title), "%s", sm.savedata_title);
                    std::snprintf(si.savedata_detail, sizeof(si.savedata_detail), "%s", sm.savedata_detail);
                }
            }
            char icon_path[320]{};
            std::snprintf(icon_path, sizeof(icon_path), "%s/%s/ICON0.PNG", save_dir, entries[s].name);
            const std::size_t ilen = p5psp::platform::read_file_bytes(
                icon_path, g_art_cache->png_file_buf, LauncherArtCache::kPngFileCap);
            if (ilen >= 33u) {
                p5psp::core::PngInfo pi{};
                if (p5psp::core::decode_png_rgba(g_art_cache->png_file_buf,
                                                 ilen,
                                                 g_art_cache->temp_decode_rgba,
                                                 LauncherArtCache::kPicMaxW * LauncherArtCache::kPicMaxH,
                                                 g_art_cache->decode_scratch,
                                                 LauncherArtCache::kScratchCap,
                                                 pi) &&
                    pi.width <= LauncherArtCache::kSaveIconMaxW && pi.height <= LauncherArtCache::kSaveIconMaxH) {
                    std::memcpy(sm.icon_rgba,
                                g_art_cache->temp_decode_rgba,
                                static_cast<std::size_t>(pi.width) * pi.height * sizeof(std::uint32_t));
                    sm.icon_w = pi.width;
                    sm.icon_h = pi.height;
                    sm.has_icon = true;
                    si.icon_rgba = sm.icon_rgba;
                    si.icon_w = sm.icon_w;
                    si.icon_h = sm.icon_h;
                }
            }
        }
    }
    g_os->shell.set_saves(save_items.data(), out_sc);

    // Scan /download0/screenshots/*.png for Saves & Media Gallery + Per-Game Hub
    if (g_art_cache) {
        char shot_dir[256]{};
        std::snprintf(shot_dir, sizeof(shot_dir), "%s/screenshots", p5psp::platform::persistent_root_dir());
        std::array<p5psp::platform::FileEntry, p5psp::ui::UiShell::kMaxScreenshots> s_entries{};
        const std::size_t n_files = p5psp::platform::list_directory(shot_dir, s_entries.data(), s_entries.size());
        std::array<p5psp::ui::ShellScreenshotItem, p5psp::ui::UiShell::kMaxScreenshots> shot_items{};
        std::size_t out_shots = 0u;
        for (std::size_t i = 0u; i < n_files && out_shots < shot_items.size(); ++i) {
            if (s_entries[i].is_dir || !ends_with_ci(s_entries[i].name, ".png")) continue;
            auto& slot = g_os->shots[out_shots];
            std::snprintf(slot.path, sizeof(slot.path), "%s/%s", shot_dir, s_entries[i].name);
            std::snprintf(slot.label, sizeof(slot.label), "%s", s_entries[i].name);
            // Extract DISC_ID prefix before '_'
            slot.disc_id[0] = '\0';
            const char* us = std::strchr(s_entries[i].name, '_');
            if (us && us > s_entries[i].name) {
                const std::size_t klen = std::min<std::size_t>(static_cast<std::size_t>(us - s_entries[i].name), sizeof(slot.disc_id) - 1u);
                std::memcpy(slot.disc_id, s_entries[i].name, klen);
                slot.disc_id[klen] = '\0';
            }
            const std::size_t plen = p5psp::platform::read_file_bytes(
                slot.path, g_art_cache->png_file_buf, LauncherArtCache::kPngFileCap);
            p5psp::core::PngInfo pi{};
            if (plen >= 33u &&
                p5psp::core::decode_png_rgba(g_art_cache->png_file_buf,
                                             plen,
                                             slot.rgba,
                                             ConsoleOsRuntime::kShotW * ConsoleOsRuntime::kShotH,
                                             g_art_cache->decode_scratch,
                                             LauncherArtCache::kScratchCap,
                                             pi)) {
                slot.w = pi.width;
                slot.h = pi.height;
                auto& dst_s = shot_items[out_shots];
                std::snprintf(dst_s.path, sizeof(dst_s.path), "%s", slot.path);
                std::snprintf(dst_s.disc_id, sizeof(dst_s.disc_id), "%s", slot.disc_id);
                std::snprintf(dst_s.label, sizeof(dst_s.label), "%s", slot.label);
                dst_s.thumb_rgba = slot.rgba;
                dst_s.thumb_w = slot.w;
                dst_s.thumb_h = slot.h;
                ++out_shots;
            }
        }
        g_os->shot_count = out_shots;
        g_os->shell.set_screenshots(shot_items.data(), out_shots);
    }
}

// Parallel 16-strip write-only 1080p linear (WB_ONION) -> RDNA2 tiled (WC_GARLIC) 4x4 cache-line burst blitter.
struct LinearToTiledJob {
    std::uint8_t* ps5_bytes = nullptr;
    const std::uint32_t* linear_src = nullptr;
};

void blit_linear_1080p_to_tiled_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const LinearToTiledJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const std::uint32_t* const src = job->linear_src;
    const std::uint32_t ty0 = (strip * 270u) / 16u;
    const std::uint32_t ty1 = ((strip + 1u) * 270u) / 16u;

    for (std::uint32_t ty = ty0; ty < ty1; ++ty) {
        const unsigned dst_y = ty * 4u;
        const std::uint32_t yb = y_tile_blk(dst_y);
        const std::uint32_t yx = y_tile_xor(dst_y);
        const std::uint32_t* const r0 = src + static_cast<std::size_t>(dst_y + 0u) * kFrameWidth;
        const std::uint32_t* const r1 = src + static_cast<std::size_t>(dst_y + 1u) * kFrameWidth;
        const std::uint32_t* const r2 = src + static_cast<std::size_t>(dst_y + 2u) * kFrameWidth;
        const std::uint32_t* const r3 = src + static_cast<std::size_t>(dst_y + 3u) * kFrameWidth;

        for (std::uint32_t tx = 0u; tx < 480u; ++tx) {
            const unsigned dst_x = tx * 4u;
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[dst_x] + (yx ^ g_x_xor[dst_x]));
            auto* block = reinterpret_cast<std::uint32_t*>(bytes + off);
            block[0]  = r0[dst_x + 0u]; block[1]  = r0[dst_x + 1u]; block[2]  = r0[dst_x + 2u]; block[3]  = r0[dst_x + 3u];
            block[4]  = r1[dst_x + 0u]; block[5]  = r1[dst_x + 1u]; block[6]  = r1[dst_x + 2u]; block[7]  = r1[dst_x + 3u];
            block[8]  = r2[dst_x + 0u]; block[9]  = r2[dst_x + 1u]; block[10] = r2[dst_x + 2u]; block[11] = r2[dst_x + 3u];
            block[12] = r3[dst_x + 0u]; block[13] = r3[dst_x + 1u]; block[14] = r3[dst_x + 2u]; block[15] = r3[dst_x + 3u];
        }
    }
}

void blit_linear_1080p_to_ps5_tiled_parallel(std::uint32_t* ps5_fb, const std::uint32_t* linear_src) noexcept {
    LinearToTiledJob job{reinterpret_cast<std::uint8_t*>(ps5_fb), linear_src};
    p5psp::platform::parallel_for(16u, &blit_linear_1080p_to_tiled_worker, &job);
}

void refresh_shell_pic1_crossfade(const p5psp::platform::GameEntry* games,
                                  std::size_t game_count,
                                  std::size_t selected,
                                  bool allow_crossfade) noexcept {
    if (!g_os || !g_art_cache) return;
    if (allow_crossfade && g_art_cache->has_pic1) {
        std::memcpy(g_os->prev_pic1_rgba,
                    g_art_cache->pic1_rgba,
                    static_cast<std::size_t>(g_art_cache->pic1_w) * g_art_cache->pic1_h * sizeof(std::uint32_t));
        g_os->prev_pic1_w = g_art_cache->pic1_w;
        g_os->prev_pic1_h = g_art_cache->pic1_h;
        g_os->has_prev_pic1 = true;
    } else {
        g_os->has_prev_pic1 = false;
    }

    ensure_selected_pic1(games, game_count, selected);
    ++g_pic_curr_gen;
    if (g_os->has_prev_pic1) {
        ++g_pic_prev_gen;
    } else {
        g_pic_prev_gen = 0u;
    }
    g_os->shell.set_backdrop_art(g_art_cache->has_pic1 ? g_art_cache->pic1_rgba : nullptr,
                                 g_art_cache->pic1_w,
                                 g_art_cache->pic1_h,
                                 g_os->has_prev_pic1 ? g_os->prev_pic1_rgba : nullptr,
                                 g_os->prev_pic1_w,
                                 g_os->prev_pic1_h,
                                 g_art_cache->has_pic0 ? g_art_cache->pic0_rgba : nullptr,
                                 g_art_cache->pic0_w,
                                 g_art_cache->pic0_h);
}

void store_decoded_icon(LauncherArtCache::GameMeta& meta,
                        const std::uint8_t* png_bytes,
                        std::size_t png_len) noexcept {
    if (!g_art_cache || !png_bytes || png_len < 33u) return;
    p5psp::core::PngInfo info{};
    if (!p5psp::core::decode_png_rgba(png_bytes,
                                      png_len,
                                      g_art_cache->temp_decode_rgba,
                                      LauncherArtCache::kTempDecodeCap,
                                      g_art_cache->decode_scratch,
                                      LauncherArtCache::kScratchCap,
                                      info)) {
        return;
    }
    if (info.width <= LauncherArtCache::kIconMaxW && info.height <= LauncherArtCache::kIconMaxH) {
        std::memcpy(meta.icon_rgba,
                    g_art_cache->temp_decode_rgba,
                    static_cast<std::size_t>(info.width) * info.height * sizeof(std::uint32_t));
        meta.icon_w = info.width;
        meta.icon_h = info.height;
        meta.has_icon = true;
    } else {
        // Aspect-preserving downsample into <= 384x384 cover art buffer.
        const std::uint32_t dw = (info.width >= info.height)
                                     ? LauncherArtCache::kIconMaxW
                                     : std::max<std::uint32_t>(1u, (info.width * LauncherArtCache::kIconMaxH) / info.height);
        const std::uint32_t dh = (info.height >= info.width)
                                     ? LauncherArtCache::kIconMaxH
                                     : std::max<std::uint32_t>(1u, (info.height * LauncherArtCache::kIconMaxW) / info.width);
        for (std::uint32_t y = 0u; y < dh; ++y) {
            const std::uint32_t sy = (y * info.height) / dh;
            for (std::uint32_t x = 0u; x < dw; ++x) {
                const std::uint32_t sx = (x * info.width) / dw;
                meta.icon_rgba[y * dw + x] = g_art_cache->temp_decode_rgba[sy * info.width + sx];
            }
        }
        meta.icon_w = dw;
        meta.icon_h = dh;
        meta.has_icon = true;
    }
}

bool try_load_square_cover_art(LauncherArtCache::GameMeta& meta, const char* disc_id) noexcept {
    if (!g_art_cache || !disc_id || disc_id[0] == '\0') return false;
    char key[32]{};
    p5psp::core::sanitize_config_key(disc_id, key, sizeof(key));
    const char* dirs[] = {
        "/download0/covers",
        "/data/homebrew/PPSA99201/memstick/COVERS",
        "/app0/memstick/COVERS",
        "/mnt/usb0/COVERS",
    };
    for (const char* dir : dirs) {
        char cpath[256]{};
        std::snprintf(cpath, sizeof(cpath), "%s/%s.png", dir, key);
        const std::size_t len = p5psp::platform::read_file_bytes(
            cpath, g_art_cache->png_file_buf, LauncherArtCache::kPngFileCap);
        if (len >= 33u) {
            store_decoded_icon(meta, g_art_cache->png_file_buf, len);
            if (meta.has_icon) {
                char msg[160];
                std::snprintf(msg, sizeof(msg), "Loaded square cover art: %s (%ux%u)", cpath, meta.icon_w, meta.icon_h);
                p5psp::platform::log_info(msg);
                return true;
            }
        }
    }
    return false;
}

void load_custom_avatar() noexcept {
    if (!g_art_cache || !g_os) return;
    g_art_cache->has_avatar = false;
    const char* candidates[] = {
        "/download0/avatar.png",
        "/data/homebrew/PPSA99201/memstick/avatar.png",
        "/app0/memstick/avatar.png",
        "/mnt/usb0/avatar.png",
    };
    for (const char* path : candidates) {
        const std::size_t len = p5psp::platform::read_file_bytes(
            path, g_art_cache->png_file_buf, LauncherArtCache::kPngFileCap);
        if (len < 33u) continue;
        p5psp::core::PngInfo info{};
        if (!p5psp::core::decode_png_rgba(g_art_cache->png_file_buf,
                                          len,
                                          g_art_cache->temp_decode_rgba,
                                          LauncherArtCache::kTempDecodeCap,
                                          g_art_cache->decode_scratch,
                                          LauncherArtCache::kScratchCap,
                                          info)) {
            continue;
        }
        const std::uint32_t dw = std::min<std::uint32_t>(info.width, LauncherArtCache::kAvatarMaxW);
        const std::uint32_t dh = std::min<std::uint32_t>(info.height, LauncherArtCache::kAvatarMaxH);
        for (std::uint32_t y = 0u; y < dh; ++y) {
            const std::uint32_t sy = (y * info.height) / dh;
            for (std::uint32_t x = 0u; x < dw; ++x) {
                const std::uint32_t sx = (x * info.width) / dw;
                g_art_cache->avatar_rgba[y * dw + x] = g_art_cache->temp_decode_rgba[sy * info.width + sx];
            }
        }
        g_art_cache->avatar_w = dw;
        g_art_cache->avatar_h = dh;
        g_art_cache->has_avatar = true;
        g_os->shell.set_avatar(g_art_cache->avatar_rgba, dw, dh);
        p5psp::platform::log_info("Loaded custom profile avatar PNG");
        return;
    }
    g_os->shell.set_avatar(nullptr, 0u, 0u);
}

void refresh_shell_save_states(const p5psp::platform::GameEntry* games,
                               std::size_t game_count,
                               std::size_t selected) noexcept {
    if (!g_os) return;
    std::array<p5psp::ui::ShellSaveStateItem, p5psp::core::kSaveStateSlotCount> items{};
    const char* disc_id = nullptr;
    if (selected < game_count) {
        if (g_art_cache && selected < LauncherArtCache::kMaxGames && g_art_cache->meta[selected].disc_id[0] != '\0') {
            disc_id = g_art_cache->meta[selected].disc_id;
        } else {
            disc_id = games[selected].title;
        }
    }
    for (std::uint8_t s = 0u; s < p5psp::core::kSaveStateSlotCount; ++s) {
        items[s].slot_index = s;
        if (!disc_id) continue;
        p5psp::core::SaveStateSlotInfo info{};
        if (p5psp::core::probe_save_state_slot(disc_id, s, info, g_os->state_thumbs[s])) {
            items[s].occupied = true;
            std::snprintf(items[s].disc_id, sizeof(items[s].disc_id), "%s", info.disc_id);
            std::snprintf(items[s].game_title, sizeof(items[s].game_title), "%s", info.game_title);
            items[s].vblank_count = info.vblank_count;
            items[s].file_size_bytes = info.file_size_bytes;
            items[s].thumb_rgba = g_os->state_thumbs[s];
            items[s].thumb_w = p5psp::core::kSaveStateThumbW;
            items[s].thumb_h = p5psp::core::kSaveStateThumbH;
        }
    }
    g_os->shell.set_save_states(items.data(), items.size());
}

void enrich_game_title(p5psp::platform::GameEntry& entry, std::size_t slot_idx) noexcept {
    LauncherArtCache::GameMeta* meta =
        (g_art_cache && slot_idx < LauncherArtCache::kMaxGames) ? &g_art_cache->meta[slot_idx] : nullptr;
    if (meta) {
        *meta = LauncherArtCache::GameMeta{};
        std::snprintf(meta->clean_title, sizeof(meta->clean_title), "%s", entry.title);
    }

    if (ends_with_ci(entry.path, ".iso") || ends_with_ci(entry.path, ".cso")) {
        auto fs = p5psp::platform::open_file_stream(entry.path);
        if (fs.handle < 0) {
            return;
        }
        if (meta) {
            meta->file_size_bytes = fs.size;
        }
        p5psp::core::IsoImage iso;
        const p5psp::core::DiscStream ds{&p5psp::platform::read_file_stream_at, &fs, fs.size};
        if (iso.open(ds)) {
            const auto sfo_loc = iso.find_file("PSP_GAME/PARAM.SFO");
            if (sfo_loc.found && sfo_loc.size >= 20u && sfo_loc.size <= 4096u) {
                std::array<std::uint8_t, 4096u> sfo_buf{};
                if (iso.read_file(sfo_loc, sfo_buf.data(), sfo_loc.size) == sfo_loc.size) {
                    p5psp::core::SfoMetadata sfo{};
                    if (p5psp::core::parse_param_sfo(sfo_buf.data(), sfo_loc.size, sfo) &&
                        sfo.valid && sfo.title[0] != '\0') {
                        if (meta) {
                            std::snprintf(meta->clean_title, sizeof(meta->clean_title), "%s", sfo.title);
                            if (sfo.disc_id[0] != '\0') {
                                std::snprintf(meta->disc_id, sizeof(meta->disc_id), "%s", sfo.disc_id);
                            }
                            std::snprintf(meta->disc_version, sizeof(meta->disc_version), "%s",
                                          sfo.disc_version[0] ? sfo.disc_version : sfo.app_ver);
                            std::snprintf(meta->psp_system_ver, sizeof(meta->psp_system_ver), "%s", sfo.psp_system_ver);
                            infer_region_tag(meta->disc_id, false, meta->region_tag, sizeof(meta->region_tag));
                        }
                        if (sfo.disc_id[0] != '\0') {
                            std::snprintf(entry.title, sizeof(entry.title), "%s [%s]", sfo.title, sfo.disc_id);
                        } else {
                            std::snprintf(entry.title, sizeof(entry.title), "%s", sfo.title);
                        }
                    }
                }
            }
            if (meta && !try_load_square_cover_art(*meta, meta->disc_id)) {
                const auto icon_loc = iso.find_file("PSP_GAME/ICON0.PNG");
                if (icon_loc.found && icon_loc.size >= 33u && icon_loc.size <= LauncherArtCache::kPngFileCap) {
                    const std::size_t got = iso.read_file(icon_loc, g_art_cache->png_file_buf, icon_loc.size);
                    if (got == icon_loc.size) {
                        store_decoded_icon(*meta, g_art_cache->png_file_buf, got);
                    }
                }
            }
        }
        p5psp::platform::close_file_stream(fs);
        return;
    }
    if (!ends_with_ci(entry.path, ".pbp")) {
        return;
    }
    std::array<std::uint8_t, 4096u> hdr{};
    const std::size_t got = p5psp::platform::read_file_bytes(entry.path, hdr.data(), hdr.size(), nullptr);
    if (got < 40u) {
        return;
    }
    auto rd32 = [&](std::size_t off) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(hdr[off]) |
               (static_cast<std::uint32_t>(hdr[off + 1u]) << 8) |
               (static_cast<std::uint32_t>(hdr[off + 2u]) << 16) |
               (static_cast<std::uint32_t>(hdr[off + 3u]) << 24);
    };
    if (rd32(0u) != 0x50425000u) {
        return;
    }
    const std::uint32_t sfo_off = rd32(8u);
    const std::uint32_t sfo_end = rd32(12u);
    if (sfo_off >= 40u && sfo_end > sfo_off && sfo_end <= got) {
        p5psp::core::SfoMetadata sfo{};
        if (p5psp::core::parse_param_sfo(hdr.data() + sfo_off, sfo_end - sfo_off, sfo) &&
            sfo.valid && sfo.title[0] != '\0') {
            char folder[64];
            std::snprintf(folder, sizeof(folder), "%s", entry.title);
            if (meta) {
                std::snprintf(meta->clean_title, sizeof(meta->clean_title), "%s", sfo.title);
                if (sfo.disc_id[0] != '\0') {
                    std::snprintf(meta->disc_id, sizeof(meta->disc_id), "%s", sfo.disc_id);
                } else {
                    p5psp::core::sanitize_config_key(sfo.title, meta->disc_id, sizeof(meta->disc_id));
                }
            }
            std::snprintf(entry.title, sizeof(entry.title), "%s [%s]", sfo.title, folder);
        }
    }
    if (meta && !try_load_square_cover_art(*meta, meta->disc_id)) {
        const std::size_t png_len = read_game_png_bytes(
            entry.path, "PSP_GAME/ICON0.PNG", false, g_art_cache->png_file_buf, LauncherArtCache::kPngFileCap);
        if (png_len >= 33u) {
            store_decoded_icon(*meta, g_art_cache->png_file_buf, png_len);
        }
    }
}

void populate_game_list(p5psp::platform::GameEntry* games,
                        std::size_t max_games,
                        std::size_t& out_count) noexcept {
    out_count = 0u;
    if (g_art_cache) {
        g_art_cache->pic1_game_idx = -1;
        g_art_cache->has_pic1 = false;
    }
    if (max_games == 0u) {
        return;
    }

    const char* primary_roots[] = {
        "/app0/memstick/PSP/GAME",
        "/app0/memstick/ISO",
        "/download0/PSP/GAME",
        "/mnt/usb0/PSP/GAME",
        "/mnt/usb0/ISO",
        "/data/psp",
    };

    const std::size_t scan_cap = max_games;

    std::size_t scanned = p5psp::platform::scan_psp_games(
        primary_roots, sizeof(primary_roots) / sizeof(primary_roots[0]), games, scan_cap);

    // Fallback to /data/homebrew/PPSA99201/memstick only if /app0/memstick yielded nothing.
    if (scanned == 0u && scan_cap > 0u) {
        const char* fallback_roots[] = {
            "/data/homebrew/PPSA99201/memstick/PSP/GAME",
            "/data/homebrew/PPSA99201/memstick/ISO",
        };
        scanned = p5psp::platform::scan_psp_games(
            fallback_roots, sizeof(fallback_roots) / sizeof(fallback_roots[0]), games, scan_cap);
    }

    // Filter out built-in P5BREW Neon Pong demo so only the user's real games appear in the launcher.
    std::size_t kept = 0u;
    for (std::size_t i = 0u; i < scanned; ++i) {
        const bool is_p5brew = (std::strstr(games[i].path, "/P5BREW/") != nullptr) ||
                               (std::strstr(games[i].path, "/p5brew/") != nullptr) ||
                               (std::strcmp(games[i].title, "P5BREW") == 0) ||
                               (std::strstr(games[i].title, "Neon Pong") != nullptr);
        if (is_p5brew) continue;
        if (kept != i) {
            games[kept] = games[i];
        }
        enrich_game_title(games[kept], kept);
        const bool enriched_p5brew = (std::strstr(games[kept].title, "Neon Pong") != nullptr) ||
                                     (std::strstr(games[kept].title, "P5BREW") != nullptr);
        if (enriched_p5brew) continue;
        ++kept;
    }
    out_count = kept;

    refresh_game_badges(out_count);

    char log_msg[128];
    std::snprintf(log_msg, sizeof(log_msg), "Scanner found %zu total launch targets", out_count);
    p5psp::platform::log_info(log_msg);
}

bool write_debug_report_files(const p5psp::ui::ShellDiagnostics& diag,
                              bool snd0_playing,
                              char* out_path,
                              std::size_t out_cap) noexcept {
    if (!g_os) return false;
    char* const buf = g_os->debug_report_buf;
    const std::size_t cap = sizeof(g_os->debug_report_buf);
    std::size_t pos = 0u;
    auto append_str = [&](const char* str) {
        if (pos + 1u >= cap) return;
        const int n = std::snprintf(buf + pos, cap - pos, "%s", str);
        if (n > 0) {
            const std::size_t un = static_cast<std::size_t>(n);
            pos += (un < cap - pos) ? un : (cap - pos - 1u);
        }
    };
    auto append = [&](const char* fmt, auto... args) {
        if (pos + 1u >= cap) return;
        const int n = std::snprintf(buf + pos, cap - pos, fmt, args...);
        if (n > 0) {
            const std::size_t un = static_cast<std::size_t>(n);
            pos += (un < cap - pos) ? un : (cap - pos - 1u);
        }
    };

    append_str("=== P5PSP EMULATOR DEBUG REPORT ===\n");
    append("SelfTest: PASS=%d DMEM=%d MIR=%d CPU=%d VFPU=%d LDR=%d GE=%d BusFaults=%llu\n",
           diag.self_test_passed() ? 1 : 0,
           diag.memory_ready ? 1 : 0, diag.mirror_ok ? 1 : 0, diag.cpu_ok ? 1 : 0,
           diag.fpu_vfpu_ok ? 1 : 0, diag.loader_ok ? 1 : 0, diag.hle_ge_ok ? 1 : 0,
           static_cast<unsigned long long>(diag.bus_faults));
    append("Hardware: WorkerLanes=%u AudioReady=%d AudioQueued=%u SND0Playing=%d\n",
           diag.worker_lanes, diag.audio_ready ? 1 : 0, diag.audio_queued_frames, snd0_playing ? 1 : 0);
    append("GPUProbe: %s\n", diag.gpu_probe_summary[0] ? diag.gpu_probe_summary : "N/A");
    append("UIPerf:   FPS=%.2f Frame=%llu RDNA2=%d Blur=%d gpu_bg=%uus cpu_ui=%uus blit=%uus\n",
           diag.ui_fps, static_cast<unsigned long long>(diag.ui_frame_count),
           diag.rdna2_active ? 1 : 0, diag.frosted_blur_active ? 1 : 0,
           diag.ui_gpu_bg_us, diag.ui_cpu_us, diag.ui_blit_us);
    append("Pad:      Connected=%d Buttons=0x%06X L=(%u,%u) R=(%u,%u) L2=%u R2=%u\n",
           diag.pad_connected ? 1 : 0, diag.pad_buttons,
           diag.pad_lx, diag.pad_ly, diag.pad_rx, diag.pad_ry, diag.pad_l2, diag.pad_r2);
    append_str("\n--- LAST EMULATION SESSION ---\n");
    append("Title:    %s (%s)\n",
           diag.last_game_title[0] ? diag.last_game_title : "None",
           diag.last_game_disc_id[0] ? diag.last_game_disc_id : "N/A");
    append("Session:  Frames=%llu FPS=%.2f emu=%uus blit=%uus ge_gpu=%llu(%uus) cyc=%u blocks=%u unres_nid=%u mode=%u shader=%u\n",
           static_cast<unsigned long long>(diag.last_session_frames),
           diag.last_emu_fps, diag.last_emu_us, diag.last_blit_us,
           static_cast<unsigned long long>(diag.last_ge_gpu_dispatches), diag.last_ge_gpu_us,
           diag.last_cycles_per_frame, diag.last_compiled_blocks, diag.last_unresolved_nids,
           static_cast<unsigned>(diag.last_render_mode), static_cast<unsigned>(diag.last_display_shader));

    uint64_t total_logs = 0u;
    const std::size_t n_logs = p5psp::platform::get_recent_logs(
        g_os->debug_log_scratch, p5psp::platform::kDebugLogMaxEntries, &total_logs);
    append("\n--- RECENT LOGS (%zu / %llu total) ---\n", n_logs, static_cast<unsigned long long>(total_logs));
    for (std::size_t i = 0u; i < n_logs; ++i) {
        append("%s\n", g_os->debug_log_scratch[i]);
    }

    char dl_path[256]{};
    std::snprintf(dl_path, sizeof(dl_path), "%s/debug/p5psp_debug_report.txt", p5psp::platform::persistent_root_dir());
    const bool ok1 = p5psp::platform::write_file_atomic(
        dl_path, reinterpret_cast<const std::uint8_t*>(buf), pos);
    const bool ok2 = p5psp::platform::write_file_atomic(
        "/data/homebrew/PPSA99201/debug_report.txt", reinterpret_cast<const std::uint8_t*>(buf), pos);

    // Also stream the structured debug report directly to PS5 klog (port 3232) so remote tooling
    // can always fetch it automatically even when /download0 is containerized and /data is sandboxed!
    (void)sceKernelDebugOutText(0, "[P5PSP-DBG-BEGIN]\n");
    std::size_t line_start = 0u;
    while (line_start < pos) {
        std::size_t line_end = line_start;
        while (line_end < pos && buf[line_end] != '\n') ++line_end;
        char kline[224];
        const std::size_t len = (line_end - line_start < 196u) ? (line_end - line_start) : 196u;
        std::snprintf(kline, sizeof(kline), "[P5PSP-DBG] %.*s\n", static_cast<int>(len), buf + line_start);
        (void)sceKernelDebugOutText(0, kline);
        line_start = (line_end < pos) ? (line_end + 1u) : pos;
    }
    (void)sceKernelDebugOutText(0, "[P5PSP-DBG-END]\n");

    if (out_path && out_cap > 0u) {
        std::snprintf(out_path, out_cap, "%s", ok2 ? "/data/homebrew/PPSA99201/debug_report.txt" : "klog:3232 + /download0/debug/");
    }
    return ok1 || ok2 || (pos > 0u);
}

}  // namespace

int main() {
    init_tile_lut();

    const auto caps = p5psp::platform::query_capabilities();
    p5psp::platform::log_info(caps.name);

    (void)sceSystemServiceHideSplashScreen();

    const SelfTestReport report = run_emulator_self_test();
    p5psp::platform::Ps5GpuProbeReport gpu_probe{};
    p5psp::platform::run_ps5_gpu_probe(gpu_probe);
    if (gpu_probe.agc_compute_verified) {
        (void)g_rdna2_gpu.init();
    }
    (void)p5psp::platform::init_pad();
    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(30u, 110u, 255u);
    (void)p5psp::platform::init_audio();
    (void)p5psp::platform::probe_jit_support();
    const std::uint32_t pool_lanes = p5psp::platform::init_worker_pool(5u);
    g_hd_mem = p5psp::platform::allocate_guest_memory(sizeof(p5psp::gpu::PspGe::HdRenderContext));
    if (g_hd_mem.data != nullptr) {
        g_hd_ctx = static_cast<p5psp::gpu::PspGe::HdRenderContext*>(g_hd_mem.data);
        std::memset(g_hd_ctx, 0, sizeof(*g_hd_ctx));
        if (g_rdna2_gpu.ready()) {
            g_hle.ge_mut().set_hd_gpu_backend(&ps5_rdna2_ge_flush_cb, &ps5_rdna2_ge_sync_cb, nullptr);
        }
        g_hle.ge_mut().attach_hd_context(g_hd_ctx);
    }
    g_art_mem = p5psp::platform::allocate_guest_memory(sizeof(LauncherArtCache));
    if (g_art_mem.data != nullptr) {
        g_art_cache = static_cast<LauncherArtCache*>(g_art_mem.data);
        std::memset(g_art_cache, 0, sizeof(*g_art_cache));
        g_art_cache->pic1_game_idx = -1;
    }
    g_os_mem = p5psp::platform::allocate_guest_memory(sizeof(ConsoleOsRuntime));
    if (g_os_mem.data == nullptr) {
        halt_forever("P5PSP: Console OS DMEM alloc failed");
    }
    g_os = static_cast<ConsoleOsRuntime*>(g_os_mem.data);
    std::memset(g_os, 0, sizeof(*g_os));
    g_os->font.bake();
    g_os->sfx.reset();
    {
        char rt_msg[192];
        std::snprintf(rt_msg,
                      sizeof(rt_msg),
                      "Runtime: worker_lanes=%u hd2x=%d (%zu KiB) art=%d (%zu KiB) os=%zu KiB",
                      pool_lanes,
                      g_hd_ctx != nullptr ? 1 : 0,
                      sizeof(p5psp::gpu::PspGe::HdRenderContext) / 1024u,
                      g_art_cache != nullptr ? 1 : 0,
                      sizeof(LauncherArtCache) / 1024u,
                      sizeof(ConsoleOsRuntime) / 1024u);
        p5psp::platform::log_info(rt_msg);
    }

    const int video = sceVideoOutOpen(0xFF, 0, 0, nullptr);
    if (video < 0) {
        halt_forever("P5PSP: sceVideoOutOpen failed");
    }

    const std::size_t pool_size = sceKernelGetDirectMemorySize();
    if (pool_size < kMemoryBytes) {
        halt_forever("P5PSP: insufficient direct memory");
    }

    std::int64_t physical_address = 0;
    if (sceKernelAllocateDirectMemory(0,
                                      static_cast<std::int64_t>(pool_size),
                                      kMemoryBytes,
                                      kMemoryAlign,
                                      kMemTypeWcGarlic,
                                      &physical_address) < 0) {
        halt_forever("P5PSP: direct memory allocation failed");
    }

    void* mapped = nullptr;
    if (sceKernelMapDirectMemory(&mapped, kMemoryBytes, kMapProtRwGpu, 0, physical_address, kMemoryAlign) < 0) {
        halt_forever("P5PSP: direct memory map failed");
    }

    auto* frame0 = static_cast<std::uint32_t*>(mapped);
    auto* frame1 = reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(mapped) + kFrameBytes);
    auto* frame2 = reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(mapped) + kFrameBytes * 2u);
    g_video_frames[0] = frame0;
    g_video_frames[1] = frame1;
    g_video_frames[2] = frame2;

    std::array<VideoBuffer, kVideoBufCount> buffers{{
        {frame0, nullptr, nullptr, nullptr},
        {frame1, nullptr, nullptr, nullptr},
        {frame2, nullptr, nullptr, nullptr},
    }};
    VideoAttribute attr{};
    (void)sceVideoOutSetFlipRate(video, 0);
    bool registered_video = false;
    if (g_rdna2_gpu.ready()) {
        sceVideoOutSetBufferAttribute2(&attr, kPixelFormatRgba8Srgb, 0, kVideo4kWidth, kVideo4kHeight, 0, 0, 0);
        if (sceVideoOutRegisterBuffers2(video, 0, 0, buffers.data(), static_cast<std::int32_t>(kVideoBufCount), &attr, 0, nullptr) >= 0) {
            g_video_w = kVideo4kWidth;
            g_video_h = kVideo4kHeight;
            g_is_4k_videoout = true;
            g_rdna2_gpu.set_videoout_dimensions(kVideo4kWidth, kVideo4kHeight);
            registered_video = true;
            p5psp::platform::log_info("VideoOut: Native 4K (3840x2160) Triple-Buffered + 32x32 Chained RDNA2 4X-HD LIVE!");
        }
    }
    if (!registered_video) {
        g_video_w = kFrameWidth;
        g_video_h = kFrameHeight;
        g_is_4k_videoout = false;
        g_rdna2_gpu.set_videoout_dimensions(kFrameWidth, kFrameHeight);
        sceVideoOutSetBufferAttribute2(&attr, kPixelFormatRgba8Srgb, 0, kFrameWidth, kFrameHeight, 0, 0, 0);
        if (sceVideoOutRegisterBuffers2(video, 0, 0, buffers.data(), static_cast<std::int32_t>(kVideoBufCount), &attr, 0, nullptr) < 0) {
            halt_forever("P5PSP: register buffers failed");
        }
        p5psp::platform::log_info("VideoOut: 1080p (1920x1080) Triple-Buffered active (4K fallback)");
    }

    std::array<p5psp::platform::GameEntry, p5psp::ui::UiShell::kMaxGames> games{};
    std::size_t game_count = 0u;
    populate_game_list(games.data(), games.size(), game_count);

    p5psp::core::ShellProfileConfig saved_prof{};
    p5psp::ui::ShellSettings init_settings{};
    const bool had_profile = p5psp::core::load_shell_profile(saved_prof);
    if (had_profile) {
        init_settings.from_profile(saved_prof);
    }
    // Auto-fetch real signed-in PS5 profile username if user hasn't customized one yet!
    const bool is_default_nick = (std::strcmp(init_settings.player_nickname, "PLAYER_PS5") == 0 ||
                                  std::strcmp(init_settings.player_nickname, "Player") == 0 ||
                                  init_settings.player_nickname[0] == '\0');
    if (!had_profile || is_default_nick) {
        char ps5_user[32]{};
        if (p5psp::platform::get_system_user_name(ps5_user, sizeof(ps5_user)) && ps5_user[0] != '\0') {
            std::snprintf(init_settings.player_nickname, sizeof(init_settings.player_nickname), "%s", ps5_user);
            char ulog[96];
            std::snprintf(ulog, sizeof(ulog), "PS5 UserService profile loaded: %s", init_settings.player_nickname);
            p5psp::platform::log_info(ulog);
        }
    }
    (void)p5psp::core::load_library_stats(g_os->lib_stats);
    g_os->shell.init(init_settings, true);
    g_adhoc_hub.init(init_settings.player_nickname, "147.185.221.218:46999");
    g_hle.set_adhoc_hub(&g_adhoc_hub);
    load_custom_avatar();
    sync_shell_library_and_saves(games.data(), game_count);
    refresh_shell_pic1_crossfade(games.data(), game_count, 0u, false);
    refresh_shell_save_states(games.data(), game_count, 0u);

    std::uint32_t active_buf = 0u;
    std::int64_t flip_arg = 1;
    std::uint64_t ui_frame_counter = 0u;
    std::uint32_t last_gpu_bg_us = 0u;
    std::uint32_t last_cpu_ui_us = 0u;
    std::uint32_t last_blit_us = 0u;
    bool last_gpu_bg_ok = false;
    bool last_blur_ok = false;
    float smooth_ui_ms = 16.67f;
    std::uint64_t prev_ui_loop_us = p5psp::platform::monotonic_time_us();
    char action_line[160]{};
    p5psp::ui::UiCanvas canvas{};
    std::uint32_t* const ui_linear_fb = g_rdna2_gpu.ready() ? g_rdna2_gpu.ui_linear_fb() : g_os->ui_shadow_fb;
    canvas.attach(ui_linear_fb, kFrameWidth, kFrameHeight, p5psp::ui::SurfaceLayout::LinearRgba8);

    notify(report.passed() ? "P5PSP Pro Console OS Ready" : "P5PSP Self-Test Issue");

    for (;;) {
        const std::uint64_t ui_loop_now_us = p5psp::platform::monotonic_time_us();
        const float ui_dt_ms = static_cast<float>(ui_loop_now_us - prev_ui_loop_us) * 0.001f;
        prev_ui_loop_us = ui_loop_now_us;
        if (ui_dt_ms > 0.5f && ui_dt_ms < 250.0f) {
            smooth_ui_ms = smooth_ui_ms * 0.88f + ui_dt_ms * 0.12f;
        }
        const float live_ui_fps = (smooth_ui_ms > 0.5f) ? (1000.0f / smooth_ui_ms) : 60.0f;

        const auto pad = p5psp::platform::poll_pad();
        const auto net = p5psp::platform::query_network_status();

        p5psp::ui::ShellDiagnostics diag{};
        diag.memory_ready = report.memory_ready;
        diag.mirror_ok = report.mirror_ok;
        diag.cpu_ok = report.cpu_ok;
        diag.fpu_vfpu_ok = report.fpu_vfpu_ok;
        diag.loader_ok = report.loader_ok;
        diag.hle_ge_ok = report.hle_ge_ok;
        diag.audio_ready = p5psp::platform::is_audio_ready();
        diag.pad_connected = pad.connected;
        diag.rdna2_active = last_gpu_bg_ok;
        diag.frosted_blur_active = last_blur_ok;
        diag.worker_lanes = pool_lanes;
        diag.bus_faults = report.bus_faults;
        diag.pad_buttons = pad.buttons;
        diag.pad_lx = pad.lx;
        diag.pad_ly = pad.ly;
        diag.pad_rx = pad.rx;
        diag.pad_ry = pad.ry;
        diag.pad_l2 = pad.l2;
        diag.pad_r2 = pad.r2;
        diag.pad_battery_bars = pad.battery_bars;
        diag.pad_charging = pad.is_charging;
        diag.net_connected = net.connected;
        diag.net_is_wifi = net.is_wifi;
        diag.net_signal_percent = net.signal_percent;
        std::snprintf(diag.net_ip, sizeof(diag.net_ip), "%s", net.ip_address);
        diag.ui_gpu_bg_us = last_gpu_bg_us;
        diag.ui_cpu_us = last_cpu_ui_us;
        diag.ui_blit_us = last_blit_us;
        diag.ui_fps = live_ui_fps;
        diag.ui_frame_count = ui_frame_counter;
        diag.audio_queued_frames = static_cast<std::uint32_t>(p5psp::platform::queued_audio_frames());
        std::snprintf(diag.last_game_title, sizeof(diag.last_game_title), "%s", g_os->last_session.title);
        std::snprintf(diag.last_game_disc_id, sizeof(diag.last_game_disc_id), "%s", g_os->last_session.disc_id);
        diag.last_emu_fps = g_os->last_session.fps;
        diag.last_emu_us = g_os->last_session.avg_emu_us;
        diag.last_blit_us = g_os->last_session.avg_blit_us;
        diag.last_ge_gpu_dispatches = g_os->last_session.ge_gpu_dispatches;
        diag.last_ge_gpu_us = g_os->last_session.ge_gpu_us;
        diag.last_cycles_per_frame = g_os->last_session.cycles_per_frame;
        diag.last_compiled_blocks = g_os->last_session.compiled_blocks;
        diag.last_unresolved_nids = g_os->last_session.unresolved_nids;
        diag.last_session_frames = g_os->last_session.session_frames;
        diag.last_render_mode = g_os->last_session.render_mode;
        diag.last_display_shader = g_os->last_session.display_shader;
        std::snprintf(diag.gpu_probe_summary, sizeof(diag.gpu_probe_summary), "%s", gpu_probe.summary);
        g_os->shell.set_diagnostics(diag);

        {
            const std::size_t sel = g_os->shell.selected_game();
            const char* cur_did = (g_art_cache && sel < game_count && sel < LauncherArtCache::kMaxGames &&
                                   g_art_cache->meta[sel].disc_id[0] != '\0')
                                      ? g_art_cache->meta[sel].disc_id
                                      : "PSP";
            const char* cur_title = (sel < game_count && games[sel].title[0] != '\0') ? games[sel].title : "P5PSP";
            g_adhoc_hub.set_identity(g_os->shell.settings().player_nickname, cur_did, cur_title);
            g_adhoc_hub.poll_tick(ui_loop_now_us);

            p5psp::ui::ShellHubState hs{};
            hs.connected = g_adhoc_hub.is_connected();
            hs.connecting = (g_adhoc_hub.conn_state() == p5psp::core::HubConnState::Connecting);
            hs.online_mode = (g_adhoc_hub.mode() == p5psp::core::HubMode::OnlineHub);
            hs.online_players = g_adhoc_hub.online_players();
            hs.active_room_id = g_adhoc_hub.current_room_id();
            hs.active_room_peers = static_cast<std::uint8_t>(g_adhoc_hub.peer_count());
            hs.active_room_allow_cheats = g_adhoc_hub.current_room_allows_cheats();
            std::snprintf(hs.active_room_disc, sizeof(hs.active_room_disc), "%s", g_adhoc_hub.current_room_disc_id());
            std::snprintf(hs.active_room_title, sizeof(hs.active_room_title), "%s", g_adhoc_hub.current_room_title());
            std::snprintf(hs.hub_host, sizeof(hs.hub_host), "%s", g_adhoc_hub.hub_host());
            hs.hub_port = g_adhoc_hub.hub_port();
            g_adhoc_hub.format_local_mac(hs.local_mac, sizeof(hs.local_mac));
            std::snprintf(hs.discord_link_code, sizeof(hs.discord_link_code), "%s", g_adhoc_hub.link_code());
            hs.account_signed_in = g_adhoc_hub.account_signed_in();
            hs.account_rooms_hosted = g_adhoc_hub.account_rooms_hosted();
            hs.account_rooms_joined = g_adhoc_hub.account_rooms_joined();
            hs.account_friends_online = g_adhoc_hub.account_friends_online();
            std::snprintf(hs.account_username, sizeof(hs.account_username), "%s", g_adhoc_hub.account_username());
            std::snprintf(hs.account_display_name, sizeof(hs.account_display_name), "%s", g_adhoc_hub.account_display_name());
            std::snprintf(hs.account_status_msg, sizeof(hs.account_status_msg), "%s", g_adhoc_hub.account_status_msg());
            static std::uint32_t s_last_acct_seq = 0u;
            if (g_adhoc_hub.account_event_seq() != s_last_acct_seq) {
                s_last_acct_seq = g_adhoc_hub.account_event_seq();
                if (g_adhoc_hub.account_signed_in()) {
                    char amsg[96];
                    std::snprintf(amsg, sizeof(amsg), "@%s  -  %s",
                                  g_adhoc_hub.account_username(),
                                  g_adhoc_hub.account_status_msg()[0] ? g_adhoc_hub.account_status_msg() : "Signed in!");
                    g_os->shell.show_toast("P5PSP ACCOUNT", amsg, p5psp::ui::theme::kAccentEmerald);
                    g_os->sfx.play(p5psp::ui::UiSound::Toast);
                } else if (g_adhoc_hub.account_last_error()) {
                    g_os->shell.show_toast("ACCOUNT ERROR",
                                           g_adhoc_hub.account_status_msg()[0] ? g_adhoc_hub.account_status_msg() : "Sign-in failed",
                                           p5psp::ui::theme::kAccentRose);
                    g_os->sfx.play(p5psp::ui::UiSound::Error);
                } else {
                    g_os->shell.show_toast("SIGNED OUT", "P5PSP Account disconnected", p5psp::ui::theme::kAccentAmber);
                }
            }
            hs.packets_sent = g_adhoc_hub.packets_sent();
            hs.packets_recv = g_adhoc_hub.packets_recv();
            const std::size_t rn = g_adhoc_hub.room_count() < p5psp::ui::ShellHubState::kMaxVisibleRooms
                                       ? g_adhoc_hub.room_count()
                                       : p5psp::ui::ShellHubState::kMaxVisibleRooms;
            hs.room_count = rn;
            for (std::size_t i = 0u; i < rn; ++i) {
                hs.rooms[i] = g_adhoc_hub.rooms()[i];
            }
            const std::size_t sn = g_adhoc_hub.social_count() < p5psp::ui::ShellHubState::kMaxSocialEntries
                                       ? g_adhoc_hub.social_count()
                                       : p5psp::ui::ShellHubState::kMaxSocialEntries;
            hs.social_count = sn;
            for (std::size_t i = 0u; i < sn; ++i) {
                hs.social_entries[i] = g_adhoc_hub.social_entries()[i];
            }
            const std::size_t cn = g_adhoc_hub.chat_count() < p5psp::ui::ShellHubState::kMaxChatMessages
                                       ? g_adhoc_hub.chat_count()
                                       : p5psp::ui::ShellHubState::kMaxChatMessages;
            hs.chat_count = cn;
            for (std::size_t i = 0u; i < cn; ++i) {
                hs.chat_messages[i] = g_adhoc_hub.chat_messages()[i];
            }
            g_os->shell.set_hub_state(hs);
        }

        const auto step = g_os->shell.update_60hz(pad, &g_os->sfx);

        if (step.favorite_toggled && step.game_index < game_count && g_art_cache) {
            const auto& m = g_art_cache->meta[step.game_index];
            const char* key = m.disc_id[0] ? m.disc_id : games[step.game_index].title;
            (void)g_os->lib_stats.toggle_favorite(key);
            (void)p5psp::core::save_library_stats(g_os->lib_stats);
        }

        if (step.need_pic1_refresh && g_os->shell.selected_game() < game_count) {
            refresh_shell_pic1_crossfade(games.data(), game_count, g_os->shell.selected_game(), true);
            refresh_shell_save_states(games.data(), game_count, g_os->shell.selected_game());
        }
        if (step.need_snd0_load && step.game_index < game_count) {
            const std::size_t snd_len =
                read_game_snd0_bytes(games[step.game_index].path, g_os->snd0_buf, sizeof(g_os->snd0_buf));
            if (snd_len >= 64u) {
                (void)g_os->sfx.load_snd0_at3(g_os->snd0_buf, snd_len);
            } else {
                g_os->sfx.stop_music();
            }
        }

        if (step.action == p5psp::ui::ShellActionKind::RescanLibrary) {
            g_os->sfx.stop_music();
            populate_game_list(games.data(), games.size(), game_count);
            load_custom_avatar();
            sync_shell_library_and_saves(games.data(), game_count);
            refresh_shell_pic1_crossfade(games.data(), game_count, g_os->shell.selected_game(), false);
            refresh_shell_save_states(games.data(), game_count, g_os->shell.selected_game());
            std::snprintf(action_line, sizeof(action_line), "Found %zu launch targets", game_count);
            g_os->shell.show_toast("LIBRARY UPDATED", action_line, p5psp::ui::theme::kAccentPsBlue);
            g_os->sfx.play(p5psp::ui::UiSound::Toast);
        } else if (step.action == p5psp::ui::ShellActionKind::ExportDebugReport) {
            char dbg_path[160]{};
            const bool ok = write_debug_report_files(diag, g_os->sfx.is_music_playing(), dbg_path, sizeof(dbg_path));
            std::snprintf(action_line, sizeof(action_line), "%s", ok ? dbg_path : "Write failed");
            p5psp::platform::log_info(ok ? "Debug report exported" : "Debug report export failed");
            g_os->shell.show_toast(ok ? "DEBUG REPORT SAVED" : "DEBUG EXPORT FAILED",
                                   action_line,
                                   ok ? p5psp::ui::theme::kAccentEmerald : p5psp::ui::theme::kAccentRose);
            g_os->sfx.play(ok ? p5psp::ui::UiSound::Toast : p5psp::ui::UiSound::Error);
        } else if (step.action == p5psp::ui::ShellActionKind::ExportBackup) {
            char dst[160]{};
            const std::size_t n = p5psp::core::export_persistent_backup(nullptr, dst, sizeof(dst));
            std::snprintf(action_line, sizeof(action_line), "Exported %zu files -> %s", n, dst);
            p5psp::platform::log_info(action_line);
            g_os->shell.show_toast("BACKUP EXPORTED", action_line, p5psp::ui::theme::kAccentEmerald);
            g_os->sfx.play(p5psp::ui::UiSound::Toast);
        } else if (step.action == p5psp::ui::ShellActionKind::DeleteScreenshot &&
                   step.screenshot_index < g_os->shot_count) {
            const char* del_path = g_os->shots[step.screenshot_index].path;
            if (p5psp::platform::delete_file(del_path)) {
                sync_shell_library_and_saves(games.data(), game_count);
                g_os->shell.show_toast("SCREENSHOT DELETED", del_path, p5psp::ui::theme::kAccentAmber);
            }
        } else if (step.action == p5psp::ui::ShellActionKind::ImportBackup) {
            char src[160]{};
            const std::size_t n = p5psp::core::import_persistent_backup(nullptr, src, sizeof(src));
            refresh_game_badges(game_count);
            sync_shell_library_and_saves(games.data(), game_count);
            std::snprintf(action_line, sizeof(action_line), "Imported %zu files <- %s", n, src);
            p5psp::platform::log_info(action_line);
            g_os->shell.show_toast("BACKUP IMPORTED", action_line, p5psp::ui::theme::kAccentPsBlue);
            g_os->sfx.play(p5psp::ui::UiSound::Toast);
        } else if (step.action == p5psp::ui::ShellActionKind::HubSetModeLan) {
            g_adhoc_hub.set_mode(p5psp::core::HubMode::LocalLan);
        } else if (step.action == p5psp::ui::ShellActionKind::HubSetModeOnline) {
            g_adhoc_hub.set_mode(p5psp::core::HubMode::OnlineHub);
        } else if (step.action == p5psp::ui::ShellActionKind::HubRefreshRooms) {
            g_adhoc_hub.request_room_list(nullptr);
            g_os->shell.show_toast("ROOMS REFRESHED",
                                   g_adhoc_hub.is_connected() ? "Synced live lobbies from Hub" : "Broadcasting LAN scan",
                                   p5psp::ui::theme::kAccentPsBlue);
        } else if (step.action == p5psp::ui::ShellActionKind::DeleteGame && step.game_index < game_count) {
            g_os->sfx.stop_music();
            char del_title[64]{};
            char del_path[256]{};
            std::snprintf(del_title, sizeof(del_title), "%s", games[step.game_index].title);
            std::snprintf(del_path, sizeof(del_path), "%s", games[step.game_index].path);
            if (del_path[0] != '\0' && std::strcmp(del_path, "__BUILTIN__") != 0 &&
                p5psp::platform::delete_file(del_path)) {
                populate_game_list(games.data(), games.size(), game_count);
                sync_shell_library_and_saves(games.data(), game_count);
                refresh_shell_pic1_crossfade(games.data(), game_count, g_os->shell.selected_game(), false);
                refresh_shell_save_states(games.data(), game_count, g_os->shell.selected_game());
                std::snprintf(action_line, sizeof(action_line), "Deleted %s", del_title);
                p5psp::platform::log_info(action_line);
                g_os->shell.show_toast("GAME DELETED", del_title, p5psp::ui::theme::kAccentAmber);
                g_os->sfx.play(p5psp::ui::UiSound::Toast);
            } else {
                g_os->shell.show_toast("DELETE FAILED", "Read-only storage or file locked", p5psp::ui::theme::kAccentRose);
                g_os->sfx.play(p5psp::ui::UiSound::Error);
            }
        } else if (step.action == p5psp::ui::ShellActionKind::HubHostRoom) {
            const std::size_t gi = step.game_index < game_count ? step.game_index : 0u;
            const char* did = (g_art_cache && gi < game_count && gi < LauncherArtCache::kMaxGames &&
                               g_art_cache->meta[gi].disc_id[0] != '\0')
                                  ? g_art_cache->meta[gi].disc_id
                                  : "PSP";
            const char* ttl = (gi < game_count && games[gi].title[0] != '\0') ? games[gi].title : did;
            g_adhoc_hub.host_or_join_room(did, ttl, 0u, 4u, step.hub_allow_cheats);
            g_os->shell.show_toast(step.hub_allow_cheats ? "HOSTING ROOM (CHEATS ON)" : "HOSTING FAIR PLAY ROOM",
                                   ttl, p5psp::ui::theme::kAccentEmerald);
            g_os->sfx.play(p5psp::ui::UiSound::Toast);
        } else if (step.action == p5psp::ui::ShellActionKind::HubJoinRoom) {
            const char* did = "P5BREW";
            const char* ttl = "Ad-Hoc Session";
            for (std::size_t i = 0u; i < g_adhoc_hub.room_count(); ++i) {
                if (g_adhoc_hub.rooms()[i].room_id == step.hub_room_id) {
                    did = g_adhoc_hub.rooms()[i].disc_id;
                    ttl = g_adhoc_hub.rooms()[i].game_title;
                    break;
                }
            }
            g_adhoc_hub.host_or_join_room(did, ttl, step.hub_room_id, 4u);
            g_os->shell.show_toast("JOINING ROOM", ttl, p5psp::ui::theme::kAccentPsBlue);
            g_os->sfx.play(p5psp::ui::UiSound::Toast);
        } else if (step.action == p5psp::ui::ShellActionKind::HubLeaveRoom) {
            g_adhoc_hub.leave_room();
            g_os->shell.show_toast("LEFT ROOM", "Disconnected from Ad-Hoc lobby", p5psp::ui::theme::kAccentAmber);
        } else if (step.action == p5psp::ui::ShellActionKind::HubSetEndpoint) {
            if (g_adhoc_hub.set_hub_endpoint(step.hub_endpoint, p5psp::core::AdhocHubClient::kDefaultHubPort, true)) {
                g_os->shell.show_toast("HUB SERVER UPDATED", g_adhoc_hub.hub_host(), p5psp::ui::theme::kAccentEmerald);
                g_os->sfx.play(p5psp::ui::UiSound::Toast);
            } else {
                g_os->shell.show_toast("INVALID IP ADDRESS", "Use IPv4:Port e.g. 147.185.221.218:46999", p5psp::ui::theme::kAccentRose);
                g_os->sfx.play(p5psp::ui::UiSound::Error);
            }
        } else if (step.action == p5psp::ui::ShellActionKind::HubAuthLogin) {
            if (g_adhoc_hub.auth_login(step.auth_username, step.auth_password)) {
                g_os->shell.show_toast("SIGNING IN...", step.auth_username, p5psp::ui::theme::kAccentPsBlue);
            } else {
                g_os->shell.show_toast("HUB OFFLINE", "Cannot sign in while disconnected", p5psp::ui::theme::kAccentRose);
                g_os->sfx.play(p5psp::ui::UiSound::Error);
            }
        } else if (step.action == p5psp::ui::ShellActionKind::HubAuthRegister) {
            if (g_adhoc_hub.auth_register(step.auth_username, step.auth_password, g_os->shell.settings().player_nickname)) {
                g_os->shell.show_toast("CREATING ACCOUNT...", step.auth_username, p5psp::ui::theme::kAccentPsBlue);
            } else {
                g_os->shell.show_toast("HUB OFFLINE", "Cannot create account while disconnected", p5psp::ui::theme::kAccentRose);
                g_os->sfx.play(p5psp::ui::UiSound::Error);
            }
        } else if (step.action == p5psp::ui::ShellActionKind::HubAuthLogout) {
            g_adhoc_hub.auth_logout();
        } else if (step.action == p5psp::ui::ShellActionKind::HubSocialSync) {
            g_adhoc_hub.request_social_sync();
        } else if (step.action == p5psp::ui::ShellActionKind::HubSendChat) {
            const bool in_room = (g_adhoc_hub.current_room_id() != 0u);
            const std::uint8_t ch_type = in_room ? 1u : 2u;  // 1=Room Chat, 2=Friend DM (Global Chat disabled)
            const char* target = in_room ? "" : step.social_target;
            if (!in_room && target[0] == '\0') {
                g_os->shell.show_toast("SELECT FRIEND OR ROOM", "Global chat is disabled", p5psp::ui::theme::kAccentAmber);
            } else if (g_adhoc_hub.send_chat(ch_type, target, step.chat_text)) {
                g_os->shell.show_toast(in_room ? "ROOM CHAT SENT" : "DM SENT", step.chat_text, p5psp::ui::theme::kAccentPsBlue);
            } else {
                g_os->shell.show_toast("CHAT FAILED", "Verify account in Discord (/link-ps5) first", p5psp::ui::theme::kAccentRose);
            }
        } else if (step.action == p5psp::ui::ShellActionKind::HubFriendAction) {
            if (g_adhoc_hub.send_friend_action(step.friend_action, step.social_target)) {
                const char* flbl = (step.friend_action == 0u) ? "FRIEND REQUEST SENT"
                                 : (step.friend_action == 1u) ? "FRIEND ACCEPTED"
                                 : (step.friend_action == 2u) ? "REQUEST DECLINED"
                                                              : "FRIEND REMOVED";
                g_os->shell.show_toast(flbl, step.social_target, p5psp::ui::theme::kAccentEmerald);
                g_adhoc_hub.request_social_sync();
            } else {
                g_os->shell.show_toast("SOCIAL ACTION FAILED", "Sign in & connect to Hub first", p5psp::ui::theme::kAccentRose);
            }
        } else if (step.action == p5psp::ui::ShellActionKind::DeleteSaveState && step.game_index < game_count) {
            const char* key = (g_art_cache && step.game_index < LauncherArtCache::kMaxGames &&
                               g_art_cache->meta[step.game_index].disc_id[0] != '\0')
                                  ? g_art_cache->meta[step.game_index].disc_id
                                  : games[step.game_index].title;
            if (p5psp::core::delete_save_state_slot(key, step.state_slot)) {
                refresh_shell_save_states(games.data(), game_count, g_os->shell.selected_game());
                std::snprintf(action_line, sizeof(action_line), "Deleted Slot %u for %s",
                              static_cast<unsigned>(step.state_slot + 1u), key);
                g_os->shell.show_toast("SAVE STATE DELETED", action_line, p5psp::ui::theme::kAccentAmber);
            }
        } else if ((step.action == p5psp::ui::ShellActionKind::LaunchGame ||
                    step.action == p5psp::ui::ShellActionKind::LaunchSaveState) &&
                   step.game_index < game_count) {
            g_os->sfx.stop_music();
            p5psp::platform::clear_audio_queue();
            bool def_zoom = true;
            RenderMode def_mode = RenderMode::Hd4x;
            const int autoload_slot =
                (step.action == p5psp::ui::ShellActionKind::LaunchSaveState) ? static_cast<int>(step.state_slot) : -1;
            const std::uint64_t sess_t0 = p5psp::platform::monotonic_time_us();
            (void)launch_selected_game(video,
                                       frame0,
                                       frame1,
                                       active_buf,
                                       flip_arg,
                                       games[step.game_index],
                                       def_zoom,
                                       def_mode,
                                       action_line,
                                       sizeof(action_line),
                                       autoload_slot);
            const std::uint64_t sess_dt = p5psp::platform::monotonic_time_us() - sess_t0;
            const std::uint32_t sess_secs = static_cast<std::uint32_t>(sess_dt / 1000000ULL);
            if (g_art_cache && step.game_index < LauncherArtCache::kMaxGames) {
                const auto& m = g_art_cache->meta[step.game_index];
                const char* key = m.disc_id[0] ? m.disc_id : games[step.game_index].title;
                g_os->lib_stats.record_session(key, sess_secs);
                (void)p5psp::core::save_library_stats(g_os->lib_stats);
            }
            refresh_game_badges(game_count);
            sync_shell_library_and_saves(games.data(), game_count);
            refresh_shell_save_states(games.data(), game_count, g_os->shell.selected_game());
            g_os->shell.show_toast("RETURNED TO HOME", action_line, p5psp::ui::theme::kAccentPsBlue);
        }

        const std::uint64_t t_ui0 = p5psp::platform::monotonic_time_us();
        bool gpu_bg_ok = false;
        bool blur_ok = false;
        if (g_rdna2_gpu.ready()) {
            if (g_os->shell.wants_pic_backdrop() && g_art_cache) {
                g_rdna2_gpu.sync_ui_backdrop_art(g_art_cache->has_pic1 ? g_art_cache->pic1_rgba : nullptr,
                                                 g_art_cache->pic1_w,
                                                 g_art_cache->pic1_h,
                                                 g_art_cache->has_pic1 ? g_pic_curr_gen : 0u,
                                                 g_os->has_prev_pic1 ? g_os->prev_pic1_rgba : nullptr,
                                                 g_os->prev_pic1_w,
                                                 g_os->prev_pic1_h,
                                                 g_os->has_prev_pic1 ? g_pic_prev_gen : 0u);
            } else {
                g_rdna2_gpu.sync_ui_backdrop_art(nullptr, 0u, 0u, 0u, nullptr, 0u, 0u, 0u);
            }
            gpu_bg_ok = g_rdna2_gpu.render_xmb_backdrop_1080p(g_os->shell.time_sec(),
                                                              g_os->shell.pic_fade_u8(),
                                                              g_os->shell.wants_waves(),
                                                              nullptr,
                                                              g_os->shell.active_accent1_rgb(),
                                                              g_os->shell.active_accent2_rgb(),
                                                              g_os->shell.cam_zoom(),
                                                              g_os->shell.cam_pan_x());
            if (gpu_bg_ok && g_os->shell.wants_frosted_glass() && g_rdna2_gpu.build_frosted_backdrop_blur()) {
                canvas.attach_blur_backdrop(g_rdna2_gpu.ui_blur_fb(),
                                            p5psp::platform::Ps5Rdna2Gpu::kBlurWidth,
                                            p5psp::platform::Ps5Rdna2Gpu::kBlurHeight);
                blur_ok = true;
            } else {
                canvas.detach_blur_backdrop();
            }
        } else {
            canvas.detach_blur_backdrop();
        }
        const std::uint64_t t_bg1 = p5psp::platform::monotonic_time_us();
        g_os->shell.render(canvas, g_os->font, &g_os->sfx, gpu_bg_ok);
        const std::uint64_t t_ui1 = p5psp::platform::monotonic_time_us();

        wait_until_flip_complete(video);
        const std::uint32_t back_buf = (active_buf + 1u) % static_cast<std::uint32_t>(kVideoBufCount);
        std::uint32_t* back_ptr = g_video_frames[back_buf];
        present_ui_linear_to_videoout(back_ptr, ui_linear_fb);
        const std::uint64_t t_ui2 = p5psp::platform::monotonic_time_us();
        last_gpu_bg_us = static_cast<std::uint32_t>(t_bg1 - t_ui0);
        last_cpu_ui_us = static_cast<std::uint32_t>(t_ui1 - t_bg1);
        last_blit_us = static_cast<std::uint32_t>(t_ui2 - t_ui1);
        last_gpu_bg_ok = gpu_bg_ok;
        last_blur_ok = blur_ok;
        if (ui_frame_counter == 60u) {
            char ui_perf[160];
            std::snprintf(ui_perf,
                          sizeof(ui_perf),
                          "UI Perf @%lluF (%s): gpu_bg=%uus cpu_ui=%uus blit=%uus",
                          static_cast<unsigned long long>(ui_frame_counter),
                          gpu_bg_ok ? "RDNA2" : "CPU",
                          last_gpu_bg_us,
                          last_cpu_ui_us,
                          last_blit_us);
            p5psp::platform::log_info(ui_perf);
        }
        ++ui_frame_counter;

        if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
            active_buf = back_buf;
        }
        (void)sceVideoOutWaitVblank(video);
    }
}
