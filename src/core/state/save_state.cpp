#include "core/state/save_state.hpp"

#include <cstdio>
#include <cstring>

#include "core/config/game_config.hpp"
#include "core/gpu/psp_ge.hpp"
#include "platform/pal.hpp"

namespace p5psp::core {

namespace {

bool is_page_all_zero(const uint8_t* ptr, size_t len) noexcept {
    const auto* w = reinterpret_cast<const uint64_t*>(ptr);
    const size_t n64 = len / sizeof(uint64_t);
    for (size_t i = 0u; i < n64; ++i) {
        if (w[i] != 0u) return false;
    }
    return true;
}

void capture_vram_thumb_160x90(const PspMemory& mem,
                               const hle::DisplayState& disp,
                               uint32_t* out_rgba) noexcept {
    for (uint32_t ty = 0u; ty < kSaveStateThumbH; ++ty) {
        const uint32_t sy = (ty * gpu::PspGe::kScreenHeight) / kSaveStateThumbH;
        uint32_t row480[gpu::PspGe::kScreenWidth]{};
        gpu::PspGe::render_row_to_rgba480(mem, disp.framebuf_addr, disp.buffer_width, disp.pixel_format, sy, row480);
        for (uint32_t tx = 0u; tx < kSaveStateThumbW; ++tx) {
            const uint32_t sx = (tx * gpu::PspGe::kScreenWidth) / kSaveStateThumbW;
            out_rgba[ty * kSaveStateThumbW + tx] = row480[sx] | 0xFF000000u;
        }
    }
}

struct TempBlockGuard {
    platform::GuestMemoryBlock blk{};
    ~TempBlockGuard() noexcept { platform::free_guest_memory(blk); }
};

}  // namespace

void build_save_state_path(const char* disc_id, uint8_t slot_index, char* out_path, size_t cap) noexcept {
    if (!out_path || cap == 0u) return;
    char key[32]{};
    sanitize_config_key(disc_id, key, sizeof(key));
    const unsigned slot_num = static_cast<unsigned>((slot_index % kSaveStateSlotCount) + 1u);
    std::snprintf(out_path, cap, "%s/savestates/%s_slot%u.p5s", platform::persistent_root_dir(), key, slot_num);
}

bool save_state_to_slot(const char* disc_id,
                        const char* game_title,
                        uint8_t slot_index,
                        const PspMemory& mem,
                        AllegrexCpu& cpu,
                        hle::PspHleKernel& hle,
                        const uint32_t* optional_thumb_160x90) noexcept {
    if (slot_index >= kSaveStateSlotCount || !mem.is_ready()) return false;

    char dir[256]{};
    std::snprintf(dir, sizeof(dir), "%s/savestates", platform::persistent_root_dir());
    (void)platform::make_directory_recursive(dir);

    char path[256]{};
    build_save_state_path(disc_id, slot_index, path, sizeof(path));

    const size_t scratch_bytes = sizeof(SaveStateHeader) + hle::PspHleKernel::snapshot_byte_size();
    TempBlockGuard tmp{platform::allocate_guest_memory(scratch_bytes)};
    if (!tmp.blk.data) return false;

    auto* hdr = static_cast<SaveStateHeader*>(tmp.blk.data);
    *hdr = SaveStateHeader{};
    hdr->magic = kSaveStateMagic;
    hdr->version = kSaveStateVersion;
    std::snprintf(hdr->disc_id, sizeof(hdr->disc_id), "%s", disc_id ? disc_id : "LOCAL");
    std::snprintf(hdr->game_title, sizeof(hdr->game_title), "%s", game_title ? game_title : "PSP Game");
    hdr->vblank_count = hle.display().vblank_count;
    hdr->main_ram_size = mem.main_ram_size();
    hdr->cpu_state_bytes = static_cast<uint32_t>(sizeof(AllegrexState));
    hdr->hle_state_bytes = static_cast<uint32_t>(hle::PspHleKernel::snapshot_byte_size());
    hdr->page_count = hdr->main_ram_size / kSaveStatePageBytes;
    hdr->nonzero_pages = 0u;
    hdr->thumb_w = kSaveStateThumbW;
    hdr->thumb_h = kSaveStateThumbH;

    if (optional_thumb_160x90) {
        std::memcpy(hdr->thumb_rgba, optional_thumb_160x90, sizeof(hdr->thumb_rgba));
    } else {
        capture_vram_thumb_160x90(mem, hle.display(), hdr->thumb_rgba);
    }

    auto* hle_snap = reinterpret_cast<uint8_t*>(tmp.blk.data) + sizeof(SaveStateHeader);
    if (!hle.capture_snapshot(cpu, hle_snap, hle::PspHleKernel::snapshot_byte_size())) {
        return false;
    }

    const uint8_t* const scratchpad = mem.translate(psp_mem::kScratchpadBase, psp_mem::kScratchpadSize);
    const uint8_t* const vram = mem.translate(psp_mem::kVramBase, psp_mem::kVramSize);
    const uint8_t* const main_ram = mem.translate(psp_mem::kMainRamBase, hdr->main_ram_size);
    if (!scratchpad || !vram || !main_ram) return false;

    for (uint32_t p = 0u; p < hdr->page_count && p < 1024u; ++p) {
        if (!is_page_all_zero(main_ram + static_cast<size_t>(p) * kSaveStatePageBytes, kSaveStatePageBytes)) {
            hdr->page_bitmap[p >> 6] |= (uint64_t{1u} << (p & 63u));
            ++hdr->nonzero_pages;
        }
    }

    char tmp_path[272]{};
    std::snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    auto fs = platform::open_rw_file_stream(
        tmp_path, platform::kFileOpenWrite | platform::kFileOpenCreate | platform::kFileOpenTrunc);
    if (fs.handle < 0) return false;

    uint64_t off = 0u;
    auto write_chunk = [&](const void* data, size_t len) noexcept -> bool {
        const size_t wrote = platform::write_file_stream_at(fs, off, static_cast<const uint8_t*>(data), len);
        if (wrote != len) return false;
        off += len;
        return true;
    };

    bool ok = write_chunk(hdr, sizeof(SaveStateHeader)) &&
              write_chunk(&cpu.state(), sizeof(AllegrexState)) &&
              write_chunk(hle_snap, hle::PspHleKernel::snapshot_byte_size()) &&
              write_chunk(scratchpad, psp_mem::kScratchpadSize) &&
              write_chunk(vram, psp_mem::kVramSize);

    for (uint32_t p = 0u; ok && p < hdr->page_count && p < 1024u; ++p) {
        if ((hdr->page_bitmap[p >> 6] & (uint64_t{1u} << (p & 63u))) != 0u) {
            ok = write_chunk(main_ram + static_cast<size_t>(p) * kSaveStatePageBytes, kSaveStatePageBytes);
        }
    }

    platform::close_file_stream(fs);
    if (!ok) {
        (void)platform::delete_file(tmp_path);
        return false;
    }
    (void)platform::delete_file(path);
    return platform::rename_file(tmp_path, path);
}

bool load_state_from_slot(const char* disc_id,
                          uint8_t slot_index,
                          PspMemory& mem,
                          AllegrexCpu& cpu,
                          hle::PspHleKernel& hle) noexcept {
    if (slot_index >= kSaveStateSlotCount || !mem.is_ready()) return false;

    char path[256]{};
    build_save_state_path(disc_id, slot_index, path, sizeof(path));

    auto fs = platform::open_file_stream(path);
    if (fs.handle < 0 || fs.size < sizeof(SaveStateHeader)) {
        platform::close_file_stream(fs);
        return false;
    }

    const size_t scratch_bytes = sizeof(SaveStateHeader) + hle::PspHleKernel::snapshot_byte_size();
    TempBlockGuard tmp{platform::allocate_guest_memory(scratch_bytes)};
    if (!tmp.blk.data) {
        platform::close_file_stream(fs);
        return false;
    }

    auto* hdr = static_cast<SaveStateHeader*>(tmp.blk.data);
    uint64_t off = 0u;
    auto read_chunk = [&](void* dst, size_t len) noexcept -> bool {
        if (!platform::read_file_stream_at(&fs, off, static_cast<uint8_t*>(dst), len)) return false;
        off += len;
        return true;
    };

    if (!read_chunk(hdr, sizeof(SaveStateHeader)) ||
        hdr->magic != kSaveStateMagic ||
        hdr->version != kSaveStateVersion ||
        hdr->main_ram_size != mem.main_ram_size() ||
        hdr->cpu_state_bytes != sizeof(AllegrexState) ||
        hdr->hle_state_bytes != hle::PspHleKernel::snapshot_byte_size()) {
        platform::close_file_stream(fs);
        return false;
    }

    AllegrexState new_cpu_state{};
    auto* hle_snap = reinterpret_cast<uint8_t*>(tmp.blk.data) + sizeof(SaveStateHeader);

    uint8_t* const scratchpad = mem.translate(psp_mem::kScratchpadBase, psp_mem::kScratchpadSize);
    uint8_t* const vram = mem.translate(psp_mem::kVramBase, psp_mem::kVramSize);
    uint8_t* const main_ram = mem.translate(psp_mem::kMainRamBase, hdr->main_ram_size);
    if (!scratchpad || !vram || !main_ram) {
        platform::close_file_stream(fs);
        return false;
    }

    bool ok = read_chunk(&new_cpu_state, sizeof(AllegrexState)) &&
              read_chunk(hle_snap, hle::PspHleKernel::snapshot_byte_size()) &&
              read_chunk(scratchpad, psp_mem::kScratchpadSize) &&
              read_chunk(vram, psp_mem::kVramSize);

    for (uint32_t p = 0u; ok && p < hdr->page_count && p < 1024u; ++p) {
        uint8_t* page_ptr = main_ram + static_cast<size_t>(p) * kSaveStatePageBytes;
        if ((hdr->page_bitmap[p >> 6] & (uint64_t{1u} << (p & 63u))) != 0u) {
            ok = read_chunk(page_ptr, kSaveStatePageBytes);
        } else {
            std::memset(page_ptr, 0, kSaveStatePageBytes);
        }
    }

    platform::close_file_stream(fs);
    if (!ok) return false;

    cpu.state() = new_cpu_state;
    return hle.restore_snapshot(mem, cpu, hle_snap, hle::PspHleKernel::snapshot_byte_size());
}

bool probe_save_state_slot(const char* disc_id,
                           uint8_t slot_index,
                           SaveStateSlotInfo& out_info,
                           uint32_t* out_thumb_160x90) noexcept {
    out_info = SaveStateSlotInfo{};
    out_info.slot_index = slot_index;
    if (slot_index >= kSaveStateSlotCount || !disc_id || disc_id[0] == '\0') return false;

    build_save_state_path(disc_id, slot_index, out_info.path, sizeof(out_info.path));
    auto fs = platform::open_file_stream(out_info.path);
    if (fs.handle < 0 || fs.size < sizeof(SaveStateHeader)) {
        platform::close_file_stream(fs);
        return false;
    }

    TempBlockGuard tmp{platform::allocate_guest_memory(sizeof(SaveStateHeader))};
    if (!tmp.blk.data) {
        platform::close_file_stream(fs);
        return false;
    }
    auto* hdr = static_cast<SaveStateHeader*>(tmp.blk.data);
    const bool read_ok = platform::read_file_stream_at(
        &fs, 0u, reinterpret_cast<uint8_t*>(hdr), sizeof(SaveStateHeader));
    const uint64_t fsz = fs.size;
    platform::close_file_stream(fs);

    if (!read_ok || hdr->magic != kSaveStateMagic || hdr->version != kSaveStateVersion) {
        return false;
    }

    out_info.occupied = true;
    out_info.file_size_bytes = fsz;
    out_info.vblank_count = hdr->vblank_count;
    std::snprintf(out_info.disc_id, sizeof(out_info.disc_id), "%s", hdr->disc_id);
    std::snprintf(out_info.game_title, sizeof(out_info.game_title), "%s", hdr->game_title);
    if (out_thumb_160x90 && hdr->thumb_w == kSaveStateThumbW && hdr->thumb_h == kSaveStateThumbH) {
        std::memcpy(out_thumb_160x90, hdr->thumb_rgba, sizeof(hdr->thumb_rgba));
    }
    return true;
}

bool delete_save_state_slot(const char* disc_id, uint8_t slot_index) noexcept {
    if (slot_index >= kSaveStateSlotCount || !disc_id || disc_id[0] == '\0') return false;
    char path[256]{};
    build_save_state_path(disc_id, slot_index, path, sizeof(path));
    return platform::delete_file(path);
}

}  // namespace p5psp::core
