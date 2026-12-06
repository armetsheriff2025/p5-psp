#pragma once

#include <cstddef>
#include <cstdint>

#include "core/cpu/allegrex.hpp"
#include "core/hle/psp_hle.hpp"
#include "core/memory/psp_memory.hpp"

namespace p5psp::core {

inline constexpr uint32_t kSaveStateMagic = 0x53533550u;  // "P5SS"
inline constexpr uint32_t kSaveStateVersion = 1u;
inline constexpr uint32_t kSaveStateSlotCount = 5u;
inline constexpr uint32_t kSaveStateThumbW = 160u;
inline constexpr uint32_t kSaveStateThumbH = 90u;
inline constexpr uint32_t kSaveStatePageBytes = 65536u;  // 64 KiB sparse RAM pages

struct SaveStateHeader {
    uint32_t magic = kSaveStateMagic;
    uint32_t version = kSaveStateVersion;
    char disc_id[32]{};
    char game_title[64]{};
    uint64_t vblank_count = 0u;
    uint32_t main_ram_size = 0u;
    uint32_t cpu_state_bytes = 0u;
    uint32_t hle_state_bytes = 0u;
    uint32_t page_count = 0u;
    uint32_t nonzero_pages = 0u;
    uint32_t thumb_w = kSaveStateThumbW;
    uint32_t thumb_h = kSaveStateThumbH;
    uint64_t page_bitmap[16]{};  // Up to 1024 x 64 KiB = 64 MiB
    uint32_t thumb_rgba[kSaveStateThumbW * kSaveStateThumbH]{};
};

struct SaveStateSlotInfo {
    bool occupied = false;
    uint8_t slot_index = 0u;  // 0..4 (Slot 1..Slot 5)
    char disc_id[32]{};
    char game_title[64]{};
    uint64_t vblank_count = 0u;
    uint64_t file_size_bytes = 0u;
    char path[256]{};
};

/// Build deterministic persistent file path for a game's save-state slot (0..4).
void build_save_state_path(const char* disc_id, uint8_t slot_index, char* out_path, size_t cap) noexcept;

/// Save full emulator state (CPU + HLE + GE + Scratchpad + VRAM + sparse Main RAM + 160x90 thumbnail).
bool save_state_to_slot(const char* disc_id,
                        const char* game_title,
                        uint8_t slot_index,
                        const PspMemory& mem,
                        AllegrexCpu& cpu,
                        hle::PspHleKernel& hle,
                        const uint32_t* optional_thumb_160x90 = nullptr) noexcept;

/// Load full emulator state from slot (0..4), restoring CPU, HLE, GE, and all PSP memory banks.
bool load_state_from_slot(const char* disc_id,
                          uint8_t slot_index,
                          PspMemory& mem,
                          AllegrexCpu& cpu,
                          hle::PspHleKernel& hle) noexcept;

/// Probe metadata (and optional 160x90 RGBA thumbnail) for a save-state slot without reading RAM body.
bool probe_save_state_slot(const char* disc_id,
                           uint8_t slot_index,
                           SaveStateSlotInfo& out_info,
                           uint32_t* out_thumb_160x90 = nullptr) noexcept;

/// Delete a save-state slot file if present.
bool delete_save_state_slot(const char* disc_id, uint8_t slot_index) noexcept;

}  // namespace p5psp::core
