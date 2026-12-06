#include <array>
#include <bit>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "core/config/game_config.hpp"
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
constexpr std::size_t kFrameBytes = 0x1000000u;
constexpr std::size_t kActiveFrameBytes = 0x870000u;  // 9 x 15 64KiB macro-tiles covering 1920x1080
constexpr std::size_t kMemoryBytes = kFrameBytes * 2u;
constexpr std::size_t kMemoryAlign = 0x200000u;
constexpr int kMemTypeWcGarlic = 3;
constexpr int kMapProtRwGpu = 0x33;
constexpr std::uint64_t kPixelFormatRgba8Srgb = UINT64_C(0x8000000022000000);

constexpr unsigned kViewport3xX = 240u;
constexpr unsigned kViewport3xY = 132u;
constexpr unsigned kViewport3xW = 480u * 3u;
constexpr unsigned kViewport3xH = 272u * 3u;

// Keep large emulator/blitter state in BSS instead of the PS5 main thread stack.
p5psp::hle::PspHleKernel g_hle{};
p5psp::core::DiscCache g_disc_cache{};
p5psp::platform::GuestMemoryBlock g_hd_mem{};
p5psp::gpu::PspGe::HdRenderContext* g_hd_ctx = nullptr;

struct LauncherArtCache {
    static constexpr std::size_t kMaxGames = 16u;
    static constexpr std::uint32_t kIconMaxW = 144u;
    static constexpr std::uint32_t kIconMaxH = 80u;
    static constexpr std::uint32_t kPicMaxW = 480u;
    static constexpr std::uint32_t kPicMaxH = 272u;
    static constexpr std::size_t kPngFileCap = 512u * 1024u;
    static constexpr std::size_t kScratchCap = 1536u * 1024u;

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
    int pic1_game_idx = -1;
    bool has_pic1 = false;
    std::uint32_t pic1_w = 0u;
    std::uint32_t pic1_h = 0u;
    std::uint32_t pic1_rgba[kPicMaxW * kPicMaxH]{};
    bool has_pic0 = false;
    std::uint32_t pic0_w = 0u;
    std::uint32_t pic0_h = 0u;
    std::uint32_t pic0_rgba[kPicMaxW * kPicMaxH]{};
    std::uint32_t temp_decode_rgba[kPicMaxW * kPicMaxH]{};
    std::uint8_t png_file_buf[kPngFileCap]{};
    std::uint8_t decode_scratch[kScratchCap]{};

    // Per-save decoded ICON0.PNG thumbnails + parsed PARAM.SFO titles/details
    struct SaveMeta {
        char savedata_title[64]{};
        char savedata_detail[128]{};
        bool has_icon = false;
        std::uint32_t icon_w = 0u;
        std::uint32_t icon_h = 0u;
        std::uint32_t icon_rgba[kIconMaxW * kIconMaxH]{};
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

    p5psp::ui::UiFontAtlas font{};
    p5psp::ui::UiSoundscape sfx{};
    p5psp::ui::UiShell shell{};
    p5psp::ui::UiControlCenter control_center{};
    p5psp::core::LibraryStatsStore lib_stats{};
    bool has_prev_pic1 = false;
    std::uint32_t prev_pic1_w = 0u;
    std::uint32_t prev_pic1_h = 0u;
    std::uint32_t prev_pic1_rgba[LauncherArtCache::kPicMaxW * LauncherArtCache::kPicMaxH]{};
    std::uint8_t snd0_buf[p5psp::ui::UiSoundscape::kMaxSnd0Bytes]{};
    // Screenshot capture + gallery storage (zero heap, lives in DMEM)
    std::uint32_t shot_capture_rgba[kShotW * kShotH]{};
    std::uint8_t shot_png_buf[kShotPngCap]{};
    ShotSlot shots[p5psp::ui::UiShell::kMaxScreenshots]{};
    std::size_t shot_count = 0u;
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
std::array<std::uint32_t, p5psp::gpu::PspGe::kScreenWidth> g_row_rgba{};
std::array<std::array<std::uint32_t, p5psp::gpu::PspGe::kScreenWidth>, 2u> g_row_pair{};
std::array<std::array<std::uint32_t, kFrameWidth>, 2u> g_hrow_4x{};
std::array<std::array<std::uint32_t, kViewport3xW>, 3u> g_hrow_3x{};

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

struct Glyph {
    char ch;
    std::array<std::uint8_t, 7> rows;
};

constexpr std::array<Glyph, 53> kGlyphs{{
    {' ', {0, 0, 0, 0, 0, 0, 0}},
    {'-', {0, 0, 0, 31, 0, 0, 0}},
    {'_', {0, 0, 0, 0, 0, 0, 31}},
    {'.', {0, 0, 0, 0, 0, 12, 12}},
    {',', {0, 0, 0, 0, 12, 12, 8}},
    {':', {0, 12, 12, 0, 12, 12, 0}},
    {'/', {1, 2, 2, 4, 8, 8, 16}},
    {'%', {25, 25, 2, 4, 8, 19, 19}},
    {'&', {12, 18, 20, 8, 21, 18, 13}},
    {'=', {0, 0, 31, 0, 31, 0, 0}},
    {'+', {0, 4, 4, 31, 4, 4, 0}},
    {'[', {14, 8, 8, 8, 8, 8, 14}},
    {']', {14, 2, 2, 2, 2, 2, 14}},
    {'(', {2, 4, 8, 8, 8, 4, 2}},
    {')', {8, 4, 2, 2, 2, 4, 8}},
    {'<', {2, 4, 8, 16, 8, 4, 2}},
    {'>', {8, 4, 2, 1, 2, 4, 8}},
    {'0', {14, 17, 19, 21, 25, 17, 14}},
    {'1', {4, 12, 4, 4, 4, 4, 14}},
    {'2', {14, 17, 1, 2, 4, 8, 31}},
    {'3', {30, 1, 1, 14, 1, 1, 30}},
    {'4', {2, 6, 10, 18, 31, 2, 2}},
    {'5', {31, 16, 16, 30, 1, 1, 30}},
    {'6', {14, 16, 16, 30, 17, 17, 14}},
    {'7', {31, 1, 2, 4, 8, 8, 8}},
    {'8', {14, 17, 17, 14, 17, 17, 14}},
    {'9', {14, 17, 17, 15, 1, 1, 14}},
    {'A', {14, 17, 17, 31, 17, 17, 17}},
    {'B', {30, 17, 17, 30, 17, 17, 30}},
    {'C', {14, 17, 16, 16, 16, 17, 14}},
    {'D', {30, 17, 17, 17, 17, 17, 30}},
    {'E', {31, 16, 16, 30, 16, 16, 31}},
    {'F', {31, 16, 16, 30, 16, 16, 16}},
    {'G', {14, 17, 16, 23, 17, 17, 14}},
    {'H', {17, 17, 17, 31, 17, 17, 17}},
    {'I', {31, 4, 4, 4, 4, 4, 31}},
    {'J', {7, 2, 2, 2, 18, 18, 12}},
    {'K', {17, 18, 20, 24, 20, 18, 17}},
    {'L', {16, 16, 16, 16, 16, 16, 31}},
    {'M', {17, 27, 21, 21, 17, 17, 17}},
    {'N', {17, 25, 21, 19, 17, 17, 17}},
    {'O', {14, 17, 17, 17, 17, 17, 14}},
    {'P', {30, 17, 17, 30, 16, 16, 16}},
    {'Q', {14, 17, 17, 17, 21, 18, 13}},
    {'R', {30, 17, 17, 30, 20, 18, 17}},
    {'S', {15, 16, 16, 14, 1, 1, 30}},
    {'T', {31, 4, 4, 4, 4, 4, 4}},
    {'U', {17, 17, 17, 17, 17, 17, 14}},
    {'V', {17, 17, 17, 17, 17, 10, 4}},
    {'W', {17, 17, 17, 21, 21, 27, 17}},
    {'X', {17, 17, 10, 4, 10, 17, 17}},
    {'Y', {17, 17, 10, 4, 4, 4, 4}},
    {'Z', {31, 1, 2, 4, 8, 16, 31}},
}};

const std::array<std::uint8_t, 7>& glyph_rows(char ch) noexcept {
    if (ch >= 'a' && ch <= 'z') {
        ch = static_cast<char>(ch - ('a' - 'A'));
    }
    for (const auto& g : kGlyphs) {
        if (g.ch == ch) {
            return g.rows;
        }
    }
    return kGlyphs.front().rows;
}

[[nodiscard]] constexpr std::uint32_t y_tile_blk(unsigned y) noexcept {
    constexpr std::uint32_t kBlocksPerRow = (kFrameWidth + 127u) >> 7;
    return ((y >> 7) * kBlocksPerRow) << 16;
}

[[nodiscard]] constexpr std::uint32_t y_tile_xor(unsigned y) noexcept {
    return ((y << 4) & 0x70u) ^ ((y << 5) & 0xf00u) ^ ((y << 9) & 0x1000u) ^ ((y << 8) & 0x4000u);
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

void draw_text(std::uint32_t* pixels, unsigned x, unsigned y, std::string_view text, unsigned scale, std::uint32_t color) noexcept {
    for (const char c : text) {
        const auto& rows = glyph_rows(c);
        for (unsigned r = 0; r < rows.size(); ++r) {
            for (unsigned col = 0; col < 5; ++col) {
                if ((rows[r] & (1u << (4u - col))) != 0u) {
                    fill_rect(pixels, x + col * scale, y + r * scale, scale, scale, color);
                }
            }
        }
        x += 6u * scale;
        if (x >= kFrameWidth) {
            return;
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

void expand_row_3x_bilinear(const std::uint32_t* src480, std::uint32_t* dst1440) noexcept {
    for (std::uint32_t sx = 0u; sx < 480u; ++sx) {
        const std::uint32_t cl = src480[(sx > 0u) ? (sx - 1u) : 0u];
        const std::uint32_t cc = src480[sx];
        const std::uint32_t cr = src480[(sx + 1u < 480u) ? (sx + 1u) : 479u];
        const std::uint32_t base = sx * 3u;
        dst1440[base + 0u] = (cc == cl) ? cc : mix75_25(cc, cl);
        dst1440[base + 1u] = cc;
        dst1440[base + 2u] = (cc == cr) ? cc : mix75_25(cc, cr);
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

// Fast 4x crisp nearest-neighbor fullscreen blitter: maps PSP rows y=1..270 -> 1920x1080 via 64-byte WC bursts.
void blit_psp_4x_fullscreen(std::uint32_t* ps5_fb,
                            const p5psp::core::PspMemory& mem,
                            const p5psp::hle::DisplayState& disp) noexcept {
    auto* bytes = reinterpret_cast<std::uint8_t*>(ps5_fb);
    for (std::uint32_t sy = 0u; sy < 270u; ++sy) {
        p5psp::gpu::PspGe::render_row_to_rgba480(
            mem, disp.framebuf_addr, disp.buffer_width, disp.pixel_format, sy + 1u, g_row_rgba.data());
        const unsigned dst_y = sy * 4u;
        const std::uint32_t yb = y_tile_blk(dst_y);
        const std::uint32_t yx = y_tile_xor(dst_y);
        for (std::uint32_t sx = 0u; sx < 480u; ++sx) {
            const std::uint32_t color = g_row_rgba[sx];
            const unsigned dst_x = sx * 4u;
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[dst_x] + (yx ^ g_x_xor[dst_x]));
            auto* block = reinterpret_cast<std::uint32_t*>(bytes + off);
            for (unsigned k = 0u; k < 16u; ++k) {
                block[k] = color;
            }
        }
    }
}

// Smooth center-aligned 3x bilinear blitter: maps all 480x272 PSP pixels -> 1440x816 centered at (240, 132).
void blit_psp_3x_centered_smooth(std::uint32_t* ps5_fb,
                                 const p5psp::core::PspMemory& mem,
                                 const p5psp::hle::DisplayState& disp) noexcept {
    auto* bytes = reinterpret_cast<std::uint8_t*>(ps5_fb);
    p5psp::gpu::PspGe::render_row_to_rgba480(
        mem, disp.framebuf_addr, disp.buffer_width, disp.pixel_format, 0u, g_row_rgba.data());
    expand_row_3x_bilinear(g_row_rgba.data(), g_hrow_3x[0].data());
    std::memcpy(g_hrow_3x[2].data(), g_hrow_3x[0].data(), kViewport3xW * sizeof(std::uint32_t));

    for (std::uint32_t sy = 0u; sy < p5psp::gpu::PspGe::kScreenHeight; ++sy) {
        const std::uint32_t prev_slot = (sy + 2u) % 3u;
        const std::uint32_t cur_slot = sy % 3u;
        const std::uint32_t next_slot = (sy + 1u) % 3u;

        if (sy + 1u < p5psp::gpu::PspGe::kScreenHeight) {
            p5psp::gpu::PspGe::render_row_to_rgba480(
                mem, disp.framebuf_addr, disp.buffer_width, disp.pixel_format, sy + 1u, g_row_rgba.data());
            expand_row_3x_bilinear(g_row_rgba.data(), g_hrow_3x[next_slot].data());
        } else {
            std::memcpy(g_hrow_3x[next_slot].data(),
                        g_hrow_3x[cur_slot].data(),
                        kViewport3xW * sizeof(std::uint32_t));
        }

        const std::uint32_t* hp = g_hrow_3x[prev_slot].data();
        const std::uint32_t* hc = g_hrow_3x[cur_slot].data();
        const std::uint32_t* hn = g_hrow_3x[next_slot].data();
        const unsigned base_y = kViewport3xY + sy * 3u;

        {
            const std::uint32_t yb = y_tile_blk(base_y);
            const std::uint32_t yx = y_tile_xor(base_y);
            for (unsigned dx = 0u; dx < kViewport3xW; ++dx) {
                const std::uint32_t cc = hc[dx];
                const std::uint32_t cp = hp[dx];
                const unsigned x = kViewport3xX + dx;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) =
                    (cc == cp) ? cc : mix75_25(cc, cp);
            }
        }
        {
            const std::uint32_t yb = y_tile_blk(base_y + 1u);
            const std::uint32_t yx = y_tile_xor(base_y + 1u);
            for (unsigned dx = 0u; dx < kViewport3xW; ++dx) {
                const unsigned x = kViewport3xX + dx;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) = hc[dx];
            }
        }
        {
            const std::uint32_t yb = y_tile_blk(base_y + 2u);
            const std::uint32_t yx = y_tile_xor(base_y + 2u);
            for (unsigned dx = 0u; dx < kViewport3xW; ++dx) {
                const std::uint32_t cc = hc[dx];
                const std::uint32_t cn = hn[dx];
                const unsigned x = kViewport3xX + dx;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) =
                    (cc == cn) ? cc : mix75_25(cc, cn);
            }
        }
    }
}

// Crisp uncropped 3x pixel-perfect blitter: maps all 480x272 PSP pixels -> 1440x816 centered at (240, 132).
void blit_psp_3x_centered(std::uint32_t* ps5_fb,
                          const p5psp::core::PspMemory& mem,
                          const p5psp::hle::DisplayState& disp) noexcept {
    auto* bytes = reinterpret_cast<std::uint8_t*>(ps5_fb);
    for (std::uint32_t sy = 0u; sy < p5psp::gpu::PspGe::kScreenHeight; ++sy) {
        p5psp::gpu::PspGe::render_row_to_rgba480(
            mem, disp.framebuf_addr, disp.buffer_width, disp.pixel_format, sy, g_row_rgba.data());
        const unsigned base_y = kViewport3xY + sy * 3u;
        for (unsigned dy = 0u; dy < 3u; ++dy) {
            const unsigned dst_y = base_y + dy;
            const std::uint32_t yb = y_tile_blk(dst_y);
            const std::uint32_t yx = y_tile_xor(dst_y);
            for (std::uint32_t sx = 0u; sx < p5psp::gpu::PspGe::kScreenWidth; ++sx) {
                const std::uint32_t color = g_row_rgba[sx];
                const unsigned x0 = kViewport3xX + sx * 3u;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x0] + (yx ^ g_x_xor[x0]))) = color;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x0 + 1u] + (yx ^ g_x_xor[x0 + 1u]))) = color;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x0 + 2u] + (yx ^ g_x_xor[x0 + 2u]))) = color;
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

RenderMode next_render_mode(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return RenderMode::Hd2x;
        case RenderMode::Hd2x: return RenderMode::Hd4x;
        case RenderMode::Hd4x: return RenderMode::Native1x;
        case RenderMode::Native1x: return RenderMode::Hd15x;
    }
    return RenderMode::Hd2x;
}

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
        case RenderMode::Hd4x: (void)ge.set_hd_scale(4u, 1u); break;
    }
}

const char* render_mode_hud_short(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "HD1.5X";
        case RenderMode::Hd2x: return "HD2X  ";
        case RenderMode::Native1x: return "1XPAR ";
        case RenderMode::Hd4x: return "HD4X  ";
    }
    return "HD2X  ";
}

const char* render_mode_tag(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "HD1.5X";
        case RenderMode::Hd2x: return "HD2X";
        case RenderMode::Native1x: return "1XPAR";
        case RenderMode::Hd4x: return "HD4X";
    }
    return "HD2X";
}

const char* render_mode_toast(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "P5PSP Mode: HD 1.5X (720x408 Bilinear)";
        case RenderMode::Hd2x: return "P5PSP Mode: HD 2X (960x544 Bilinear)";
        case RenderMode::Native1x: return "P5PSP Mode: 1X PARALLEL (480x272)";
        case RenderMode::Hd4x: return "P5PSP Mode: HD 4X (1920x1088 Native RDNA2 1080p!)";
    }
    return "P5PSP Mode: HD 2X (960x544 Bilinear)";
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

// Parallel 16-strip 2x HD (960x544) -> 3X centered (1440x816 at 240,132) via exact 2->3 (1.5x) SWAR interpolation.
void blit_hd_3x_centered_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const HdBlitJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const std::uint32_t* const hd = job->hd_pixels;
    const std::uint32_t p0 = strip * 17u;
    const std::uint32_t p1 = (p0 + 17u < 272u) ? (p0 + 17u) : 272u;
    std::uint32_t h0[kViewport3xW];
    std::uint32_t h1[kViewport3xW];

    for (std::uint32_t pr = p0; pr < p1; ++pr) {
        const std::uint32_t* const r0 = hd + (pr * 2u) * p5psp::gpu::PspGe::kHdWidth;
        const std::uint32_t* const r1 = r0 + p5psp::gpu::PspGe::kHdWidth;
        for (std::uint32_t sx = 0u; sx < 480u; ++sx) {
            const std::uint32_t hx = sx * 2u;
            const std::uint32_t a0 = r0[hx] | 0xFF000000u;
            const std::uint32_t b0 = r0[hx + 1u] | 0xFF000000u;
            const std::uint32_t a1 = r1[hx] | 0xFF000000u;
            const std::uint32_t b1 = r1[hx + 1u] | 0xFF000000u;
            const std::uint32_t dx = sx * 3u;
            h0[dx + 0u] = a0;
            h0[dx + 1u] = (a0 == b0) ? a0 : mix50(a0, b0);
            h0[dx + 2u] = b0;
            h1[dx + 0u] = a1;
            h1[dx + 1u] = (a1 == b1) ? a1 : mix50(a1, b1);
            h1[dx + 2u] = b1;
        }

        const unsigned base_y = kViewport3xY + pr * 3u;
        {
            const std::uint32_t yb = y_tile_blk(base_y);
            const std::uint32_t yx = y_tile_xor(base_y);
            for (unsigned dx = 0u; dx < kViewport3xW; ++dx) {
                const unsigned x = kViewport3xX + dx;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) = h0[dx];
            }
        }
        {
            const std::uint32_t yb = y_tile_blk(base_y + 1u);
            const std::uint32_t yx = y_tile_xor(base_y + 1u);
            for (unsigned dx = 0u; dx < kViewport3xW; ++dx) {
                const unsigned x = kViewport3xX + dx;
                const std::uint32_t top = h0[dx];
                const std::uint32_t bot = h1[dx];
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) =
                    (top == bot) ? top : mix50(top, bot);
            }
        }
        {
            const std::uint32_t yb = y_tile_blk(base_y + 2u);
            const std::uint32_t yx = y_tile_xor(base_y + 2u);
            for (unsigned dx = 0u; dx < kViewport3xW; ++dx) {
                const unsigned x = kViewport3xX + dx;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) = h1[dx];
            }
        }
    }
}

// Parallel 16-strip 1.5x HD (720x408) -> 3X centered (1440x816 at 240,132): exact 2x integer scale in 4x4 WC bursts.
void blit_hd_15x_3x_centered_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const HdBlitJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const std::uint32_t* const hd = job->hd_pixels;
    const std::uint32_t ty0 = (strip * 204u) / 16u;
    const std::uint32_t ty1 = ((strip + 1u) * 204u) / 16u;

    for (std::uint32_t ty = ty0; ty < ty1; ++ty) {
        const std::uint32_t hy = ty * 2u;
        const std::uint32_t* const r0 = hd + hy * p5psp::gpu::PspGe::kHdWidth;
        const std::uint32_t* const r1 = r0 + p5psp::gpu::PspGe::kHdWidth;
        const unsigned dst_y = kViewport3xY + ty * 4u;
        const std::uint32_t yb = y_tile_blk(dst_y);
        const std::uint32_t yx = y_tile_xor(dst_y);

        for (std::uint32_t tx = 0u; tx < 360u; ++tx) {
            const unsigned dst_x = kViewport3xX + tx * 4u;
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

// Parallel 16-strip 1x (480x272 parallel HD buffer) -> 3X centered (1440x816 at 240,132): exact 3x integer scale.
void blit_hd_1x_3x_centered_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const HdBlitJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const std::uint32_t* const hd = job->hd_pixels;
    const std::uint32_t sy0 = strip * 17u;
    const std::uint32_t sy1 = (sy0 + 17u < 272u) ? (sy0 + 17u) : 272u;

    for (std::uint32_t sy = sy0; sy < sy1; ++sy) {
        const std::uint32_t* const r0 = hd + sy * p5psp::gpu::PspGe::kHdWidth;
        const unsigned base_y = kViewport3xY + sy * 3u;
        for (unsigned dy = 0u; dy < 3u; ++dy) {
            const unsigned dst_y = base_y + dy;
            const std::uint32_t yb = y_tile_blk(dst_y);
            const std::uint32_t yx = y_tile_xor(dst_y);
            for (std::uint32_t sx = 0u; sx < 480u; ++sx) {
                const std::uint32_t color = r0[sx] | 0xFF000000u;
                const unsigned x0 = kViewport3xX + sx * 3u;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x0] + (yx ^ g_x_xor[x0]))) = color;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x0 + 1u] + (yx ^ g_x_xor[x0 + 1u]))) = color;
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x0 + 2u] + (yx ^ g_x_xor[x0 + 2u]))) = color;
            }
        }
    }
}

void blit_hd_to_3x_centered_parallel(std::uint32_t* ps5_fb, const std::uint32_t* hd_pixels, std::uint32_t hd_w) noexcept {
    HdBlitJob job{reinterpret_cast<std::uint8_t*>(ps5_fb), hd_pixels};
    if (hd_w == 960u) {
        p5psp::platform::parallel_for(16u, &blit_hd_3x_centered_worker, &job);
    } else if (hd_w == 720u) {
        p5psp::platform::parallel_for(16u, &blit_hd_15x_3x_centered_worker, &job);
    } else {
        p5psp::platform::parallel_for(16u, &blit_hd_1x_3x_centered_worker, &job);
    }
}

void draw_game_hud_frame(std::uint32_t* ps5_fb, const char* title) noexcept {
    const std::uint32_t bg = rgba(7, 8, 13);
    const std::uint32_t border = rgba(255, 184, 56);
    const std::uint32_t white = rgba(247, 248, 252);
    const std::uint32_t accent = rgba(56, 217, 245);

    fill_rect(ps5_fb, 0u, 0u, kFrameWidth, kFrameHeight, bg);
    // Thin cyan bezel around the 3x 1440x816 viewport.
    fill_rect(ps5_fb, kViewport3xX - 4u, kViewport3xY - 4u, kViewport3xW + 8u, 4u, border);
    fill_rect(ps5_fb, kViewport3xX - 4u, kViewport3xY + kViewport3xH, kViewport3xW + 8u, 4u, border);
    fill_rect(ps5_fb, kViewport3xX - 4u, kViewport3xY, 4u, kViewport3xH, border);
    fill_rect(ps5_fb, kViewport3xX + kViewport3xW, kViewport3xY, 4u, kViewport3xH, border);

    char header[112];
    std::snprintf(header, sizeof(header), "P5PSP // %s", title);
    draw_text(ps5_fb, 240u, 36u, header, 5u, white);
    draw_text(ps5_fb, 240u, 86u, "TOUCHPAD: MENU   R3: ZOOM   L3: RES   L2+OPT: SELECT", 3u, accent);
}

void draw_game_hud_footer(std::uint32_t* ps5_fb,
                          RenderMode render_mode,
                          bool hd_active,
                          std::uint64_t vblanks,
                          std::uint32_t emu_us,
                          std::uint32_t blit_us,
                          std::uint64_t blocks,
                          std::uint64_t faults) noexcept {
    const std::uint32_t bg = rgba(7, 8, 13);
    const std::uint32_t dim = rgba(176, 184, 200);
    fill_rect(ps5_fb, 240u, 974u, 1440u, 40u, bg);
    const char* mode_str = hd_active ? render_mode_hud_short(render_mode)
                                     : ((render_mode != RenderMode::Native1x) ? "SMOOTH" : "PIXEL ");
    char status[128];
    std::snprintf(status,
                  sizeof(status),
                  "3X %s  VB:%llu  EMU:%u.%uMS  BLIT:%u.%uMS  BLK:%llu  FLT:%llu",
                  mode_str,
                  static_cast<unsigned long long>(vblanks),
                  emu_us / 1000u,
                  (emu_us % 1000u) / 100u,
                  blit_us / 1000u,
                  (blit_us % 1000u) / 100u,
                  static_cast<unsigned long long>(blocks),
                  static_cast<unsigned long long>(faults));
    draw_text(ps5_fb, 240u, 982u, status, 3u, dim);
}

void blit_linear_1080p_to_ps5_tiled_parallel(std::uint32_t* ps5_fb, const std::uint32_t* linear_src) noexcept;

// Capture a clean 480x272 PNG screenshot from the live 1920x1080 RDNA2-tiled PS5 VideoOut buffer.
bool capture_gameplay_screenshot(const std::uint32_t* front_tiled_1080p,
                                 const char* disc_id,
                                 char* out_name,
                                 std::size_t out_cap) noexcept {
    if (!g_os || !front_tiled_1080p) return false;
    const auto* src_bytes = reinterpret_cast<const std::uint8_t*>(front_tiled_1080p);
    for (std::uint32_t sy = 0u; sy < ConsoleOsRuntime::kShotH; ++sy) {
        const unsigned y = (sy * kFrameHeight) / ConsoleOsRuntime::kShotH;
        const std::uint32_t yb = y_tile_blk(y);
        const std::uint32_t yx = y_tile_xor(y);
        for (std::uint32_t sx = 0u; sx < ConsoleOsRuntime::kShotW; ++sx) {
            const unsigned x = (sx * kFrameWidth) / ConsoleOsRuntime::kShotW;
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]));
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
    std::uint32_t* const frozen_front = (active_buf == 0u) ? frame0 : frame1;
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
        if (st.render_mode_changed) {
            render_mode = static_cast<RenderMode>(game_cfg.render_mode <= 3u ? game_cfg.render_mode : 0u);
            apply_render_mode(g_hle.ge_mut(), render_mode);
        }
        fullscreen_4x = (game_cfg.fullscreen_zoom != 0u);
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
        } else if (st.action == p5psp::ui::ControlCenterAction::ExportBackup) {
            char dst[128]{};
            const std::size_t n = p5psp::core::export_persistent_backup(nullptr, dst, sizeof(dst));
            char msg[160];
            std::snprintf(msg, sizeof(msg), "Exported %zu files -> %s", n, dst);
            g_os->control_center.set_status_message(msg, p5psp::ui::theme::kAccentEmerald);
            p5psp::platform::log_info(msg);
        }

        // Render Control Center at silky 60 fps into shadow FB -> back VideoOut buffer
        g_os->control_center.render(cc_canvas, g_os->font, game_cfg);
        const std::uint32_t back_buf = 1u - active_buf;
        std::uint32_t* back_ptr = (back_buf == 0u) ? frame0 : frame1;
        blit_linear_1080p_to_ps5_tiled_parallel(back_ptr, g_os->ui_shadow_fb);
        flush_range_parallel(back_ptr, kActiveFrameBytes);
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
    p5psp::platform::clear_audio_queue();
    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(32u, 210u, 120u);
    apply_render_mode(g_hle.ge_mut(), render_mode);
    apply_audio_filter(g_hle, game_cfg.audio_filter);
    char toast[160];
    std::snprintf(toast, sizeof(toast), "P5PSP: %s (Touchpad: Menu, R3: Zoom, L3: Res, L2+Opt: Select)", title);
    notify(toast);

    std::uint8_t chrome_dirty = 0x03u;
    std::uint8_t footer_dirty = 0x03u;
    bool wait_release_cross = true;
    bool prev_r3 = false;
    bool prev_l3 = false;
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
    bool flip_pending_this_vblank = false;
    std::uint32_t consecutive_catchups = 0u;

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

        // Force return to launcher chord: L1+R1+Options or L3+R3.
        const bool l1_r1_opt = (pad.buttons & p5psp::platform::kPadL1) != 0u &&
                               (pad.buttons & p5psp::platform::kPadR1) != 0u &&
                               (pad.buttons & p5psp::platform::kPadOptions) != 0u;
        const bool l3_now = (pad.buttons & p5psp::platform::kPadL3) != 0u;
        const bool r3_now = (pad.buttons & p5psp::platform::kPadR3) != 0u;
        const bool touchpad_now = (pad.buttons & p5psp::platform::kPadTouchPad) != 0u;
        const bool l3_r3 = l3_now && r3_now;
        if (l1_r1_opt || l3_r3) {
            manual_exit = true;
            break;
        }

        if (touchpad_now && !prev_touchpad) {
            if (flip_pending_this_vblank) {
                (void)sceVideoOutWaitVblank(video);
                flip_pending_this_vblank = false;
            }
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
            chrome_dirty = 0x03u;
            footer_dirty = 0x03u;
            rumble_env = 0u;
            prev_touchpad = true;
            consecutive_catchups = 0u;
            prev_loop_us = p5psp::platform::monotonic_time_us();
            next_deadline_us = prev_loop_us + kFramePeriodUs;
            continue;
        }
        prev_touchpad = touchpad_now;

        if (r3_now && !prev_r3 && !l3_now) {
            fullscreen_4x = !fullscreen_4x;
            game_cfg.fullscreen_zoom = fullscreen_4x ? 1u : 0u;
            (void)p5psp::core::save_game_config(disc_id, game_cfg);
            chrome_dirty = 0x03u;
            footer_dirty = 0x03u;
        }
        if (l3_now && !prev_l3 && !r3_now) {
            render_mode = next_render_mode(render_mode);
            apply_render_mode(g_hle.ge_mut(), render_mode);
            game_cfg.render_mode = static_cast<std::uint8_t>(render_mode);
            (void)p5psp::core::save_game_config(disc_id, game_cfg);
            footer_dirty = 0x03u;
            notify(render_mode_toast(render_mode));
        }
        prev_r3 = r3_now;
        prev_l3 = l3_now;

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
        g_hle.set_ctrl_input(p5psp::hle::map_pad_to_psp_ctrl(guest_pad, remap_cfg));

        const std::uint64_t t0 = p5psp::platform::monotonic_time_us();
        const bool running = g_hle.run_frame(mem, cpu, 5550000u);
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

        if ((played_frames % 30u) == 0u) {
            footer_dirty = 0x03u;
        }

        const std::uint32_t back_buf = 1u - active_buf;
        std::uint32_t* back_ptr = (back_buf == 0u) ? frame0 : frame1;
        const std::uint8_t buf_bit = static_cast<std::uint8_t>(1u << back_buf);
        const bool smooth_fallback = (render_mode != RenderMode::Native1x);
        const std::uint32_t* hd_fb = nullptr;

        // If the previous frame overran 16.67 ms and already queued a flip for the upcoming VBlank,
        // skip overwriting the scanning-out front buffer while catching up the fast EVEN frame.
        if (!flip_pending_this_vblank) {
            g_hle.ge_mut().flush_hd_for_present(mem);
            hd_fb = g_hle.ge().hd_frame_for(g_hle.display().framebuf_addr);
            const std::uint32_t hd_w = g_hle.ge().hd_width();
            const std::uint32_t hd_h = g_hle.ge().hd_height();
            bool full_flush = false;

            if ((chrome_dirty & buf_bit) != 0u) {
                if (fullscreen_4x) {
                    fill_rect(back_ptr, 0u, 0u, kFrameWidth, kFrameHeight, rgba(0, 0, 0));
                } else {
                    draw_game_hud_frame(back_ptr, title);
                    draw_game_hud_footer(back_ptr,
                                         render_mode,
                                         hd_fb != nullptr,
                                         g_hle.display().vblank_count,
                                         avg_emu_us,
                                         avg_blit_us,
                                         cpu.compiled_block_count(),
                                         mem.bus_fault_count());
                    footer_dirty &= static_cast<std::uint8_t>(~buf_bit);
                }
                chrome_dirty &= static_cast<std::uint8_t>(~buf_bit);
                full_flush = true;
            }

            if (fullscreen_4x) {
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
                        kFrameWidth,
                        kFrameHeight,
                        true,
                        false,
                        false,
                        /*src_already_gpu_visible=*/true,
                        game_cfg.display_shader);
                }
                if (!gpu_presented) {
                    if (hd_fb) {
                        blit_hd_to_1080p_parallel(back_ptr, hd_fb, hd_w);
                    } else if (smooth_fallback) {
                        blit_psp_4x_fullscreen_smooth(back_ptr, mem, g_hle.display());
                    } else {
                        blit_psp_4x_fullscreen(back_ptr, mem, g_hle.display());
                    }
                    flush_range_parallel(back_ptr, kActiveFrameBytes);
                }
            } else {
                if ((footer_dirty & buf_bit) != 0u) {
                    draw_game_hud_footer(back_ptr,
                                         render_mode,
                                         hd_fb != nullptr,
                                         g_hle.display().vblank_count,
                                         avg_emu_us,
                                         avg_blit_us,
                                         cpu.compiled_block_count(),
                                         mem.bus_fault_count());
                    footer_dirty &= static_cast<std::uint8_t>(~buf_bit);
                    full_flush = true;
                }
                bool gpu_presented = false;
                if (hd_fb && g_rdna2_gpu.ready()) {
                    if (full_flush) {
                        flush_range_parallel(back_ptr, kActiveFrameBytes);
                    }
                    gpu_presented = g_rdna2_gpu.present_psp_frame_to_videoout(
                        back_ptr,
                        hd_fb,
                        hd_w,
                        hd_h,
                        p5psp::gpu::PspGe::kHdWidth,
                        kViewport3xX,
                        kViewport3xY,
                        kViewport3xW,
                        kViewport3xH,
                        true,
                        false,
                        /*viewport_only=*/true,
                        /*src_already_gpu_visible=*/true,
                        game_cfg.display_shader);
                }
                if (!gpu_presented) {
                    if (hd_fb) {
                        blit_hd_to_3x_centered_parallel(back_ptr, hd_fb, hd_w);
                    } else if (smooth_fallback) {
                        blit_psp_3x_centered_smooth(back_ptr, mem, g_hle.display());
                    } else {
                        blit_psp_3x_centered(back_ptr, mem, g_hle.display());
                    }
                    if (full_flush) {
                        flush_range_parallel(back_ptr, kActiveFrameBytes);
                    } else {
                        // 3x viewport y=132..947 lives strictly inside macro-tile bands 1..7 ([0x0F0000, 0x780000)).
                        flush_range_parallel(reinterpret_cast<std::uint8_t*>(back_ptr) + 0x0F0000u, 0x690000u);
                    }
                }
            }

            const std::uint64_t t2 = p5psp::platform::monotonic_time_us();
            const std::uint32_t blit_us = static_cast<std::uint32_t>(t2 - t1);
            avg_blit_us = (played_frames == 1u) ? blit_us : ((avg_blit_us * 7u + blit_us) >> 3);

            // SteamOS-style Live Performance HUD (drawn cleanly in top-left corner when enabled)
            if (game_cfg.perf_hud_mode > 0u && g_os) {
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
                // Flush top 2 macro-tile bands (y=0..255) covering the Perf HUD card cleanly
                flush_range_parallel(back_ptr, 0x1E0000u);
            }

            if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
                active_buf = back_buf;
                flip_pending_this_vblank = true;
            }
        }

        if (played_frames == 60u || (played_frames % 300u) == 0u) {
            char perf_msg[224];
            std::snprintf(perf_msg,
                          sizeof(perf_msg),
                          "Perf @%lluF (%s/%s): emu=%uus blit=%uus ge_gpu=%llu(%uus) cyc/f=%u aud=%llu sas=%llu blocks=%llu",
                          static_cast<unsigned long long>(played_frames),
                          fullscreen_4x ? "4X" : "3X",
                          (hd_fb != nullptr || g_hle.ge().hd_enabled()) ? render_mode_tag(render_mode)
                                                                        : (smooth_fallback ? "SMOOTH" : "PIXEL"),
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

        // Adaptive 2-VBlank catch-up: if an ODD 3D frame exceeded 16.67 ms, immediately run the
        // lightweight EVEN frame (1.5 ms) before awaiting VBlank so 30 fps games lock to 2 VBlanks (33.33 ms)
        // instead of dropping to 3 VBlanks (20 fps). Cap at 1 catch-up so display never starves.
        const std::uint64_t now_us = p5psp::platform::monotonic_time_us();
        if (now_us >= next_deadline_us && consecutive_catchups < 1u) {
            next_deadline_us += kFramePeriodUs;
            ++consecutive_catchups;
        } else {
            (void)sceVideoOutWaitVblank(video);
            flip_pending_this_vblank = false;
            consecutive_catchups = 0u;
            next_deadline_us = p5psp::platform::monotonic_time_us() + kFramePeriodUs;
        }

        if (!running) {
            break;
        }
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
                          std::size_t out_cap) noexcept {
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
    bool game_zoom = fullscreen_4x;
    RenderMode game_mode = render_mode;
    if (p5psp::core::load_game_config(disc_id, game_cfg)) {
        game_zoom = (game_cfg.fullscreen_zoom != 0u);
        game_mode = static_cast<RenderMode>(game_cfg.render_mode);
        char cfg_log[128];
        std::snprintf(cfg_log,
                      sizeof(cfg_log),
                      "GameConfig loaded: %s (zoom=%s res=%s)",
                      disc_id,
                      game_zoom ? "4X" : "3X",
                      render_mode_tag(game_mode));
        p5psp::platform::log_info(cfg_log);
    } else {
        game_cfg.fullscreen_zoom = game_zoom ? 1u : 0u;
        game_cfg.render_mode = static_cast<std::uint8_t>(game_mode);
    }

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
                    pi.width <= LauncherArtCache::kIconMaxW && pi.height <= LauncherArtCache::kIconMaxH) {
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
                                      LauncherArtCache::kPicMaxW * LauncherArtCache::kPicMaxH,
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
        // Fit larger icons safely into 144x80.
        for (std::uint32_t y = 0u; y < LauncherArtCache::kIconMaxH; ++y) {
            const std::uint32_t sy = (y * info.height) / LauncherArtCache::kIconMaxH;
            for (std::uint32_t x = 0u; x < LauncherArtCache::kIconMaxW; ++x) {
                const std::uint32_t sx = (x * info.width) / LauncherArtCache::kIconMaxW;
                meta.icon_rgba[y * LauncherArtCache::kIconMaxW + x] =
                    g_art_cache->temp_decode_rgba[sy * info.width + sx];
            }
        }
        meta.icon_w = LauncherArtCache::kIconMaxW;
        meta.icon_h = LauncherArtCache::kIconMaxH;
        meta.has_icon = true;
    }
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
            if (meta) {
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
    if (meta) {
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

    const std::size_t reserve_for_builtin = max_games > 1u ? 1u : 0u;
    const std::size_t scan_cap = max_games - reserve_for_builtin;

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

    // Direct file probe for bundled P5BREW in case a mount hides directory entries from getdents.
    if (scanned == 0u && scan_cap > 0u) {
        const char* direct_candidates[] = {
            "/app0/memstick/PSP/GAME/P5BREW/EBOOT.PBP",
            "/data/homebrew/PPSA99201/memstick/PSP/GAME/P5BREW/EBOOT.PBP",
        };
        for (const char* cand : direct_candidates) {
            auto fs = p5psp::platform::open_file_stream(cand);
            char probe_msg[256];
            std::snprintf(probe_msg,
                          sizeof(probe_msg),
                          "Direct probe %s -> handle=%lld size=%llu",
                          cand,
                          static_cast<long long>(fs.handle),
                          static_cast<unsigned long long>(fs.size));
            p5psp::platform::log_info(probe_msg);
            if (fs.handle >= 0 && fs.size >= 40u) {
                p5psp::platform::close_file_stream(fs);
                auto& g = games[scanned++];
                std::snprintf(g.title, sizeof(g.title), "P5BREW");
                std::snprintf(g.path, sizeof(g.path), "%s", cand);
                g.from_eboot_dir = true;
                break;
            }
            p5psp::platform::close_file_stream(fs);
        }
    }

    for (std::size_t i = 0u; i < scanned; ++i) {
        enrich_game_title(games[i], i);
    }
    out_count = scanned;

    if (out_count < max_games) {
        const std::size_t bidx = out_count++;
        auto& builtin = games[bidx];
        std::snprintf(builtin.title, sizeof(builtin.title), "BUILTIN: CLEAN-ROOM PRX+ELF32+VFPU DEMO");
        std::snprintf(builtin.path, sizeof(builtin.path), "__BUILTIN__");
        builtin.from_eboot_dir = false;
        if (g_art_cache && bidx < LauncherArtCache::kMaxGames) {
            g_art_cache->meta[bidx] = LauncherArtCache::GameMeta{};
            std::snprintf(g_art_cache->meta[bidx].clean_title,
                          sizeof(g_art_cache->meta[bidx].clean_title),
                          "BUILTIN CLEAN-ROOM DEMO");
            std::snprintf(g_art_cache->meta[bidx].disc_id, sizeof(g_art_cache->meta[bidx].disc_id), "BUILTIN");
            std::snprintf(g_art_cache->meta[bidx].region_tag, sizeof(g_art_cache->meta[bidx].region_tag), "BREW");
        }
    }

    refresh_game_badges(out_count);

    char log_msg[128];
    std::snprintf(log_msg, sizeof(log_msg), "Scanner found %zu total launch targets", out_count);
    p5psp::platform::log_info(log_msg);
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

    std::array<VideoBuffer, 2> buffers{{
        {frame0, nullptr, nullptr, nullptr},
        {frame1, nullptr, nullptr, nullptr},
    }};
    VideoAttribute attr{};
    (void)sceVideoOutSetFlipRate(video, 0);
    sceVideoOutSetBufferAttribute2(&attr, kPixelFormatRgba8Srgb, 0, kFrameWidth, kFrameHeight, 0, 0, 0);

    if (sceVideoOutRegisterBuffers2(video, 0, 0, buffers.data(), 2, &attr, 0, nullptr) < 0) {
        halt_forever("P5PSP: register buffers failed");
    }

    std::array<p5psp::platform::GameEntry, 16u> games{};
    std::size_t game_count = 0u;
    populate_game_list(games.data(), games.size(), game_count);

    p5psp::core::ShellProfileConfig saved_prof{};
    p5psp::ui::ShellSettings init_settings{};
    if (p5psp::core::load_shell_profile(saved_prof)) {
        init_settings.from_profile(saved_prof);
    }
    (void)p5psp::core::load_library_stats(g_os->lib_stats);
    g_os->shell.init(init_settings, true);
    sync_shell_library_and_saves(games.data(), game_count);
    refresh_shell_pic1_crossfade(games.data(), game_count, 0u, false);

    std::uint32_t active_buf = 0u;
    std::int64_t flip_arg = 1;
    std::uint64_t ui_frame_counter = 0u;
    char action_line[160]{};
    p5psp::ui::UiCanvas canvas{};
    std::uint32_t* const ui_linear_fb = g_rdna2_gpu.ready() ? g_rdna2_gpu.ui_linear_fb() : g_os->ui_shadow_fb;
    canvas.attach(ui_linear_fb, kFrameWidth, kFrameHeight, p5psp::ui::SurfaceLayout::LinearRgba8);

    notify(report.passed() ? "P5PSP Pro Console OS Ready" : "P5PSP Self-Test Issue");

    for (;;) {
        const auto pad = p5psp::platform::poll_pad();

        p5psp::ui::ShellDiagnostics diag{};
        diag.memory_ready = report.memory_ready;
        diag.mirror_ok = report.mirror_ok;
        diag.cpu_ok = report.cpu_ok;
        diag.fpu_vfpu_ok = report.fpu_vfpu_ok;
        diag.loader_ok = report.loader_ok;
        diag.hle_ge_ok = report.hle_ge_ok;
        diag.audio_ready = p5psp::platform::is_audio_ready();
        diag.pad_connected = pad.connected;
        diag.worker_lanes = pool_lanes;
        diag.bus_faults = report.bus_faults;
        diag.pad_buttons = pad.buttons;
        diag.pad_lx = pad.lx;
        diag.pad_ly = pad.ly;
        diag.pad_rx = pad.rx;
        diag.pad_ry = pad.ry;
        diag.pad_l2 = pad.l2;
        diag.pad_r2 = pad.r2;
        std::snprintf(diag.gpu_probe_summary, sizeof(diag.gpu_probe_summary), "%s", gpu_probe.summary);
        g_os->shell.set_diagnostics(diag);

        const auto step = g_os->shell.update_60hz(pad, &g_os->sfx);

        if (step.favorite_toggled && step.game_index < game_count && g_art_cache) {
            const auto& m = g_art_cache->meta[step.game_index];
            const char* key = m.disc_id[0] ? m.disc_id : games[step.game_index].title;
            (void)g_os->lib_stats.toggle_favorite(key);
            (void)p5psp::core::save_library_stats(g_os->lib_stats);
        }

        if (step.need_pic1_refresh && g_os->shell.selected_game() < game_count) {
            refresh_shell_pic1_crossfade(games.data(), game_count, g_os->shell.selected_game(), true);
        }
        if (step.need_snd0_load && step.game_index < game_count) {
            const std::size_t snd_len =
                read_game_snd0_bytes(games[step.game_index].path, g_os->snd0_buf, sizeof(g_os->snd0_buf));
            if (snd_len >= 64u) {
                (void)g_os->sfx.load_snd0_at3(g_os->snd0_buf, snd_len);
            }
        }

        if (step.action == p5psp::ui::ShellActionKind::RescanLibrary) {
            g_os->sfx.stop_music();
            populate_game_list(games.data(), games.size(), game_count);
            sync_shell_library_and_saves(games.data(), game_count);
            refresh_shell_pic1_crossfade(games.data(), game_count, g_os->shell.selected_game(), false);
            std::snprintf(action_line, sizeof(action_line), "Found %zu launch targets", game_count);
            g_os->shell.show_toast("LIBRARY UPDATED", action_line, p5psp::ui::theme::kAccentPsBlue);
            g_os->sfx.play(p5psp::ui::UiSound::Toast);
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
        } else if (step.action == p5psp::ui::ShellActionKind::LaunchGame && step.game_index < game_count) {
            g_os->sfx.stop_music();
            p5psp::platform::clear_audio_queue();
            bool def_zoom = (g_os->shell.settings().default_fullscreen_4x != 0u);
            RenderMode def_mode = static_cast<RenderMode>(
                g_os->shell.settings().default_render_mode <= 3u ? g_os->shell.settings().default_render_mode : 0u);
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
                                       sizeof(action_line));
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
            g_os->shell.show_toast("RETURNED TO HOME", action_line, p5psp::ui::theme::kAccentPsBlue);
        }

        const std::uint64_t t_ui0 = p5psp::platform::monotonic_time_us();
        bool gpu_bg_ok = false;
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
            } else {
                canvas.detach_blur_backdrop();
            }
        } else {
            canvas.detach_blur_backdrop();
        }
        const std::uint64_t t_bg1 = p5psp::platform::monotonic_time_us();
        g_os->shell.render(canvas, g_os->font, &g_os->sfx, gpu_bg_ok);
        const std::uint64_t t_ui1 = p5psp::platform::monotonic_time_us();

        const std::uint32_t back_buf = 1u - active_buf;
        std::uint32_t* back_ptr = (back_buf == 0u) ? frame0 : frame1;
        blit_linear_1080p_to_ps5_tiled_parallel(back_ptr, ui_linear_fb);
        flush_range_parallel(back_ptr, kActiveFrameBytes);
        const std::uint64_t t_ui2 = p5psp::platform::monotonic_time_us();
        if (ui_frame_counter == 60u || (ui_frame_counter % 300u) == 0u) {
            char ui_perf[160];
            std::snprintf(ui_perf,
                          sizeof(ui_perf),
                          "UI Perf @%lluF (%s): gpu_bg=%uus cpu_ui=%uus blit=%uus",
                          static_cast<unsigned long long>(ui_frame_counter),
                          gpu_bg_ok ? "RDNA2" : "CPU",
                          static_cast<unsigned>(t_bg1 - t_ui0),
                          static_cast<unsigned>(t_ui1 - t_bg1),
                          static_cast<unsigned>(t_ui2 - t_ui1));
            p5psp::platform::log_info(ui_perf);
        }
        ++ui_frame_counter;

        if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
            active_buf = back_buf;
        }
        (void)sceVideoOutWaitVblank(video);
    }
}
