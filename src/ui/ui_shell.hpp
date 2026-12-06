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

enum class ConsoleHub : uint8_t {
    Games       = 0u,
    Saves       = 1u,
    Multiplayer = 2u,
    System      = 3u,
    Count       = 4u,
};

struct ShellGameItem {
    char title[64]{};
    char disc_id[32]{};
    char path[256]{};
    const uint32_t* icon_rgba = nullptr;
    uint32_t icon_w = 0u;
    uint32_t icon_h = 0u;
    bool has_icon = false;
    bool has_save = false;
    bool has_cfg = false;
    bool favorite = false;
    bool is_builtin = false;
};

struct ShellSaveItem {
    char folder[64]{};
    char disc_id[32]{};
    const uint32_t* icon_rgba = nullptr;
    uint32_t icon_w = 0u;
    uint32_t icon_h = 0u;
};

struct ShellDiagnostics {
    bool memory_ready = false;
    bool mirror_ok = false;
    bool cpu_ok = false;
    bool fpu_vfpu_ok = false;
    bool loader_ok = false;
    bool hle_ge_ok = false;
    bool audio_ready = false;
    bool pad_connected = false;
    uint32_t worker_lanes = 1u;
    uint64_t bus_faults = 0u;
    uint32_t pad_buttons = 0u;
    uint8_t pad_lx = 128u;
    uint8_t pad_ly = 128u;
    uint8_t pad_rx = 128u;
    uint8_t pad_ry = 128u;
    char gpu_probe_summary[192]{};

    [[nodiscard]] bool self_test_passed() const noexcept {
        return memory_ready && mirror_ok && cpu_ok && fpu_vfpu_ok && loader_ok && hle_ge_ok && bus_faults == 0u;
    }
};

struct ShellSettings {
    uint8_t default_render_mode = 0u;      // 0=HD1.5X, 1=HD2X, 2=1XPAR, 3=HD4X (1080p RDNA2)
    uint8_t default_fullscreen_4x = 0u;    // 0=3X+HUD, 1=4X Fullscreen
    uint8_t default_right_stick_mode = 0u; // 0..3
    uint8_t default_rumble_strength = 60u; // 0/30/60/100
    uint8_t default_audio_filter = 1u;     // 0=Standard, 1=Cubic, 2=Cubic+Wide
    bool show_waves = true;
    bool sfx_enabled = true;
    bool hover_music_enabled = true;
    bool ui_haptics_enabled = true;
};

enum class ShellActionKind : uint8_t {
    None = 0u,
    LaunchGame,
    RescanLibrary,
    ExportBackup,
    ImportBackup,
};

struct ShellStepResult {
    ShellActionKind action = ShellActionKind::None;
    size_t game_index = 0u;
    bool need_pic1_refresh = false;
    bool need_snd0_load = false;
};

/// Clean-room 60 fps PS5 + PSP XMB Fusion Console OS Shell (zero heap, zero libm, trivially destructible).
class UiShell {
public:
    static constexpr size_t kMaxGames = 16u;
    static constexpr size_t kMaxSaves = 32u;

    UiShell() = default;

    void init(const ShellSettings& settings, bool play_boot_splash = true) noexcept;

    void set_games(const ShellGameItem* items, size_t count) noexcept;
    void set_saves(const ShellSaveItem* items, size_t count) noexcept;
    void set_diagnostics(const ShellDiagnostics& diag) noexcept { diag_ = diag; }

    /// Supply current & previous full-bleed PIC1.PNG pointers for smooth crossfading on the GAMES hub.
    void set_backdrop_art(const uint32_t* curr_rgba,
                          uint32_t curr_w,
                          uint32_t curr_h,
                          const uint32_t* prev_rgba,
                          uint32_t prev_w,
                          uint32_t prev_h) noexcept;

    void show_toast(const char* title, const char* subtitle, uint32_t accent_color) noexcept;

    /// Advance 60 Hz animations, input handling, soundscape, and lightbar.
    [[nodiscard]] ShellStepResult update_60hz(const platform::PadState& pad, UiSoundscape* sfx) noexcept;

    /// Render the complete 1920x1080 Console OS frame onto canvas (Host linear or PS5 RDNA2-tiled).
    /// Set backdrop_prerendered=true when the PS5 RDNA2 GPU already rendered the 1080p backdrop into canvas.
    void render(UiCanvas& canvas,
                const UiFontAtlas& font,
                const UiSoundscape* sfx,
                bool backdrop_prerendered = false) const noexcept;

    [[nodiscard]] ConsoleHub active_hub() const noexcept { return hub_; }
    void set_active_hub(ConsoleHub h) noexcept { hub_ = h; }
    [[nodiscard]] size_t selected_game() const noexcept { return selected_game_; }
    [[nodiscard]] const ShellSettings& settings() const noexcept { return settings_; }
    [[nodiscard]] ShellSettings& settings_mut() noexcept { return settings_; }
    [[nodiscard]] bool in_boot_splash() const noexcept { return boot_frames_ > 0u; }
    [[nodiscard]] float time_sec() const noexcept { return time_sec_; }
    [[nodiscard]] uint8_t pic_fade_u8() const noexcept;
    [[nodiscard]] bool wants_pic_backdrop() const noexcept { return boot_frames_ == 0u && hub_ == ConsoleHub::Games; }
    [[nodiscard]] bool wants_waves() const noexcept { return boot_frames_ > 0u || settings_.show_waves; }

private:
    void sync_selected_game_config() noexcept;
    void apply_hub_lightbar() const noexcept;
    void draw_top_bar(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_games_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept;
    void draw_game_settings_drawer(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_saves_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_multiplayer_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_system_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_toast(UiCanvas& canvas, const UiFontAtlas& font) const noexcept;
    void draw_boot_splash(UiCanvas& canvas, const UiFontAtlas& font, bool backdrop_prerendered) const noexcept;

    ConsoleHub hub_ = ConsoleHub::Games;
    ShellSettings settings_{};
    ShellDiagnostics diag_{};

    ShellGameItem games_[kMaxGames]{};
    size_t game_count_ = 0u;
    size_t selected_game_ = 0u;

    ShellSaveItem saves_[kMaxSaves]{};
    size_t save_count_ = 0u;
    size_t selected_save_ = 0u;
    uint8_t saves_focus_col_ = 0u;  // 0=Memory Card list, 1=Backup buttons

    // Games hub focus & drawer
    uint8_t games_row_ = 0u;         // 0=Carousel, 1=Hero Action Bar
    uint8_t hero_btn_ = 0u;          // 0=Play, 1=Settings, 2=Favorite, 3=Rescan
    bool game_drawer_open_ = false;
    uint8_t game_drawer_row_ = 0u;   // 0..4
    core::GameConfig active_game_cfg_{};

    // System hub focus
    uint8_t sys_category_ = 0u;      // 0..4
    uint8_t sys_item_ = 0u;
    bool sys_focus_right_ = false;

    // Multiplayer hub preview focus
    uint8_t mp_mode_ = 0u;           // 0=Local LAN, 1=Online PRO

    // Backdrop crossfade state
    const uint32_t* pic_curr_ = nullptr;
    uint32_t pic_curr_w_ = 0u;
    uint32_t pic_curr_h_ = 0u;
    const uint32_t* pic_prev_ = nullptr;
    uint32_t pic_prev_w_ = 0u;
    uint32_t pic_prev_h_ = 0u;
    float pic_fade_ = 1.0f;

    // 60 Hz animation & hover timers
    float time_sec_ = 0.0f;
    uint32_t boot_frames_ = 0u;
    uint32_t hover_frames_ = 0u;
    bool snd0_requested_for_sel_ = false;
    SpringValue carousel_scroll_{};
    SpringValue focus_scale_{};
    SpringValue drawer_slide_{};
    SpringValue tab_indicator_x_{};
    SpringValue tab_indicator_w_{};

    // Notification toast
    bool toast_active_ = false;
    uint32_t toast_frames_left_ = 0u;
    SpringValue toast_slide_{};
    char toast_title_[64]{};
    char toast_sub_[96]{};
    uint32_t toast_accent_ = theme::kAccentPsBlue;

    // Input edge/repeat tracking
    uint32_t prev_buttons_ = 0u;
    uint8_t stick_dir_prev_ = 0u;  // bit0=L, bit1=R, bit2=U, bit3=D
    uint32_t repeat_timer_ = 0u;
    uint32_t held_nav_mask_ = 0u;
};

}  // namespace p5psp::ui
