#pragma once

#include <cstddef>
#include <cstdint>

#include "core/memory/psp_memory.hpp"

namespace p5psp::core {

/// Clean-room zero-heap PSP CWCheat parser, applier, and persistent `.ini` manager.
/// Loads and saves `<persistent_root>/cheats/<DISC_ID>.ini` in standard CWCheat format
/// (`_S`, `_G`, `_C0`/`_C1`, `_L 0xADDR 0xVAL`) and applies enabled codes at 60 Hz.
class CwCheatEngine {
public:
    static constexpr size_t kMaxCheats = 32u;
    static constexpr size_t kMaxLinesPerCheat = 24u;

    struct CodeLine {
        uint32_t addr = 0u;
        uint32_t val = 0u;
    };

    struct CheatEntry {
        char name[48]{};
        bool enabled = false;
        uint16_t line_count = 0u;
        CodeLine lines[kMaxLinesPerCheat]{};
    };

    void clear() noexcept;

    /// Load cheats for `disc_id` from `<persistent_root>/cheats/<DISC_ID>.ini`.
    /// Returns true if the file existed and parsed cleanly (or false if no file yet).
    bool load_for_disc(const char* disc_id, const char* game_title = nullptr) noexcept;

    /// Parse CWCheat text buffer directly (useful for unit tests and in-memory loading).
    bool parse_buffer(const char* text, size_t len, const char* disc_id, const char* game_title = nullptr) noexcept;

    /// Persist current cheats & enabled states atomically back to `<persistent_root>/cheats/<DISC_ID>.ini`.
    bool save_for_disc() const noexcept;

    /// Toggle cheat `index` on/off and persist immediately.
    bool toggle_cheat(size_t index, bool persist = true) noexcept;

    /// Apply all enabled cheats to PSP guest RAM (call once per frame at 60 Hz).
    /// `psp_buttons` is the current SCE_CTRL_* bitmask for 0xD button conditionals.
    void apply_frame(PspMemory& mem, uint32_t psp_buttons = 0u) const noexcept;

    [[nodiscard]] const char* disc_id() const noexcept { return disc_id_; }
    [[nodiscard]] const char* game_title() const noexcept { return game_title_; }
    [[nodiscard]] size_t cheat_count() const noexcept { return cheat_count_; }
    [[nodiscard]] size_t enabled_count() const noexcept;
    [[nodiscard]] const CheatEntry* cheat(size_t index) const noexcept {
        return (index < cheat_count_) ? &cheats_[index] : nullptr;
    }

private:
    char disc_id_[24]{};
    char game_title_[64]{};
    CheatEntry cheats_[kMaxCheats]{};
    size_t cheat_count_ = 0u;
};

}  // namespace p5psp::core
