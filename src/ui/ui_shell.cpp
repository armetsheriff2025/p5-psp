#include "ui/ui_shell.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace p5psp::ui {

namespace {

const char* render_mode_short(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "HD 2X";
        case 2u: return "1X PAR";
        case 3u: return "HD 4X";
        default: return "HD 1.5X";
    }
}

const char* render_mode_long(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "HD 2X (960x544 Bilinear)";
        case 2u: return "1X Parallel (480x272)";
        case 3u: return "HD 4X (1920x1088 RDNA2 1080p)";
        default: return "HD 1.5X (720x408 Bilinear)";
    }
}

const char* display_shader_short(uint8_t s) noexcept {
    switch (s) {
        case 1u: return "CRISP";
        case 2u: return "PSP LCD";
        case 3u: return "CRT";
        default: return "BILINEAR";
    }
}

const char* display_shader_long(uint8_t s) noexcept {
    switch (s) {
        case 1u: return "Crisp Sharp Pixel";
        case 2u: return "PSP LCD Subpixel Grid";
        case 3u: return "Retro CRT Scanlines";
        default: return "Clean Bilinear";
    }
}

const char* perf_hud_label(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "Compact FPS Pill";
        case 2u: return "Full Telemetry Graph";
        default: return "Off";
    }
}

const char* theme_preset_label(uint8_t p) noexcept {
    switch (p) {
        case 1u: return "Obsidian & Liquid Amber";
        case 2u: return "Electric RDNA2 Cyan";
        case 3u: return "OLED Stealth Platinum";
        default: return "Hybrid Adaptive Key-Art";
    }
}

const char* rstick_label(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "D-Pad Camera";
        case 2u: return "Face Camera";
        case 3u: return "Swap Sticks";
        default: return "Off";
    }
}

const char* audio_filter_name(uint8_t m) noexcept {
    switch (m) {
        case 0u: return "Standard";
        case 2u: return "Cubic + Wide";
        default: return "Cubic SRC";
    }
}

const char* filter_name(LibraryFilter f) noexcept {
    switch (f) {
        case LibraryFilter::Recent:    return "RECENT";
        case LibraryFilter::Favorites: return "FAVORITES";
        case LibraryFilter::Retail:    return "RETAIL";
        case LibraryFilter::Homebrew:  return "HOMEBREW";
        default:                       return "ALL";
    }
}

void format_playtime(uint32_t secs, char* out, size_t cap) noexcept {
    if (secs < 60u) {
        std::snprintf(out, cap, secs == 0u ? "NEW" : "< 1m");
        return;
    }
    const uint32_t mins = secs / 60u;
    const uint32_t hrs = mins / 60u;
    const uint32_t rem_m = mins % 60u;
    if (hrs > 0u) {
        std::snprintf(out, cap, "%uh %02um", static_cast<unsigned>(hrs), static_cast<unsigned>(rem_m));
    } else {
        std::snprintf(out, cap, "%um", static_cast<unsigned>(mins));
    }
}

void format_bytes(uint64_t bytes, char* out, size_t cap) noexcept {
    if (bytes == 0u) {
        out[0] = '\0';
        return;
    }
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        const uint64_t gb100 = (bytes * 100ULL) / (1024ULL * 1024ULL * 1024ULL);
        std::snprintf(out, cap, "%llu.%02llu GB",
                      static_cast<unsigned long long>(gb100 / 100ULL),
                      static_cast<unsigned long long>(gb100 % 100ULL));
    } else if (bytes >= 1024ULL * 1024ULL) {
        const uint64_t mb = (bytes + 524287ULL) / (1024ULL * 1024ULL);
        std::snprintf(out, cap, "%llu MB", static_cast<unsigned long long>(mb));
    } else {
        const uint64_t kb = (bytes + 511ULL) / 1024ULL;
        std::snprintf(out, cap, "%llu KB", static_cast<unsigned long long>(kb));
    }
}

uint8_t step_rumble(uint8_t cur, int dir) noexcept {
    constexpr uint8_t kPresets[4] = {0u, 30u, 60u, 100u};
    int idx = 2;
    for (int i = 0; i < 4; ++i) {
        if (cur <= kPresets[i]) {
            idx = i;
            break;
        }
    }
    return kPresets[(idx + dir + 4) % 4];
}

constexpr const char* kHubNames[4] = {"GAMES", "SAVES & MEDIA", "NETWORK", "SYSTEM"};

// Top-bar pill geometry (centered inside 1920px)
struct HubTabGeom {
    int32_t x;
    int32_t w;
};
constexpr HubTabGeom kHubTabs[4] = {
    {620, 126},
    {754, 212},
    {974, 152},
    {1134, 134},
};
constexpr int32_t kSwitcherX = 610;
constexpr int32_t kSwitcherW = 668;

// On-Screen Keyboard layout (4 rows x 10 cols)
constexpr const char* kOskRowsUpper[4] = {
    "1234567890",
    "QWERTYUIOP",
    "ASDFGHJKL_",
    "ZXCVBNM-<+",  // '<' = Backspace, '+' = Done/Confirm
};
constexpr const char* kOskRowsLower[4] = {
    "1234567890",
    "qwertyuiop",
    "asdfghjkl_",
    "zxcvbnm-<+",
};

[[nodiscard]] float card_pan_for_index(size_t idx, size_t total) noexcept {
    if (total <= 1u) return 0.0f;
    const float u = static_cast<float>(idx) / static_cast<float>(total - 1u);
    return (u - 0.5f) * 0.65f;
}

}  // namespace

void ShellSettings::from_profile(const core::ShellProfileConfig& p) noexcept {
    default_render_mode = p.default_render_mode;
    default_fullscreen_4x = p.default_fullscreen_4x;
    default_right_stick_mode = p.default_right_stick_mode;
    default_rumble_strength = p.default_rumble_strength;
    default_audio_filter = p.default_audio_filter;
    default_display_shader = p.default_display_shader;
    default_perf_hud_mode = p.default_perf_hud_mode;
    theme_preset = p.theme_preset;
    frosted_glass = p.frosted_glass != 0u;
    show_waves = p.show_waves != 0u;
    sfx_enabled = p.sfx_enabled != 0u;
    hover_music_enabled = p.hover_music_enabled != 0u;
    ui_haptics_enabled = p.ui_haptics_enabled != 0u;
    fast_boot = p.fast_boot != 0u;
    std::snprintf(player_nickname, sizeof(player_nickname), "%s", p.player_nickname[0] ? p.player_nickname : "PLAYER_PS5");
}

void ShellSettings::to_profile(core::ShellProfileConfig& out) const noexcept {
    out = core::ShellProfileConfig{};
    out.default_render_mode = default_render_mode;
    out.default_fullscreen_4x = default_fullscreen_4x;
    out.default_right_stick_mode = default_right_stick_mode;
    out.default_rumble_strength = default_rumble_strength;
    out.default_audio_filter = default_audio_filter;
    out.default_display_shader = default_display_shader;
    out.default_perf_hud_mode = default_perf_hud_mode;
    out.theme_preset = theme_preset;
    out.frosted_glass = frosted_glass ? 1u : 0u;
    out.show_waves = show_waves ? 1u : 0u;
    out.sfx_enabled = sfx_enabled ? 1u : 0u;
    out.hover_music_enabled = hover_music_enabled ? 1u : 0u;
    out.ui_haptics_enabled = ui_haptics_enabled ? 1u : 0u;
    out.fast_boot = fast_boot ? 1u : 0u;
    std::snprintf(out.player_nickname, sizeof(out.player_nickname), "%s", player_nickname[0] ? player_nickname : "PLAYER_PS5");
}

void UiShell::init(const ShellSettings& settings, bool play_boot_splash) noexcept {
    settings_ = settings;
    hub_ = ConsoleHub::Games;
    filter_ = LibraryFilter::All;
    filtered_count_ = 0u;
    filtered_cursor_ = 0u;
    games_row_ = 0u;
    hero_btn_ = 0u;
    game_hub_open_ = false;
    game_hub_card_ = 0u;
    game_hub_row_ = 0u;
    grid_view_open_ = false;
    game_drawer_open_ = false;
    game_drawer_row_ = 0u;
    sys_category_ = 0u;
    sys_item_ = 0u;
    sys_focus_right_ = false;
    saves_focus_col_ = 0u;
    saves_right_tab_ = 0u;
    selected_shot_ = 0u;
    lightbox_open_ = false;
    mp_mode_ = 0u;
    mp_focus_ = 0u;
    osk_open_ = false;
    time_sec_ = 0.0f;
    boot_frames_ = play_boot_splash ? (settings_.fast_boot ? 20u : 46u) : 0u;
    hover_frames_ = 0u;
    snd0_requested_for_sel_ = false;
    pic_fade_ = 1.0f;
    pic0_curr_ = nullptr;
    pic0_curr_w_ = 0u;
    pic0_curr_h_ = 0u;
    carousel_scroll_.snap(0.0f);
    focus_scale_.snap(1.0f);
    drawer_slide_.snap(0.0f);
    game_hub_scroll_.snap(0.0f);
    grid_blend_.snap(0.0f);
    hub_slide_offset_.snap(0.0f);
    sync_tab_indicator(true);
    accent1_.snap(theme::kAccentAmber);
    accent2_.snap(theme::kAccentCyan);
    update_adaptive_accent_target();
    accent1_.snap(accent1_.to_rgba());
    toast_active_ = false;
    toast_frames_left_ = 0u;
    toast_slide_.snap(0.0f);
    prev_buttons_ = 0u;
    stick_dir_prev_ = 0u;
    repeat_timer_ = 0u;
    held_nav_mask_ = 0u;
    apply_hub_lightbar();
}

void UiShell::set_active_hub(ConsoleHub h) noexcept {
    if (hub_ == h) return;
    hub_ = h;
    sync_tab_indicator(true);
    update_adaptive_accent_target();
    apply_hub_lightbar();
}

void UiShell::sync_tab_indicator(bool snap) noexcept {
    const uint32_t hi = std::min<uint32_t>(static_cast<uint32_t>(hub_), 3u);
    if (snap) {
        tab_indicator_x_.snap(static_cast<float>(kHubTabs[hi].x));
        tab_indicator_w_.snap(static_cast<float>(kHubTabs[hi].w));
    } else {
        tab_indicator_x_.target = static_cast<float>(kHubTabs[hi].x);
        tab_indicator_w_.target = static_cast<float>(kHubTabs[hi].w);
    }
}

void UiShell::persist_shell_settings() const noexcept {
    core::ShellProfileConfig prof{};
    settings_.to_profile(prof);
    (void)core::save_shell_profile(prof);
}

void UiShell::rebuild_filtered_list() noexcept {
    filtered_count_ = 0u;
    for (size_t i = 0u; i < game_count_; ++i) {
        const auto& g = games_[i];
        bool keep = true;
        switch (filter_) {
            case LibraryFilter::Favorites: keep = g.favorite; break;
            case LibraryFilter::Retail:    keep = !g.is_builtin; break;
            case LibraryFilter::Homebrew:  keep = g.is_builtin; break;
            case LibraryFilter::Recent:
            case LibraryFilter::All:
            default:                       keep = true; break;
        }
        if (keep && filtered_count_ < kMaxGames) {
            filtered_indices_[filtered_count_++] = i;
        }
    }
    if (filter_ == LibraryFilter::Recent && filtered_count_ > 1u) {
        // Stable insertion sort descending by last_played_seq then playtime_seconds
        for (size_t i = 1u; i < filtered_count_; ++i) {
            const size_t key_idx = filtered_indices_[i];
            const auto& kg = games_[key_idx];
            size_t j = i;
            while (j > 0u) {
                const auto& pg = games_[filtered_indices_[j - 1u]];
                const bool swap_needed = (kg.last_played_seq > pg.last_played_seq) ||
                                         (kg.last_played_seq == pg.last_played_seq &&
                                          kg.playtime_seconds > pg.playtime_seconds);
                if (!swap_needed) break;
                filtered_indices_[j] = filtered_indices_[j - 1u];
                --j;
            }
            filtered_indices_[j] = key_idx;
        }
    }
    // Re-anchor cursor onto selected_game_ if still present in filtered set.
    filtered_cursor_ = 0u;
    bool found = false;
    for (size_t i = 0u; i < filtered_count_; ++i) {
        if (filtered_indices_[i] == selected_game_) {
            filtered_cursor_ = i;
            found = true;
            break;
        }
    }
    if (!found && filtered_count_ > 0u) {
        selected_game_ = filtered_indices_[0];
        filtered_cursor_ = 0u;
    }
    carousel_scroll_.target = static_cast<float>(filtered_cursor_);
}

void UiShell::set_games(const ShellGameItem* items, size_t count) noexcept {
    game_count_ = std::min(count, kMaxGames);
    for (size_t i = 0u; i < game_count_; ++i) {
        games_[i] = items[i];
    }
    if (selected_game_ >= game_count_) {
        selected_game_ = 0u;
    }
    rebuild_filtered_list();
    carousel_scroll_.snap(static_cast<float>(filtered_cursor_));
    hover_frames_ = 0u;
    snd0_requested_for_sel_ = false;
    sync_selected_game_config();
    update_adaptive_accent_target();
}

void UiShell::set_saves(const ShellSaveItem* items, size_t count) noexcept {
    save_count_ = std::min(count, kMaxSaves);
    for (size_t i = 0u; i < save_count_; ++i) {
        saves_[i] = items[i];
    }
    if (selected_save_ >= save_count_) {
        selected_save_ = 0u;
    }
}

void UiShell::set_screenshots(const ShellScreenshotItem* items, size_t count) noexcept {
    screenshot_count_ = std::min(count, kMaxScreenshots);
    for (size_t i = 0u; i < screenshot_count_; ++i) {
        screenshots_[i] = items[i];
    }
    if (selected_shot_ >= screenshot_count_) {
        selected_shot_ = 0u;
    }
}

void UiShell::set_backdrop_art(const uint32_t* curr_rgba,
                               uint32_t curr_w,
                               uint32_t curr_h,
                               const uint32_t* prev_rgba,
                               uint32_t prev_w,
                               uint32_t prev_h,
                               const uint32_t* pic0_rgba,
                               uint32_t pic0_w,
                               uint32_t pic0_h) noexcept {
    pic_curr_ = curr_rgba;
    pic_curr_w_ = curr_w;
    pic_curr_h_ = curr_h;
    pic_prev_ = prev_rgba;
    pic_prev_w_ = prev_w;
    pic_prev_h_ = prev_h;
    pic0_curr_ = pic0_rgba;
    pic0_curr_w_ = pic0_w;
    pic0_curr_h_ = pic0_h;
    pic_fade_ = (prev_rgba != nullptr) ? 0.0f : 1.0f;
    update_adaptive_accent_target();
}

void UiShell::show_toast(const char* title, const char* subtitle, uint32_t accent_color) noexcept {
    std::snprintf(toast_title_, sizeof(toast_title_), "%s", title ? title : "");
    std::snprintf(toast_sub_, sizeof(toast_sub_), "%s", subtitle ? subtitle : "");
    toast_accent_ = accent_color;
    toast_active_ = true;
    toast_frames_left_ = 210u;  // 3.5 seconds @ 60 Hz
    toast_slide_.target = 1.0f;
}

void UiShell::sync_selected_game_config() noexcept {
    active_game_cfg_ = core::GameConfig{};
    active_game_cfg_.render_mode = settings_.default_render_mode;
    active_game_cfg_.fullscreen_zoom = settings_.default_fullscreen_4x;
    active_game_cfg_.right_stick_mode = settings_.default_right_stick_mode;
    active_game_cfg_.rumble_strength = settings_.default_rumble_strength;
    active_game_cfg_.audio_filter = settings_.default_audio_filter;
    active_game_cfg_.display_shader = settings_.default_display_shader;
    active_game_cfg_.perf_hud_mode = settings_.default_perf_hud_mode;

    if (selected_game_ < game_count_ && games_[selected_game_].disc_id[0] != '\0' &&
        !games_[selected_game_].is_builtin) {
        core::GameConfig loaded{};
        if (core::load_game_config(games_[selected_game_].disc_id, loaded)) {
            active_game_cfg_ = loaded;
            games_[selected_game_].has_cfg = true;
        }
    }
}

void UiShell::update_adaptive_accent_target() noexcept {
    const auto preset = static_cast<ThemePreset>(settings_.theme_preset < 4u ? settings_.theme_preset : 0u);
    uint32_t primary = theme::kAccentAmber;
    uint32_t secondary = theme::kAccentCyan;

    if (preset == ThemePreset::Rdna2Cyan) {
        primary = theme::kAccentCyan;
        secondary = rgba(154, 198, 255);
    } else if (preset == ThemePreset::OledStealth) {
        primary = rgba(232, 224, 210);
        secondary = rgba(132, 168, 210);
    } else if (preset == ThemePreset::AdaptiveArt && hub_ == ConsoleHub::Games) {
        // Hybrid Adaptive: gently blend extracted key-art accent with signature Obsidian Amber!
        uint32_t art_col = theme::kAccentAmber;
        if (pic_curr_ && pic_curr_w_ > 4u && pic_curr_h_ > 4u) {
            art_col = extract_art_accent(pic_curr_, pic_curr_w_, pic_curr_h_, theme::kAccentAmber);
        } else if (selected_game_ < game_count_ && games_[selected_game_].icon_rgba) {
            art_col = extract_art_accent(games_[selected_game_].icon_rgba,
                                         games_[selected_game_].icon_w,
                                         games_[selected_game_].icon_h,
                                         theme::kAccentAmber);
        }
        primary = lerp_rgba(theme::kAccentAmber, art_col, 178u);
        secondary = theme::kAccentCyan;
    }

    if (hub_ == ConsoleHub::Saves) {
        primary = theme::kAccentEmerald;
        secondary = theme::kAccentCyan;
    } else if (hub_ == ConsoleHub::Multiplayer) {
        primary = theme::kAccentViolet;
        secondary = theme::kAccentCyan;
    } else if (hub_ == ConsoleHub::System) {
        primary = theme::kAccentCyan;
        secondary = theme::kAccentAmber;
    }

    accent1_.set_target(primary);
    accent2_.set_target(secondary);
}

void UiShell::apply_hub_lightbar() const noexcept {
    const uint32_t c = accent1_.to_rgba();
    platform::set_pad_lightbar(static_cast<uint8_t>(c & 0xFFu),
                               static_cast<uint8_t>((c >> 8) & 0xFFu),
                               static_cast<uint8_t>((c >> 16) & 0xFFu));
}

uint32_t UiShell::active_accent1_rgb() const noexcept {
    return accent1_.to_rgba(0u);
}

uint32_t UiShell::active_accent2_rgb() const noexcept {
    return accent2_.to_rgba(0u);
}

float UiShell::cam_zoom() const noexcept {
    if (hub_ != ConsoleHub::Games || !pic_curr_) return 1.0f;
    // Gentle 1.00x -> 1.042x Ken Burns breathing zoom + slight zoom-in when opening Per-Game Hub
    const float breath = 0.5f + 0.5f * core::fmath::vfpu_sin_f(time_sec_ * 0.11f);
    return 1.0f + breath * 0.036f + game_hub_scroll_.value * 0.03f;
}

float UiShell::cam_pan_x() const noexcept {
    if (hub_ != ConsoleHub::Games || !pic_curr_ || filtered_count_ <= 1u) return 0.0f;
    const float norm = (carousel_scroll_.value / static_cast<float>(filtered_count_ - 1u)) - 0.5f;
    return norm * 0.022f;
}

ShellStepResult UiShell::update_60hz(const platform::PadState& pad, UiSoundscape* sfx) noexcept {
    ShellStepResult res{};
    time_sec_ += 1.0f / 60.0f;

    if (pic_fade_ < 1.0f) {
        pic_fade_ += 1.0f / 16.0f;
        if (pic_fade_ > 1.0f) pic_fade_ = 1.0f;
    }

    accent1_.step_60hz(0.11f);
    accent2_.step_60hz(0.11f);
    if ((static_cast<uint32_t>(time_sec_ * 60.0f) & 7u) == 0u) {
        apply_hub_lightbar();
    }

    (void)carousel_scroll_.step_60hz(20.0f);
    (void)focus_scale_.step_60hz(24.0f);
    drawer_slide_.target = game_drawer_open_ ? 1.0f : 0.0f;
    (void)drawer_slide_.step_60hz(22.0f);
    game_hub_scroll_.target = game_hub_open_ ? 1.0f : 0.0f;
    (void)game_hub_scroll_.step_60hz(18.0f);
    grid_blend_.target = grid_view_open_ ? 1.0f : 0.0f;
    (void)grid_blend_.step_60hz(22.0f);
    (void)hub_slide_offset_.step_60hz(22.0f);
    (void)tab_indicator_x_.step_60hz(24.0f);
    (void)tab_indicator_w_.step_60hz(24.0f);

    if (toast_active_) {
        if (toast_frames_left_ > 0u) {
            --toast_frames_left_;
        } else {
            toast_slide_.target = 0.0f;
            if (toast_slide_.value < 0.02f) {
                toast_active_ = false;
            }
        }
        (void)toast_slide_.step_60hz(22.0f);
    }

    if (sfx) {
        sfx->set_sfx_enabled(settings_.sfx_enabled);
        sfx->set_music_enabled(settings_.hover_music_enabled);
        sfx->set_haptics_enabled(settings_.ui_haptics_enabled);
        sfx->set_music_ducked(game_drawer_open_ || game_hub_open_ || osk_open_ || hub_ != ConsoleHub::Games);
    }

    // Boot splash countdown
    if (boot_frames_ > 0u) {
        if (boot_frames_ == (settings_.fast_boot ? 19u : 45u) && sfx) {
            sfx->play(UiSound::Boot);
        }
        --boot_frames_;
        prev_buttons_ = pad.buttons;
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Combine D-Pad + Left Stick into unified directional navigation with smooth held-repeat.
    uint8_t stick_dir = 0u;
    if (pad.lx < 64u) stick_dir |= 1u;
    if (pad.lx > 192u) stick_dir |= 2u;
    if (pad.ly < 64u) stick_dir |= 4u;
    if (pad.ly > 192u) stick_dir |= 8u;

    uint32_t newly_pressed = pad.buttons & ~prev_buttons_;
    if ((stick_dir & 1u) && !(stick_dir_prev_ & 1u)) newly_pressed |= platform::kPadLeft;
    if ((stick_dir & 2u) && !(stick_dir_prev_ & 2u)) newly_pressed |= platform::kPadRight;
    if ((stick_dir & 4u) && !(stick_dir_prev_ & 4u)) newly_pressed |= platform::kPadUp;
    if ((stick_dir & 8u) && !(stick_dir_prev_ & 8u)) newly_pressed |= platform::kPadDown;

    const uint32_t cur_nav = (pad.buttons & (platform::kPadLeft | platform::kPadRight | platform::kPadUp | platform::kPadDown)) |
                             ((stick_dir & 1u) ? platform::kPadLeft : 0u) |
                             ((stick_dir & 2u) ? platform::kPadRight : 0u) |
                             ((stick_dir & 4u) ? platform::kPadUp : 0u) |
                             ((stick_dir & 8u) ? platform::kPadDown : 0u);
    if (cur_nav != 0u && cur_nav == held_nav_mask_) {
        ++repeat_timer_;
        if (repeat_timer_ >= 16u && ((repeat_timer_ - 16u) % 6u) == 0u) {
            newly_pressed |= cur_nav;
        }
    } else {
        held_nav_mask_ = cur_nav;
        repeat_timer_ = 0u;
    }

    prev_buttons_ = pad.buttons;
    stick_dir_prev_ = stick_dir;

    const bool p_left  = (newly_pressed & platform::kPadLeft) != 0u;
    const bool p_right = (newly_pressed & platform::kPadRight) != 0u;
    const bool p_up    = (newly_pressed & platform::kPadUp) != 0u;
    const bool p_down  = (newly_pressed & platform::kPadDown) != 0u;
    const bool p_cross = (newly_pressed & platform::kPadCross) != 0u;
    const bool p_circ  = (newly_pressed & platform::kPadCircle) != 0u;
    const bool p_sq    = (newly_pressed & platform::kPadSquare) != 0u;
    const bool p_tri   = (newly_pressed & platform::kPadTriangle) != 0u;
    const bool p_l1    = (newly_pressed & platform::kPadL1) != 0u;
    const bool p_r1    = (newly_pressed & platform::kPadR1) != 0u;
    const bool p_l2    = (newly_pressed & platform::kPadL2) != 0u;
    const bool p_r2    = (newly_pressed & platform::kPadR2) != 0u;
    const bool p_r3    = (newly_pressed & platform::kPadR3) != 0u;
    const bool p_opt   = (newly_pressed & platform::kPadOptions) != 0u;

    auto play_sfx = [&](UiSound s, float pan = 0.0f) {
        if (sfx) sfx->play(s, pan);
    };

    auto commit_game_cfg = [&](const char* changed_label) {
        if (selected_game_ < game_count_ && games_[selected_game_].disc_id[0] != '\0' &&
            !games_[selected_game_].is_builtin) {
            if (core::save_game_config(games_[selected_game_].disc_id, active_game_cfg_)) {
                games_[selected_game_].has_cfg = true;
            }
        }
        if (changed_label) {
            show_toast("Game Profile Saved", changed_label, accent1_.to_rgba());
        }
    };

    auto adjust_game_cfg_row = [&](uint8_t row, int dir) {
        switch (row) {
            case 0u: active_game_cfg_.render_mode = static_cast<uint8_t>((active_game_cfg_.render_mode + dir + 4) % 4); break;
            case 1u: active_game_cfg_.display_shader = static_cast<uint8_t>((active_game_cfg_.display_shader + dir + 4) % 4); break;
            case 2u: active_game_cfg_.fullscreen_zoom ^= 1u; break;
            case 3u: active_game_cfg_.perf_hud_mode = static_cast<uint8_t>((active_game_cfg_.perf_hud_mode + dir + 3) % 3); break;
            case 4u: active_game_cfg_.right_stick_mode = static_cast<uint8_t>((active_game_cfg_.right_stick_mode + dir + 4) % 4); break;
            case 5u: active_game_cfg_.rumble_strength = step_rumble(active_game_cfg_.rumble_strength, dir); break;
            case 6u: active_game_cfg_.audio_filter = static_cast<uint8_t>((active_game_cfg_.audio_filter + dir + 3) % 3); break;
            default: break;
        }
        commit_game_cfg(nullptr);
    };

    // Modal 1: On-Screen Keyboard (Nickname Editor)
    if (osk_open_) {
        if (p_circ) {
            osk_open_ = false;
            play_sfx(UiSound::OverlayClose);
        } else if (p_left) {
            osk_col_ = (osk_col_ == 0u) ? 9u : static_cast<uint8_t>(osk_col_ - 1u);
            play_sfx(UiSound::Move, (static_cast<float>(osk_col_) / 9.0f - 0.5f) * 0.5f);
        } else if (p_right) {
            osk_col_ = static_cast<uint8_t>((osk_col_ + 1u) % 10u);
            play_sfx(UiSound::Move, (static_cast<float>(osk_col_) / 9.0f - 0.5f) * 0.5f);
        } else if (p_up) {
            osk_row_ = (osk_row_ == 0u) ? 3u : static_cast<uint8_t>(osk_row_ - 1u);
            play_sfx(UiSound::Move);
        } else if (p_down) {
            osk_row_ = static_cast<uint8_t>((osk_row_ + 1u) % 4u);
            play_sfx(UiSound::Move);
        } else if (p_sq) {
            const size_t len = std::strlen(osk_buf_);
            if (len > 0u) {
                osk_buf_[len - 1u] = '\0';
                play_sfx(UiSound::Back);
            } else {
                play_sfx(UiSound::Bump);
            }
        } else if (p_tri) {
            osk_upper_ = !osk_upper_;
            play_sfx(UiSound::Move);
        } else if (p_cross || p_opt) {
            const char ch = (osk_upper_ ? kOskRowsUpper : kOskRowsLower)[osk_row_][osk_col_];
            if (p_opt || ch == '+') {
                if (osk_buf_[0] != '\0') {
                    std::snprintf(settings_.player_nickname, sizeof(settings_.player_nickname), "%s", osk_buf_);
                    persist_shell_settings();
                    res.settings_changed = true;
                    show_toast("Profile Updated", settings_.player_nickname, theme::kAccentEmerald);
                }
                osk_open_ = false;
                play_sfx(UiSound::Confirm);
            } else if (ch == '<') {
                const size_t len = std::strlen(osk_buf_);
                if (len > 0u) osk_buf_[len - 1u] = '\0';
                play_sfx(UiSound::Back);
            } else {
                const size_t len = std::strlen(osk_buf_);
                if (len + 1u < sizeof(osk_buf_) && len < 18u) {
                    osk_buf_[len] = ch;
                    osk_buf_[len + 1u] = '\0';
                    play_sfx(UiSound::Confirm);
                } else {
                    play_sfx(UiSound::Bump);
                }
            }
        }
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Modal 2: Fullscreen Screenshot Lightbox
    if (lightbox_open_) {
        if (p_circ || p_cross) {
            lightbox_open_ = false;
            play_sfx(UiSound::OverlayClose);
        } else if ((p_left || p_l1) && screenshot_count_ > 1u) {
            selected_shot_ = (selected_shot_ == 0u) ? (screenshot_count_ - 1u) : (selected_shot_ - 1u);
            play_sfx(UiSound::Move, -0.3f);
        } else if ((p_right || p_r1) && screenshot_count_ > 1u) {
            selected_shot_ = (selected_shot_ + 1u) % screenshot_count_;
            play_sfx(UiSound::Move, 0.3f);
        } else if (p_tri && selected_shot_ < screenshot_count_) {
            res.action = ShellActionKind::DeleteScreenshot;
            res.screenshot_index = selected_shot_;
            lightbox_open_ = false;
            play_sfx(UiSound::Back);
        }
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Modal 3: Per-Game Settings Drawer (takes focus over Games Hub)
    if (game_drawer_open_) {
        if (p_circ || p_opt) {
            game_drawer_open_ = false;
            play_sfx(UiSound::OverlayClose);
        } else if (p_up) {
            game_drawer_row_ = (game_drawer_row_ == 0u) ? 6u : static_cast<uint8_t>(game_drawer_row_ - 1u);
            play_sfx(UiSound::Move);
        } else if (p_down) {
            game_drawer_row_ = static_cast<uint8_t>((game_drawer_row_ + 1u) % 7u);
            play_sfx(UiSound::Move);
        } else if (p_left || p_right || p_cross) {
            adjust_game_cfg_row(game_drawer_row_, p_left ? -1 : 1);
            play_sfx(UiSound::Confirm);
        }
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Global Hub Switcher (L1 / R1) with smooth horizontal spring slide
    if ((p_l1 || p_r1) && !game_hub_open_) {
        const uint8_t cur = static_cast<uint8_t>(hub_);
        const uint8_t next = p_l1 ? static_cast<uint8_t>((cur + 3u) % 4u) : static_cast<uint8_t>((cur + 1u) % 4u);
        hub_ = static_cast<ConsoleHub>(next);
        hub_slide_offset_.snap(p_r1 ? 96.0f : -96.0f);
        hub_slide_offset_.target = 0.0f;
        sync_tab_indicator(false);
        update_adaptive_accent_target();
        play_sfx(p_l1 ? UiSound::TabLeft : UiSound::TabRight);
        apply_hub_lightbar();
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Hub-specific navigation
    if (hub_ == ConsoleHub::Games) {
        // Hover music trigger (after 24 frames = 0.4s settling on a game)
        if (selected_game_ < game_count_ && !snd0_requested_for_sel_) {
            ++hover_frames_;
            if (hover_frames_ >= 24u) {
                snd0_requested_for_sel_ = true;
                res.need_snd0_load = true;
                res.game_index = selected_game_;
            }
        }

        auto select_filtered_cursor = [&](size_t new_cur) {
            if (filtered_count_ == 0u) return;
            filtered_cursor_ = new_cur % filtered_count_;
            selected_game_ = filtered_indices_[filtered_cursor_];
            carousel_scroll_.target = static_cast<float>(filtered_cursor_);
            focus_scale_.snap(0.92f);
            focus_scale_.target = 1.0f;
            hover_frames_ = 0u;
            snd0_requested_for_sel_ = false;
            sync_selected_game_config();
            res.need_pic1_refresh = true;
            res.game_index = selected_game_;
        };

        // Layer 1: Dedicated Per-Game Hub (Down-scroll view)
        if (game_hub_open_) {
            if (p_circ) {
                game_hub_open_ = false;
                play_sfx(UiSound::OverlayClose);
            } else if (p_opt) {
                game_drawer_open_ = true;
                game_drawer_row_ = 0u;
                play_sfx(UiSound::OverlayOpen);
            } else if (p_left && game_hub_card_ != 1u) {
                if (game_hub_card_ > 0u) {
                    --game_hub_card_;
                    game_hub_row_ = 0u;
                    play_sfx(UiSound::Move, -0.35f);
                } else {
                    play_sfx(UiSound::Bump, -0.4f);
                }
            } else if (p_right && game_hub_card_ != 1u) {
                if (game_hub_card_ < 2u) {
                    ++game_hub_card_;
                    game_hub_row_ = 0u;
                    play_sfx(UiSound::Move, 0.35f);
                } else {
                    play_sfx(UiSound::Bump, 0.4f);
                }
            } else if (game_hub_card_ == 0u) {
                // Card 0: Overview & Quick Actions (0=Play, 1=Settings, 2=Favorite)
                if (p_up) {
                    if (game_hub_row_ == 0u) {
                        game_hub_open_ = false;
                        play_sfx(UiSound::OverlayClose);
                    } else {
                        --game_hub_row_;
                        play_sfx(UiSound::Move);
                    }
                } else if (p_down) {
                    if (game_hub_row_ < 2u) {
                        ++game_hub_row_;
                        play_sfx(UiSound::Move);
                    } else {
                        play_sfx(UiSound::Bump);
                    }
                } else if (p_cross && selected_game_ < game_count_) {
                    if (game_hub_row_ == 0u) {
                        res.action = ShellActionKind::LaunchGame;
                        res.game_index = selected_game_;
                        play_sfx(UiSound::Confirm);
                    } else if (game_hub_row_ == 1u) {
                        game_drawer_open_ = true;
                        game_drawer_row_ = 0u;
                        play_sfx(UiSound::OverlayOpen);
                    } else {
                        games_[selected_game_].favorite = !games_[selected_game_].favorite;
                        res.favorite_toggled = true;
                        res.game_index = selected_game_;
                        play_sfx(UiSound::Favorite);
                        show_toast(games_[selected_game_].favorite ? "Added to Favorites" : "Removed from Favorites",
                                   games_[selected_game_].title,
                                   theme::kAccentAmber);
                    }
                }
            } else if (game_hub_card_ == 1u) {
                // Card 1: Enhancements & Shaders (7 live rows; L2/R2 or L/R adjust, Up at 0 returns or switches)
                if (p_up) {
                    if (game_hub_row_ == 0u) {
                        game_hub_open_ = false;
                        play_sfx(UiSound::OverlayClose);
                    } else {
                        --game_hub_row_;
                        play_sfx(UiSound::Move);
                    }
                } else if (p_down) {
                    if (game_hub_row_ < 6u) {
                        ++game_hub_row_;
                        play_sfx(UiSound::Move);
                    } else {
                        play_sfx(UiSound::Bump);
                    }
                } else if (p_l2) {
                    game_hub_card_ = 0u;
                    game_hub_row_ = 0u;
                    play_sfx(UiSound::Move, -0.35f);
                } else if (p_r2) {
                    game_hub_card_ = 2u;
                    game_hub_row_ = 0u;
                    play_sfx(UiSound::Move, 0.35f);
                } else if (p_left || p_right || p_cross) {
                    adjust_game_cfg_row(game_hub_row_, p_left ? -1 : 1);
                    play_sfx(UiSound::Confirm);
                }
            } else {
                // Card 2: Saves & Captures
                if (p_up) {
                    game_hub_open_ = false;
                    play_sfx(UiSound::OverlayClose);
                } else if (p_cross) {
                    // Jump straight to Saves & Media hub
                    game_hub_open_ = false;
                    hub_ = ConsoleHub::Saves;
                    sync_tab_indicator(false);
                    update_adaptive_accent_target();
                    play_sfx(UiSound::TabRight);
                }
            }
            if (sfx) sfx->tick_60hz();
            return res;
        }

        // Filter Cycle (L2 / R2)
        if (p_l2 || p_r2) {
            const uint8_t cur_f = static_cast<uint8_t>(filter_);
            const uint8_t nf = p_l2 ? static_cast<uint8_t>((cur_f + 4u) % 5u) : static_cast<uint8_t>((cur_f + 1u) % 5u);
            filter_ = static_cast<LibraryFilter>(nf);
            rebuild_filtered_list();
            if (filtered_count_ > 0u) {
                select_filtered_cursor(filtered_cursor_);
            }
            play_sfx(UiSound::Move, p_l2 ? -0.3f : 0.3f);
            show_toast("Library Filter", filter_name(filter_), accent1_.to_rgba());
        } else if (p_r3) {
            grid_view_open_ = !grid_view_open_;
            games_row_ = 0u;
            play_sfx(grid_view_open_ ? UiSound::OverlayOpen : UiSound::OverlayClose);
        } else if (p_opt && selected_game_ < game_count_) {
            game_drawer_open_ = true;
            game_drawer_row_ = 0u;
            play_sfx(UiSound::OverlayOpen);
        } else if (p_tri) {
            res.action = ShellActionKind::RescanLibrary;
            play_sfx(UiSound::Confirm);
            show_toast("Library Rescanning", "Scanning USB & /data/homebrew/PPSA99201", accent2_.to_rgba());
        } else if (p_sq && selected_game_ < game_count_) {
            games_[selected_game_].favorite = !games_[selected_game_].favorite;
            res.favorite_toggled = true;
            res.game_index = selected_game_;
            if (filter_ == LibraryFilter::Favorites) {
                rebuild_filtered_list();
            }
            play_sfx(UiSound::Favorite);
            show_toast(games_[selected_game_].favorite ? "Added to Favorites" : "Removed from Favorites",
                       games_[selected_game_].title,
                       theme::kAccentAmber);
        } else if (grid_view_open_) {
            // 4-column Glass Grid View navigation
            if (p_circ) {
                grid_view_open_ = false;
                play_sfx(UiSound::OverlayClose);
            } else if (filtered_count_ > 0u) {
                constexpr size_t kCols = 4u;
                if (p_left) {
                    if (filtered_cursor_ > 0u) {
                        select_filtered_cursor(filtered_cursor_ - 1u);
                        play_sfx(UiSound::Move, card_pan_for_index(filtered_cursor_, filtered_count_));
                    } else {
                        play_sfx(UiSound::Bump, -0.45f);
                    }
                } else if (p_right) {
                    if (filtered_cursor_ + 1u < filtered_count_) {
                        select_filtered_cursor(filtered_cursor_ + 1u);
                        play_sfx(UiSound::Move, card_pan_for_index(filtered_cursor_, filtered_count_));
                    } else {
                        play_sfx(UiSound::Bump, 0.45f);
                    }
                } else if (p_up) {
                    if (filtered_cursor_ >= kCols) {
                        select_filtered_cursor(filtered_cursor_ - kCols);
                        play_sfx(UiSound::Move);
                    } else {
                        play_sfx(UiSound::Bump);
                    }
                } else if (p_down) {
                    if (filtered_cursor_ + kCols < filtered_count_) {
                        select_filtered_cursor(filtered_cursor_ + kCols);
                        play_sfx(UiSound::Move);
                    } else {
                        play_sfx(UiSound::Bump);
                    }
                } else if (p_cross) {
                    res.action = ShellActionKind::LaunchGame;
                    res.game_index = selected_game_;
                    play_sfx(UiSound::Confirm);
                }
            }
        } else if (games_row_ == 0u) {
            // Layer 0: Floating Bottom Dock Carousel
            if (p_left && filtered_count_ > 1u) {
                select_filtered_cursor((filtered_cursor_ == 0u) ? (filtered_count_ - 1u) : (filtered_cursor_ - 1u));
                play_sfx(UiSound::Move, card_pan_for_index(filtered_cursor_, filtered_count_));
            } else if (p_right && filtered_count_ > 1u) {
                select_filtered_cursor((filtered_cursor_ + 1u) % filtered_count_);
                play_sfx(UiSound::Move, card_pan_for_index(filtered_cursor_, filtered_count_));
            } else if ((p_left || p_right) && filtered_count_ <= 1u) {
                play_sfx(UiSound::Bump);
            } else if (p_up && filtered_count_ > 0u) {
                games_row_ = 1u;
                hero_btn_ = 0u;
                play_sfx(UiSound::Move);
            } else if (p_down && filtered_count_ > 0u) {
                // Smooth PS5-style Down scroll into Dedicated Per-Game Hub!
                game_hub_open_ = true;
                game_hub_card_ = 0u;
                game_hub_row_ = 0u;
                play_sfx(UiSound::OverlayOpen);
            } else if (p_cross && filtered_count_ > 0u) {
                res.action = ShellActionKind::LaunchGame;
                res.game_index = selected_game_;
                play_sfx(UiSound::Confirm);
            }
        } else {
            // Layer 0: Hero Action Bar (0=Play, 1=Game Hub, 2=Settings, 3=Favorite, 4=Grid)
            if (p_down || p_circ) {
                games_row_ = 0u;
                play_sfx(UiSound::Back);
            } else if (p_left) {
                hero_btn_ = (hero_btn_ == 0u) ? 4u : static_cast<uint8_t>(hero_btn_ - 1u);
                play_sfx(UiSound::Move, (static_cast<float>(hero_btn_) / 4.0f - 0.5f) * 0.4f);
            } else if (p_right) {
                hero_btn_ = static_cast<uint8_t>((hero_btn_ + 1u) % 5u);
                play_sfx(UiSound::Move, (static_cast<float>(hero_btn_) / 4.0f - 0.5f) * 0.4f);
            } else if (p_cross && filtered_count_ > 0u) {
                if (hero_btn_ == 0u) {
                    res.action = ShellActionKind::LaunchGame;
                    res.game_index = selected_game_;
                    play_sfx(UiSound::Confirm);
                } else if (hero_btn_ == 1u) {
                    game_hub_open_ = true;
                    game_hub_card_ = 0u;
                    game_hub_row_ = 0u;
                    games_row_ = 0u;
                    play_sfx(UiSound::OverlayOpen);
                } else if (hero_btn_ == 2u) {
                    game_drawer_open_ = true;
                    game_drawer_row_ = 0u;
                    play_sfx(UiSound::OverlayOpen);
                } else if (hero_btn_ == 3u) {
                    games_[selected_game_].favorite = !games_[selected_game_].favorite;
                    res.favorite_toggled = true;
                    res.game_index = selected_game_;
                    play_sfx(UiSound::Favorite);
                    show_toast(games_[selected_game_].favorite ? "Added to Favorites" : "Removed from Favorites",
                               games_[selected_game_].title,
                               theme::kAccentAmber);
                } else {
                    grid_view_open_ = true;
                    games_row_ = 0u;
                    play_sfx(UiSound::OverlayOpen);
                }
            }
        }
    } else if (hub_ == ConsoleHub::Saves) {
        if (p_l2 || p_r2) {
            saves_right_tab_ ^= 1u;
            saves_focus_col_ = 1u;
            play_sfx(UiSound::Move);
        } else if (p_left && saves_focus_col_ == 1u) {
            if (saves_right_tab_ == 1u && selected_shot_ > 0u) {
                --selected_shot_;
                play_sfx(UiSound::Move, -0.25f);
            } else {
                saves_focus_col_ = 0u;
                play_sfx(UiSound::Move, -0.35f);
            }
        } else if (p_right && saves_focus_col_ == 0u) {
            saves_focus_col_ = 1u;
            play_sfx(UiSound::Move, 0.35f);
        } else if (p_right && saves_focus_col_ == 1u && saves_right_tab_ == 1u &&
                   selected_shot_ + 1u < screenshot_count_) {
            ++selected_shot_;
            play_sfx(UiSound::Move, 0.25f);
        } else if (p_up) {
            if (saves_focus_col_ == 0u && save_count_ > 1u) {
                selected_save_ = (selected_save_ == 0u) ? (save_count_ - 1u) : (selected_save_ - 1u);
                play_sfx(UiSound::Move);
            } else if (saves_focus_col_ == 1u && saves_right_tab_ == 0u) {
                selected_save_ = (selected_save_ ^ 1u);
                play_sfx(UiSound::Move);
            } else if (saves_focus_col_ == 1u && saves_right_tab_ == 1u && selected_shot_ >= 3u) {
                selected_shot_ -= 3u;
                play_sfx(UiSound::Move);
            }
        } else if (p_down) {
            if (saves_focus_col_ == 0u && save_count_ > 1u) {
                selected_save_ = (selected_save_ + 1u) % save_count_;
                play_sfx(UiSound::Move);
            } else if (saves_focus_col_ == 1u && saves_right_tab_ == 0u) {
                selected_save_ = (selected_save_ ^ 1u);
                play_sfx(UiSound::Move);
            } else if (saves_focus_col_ == 1u && saves_right_tab_ == 1u && selected_shot_ + 3u < screenshot_count_) {
                selected_shot_ += 3u;
                play_sfx(UiSound::Move);
            }
        } else if (p_sq) {
            res.action = ShellActionKind::ExportBackup;
            play_sfx(UiSound::Confirm);
        } else if (p_tri) {
            res.action = ShellActionKind::ImportBackup;
            play_sfx(UiSound::Confirm);
        } else if (p_cross && saves_focus_col_ == 1u) {
            if (saves_right_tab_ == 0u) {
                res.action = ((selected_save_ & 1u) == 0u) ? ShellActionKind::ExportBackup : ShellActionKind::ImportBackup;
                play_sfx(UiSound::Confirm);
            } else if (selected_shot_ < screenshot_count_) {
                lightbox_open_ = true;
                play_sfx(UiSound::OverlayOpen);
            }
        }
    } else if (hub_ == ConsoleHub::Multiplayer) {
        if (p_up || p_down) {
            mp_focus_ ^= 1u;
            play_sfx(UiSound::Move);
        } else if ((p_left || p_right) && mp_focus_ == 0u) {
            mp_mode_ ^= 1u;
            play_sfx(UiSound::Move, mp_mode_ == 0u ? -0.25f : 0.25f);
        } else if (p_sq || (p_cross && mp_focus_ == 1u)) {
            std::snprintf(osk_buf_, sizeof(osk_buf_), "%s", settings_.player_nickname);
            osk_row_ = 1u;
            osk_col_ = 0u;
            osk_upper_ = true;
            osk_open_ = true;
            play_sfx(UiSound::OverlayOpen);
        } else if (p_cross) {
            play_sfx(UiSound::Toast);
            show_toast("Ad-Hoc Engine Status",
                       mp_mode_ == 0u ? "Local LAN UDP Discovery unlocks in NET-2"
                                      : "PRO Ad-Hoc Relay (PPSSPP interop) unlocks in NET-2",
                       theme::kAccentViolet);
        }
    } else if (hub_ == ConsoleHub::System) {
        auto item_count_for_cat = [](uint8_t cat) noexcept -> uint8_t {
            switch (cat) {
                case 0u: return 4u;  // Appearance & Theme
                case 1u: return 4u;  // Display & Shaders
                case 2u: return 3u;  // Audio & Soundscape
                case 3u: return 3u;  // DualSense Pro & Tester
                case 4u: return 3u;  // Storage & Backup
                default: return 0u;  // System & Diagnostics (read-only telemetry)
            }
        };

        if (!sys_focus_right_) {
            if (p_up) {
                sys_category_ = (sys_category_ == 0u) ? 5u : static_cast<uint8_t>(sys_category_ - 1u);
                sys_item_ = 0u;
                play_sfx(UiSound::Move);
            } else if (p_down) {
                sys_category_ = static_cast<uint8_t>((sys_category_ + 1u) % 6u);
                sys_item_ = 0u;
                play_sfx(UiSound::Move);
            } else if ((p_right || p_cross) && item_count_for_cat(sys_category_) > 0u) {
                sys_focus_right_ = true;
                sys_item_ = 0u;
                play_sfx(UiSound::Confirm);
            }
        } else {
            const uint8_t n_items = item_count_for_cat(sys_category_);
            if (p_circ) {
                sys_focus_right_ = false;
                play_sfx(UiSound::Back);
            } else if (p_up && n_items > 0u) {
                sys_item_ = (sys_item_ == 0u) ? static_cast<uint8_t>(n_items - 1u) : static_cast<uint8_t>(sys_item_ - 1u);
                play_sfx(UiSound::Move);
            } else if (p_down && n_items > 0u) {
                sys_item_ = static_cast<uint8_t>((sys_item_ + 1u) % n_items);
                play_sfx(UiSound::Move);
            } else if (p_left || p_right || p_cross) {
                const int dir = p_left ? -1 : 1;
                bool changed = true;
                if (sys_category_ == 0u) {
                    if (sys_item_ == 0u) {
                        settings_.theme_preset = static_cast<uint8_t>((settings_.theme_preset + dir + 4) % 4);
                        update_adaptive_accent_target();
                    } else if (sys_item_ == 1u) {
                        settings_.frosted_glass = !settings_.frosted_glass;
                    } else if (sys_item_ == 2u) {
                        settings_.show_waves = !settings_.show_waves;
                    } else {
                        settings_.fast_boot = !settings_.fast_boot;
                    }
                } else if (sys_category_ == 1u) {
                    if (sys_item_ == 0u) settings_.default_render_mode = static_cast<uint8_t>((settings_.default_render_mode + dir + 4) % 4);
                    else if (sys_item_ == 1u) settings_.default_display_shader = static_cast<uint8_t>((settings_.default_display_shader + dir + 4) % 4);
                    else if (sys_item_ == 2u) settings_.default_fullscreen_4x ^= 1u;
                    else settings_.default_perf_hud_mode = static_cast<uint8_t>((settings_.default_perf_hud_mode + dir + 3) % 3);
                } else if (sys_category_ == 2u) {
                    if (sys_item_ == 0u) settings_.default_audio_filter = static_cast<uint8_t>((settings_.default_audio_filter + dir + 3) % 3);
                    else if (sys_item_ == 1u) settings_.sfx_enabled = !settings_.sfx_enabled;
                    else settings_.hover_music_enabled = !settings_.hover_music_enabled;
                } else if (sys_category_ == 3u) {
                    if (sys_item_ == 0u) settings_.default_right_stick_mode = static_cast<uint8_t>((settings_.default_right_stick_mode + dir + 4) % 4);
                    else if (sys_item_ == 1u) {
                        settings_.default_rumble_strength = step_rumble(settings_.default_rumble_strength, dir);
                        if (settings_.default_rumble_strength > 0u) {
                            platform::set_pad_vibration(static_cast<uint8_t>((settings_.default_rumble_strength * 140u) / 100u), 0u);
                        }
                    } else settings_.ui_haptics_enabled = !settings_.ui_haptics_enabled;
                } else if (sys_category_ == 4u) {
                    changed = false;
                    if (p_cross) {
                        if (sys_item_ == 0u) res.action = ShellActionKind::ExportBackup;
                        else if (sys_item_ == 1u) res.action = ShellActionKind::ImportBackup;
                        else res.action = ShellActionKind::RescanLibrary;
                    }
                }
                if (changed) {
                    persist_shell_settings();
                    sync_selected_game_config();
                    res.settings_changed = true;
                }
                play_sfx(UiSound::Confirm);
            }
        }
    }

    if (sfx) {
        sfx->tick_60hz();
    }
    return res;
}

void UiShell::draw_top_bar(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const uint32_t acc1 = accent1_.to_rgba();
    const uint32_t acc2 = accent2_.to_rgba();

    // 1. Sculpted Frosted-Glass Brand Crest Pill (top-left)
    canvas.draw_drop_shadow(72, 34, 178, 48, 24, 10, 96u);
    canvas.fill_frosted_glass(72, 34, 178, 48, 24, rgba(12, 14, 22, 186), 62u);
    canvas.stroke_rounded_rect(72, 34, 178, 48, 24, 1, with_alpha(acc1, 128u));
    canvas.fill_circle(96.0f, 55.0f, 5.5f, acc1);
    canvas.fill_circle(105.0f, 62.0f, 3.8f, acc2);
    font.draw_text(canvas, 122, 47, "P5PSP", FontSize::BodyBold, theme::kTextPrimary);

    // 2. Centered Floating Frosted-Glass Hub Switcher with Spring-Gliding Active Pill!
    canvas.draw_drop_shadow(kSwitcherX, 32, kSwitcherW, 52, 26, 14, 118u);
    canvas.fill_frosted_glass(kSwitcherX, 32, kSwitcherW, 52, 26, rgba(10, 12, 20, 192), 68u);
    canvas.stroke_rounded_rect(kSwitcherX, 32, kSwitcherW, 52, 26, 1, rgba(255, 255, 255, 42));

    // Spring-gliding luminous pill behind the active hub
    const int32_t pill_x = static_cast<int32_t>(tab_indicator_x_.value + 0.5f);
    const int32_t pill_w = static_cast<int32_t>(tab_indicator_w_.value + 0.5f);
    const uint32_t active_pill_col = (hub_ == ConsoleHub::System) ? theme::kAccentCyan
                                   : (hub_ == ConsoleHub::Saves) ? theme::kAccentEmerald
                                   : (hub_ == ConsoleHub::Multiplayer) ? theme::kAccentViolet
                                   : acc1;
    canvas.fill_pill(pill_x, 38, pill_w, 40, active_pill_col);
    const float sweep_phase = time_sec_ * 0.25f - static_cast<float>(static_cast<int>(time_sec_ * 0.25f));
    canvas.draw_specular_sweep(pill_x, 38, pill_w, 40, 20, sweep_phase, 64u);

    for (uint8_t h = 0u; h < 4u; ++h) {
        const bool active = (static_cast<uint8_t>(hub_) == h);
        const int32_t tw = font.measure_text(kHubNames[h], active ? FontSize::BodyBold : FontSize::Body);
        const int32_t tx = kHubTabs[h].x + (kHubTabs[h].w - tw) / 2;
        font.draw_text(canvas,
                       tx,
                       47,
                       kHubNames[h],
                       active ? FontSize::BodyBold : FontSize::Body,
                       active ? theme::kBgAbyss : theme::kTextSecondary);
    }

    // 3. Right Frosted Hardware & Session Telemetry Cluster
    canvas.fill_frosted_glass(1498, 38, 124, 40, 20, rgba(12, 14, 22, 184), 48u);
    canvas.stroke_rounded_rect(1498, 38, 124, 40, 20, 1, with_alpha(acc2, 92u));
    canvas.fill_circle(1518.0f, 58.0f, 4.5f, acc2);
    font.draw_text(canvas, 1532, 50, "RDNA2", FontSize::Caption, theme::kTextPrimary);

    canvas.fill_frosted_glass(1632, 38, 118, 40, 20, rgba(12, 14, 22, 184), 48u);
    canvas.stroke_rounded_rect(1632, 38, 118, 40, 20, 1, theme::kGlassBorder);
    canvas.fill_circle(1652.0f, 58.0f, 4.5f, diag_.audio_ready ? theme::kAccentEmerald : theme::kAccentAmber);
    font.draw_text(canvas, 1666, 50, diag_.audio_ready ? "48KHZ" : "MUTE", FontSize::Caption, theme::kTextPrimary);

    canvas.fill_frosted_glass(1760, 38, 88, 40, 20, rgba(12, 14, 22, 184), 48u);
    canvas.stroke_rounded_rect(1760, 38, 88, 40, 20, 1, theme::kGlassBorder);
    canvas.fill_circle(1781.0f, 58.0f, 4.5f, diag_.pad_connected ? acc1 : theme::kTextMuted);
    font.draw_text(canvas, 1796, 50, "P1", FontSize::Caption, diag_.pad_connected ? theme::kTextPrimary : theme::kTextMuted);
}

void UiShell::draw_games_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept {
    const uint32_t acc1 = accent1_.to_rgba();
    const uint32_t acc2 = accent2_.to_rgba();

    // If Grid View is open, render the 4-column frosted library view!
    if (grid_blend_.value > 0.5f) {
        draw_games_grid_view(canvas, font);
        if (drawer_slide_.value > 0.01f) {
            draw_game_settings_drawer(canvas, font);
        }
        return;
    }

    // If Down-Scrolled Per-Game Hub is fully open, render Layer 1!
    if (game_hub_scroll_.value > 0.5f) {
        draw_game_detail_hub(canvas, font, sfx);
        if (drawer_slide_.value > 0.01f) {
            draw_game_settings_drawer(canvas, font);
        }
        return;
    }

    const int32_t slide_x = static_cast<int32_t>(hub_slide_offset_.value);
    const int32_t scroll_up = static_cast<int32_t>(game_hub_scroll_.value * 140.0f);

    // Rich two-stage bottom-dock obsidian scrim (upper showcase stays vivid, hero & dock get crisp readability)
    canvas.fill_gradient_v(0, 420, 1920, 280, rgba(7, 8, 13, 0), rgba(7, 8, 13, 196));
    canvas.fill_gradient_v(0, 700, 1920, 380, rgba(7, 8, 13, 196), rgba(7, 8, 13, 248));

    // Official PSP PIC0.PNG Floating Game Logo / Info Overlay in upper-right showcase safe zone!
    if (pic0_curr_ && pic0_curr_w_ > 16u && pic0_curr_h_ > 16u) {
        const uint8_t pic0_a = static_cast<uint8_t>(clamp_01(pic_fade_) * 238.0f);
        const int32_t max_w = 420;
        const int32_t max_h = 220;
        int32_t dw = static_cast<int32_t>(pic0_curr_w_) * 4 / 3;
        int32_t dh = static_cast<int32_t>(pic0_curr_h_) * 4 / 3;
        if (dw > max_w) {
            dh = (dh * max_w) / dw;
            dw = max_w;
        }
        if (dh > max_h) {
            dw = (dw * max_h) / dh;
            dh = max_h;
        }
        const int32_t px0 = 1842 - dw + slide_x;
        const int32_t py0 = 132 - scroll_up;
        canvas.blit_image_rounded(px0, py0, dw, dh, pic0_curr_, pic0_curr_w_, pic0_curr_h_, 12, pic0_a);
    }

    // 1. Cinematic Hero Stage (anchored directly above the Floating Frosted Bottom Dock)
    if (filtered_count_ > 0u && selected_game_ < game_count_) {
        const auto& g = games_[selected_game_];
        const int32_t hx0 = 80 + slide_x;
        const int32_t hy0 = 516 - scroll_up;

        // Smoked Frosted Eyebrow Pill
        const char* eyebrow = (g.last_played_seq > 0u && filter_ == LibraryFilter::Recent)
                                  ? "CONTINUE PLAYING"
                                  : (g.favorite ? "FAVORITE TITLE" : (g.is_builtin ? "BUILT-IN HOMEBREW" : "PSP UMD LIBRARY"));
        const int32_t ew = font.measure_text(eyebrow, FontSize::Caption) + 42;
        canvas.fill_frosted_glass(hx0, hy0, ew, 30, 15, rgba(10, 12, 19, 190), 54u);
        canvas.stroke_rounded_rect(hx0, hy0, ew, 30, 15, 1, with_alpha(acc1, 145u));
        canvas.fill_circle(static_cast<float>(hx0 + 16), static_cast<float>(hy0 + 15), 4.2f, acc1);
        font.draw_text(canvas, hx0 + 28, hy0 + 7, eyebrow, FontSize::Caption, theme::kAccentGold);

        // Bold Display Hero Game Title
        font.draw_text_ellipsis(canvas, hx0, hy0 + 38, 1020, g.title, FontSize::Hero, theme::kTextPrimary, true);

        // Technical Metadata Frosted Chips (Region/DiscID, Render Mode, Playtime, Size, Save, Music)
        int32_t px = hx0;
        const int32_t py = hy0 + 96;
        auto draw_pill = [&](const char* label, uint32_t col, UiIcon opt_icon = UiIcon::Count) {
            if (!label || label[0] == '\0') return;
            const bool has_ic = (opt_icon != UiIcon::Count);
            const int32_t ic_w = has_ic ? (font.icon_width(opt_icon, FontSize::Caption) + 6) : 0;
            const int32_t tw = font.measure_text(label, FontSize::Caption);
            const int32_t bw = ic_w + tw + 24;
            canvas.fill_frosted_glass(px, py, bw, 32, 16, rgba(12, 14, 22, 194), 40u);
            canvas.stroke_rounded_rect(px, py, bw, 32, 16, 1, with_alpha(col, 130u));
            int32_t tx = px + 12;
            if (has_ic) {
                font.draw_icon(canvas, tx, py + 8, opt_icon, FontSize::Caption, col);
                tx += ic_w;
            }
            font.draw_text(canvas, tx, py + 8, label, FontSize::Caption, col);
            px += bw + 9;
        };

        if (g.region_tag[0]) draw_pill(g.region_tag, acc1);
        draw_pill(g.disc_id[0] ? g.disc_id : "LOCAL", theme::kTextSecondary);
        draw_pill(render_mode_short(active_game_cfg_.render_mode), acc2);
        if (active_game_cfg_.display_shader > 0u) {
            draw_pill(display_shader_short(active_game_cfg_.display_shader), theme::kAccentViolet);
        }
        char pt_buf[24]{};
        format_playtime(g.playtime_seconds, pt_buf, sizeof(pt_buf));
        draw_pill(pt_buf, theme::kTextPrimary, UiIcon::Clock);
        char sz_buf[24]{};
        format_bytes(g.file_size_bytes, sz_buf, sizeof(sz_buf));
        if (sz_buf[0]) draw_pill(sz_buf, theme::kTextSecondary);
        if (g.has_save) draw_pill("SAVE", theme::kAccentEmerald);
        if (sfx && sfx->is_music_playing()) draw_pill("THEME", theme::kAccentGold, UiIcon::Music);

        // Sculpted Right-Aligned Hero Action Bar (PLAY GAME with bloom & specular sweep + compact glass pills)
        struct BtnSpec {
            UiIcon icon;
            const char* label;
            int32_t w;
        };
        const BtnSpec btns[5] = {
            {UiIcon::Play,        "PLAY GAME", 220},
            {UiIcon::ChevronDown, "HUB",       104},
            {UiIcon::Gear,        "SETTINGS",  152},
            {UiIcon::Star,        g.favorite ? "SAVED" : "FAV", 108},
            {UiIcon::Grid,        "GRID",      106},
        };
        const int32_t bar_total_w = btns[0].w + btns[1].w + btns[2].w + btns[3].w + btns[4].w + 4 * 10;
        int32_t bx = 1844 - bar_total_w + slide_x;
        const int32_t by = hy0 + 82;
        const float sweep_phase = (time_sec_ * 0.38f) - static_cast<float>(static_cast<int>(time_sec_ * 0.38f));

        for (uint8_t b = 0u; b < 5u; ++b) {
            const bool primary = (b == 0u);
            const bool focused = (games_row_ == 1u && hero_btn_ == b);
            const uint32_t fg = (focused || primary) ? theme::kBgAbyss : theme::kTextPrimary;
            if (focused || primary) {
                const float glow_i = focused ? 1.0f : (0.45f + 0.20f * core::fmath::vfpu_sin_f(time_sec_ * 1.4f));
                canvas.draw_focus_glow(bx, by, btns[b].w, 54, 27, primary ? acc1 : theme::kAccentGold, glow_i);
                canvas.fill_pill(bx, by, btns[b].w, 54, focused ? theme::kAccentGold : acc1);
                canvas.draw_specular_sweep(bx, by, btns[b].w, 54, 27, sweep_phase, focused ? 96u : 68u);
                if (focused) {
                    canvas.stroke_rounded_rect(bx - 3, by - 3, btns[b].w + 6, 60, 30, 2, theme::kTextPrimary);
                }
            } else {
                canvas.fill_frosted_glass(bx, by, btns[b].w, 54, 27, rgba(16, 19, 30, 186), 54u);
                canvas.stroke_rounded_rect(bx, by, btns[b].w, 54, 27, 1, theme::kGlassBorder);
            }
            const FontSize bfont = (primary || focused) ? FontSize::BodyBold : FontSize::Body;
            const int32_t ic_w = font.icon_width(btns[b].icon, FontSize::Body);
            const int32_t lw = font.measure_text(btns[b].label, bfont);
            const int32_t content_x = bx + (btns[b].w - (ic_w + 8 + lw)) / 2;
            font.draw_icon(canvas, content_x, by + 16, btns[b].icon, FontSize::Body, fg);
            font.draw_text(canvas, content_x + ic_w + 8, by + 16, btns[b].label, bfont, fg);
            bx += btns[b].w + 10;
        }
    }

    // 2. Floating Frosted-Glass Bottom Game Dock
    constexpr int32_t kDockX = 72;
    const int32_t kDockY = 690 - scroll_up;
    constexpr int32_t kDockW = 1776;
    constexpr int32_t kDockH = 286;
    canvas.draw_drop_shadow(kDockX, kDockY, kDockW, kDockH, 28, 22, 148u);
    canvas.fill_frosted_glass(kDockX, kDockY, kDockW, kDockH, 28, rgba(10, 12, 20, 186), 68u);
    canvas.stroke_rounded_rect(kDockX,
                               kDockY,
                               kDockW,
                               kDockH,
                               28,
                               1,
                               games_row_ == 0u ? with_alpha(acc1, 130u) : theme::kGlassBorder);

    // Dock Top Header Strip: Filter Tabs (left) + View/Count (right)
    int32_t fx = kDockX + 26;
    const int32_t fy = kDockY + 14;
    for (uint8_t f = 0u; f < static_cast<uint8_t>(LibraryFilter::Count); ++f) {
        const auto ff = static_cast<LibraryFilter>(f);
        const bool active = (ff == filter_);
        const char* lbl = filter_name(ff);
        const int32_t tw = font.measure_text(lbl, FontSize::Caption);
        const int32_t pw = tw + 24;
        if (active) {
            canvas.fill_pill(fx, fy, pw, 26, with_alpha(acc1, 220u));
            font.draw_text(canvas, fx + 12, fy + 5, lbl, FontSize::Caption, theme::kBgAbyss);
        } else {
            canvas.fill_pill(fx, fy, pw, 26, rgba(255, 255, 255, 16));
            font.draw_text(canvas, fx + 12, fy + 5, lbl, FontSize::Caption, theme::kTextSecondary);
        }
        fx += pw + 8;
    }

    // Right side of Dock Header: Down-for-Hub cue + Counter
    char cnt_buf[40];
    std::snprintf(cnt_buf,
                  sizeof(cnt_buf),
                  "%02zu / %02zu",
                  filtered_count_ > 0u ? (filtered_cursor_ + 1u) : 0u,
                  filtered_count_);
    const int32_t cw_cnt = font.measure_text(cnt_buf, FontSize::Caption);
    font.draw_text(canvas, kDockX + kDockW - cw_cnt - 28, fy + 5, cnt_buf, FontSize::Caption, theme::kTextSecondary);
    if (filtered_count_ > 0u) {
        const char* hub_cue = "DOWN  Game Hub";
        const int32_t hcw = font.measure_text(hub_cue, FontSize::Caption) + 26;
        const int32_t hcx = kDockX + kDockW - cw_cnt - 48 - hcw;
        font.draw_icon(canvas, hcx, fy + 5, UiIcon::ChevronDown, FontSize::Caption, acc1);
        font.draw_text(canvas, hcx + 20, fy + 5, hub_cue, FontSize::Caption, theme::kTextMuted);
    }

    // Floating Game Cards inside the Frosted Dock
    constexpr int32_t kBaseW = 246;
    constexpr int32_t kBaseH = 140;
    constexpr int32_t kGap = 24;
    constexpr int32_t kStride = kBaseW + kGap;
    const int32_t base_y = kDockY + 92;

    float scroll_px = carousel_scroll_.value * static_cast<float>(kStride);
    constexpr float kMaxVis = 5.4f;
    if (static_cast<float>(filtered_count_) > kMaxVis) {
        const float max_s = (static_cast<float>(filtered_count_) - kMaxVis) * static_cast<float>(kStride);
        scroll_px = std::clamp(scroll_px - 2.0f * static_cast<float>(kStride), 0.0f, max_s);
    } else {
        scroll_px = 0.0f;
    }

    canvas.set_scissor(kDockX + 16, kDockY + 46, kDockW - 32, kDockH - 52);
    if (filtered_count_ == 0u) {
        font.draw_text(canvas, kDockX + 44, kDockY + 130, "No titles match this filter — press L2 / R2 to switch back to ALL.", FontSize::Body, theme::kTextSecondary);
    }

    const float card_sweep = (time_sec_ * 0.30f) - static_cast<float>(static_cast<int>(time_sec_ * 0.30f));
    for (size_t fi = 0u; fi < filtered_count_; ++fi) {
        const size_t gi = filtered_indices_[fi];
        const bool is_sel = (fi == filtered_cursor_);
        const float raw_x = static_cast<float>(kDockX + 42 + slide_x) + static_cast<float>(fi) * static_cast<float>(kStride) - scroll_px;
        if (raw_x + static_cast<float>(kBaseW + 40) < static_cast<float>(kDockX) ||
            raw_x - 40.0f > static_cast<float>(kDockX + kDockW)) {
            continue;
        }

        // True PS5-style Z-lift + scale pop on the focused card
        const float s = is_sel ? (1.0f + 0.13f * clamp_01(focus_scale_.value)) : 1.0f;
        const int32_t cw = static_cast<int32_t>(static_cast<float>(kBaseW) * s);
        const int32_t ch = static_cast<int32_t>(static_cast<float>(kBaseH) * s);
        const int32_t cx = static_cast<int32_t>(raw_x) - (cw - kBaseW) / 2;
        const int32_t lift_y = is_sel ? 12 : 0;
        const int32_t cy = base_y - (ch - kBaseH) / 2 - lift_y;

        if (is_sel) {
            const float pulse = 0.72f + 0.24f * core::fmath::vfpu_sin_f(time_sec_ * 1.8f);
            canvas.draw_focus_glow(cx, cy, cw, ch, 18, acc1, (games_row_ == 0u) ? pulse : 0.38f);
        }
        canvas.draw_drop_shadow(cx, cy, cw, ch, 16, is_sel ? 18 : 8, is_sel ? 140u : 80u);

        if (games_[gi].has_icon && games_[gi].icon_rgba) {
            canvas.blit_image_rounded(cx, cy, cw, ch, games_[gi].icon_rgba, games_[gi].icon_w, games_[gi].icon_h, 16, is_sel ? 255u : 210u);
        } else {
            canvas.fill_frosted_glass(cx, cy, cw, ch, 16, is_sel ? rgba(28, 30, 44, 210) : rgba(16, 18, 28, 195), 48u);
            font.draw_text_ellipsis(canvas,
                                    cx + 18,
                                    cy + ch / 2 - 12,
                                    cw - 36,
                                    games_[gi].title,
                                    is_sel ? FontSize::BodyBold : FontSize::Body,
                                    is_sel ? theme::kTextPrimary : theme::kTextSecondary,
                                    true);
        }
        if (is_sel) {
            if (games_row_ == 0u) {
                canvas.draw_specular_sweep(cx, cy, cw, ch, 16, card_sweep, 76u);
            }
            const uint32_t ring = (games_row_ == 0u) ? acc1 : with_alpha(acc1, 130u);
            canvas.stroke_rounded_rect(cx - 2, cy - 2, cw + 4, ch + 4, 18, 3, ring);
            // Glossy reflection bar & luminous indicator pip centered under the elevated card
            canvas.fill_pill(cx + (cw - 64) / 2, cy + ch + 11, 64, 4, ring);
        } else {
            canvas.stroke_rounded_rect(cx, cy, cw, ch, 16, 1, theme::kGlassBorder);
        }
        if (games_[gi].favorite) {
            canvas.fill_circle(static_cast<float>(cx + cw - 20), static_cast<float>(cy + 20), 12.0f, rgba(7, 8, 13, 218));
            font.draw_icon(canvas, cx + cw - 28, cy + 12, UiIcon::Star, FontSize::Caption, theme::kAccentAmber);
        }
    }
    canvas.reset_scissor();

    // 3. First-Party PlayStation Controller Badge Legend
    int32_t bx = 76;
    constexpr int32_t by = 1008;
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Cross, "Launch");
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Square, "Favorite");
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Triangle, "Rescan");
    bx += font.draw_keycap_badge(canvas, bx, by, "L2/R2", "Filter");
    bx += font.draw_keycap_badge(canvas, bx, by, "R3", "Grid");
    bx += font.draw_keycap_badge(canvas, bx, by, "OPT", "Settings");

    const int32_t rw = font.measure_keycap_badge("L1/R1", "Switch Hub") - 22;
    (void)font.draw_keycap_badge(canvas, 1848 - rw, by, "L1/R1", "Switch Hub");

    if (drawer_slide_.value > 0.01f) {
        draw_game_settings_drawer(canvas, font);
    }
}

void UiShell::draw_game_detail_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept {
    const uint32_t acc1 = accent1_.to_rgba();
    const uint32_t acc2 = accent2_.to_rgba();

    // Full-screen rich frosted backdrop veil so the 3 Activity Cards pop crisply
    canvas.fill_frosted_glass(0, 0, 1920, 1080, 0, rgba(8, 10, 16, 178), 0u);
    if (selected_game_ >= game_count_) return;
    const auto& g = games_[selected_game_];

    // Sticky Top Game Header Banner
    canvas.draw_drop_shadow(72, 110, 1776, 118, 22, 14, 120u);
    canvas.fill_frosted_glass(72, 110, 1776, 118, 22, rgba(14, 16, 26, 200), 60u);
    canvas.stroke_rounded_rect(72, 110, 1776, 118, 22, 1, with_alpha(acc1, 130u));

    if (g.has_icon && g.icon_rgba) {
        canvas.blit_image_rounded(96, 127, 152, 84, g.icon_rgba, g.icon_w, g.icon_h, 12);
    } else {
        canvas.fill_rounded_rect(96, 127, 152, 84, 12, theme::kGlassElevated);
    }
    font.draw_text_ellipsis(canvas, 272, 128, 1120, g.title, FontSize::Heading, theme::kTextPrimary, true);
    char sub[128];
    char pt[24]{}, sz[24]{};
    format_playtime(g.playtime_seconds, pt, sizeof(pt));
    format_bytes(g.file_size_bytes, sz, sizeof(sz));
    std::snprintf(sub,
                  sizeof(sub),
                  "%s   |   %s   |   Playtime: %s   |   Sessions: %u%s%s",
                  g.region_tag[0] ? g.region_tag : "PSP",
                  g.disc_id[0] ? g.disc_id : "LOCAL",
                  pt,
                  static_cast<unsigned>(g.launch_count),
                  sz[0] ? "   |   " : "",
                  sz);
    font.draw_text(canvas, 272, 174, sub, FontSize::Body, theme::kTextSecondary);
    if (sfx && sfx->is_music_playing()) {
        font.draw_icon(canvas, 1700, 156, UiIcon::Music, FontSize::Body, theme::kAccentGold);
        font.draw_text(canvas, 1730, 156, "THEME", FontSize::Caption, theme::kAccentGold);
    }

    // 3 Side-by-Side Frosted-Glass Activity Cards
    constexpr int32_t kCardY = 256;
    constexpr int32_t kCardH = 716;
    constexpr int32_t kGap = 24;
    constexpr int32_t kW0 = 516;
    constexpr int32_t kW1 = 684;
    constexpr int32_t kW2 = 528;
    constexpr int32_t kX0 = 72;
    constexpr int32_t kX1 = kX0 + kW0 + kGap;
    constexpr int32_t kX2 = kX1 + kW1 + kGap;

    auto draw_card_shell = [&](int32_t x, int32_t w, uint8_t card_idx, UiIcon ic, const char* title) {
        const bool active = (game_hub_card_ == card_idx);
        if (active) {
            canvas.draw_focus_glow(x, kCardY, w, kCardH, 24, acc1, 0.55f);
        }
        canvas.draw_drop_shadow(x, kCardY, w, kCardH, 24, 16, 128u);
        canvas.fill_frosted_glass(x, kCardY, w, kCardH, 24, active ? rgba(16, 19, 30, 196) : rgba(12, 14, 22, 184), 62u);
        canvas.stroke_rounded_rect(x, kCardY, w, kCardH, 24, active ? 2 : 1, active ? acc1 : theme::kGlassBorder);
        font.draw_icon(canvas, x + 28, kCardY + 26, ic, FontSize::Heading, active ? acc1 : acc2);
        font.draw_text(canvas, x + 68, kCardY + 24, title, FontSize::Heading, theme::kTextPrimary);
        canvas.fill_rect(x + 28, kCardY + 68, w - 56, 1, theme::kGlassBorder);
    };

    // Card 0: Overview & Launch Actions
    draw_card_shell(kX0, kW0, 0u, UiIcon::Play, "ACTIVITY & SPECS");
    const char* c0_btns[3] = {
        "PLAY GAME NOW",
        "OPEN SETTINGS DRAWER",
        g.favorite ? "REMOVE FROM FAVORITES" : "ADD TO FAVORITES",
    };
    const UiIcon c0_icons[3] = {UiIcon::Play, UiIcon::Gear, UiIcon::Star};
    for (uint8_t r = 0u; r < 3u; ++r) {
        const int32_t ry = kCardY + 92 + static_cast<int32_t>(r) * 72;
        const bool sel = (game_hub_card_ == 0u && game_hub_row_ == r);
        if (sel) {
            canvas.fill_rounded_rect(kX0 + 24, ry, kW0 - 48, 56, 16, (r == 0u) ? acc1 : theme::kGlassFocus);
            canvas.stroke_rounded_rect(kX0 + 24, ry, kW0 - 48, 56, 16, 2, (r == 0u) ? theme::kTextPrimary : acc1);
        } else {
            canvas.fill_rounded_rect(kX0 + 24, ry, kW0 - 48, 56, 16, rgba(16, 18, 28, 176));
            canvas.stroke_rounded_rect(kX0 + 24, ry, kW0 - 48, 56, 16, 1, theme::kGlassBorder);
        }
        const uint32_t fg = (sel && r == 0u) ? theme::kBgAbyss : theme::kTextPrimary;
        font.draw_icon(canvas, kX0 + 44, ry + 17, c0_icons[r], FontSize::Body, fg);
        font.draw_text(canvas, kX0 + 78, ry + 17, c0_btns[r], (sel || r == 0u) ? FontSize::BodyBold : FontSize::Body, fg);
    }

    auto spec_row = [&](int32_t y, const char* k, const char* v, uint32_t vc = theme::kTextPrimary) {
        font.draw_text(canvas, kX0 + 30, y, k, FontSize::Caption, theme::kTextMuted);
        const int32_t vw = font.measure_text(v, FontSize::Body);
        font.draw_text(canvas, kX0 + kW0 - 30 - vw, y - 3, v, FontSize::Body, vc);
        canvas.fill_rect(kX0 + 30, y + 32, kW0 - 60, 1, rgba(255, 255, 255, 16));
    };
    spec_row(kCardY + 340, "DISC ID", g.disc_id[0] ? g.disc_id : "HOMEBREW", acc2);
    spec_row(kCardY + 394, "DISC VERSION", g.disc_version[0] ? g.disc_version : "1.00");
    spec_row(kCardY + 448, "REQUIRED PSP FW", g.psp_system_ver[0] ? g.psp_system_ver : "1.50+");
    spec_row(kCardY + 502, "IMAGE SIZE", sz[0] ? sz : "Built-in");
    spec_row(kCardY + 556, "TOTAL PLAYTIME", pt, theme::kAccentGold);
    spec_row(kCardY + 610, "PER-GAME CONFIG", g.has_cfg ? "Custom Saved" : "Using Defaults", g.has_cfg ? theme::kAccentEmerald : theme::kTextSecondary);

    // Card 1: Live Per-Game Enhancements & Shaders
    draw_card_shell(kX1, kW1, 1u, UiIcon::Sliders, "ENHANCEMENTS & SHADERS");
    const char* e_labels[7] = {
        "Internal Resolution",
        "Presentation Shader",
        "Display Zoom",
        "Performance HUD",
        "Right Stick Camera",
        "DualSense Haptics",
        "Audio Spatializer",
    };
    char e_vals[7][48]{};
    std::snprintf(e_vals[0], sizeof(e_vals[0]), "%s", render_mode_short(active_game_cfg_.render_mode));
    std::snprintf(e_vals[1], sizeof(e_vals[1]), "%s", display_shader_long(active_game_cfg_.display_shader));
    std::snprintf(e_vals[2], sizeof(e_vals[2]), "%s", active_game_cfg_.fullscreen_zoom ? "4X Fullscreen" : "3X + HUD");
    std::snprintf(e_vals[3], sizeof(e_vals[3]), "%s", perf_hud_label(active_game_cfg_.perf_hud_mode));
    std::snprintf(e_vals[4], sizeof(e_vals[4]), "%s", rstick_label(active_game_cfg_.right_stick_mode));
    std::snprintf(e_vals[5], sizeof(e_vals[5]), "%u%%", static_cast<unsigned>(active_game_cfg_.rumble_strength));
    std::snprintf(e_vals[6], sizeof(e_vals[6]), "%s", audio_filter_name(active_game_cfg_.audio_filter));

    for (uint8_t r = 0u; r < 7u; ++r) {
        const int32_t ry = kCardY + 90 + static_cast<int32_t>(r) * 82;
        const bool sel = (game_hub_card_ == 1u && game_hub_row_ == r);
        canvas.fill_rounded_rect(kX1 + 24, ry, kW1 - 48, 68, 14, sel ? theme::kGlassFocus : rgba(14, 16, 24, 170));
        if (sel) {
            canvas.stroke_rounded_rect(kX1 + 24, ry, kW1 - 48, 68, 14, 2, acc1);
        }
        font.draw_text(canvas, kX1 + 42, ry + 11, e_labels[r], FontSize::Caption, theme::kTextSecondary);
        char vbuf[64];
        std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", e_vals[r]);
        font.draw_text(canvas, kX1 + 42, ry + 34, vbuf, sel ? FontSize::BodyBold : FontSize::Body, sel ? theme::kAccentGold : acc2);
    }

    // Card 2: Matching PSP Saves & Captured Screenshots
    draw_card_shell(kX2, kW2, 2u, UiIcon::Save, "SAVES & CAPTURES");
    size_t matched_saves = 0u;
    for (size_t s = 0u; s < save_count_ && matched_saves < 4u; ++s) {
        const bool match = (g.disc_id[0] != '\0' && std::strncmp(saves_[s].folder, g.disc_id, std::strlen(g.disc_id)) == 0);
        if (!match) continue;
        const int32_t ry = kCardY + 92 + static_cast<int32_t>(matched_saves) * 102;
        canvas.fill_rounded_rect(kX2 + 24, ry, kW2 - 48, 88, 14, rgba(14, 16, 24, 180));
        canvas.stroke_rounded_rect(kX2 + 24, ry, kW2 - 48, 88, 14, 1, theme::kGlassBorder);
        if (saves_[s].icon_rgba && saves_[s].icon_w > 0u) {
            canvas.blit_image_rounded(kX2 + 38, ry + 14, 108, 60, saves_[s].icon_rgba, saves_[s].icon_w, saves_[s].icon_h, 8);
        } else {
            canvas.fill_rounded_rect(kX2 + 38, ry + 14, 108, 60, 8, theme::kGlassElevated);
            font.draw_text(canvas, kX2 + 64, ry + 34, "SAVE", FontSize::Caption, theme::kAccentEmerald);
        }
        const char* stitle = saves_[s].savedata_title[0] ? saves_[s].savedata_title : saves_[s].folder;
        const char* sdet = saves_[s].savedata_detail[0] ? saves_[s].savedata_detail : "PSP Memory Card Save";
        font.draw_text_ellipsis(canvas, kX2 + 160, ry + 16, kW2 - 196, stitle, FontSize::BodyBold, theme::kTextPrimary, false);
        font.draw_text_ellipsis(canvas, kX2 + 160, ry + 48, kW2 - 196, sdet, FontSize::Caption, theme::kTextSecondary, false);
        ++matched_saves;
    }
    if (matched_saves == 0u) {
        font.draw_text(canvas, kX2 + 32, kCardY + 116, "No saves for this title yet.", FontSize::Body, theme::kTextSecondary);
        font.draw_text(canvas, kX2 + 32, kCardY + 152, "In-game saves persist automatically.", FontSize::Caption, theme::kTextMuted);
    }

    size_t matched_shots = 0u;
    for (size_t i = 0u; i < screenshot_count_; ++i) {
        if (g.disc_id[0] != '\0' && std::strcmp(screenshots_[i].disc_id, g.disc_id) == 0) ++matched_shots;
    }
    canvas.fill_rounded_rect(kX2 + 24, kCardY + 530, kW2 - 48, 152, 16, rgba(16, 18, 28, 184));
    canvas.stroke_rounded_rect(kX2 + 24, kCardY + 530, kW2 - 48, 152, 16, 1, with_alpha(acc2, 100u));
    font.draw_icon(canvas, kX2 + 44, kCardY + 552, UiIcon::Camera, FontSize::Body, acc2);
    char cap_line[64];
    std::snprintf(cap_line, sizeof(cap_line), "CAPTURED SCREENSHOTS: %zu", matched_shots);
    font.draw_text(canvas, kX2 + 78, kCardY + 552, cap_line, FontSize::BodyBold, theme::kTextPrimary);
    font.draw_text(canvas, kX2 + 44, kCardY + 592, "Press Touchpad in-game to capture.", FontSize::Caption, theme::kTextSecondary);
    font.draw_text(canvas, kX2 + 44, kCardY + 624, "Press X here to open Saves & Media.", FontSize::Caption, acc1);

    // Bottom Controller Badges
    int32_t bx = 76;
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Cross, "Select / Adjust");
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Circle, "Back to Home");
    bx += font.draw_keycap_badge(canvas, bx, 1008, "L2/R2", "Switch Card");
    (void)font.draw_keycap_badge(canvas, bx, 1008, "OPT", "Full Drawer");
}

void UiShell::draw_games_grid_view(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const uint32_t acc1 = accent1_.to_rgba();
    const uint32_t acc2 = accent2_.to_rgba();
    canvas.fill_frosted_glass(0, 0, 1920, 1080, 0, rgba(8, 10, 16, 172), 0u);

    // Grid Header Bar with Filter Tabs
    canvas.fill_frosted_glass(72, 112, 1776, 56, 20, rgba(12, 14, 22, 194), 56u);
    canvas.stroke_rounded_rect(72, 112, 1776, 56, 20, 1, theme::kGlassBorder);
    font.draw_icon(canvas, 96, 128, UiIcon::Grid, FontSize::Body, acc1);
    font.draw_text(canvas, 130, 128, "GAME LIBRARY", FontSize::BodyBold, theme::kTextPrimary);

    int32_t fx = 340;
    for (uint8_t f = 0u; f < static_cast<uint8_t>(LibraryFilter::Count); ++f) {
        const auto ff = static_cast<LibraryFilter>(f);
        const bool active = (ff == filter_);
        const char* lbl = filter_name(ff);
        const int32_t pw = font.measure_text(lbl, FontSize::Caption) + 24;
        canvas.fill_pill(fx, 127, pw, 26, active ? acc1 : rgba(255, 255, 255, 18));
        font.draw_text(canvas, fx + 12, 132, lbl, FontSize::Caption, active ? theme::kBgAbyss : theme::kTextSecondary);
        fx += pw + 10;
    }

    char cnt[40];
    std::snprintf(cnt, sizeof(cnt), "%zu TITLES", filtered_count_);
    font.draw_text(canvas, 1820 - font.measure_text(cnt, FontSize::Caption), 132, cnt, FontSize::Caption, theme::kTextSecondary);

    // 4-Column Frosted Glass Box-Art Grid
    constexpr int32_t kCW = 420;
    constexpr int32_t kCH = 296;
    constexpr int32_t kGapX = 32;
    constexpr int32_t kGapY = 28;
    constexpr int32_t kStartX = 72;
    constexpr int32_t kStartY = 196;
    const size_t top_row = (filtered_cursor_ / 4u >= 2u) ? (filtered_cursor_ / 4u - 1u) : 0u;
    const float sweep = (time_sec_ * 0.30f) - static_cast<float>(static_cast<int>(time_sec_ * 0.30f));

    for (size_t fi = top_row * 4u; fi < filtered_count_ && fi < (top_row + 2u) * 4u + 4u; ++fi) {
        const size_t rel = fi - top_row * 4u;
        const int32_t row = static_cast<int32_t>(rel / 4u);
        const int32_t col = static_cast<int32_t>(rel % 4u);
        if (row >= 2) break;
        const int32_t x = kStartX + col * (kCW + kGapX);
        const int32_t y = kStartY + row * (kCH + kGapY);
        const bool sel = (fi == filtered_cursor_);
        const auto& g = games_[filtered_indices_[fi]];

        if (sel) {
            canvas.draw_focus_glow(x, y, kCW, kCH, 20, acc1, 0.85f);
        }
        canvas.draw_drop_shadow(x, y, kCW, kCH, 20, sel ? 18 : 10, 124u);
        canvas.fill_frosted_glass(x, y, kCW, kCH, 20, sel ? rgba(22, 24, 36, 205) : rgba(12, 14, 22, 188), 54u);

        if (g.has_icon && g.icon_rgba) {
            canvas.blit_image_rounded(x + 14, y + 14, kCW - 28, 206, g.icon_rgba, g.icon_w, g.icon_h, 14);
        } else {
            canvas.fill_rounded_rect(x + 14, y + 14, kCW - 28, 206, 14, theme::kGlassElevated);
            font.draw_text_ellipsis(canvas, x + 32, y + 106, kCW - 64, g.title, FontSize::BodyBold, theme::kTextSecondary, false);
        }

        font.draw_text_ellipsis(canvas, x + 18, y + 232, kCW - 36, g.title, sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary, false);
        char meta_line[64];
        char pt[20]{};
        format_playtime(g.playtime_seconds, pt, sizeof(pt));
        std::snprintf(meta_line, sizeof(meta_line), "%s  |  %s  |  %s",
                      g.region_tag[0] ? g.region_tag : "PSP",
                      g.disc_id[0] ? g.disc_id : "LOCAL",
                      pt);
        font.draw_text(canvas, x + 18, y + 264, meta_line, FontSize::Caption, sel ? acc2 : theme::kTextMuted);

        if (sel) {
            canvas.draw_specular_sweep(x, y, kCW, kCH, 20, sweep, 64u);
            canvas.stroke_rounded_rect(x - 2, y - 2, kCW + 4, kCH + 4, 22, 3, acc1);
        } else {
            canvas.stroke_rounded_rect(x, y, kCW, kCH, 20, 1, theme::kGlassBorder);
        }
        if (g.favorite) {
            canvas.fill_circle(static_cast<float>(x + kCW - 28), static_cast<float>(y + 28), 13.0f, rgba(7, 8, 13, 220));
            font.draw_icon(canvas, x + kCW - 36, y + 20, UiIcon::Star, FontSize::Caption, theme::kAccentAmber);
        }
    }

    int32_t bx = 76;
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Cross, "Launch");
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Circle, "Dock View");
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Square, "Favorite");
    bx += font.draw_keycap_badge(canvas, bx, 1008, "L2/R2", "Filter");
    (void)font.draw_keycap_badge(canvas, bx, 1008, "OPT", "Settings");
}

void UiShell::draw_game_settings_drawer(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const uint32_t acc1 = accent1_.to_rgba();
    const uint32_t acc2 = accent2_.to_rgba();
    const float t = clamp_01(drawer_slide_.value);
    const uint8_t scrim_a = static_cast<uint8_t>(t * 155.0f);
    canvas.fill_rect(0, 0, 1920, 1080, rgba(4, 5, 10, scrim_a));

    constexpr int32_t kDW = 680;
    const int32_t dx = 1920 - static_cast<int32_t>(static_cast<float>(kDW) * t);
    canvas.draw_drop_shadow(dx, 0, kDW, 1080, 0, 28, 175u);
    canvas.fill_frosted_glass(dx, 0, kDW, 1080, 0, rgba(11, 13, 21, 206), 0u);
    canvas.fill_rect(dx, 0, 2, 1080, with_alpha(acc1, 210u));

    font.draw_icon(canvas, dx + 42, 54, UiIcon::Gear, FontSize::Heading, acc1);
    font.draw_text_shadow(canvas, dx + 82, 52, "GAME SETTINGS", FontSize::Heading, theme::kTextPrimary);
    if (selected_game_ < game_count_) {
        font.draw_text_ellipsis(
            canvas, dx + 42, 94, kDW - 84, games_[selected_game_].title, FontSize::Caption, theme::kTextSecondary, false);
    }
    canvas.fill_rect(dx + 42, 126, kDW - 84, 1, theme::kGlassBorder);

    char vals[7][52]{};
    std::snprintf(vals[0], sizeof(vals[0]), "%s", render_mode_long(active_game_cfg_.render_mode));
    std::snprintf(vals[1], sizeof(vals[1]), "%s", display_shader_long(active_game_cfg_.display_shader));
    std::snprintf(vals[2], sizeof(vals[2]), "%s", active_game_cfg_.fullscreen_zoom ? "4X Fullscreen (1080p)" : "3X Centered + HUD");
    std::snprintf(vals[3], sizeof(vals[3]), "%s", perf_hud_label(active_game_cfg_.perf_hud_mode));
    std::snprintf(vals[4], sizeof(vals[4]), "%s", rstick_label(active_game_cfg_.right_stick_mode));
    std::snprintf(vals[5], sizeof(vals[5]), "%u%%", static_cast<unsigned>(active_game_cfg_.rumble_strength));
    std::snprintf(vals[6], sizeof(vals[6]), "%s", audio_filter_name(active_game_cfg_.audio_filter));

    const char* labels[7] = {
        "Internal Resolution",
        "Presentation Shader (RDNA2)",
        "Display Zoom",
        "In-Game Performance HUD",
        "Right Stick Camera",
        "DualSense SFX Rumble",
        "Audio Resampler & Spatial",
    };

    for (uint8_t r = 0u; r < 7u; ++r) {
        const int32_t ry = 148 + static_cast<int32_t>(r) * 108;
        const bool sel = (r == game_drawer_row_);
        canvas.fill_rounded_rect(dx + 36, ry, kDW - 72, 90, 14, sel ? theme::kGlassFocus : rgba(16, 18, 28, 185));
        if (sel) {
            canvas.stroke_rounded_rect(dx + 36, ry, kDW - 72, 90, 14, 2, acc1);
        } else {
            canvas.stroke_rounded_rect(dx + 36, ry, kDW - 72, 90, 14, 1, theme::kGlassBorder);
        }
        font.draw_text(canvas, dx + 58, ry + 15, labels[r], FontSize::Caption, theme::kTextSecondary);
        char vbuf[68];
        std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", vals[r]);
        font.draw_text(canvas, dx + 58, ry + 45, vbuf, sel ? FontSize::BodyBold : FontSize::Body, sel ? theme::kAccentGold : theme::kTextPrimary);
    }

    font.draw_text(canvas, dx + 42, 956, "Changes auto-save atomically to /download0/config/", FontSize::Caption, theme::kTextMuted);
    int32_t bx = dx + 42;
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Adjust");
    (void)font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "Close", acc2);
}

void UiShell::draw_saves_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const int32_t sx = static_cast<int32_t>(hub_slide_offset_.value);

    // Left Frosted Panel: PSP Memory Card (/download0/memstick/PSP/SAVEDATA)
    canvas.draw_drop_shadow(72 + sx, 128, 920, 842, 22, 16, 118u);
    canvas.fill_frosted_glass(72 + sx, 128, 920, 842, 22, rgba(12, 15, 22, 188), 60u);
    canvas.stroke_rounded_rect(72 + sx, 128, 920, 842, 22, saves_focus_col_ == 0u ? 2 : 1,
                               saves_focus_col_ == 0u ? theme::kAccentEmerald : theme::kGlassBorder);

    font.draw_icon(canvas, 104 + sx, 158, UiIcon::Save, FontSize::Heading, theme::kAccentEmerald);
    font.draw_text_shadow(canvas, 144 + sx, 156, "PSP MEMORY CARD", FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(104 + sx, 200, 856, 1, theme::kGlassBorder);

    if (save_count_ == 0u) {
        font.draw_text(canvas, 116 + sx, 260, "No PSP save folders yet.", FontSize::Body, theme::kTextSecondary);
        font.draw_text(canvas, 116 + sx, 298, "Save in any PSP game — it persists automatically across reboots.", FontSize::Caption, theme::kTextMuted);
    } else {
        const size_t vis = std::min<size_t>(save_count_, 7u);
        const size_t top = (selected_save_ >= vis) ? (selected_save_ - vis + 1u) : 0u;
        for (size_t row = 0u; row < vis; ++row) {
            const size_t idx = top + row;
            const int32_t ry = 222 + static_cast<int32_t>(row) * 102;
            const bool sel = (saves_focus_col_ == 0u && idx == selected_save_);
            canvas.fill_rounded_rect(100 + sx, ry, 864, 88, 14, sel ? rgba(20, 38, 34, 224) : rgba(12, 14, 21, 178));
            if (sel) {
                canvas.stroke_rounded_rect(100 + sx, ry, 864, 88, 14, 2, theme::kAccentEmerald);
            }
            if (saves_[idx].icon_rgba && saves_[idx].icon_w > 0u) {
                canvas.blit_image_rounded(116 + sx, ry + 14, 108, 60, saves_[idx].icon_rgba, saves_[idx].icon_w, saves_[idx].icon_h, 8);
            } else {
                canvas.fill_rounded_rect(116 + sx, ry + 14, 108, 60, 8, theme::kGlassElevated);
                font.draw_text(canvas, 144 + sx, ry + 34, "SAVE", FontSize::Caption, theme::kAccentEmerald);
            }
            const char* primary = saves_[idx].savedata_title[0] ? saves_[idx].savedata_title : saves_[idx].folder;
            const char* detail = saves_[idx].savedata_detail[0] ? saves_[idx].savedata_detail
                                                                : (saves_[idx].disc_id[0] ? saves_[idx].disc_id : "PSP SAVEDATA");
            font.draw_text_ellipsis(canvas, 240 + sx, ry + 14, 690, primary, sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary, false);
            font.draw_text_ellipsis(canvas, 240 + sx, ry + 48, 690, detail, FontSize::Caption, theme::kTextSecondary, false);
        }
    }

    // Right Frosted Panel: Tabbed Backup & States / Screenshots Gallery
    canvas.draw_drop_shadow(1024 + sx, 128, 824, 842, 22, 16, 118u);
    canvas.fill_frosted_glass(1024 + sx, 128, 824, 842, 22, rgba(12, 15, 22, 188), 60u);
    canvas.stroke_rounded_rect(1024 + sx, 128, 824, 842, 22, saves_focus_col_ == 1u ? 2 : 1,
                               saves_focus_col_ == 1u ? theme::kAccentAmber : theme::kGlassBorder);

    // Right panel sub-tabs (Backup vs Screenshots)
    canvas.fill_pill(1056 + sx, 152, 244, 40, saves_right_tab_ == 0u ? theme::kAccentAmber : rgba(255, 255, 255, 18));
    font.draw_text(canvas, 1086 + sx, 162, "USB BACKUP & SLOTS", FontSize::Caption,
                   saves_right_tab_ == 0u ? theme::kBgAbyss : theme::kTextSecondary);

    char gtab[40];
    std::snprintf(gtab, sizeof(gtab), "SCREENSHOTS (%zu)", screenshot_count_);
    canvas.fill_pill(1316 + sx, 152, 232, 40, saves_right_tab_ == 1u ? theme::kAccentCyan : rgba(255, 255, 255, 18));
    font.draw_text(canvas, 1344 + sx, 162, gtab, FontSize::Caption,
                   saves_right_tab_ == 1u ? theme::kBgAbyss : theme::kTextSecondary);
    canvas.fill_rect(1056 + sx, 204, 760, 1, theme::kGlassBorder);

    if (saves_right_tab_ == 0u) {
        const char* acts[2] = {"Export Saves & Configs to USB / Memstick", "Import Saves & Configs from Backup"};
        for (size_t a = 0u; a < 2u; ++a) {
            const int32_t ay = 228 + static_cast<int32_t>(a) * 84;
            const bool sel = (saves_focus_col_ == 1u && ((selected_save_ & 1u) == a));
            canvas.fill_rounded_rect(1056 + sx, ay, 760, 68, 14, sel ? theme::kAccentAmber : rgba(18, 20, 30, 184));
            if (!sel) canvas.stroke_rounded_rect(1056 + sx, ay, 760, 68, 14, 1, theme::kGlassBorder);
            font.draw_text(canvas, 1084 + sx, ay + 23, acts[a], sel ? FontSize::BodyBold : FontSize::Body,
                           sel ? theme::kBgAbyss : theme::kTextPrimary);
        }
        font.draw_text(canvas, 1056 + sx, 434, "INSTANT SAVE STATES (MILESTONE 4 HOOK)", FontSize::BodyBold, theme::kAccentGold);
        for (int s = 0; s < 5; ++s) {
            const int32_t sy = 478 + s * 84;
            canvas.fill_rounded_rect(1056 + sx, sy, 760, 68, 12, rgba(10, 11, 17, 180));
            canvas.stroke_rounded_rect(1056 + sx, sy, 760, 68, 12, 1, theme::kGlassBorder);
            char slot_lbl[64];
            std::snprintf(slot_lbl, sizeof(slot_lbl), "Slot %d  -  Ready for M4 Core Serialization", s + 1);
            font.draw_text(canvas, 1080 + sx, sy + 24, slot_lbl, FontSize::Caption, theme::kTextMuted);
        }
    } else {
        // 3-Column Screenshots Gallery
        if (screenshot_count_ == 0u) {
            font.draw_icon(canvas, 1068 + sx, 250, UiIcon::Camera, FontSize::Heading, theme::kAccentCyan);
            font.draw_text(canvas, 1114 + sx, 250, "No screenshots captured yet.", FontSize::BodyBold, theme::kTextPrimary);
            font.draw_text(canvas, 1068 + sx, 294, "Press Touchpad in any game and select Capture.", FontSize::Caption, theme::kTextSecondary);
        } else {
            for (size_t i = 0u; i < std::min<size_t>(screenshot_count_, 9u); ++i) {
                const int32_t col = static_cast<int32_t>(i % 3u);
                const int32_t row = static_cast<int32_t>(i / 3u);
                const int32_t tx = 1056 + sx + col * 258;
                const int32_t ty = 228 + row * 196;
                const bool sel = (saves_focus_col_ == 1u && i == selected_shot_);
                canvas.fill_rounded_rect(tx, ty, 242, 178, 14, rgba(14, 16, 24, 190));
                if (screenshots_[i].thumb_rgba && screenshots_[i].thumb_w > 0u) {
                    canvas.blit_image_rounded(tx + 8, ty + 8, 226, 127, screenshots_[i].thumb_rgba,
                                              screenshots_[i].thumb_w, screenshots_[i].thumb_h, 10);
                }
                font.draw_text_ellipsis(canvas, tx + 10, ty + 146, 222, screenshots_[i].label, FontSize::Caption,
                                        sel ? theme::kTextPrimary : theme::kTextSecondary, false);
                canvas.stroke_rounded_rect(tx, ty, 242, 178, 14, sel ? 2 : 1, sel ? theme::kAccentCyan : theme::kGlassBorder);
            }
        }
    }

    int32_t bx = 76;
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Cross, saves_right_tab_ == 1u ? "Fullscreen View" : "Run Action");
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Square, "Quick Export");
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Triangle, "Quick Import");
    (void)font.draw_keycap_badge(canvas, bx, 1008, "L2/R2", "Toggle Gallery");
}

void UiShell::draw_multiplayer_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const int32_t sx = static_cast<int32_t>(hub_slide_offset_.value);

    // Left Frosted Panel: Player Profile (editable Nickname via OSK!)
    canvas.draw_drop_shadow(72 + sx, 128, 560, 842, 22, 16, 118u);
    canvas.fill_frosted_glass(72 + sx, 128, 560, 842, 22, rgba(12, 14, 22, 188), 60u);
    canvas.stroke_rounded_rect(72 + sx, 128, 560, 842, 22, mp_focus_ == 1u ? 2 : 1,
                               mp_focus_ == 1u ? theme::kAccentViolet : theme::kGlassBorder);

    canvas.fill_circle(146.0f + static_cast<float>(sx), 204.0f, 38.0f, theme::kAccentViolet);
    font.draw_text_shadow(canvas, 126 + sx, 189, "P1", FontSize::Heading, theme::kTextPrimary);
    font.draw_text_ellipsis(canvas, 204 + sx, 178, 396, settings_.player_nickname, FontSize::Heading, theme::kTextPrimary, true);
    font.draw_text(canvas, 204 + sx, 218, "Ad-Hoc Profile Ready", FontSize::Caption, theme::kAccentEmerald);

    // Edit Nickname Button (opens On-Screen Keyboard!)
    const bool edit_sel = (mp_focus_ == 1u);
    canvas.fill_rounded_rect(104 + sx, 266, 496, 54, 14, edit_sel ? theme::kAccentViolet : rgba(20, 22, 34, 186));
    if (!edit_sel) canvas.stroke_rounded_rect(104 + sx, 266, 496, 54, 14, 1, with_alpha(theme::kAccentViolet, 120u));
    const char* edit_lbl = "EDIT PLAYER NICKNAME";
    const FontSize edit_fs = edit_sel ? FontSize::BodyBold : FontSize::Body;
    const int32_t edit_tw = font.measure_text(edit_lbl, edit_fs);
    font.draw_text(canvas, 104 + sx + (496 - edit_tw) / 2, 282, edit_lbl, edit_fs,
                   edit_sel ? theme::kBgAbyss : theme::kTextPrimary);

    canvas.fill_rect(104 + sx, 342, 496, 1, theme::kGlassBorder);

    auto kv = [&](int32_t y, const char* k, const char* v, uint32_t vc) {
        font.draw_text(canvas, 108 + sx, y, k, FontSize::Caption, theme::kTextSecondary);
        font.draw_text(canvas, 108 + sx, y + 24, v, FontSize::Body, vc);
    };
    kv(368, "Virtual PSP MAC Address", "02:P5:50:13:60:01", theme::kTextPrimary);
    kv(446, "Ad-Hoc Channel", "Auto (Channel 1)", theme::kTextPrimary);
    kv(524, "PS5 Network Stack", "libSceNet + libSceNetCtl Verified", theme::kAccentEmerald);
    kv(602, "Interop Protocol", "Local LAN + PRO Ad-Hoc (PPSSPP / PSP)", theme::kAccentCyan);

    canvas.fill_rounded_rect(104 + sx, 704, 496, 142, 16, rgba(16, 17, 25, 195));
    canvas.stroke_rounded_rect(104 + sx, 704, 496, 142, 16, 1, with_alpha(theme::kAccentViolet, 120u));
    font.draw_text(canvas, 128 + sx, 728, "LOCAL CO-OP (ROADMAP)", FontSize::Caption, theme::kAccentViolet);
    font.draw_text(canvas, 128 + sx, 760, "2-Controller split-screen local", FontSize::Caption, theme::kTextSecondary);
    font.draw_text(canvas, 128 + sx, 786, "multiplayer planned after NET-2.", FontSize::Caption, theme::kTextSecondary);

    // Right Frosted Panel: Ad-Hoc Lobbies
    canvas.draw_drop_shadow(664 + sx, 128, 1184, 842, 22, 16, 118u);
    canvas.fill_frosted_glass(664 + sx, 128, 1184, 842, 22, rgba(12, 14, 22, 188), 60u);
    canvas.stroke_rounded_rect(664 + sx, 128, 1184, 842, 22, mp_focus_ == 0u ? 2 : 1,
                               mp_focus_ == 0u ? with_alpha(theme::kAccentViolet, 210u) : theme::kGlassBorder);

    font.draw_icon(canvas, 700 + sx, 158, UiIcon::Globe, FontSize::Heading, theme::kAccentViolet);
    font.draw_text_shadow(canvas, 742 + sx, 156, "AD-HOC PRO LOBBIES", FontSize::Heading, theme::kTextPrimary);

    canvas.fill_pill(1348 + sx, 152, 210, 40, mp_mode_ == 0u ? theme::kAccentViolet : theme::kGlassElevated);
    font.draw_text(canvas, 1388 + sx, 162, "LOCAL LAN", FontSize::BodyBold, mp_mode_ == 0u ? theme::kBgAbyss : theme::kTextSecondary);
    canvas.fill_pill(1574 + sx, 152, 236, 40, mp_mode_ == 1u ? theme::kAccentViolet : theme::kGlassElevated);
    font.draw_text(canvas, 1612 + sx, 162, "ONLINE PRO", FontSize::BodyBold, mp_mode_ == 1u ? theme::kBgAbyss : theme::kTextSecondary);

    canvas.fill_rect(700 + sx, 212, 1112, 1, theme::kGlassBorder);
    const char* mode_desc = (mp_mode_ == 0u)
                                ? "Zero-config home Wi-Fi / LAN room discovery between PS5s & PPSSPP"
                                : "Connect to open PRO Ad-Hoc relay servers (e.g. socom.cc:27312)";
    font.draw_text(canvas, 700 + sx, 240, mode_desc, FontSize::Body, theme::kTextSecondary);

    canvas.fill_rounded_rect(700 + sx, 304, 1112, 360, 18, rgba(10, 11, 17, 190));
    canvas.stroke_rounded_rect(700 + sx, 304, 1112, 360, 18, 1, theme::kGlassBorder);
    font.draw_text_shadow(canvas, 740 + sx, 354, "Ad-Hoc Lobby Engine Ready", FontSize::Heading, theme::kTextPrimary);
    font.draw_text(canvas, 740 + sx, 404, "Games auto-match by DISC_ID when you enter an in-game Ad-Hoc lobby.", FontSize::Body, theme::kTextSecondary);
    font.draw_text(canvas, 740 + sx, 452, "Active Player Profile persists across reboots via /download0/config/shell_settings.bin", FontSize::Caption, theme::kAccentEmerald);
    font.draw_text(canvas, 740 + sx, 488, "Next network phases: NET-1 (libSceNet + sceNetAdhoc) -> NET-2 (LAN UDP & PRO Relay).", FontSize::Caption, theme::kAccentCyan);

    int32_t bx = 76;
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Cross, "Select");
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Square, "Edit Nickname");
    (void)font.draw_keycap_badge(canvas, bx, 1008, "L1/R1", "Switch Hub");
}

void UiShell::draw_dualsense_diagram(UiCanvas& canvas,
                                     const UiFontAtlas& font,
                                     int32_t x,
                                     int32_t y,
                                     int32_t w,
                                     int32_t h) const noexcept {
    canvas.fill_rounded_rect(x, y, w, h, 18, rgba(10, 12, 19, 194));
    canvas.stroke_rounded_rect(x, y, w, h, 18, 1, with_alpha(theme::kAccentCyan, 100u));
    font.draw_icon(canvas, x + 22, y + 16, UiIcon::Controller, FontSize::Body, theme::kAccentCyan);
    font.draw_text(canvas, x + 56, y + 16, "LIVE DUALSENSE INPUT TESTER", FontSize::BodyBold, theme::kTextPrimary);

    const uint32_t b = diag_.pad_buttons;
    const int32_t cx = x + w / 2;
    const int32_t cy = y + h / 2 + 16;

    // Trigger analog meters (L2 left, R2 right)
    auto draw_trig = [&](int32_t tx, const char* lbl, uint8_t val, bool l1_held, const char* l1_lbl) {
        canvas.fill_rounded_rect(tx, y + 60, 160, 26, 8, l1_held ? theme::kAccentCyan : rgba(24, 28, 42, 220));
        font.draw_text(canvas, tx + 64, y + 65, l1_lbl, FontSize::Caption, l1_held ? theme::kBgAbyss : theme::kTextSecondary);
        canvas.fill_rounded_rect(tx, y + 94, 160, 16, 6, rgba(20, 24, 34, 220));
        const int32_t fw = (static_cast<int32_t>(val) * 156) / 255;
        if (fw > 2) canvas.fill_rounded_rect(tx + 2, y + 96, fw, 12, 4, theme::kAccentAmber);
        font.draw_text(canvas, tx + 168, y + 94, lbl, FontSize::Caption, theme::kTextMuted);
    };
    draw_trig(x + 48, "L2", diag_.pad_l2, (b & platform::kPadL1) != 0u, "L1");
    draw_trig(x + w - 248, "R2", diag_.pad_r2, (b & platform::kPadR1) != 0u, "R1");

    // Touchpad center slab
    const bool tp = (b & platform::kPadTouchPad) != 0u;
    canvas.fill_rounded_rect(cx - 88, y + 64, 176, 64, 14, tp ? theme::kAccentAmber : rgba(20, 24, 36, 220));
    canvas.stroke_rounded_rect(cx - 88, y + 64, 176, 64, 14, 1, with_alpha(theme::kAccentCyan, 120u));
    font.draw_text(canvas, cx - 44, y + 88, "TOUCHPAD", FontSize::Caption, tp ? theme::kBgAbyss : theme::kTextSecondary);

    // D-Pad (left cluster)
    const int32_t dpx = x + 132;
    const int32_t dpy = cy + 6;
    auto dbtn = [&](int32_t bx, int32_t by, bool on) {
        canvas.fill_rounded_rect(bx, by, 34, 34, 8, on ? theme::kAccentAmber : rgba(26, 30, 44, 220));
        canvas.stroke_rounded_rect(bx, by, 34, 34, 8, 1, theme::kGlassBorder);
    };
    dbtn(dpx - 17, dpy - 52, (b & platform::kPadUp) != 0u);
    dbtn(dpx - 17, dpy + 18, (b & platform::kPadDown) != 0u);
    dbtn(dpx - 52, dpy - 17, (b & platform::kPadLeft) != 0u);
    dbtn(dpx + 18, dpy - 17, (b & platform::kPadRight) != 0u);

    // Face Buttons (right cluster)
    const int32_t fpx = x + w - 132;
    const int32_t fpy = cy + 6;
    auto fbtn = [&](float fx, float fy, UiIcon ic, uint32_t col, bool on) {
        canvas.fill_circle(fx, fy, 19.0f, on ? col : rgba(24, 28, 42, 230));
        canvas.stroke_rounded_rect(static_cast<int32_t>(fx) - 19, static_cast<int32_t>(fy) - 19, 38, 38, 19, 1, with_alpha(col, 170u));
        const int32_t iw = font.icon_width(ic, FontSize::Caption);
        font.draw_icon(canvas, static_cast<int32_t>(fx) - iw / 2, static_cast<int32_t>(fy) - 8, ic, FontSize::Caption, on ? theme::kBgAbyss : col);
    };
    fbtn(static_cast<float>(fpx), static_cast<float>(fpy - 40), UiIcon::Triangle, theme::kBtnTriangle, (b & platform::kPadTriangle) != 0u);
    fbtn(static_cast<float>(fpx), static_cast<float>(fpy + 40), UiIcon::Cross, theme::kBtnCross, (b & platform::kPadCross) != 0u);
    fbtn(static_cast<float>(fpx - 40), static_cast<float>(fpy), UiIcon::Square, theme::kBtnSquare, (b & platform::kPadSquare) != 0u);
    fbtn(static_cast<float>(fpx + 40), static_cast<float>(fpy), UiIcon::Circle, theme::kBtnCircle, (b & platform::kPadCircle) != 0u);

    // Live Analog Stick Crosshairs (L3 & R3)
    auto draw_stick = [&](float scx, float scy, uint8_t sx, uint8_t sy, bool pressed, const char* lbl) {
        canvas.fill_circle(scx, scy, 44.0f, rgba(16, 19, 30, 230));
        canvas.stroke_rounded_rect(static_cast<int32_t>(scx) - 44, static_cast<int32_t>(scy) - 44, 88, 88, 44, 1,
                                   pressed ? theme::kAccentAmber : with_alpha(theme::kAccentCyan, 120u));
        const float dx = (static_cast<float>(sx) - 128.0f) * (28.0f / 128.0f);
        const float dy = (static_cast<float>(sy) - 128.0f) * (28.0f / 128.0f);
        canvas.draw_line(scx, scy, scx + dx, scy + dy, 2.5f, with_alpha(theme::kAccentCyan, 160u));
        canvas.fill_circle(scx + dx, scy + dy, 12.0f, pressed ? theme::kAccentAmber : theme::kAccentCyan);
        font.draw_text(canvas, static_cast<int32_t>(scx) - 10, static_cast<int32_t>(scy) + 50, lbl, FontSize::Caption, theme::kTextMuted);
    };
    draw_stick(static_cast<float>(cx - 106), static_cast<float>(cy + 34), diag_.pad_lx, diag_.pad_ly, (b & platform::kPadL3) != 0u, "L3");
    draw_stick(static_cast<float>(cx + 106), static_cast<float>(cy + 34), diag_.pad_rx, diag_.pad_ry, (b & platform::kPadR3) != 0u, "R3");
}

void UiShell::draw_system_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const int32_t sx = static_cast<int32_t>(hub_slide_offset_.value);

    // Left Category Rail (6 Categories)
    canvas.draw_drop_shadow(72 + sx, 128, 448, 842, 22, 16, 118u);
    canvas.fill_frosted_glass(72 + sx, 128, 448, 842, 22, rgba(12, 14, 22, 188), 60u);
    canvas.stroke_rounded_rect(72 + sx, 128, 448, 842, 22, !sys_focus_right_ ? 2 : 1,
                               !sys_focus_right_ ? theme::kAccentCyan : theme::kGlassBorder);

    const char* cats[6] = {
        "Appearance & Theme",
        "Display & Shaders",
        "Audio & Soundscape",
        "DualSense Pro",
        "Storage & Backup",
        "System & Diagnostics",
    };
    const UiIcon cat_icons[6] = {
        UiIcon::Sparkles,
        UiIcon::Sliders,
        UiIcon::Volume,
        UiIcon::Controller,
        UiIcon::Folder,
        UiIcon::Gear,
    };
    for (uint8_t c = 0u; c < 6u; ++c) {
        const int32_t cy = 166 + static_cast<int32_t>(c) * 86;
        const bool sel = (c == sys_category_);
        canvas.fill_rounded_rect(98 + sx, cy, 396, 68, 14, sel ? rgba(18, 34, 46, 232) : rgba(10, 11, 17, 140));
        if (sel) {
            canvas.fill_pill(98 + sx, cy + 12, 5, 44, theme::kAccentCyan);
        }
        font.draw_icon(canvas, 118 + sx, cy + 23, cat_icons[c], FontSize::Body, sel ? theme::kAccentCyan : theme::kTextMuted);
        font.draw_text(canvas, 152 + sx, cy + 22, cats[c], sel ? FontSize::BodyBold : FontSize::Body, sel ? theme::kTextPrimary : theme::kTextSecondary);
    }

    // Right Frosted Details Panel
    canvas.draw_drop_shadow(552 + sx, 128, 1296, 842, 22, 16, 118u);
    canvas.fill_frosted_glass(552 + sx, 128, 1296, 842, 22, rgba(12, 14, 22, 188), 60u);
    canvas.stroke_rounded_rect(552 + sx, 128, 1296, 842, 22, sys_focus_right_ ? 2 : 1,
                               sys_focus_right_ ? theme::kAccentCyan : theme::kGlassBorder);

    font.draw_icon(canvas, 594 + sx, 160, cat_icons[sys_category_], FontSize::Heading, theme::kAccentCyan);
    font.draw_text_shadow(canvas, 636 + sx, 158, cats[sys_category_], FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(594 + sx, 204, 1212, 1, theme::kGlassBorder);

    auto draw_setting_row = [&](uint8_t idx, const char* name, const char* val) {
        const int32_t ry = 230 + static_cast<int32_t>(idx) * 96;
        const bool sel = sys_focus_right_ && (sys_item_ == idx);
        canvas.fill_rounded_rect(594 + sx, ry, 1212, 80, 14, sel ? theme::kGlassFocus : rgba(10, 11, 17, 178));
        if (sel) canvas.stroke_rounded_rect(594 + sx, ry, 1212, 80, 14, 2, theme::kAccentAmber);
        font.draw_text(canvas, 624 + sx, ry + 28, name, sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary);
        char vbuf[64];
        std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", val);
        const int32_t vw = font.measure_text(vbuf, sel ? FontSize::BodyBold : FontSize::Body);
        font.draw_text(canvas, 1776 + sx - vw, ry + 28, vbuf, sel ? FontSize::BodyBold : FontSize::Body,
                       sel ? theme::kAccentGold : theme::kAccentCyan);
    };

    if (sys_category_ == 0u) {
        draw_setting_row(0u, "Console OS Theme & Accent Mode", theme_preset_label(settings_.theme_preset));
        draw_setting_row(1u, "RDNA2 Frosted-Glass Backdrop Blur", settings_.frosted_glass ? "Enabled (Hardware GPU)" : "Off (Fast Matte)");
        draw_setting_row(2u, "Animated Dual-Tone Aurora Waves", settings_.show_waves ? "On (60 fps)" : "Off");
        draw_setting_row(3u, "Fast Boot Splash", settings_.fast_boot ? "Fast (0.3s)" : "Cinematic (0.8s)");
    } else if (sys_category_ == 1u) {
        draw_setting_row(0u, "Default Internal Resolution", render_mode_long(settings_.default_render_mode));
        draw_setting_row(1u, "Default Presentation Shader", display_shader_long(settings_.default_display_shader));
        draw_setting_row(2u, "Default Display Zoom", settings_.default_fullscreen_4x ? "4X Fullscreen (1080p)" : "3X Centered + HUD");
        draw_setting_row(3u, "Default Performance HUD", perf_hud_label(settings_.default_perf_hud_mode));
    } else if (sys_category_ == 2u) {
        draw_setting_row(0u, "Default Audio Filter", audio_filter_name(settings_.default_audio_filter));
        draw_setting_row(1u, "Console UI Sound Effects", settings_.sfx_enabled ? "On (Spatial Stereo)" : "Off");
        draw_setting_row(2u, "Hover Game Music (SND0.AT3)", settings_.hover_music_enabled ? "On" : "Off");
    } else if (sys_category_ == 3u) {
        draw_setting_row(0u, "Default Right-Stick Camera", rstick_label(settings_.default_right_stick_mode));
        char rbuf[24];
        std::snprintf(rbuf, sizeof(rbuf), "%u%%", static_cast<unsigned>(settings_.default_rumble_strength));
        draw_setting_row(1u, "Default DualSense SFX Rumble", rbuf);
        draw_setting_row(2u, "Menu Micro-Haptic Detents", settings_.ui_haptics_enabled ? "On" : "Off");
        // Live interactive DualSense visual diagram right underneath!
        draw_dualsense_diagram(canvas, font, 594 + sx, 540, 1212, 392);
    } else if (sys_category_ == 4u) {
        draw_setting_row(0u, "Export Saves & Per-Game Configs", "Press X to Backup");
        draw_setting_row(1u, "Import Saves & Configs from USB", "Press X to Restore");
        draw_setting_row(2u, "Rescan ISO / Homebrew Library", "Press X to Scan");
        char st_summary[128];
        std::snprintf(st_summary, sizeof(st_summary),
                      "Indexed Library: %zu titles   |   Memory Card Saves: %zu   |   Screenshots: %zu",
                      game_count_, save_count_, screenshot_count_);
        font.draw_text(canvas, 610 + sx, 560, st_summary, FontSize::Body, theme::kTextSecondary);
    } else {
        char line1[128], line2[128], line3[128], line4[128];
        std::snprintf(line1, sizeof(line1),
                      "Self-Test:  DMEM=%s  MIR=%s  CPU=%s  VFPU=%s  LDR=%s  GE=%s  [%s]",
                      diag_.memory_ready ? "OK" : "NO", diag_.mirror_ok ? "OK" : "NO",
                      diag_.cpu_ok ? "OK" : "NO", diag_.fpu_vfpu_ok ? "OK" : "NO",
                      diag_.loader_ok ? "OK" : "NO", diag_.hle_ge_ok ? "OK" : "NO",
                      diag_.self_test_passed() ? "PASS" : "FAIL");
        std::snprintf(line2, sizeof(line2),
                      "Runtime:  PS5 FW 13.60 (PPSA99201)   Zen 2 Worker Lanes: %u   Bus Faults: %llu",
                      diag_.worker_lanes, static_cast<unsigned long long>(diag_.bus_faults));
        std::snprintf(line3, sizeof(line3),
                      "Audio:  %s (48 kHz S16 Stereo, Catmull-Rom Cubic + Soft Limiter)",
                      diag_.audio_ready ? "Active" : "Offline");
        std::snprintf(line4, sizeof(line4),
                      "DualSense Live:  Connected=%s   BTN=0x%06X   L=(%u,%u)   R=(%u,%u)",
                      diag_.pad_connected ? "YES" : "WAIT", diag_.pad_buttons,
                      diag_.pad_lx, diag_.pad_ly, diag_.pad_rx, diag_.pad_ry);

        canvas.fill_rounded_rect(594 + sx, 234, 1212, 410, 16, rgba(10, 11, 17, 190));
        canvas.stroke_rounded_rect(594 + sx, 234, 1212, 410, 16, 1, theme::kGlassBorder);
        font.draw_text(canvas, 626 + sx, 270, line1, FontSize::Body, diag_.self_test_passed() ? theme::kAccentEmerald : theme::kAccentRose);
        font.draw_text(canvas, 626 + sx, 328, line2, FontSize::Body, theme::kTextPrimary);
        font.draw_text(canvas, 626 + sx, 386, line3, FontSize::Body, theme::kTextSecondary);
        font.draw_text(canvas, 626 + sx, 444, line4, FontSize::Body, theme::kAccentCyan);
        char gpu_line[224];
        std::snprintf(gpu_line, sizeof(gpu_line), "GPU Pipeline:  %s",
                      diag_.gpu_probe_summary[0] ? diag_.gpu_probe_summary : "RDNA2 gfx1013 Ready");
        font.draw_text_ellipsis(canvas, 626 + sx, 504, 1148, gpu_line, FontSize::Body, theme::kAccentGold, false);
        font.draw_text(canvas, 626 + sx, 578, "Persistent Storage: /download0  (Atomic Fsync + CRC32 Configs & Stats)", FontSize::Caption, theme::kTextMuted);
    }

    int32_t bx = 76;
    bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Cross, sys_focus_right_ ? "Change" : "Edit Category");
    if (sys_focus_right_) {
        bx += font.draw_face_badge(canvas, bx, 1008, UiIcon::Circle, "Categories");
    }
    (void)font.draw_keycap_badge(canvas, bx, 1008, "L1/R1", "Switch Hub");
}

void UiShell::draw_osk_modal(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    canvas.fill_rect(0, 0, 1920, 1080, rgba(4, 5, 10, 175));
    constexpr int32_t kW = 920;
    constexpr int32_t kH = 520;
    constexpr int32_t kX = (1920 - kW) / 2;
    constexpr int32_t kY = (1080 - kH) / 2;

    canvas.draw_drop_shadow(kX, kY, kW, kH, 26, 22, 160u);
    canvas.fill_frosted_glass(kX, kY, kW, kH, 26, rgba(13, 15, 24, 212), 64u);
    canvas.stroke_rounded_rect(kX, kY, kW, kH, 26, 2, theme::kAccentViolet);

    font.draw_text(canvas, kX + 36, kY + 28, "EDIT PLAYER NICKNAME", FontSize::Heading, theme::kTextPrimary);

    // Input preview box with blinking cursor
    canvas.fill_rounded_rect(kX + 36, kY + 80, kW - 72, 62, 14, rgba(8, 10, 16, 230));
    canvas.stroke_rounded_rect(kX + 36, kY + 80, kW - 72, 62, 14, 1, theme::kAccentCyan);
    char preview[32];
    const bool blink = (static_cast<uint32_t>(time_sec_ * 2.5f) & 1u) == 0u;
    std::snprintf(preview, sizeof(preview), "%s%s", osk_buf_, blink ? "_" : "");
    font.draw_text(canvas, kX + 56, kY + 98, preview, FontSize::Heading, theme::kAccentGold);

    const char* const* rows = osk_upper_ ? kOskRowsUpper : kOskRowsLower;
    for (uint8_t r = 0u; r < 4u; ++r) {
        for (uint8_t c = 0u; c < 10u; ++c) {
            const int32_t kx = kX + 40 + static_cast<int32_t>(c) * 84;
            const int32_t ky = kY + 168 + static_cast<int32_t>(r) * 72;
            const bool sel = (r == osk_row_ && c == osk_col_);
            const char ch = rows[r][c];
            uint32_t fill = sel ? theme::kAccentViolet : rgba(22, 25, 38, 210);
            if (ch == '+') fill = sel ? theme::kAccentEmerald : rgba(20, 44, 34, 210);
            canvas.fill_rounded_rect(kx, ky, 76, 60, 12, fill);
            if (sel) canvas.stroke_rounded_rect(kx - 2, ky - 2, 80, 64, 14, 2, theme::kTextPrimary);

            const char* lbl = nullptr;
            char one[2]{ch, '\0'};
            if (ch == '<') lbl = "DEL";
            else if (ch == '+') lbl = "OK";
            else lbl = one;
            const int32_t tw = font.measure_text(lbl, FontSize::BodyBold);
            font.draw_text(canvas, kx + (76 - tw) / 2, ky + 19, lbl, FontSize::BodyBold,
                           sel ? theme::kBgAbyss : theme::kTextPrimary);
        }
    }

    int32_t bx = kX + 36;
    bx += font.draw_face_badge(canvas, bx, kY + kH - 44, UiIcon::Cross, "Type");
    bx += font.draw_face_badge(canvas, bx, kY + kH - 44, UiIcon::Square, "Backspace");
    bx += font.draw_face_badge(canvas, bx, kY + kH - 44, UiIcon::Triangle, osk_upper_ ? "Lowercase" : "Uppercase");
    bx += font.draw_keycap_badge(canvas, bx, kY + kH - 44, "OPT", "Save");
    (void)font.draw_face_badge(canvas, bx, kY + kH - 44, UiIcon::Circle, "Cancel");
}

void UiShell::draw_screenshot_lightbox(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    canvas.fill_rect(0, 0, 1920, 1080, rgba(4, 5, 10, 232));
    if (selected_shot_ >= screenshot_count_) return;
    const auto& s = screenshots_[selected_shot_];
    if (s.thumb_rgba && s.thumb_w > 0u) {
        canvas.draw_drop_shadow(160, 90, 1600, 900, 20, 24, 160u);
        canvas.blit_image_rounded(160, 90, 1600, 900, s.thumb_rgba, s.thumb_w, s.thumb_h, 20);
        canvas.stroke_rounded_rect(160, 90, 1600, 900, 20, 2, with_alpha(theme::kAccentCyan, 160u));
    }
    font.draw_text_shadow(canvas, 176, 40, s.label, FontSize::Heading, theme::kTextPrimary);
    int32_t bx = 176;
    bx += font.draw_face_badge(canvas, bx, 1014, UiIcon::Circle, "Close");
    bx += font.draw_keycap_badge(canvas, bx, 1014, "L1/R1", "Prev / Next");
    (void)font.draw_face_badge(canvas, bx, 1014, UiIcon::Triangle, "Delete");
}

void UiShell::draw_toast(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    if (!toast_active_ || toast_slide_.value <= 0.01f) return;
    const float t = clamp_01(toast_slide_.value);
    constexpr int32_t kTW = 528;
    constexpr int32_t kTH = 84;
    const int32_t tx = 1920 - static_cast<int32_t>(static_cast<float>(kTW + 48) * t);
    constexpr int32_t ty = 104;

    canvas.draw_drop_shadow(tx, ty, kTW, kTH, 18, 16, 140u);
    canvas.fill_frosted_glass(tx, ty, kTW, kTH, 18, rgba(16, 18, 28, 206), 60u);
    canvas.stroke_rounded_rect(tx, ty, kTW, kTH, 18, 1, with_alpha(toast_accent_, 185u));
    canvas.fill_pill(tx + 12, ty + 14, 5, kTH - 28, toast_accent_);
    font.draw_text_ellipsis(canvas, tx + 30, ty + 16, kTW - 48, toast_title_, FontSize::BodyBold, theme::kTextPrimary, false);
    font.draw_text_ellipsis(canvas, tx + 30, ty + 48, kTW - 48, toast_sub_, FontSize::Caption, theme::kTextSecondary, false);
}

uint8_t UiShell::pic_fade_u8() const noexcept {
    return static_cast<uint8_t>(clamp_01(pic_fade_) * 255.0f + 0.5f);
}

void UiShell::draw_boot_splash(UiCanvas& canvas, const UiFontAtlas& font, bool backdrop_prerendered) const noexcept {
    if (!backdrop_prerendered) {
        canvas.draw_xmb_backdrop_parallel(time_sec_, nullptr, 0u, 0u, nullptr, 0u, 0u, 255u, true,
                                          active_accent1_rgb(), active_accent2_rgb());
    }
    const float total_f = settings_.fast_boot ? 20.0f : 46.0f;
    const float progress = 1.0f - (static_cast<float>(boot_frames_) / total_f);
    const float alpha_f = (progress < 0.7f) ? clamp_01(progress / 0.35f) : clamp_01((1.0f - progress) / 0.3f);
    const uint8_t a = static_cast<uint8_t>(alpha_f * 255.0f);

    // Sculpted Obsidian Emblem Card with outer bloom & diagonal specular light sweep
    constexpr int32_t kEW = 600;
    constexpr int32_t kEH = 224;
    constexpr int32_t kEX = (1920 - kEW) / 2;
    constexpr int32_t kEY = (1080 - kEH) / 2;
    canvas.draw_focus_glow(kEX, kEY, kEW, kEH, 32, theme::kAccentAmber, alpha_f * 0.65f);
    canvas.draw_drop_shadow(kEX, kEY, kEW, kEH, 32, 24, static_cast<uint8_t>((a * 140u) / 255u));
    canvas.fill_frosted_glass(kEX, kEY, kEW, kEH, 32, with_alpha(theme::kObsidianDock, static_cast<uint8_t>((a * 210u) / 255u)), static_cast<uint8_t>((a * 72u) / 255u));
    canvas.draw_specular_sweep(kEX, kEY, kEW, kEH, 32, progress, static_cast<uint8_t>((a * 96u) / 255u));
    canvas.stroke_rounded_rect(kEX, kEY, kEW, kEH, 32, 2, with_alpha(theme::kAccentAmber, static_cast<uint8_t>((a * 195u) / 255u)));
    canvas.fill_pill(kEX + 130, kEY + 26, 160, 4, with_alpha(theme::kAccentAmber, a));
    canvas.fill_pill(kEX + 310, kEY + 26, 160, 4, with_alpha(theme::kAccentCyan, a));

    const char* brand = "P5PSP";
    const char* sub = "OBSIDIAN RDNA2 CONSOLE OS";
    const int32_t bw = font.measure_text(brand, FontSize::Display);
    const int32_t sw = font.measure_text(sub, FontSize::BodyBold);
    font.draw_text_shadow(canvas, (1920 - bw) / 2, kEY + 64, brand, FontSize::Display, with_alpha(theme::kTextPrimary, a));
    font.draw_text_shadow(canvas, (1920 - sw) / 2, kEY + 148, sub, FontSize::BodyBold, with_alpha(theme::kAccentGold, a));
}

void UiShell::render(UiCanvas& canvas,
                     const UiFontAtlas& font,
                     const UiSoundscape* sfx,
                     bool backdrop_prerendered) const noexcept {
    if (boot_frames_ > 0u) {
        draw_boot_splash(canvas, font, backdrop_prerendered);
        return;
    }

    if (!backdrop_prerendered) {
        const bool show_pic = (hub_ == ConsoleHub::Games);
        const uint8_t fade_u8 = pic_fade_u8();
        canvas.draw_xmb_backdrop_parallel(time_sec_,
                                          show_pic ? pic_curr_ : nullptr,
                                          show_pic ? pic_curr_w_ : 0u,
                                          show_pic ? pic_curr_h_ : 0u,
                                          show_pic ? pic_prev_ : nullptr,
                                          show_pic ? pic_prev_w_ : 0u,
                                          show_pic ? pic_prev_h_ : 0u,
                                          fade_u8,
                                          settings_.show_waves,
                                          active_accent1_rgb(),
                                          active_accent2_rgb(),
                                          cam_zoom(),
                                          cam_pan_x());
    }

    switch (hub_) {
        case ConsoleHub::Games:       draw_games_hub(canvas, font, sfx); break;
        case ConsoleHub::Saves:       draw_saves_hub(canvas, font); break;
        case ConsoleHub::Multiplayer: draw_multiplayer_hub(canvas, font); break;
        case ConsoleHub::System:      draw_system_hub(canvas, font); break;
        default: break;
    }

    // Draw floating Top Bar over content so it anchors cleanly during Game Hub & Grid transitions
    if (!lightbox_open_) {
        draw_top_bar(canvas, font);
    }

    if (osk_open_) {
        draw_osk_modal(canvas, font);
    }
    if (lightbox_open_) {
        draw_screenshot_lightbox(canvas, font);
    }
    draw_toast(canvas, font);
}

}  // namespace p5psp::ui
