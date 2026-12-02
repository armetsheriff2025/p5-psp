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
#include "core/memory/psp_memory.hpp"
#include "platform/pal.hpp"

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
    std::uint32_t temp_decode_rgba[kPicMaxW * kPicMaxH]{};
    std::uint8_t png_file_buf[kPngFileCap]{};
    std::uint8_t decode_scratch[kScratchCap]{};
};

p5psp::platform::GuestMemoryBlock g_art_mem{};
LauncherArtCache* g_art_cache = nullptr;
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
    Hd15x = 0u,     // 720x408 parallel 16-strip HD (56% of 2x pixels — locked 30 fps target)
    Hd2x = 1u,      // 960x544 parallel 16-strip HD (maximum sharpness)
    Native1x = 2u,  // 480x272 parallel 16-strip 1x (fastest software GE)
};

RenderMode next_render_mode(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return RenderMode::Hd2x;
        case RenderMode::Hd2x: return RenderMode::Native1x;
        case RenderMode::Native1x: return RenderMode::Hd15x;
    }
    return RenderMode::Hd15x;
}

RenderMode prev_render_mode(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return RenderMode::Native1x;
        case RenderMode::Hd2x: return RenderMode::Hd15x;
        case RenderMode::Native1x: return RenderMode::Hd2x;
    }
    return RenderMode::Hd15x;
}

const char* right_stick_mode_label(std::uint8_t mode) noexcept {
    switch (mode) {
        case 1u: return "D-PAD CAMERA";
        case 2u: return "FACE CAMERA";
        case 3u: return "SWAP STICKS";
        default: return "OFF";
    }
}

const char* audio_filter_label(std::uint8_t mode) noexcept {
    switch (mode) {
        case 0u: return "STANDARD";
        case 2u: return "CUBIC + WIDE";
        default: return "CUBIC SRC";
    }
}

void apply_audio_filter(p5psp::hle::PspHleKernel& hle, std::uint8_t mode) noexcept {
    switch (mode) {
        case 0u: hle.set_audio_filter_mode(p5psp::hle::AudioFilterMode::Standard); break;
        case 2u: hle.set_audio_filter_mode(p5psp::hle::AudioFilterMode::CubicWide); break;
        default: hle.set_audio_filter_mode(p5psp::hle::AudioFilterMode::Cubic); break;
    }
}

std::uint8_t step_rumble_preset(std::uint8_t current, int delta) noexcept {
    constexpr std::uint8_t kPresets[4] = {0u, 30u, 60u, 100u};
    int idx = 2;
    for (int i = 0; i < 4; ++i) {
        if (current <= kPresets[i]) {
            idx = i;
            break;
        }
    }
    idx = (idx + delta + 4) % 4;
    return kPresets[idx];
}

void apply_render_mode(p5psp::gpu::PspGe& ge, RenderMode mode) noexcept {
    ge.set_hd_enabled(true);
    switch (mode) {
        case RenderMode::Hd15x: (void)ge.set_hd_scale(3u, 2u); break;
        case RenderMode::Hd2x: (void)ge.set_hd_scale(2u, 1u); break;
        case RenderMode::Native1x: (void)ge.set_hd_scale(1u, 1u); break;
    }
}

const char* render_mode_hud_short(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "HD1.5X";
        case RenderMode::Hd2x: return "HD2X  ";
        case RenderMode::Native1x: return "1XPAR ";
    }
    return "HD1.5X";
}

const char* render_mode_tag(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "HD1.5X";
        case RenderMode::Hd2x: return "HD2X";
        case RenderMode::Native1x: return "1XPAR";
    }
    return "HD1.5X";
}

const char* render_mode_menu_label(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "HD 1.5X (720X408 BILINEAR)";
        case RenderMode::Hd2x: return "HD 2X (960X544 BILINEAR)";
        case RenderMode::Native1x: return "1X PARALLEL (480X272)";
    }
    return "HD 1.5X (720X408 BILINEAR)";
}

const char* render_mode_toast(RenderMode mode) noexcept {
    switch (mode) {
        case RenderMode::Hd15x: return "P5PSP Mode: HD 1.5X (720x408 Bilinear)";
        case RenderMode::Hd2x: return "P5PSP Mode: HD 2X (960x544 Bilinear)";
        case RenderMode::Native1x: return "P5PSP Mode: 1X PARALLEL (480x272)";
    }
    return "P5PSP Mode: HD 1.5X (720x408 Bilinear)";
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
    const std::uint32_t bg = rgba(9, 14, 26);
    const std::uint32_t border = rgba(58, 168, 255);
    const std::uint32_t white = rgba(242, 247, 255);
    const std::uint32_t accent = rgba(66, 224, 140);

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
    const std::uint32_t bg = rgba(9, 14, 26);
    const std::uint32_t dim = rgba(154, 174, 204);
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

// Fast SWAR 50% darken over RDNA2 tiled framebuffer memory (layout-preserving).
void darken_tiled_frame_copy(std::uint32_t* dst, const std::uint32_t* src) noexcept {
    constexpr std::size_t kWordCount = kActiveFrameBytes / sizeof(std::uint32_t);
    for (std::size_t i = 0u; i < kWordCount; ++i) {
        dst[i] = ((src[i] >> 1) & 0x007F7F7Fu) | 0xFF000000u;
    }
}

void darken_tiled_frame_inplace(std::uint32_t* pixels) noexcept {
    constexpr std::size_t kWordCount = kActiveFrameBytes / sizeof(std::uint32_t);
    for (std::size_t i = 0u; i < kWordCount; ++i) {
        pixels[i] = ((pixels[i] >> 1) & 0x007F7F7Fu) | 0xFF000000u;
    }
}

void draw_pause_overlay_card(std::uint32_t* ps5_fb,
                             const char* title,
                             const char* disc_id,
                             std::size_t selected,
                             bool fullscreen_4x,
                             RenderMode render_mode,
                             const p5psp::core::GameConfig& game_cfg,
                             const char* overlay_msg) noexcept {
    constexpr unsigned kCardX = 340u;
    constexpr unsigned kCardY = 110u;
    constexpr unsigned kCardW = 1240u;
    constexpr unsigned kCardH = 860u;

    const std::uint32_t border = rgba(155, 92, 255);
    const std::uint32_t card_bg = rgba(15, 22, 42);
    const std::uint32_t row_hi = rgba(44, 34, 88);
    const std::uint32_t white = rgba(242, 247, 255);
    const std::uint32_t dim = rgba(164, 182, 212);
    const std::uint32_t accent = rgba(66, 224, 140);
    const std::uint32_t warn_col = rgba(255, 198, 88);

    fill_rect(ps5_fb, kCardX - 4u, kCardY - 4u, kCardW + 8u, kCardH + 8u, border);
    fill_rect(ps5_fb, kCardX, kCardY, kCardW, kCardH, card_bg);
    fill_rect(ps5_fb, kCardX + 36u, kCardY + 108u, kCardW - 72u, 4u, border);

    char hdr[96];
    std::snprintf(hdr, sizeof(hdr), "PSP PRO MENU // %s", title);
    draw_text(ps5_fb, kCardX + 36u, kCardY + 28u, hdr, 4u, white);

    char sub[96];
    std::snprintf(sub, sizeof(sub), "DISC:%s   CFG AUTO-SAVED TO /DOWNLOAD0", disc_id);
    draw_text(ps5_fb, kCardX + 36u, kCardY + 72u, sub, 3u, dim);

    char rows[8][96]{};
    std::snprintf(rows[0], sizeof(rows[0]), "RESUME GAME");
    std::snprintf(rows[1], sizeof(rows[1]), "RESOLUTION: < %s >", render_mode_menu_label(render_mode));
    std::snprintf(rows[2],
                  sizeof(rows[2]),
                  "DISPLAY ZOOM: < %s >",
                  fullscreen_4x ? "4X FULLSCREEN (1080P)" : "3X CENTERED + HUD");
    std::snprintf(rows[3],
                  sizeof(rows[3]),
                  "RIGHT STICK: < %s >",
                  right_stick_mode_label(game_cfg.right_stick_mode));
    std::snprintf(rows[4],
                  sizeof(rows[4]),
                  "DUALSENSE RUMBLE: < %u%% >",
                  static_cast<unsigned>(game_cfg.rumble_strength));
    std::snprintf(rows[5],
                  sizeof(rows[5]),
                  "AUDIO FILTER: < %s >",
                  audio_filter_label(game_cfg.audio_filter));
    std::snprintf(rows[6], sizeof(rows[6]), "EXPORT SAVES & CONFIGS");
    std::snprintf(rows[7], sizeof(rows[7]), "RETURN TO LAUNCHER");

    for (std::size_t i = 0u; i < 8u; ++i) {
        const unsigned ry = kCardY + 138u + static_cast<unsigned>(i) * 72u;
        const bool is_sel = (i == selected);
        if (is_sel) {
            fill_rect(ps5_fb, kCardX + 32u, ry - 10u, kCardW - 64u, 50u, row_hi);
        }
        char line[104];
        std::snprintf(line, sizeof(line), "%s %s", is_sel ? ">" : " ", rows[i]);
        draw_text(ps5_fb, kCardX + 48u, ry, line, 4u, is_sel ? accent : dim);
    }

    fill_rect(ps5_fb, kCardX + 36u, kCardY + kCardH - 114u, kCardW - 72u, 3u, border);
    draw_text(ps5_fb, kCardX + 36u, kCardY + kCardH - 92u, overlay_msg, 3u, warn_col);
    draw_text(ps5_fb,
              kCardX + 36u,
              kCardY + kCardH - 48u,
              "UP/DOWN: SELECT   LEFT/RIGHT/X: CHANGE   O/TOUCHPAD: RESUME",
              3u,
              white);
}

// In-game Touchpad quick pause overlay. Returns true if user chose "RETURN TO LAUNCHER".
bool run_ingame_pause_overlay(int video,
                              std::uint32_t* frame0,
                              std::uint32_t* frame1,
                              std::uint32_t& active_buf,
                              std::int64_t& flip_arg,
                              const char* title,
                              const char* disc_id,
                              p5psp::core::GameConfig& game_cfg,
                              bool& fullscreen_4x,
                              RenderMode& render_mode) noexcept {
    p5psp::platform::clear_audio_queue();
    p5psp::platform::set_pad_vibration(0u, 0u);
    p5psp::platform::set_pad_lightbar(150u, 80u, 255u);

    std::size_t selected = 0u;
    char overlay_msg[128]{};
    std::snprintf(overlay_msg, sizeof(overlay_msg), "PAUSED  (L2+OPTIONS SENDS PSP SELECT IN-GAME)");

    // Dim the currently displayed live frame into the back buffer, flip once, then dim the old front buffer.
    std::uint32_t* front_ptr = (active_buf == 0u) ? frame0 : frame1;
    std::uint32_t back_buf = 1u - active_buf;
    std::uint32_t* back_ptr = (back_buf == 0u) ? frame0 : frame1;
    darken_tiled_frame_copy(back_ptr, front_ptr);
    draw_pause_overlay_card(back_ptr, title, disc_id, selected, fullscreen_4x, render_mode, game_cfg, overlay_msg);
    flush_range_parallel(back_ptr, kActiveFrameBytes);
    if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
        active_buf = back_buf;
    }
    (void)sceVideoOutWaitVblank(video);
    darken_tiled_frame_inplace(front_ptr);

    p5psp::platform::PadState prev_pad = p5psp::platform::poll_pad();
    bool wait_touchpad_release = (prev_pad.buttons & p5psp::platform::kPadTouchPad) != 0u;
    std::uint32_t test_rumble_frames = 0u;
    bool exit_to_launcher = false;

    for (;;) {
        const auto pad = p5psp::platform::poll_pad();
        if (wait_touchpad_release && (pad.buttons & p5psp::platform::kPadTouchPad) == 0u) {
            wait_touchpad_release = false;
        }
        const std::uint32_t pressed = pad.buttons & ~prev_pad.buttons;
        prev_pad = pad;

        if (test_rumble_frames > 0u) {
            --test_rumble_frames;
            if (test_rumble_frames == 0u) {
                p5psp::platform::set_pad_vibration(0u, 0u);
            }
        }

        if ((pressed & p5psp::platform::kPadCircle) != 0u ||
            (!wait_touchpad_release && (pressed & p5psp::platform::kPadTouchPad) != 0u)) {
            exit_to_launcher = false;
            break;
        }

        bool redraw = false;
        bool config_changed = false;

        if ((pressed & p5psp::platform::kPadUp) != 0u) {
            selected = (selected == 0u) ? 7u : (selected - 1u);
            redraw = true;
        } else if ((pressed & p5psp::platform::kPadDown) != 0u) {
            selected = (selected + 1u) % 8u;
            redraw = true;
        }

        const bool act_left = (pressed & p5psp::platform::kPadLeft) != 0u;
        const bool act_right = (pressed & p5psp::platform::kPadRight) != 0u;
        const bool act_cross = (pressed & p5psp::platform::kPadCross) != 0u;

        if (act_left || act_right || act_cross) {
            const int dir = act_left ? -1 : 1;
            switch (selected) {
                case 0u:
                    if (act_cross) {
                        exit_to_launcher = false;
                        goto overlay_done;
                    }
                    break;
                case 1u:
                    render_mode = (dir < 0) ? prev_render_mode(render_mode) : next_render_mode(render_mode);
                    apply_render_mode(g_hle.ge_mut(), render_mode);
                    game_cfg.render_mode = static_cast<std::uint8_t>(render_mode);
                    std::snprintf(overlay_msg, sizeof(overlay_msg), "RESOLUTION -> %s", render_mode_menu_label(render_mode));
                    config_changed = true;
                    redraw = true;
                    break;
                case 2u:
                    fullscreen_4x = !fullscreen_4x;
                    game_cfg.fullscreen_zoom = fullscreen_4x ? 1u : 0u;
                    std::snprintf(overlay_msg,
                                  sizeof(overlay_msg),
                                  "DISPLAY ZOOM -> %s",
                                  fullscreen_4x ? "4X FULLSCREEN" : "3X CENTERED + HUD");
                    config_changed = true;
                    redraw = true;
                    break;
                case 3u:
                    game_cfg.right_stick_mode = static_cast<std::uint8_t>((game_cfg.right_stick_mode + dir + 4) % 4);
                    std::snprintf(overlay_msg,
                                  sizeof(overlay_msg),
                                  "RIGHT STICK -> %s",
                                  right_stick_mode_label(game_cfg.right_stick_mode));
                    config_changed = true;
                    redraw = true;
                    break;
                case 4u:
                    game_cfg.rumble_strength = step_rumble_preset(game_cfg.rumble_strength, dir);
                    std::snprintf(overlay_msg,
                                  sizeof(overlay_msg),
                                  "DUALSENSE RUMBLE -> %u%%",
                                  static_cast<unsigned>(game_cfg.rumble_strength));
                    if (game_cfg.rumble_strength > 0u) {
                        const std::uint8_t pulse = static_cast<std::uint8_t>((game_cfg.rumble_strength * 140u) / 100u);
                        p5psp::platform::set_pad_vibration(pulse, 0u);
                        test_rumble_frames = 8u;
                    } else {
                        p5psp::platform::set_pad_vibration(0u, 0u);
                        test_rumble_frames = 0u;
                    }
                    config_changed = true;
                    redraw = true;
                    break;
                case 5u:
                    game_cfg.audio_filter = static_cast<std::uint8_t>((game_cfg.audio_filter + dir + 3) % 3);
                    apply_audio_filter(g_hle, game_cfg.audio_filter);
                    std::snprintf(overlay_msg,
                                  sizeof(overlay_msg),
                                  "AUDIO FILTER -> %s",
                                  audio_filter_label(game_cfg.audio_filter));
                    config_changed = true;
                    redraw = true;
                    break;
                case 6u:
                    if (act_cross) {
                        char dst[128]{};
                        const std::size_t n = p5psp::core::export_persistent_backup(nullptr, dst, sizeof(dst));
                        std::snprintf(overlay_msg, sizeof(overlay_msg), "EXPORTED %zu FILES -> %s", n, dst);
                        p5psp::platform::log_info(overlay_msg);
                        redraw = true;
                    }
                    break;
                case 7u:
                    if (act_cross) {
                        exit_to_launcher = true;
                        goto overlay_done;
                    }
                    break;
                default:
                    break;
            }
        }

        if (config_changed) {
            (void)p5psp::core::save_game_config(disc_id, game_cfg);
        }

        if (redraw) {
            back_buf = 1u - active_buf;
            back_ptr = (back_buf == 0u) ? frame0 : frame1;
            draw_pause_overlay_card(
                back_ptr, title, disc_id, selected, fullscreen_4x, render_mode, game_cfg, overlay_msg);
            flush_range_parallel(back_ptr, kActiveFrameBytes);
            if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
                active_buf = back_buf;
            }
        }

        (void)sceVideoOutWaitVblank(video);
    }

overlay_done:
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
    constexpr std::uint64_t kFramePeriodUs = 16667u;
    std::uint64_t next_deadline_us = p5psp::platform::monotonic_time_us() + kFramePeriodUs;
    bool flip_pending_this_vblank = false;
    std::uint32_t consecutive_catchups = 0u;

    for (;;) {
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
            const bool exit_now = run_ingame_pause_overlay(video,
                                                           frame0,
                                                           frame1,
                                                           active_buf,
                                                           flip_arg,
                                                           title,
                                                           disc_id,
                                                           game_cfg,
                                                           fullscreen_4x,
                                                           render_mode);
            if (exit_now) {
                manual_exit = true;
                break;
            }
            chrome_dirty = 0x03u;
            footer_dirty = 0x03u;
            rumble_env = 0u;
            prev_touchpad = true;
            consecutive_catchups = 0u;
            next_deadline_us = p5psp::platform::monotonic_time_us() + kFramePeriodUs;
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
            hd_fb = g_hle.ge().hd_frame_for(g_hle.display().framebuf_addr);
            const std::uint32_t hd_w = g_hle.ge().hd_width();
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
                if (hd_fb) {
                    blit_hd_to_1080p_parallel(back_ptr, hd_fb, hd_w);
                } else if (smooth_fallback) {
                    blit_psp_4x_fullscreen_smooth(back_ptr, mem, g_hle.display());
                } else {
                    blit_psp_4x_fullscreen(back_ptr, mem, g_hle.display());
                }
                flush_range_parallel(back_ptr, kActiveFrameBytes);
            } else {
                if (hd_fb) {
                    blit_hd_to_3x_centered_parallel(back_ptr, hd_fb, hd_w);
                } else if (smooth_fallback) {
                    blit_psp_3x_centered_smooth(back_ptr, mem, g_hle.display());
                } else {
                    blit_psp_3x_centered(back_ptr, mem, g_hle.display());
                }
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
                if (full_flush) {
                    flush_range_parallel(back_ptr, kActiveFrameBytes);
                } else {
                    // 3x viewport y=132..947 lives strictly inside macro-tile bands 1..7 ([0x0F0000, 0x780000)).
                    flush_range_parallel(reinterpret_cast<std::uint8_t*>(back_ptr) + 0x0F0000u, 0x690000u);
                }
            }

            const std::uint64_t t2 = p5psp::platform::monotonic_time_us();
            const std::uint32_t blit_us = static_cast<std::uint32_t>(t2 - t1);
            avg_blit_us = (played_frames == 1u) ? blit_us : ((avg_blit_us * 7u + blit_us) >> 3);

            if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
                active_buf = back_buf;
                flip_pending_this_vblank = true;
            }
        }

        if (played_frames == 60u || (played_frames % 300u) == 0u) {
            char perf_msg[192];
            std::snprintf(perf_msg,
                          sizeof(perf_msg),
                          "Perf @%lluF (%s/%s): emu=%uus blit=%uus cyc/f=%u aud=%llu sas=%llu blocks=%llu",
                          static_cast<unsigned long long>(played_frames),
                          fullscreen_4x ? "4X" : "3X",
                          (hd_fb != nullptr || g_hle.ge().hd_enabled()) ? render_mode_tag(render_mode)
                                                                        : (smooth_fallback ? "SMOOTH" : "PIXEL"),
                          avg_emu_us,
                          avg_blit_us,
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

[[nodiscard]] inline std::uint32_t blend_pixel_alpha(std::uint32_t dst, std::uint32_t src, std::uint32_t a) noexcept {
    if (a == 0u) return dst;
    if (a >= 255u) return src | 0xFF000000u;
    const std::uint32_t ia = 255u - a;
    const std::uint32_t r = (((src & 0xFFu) * a) + ((dst & 0xFFu) * ia) + 127u) / 255u;
    const std::uint32_t g = ((((src >> 8) & 0xFFu) * a) + (((dst >> 8) & 0xFFu) * ia) + 127u) / 255u;
    const std::uint32_t b = ((((src >> 16) & 0xFFu) * a) + (((dst >> 16) & 0xFFu) * ia) + 127u) / 255u;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

void blend_rect(std::uint32_t* pixels,
                unsigned x,
                unsigned y,
                unsigned w,
                unsigned h,
                std::uint32_t color,
                std::uint8_t alpha) noexcept {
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
            auto* px = reinterpret_cast<std::uint32_t*>(bytes + off);
            *px = blend_pixel_alpha(*px, color, alpha);
        }
    }
}

void blit_rgba_scaled(std::uint32_t* pixels,
                      unsigned dst_x,
                      unsigned dst_y,
                      unsigned dst_w,
                      unsigned dst_h,
                      const std::uint32_t* src,
                      std::uint32_t src_w,
                      std::uint32_t src_h) noexcept {
    if (!src || src_w == 0u || src_h == 0u || dst_w == 0u || dst_h == 0u) {
        return;
    }
    auto* bytes = reinterpret_cast<std::uint8_t*>(pixels);
    for (unsigned dy = 0u; dy < dst_h; ++dy) {
        const unsigned py = dst_y + dy;
        if (py >= kFrameHeight) break;
        const std::uint32_t sy = (dy * src_h) / dst_h;
        const std::uint32_t* srow = src + static_cast<std::size_t>(sy) * src_w;
        const std::uint32_t yb = y_tile_blk(py);
        const std::uint32_t yx = y_tile_xor(py);
        for (unsigned dx = 0u; dx < dst_w; ++dx) {
            const unsigned px = dst_x + dx;
            if (px >= kFrameWidth) break;
            const std::uint32_t sx = (dx * src_w) / dst_w;
            const std::uint32_t spx = srow[sx];
            const std::uint32_t a = spx >> 24;
            if (a == 0u) continue;
            const std::size_t off = static_cast<std::size_t>(yb + g_x_blk[px] + (yx ^ g_x_xor[px]));
            auto* dp = reinterpret_cast<std::uint32_t*>(bytes + off);
            *dp = (a == 255u) ? spx : blend_pixel_alpha(*dp, spx, a);
        }
    }
}

struct BackdropJob {
    std::uint8_t* ps5_bytes = nullptr;
    const std::uint32_t* pic1 = nullptr;
    std::uint32_t pic_w = 0u;
    std::uint32_t pic_h = 0u;
};

[[nodiscard]] inline std::uint32_t tint_backdrop_pixel(std::uint32_t c) noexcept {
    // 40% image + 60% deep midnight navy (8, 14, 28) for legible PS5 dashboard contrast.
    const std::uint32_t r = ((c & 0xFFu) * 102u + 8u * 154u) >> 8;
    const std::uint32_t g = (((c >> 8) & 0xFFu) * 102u + 14u * 154u) >> 8;
    const std::uint32_t b = (((c >> 16) & 0xFFu) * 102u + 28u * 154u) >> 8;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

void draw_backdrop_strip_worker(std::uint32_t strip, void* ctx_ptr) noexcept {
    const auto* job = static_cast<const BackdropJob*>(ctx_ptr);
    std::uint8_t* const bytes = job->ps5_bytes;
    const unsigned y0 = (strip * kFrameHeight) / 16u;
    const unsigned y1 = ((strip + 1u) * kFrameHeight) / 16u;

    if (!job->pic1 || job->pic_w == 0u || job->pic_h == 0u) {
        // Fallback: sleek midnight PlayStation vertical gradient.
        for (unsigned y = y0; y < y1; ++y) {
            const std::uint8_t r = static_cast<std::uint8_t>(9u + (y * 10u) / kFrameHeight);
            const std::uint8_t g = static_cast<std::uint8_t>(15u + (y * 16u) / kFrameHeight);
            const std::uint8_t b = static_cast<std::uint8_t>(30u + (y * 34u) / kFrameHeight);
            const std::uint32_t col = rgba(r, g, b);
            const std::uint32_t yb = y_tile_blk(y);
            const std::uint32_t yx = y_tile_xor(y);
            for (unsigned x = 0u; x < kFrameWidth; ++x) {
                *reinterpret_cast<std::uint32_t*>(
                    bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) = col;
            }
        }
        return;
    }

    const std::uint32_t pw = job->pic_w;
    const std::uint32_t ph = job->pic_h;
    const std::uint32_t* const src = job->pic1;
    for (unsigned y = y0; y < y1; ++y) {
        const std::uint32_t fy = (y * ((ph - 1u) << 8)) / (kFrameHeight - 1u);
        const std::uint32_t sy0 = fy >> 8;
        const std::uint32_t sy1 = (sy0 + 1u < ph) ? (sy0 + 1u) : (ph - 1u);
        const std::uint32_t wy = fy & 0xFFu;
        const std::uint32_t* const row0 = src + static_cast<std::size_t>(sy0) * pw;
        const std::uint32_t* const row1 = src + static_cast<std::size_t>(sy1) * pw;
        const std::uint32_t yb = y_tile_blk(y);
        const std::uint32_t yx = y_tile_xor(y);
        for (unsigned x = 0u; x < kFrameWidth; ++x) {
            const std::uint32_t fx = (x * ((pw - 1u) << 8)) / (kFrameWidth - 1u);
            const std::uint32_t sx0 = fx >> 8;
            const std::uint32_t sx1 = (sx0 + 1u < pw) ? (sx0 + 1u) : (pw - 1u);
            const std::uint32_t wx = fx & 0xFFu;
            const std::uint32_t c00 = row0[sx0];
            const std::uint32_t c10 = row0[sx1];
            const std::uint32_t c01 = row1[sx0];
            const std::uint32_t c11 = row1[sx1];
            const std::uint32_t iwx = 256u - wx;
            const std::uint32_t iwy = 256u - wy;
            auto bilerp = [&](unsigned shift) noexcept -> std::uint32_t {
                const std::uint32_t t0 = (((c00 >> shift) & 0xFFu) * iwx + ((c10 >> shift) & 0xFFu) * wx) >> 8;
                const std::uint32_t t1 = (((c01 >> shift) & 0xFFu) * iwx + ((c11 >> shift) & 0xFFu) * wx) >> 8;
                return (t0 * iwy + t1 * wy) >> 8;
            };
            const std::uint32_t bcol = 0xFF000000u | (bilerp(16u) << 16) | (bilerp(8u) << 8) | bilerp(0u);
            *reinterpret_cast<std::uint32_t*>(
                bytes + static_cast<std::size_t>(yb + g_x_blk[x] + (yx ^ g_x_xor[x]))) = tint_backdrop_pixel(bcol);
        }
    }
}

void draw_launcher_backdrop_parallel(std::uint32_t* pixels) noexcept {
    BackdropJob job{};
    job.ps5_bytes = reinterpret_cast<std::uint8_t*>(pixels);
    if (g_art_cache && g_art_cache->has_pic1) {
        job.pic1 = g_art_cache->pic1_rgba;
        job.pic_w = g_art_cache->pic1_w;
        job.pic_h = g_art_cache->pic1_h;
    }
    p5psp::platform::parallel_for(16u, &draw_backdrop_strip_worker, &job);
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

    const std::size_t png_len = read_game_png_bytes(games[selected].path,
                                                    "PSP_GAME/PIC1.PNG",
                                                    true,
                                                    g_art_cache->png_file_buf,
                                                    LauncherArtCache::kPngFileCap);
    if (png_len < 33u) {
        return;
    }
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

void draw_text_clipped(std::uint32_t* pixels,
                       unsigned x,
                       unsigned y,
                       const char* text,
                       unsigned scale,
                       std::uint32_t color,
                       std::size_t max_chars) noexcept {
    if (!text) return;
    std::size_t len = std::strlen(text);
    if (len > max_chars) {
        len = max_chars;
    }
    draw_text(pixels, x, y, std::string_view(text, len), scale, color);
}

void draw_cover_art_dashboard(std::uint32_t* pixels,
                              const SelfTestReport& report,
                              const p5psp::platform::PadState& pad,
                              const p5psp::platform::GameEntry* games,
                              std::size_t game_count,
                              std::size_t selected,
                              bool fullscreen_4x,
                              RenderMode render_mode,
                              const char* action_line) noexcept {
    draw_launcher_backdrop_parallel(pixels);

    const std::uint32_t glass_dark = rgba(10, 17, 34);
    const std::uint32_t glass_card = rgba(14, 23, 44);
    const std::uint32_t row_hi = rgba(28, 56, 102);
    const std::uint32_t border_cyan = rgba(58, 168, 255);
    const std::uint32_t border_dim = rgba(44, 72, 118);
    const std::uint32_t white = rgba(244, 248, 255);
    const std::uint32_t dim = rgba(164, 184, 214);
    const std::uint32_t pass_col = rgba(66, 224, 140);
    const std::uint32_t fail_col = rgba(245, 78, 94);
    const std::uint32_t gold_col = rgba(255, 202, 88);
    const std::uint32_t purple_col = rgba(176, 118, 255);

    // Top Header Bar
    blend_rect(pixels, 0u, 0u, kFrameWidth, 138u, glass_dark, 215u);
    fill_rect(pixels, 64u, 134u, kFrameWidth - 128u, 4u, border_cyan);
    draw_text(pixels, 68u, 28u, "P5PSP PRO", 7u, white);
    draw_text(pixels, 68u, 90u, "PPSA99201  FW 13.60  DUALSENSE PRO + CUBIC AUDIO", 3u, border_cyan);

    char health[96];
    std::snprintf(health,
                  sizeof(health),
                  "TEST:%s  PAD:%s  AUD:%s",
                  report.passed() ? "PASS" : "FAIL",
                  pad.connected ? "OK" : "WAIT",
                  p5psp::platform::is_audio_ready() ? "48KHZ" : "OFF");
    draw_text(pixels, 1180u, 44u, health, 3u, report.passed() ? pass_col : fail_col);

    char mode_pill[96];
    std::snprintf(mode_pill,
                  sizeof(mode_pill),
                  "DEFAULT: %s  /  %s",
                  fullscreen_4x ? "4X 1080P" : "3X + HUD",
                  render_mode_tag(render_mode));
    draw_text(pixels, 1180u, 88u, mode_pill, 3u, dim);

    // Left Library Panel
    constexpr unsigned kLibX = 64u;
    constexpr unsigned kLibY = 166u;
    constexpr unsigned kLibW = 1044u;
    constexpr unsigned kLibH = 776u;
    blend_rect(pixels, kLibX, kLibY, kLibW, kLibH, glass_card, 206u);
    fill_rect(pixels, kLibX, kLibY, kLibW, 3u, border_dim);
    fill_rect(pixels, kLibX, kLibY + kLibH - 3u, kLibW, 3u, border_dim);
    fill_rect(pixels, kLibX, kLibY, 3u, kLibH, border_dim);
    fill_rect(pixels, kLibX + kLibW - 3u, kLibY, 3u, kLibH, border_dim);

    char lib_hdr[96];
    std::snprintf(lib_hdr, sizeof(lib_hdr), "LIBRARY (%zu TITLES)", game_count);
    draw_text(pixels, kLibX + 28u, kLibY + 24u, lib_hdr, 3u, white);
    fill_rect(pixels, kLibX + 24u, kLibY + 60u, kLibW - 48u, 2u, border_dim);

    constexpr std::size_t kMaxVisible = 6u;
    const std::size_t scroll_top = (selected >= kMaxVisible) ? (selected - kMaxVisible + 1u) : 0u;
    const std::size_t visible = (game_count > scroll_top)
                                    ? ((game_count - scroll_top < kMaxVisible) ? (game_count - scroll_top) : kMaxVisible)
                                    : 0u;

    for (std::size_t row = 0u; row < visible; ++row) {
        const std::size_t idx = scroll_top + row;
        const unsigned ry = kLibY + 76u + static_cast<unsigned>(row) * 112u;
        const bool is_sel = (idx == selected);
        if (is_sel) {
            blend_rect(pixels, kLibX + 20u, ry, kLibW - 40u, 100u, row_hi, 224u);
            fill_rect(pixels, kLibX + 20u, ry, 6u, 100u, pass_col);
        } else {
            blend_rect(pixels, kLibX + 20u, ry, kLibW - 40u, 100u, glass_dark, 150u);
        }

        const unsigned icon_x = kLibX + 38u;
        const unsigned icon_y = ry + 10u;
        const auto* meta = (g_art_cache && idx < LauncherArtCache::kMaxGames) ? &g_art_cache->meta[idx] : nullptr;
        if (meta && meta->has_icon) {
            blit_rgba_scaled(pixels, icon_x, icon_y, 144u, 80u, meta->icon_rgba, meta->icon_w, meta->icon_h);
        } else {
            fill_rect(pixels, icon_x, icon_y, 144u, 80u, rgba(24, 38, 68));
            fill_rect(pixels, icon_x, icon_y, 144u, 3u, border_dim);
            fill_rect(pixels, icon_x, icon_y + 77u, 144u, 3u, border_dim);
            draw_text(pixels, icon_x + 36u, icon_y + 28u, "PSP", 4u, border_cyan);
        }

        const char* show_title = (meta && meta->clean_title[0] != '\0') ? meta->clean_title : games[idx].title;
        draw_text_clipped(pixels, icon_x + 164u, ry + 18u, show_title, 3u, is_sel ? white : dim, 43u);

        char sub_row[96];
        std::snprintf(sub_row,
                      sizeof(sub_row),
                      "%s%s%s",
                      (meta && meta->disc_id[0] != '\0') ? meta->disc_id : "HOMEBREW",
                      (meta && meta->has_save) ? "   [SAVE]" : "",
                      (meta && meta->has_cfg) ? "   [CFG]" : "");
        draw_text_clipped(pixels, icon_x + 164u, ry + 58u, sub_row, 2u, is_sel ? pass_col : border_cyan, 54u);
    }

    // Right Showcase Panel
    constexpr unsigned kDetX = 1136u;
    constexpr unsigned kDetY = 166u;
    constexpr unsigned kDetW = 720u;
    constexpr unsigned kDetH = 776u;
    blend_rect(pixels, kDetX, kDetY, kDetW, kDetH, glass_card, 218u);
    fill_rect(pixels, kDetX, kDetY, kDetW, 3u, border_cyan);
    fill_rect(pixels, kDetX, kDetY + kDetH - 3u, kDetW, 3u, border_cyan);
    fill_rect(pixels, kDetX, kDetY, 3u, kDetH, border_cyan);
    fill_rect(pixels, kDetX + kDetW - 3u, kDetY, 3u, kDetH, border_cyan);

    if (selected < game_count) {
        const auto* meta =
            (g_art_cache && selected < LauncherArtCache::kMaxGames) ? &g_art_cache->meta[selected] : nullptr;
        const unsigned big_x = kDetX + (kDetW - 288u) / 2u;
        const unsigned big_y = kDetY + 34u;
        fill_rect(pixels, big_x - 4u, big_y - 4u, 296u, 168u, border_cyan);
        fill_rect(pixels, big_x, big_y, 288u, 160u, rgba(16, 26, 48));
        if (meta && meta->has_icon) {
            blit_rgba_scaled(pixels, big_x, big_y, 288u, 160u, meta->icon_rgba, meta->icon_w, meta->icon_h);
        } else {
            draw_text(pixels, big_x + 54u, big_y + 62u, "P5PSP", 6u, border_cyan);
        }

        const char* full_title = (meta && meta->clean_title[0] != '\0') ? meta->clean_title : games[selected].title;
        draw_text_clipped(pixels, kDetX + 32u, kDetY + 224u, full_title, 3u, white, 36u);
        if (std::strlen(full_title) > 36u) {
            draw_text_clipped(pixels, kDetX + 32u, kDetY + 258u, full_title + 36u, 3u, white, 36u);
        }

        char id_line[64];
        std::snprintf(id_line,
                      sizeof(id_line),
                      "ID: %s",
                      (meta && meta->disc_id[0] != '\0') ? meta->disc_id : "LOCAL / BUILTIN");
        draw_text(pixels, kDetX + 32u, kDetY + 300u, id_line, 3u, border_cyan);

        // Badges row
        const unsigned by = kDetY + 346u;
        const bool has_save = meta && meta->has_save;
        const bool has_cfg = meta && meta->has_cfg;
        const bool has_pic = g_art_cache && g_art_cache->has_pic1;
        fill_rect(pixels, kDetX + 32u, by, 148u, 34u, has_save ? rgba(20, 74, 48) : rgba(24, 34, 54));
        draw_text(pixels, kDetX + 44u, by + 9u, has_save ? "SAVE: OK" : "NO SAVE", 2u, has_save ? pass_col : dim);
        fill_rect(pixels, kDetX + 194u, by, 148u, 34u, has_cfg ? rgba(20, 58, 92) : rgba(24, 34, 54));
        draw_text(pixels, kDetX + 206u, by + 9u, has_cfg ? "CFG: SAVED" : "CFG: DEF", 2u, has_cfg ? border_cyan : dim);
        fill_rect(pixels, kDetX + 356u, by, 148u, 34u, has_pic ? rgba(54, 32, 92) : rgba(24, 34, 54));
        draw_text(pixels, kDetX + 368u, by + 9u, has_pic ? "PIC1: HD" : "PIC1: --", 2u, has_pic ? purple_col : dim);

        // Effective per-game settings preview
        p5psp::core::GameConfig eff{};
        eff.render_mode = static_cast<std::uint8_t>(render_mode);
        eff.fullscreen_zoom = fullscreen_4x ? 1u : 0u;
        if (meta && meta->disc_id[0] != '\0') {
            p5psp::core::GameConfig saved{};
            if (p5psp::core::load_game_config(meta->disc_id, saved)) {
                eff = saved;
            }
        }
        fill_rect(pixels, kDetX + 32u, kDetY + 400u, kDetW - 64u, 2u, border_dim);
        char s1[64], s2[64], s3[64], s4[64];
        std::snprintf(s1,
                      sizeof(s1),
                      "RENDER: %s",
                      render_mode_tag(static_cast<RenderMode>(eff.render_mode <= 2u ? eff.render_mode : 0u)));
        std::snprintf(s2, sizeof(s2), "ZOOM:   %s", (eff.fullscreen_zoom != 0u) ? "4X FULLSCREEN" : "3X + HUD");
        std::snprintf(s3, sizeof(s3), "R-STICK:%s", right_stick_mode_label(eff.right_stick_mode));
        std::snprintf(s4,
                      sizeof(s4),
                      "AUDIO:  %s  RUMBLE:%u%%",
                      audio_filter_label(eff.audio_filter),
                      static_cast<unsigned>(eff.rumble_strength));
        draw_text(pixels, kDetX + 32u, kDetY + 424u, s1, 3u, white);
        draw_text(pixels, kDetX + 32u, kDetY + 466u, s2, 3u, white);
        draw_text(pixels, kDetX + 32u, kDetY + 508u, s3, 3u, white);
        draw_text(pixels, kDetX + 32u, kDetY + 550u, s4, 3u, pass_col);
    }

    // Status message box inside Right Panel
    fill_rect(pixels, kDetX + 32u, kDetY + kDetH - 134u, kDetW - 64u, 2u, border_dim);
    draw_text_clipped(pixels, kDetX + 32u, kDetY + kDetH - 112u, action_line, 2u, gold_col, 54u);
    if (std::strlen(action_line) > 54u) {
        draw_text_clipped(pixels, kDetX + 32u, kDetY + kDetH - 82u, action_line + 54u, 2u, gold_col, 54u);
    }
    draw_text(pixels, kDetX + 32u, kDetY + kDetH - 42u, "IN-GAME: PRESS TOUCHPAD FOR PRO MENU", 2u, dim);

    // Bottom Controller Legend Bar
    blend_rect(pixels, 0u, 968u, kFrameWidth, 112u, glass_dark, 224u);
    fill_rect(pixels, 64u, 968u, kFrameWidth - 128u, 3u, border_dim);
    draw_text(pixels,
              68u,
              1004u,
              "X: PLAY   SQ: ZOOM   O: RES   TRI: RESCAN   L1: EXPORT SAVES   R1: IMPORT SAVES",
              3u,
              border_cyan);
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
        g_hle.ge_mut().attach_hd_context(g_hd_ctx);
    }
    g_art_mem = p5psp::platform::allocate_guest_memory(sizeof(LauncherArtCache));
    if (g_art_mem.data != nullptr) {
        g_art_cache = static_cast<LauncherArtCache*>(g_art_mem.data);
        std::memset(g_art_cache, 0, sizeof(*g_art_cache));
        g_art_cache->pic1_game_idx = -1;
    }
    {
        char rt_msg[160];
        std::snprintf(rt_msg,
                      sizeof(rt_msg),
                      "Runtime: worker_lanes=%u hd2x=%d (%zu KiB) art=%d (%zu KiB)",
                      pool_lanes,
                      g_hd_ctx != nullptr ? 1 : 0,
                      sizeof(p5psp::gpu::PspGe::HdRenderContext) / 1024u,
                      g_art_cache != nullptr ? 1 : 0,
                      sizeof(LauncherArtCache) / 1024u);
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
    std::size_t selected = 0u;
    ensure_selected_pic1(games.data(), game_count, selected);
    bool fullscreen_4x = false;
    RenderMode render_mode = RenderMode::Hd15x;

    char action_line[160]{};
    std::snprintf(action_line, sizeof(action_line), "READY: PRESS X TO LAUNCH SELECTED PSP TITLE");

    p5psp::platform::PadState prev_pad{};
    std::uint8_t dirty_mask = 0x03u;
    std::uint32_t active_buf = 0u;
    std::int64_t flip_arg = 1;

    draw_cover_art_dashboard(
        frame0, report, prev_pad, games.data(), game_count, selected, fullscreen_4x, render_mode, action_line);
    flush_range_parallel(frame0, kActiveFrameBytes);
    (void)sceVideoOutSubmitFlip(video, 0, 1, flip_arg++);
    (void)sceVideoOutWaitVblank(video);
    dirty_mask &= ~0x01u;

    notify(report.passed()
               ? (p5psp::platform::is_audio_ready() ? "P5PSP Pro Ready (Audio 48kHz Cubic)" : "P5PSP Pro Ready")
               : "P5PSP Self-Test Issue");

    for (;;) {
        const auto pad = p5psp::platform::poll_pad();
        if (pad.connected) {
            p5psp::platform::set_pad_lightbar(30u, 110u, 255u);
        }
        const std::uint32_t newly_pressed = pad.buttons & ~prev_pad.buttons;

        if ((newly_pressed & p5psp::platform::kPadUp) != 0u && game_count > 0u) {
            selected = (selected == 0u) ? (game_count - 1u) : (selected - 1u);
            ensure_selected_pic1(games.data(), game_count, selected);
            dirty_mask = 0x03u;
        }
        if ((newly_pressed & p5psp::platform::kPadDown) != 0u && game_count > 0u) {
            selected = (selected + 1u) % game_count;
            ensure_selected_pic1(games.data(), game_count, selected);
            dirty_mask = 0x03u;
        }
        if ((newly_pressed & p5psp::platform::kPadSquare) != 0u) {
            fullscreen_4x = !fullscreen_4x;
            std::snprintf(action_line,
                          sizeof(action_line),
                          "DISPLAY ZOOM SET TO: %s",
                          fullscreen_4x ? "4X FULLSCREEN (1920X1080)" : "3X CENTERED + HUD");
            dirty_mask = 0x03u;
        }
        if ((newly_pressed & p5psp::platform::kPadCircle) != 0u) {
            render_mode = next_render_mode(render_mode);
            std::snprintf(action_line,
                          sizeof(action_line),
                          "RENDER MODE SET TO: %s",
                          render_mode_menu_label(render_mode));
            dirty_mask = 0x03u;
        }
        if ((newly_pressed & p5psp::platform::kPadL1) != 0u) {
            char dst[160]{};
            const std::size_t n = p5psp::core::export_persistent_backup(nullptr, dst, sizeof(dst));
            std::snprintf(action_line, sizeof(action_line), "EXPORTED %zu SAVE/CFG FILES -> %s", n, dst);
            p5psp::platform::log_info(action_line);
            notify(action_line);
            dirty_mask = 0x03u;
        }
        if ((newly_pressed & p5psp::platform::kPadR1) != 0u) {
            char src[160]{};
            const std::size_t n = p5psp::core::import_persistent_backup(nullptr, src, sizeof(src));
            refresh_game_badges(game_count);
            std::snprintf(action_line, sizeof(action_line), "IMPORTED %zu SAVE/CFG FILES <- %s", n, src);
            p5psp::platform::log_info(action_line);
            notify(action_line);
            dirty_mask = 0x03u;
        }
        if ((newly_pressed & p5psp::platform::kPadTriangle) != 0u) {
            populate_game_list(games.data(), games.size(), game_count);
            if (selected >= game_count) {
                selected = 0u;
            }
            ensure_selected_pic1(games.data(), game_count, selected);
            std::snprintf(action_line, sizeof(action_line), "RESCANNED TARGET DIRECTORIES (%zu ITEMS)", game_count);
            dirty_mask = 0x03u;
        }
        if ((newly_pressed & p5psp::platform::kPadCross) != 0u && selected < game_count) {
            (void)launch_selected_game(video,
                                       frame0,
                                       frame1,
                                       active_buf,
                                       flip_arg,
                                       games[selected],
                                       fullscreen_4x,
                                       render_mode,
                                       action_line,
                                       sizeof(action_line));
            refresh_game_badges(game_count);
            dirty_mask = 0x03u;
        }

        if (pad.connected != prev_pad.connected) {
            dirty_mask = 0x03u;
        }

        const std::uint32_t back_buf = 1u - active_buf;
        if ((dirty_mask & (1u << back_buf)) != 0u) {
            std::uint32_t* back_ptr = (back_buf == 0u) ? frame0 : frame1;
            draw_cover_art_dashboard(back_ptr,
                                     report,
                                     pad,
                                     games.data(),
                                     game_count,
                                     selected,
                                     fullscreen_4x,
                                     render_mode,
                                     action_line);
            flush_range_parallel(back_ptr, kActiveFrameBytes);
            dirty_mask &= static_cast<std::uint8_t>(~(1u << back_buf));
            if (sceVideoOutSubmitFlip(video, static_cast<std::int32_t>(back_buf), 1, flip_arg++) == 0) {
                active_buf = back_buf;
            }
        }

        prev_pad = pad;
        (void)sceVideoOutWaitVblank(video);
    }
}
