#pragma once

#include <cstddef>
#include <cstdint>

#include "core/config/game_config.hpp"
#include "platform/pal.hpp"
#include "ui/ui_anim.hpp"
#include "ui/ui_canvas.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_sfx.hpp"

namespace p5psp::ui {

enum class ControlCenterAction : uint8_t {
    None = 0u,
    ResumeGame,
    ReturnToHome,
    CaptureScreenshot,
    ExportBackup,
    SaveState,
    LoadState,
    ToggleCheat,
};

struct ControlCenterStep {
    ControlCenterAction action = ControlCenterAction::None;
    bool config_changed = false;
    bool render_mode_changed = false;
    bool audio_filter_changed = false;
    uint8_t rumble_test_pulse = 0u;
    uint8_t state_slot = 0u;  // 0..4 (Slot 1..5)
    uint8_t cheat_index = 0u;
};

struct PerfHudTelemetry {
    float fps = 60.0f;
    float frame_ms = 16.67f;
    uint32_t emu_us = 0u;
    uint32_t blit_us = 0u;
    uint32_t jit_blocks = 0u;
    uint64_t bus_faults = 0u;
    uint8_t render_mode = 3u;
    uint8_t display_shader = 0u;
    const float* frame_ms_history = nullptr;
    size_t history_count = 0u;
};

/// 60 fps Frosted-Glass PS5 Control Center In-Game Overlay (zero heap, zero libm, trivially destructible).
/// Floats a PS5-style bottom icon dock + contextual frosted Quick Card over the RDNA2-blurred paused gameplay frame.
class UiControlCenter {
public:
    static constexpr uint8_t kDockCount = 7u;

    UiControlCenter() = default;

    void open(const char* game_title,
              const char* disc_id,
              const core::GameConfig& cfg,
              const PerfHudTelemetry& perf) noexcept;

    void set_status_message(const char* msg, uint32_t accent_color = theme::kAccentCyan) noexcept;
    void set_slot_occupied(uint8_t slot, bool occupied) noexcept {
        if (slot < 5u) slot_occupied_[slot] = occupied;
    }
    void set_cheat_info(size_t count, size_t enabled_count, const char* cur_name, bool cur_enabled, bool mp_locked) noexcept;
    [[nodiscard]] uint8_t selected_cheat_index() const noexcept { return cheat_idx_; }

    [[nodiscard]] ControlCenterStep update_60hz(const platform::PadState& pad,
                                                core::GameConfig& cfg,
                                                UiSoundscape* sfx) noexcept;

    /// Render the PS5 Control Center overlay onto canvas (expects frozen/blurred game frame already attached/drawn).
    void render(UiCanvas& canvas,
                const UiFontAtlas& font,
                const core::GameConfig& cfg) const noexcept;

    /// Render the SteamOS-style Live In-Game Performance HUD (mode 1 = Compact Pill, mode 2 = Full Telemetry Graph).
    static void draw_perf_hud(UiCanvas& canvas,
                              const UiFontAtlas& font,
                              uint8_t perf_hud_mode,
                              const PerfHudTelemetry& perf) noexcept;

    [[nodiscard]] uint8_t selected_dock() const noexcept { return dock_idx_; }
    [[nodiscard]] uint8_t selected_row() const noexcept { return card_row_; }

private:
    void draw_quick_card(UiCanvas& canvas, const UiFontAtlas& font, const core::GameConfig& cfg) const noexcept;
    void draw_dock_bar(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;

    char title_[64]{};
    char disc_id_[32]{};
    char status_msg_[128]{};
    uint32_t status_accent_ = theme::kAccentCyan;
    PerfHudTelemetry perf_{};

    uint8_t dock_idx_ = 0u;  // 0=Resume, 1=Display, 2=Controls, 3=Audio, 4=Capture, 5=States, 6=Home
    uint8_t card_row_ = 0u;
    bool focus_card_ = false;  // false=Dock Bar, true=Inside Quick Card
    uint8_t state_slot_ = 0u;  // 0..4
    bool slot_occupied_[5]{};
    uint8_t cheat_idx_ = 0u;
    size_t cheat_count_ = 0u;
    size_t cheat_enabled_count_ = 0u;
    bool cheat_cur_enabled_ = false;
    bool cheat_mp_locked_ = false;
    char cheat_cur_name_[48]{};

    float time_sec_ = 0.0f;
    SpringValue open_slide_{};
    SpringValue dock_cursor_{};
    uint32_t prev_buttons_ = 0u;
    bool wait_touchpad_release_ = true;
    uint8_t stick_dir_prev_ = 0u;
};

}  // namespace p5psp::ui
