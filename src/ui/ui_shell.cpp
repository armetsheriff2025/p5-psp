#include "ui/ui_shell.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace p5psp::ui {

namespace {

const char* render_mode_short(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "HD 2X";
        case 2u: return "1X";
        case 3u: return "HD 4X";
        default: return "HD 4X";
    }
}

const char* display_shader_long(uint8_t s) noexcept {
    switch (s) {
        case 1u: return "Crisp Sharp Pixel";
        case 2u: return "PSP LCD Grid";
        case 3u: return "CRT Scanlines";
        default: return "Clean Bilinear";
    }
}

const char* perf_hud_label(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "Compact FPS";
        case 2u: return "Full Telemetry";
        default: return "Off";
    }
}

const char* theme_preset_label(uint8_t p) noexcept {
    switch (p) {
        case 1u: return "PlayStation Blue";
        case 2u: return "Cool Platinum";
        case 3u: return "Pure OLED Dark";
        default: return "Adaptive Key-Art";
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
        case LibraryFilter::Recent:    return "Recent";
        case LibraryFilter::Favorites: return "Favorites";
        case LibraryFilter::Retail:    return "Retail";
        case LibraryFilter::Homebrew:  return "Homebrew";
        default:                       return "All";
    }
}

void format_playtime(uint32_t secs, char* out, size_t cap) noexcept {
    if (secs < 60u) {
        std::snprintf(out, cap, secs == 0u ? "0m" : "< 1m");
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

// Clean title-case PlayStation 5 top-bar tabs (5 tabs matching PS5 Home layout)
constexpr const char* kHubNames[5] = {"My games", "Media", "Library", "Network", "Settings"};

struct HubTabSlot {
    int32_t center_x;
    int32_t bar_w;
};
constexpr HubTabSlot kHubSlots[5] = {
    {620, 48},
    {784, 42},
    {948, 44},
    {1112, 46},
    {1276, 46},
};

bool contains_icase(const char* haystack, const char* needle) noexcept {
    if (!needle || needle[0] == '\0') return true;
    if (!haystack || haystack[0] == '\0') return false;
    auto lower = [](char c) noexcept -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
    };
    const size_t nlen = std::strlen(needle);
    for (size_t i = 0u; haystack[i] != '\0'; ++i) {
        size_t j = 0u;
        while (j < nlen && haystack[i + j] != '\0' && lower(haystack[i + j]) == lower(needle[j])) {
            ++j;
        }
        if (j == nlen) return true;
    }
    return false;
}

constexpr uint8_t kOptionsRootCount = 9u;
constexpr uint8_t kOptionsGameCfgCount = 5u;
constexpr uint8_t kOptionsConsoleCfgCount = 8u;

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

void draw_bottom_hw_status(UiCanvas& canvas,
                           const UiFontAtlas& font,
                           bool pad_connected,
                           uint8_t battery_bars,
                           bool is_charging) noexcept {
    const uint32_t pad_col = pad_connected ? rgba(235, 240, 248, 224) : theme::kTextMuted;
    const int32_t bat_w = 34;
    const int32_t bat_h = 18;
    const int32_t bat_x = 1824 - bat_w;
    const int32_t bat_y = 1005;
    const int32_t pad_w = font.icon_width(UiIcon::Controller, FontSize::Heading);
    const int32_t pad_x = bat_x - 20 - pad_w;
    font.draw_icon(canvas, pad_x, 999, UiIcon::Controller, FontSize::Heading, pad_col);

    // Dynamic DualSense Battery icon (outline + terminal nub + 0..3 live charge bars + charging accent)
    const uint32_t outline_col = pad_connected
                                     ? (is_charging ? theme::kAccentEmerald : rgba(235, 240, 248, 224))
                                     : theme::kTextMuted;
    canvas.stroke_rounded_rect(bat_x, bat_y, bat_w - 4, bat_h, 4, 2, outline_col);
    canvas.fill_rect(bat_x + bat_w - 3, bat_y + 5, 3, 8, outline_col);
    const uint8_t bars = pad_connected ? std::min<uint8_t>(battery_bars, 3u) : 0u;
    const uint32_t bar_col = is_charging ? theme::kAccentEmerald
                           : (bars <= 1u) ? theme::kAccentRose
                                          : rgba(235, 240, 248, 232);
    for (uint8_t b = 0u; b < bars; ++b) {
        canvas.fill_rect(bat_x + 4 + static_cast<int32_t>(b) * 8, bat_y + 4, 6, bat_h - 8, bar_col);
    }
    if (is_charging && pad_connected) {
        // Subtle green charging dot next to controller icon
        canvas.fill_circle(static_cast<float>(bat_x - 8), static_cast<float>(bat_y + 9), 3.0f, theme::kAccentEmerald);
    }
}

void draw_fallback_cover_tile(UiCanvas& canvas,
                              const UiFontAtlas& font,
                              int32_t x,
                              int32_t y,
                              int32_t sz,
                              int32_t rad,
                              const ShellGameItem& g,
                              bool is_focused) noexcept {
    canvas.fill_rounded_rect(x, y, sz, sz, rad, is_focused ? rgba(24, 29, 42, 244) : rgba(18, 22, 32, 236));
    canvas.set_scissor(x, y, sz, sz);
    canvas.fill_circle(static_cast<float>(x + sz / 2),
                       static_cast<float>(y + sz * 4 / 10),
                       static_cast<float>(sz) * 0.22f,
                       rgba(255, 255, 255, is_focused ? 18 : 11));
    const UiIcon emblem = g.is_builtin ? UiIcon::Sparkles : UiIcon::Controller;
    const FontSize ic_sz = (sz >= 320) ? FontSize::Hero : FontSize::Heading;
    const int32_t iw = font.icon_width(emblem, ic_sz);
    font.draw_icon(canvas,
                   x + (sz - iw) / 2,
                   y + (sz * 4 / 10) - font.line_height(ic_sz) / 2,
                   emblem,
                   ic_sz,
                   rgba(235, 242, 255, is_focused ? 210 : 150));

    const FontSize title_fs = (sz >= 320) ? FontSize::Heading : FontSize::BodyBold;
    font.draw_text_ellipsis(canvas,
                            x + 22,
                            y + sz - (sz >= 320 ? 64 : 52),
                            sz - 44,
                            g.title,
                            title_fs,
                            theme::kTextPrimary,
                            true);
    if (g.disc_id[0] != '\0') {
        font.draw_text(canvas,
                       x + 22,
                       y + sz - 28,
                       g.disc_id,
                       FontSize::Caption,
                       rgba(188, 196, 210, 175));
    }
    canvas.reset_scissor();
}

}  // namespace

void ShellSettings::from_profile(const core::ShellProfileConfig& p) noexcept {
    // Always enforce maximum HD 4X resolution & fullscreen output.
    default_render_mode = 3u;
    default_fullscreen_4x = 1u;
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
    std::snprintf(player_nickname, sizeof(player_nickname), "%s", p.player_nickname[0] ? p.player_nickname : "Player");
}

void ShellSettings::to_profile(core::ShellProfileConfig& out) const noexcept {
    out = core::ShellProfileConfig{};
    out.default_render_mode = 3u;
    out.default_fullscreen_4x = 1u;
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
    std::snprintf(out.player_nickname, sizeof(out.player_nickname), "%s", player_nickname[0] ? player_nickname : "Player");
}

void UiShell::init(const ShellSettings& settings, bool play_boot_splash) noexcept {
    settings_ = settings;
    settings_.default_render_mode = 3u;
    settings_.default_fullscreen_4x = 1u;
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
    delete_armed_ = false;
    options_page_ = 0u;
    game_drawer_row_ = 0u;
    tab_panel_open_ = false;
    debug_panel_open_ = false;
    debug_tab_ = 0u;
    debug_log_scroll_ = 0u;
    debug_hud_enabled_ = false;
    sys_category_ = 0u;
    sys_item_ = 0u;
    controller_test_active_ = false;
    controller_test_exit_hold_ = 0u;
    media_menu_idx_ = 0u;
    media_backup_row_ = 0u;
    selected_state_slot_ = 0u;
    selected_shot_ = 0u;
    lightbox_open_ = false;
    net_menu_idx_ = 0u;
    social_cursor_ = 0u;
    host_allow_cheats_ = false;
    osk_open_ = false;
    osk_search_mode_ = false;
    search_query_[0] = '\0';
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
    accent1_.snap(theme::kAccentPsBlue);
    accent2_.snap(theme::kAccentBlueSoft);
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
    tab_panel_open_ = false;
    controller_test_active_ = false;
    controller_test_exit_hold_ = 0u;
    if (hub_ == ConsoleHub::Games && filter_ != LibraryFilter::All) {
        filter_ = LibraryFilter::All;
        rebuild_filtered_list();
    }
    sync_tab_indicator(true);
    update_adaptive_accent_target();
    apply_hub_lightbar();
}

void UiShell::sync_tab_indicator(bool snap) noexcept {
    const uint32_t hi = std::min<uint32_t>(static_cast<uint32_t>(hub_), 4u);
    const float target_x = static_cast<float>(kHubSlots[hi].center_x - kHubSlots[hi].bar_w / 2);
    const float target_w = static_cast<float>(kHubSlots[hi].bar_w);
    if (snap) {
        tab_indicator_x_.snap(target_x);
        tab_indicator_w_.snap(target_w);
    } else {
        tab_indicator_x_.target = target_x;
        tab_indicator_w_.target = target_w;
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
        if (keep && search_query_[0] != '\0') {
            keep = contains_icase(g.title, search_query_) || contains_icase(g.disc_id, search_query_);
        }
        if (keep && filtered_count_ < kMaxGames) {
            filtered_indices_[filtered_count_++] = i;
        }
    }
    if (filter_ == LibraryFilter::Recent && filtered_count_ > 1u) {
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

void UiShell::set_save_states(const ShellSaveStateItem* items, size_t count) noexcept {
    for (size_t i = 0u; i < kMaxSaveStates; ++i) {
        save_states_[i] = ShellSaveStateItem{};
        save_states_[i].slot_index = static_cast<uint8_t>(i);
    }
    const size_t n = std::min(count, kMaxSaveStates);
    for (size_t i = 0u; i < n; ++i) {
        save_states_[i] = items[i];
    }
}

void UiShell::set_avatar(const uint32_t* rgba_px, uint32_t w, uint32_t h) noexcept {
    avatar_rgba_ = rgba_px;
    avatar_w_ = w;
    avatar_h_ = h;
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
    toast_frames_left_ = 210u;
    toast_slide_.target = 1.0f;
}

void UiShell::sync_selected_game_config() noexcept {
    active_game_cfg_ = core::GameConfig{};
    active_game_cfg_.render_mode = 3u;
    active_game_cfg_.fullscreen_zoom = 1u;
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
            active_game_cfg_.render_mode = 3u;
            active_game_cfg_.fullscreen_zoom = 1u;
            games_[selected_game_].has_cfg = true;
        }
    }
}

void UiShell::update_adaptive_accent_target() noexcept {
    const auto preset = static_cast<ThemePreset>(settings_.theme_preset < 4u ? settings_.theme_preset : 0u);
    uint32_t primary = theme::kAccentPsBlue;
    uint32_t secondary = theme::kAccentBlueSoft;

    if (preset == ThemePreset::Rdna2Cyan) {
        primary = rgba(196, 210, 232);
        secondary = rgba(132, 162, 212);
    } else if (preset == ThemePreset::OledStealth) {
        primary = rgba(120, 148, 224);
        secondary = rgba(96, 118, 170);
    } else if (preset == ThemePreset::AdaptiveArt && hub_ == ConsoleHub::Games) {
        uint32_t art_col = theme::kAccentPsBlue;
        if (pic_curr_ && pic_curr_w_ > 4u && pic_curr_h_ > 4u) {
            art_col = extract_art_accent(pic_curr_, pic_curr_w_, pic_curr_h_, theme::kAccentPsBlue);
        } else if (selected_game_ < game_count_ && games_[selected_game_].icon_rgba) {
            art_col = extract_art_accent(games_[selected_game_].icon_rgba,
                                         games_[selected_game_].icon_w,
                                         games_[selected_game_].icon_h,
                                         theme::kAccentPsBlue);
        }
        primary = lerp_rgba(theme::kAccentPsBlue, art_col, 96u);
        secondary = theme::kAccentBlueSoft;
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
    const float breath = 0.5f + 0.5f * core::fmath::vfpu_sin_f(time_sec_ * 0.10f);
    return 1.0f + breath * 0.032f + game_hub_scroll_.value * 0.03f;
}

float UiShell::cam_pan_x() const noexcept {
    if (hub_ != ConsoleHub::Games || !pic_curr_ || filtered_count_ <= 1u) return 0.0f;
    const float norm = (carousel_scroll_.value / static_cast<float>(filtered_count_ - 1u)) - 0.5f;
    return norm * 0.020f;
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
    (void)drawer_slide_.step_60hz(24.0f);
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
        // Stop background hover music immediately whenever we are NOT actively browsing My games!
        if (hub_ != ConsoleHub::Games || debug_panel_open_ || osk_open_ || !settings_.hover_music_enabled) {
            if (sfx->is_music_playing()) {
                sfx->stop_music();
            }
        } else {
            sfx->set_music_ducked(game_drawer_open_ || game_hub_open_ || grid_view_open_);
        }
    }

    if (boot_frames_ > 0u) {
        if (boot_frames_ == (settings_.fast_boot ? 19u : 45u) && sfx) {
            sfx->play(UiSound::Boot);
        }
        --boot_frames_;
        prev_buttons_ = pad.buttons;
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Unified D-Pad + Left Stick directional navigation with held-repeat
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

    // Modal -1: Isolated DualSense Controller Input Tester!
    // Consumes ALL controller inputs exclusively so pressing Circle, Cross, L1/R1, Options, or Touchpad
    // never closes or navigates the UI. Hold Circle continuously for 1.5s (90 frames) to exit.
    if (controller_test_active_) {
        if ((pad.buttons & platform::kPadCircle) != 0u) {
            ++controller_test_exit_hold_;
            if (controller_test_exit_hold_ >= 90u) {
                controller_test_active_ = false;
                controller_test_exit_hold_ = 0u;
                play_sfx(UiSound::OverlayClose);
            }
        } else {
            controller_test_exit_hold_ = 0u;
        }
        if (sfx) sfx->tick_60hz();
        return res;
    }

    auto commit_game_cfg = [&](const char* changed_label) {
        active_game_cfg_.render_mode = 3u;
        active_game_cfg_.fullscreen_zoom = 1u;
        if (selected_game_ < game_count_ && games_[selected_game_].disc_id[0] != '\0' &&
            !games_[selected_game_].is_builtin) {
            if (core::save_game_config(games_[selected_game_].disc_id, active_game_cfg_)) {
                games_[selected_game_].has_cfg = true;
            }
        }
        if (changed_label) {
            show_toast("Game Settings Saved", changed_label, theme::kAccentPsBlue);
        }
    };

    auto adjust_game_cfg_row = [&](uint8_t row, int dir) {
        switch (row) {
            case 0u: active_game_cfg_.display_shader = static_cast<uint8_t>((active_game_cfg_.display_shader + dir + 4) % 4); break;
            case 1u: active_game_cfg_.perf_hud_mode = static_cast<uint8_t>((active_game_cfg_.perf_hud_mode + dir + 3) % 3); break;
            case 2u: active_game_cfg_.right_stick_mode = static_cast<uint8_t>((active_game_cfg_.right_stick_mode + dir + 4) % 4); break;
            case 3u: active_game_cfg_.rumble_strength = step_rumble(active_game_cfg_.rumble_strength, dir); break;
            case 4u: active_game_cfg_.audio_filter = static_cast<uint8_t>((active_game_cfg_.audio_filter + dir + 3) % 3); break;
            default: break;
        }
        commit_game_cfg(nullptr);
    };

    auto adjust_console_cfg_row = [&](uint8_t row, int dir) {
        switch (row) {
            case 0u: settings_.default_display_shader = static_cast<uint8_t>((settings_.default_display_shader + dir + 4) % 4); break;
            case 1u: settings_.default_perf_hud_mode = static_cast<uint8_t>((settings_.default_perf_hud_mode + dir + 3) % 3); break;
            case 2u: settings_.default_audio_filter = static_cast<uint8_t>((settings_.default_audio_filter + dir + 3) % 3); break;
            case 3u: settings_.sfx_enabled = !settings_.sfx_enabled; break;
            case 4u:
                settings_.hover_music_enabled = !settings_.hover_music_enabled;
                if (!settings_.hover_music_enabled && sfx) sfx->stop_music();
                break;
            case 5u:
                settings_.default_rumble_strength = step_rumble(settings_.default_rumble_strength, dir);
                if (settings_.default_rumble_strength > 0u) {
                    platform::set_pad_vibration(static_cast<uint8_t>((settings_.default_rumble_strength * 140u) / 100u), 0u);
                }
                break;
            case 6u: settings_.ui_haptics_enabled = !settings_.ui_haptics_enabled; break;
            case 7u: settings_.fast_boot = !settings_.fast_boot; break;
            default: break;
        }
        settings_.default_render_mode = 3u;
        settings_.default_fullscreen_4x = 1u;
        persist_shell_settings();
        sync_selected_game_config();
        res.settings_changed = true;
    };

    // Modal 0: Custom Emulator Debug Panel (opened via Options -> Emulator Debug or Settings -> Debug & System)
    if (debug_panel_open_) {
        if (p_circ) {
            debug_panel_open_ = false;
            play_sfx(UiSound::OverlayClose);
        } else if (p_left || p_l1 || p_l2) {
            debug_tab_ = (debug_tab_ == 0u) ? 2u : static_cast<uint8_t>(debug_tab_ - 1u);
            debug_log_scroll_ = 0u;
            play_sfx(UiSound::Move, -0.3f);
        } else if (p_right || p_r1 || p_r2) {
            debug_tab_ = static_cast<uint8_t>((debug_tab_ + 1u) % 3u);
            debug_log_scroll_ = 0u;
            play_sfx(UiSound::Move, 0.3f);
        } else if (debug_tab_ == 2u && p_up) {
            if (debug_log_scroll_ < 48u) ++debug_log_scroll_;
            play_sfx(UiSound::Move);
        } else if (debug_tab_ == 2u && p_down) {
            if (debug_log_scroll_ > 0u) --debug_log_scroll_;
            play_sfx(UiSound::Move);
        } else if (p_cross) {
            res.action = ShellActionKind::ExportDebugReport;
            play_sfx(UiSound::Confirm);
        } else if (p_tri) {
            debug_hud_enabled_ = !debug_hud_enabled_;
            show_toast("Debug Overlay", debug_hud_enabled_ ? "Live Perf Overlay Enabled" : "Live Perf Overlay Hidden", theme::kAccentPsBlue);
            play_sfx(UiSound::Confirm);
        } else if (p_sq) {
            if (sfx) sfx->stop_music();
            platform::clear_audio_queue();
            show_toast("Audio Flushed", "Stopped hover music & cleared audio ring", theme::kAccentPsBlue);
            play_sfx(UiSound::Back);
        }
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Modal 1: On-Screen Keyboard (Nickname Editor OR Live Triangle Library Search!)
    if (osk_open_) {
        auto apply_live_search = [&]() {
            if (!osk_search_mode_) return;
            std::snprintf(search_query_, sizeof(search_query_), "%s", osk_buf_);
            rebuild_filtered_list();
            if (sfx) sfx->stop_music();
            hover_frames_ = 0u;
            snd0_requested_for_sel_ = false;
            res.need_pic1_refresh = (filtered_count_ > 0u);
            res.game_index = selected_game_;
        };
        if (p_circ) {
            osk_open_ = false;
            osk_search_mode_ = false;
            osk_hub_mode_ = false;
            osk_account_mode_ = 0u;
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
                apply_live_search();
                play_sfx(UiSound::Back);
            } else {
                play_sfx(UiSound::Bump);
            }
        } else if (p_tri) {
            osk_upper_ = !osk_upper_;
            play_sfx(UiSound::Move);
        } else if (p_cross || p_opt) {
            char ch = (osk_upper_ ? kOskRowsUpper : kOskRowsLower)[osk_row_][osk_col_];
            if (osk_hub_mode_) {
                if (ch == '_') ch = '.';
                else if (ch == '-') ch = ':';
            }
            if (p_opt || ch == '+') {
                if (osk_search_mode_) {
                    apply_live_search();
                    if (search_query_[0] != '\0') {
                        char smsg[64];
                        std::snprintf(smsg, sizeof(smsg), "\"%s\" (%zu match%s)",
                                      search_query_, filtered_count_, filtered_count_ == 1u ? "" : "es");
                        show_toast("Search Filter Applied", smsg, theme::kAccentPsBlue);
                    }
                    osk_search_mode_ = false;
                    osk_open_ = false;
                } else if (osk_hub_mode_) {
                    if (osk_buf_[0] != '\0') {
                        res.action = ShellActionKind::HubSetEndpoint;
                        std::snprintf(res.hub_endpoint, sizeof(res.hub_endpoint), "%s", osk_buf_);
                    }
                    osk_hub_mode_ = false;
                    osk_open_ = false;
                } else if (osk_account_mode_ == 1u || osk_account_mode_ == 3u) {
                    if (std::strlen(osk_buf_) >= 3u) {
                        std::snprintf(osk_auth_user_, sizeof(osk_auth_user_), "%s", osk_buf_);
                        osk_buf_[0] = '\0';
                        osk_account_mode_ = (osk_account_mode_ == 1u) ? 2u : 4u;
                        osk_upper_ = false;
                        play_sfx(UiSound::Confirm);
                        if (sfx) sfx->tick_60hz();
                        return res;
                    } else {
                        show_toast("USERNAME TOO SHORT", "Use 3-20 letters, digits, _ or -", theme::kAccentRose);
                        play_sfx(UiSound::Error);
                        if (sfx) sfx->tick_60hz();
                        return res;
                    }
                } else if (osk_account_mode_ == 2u || osk_account_mode_ == 4u) {
                    if (std::strlen(osk_buf_) >= 4u) {
                        res.action = (osk_account_mode_ == 2u) ? ShellActionKind::HubAuthLogin
                                                               : ShellActionKind::HubAuthRegister;
                        std::snprintf(res.auth_username, sizeof(res.auth_username), "%s", osk_auth_user_);
                        std::snprintf(res.auth_password, sizeof(res.auth_password), "%s", osk_buf_);
                        osk_account_mode_ = 0u;
                        osk_open_ = false;
                    } else {
                        show_toast("PASSWORD TOO SHORT", "Use at least 4 characters", theme::kAccentRose);
                        play_sfx(UiSound::Error);
                        if (sfx) sfx->tick_60hz();
                        return res;
                    }
                } else if (osk_account_mode_ == 5u) {
                    if (std::strlen(osk_buf_) >= 3u) {
                        res.action = ShellActionKind::HubFriendAction;
                        res.friend_action = 0u;  // send friend request
                        std::snprintf(res.social_target, sizeof(res.social_target), "%s", osk_buf_);
                        osk_account_mode_ = 0u;
                        osk_open_ = false;
                    } else {
                        show_toast("USERNAME TOO SHORT", "Enter a player's @username (3+ chars)", theme::kAccentRose);
                        play_sfx(UiSound::Error);
                        if (sfx) sfx->tick_60hz();
                        return res;
                    }
                } else if (osk_account_mode_ == 6u) {
                    if (osk_buf_[0] != '\0') {
                        res.action = ShellActionKind::HubSendChat;
                        std::snprintf(res.chat_text, sizeof(res.chat_text), "%s", osk_buf_);
                        if (hub_state_.active_room_id == 0u && social_cursor_ < hub_state_.social_count &&
                            hub_state_.social_entries[social_cursor_].status != 3u) {
                            std::snprintf(res.social_target, sizeof(res.social_target), "%s",
                                          hub_state_.social_entries[social_cursor_].username);
                        }
                    }
                    osk_account_mode_ = 0u;
                    osk_open_ = false;
                } else if (osk_buf_[0] != '\0') {
                    std::snprintf(settings_.player_nickname, sizeof(settings_.player_nickname), "%s", osk_buf_);
                    persist_shell_settings();
                    res.settings_changed = true;
                    show_toast("Profile Updated", settings_.player_nickname, theme::kAccentPsBlue);
                    osk_open_ = false;
                } else {
                    osk_open_ = false;
                }
                play_sfx(UiSound::Confirm);
            } else if (ch == '<') {
                const size_t len = std::strlen(osk_buf_);
                if (len > 0u) {
                    osk_buf_[len - 1u] = '\0';
                    apply_live_search();
                }
                play_sfx(UiSound::Back);
            } else {
                const size_t len = std::strlen(osk_buf_);
                const size_t max_chars = (osk_account_mode_ == 6u) ? 72u
                                       : ((osk_hub_mode_ || osk_account_mode_ != 0u) ? 24u : 18u);
                if (len + 1u < sizeof(osk_buf_) && len < max_chars) {
                    osk_buf_[len] = (ch == '_' && (osk_search_mode_ || osk_account_mode_ == 6u)) ? ' ' : ch;
                    osk_buf_[len + 1u] = '\0';
                    apply_live_search();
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

    // Modal 3: PS5-Style Options Context Menu (all settings & actions in one clean menu!)
    if (game_drawer_open_) {
        const uint8_t nrows = (options_page_ == 0u) ? kOptionsRootCount
                            : (options_page_ == 1u) ? kOptionsGameCfgCount
                                                    : kOptionsConsoleCfgCount;
        if (p_opt) {
            game_drawer_open_ = false;
            delete_armed_ = false;
            options_page_ = 0u;
            play_sfx(UiSound::OverlayClose);
        } else if (p_circ) {
            delete_armed_ = false;
            if (options_page_ != 0u) {
                options_page_ = 0u;
                game_drawer_row_ = 0u;
                play_sfx(UiSound::Back);
            } else {
                game_drawer_open_ = false;
                play_sfx(UiSound::OverlayClose);
            }
        } else if (p_up) {
            delete_armed_ = false;
            game_drawer_row_ = (game_drawer_row_ == 0u) ? static_cast<uint8_t>(nrows - 1u)
                                                        : static_cast<uint8_t>(game_drawer_row_ - 1u);
            play_sfx(UiSound::Move);
        } else if (p_down) {
            delete_armed_ = false;
            game_drawer_row_ = static_cast<uint8_t>((game_drawer_row_ + 1u) % nrows);
            play_sfx(UiSound::Move);
        } else if (options_page_ == 0u) {
            // Root PS5 Options actions
            if (p_cross) {
                if (game_drawer_row_ == 0u && selected_game_ < game_count_) {
                    game_drawer_open_ = false;
                    res.action = ShellActionKind::LaunchGame;
                    res.game_index = selected_game_;
                    play_sfx(UiSound::Confirm);
                } else if (game_drawer_row_ == 1u) {
                    options_page_ = 1u;
                    game_drawer_row_ = 0u;
                    play_sfx(UiSound::Confirm);
                } else if (game_drawer_row_ == 2u) {
                    options_page_ = 2u;
                    game_drawer_row_ = 0u;
                    play_sfx(UiSound::Confirm);
                } else if (game_drawer_row_ == 3u && selected_game_ < game_count_) {
                    games_[selected_game_].favorite = !games_[selected_game_].favorite;
                    res.favorite_toggled = true;
                    res.game_index = selected_game_;
                    if (filter_ == LibraryFilter::Favorites) rebuild_filtered_list();
                    play_sfx(UiSound::Favorite);
                    show_toast(games_[selected_game_].favorite ? "Added to Favorites" : "Removed from Favorites",
                               games_[selected_game_].title,
                               theme::kAccentGold);
                } else if (game_drawer_row_ == 4u && selected_game_ < game_count_) {
                    game_drawer_open_ = false;
                    hub_ = ConsoleHub::Games;
                    if (filter_ != LibraryFilter::All) {
                        filter_ = LibraryFilter::All;
                        rebuild_filtered_list();
                    }
                    tab_panel_open_ = false;
                    game_hub_open_ = true;
                    game_hub_card_ = 0u;
                    game_hub_row_ = 0u;
                    sync_tab_indicator(false);
                    play_sfx(UiSound::OverlayOpen);
                } else if (game_drawer_row_ == 5u && selected_game_ < game_count_) {
                    if (games_[selected_game_].is_builtin || games_[selected_game_].path[0] == '\0') {
                        show_toast("Cannot Delete", "No removable file for this item", theme::kAccentRose);
                        play_sfx(UiSound::Error);
                    } else if (!delete_armed_) {
                        delete_armed_ = true;
                        play_sfx(UiSound::Bump);
                        show_toast("Confirm Game Deletion", "Press X again to permanently delete game file", theme::kAccentRose);
                    } else {
                        delete_armed_ = false;
                        game_drawer_open_ = false;
                        res.action = ShellActionKind::DeleteGame;
                        res.game_index = selected_game_;
                        play_sfx(UiSound::Confirm);
                    }
                } else if (game_drawer_row_ == 6u) {
                    game_drawer_open_ = false;
                    hub_ = (hub_ == ConsoleHub::Library) ? ConsoleHub::Games : ConsoleHub::Library;
                    if (hub_ == ConsoleHub::Games && filter_ != LibraryFilter::All) {
                        filter_ = LibraryFilter::All;
                        rebuild_filtered_list();
                    }
                    tab_panel_open_ = false;
                    grid_view_open_ = false;
                    if (hub_ != ConsoleHub::Games && sfx) sfx->stop_music();
                    sync_tab_indicator(false);
                    update_adaptive_accent_target();
                    play_sfx(UiSound::OverlayOpen);
                } else if (game_drawer_row_ == 7u) {
                    game_drawer_open_ = false;
                    res.action = ShellActionKind::RescanLibrary;
                    play_sfx(UiSound::Confirm);
                } else if (game_drawer_row_ == 8u) {
                    game_drawer_open_ = false;
                    debug_panel_open_ = true;
                    debug_tab_ = 0u;
                    if (sfx) sfx->stop_music();
                    play_sfx(UiSound::OverlayOpen);
                }
            }
        } else if (options_page_ == 1u) {
            if (p_left || p_right || p_cross) {
                adjust_game_cfg_row(game_drawer_row_, p_left ? -1 : 1);
                play_sfx(UiSound::Confirm);
            }
        } else {
            if (p_left || p_right || p_cross) {
                adjust_console_cfg_row(game_drawer_row_, p_left ? -1 : 1);
                play_sfx(UiSound::Confirm);
            }
        }
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Global Options button opens PS5 Options Menu from any tab!
    if (p_opt && !game_hub_open_) {
        game_drawer_open_ = true;
        delete_armed_ = false;
        options_page_ = 0u;
        game_drawer_row_ = 0u;
        play_sfx(UiSound::OverlayOpen);
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Global Hub Switcher (L1 / R1) — cycles all 5 top tabs cleanly!
    if ((p_l1 || p_r1) && !game_hub_open_) {
        constexpr uint8_t kHubCount = static_cast<uint8_t>(ConsoleHub::Count);
        const uint8_t cur = static_cast<uint8_t>(hub_);
        const uint8_t next = p_l1 ? static_cast<uint8_t>((cur + kHubCount - 1u) % kHubCount)
                                  : static_cast<uint8_t>((cur + 1u) % kHubCount);
        hub_ = static_cast<ConsoleHub>(next);
        tab_panel_open_ = false;
        grid_view_open_ = false;
        if (hub_ == ConsoleHub::Games && filter_ != LibraryFilter::All) {
            filter_ = LibraryFilter::All;
            rebuild_filtered_list();
        }
        if (sfx) sfx->stop_music();
        hover_frames_ = 0u;
        snd0_requested_for_sel_ = false;
        hub_slide_offset_.snap(p_r1 ? 64.0f : -64.0f);
        hub_slide_offset_.target = 0.0f;
        sync_tab_indicator(false);
        update_adaptive_accent_target();
        play_sfx(p_l1 ? UiSound::TabLeft : UiSound::TabRight);
        apply_hub_lightbar();
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Hub-specific navigation
    if (hub_ == ConsoleHub::Games || hub_ == ConsoleHub::Library) {
        const bool is_library_grid = (hub_ == ConsoleHub::Library) || grid_view_open_;
        if (hub_ == ConsoleHub::Games && selected_game_ < game_count_ && !snd0_requested_for_sel_ && settings_.hover_music_enabled) {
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
            // Immediately silence previous game's SND0.AT3 theme before hovering the new game!
            if (sfx) sfx->stop_music();
            hover_frames_ = 0u;
            snd0_requested_for_sel_ = false;
            sync_selected_game_config();
            res.need_pic1_refresh = true;
            res.game_index = selected_game_;
        };

        // Layer 1: Dedicated Per-Game Detail Hub
        if (game_hub_open_) {
            if (p_circ) {
                game_hub_open_ = false;
                play_sfx(UiSound::OverlayClose);
            } else if (p_opt) {
                game_drawer_open_ = true;
                options_page_ = 1u;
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
                        options_page_ = 1u;
                        game_drawer_row_ = 0u;
                        play_sfx(UiSound::OverlayOpen);
                    } else {
                        games_[selected_game_].favorite = !games_[selected_game_].favorite;
                        res.favorite_toggled = true;
                        res.game_index = selected_game_;
                        play_sfx(UiSound::Favorite);
                        show_toast(games_[selected_game_].favorite ? "Added to Favorites" : "Removed from Favorites",
                                   games_[selected_game_].title,
                                   theme::kAccentGold);
                    }
                }
            } else if (game_hub_card_ == 1u) {
                if (p_up) {
                    if (game_hub_row_ == 0u) {
                        game_hub_open_ = false;
                        play_sfx(UiSound::OverlayClose);
                    } else {
                        --game_hub_row_;
                        play_sfx(UiSound::Move);
                    }
                } else if (p_down) {
                    if (game_hub_row_ < 4u) {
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
                if (p_up) {
                    game_hub_open_ = false;
                    play_sfx(UiSound::OverlayClose);
                } else if (p_cross) {
                    game_hub_open_ = false;
                    hub_ = ConsoleHub::Saves;
                    media_menu_idx_ = 1u;  // Captures Gallery
                    tab_panel_open_ = true;
                    if (sfx) sfx->stop_music();
                    sync_tab_indicator(false);
                    update_adaptive_accent_target();
                    play_sfx(UiSound::TabRight);
                }
            }
            if (sfx) sfx->tick_60hz();
            return res;
        }

        // Filter Cycle (L2 / R2) — ONLY active in the dedicated Library tab!
        if ((p_l2 || p_r2) && is_library_grid) {
            const uint8_t cur_f = static_cast<uint8_t>(filter_);
            const uint8_t nf = p_l2 ? static_cast<uint8_t>((cur_f + 4u) % 5u) : static_cast<uint8_t>((cur_f + 1u) % 5u);
            filter_ = static_cast<LibraryFilter>(nf);
            rebuild_filtered_list();
            if (filtered_count_ > 0u) {
                select_filtered_cursor(filtered_cursor_);
            } else if (sfx) {
                sfx->stop_music();
            }
            play_sfx(UiSound::Move, p_l2 ? -0.3f : 0.3f);
            show_toast("Library Filter", filter_name(filter_), theme::kAccentPsBlue);
        } else if (p_r3) {
            hub_ = (hub_ == ConsoleHub::Library) ? ConsoleHub::Games : ConsoleHub::Library;
            grid_view_open_ = false;
            if (hub_ == ConsoleHub::Games && filter_ != LibraryFilter::All) {
                filter_ = LibraryFilter::All;
                rebuild_filtered_list();
            }
            if (hub_ != ConsoleHub::Games && sfx) sfx->stop_music();
            sync_tab_indicator(false);
            update_adaptive_accent_target();
            play_sfx(UiSound::OverlayOpen);
        } else if (p_tri) {
            // Interactive Triangle Search Overlay (live filters library as you type!)
            std::snprintf(osk_buf_, sizeof(osk_buf_), "%s", search_query_);
            osk_row_ = 1u;
            osk_col_ = 0u;
            osk_upper_ = true;
            osk_search_mode_ = true;
            osk_open_ = true;
            play_sfx(UiSound::OverlayOpen);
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
                       theme::kAccentGold);
        } else if (is_library_grid) {
            if (p_circ) {
                if (search_query_[0] != '\0') {
                    search_query_[0] = '\0';
                    rebuild_filtered_list();
                    res.need_pic1_refresh = (filtered_count_ > 0u);
                    res.game_index = selected_game_;
                    show_toast("Search Cleared", "Showing all games", theme::kAccentPsBlue);
                    play_sfx(UiSound::Back);
                } else {
                    hub_ = ConsoleHub::Games;
                    grid_view_open_ = false;
                    if (filter_ != LibraryFilter::All) {
                        filter_ = LibraryFilter::All;
                        rebuild_filtered_list();
                    }
                    sync_tab_indicator(false);
                    update_adaptive_accent_target();
                    play_sfx(UiSound::OverlayClose);
                }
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
        } else {
            if (p_circ && search_query_[0] != '\0') {
                search_query_[0] = '\0';
                rebuild_filtered_list();
                res.need_pic1_refresh = (filtered_count_ > 0u);
                res.game_index = selected_game_;
                show_toast("Search Cleared", "Showing all games", theme::kAccentPsBlue);
                play_sfx(UiSound::Back);
            } else if (p_left && filtered_count_ > 1u) {
                select_filtered_cursor((filtered_cursor_ == 0u) ? (filtered_count_ - 1u) : (filtered_cursor_ - 1u));
                play_sfx(UiSound::Move, card_pan_for_index(filtered_cursor_, filtered_count_));
            } else if (p_right && filtered_count_ > 1u) {
                select_filtered_cursor((filtered_cursor_ + 1u) % filtered_count_);
                play_sfx(UiSound::Move, card_pan_for_index(filtered_cursor_, filtered_count_));
            } else if ((p_left || p_right) && filtered_count_ <= 1u) {
                play_sfx(UiSound::Bump);
            } else if (p_cross && filtered_count_ > 0u) {
                res.action = ShellActionKind::LaunchGame;
                res.game_index = selected_game_;
                play_sfx(UiSound::Confirm);
            }
        }
    } else if (hub_ == ConsoleHub::Saves) {
        if (!tab_panel_open_) {
            // Media Category List (select an item with X to open its dedicated panel)
            if (p_circ) {
                hub_ = ConsoleHub::Games;
                sync_tab_indicator(false);
                update_adaptive_accent_target();
                play_sfx(UiSound::Back);
            } else if (p_up) {
                media_menu_idx_ = (media_menu_idx_ == 0u) ? 3u : static_cast<uint8_t>(media_menu_idx_ - 1u);
                play_sfx(UiSound::Move);
            } else if (p_down) {
                media_menu_idx_ = static_cast<uint8_t>((media_menu_idx_ + 1u) % 4u);
                play_sfx(UiSound::Move);
            } else if (p_cross) {
                tab_panel_open_ = true;
                play_sfx(UiSound::Confirm);
            }
        } else {
            // Inside selected Media section panel (Circle returns to Media list)
            if (p_circ) {
                tab_panel_open_ = false;
                play_sfx(UiSound::Back);
            } else if (media_menu_idx_ == 0u) {
                // Saved Data list
                if (p_up && save_count_ > 1u) {
                    selected_save_ = (selected_save_ == 0u) ? (save_count_ - 1u) : (selected_save_ - 1u);
                    play_sfx(UiSound::Move);
                } else if (p_down && save_count_ > 1u) {
                    selected_save_ = (selected_save_ + 1u) % save_count_;
                    play_sfx(UiSound::Move);
                }
            } else if (media_menu_idx_ == 1u) {
                // Captures Gallery (3-column grid)
                if (p_left && selected_shot_ > 0u) {
                    --selected_shot_;
                    play_sfx(UiSound::Move, -0.25f);
                } else if (p_right && selected_shot_ + 1u < screenshot_count_) {
                    ++selected_shot_;
                    play_sfx(UiSound::Move, 0.25f);
                } else if (p_up && selected_shot_ >= 3u) {
                    selected_shot_ -= 3u;
                    play_sfx(UiSound::Move);
                } else if (p_down && selected_shot_ + 3u < screenshot_count_) {
                    selected_shot_ += 3u;
                    play_sfx(UiSound::Move);
                } else if (p_cross && selected_shot_ < screenshot_count_) {
                    lightbox_open_ = true;
                    play_sfx(UiSound::OverlayOpen);
                }
            } else if (media_menu_idx_ == 2u) {
                // USB Backup & Restore
                if (p_up || p_down) {
                    media_backup_row_ ^= 1u;
                    play_sfx(UiSound::Move);
                } else if (p_cross) {
                    res.action = (media_backup_row_ == 0u) ? ShellActionKind::ExportBackup : ShellActionKind::ImportBackup;
                    play_sfx(UiSound::Confirm);
                }
            } else if (media_menu_idx_ == 3u) {
                // Instant Save States (Slot 1..5 for currently selected game)
                if (p_up) {
                    selected_state_slot_ = (selected_state_slot_ == 0u) ? 4u : static_cast<uint8_t>(selected_state_slot_ - 1u);
                    play_sfx(UiSound::Move);
                } else if (p_down) {
                    selected_state_slot_ = static_cast<uint8_t>((selected_state_slot_ + 1u) % kMaxSaveStates);
                    play_sfx(UiSound::Move);
                } else if (p_cross && selected_game_ < game_count_) {
                    if (save_states_[selected_state_slot_].occupied) {
                        res.action = ShellActionKind::LaunchSaveState;
                        res.game_index = selected_game_;
                        res.state_slot = selected_state_slot_;
                        play_sfx(UiSound::Confirm);
                    } else {
                        show_toast("Slot Empty", "Press Touchpad in-game -> States to save here", theme::kAccentPsBlue);
                        play_sfx(UiSound::Bump);
                    }
                } else if (p_tri && selected_game_ < game_count_ && save_states_[selected_state_slot_].occupied) {
                    res.action = ShellActionKind::DeleteSaveState;
                    res.game_index = selected_game_;
                    res.state_slot = selected_state_slot_;
                    play_sfx(UiSound::Back);
                }
            }
        }
    } else if (hub_ == ConsoleHub::Multiplayer) {
        if (!tab_panel_open_) {
            // Network Menu List (4 sections: Profile, Social/Friends/Chat, Local LAN, Online Hub)
            if (p_circ) {
                hub_ = ConsoleHub::Games;
                if (filter_ != LibraryFilter::All) {
                    filter_ = LibraryFilter::All;
                    rebuild_filtered_list();
                }
                sync_tab_indicator(false);
                update_adaptive_accent_target();
                play_sfx(UiSound::Back);
            } else if (p_up) {
                net_menu_idx_ = (net_menu_idx_ == 0u) ? 3u : static_cast<uint8_t>(net_menu_idx_ - 1u);
                play_sfx(UiSound::Move);
            } else if (p_down) {
                net_menu_idx_ = static_cast<uint8_t>((net_menu_idx_ + 1u) % 4u);
                play_sfx(UiSound::Move);
            } else if (p_cross) {
                tab_panel_open_ = true;
                net_room_cursor_ = 0u;
                social_cursor_ = 0u;
                if (net_menu_idx_ == 1u) {
                    res.action = ShellActionKind::HubSocialSync;
                } else if (net_menu_idx_ == 2u) {
                    res.action = ShellActionKind::HubSetModeLan;
                } else if (net_menu_idx_ == 3u) {
                    res.action = ShellActionKind::HubSetModeOnline;
                }
                play_sfx(UiSound::Confirm);
            }
        } else {
            // Inside selected Network section panel (Circle returns to Network list)
            const uint8_t total_rows = static_cast<uint8_t>(1u + hub_state_.room_count);
            if (net_room_cursor_ >= total_rows) net_room_cursor_ = 0u;

            if (p_circ) {
                tab_panel_open_ = false;
                play_sfx(UiSound::Back);
            } else if (net_menu_idx_ == 0u) {
                const uint8_t btn_count = hub_state_.account_signed_in ? 2u : 3u;
                if (profile_btn_idx_ >= btn_count) profile_btn_idx_ = 0u;
                if (p_left) {
                    profile_btn_idx_ = (profile_btn_idx_ == 0u) ? static_cast<uint8_t>(btn_count - 1u)
                                                                : static_cast<uint8_t>(profile_btn_idx_ - 1u);
                    play_sfx(UiSound::Move);
                } else if (p_right) {
                    profile_btn_idx_ = static_cast<uint8_t>((profile_btn_idx_ + 1u) % btn_count);
                    play_sfx(UiSound::Move);
                } else if (p_cross || p_sq) {
                    const uint8_t chosen = p_sq ? static_cast<uint8_t>(btn_count - 1u) : profile_btn_idx_;
                    if (!hub_state_.account_signed_in && (chosen == 0u || chosen == 1u)) {
                        if (!hub_state_.connected) {
                            show_toast("HUB OFFLINE", "Connect to P5PSP Online Hub first", theme::kAccentRose);
                            play_sfx(UiSound::Error);
                        } else {
                            osk_buf_[0] = '\0';
                            osk_auth_user_[0] = '\0';
                            osk_row_ = 1u;
                            osk_col_ = 0u;
                            osk_upper_ = false;
                            osk_search_mode_ = false;
                            osk_hub_mode_ = false;
                            osk_account_mode_ = (chosen == 0u) ? 1u : 3u;
                            osk_open_ = true;
                            play_sfx(UiSound::OverlayOpen);
                        }
                    } else if (hub_state_.account_signed_in && chosen == 0u) {
                        res.action = ShellActionKind::HubAuthLogout;
                        play_sfx(UiSound::Back);
                    } else {
                        std::snprintf(osk_buf_, sizeof(osk_buf_), "%s", settings_.player_nickname);
                        osk_row_ = 1u;
                        osk_col_ = 0u;
                        osk_upper_ = true;
                        osk_search_mode_ = false;
                        osk_hub_mode_ = false;
                        osk_account_mode_ = 0u;
                        osk_open_ = true;
                        play_sfx(UiSound::OverlayOpen);
                    }
                }
            } else if (net_menu_idx_ == 1u) {
                // Social, Friends & Live Chat Panel
                const size_t sc = hub_state_.social_count;
                if (sc == 0u) {
                    social_cursor_ = 0u;
                } else if (social_cursor_ >= sc) {
                    social_cursor_ = static_cast<uint8_t>(sc - 1u);
                }
                if (p_up && sc > 1u) {
                    social_cursor_ = (social_cursor_ == 0u) ? static_cast<uint8_t>(sc - 1u)
                                                            : static_cast<uint8_t>(social_cursor_ - 1u);
                    play_sfx(UiSound::Move);
                } else if (p_down && sc > 1u) {
                    social_cursor_ = static_cast<uint8_t>((social_cursor_ + 1u) % sc);
                    play_sfx(UiSound::Move);
                } else if (p_sq) {
                    if (!hub_state_.connected || !hub_state_.account_signed_in) {
                        show_toast("SIGN IN REQUIRED", "Sign in under Player Profile to add friends", theme::kAccentAmber);
                        play_sfx(UiSound::Error);
                    } else {
                        osk_buf_[0] = '\0';
                        osk_row_ = 1u;
                        osk_col_ = 0u;
                        osk_upper_ = false;
                        osk_search_mode_ = false;
                        osk_hub_mode_ = false;
                        osk_account_mode_ = 5u;  // Add Friend @username
                        osk_open_ = true;
                        play_sfx(UiSound::OverlayOpen);
                    }
                } else if (p_r2) {
                    const bool has_friend_target = (sc > 0u && hub_state_.social_entries[social_cursor_].status != 3u);
                    if (!hub_state_.connected || !hub_state_.account_signed_in) {
                        show_toast("DISCORD LINK REQUIRED", "Run /link-ps5 in P5PSP Discord first", theme::kAccentRose);
                        play_sfx(UiSound::Error);
                    } else if (hub_state_.active_room_id == 0u && !has_friend_target) {
                        show_toast("SELECT FRIEND OR ROOM", "Global chat disabled - DM a friend or join a room", theme::kAccentAmber);
                        play_sfx(UiSound::Bump);
                    } else {
                        osk_buf_[0] = '\0';
                        osk_row_ = 1u;
                        osk_col_ = 0u;
                        osk_upper_ = false;
                        osk_search_mode_ = false;
                        osk_hub_mode_ = false;
                        osk_account_mode_ = 6u;  // Send Room Chat or Friend DM
                        osk_open_ = true;
                        play_sfx(UiSound::OverlayOpen);
                    }
                } else if (p_l2) {
                    res.action = ShellActionKind::HubSocialSync;
                    play_sfx(UiSound::Move);
                } else if (p_cross && sc > 0u) {
                    const auto& entry = hub_state_.social_entries[social_cursor_];
                    if (entry.status == 3u) {
                        // Accept incoming friend request!
                        res.action = ShellActionKind::HubFriendAction;
                        res.friend_action = 1u;
                        std::snprintf(res.social_target, sizeof(res.social_target), "%s", entry.username);
                        play_sfx(UiSound::Confirm);
                    } else {
                        res.action = ShellActionKind::HubSocialSync;
                        play_sfx(UiSound::Move);
                    }
                } else if (p_tri) {
                    if (sc > 0u && hub_state_.account_signed_in) {
                        const auto& entry = hub_state_.social_entries[social_cursor_];
                        res.action = ShellActionKind::HubFriendAction;
                        res.friend_action = (entry.status == 3u) ? 2u : 3u;  // decline or remove
                        std::snprintf(res.social_target, sizeof(res.social_target), "%s", entry.username);
                        play_sfx(UiSound::Back);
                    } else {
                        res.action = ShellActionKind::HubSocialSync;
                        play_sfx(UiSound::Move);
                    }
                }
            } else {
                // Local LAN (2) or P5PSP Online Hub (3)
                if (p_up && total_rows > 1u) {
                    net_room_cursor_ = (net_room_cursor_ == 0u) ? static_cast<uint8_t>(total_rows - 1u)
                                                                : static_cast<uint8_t>(net_room_cursor_ - 1u);
                    play_sfx(UiSound::Move);
                } else if (p_down && total_rows > 1u) {
                    net_room_cursor_ = static_cast<uint8_t>((net_room_cursor_ + 1u) % total_rows);
                    play_sfx(UiSound::Move);
                } else if (p_l2 || p_r2) {
                    host_allow_cheats_ = !host_allow_cheats_;
                    show_toast("Room Cheat Policy",
                               host_allow_cheats_ ? "Cheats Allowed when hosting new rooms" : "Fair Play (Cheats Disabled) when hosting",
                               host_allow_cheats_ ? theme::kAccentAmber : theme::kAccentEmerald);
                    play_sfx(UiSound::Move);
                } else if (p_tri) {
                    res.action = ShellActionKind::HubRefreshRooms;
                    play_sfx(UiSound::Move);
                } else if (p_sq && net_menu_idx_ == 3u) {
                    if (hub_state_.hub_port != 0u && hub_state_.hub_port != 27312u) {
                        std::snprintf(osk_buf_, sizeof(osk_buf_), "%s:%u",
                                      hub_state_.hub_host, static_cast<unsigned>(hub_state_.hub_port));
                    } else {
                        std::snprintf(osk_buf_, sizeof(osk_buf_), "%s",
                                      hub_state_.hub_host[0] ? hub_state_.hub_host : "192.168.12.171");
                    }
                    osk_row_ = 0u;
                    osk_col_ = 0u;
                    osk_upper_ = true;
                    osk_search_mode_ = false;
                    osk_hub_mode_ = true;
                    osk_open_ = true;
                    play_sfx(UiSound::OverlayOpen);
                } else if (p_cross) {
                    if (hub_state_.active_room_id != 0u && net_room_cursor_ == 0u) {
                        res.action = ShellActionKind::HubLeaveRoom;
                        play_sfx(UiSound::Back);
                    } else if (net_room_cursor_ == 0u) {
                        res.action = ShellActionKind::HubHostRoom;
                        res.game_index = selected_game_;
                        res.hub_allow_cheats = host_allow_cheats_;
                        play_sfx(UiSound::Confirm);
                    } else if (static_cast<size_t>(net_room_cursor_ - 1u) < hub_state_.room_count) {
                        res.action = ShellActionKind::HubJoinRoom;
                        res.hub_room_id = hub_state_.rooms[net_room_cursor_ - 1u].room_id;
                        res.game_index = selected_game_;
                        play_sfx(UiSound::Confirm);
                    }
                }
            }
        }
    } else if (hub_ == ConsoleHub::System) {
        auto item_count_for_cat = [](uint8_t cat) noexcept -> uint8_t {
            switch (cat) {
                case 0u: return 4u;  // Appearance
                case 1u: return 2u;  // Display & Video (Shader, Perf HUD; Resolution locked to HD 4X Fullscreen)
                case 2u: return 3u;  // Audio
                case 3u: return 4u;  // Controller (Right Stick, Rumble, Menu Haptics, Start Input Test)
                case 4u: return 3u;  // Storage & Backup
                case 5u: return 2u;  // Debug & System (Open Debug Console / Export Report)
                default: return 0u;
            }
        };

        if (!tab_panel_open_) {
            // Settings Category List ONLY — press X to open the selected category's panel!
            if (p_circ) {
                hub_ = ConsoleHub::Games;
                sync_tab_indicator(false);
                update_adaptive_accent_target();
                play_sfx(UiSound::Back);
            } else if (p_up) {
                sys_category_ = (sys_category_ == 0u) ? 5u : static_cast<uint8_t>(sys_category_ - 1u);
                sys_item_ = 0u;
                play_sfx(UiSound::Move);
            } else if (p_down) {
                sys_category_ = static_cast<uint8_t>((sys_category_ + 1u) % 6u);
                sys_item_ = 0u;
                play_sfx(UiSound::Move);
            } else if (p_cross && item_count_for_cat(sys_category_) > 0u) {
                tab_panel_open_ = true;
                sys_item_ = 0u;
                play_sfx(UiSound::Confirm);
            }
        } else {
            // Inside the selected Settings category's dedicated panel (Circle goes back to category list)
            const uint8_t n_items = item_count_for_cat(sys_category_);
            if (p_circ) {
                tab_panel_open_ = false;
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
                    if (sys_item_ == 0u) settings_.default_display_shader = static_cast<uint8_t>((settings_.default_display_shader + dir + 4) % 4);
                    else settings_.default_perf_hud_mode = static_cast<uint8_t>((settings_.default_perf_hud_mode + dir + 3) % 3);
                } else if (sys_category_ == 2u) {
                    if (sys_item_ == 0u) settings_.default_audio_filter = static_cast<uint8_t>((settings_.default_audio_filter + dir + 3) % 3);
                    else if (sys_item_ == 1u) settings_.sfx_enabled = !settings_.sfx_enabled;
                    else {
                        settings_.hover_music_enabled = !settings_.hover_music_enabled;
                        if (!settings_.hover_music_enabled && sfx) sfx->stop_music();
                    }
                } else if (sys_category_ == 3u) {
                    if (sys_item_ == 0u) {
                        settings_.default_right_stick_mode = static_cast<uint8_t>((settings_.default_right_stick_mode + dir + 4) % 4);
                    } else if (sys_item_ == 1u) {
                        settings_.default_rumble_strength = step_rumble(settings_.default_rumble_strength, dir);
                        if (settings_.default_rumble_strength > 0u) {
                            platform::set_pad_vibration(static_cast<uint8_t>((settings_.default_rumble_strength * 140u) / 100u), 0u);
                        }
                    } else if (sys_item_ == 2u) {
                        settings_.ui_haptics_enabled = !settings_.ui_haptics_enabled;
                    } else {
                        changed = false;
                        if (p_cross) {
                            controller_test_active_ = true;
                            controller_test_exit_hold_ = 0u;
                            play_sfx(UiSound::OverlayOpen);
                        }
                    }
                } else if (sys_category_ == 4u) {
                    changed = false;
                    if (p_cross) {
                        if (sys_item_ == 0u) res.action = ShellActionKind::ExportBackup;
                        else if (sys_item_ == 1u) res.action = ShellActionKind::ImportBackup;
                        else res.action = ShellActionKind::RescanLibrary;
                    }
                } else if (sys_category_ == 5u) {
                    changed = false;
                    if (p_cross) {
                        if (sys_item_ == 0u) {
                            debug_panel_open_ = true;
                            debug_tab_ = 0u;
                        } else {
                            res.action = ShellActionKind::ExportDebugReport;
                        }
                    }
                }
                if (changed) {
                    settings_.default_render_mode = 3u;
                    settings_.default_fullscreen_4x = 1u;
                    persist_shell_settings();
                    sync_selected_game_config();
                    res.settings_changed = true;
                    play_sfx(UiSound::Confirm);
                } else if (p_cross && !controller_test_active_) {
                    play_sfx(UiSound::Confirm);
                }
            }
        }
    }

    if (sfx) {
        sfx->tick_60hz();
    }
    return res;
}

void UiShell::draw_top_bar(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    // 1. Top-Left: Circular User Avatar (custom PNG or clean bust) + Blue Online Status Dot + Username
    constexpr float kAvCx = 128.0f;
    constexpr float kAvCy = 78.0f;
    constexpr float kAvR = 30.0f;
    if (avatar_rgba_ && avatar_w_ > 0u && avatar_h_ > 0u) {
        canvas.blit_image_cover_rounded(98, 48, 60, 60, avatar_rgba_, avatar_w_, avatar_h_, 30, 255u);
    } else {
        canvas.fill_circle(kAvCx, kAvCy, kAvR, rgba(44, 52, 68, 236));
        const int32_t uw = font.icon_width(UiIcon::User, FontSize::Heading);
        font.draw_icon(canvas,
                       static_cast<int32_t>(kAvCx) - uw / 2,
                       static_cast<int32_t>(kAvCy) - font.line_height(FontSize::Heading) / 2,
                       UiIcon::User,
                       FontSize::Heading,
                       rgba(232, 238, 248, 235));
    }
    canvas.stroke_rounded_rect(static_cast<int32_t>(kAvCx - kAvR),
                               static_cast<int32_t>(kAvCy - kAvR),
                               60,
                               60,
                               30,
                               1,
                               rgba(255, 255, 255, 92));
    canvas.fill_circle(kAvCx + 22.0f, kAvCy - 20.0f, 8.5f, rgba(9, 11, 16, 255));
    canvas.fill_circle(kAvCx + 22.0f, kAvCy - 20.0f, 6.2f,
                       diag_.net_connected ? theme::kAccentPsBlue : theme::kTextMuted);

    const char* nick = settings_.player_nickname[0] ? settings_.player_nickname : "Player";
    font.draw_text_ellipsis(canvas, 176, 66, 240, nick, FontSize::Body, theme::kTextPrimary, true);

    // 2. Top-Center: Borderless 5-Tab PlayStation 5 Navigation flanked by L1 / R1
    auto draw_bumper = [&](int32_t bx, const char* txt) {
        canvas.fill_rounded_rect(bx, 66, 40, 24, 12, rgba(255, 255, 255, 28));
        const int32_t tw = font.measure_text(txt, FontSize::Caption);
        font.draw_text(canvas, bx + (40 - tw) / 2, 69, txt, FontSize::Caption, rgba(220, 226, 238, 196));
    };
    draw_bumper(488, "L1");
    draw_bumper(1368, "R1");

    for (uint8_t h = 0u; h < 5u; ++h) {
        const bool active = (static_cast<uint8_t>(hub_) == h);
        const FontSize fs = active ? FontSize::BodyBold : FontSize::Body;
        const int32_t tw = font.measure_text(kHubNames[h], fs);
        const int32_t tx = kHubSlots[h].center_x - tw / 2;
        font.draw_text_shadow(canvas,
                              tx,
                              66,
                              kHubNames[h],
                              fs,
                              active ? theme::kTextPrimary : rgba(212, 218, 230, 172),
                              135u);
    }

    // Spring-gliding PS5 Royal Blue active underline pill
    const int32_t bar_x = static_cast<int32_t>(tab_indicator_x_.value + 0.5f);
    const int32_t bar_w = static_cast<int32_t>(tab_indicator_w_.value + 0.5f);
    canvas.fill_pill(bar_x, 102, bar_w, 5, theme::kAccentPsBlue);

    // 3. Top-Right: Live Dynamic Wi-Fi / LAN Signal Indicator + Live 12-Hour Local Clock
    uint32_t hh = 12u, mm = 0u;
    (void)platform::get_local_time_hm(hh, mm);
    const char* ampm = (hh >= 12u) ? "PM" : "AM";
    const uint32_t hh12 = (hh % 12u == 0u) ? 12u : (hh % 12u);
    char clock_buf[24];
    std::snprintf(clock_buf, sizeof(clock_buf), "%u:%02u %s", static_cast<unsigned>(hh12), static_cast<unsigned>(mm), ampm);
    const int32_t cw = font.measure_text(clock_buf, FontSize::Body);
    const int32_t clock_x = 1824 - cw;
    font.draw_text_shadow(canvas, clock_x, 66, clock_buf, FontSize::Body, theme::kTextPrimary, 140u);

    const int32_t net_x = clock_x - 42;
    if (!diag_.net_connected) {
        // Offline dimmed Wi-Fi + subtle slash
        font.draw_icon(canvas, net_x, 63, UiIcon::Wifi, FontSize::Heading, rgba(160, 168, 184, 110));
        canvas.draw_line(static_cast<float>(net_x + 3), 85.0f, static_cast<float>(net_x + 23), 66.0f, 2.0f, theme::kAccentRose);
    } else if (!diag_.net_is_wifi) {
        // Wired Ethernet active (crisp globe / full link)
        font.draw_icon(canvas, net_x, 63, UiIcon::Globe, FontSize::Heading, theme::kTextPrimary);
    } else {
        // Live Wi-Fi signal strength bars (1..3 based on net_signal_percent)
        const uint8_t sig = diag_.net_signal_percent;
        const uint32_t c_full = theme::kTextPrimary;
        const uint32_t c_dim = rgba(160, 168, 184, 90);
        const int32_t bx0 = net_x + 2;
        canvas.fill_rounded_rect(bx0 + 0,  79, 4,  8, 2, c_full);
        canvas.fill_rounded_rect(bx0 + 6,  74, 4, 13, 2, sig >= 35u ? c_full : c_dim);
        canvas.fill_rounded_rect(bx0 + 12, 69, 4, 18, 2, sig >= 65u ? c_full : c_dim);
        canvas.fill_rounded_rect(bx0 + 18, 64, 4, 23, 2, sig >= 85u ? c_full : c_dim);
    }
}

void UiShell::draw_games_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept {
    if (grid_blend_.value > 0.5f) {
        draw_games_grid_view(canvas, font);
        return;
    }
    if (game_hub_scroll_.value > 0.5f) {
        draw_game_detail_hub(canvas, font, sfx);
        return;
    }

    const int32_t slide_x = static_cast<int32_t>(hub_slide_offset_.value);
    const int32_t scroll_up = static_cast<int32_t>(game_hub_scroll_.value * 120.0f);

    // NOTE: Top/bottom/left atmospheric vignette is rendered directly inside the 0.3 ms RDNA2 GPU
    // backdrop shader (and CPU fallback), eliminating >1M single-threaded alpha-blend writes per frame!

    // 1. Minimalist Left Hero Info: Game Title + Time played ONLY (clean, zero clutter!)
    if (filtered_count_ > 0u && selected_game_ < game_count_) {
        const auto& g = games_[selected_game_];
        const int32_t hx0 = 96 + slide_x;
        const int32_t hy0 = 266 - scroll_up;

        font.draw_text_ellipsis(canvas, hx0, hy0, 960, g.title, FontSize::Display, theme::kTextPrimary, true);

        const int32_t lbl_y = hy0 + 96;
        const int32_t val_y = hy0 + 136;
        font.draw_text_shadow(canvas, hx0, lbl_y, "Time played", FontSize::Body, rgba(210, 218, 232, 204), 130u);
        char pt_buf[24]{};
        format_playtime(g.playtime_seconds, pt_buf, sizeof(pt_buf));
        font.draw_text_shadow(canvas, hx0, val_y, pt_buf, FontSize::Heading, theme::kTextPrimary, 155u);
    }

    if (search_query_[0] != '\0') {
        char flbl[96];
        std::snprintf(flbl, sizeof(flbl), "Search: \"%s\" (%zu match%s)  -  Press O to clear",
                      search_query_, filtered_count_, filtered_count_ == 1u ? "" : "es");
        font.draw_text_shadow(canvas, 96 + slide_x, 518 - scroll_up, flbl, FontSize::Caption, theme::kAccentBlueSoft, 130u);
    }

    // 2. Borderless Asymmetric Bottom-Aligned Square Game Cover Row
    constexpr int32_t kAnchorX = 96;
    const int32_t kBottomY = 936 - scroll_up;
    constexpr float kFocusSize = 376.0f;
    constexpr float kSmallSize = 276.0f;
    constexpr float kFocusGap = 44.0f;
    constexpr float kSmallGap = 34.0f;

    if (filtered_count_ == 0u) {
        font.draw_text_shadow(canvas,
                              kAnchorX + slide_x,
                              756 - scroll_up,
                              search_query_[0] != '\0' ? "No games match your search. Press O to clear."
                                                       : "No PSP games found. Place ISO/CSO files in roms/ and press Options -> Rescan.",
                              FontSize::Heading,
                              theme::kTextSecondary,
                              150u);
    } else {
        const float scroll_idx = carousel_scroll_.value;
        float tile_sizes[kMaxGames]{};
        float tile_x[kMaxGames]{};

        for (size_t fi = 0u; fi < filtered_count_; ++fi) {
            const float d = core::fmath::fabs_f(static_cast<float>(fi) - scroll_idx);
            const float focus_w = ease_out_cubic(clamp_01(1.0f - d));
            tile_sizes[fi] = kSmallSize + (kFocusSize - kSmallSize) * focus_w;
        }

        float cum_x[kMaxGames]{};
        cum_x[0] = 0.0f;
        for (size_t fi = 1u; fi < filtered_count_; ++fi) {
            const float prev_d = core::fmath::fabs_f(static_cast<float>(fi - 1u) - scroll_idx);
            const float prev_focus = clamp_01(1.0f - prev_d);
            const float gap = kSmallGap + (kFocusGap - kSmallGap) * prev_focus;
            cum_x[fi] = cum_x[fi - 1u] + tile_sizes[fi - 1u] + gap;
        }

        const size_t i0 = std::min<size_t>(static_cast<size_t>(std::max(0.0f, scroll_idx)), filtered_count_ - 1u);
        const size_t i1 = std::min<size_t>(i0 + 1u, filtered_count_ - 1u);
        const float frac = clamp_01(scroll_idx - static_cast<float>(i0));
        const float cam_x = cum_x[i0] + (cum_x[i1] - cum_x[i0]) * frac;

        for (size_t fi = 0u; fi < filtered_count_; ++fi) {
            tile_x[fi] = static_cast<float>(kAnchorX + slide_x) + (cum_x[fi] - cam_x);
        }

        auto draw_tile = [&](size_t fi) {
            const size_t gi = filtered_indices_[fi];
            const bool is_sel = (fi == filtered_cursor_);
            const int32_t sz = static_cast<int32_t>(tile_sizes[fi] + 0.5f);
            const int32_t cx = static_cast<int32_t>(tile_x[fi] + 0.5f);
            const int32_t cy = kBottomY - sz;
            if (cx + sz < -20 || cx > 1940) return;

            const int32_t rad = is_sel ? 26 : 22;
            canvas.draw_drop_shadow(cx, cy, sz, sz, rad, is_sel ? 16 : 10, is_sel ? 135u : 88u);

            if (games_[gi].has_icon && games_[gi].icon_rgba) {
                canvas.blit_image_cover_rounded(cx,
                                                cy,
                                                sz,
                                                sz,
                                                games_[gi].icon_rgba,
                                                games_[gi].icon_w,
                                                games_[gi].icon_h,
                                                rad,
                                                255u);
            } else {
                draw_fallback_cover_tile(canvas, font, cx, cy, sz, rad, games_[gi], is_sel);
            }

            if (is_sel) {
                canvas.stroke_rounded_rect(cx + 1, cy + 1, sz - 2, sz - 2, rad - 1, 1, rgba(0, 0, 0, 128));
                canvas.stroke_rounded_rect(cx - 2, cy - 2, sz + 4, sz + 4, rad + 2, 2, theme::kFocusRing);
            } else {
                canvas.stroke_rounded_rect(cx, cy, sz, sz, rad, 1, rgba(255, 255, 255, 28));
            }

            if (games_[gi].favorite) {
                canvas.fill_circle(static_cast<float>(cx + sz - 22), static_cast<float>(cy + 22), 13.0f, rgba(8, 10, 16, 200));
                font.draw_icon(canvas, cx + sz - 30, cy + 14, UiIcon::Star, FontSize::Caption, theme::kAccentGold);
            }
        };

        for (size_t fi = 0u; fi < filtered_count_; ++fi) {
            if (fi != filtered_cursor_) draw_tile(fi);
        }
        if (filtered_cursor_ < filtered_count_) {
            draw_tile(filtered_cursor_);
        }
    }

    // 3. Minimalist PS5 Bottom Bar (matches reference: X Play  /\ Search  Options)
    int32_t bx = 96;
    constexpr int32_t by = 1002;
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Cross, "Play", theme::kTextPrimary);
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Triangle, "Search", theme::kTextSecondary);
    bx += font.draw_options_badge(canvas, bx, by, "Options", theme::kTextSecondary);
    if (search_query_[0] != '\0') {
        (void)font.draw_face_badge(canvas, bx, by, UiIcon::Circle, "Clear Search", theme::kAccentBlueSoft);
    }

    draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
}

void UiShell::draw_game_detail_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept {
    (void)sfx;
    canvas.fill_frosted_glass(0, 0, 1920, 1080, 0, rgba(9, 11, 16, 192), 0u);
    if (selected_game_ >= game_count_) return;
    const auto& g = games_[selected_game_];

    canvas.draw_drop_shadow(96, 134, 1728, 116, 22, 14, 110u);
    canvas.fill_frosted_glass(96, 134, 1728, 116, 22, rgba(18, 21, 30, 214), 48u);
    canvas.stroke_rounded_rect(96, 134, 1728, 116, 22, 1, theme::kGlassBorder);

    if (g.has_icon && g.icon_rgba) {
        canvas.blit_image_cover_rounded(118, 148, 88, 88, g.icon_rgba, g.icon_w, g.icon_h, 14);
    } else {
        canvas.fill_rounded_rect(118, 148, 88, 88, 14, theme::kGlassElevated);
    }
    font.draw_text_ellipsis(canvas, 228, 152, 1180, g.title, FontSize::Heading, theme::kTextPrimary, true);
    char sub[128];
    char pt[24]{}, sz[24]{};
    format_playtime(g.playtime_seconds, pt, sizeof(pt));
    format_bytes(g.file_size_bytes, sz, sizeof(sz));
    std::snprintf(sub,
                  sizeof(sub),
                  "%s   |   %s   |   Time played: %s   |   Sessions: %u%s%s",
                  g.region_tag[0] ? g.region_tag : "PSP",
                  g.disc_id[0] ? g.disc_id : "Local",
                  pt,
                  static_cast<unsigned>(g.launch_count),
                  sz[0] ? "   |   " : "",
                  sz);
    font.draw_text(canvas, 228, 196, sub, FontSize::Body, theme::kTextSecondary);

    constexpr int32_t kCardY = 278;
    constexpr int32_t kCardH = 684;
    constexpr int32_t kGap = 24;
    constexpr int32_t kW0 = 504;
    constexpr int32_t kW1 = 668;
    constexpr int32_t kW2 = 508;
    constexpr int32_t kX0 = 96;
    constexpr int32_t kX1 = kX0 + kW0 + kGap;
    constexpr int32_t kX2 = kX1 + kW1 + kGap;

    auto draw_card_shell = [&](int32_t x, int32_t w, uint8_t card_idx, UiIcon ic, const char* title) {
        const bool active = (game_hub_card_ == card_idx);
        canvas.draw_drop_shadow(x, kCardY, w, kCardH, 22, 12, 112u);
        canvas.fill_frosted_glass(x, kCardY, w, kCardH, 22, active ? rgba(22, 26, 36, 218) : rgba(16, 19, 27, 200), 46u);
        canvas.stroke_rounded_rect(x, kCardY, w, kCardH, 22, active ? 2 : 1, active ? theme::kFocusRing : theme::kGlassBorder);
        font.draw_icon(canvas, x + 28, kCardY + 26, ic, FontSize::Heading, active ? theme::kTextPrimary : theme::kTextSecondary);
        font.draw_text(canvas, x + 68, kCardY + 24, title, FontSize::Heading, theme::kTextPrimary);
        canvas.fill_rect(x + 28, kCardY + 68, w - 56, 1, theme::kGlassBorder);
    };

    draw_card_shell(kX0, kW0, 0u, UiIcon::Play, "Overview");
    const char* c0_btns[3] = {
        "Play Game",
        "Game Settings",
        g.favorite ? "Remove Favorite" : "Add to Favorites",
    };
    const UiIcon c0_icons[3] = {UiIcon::Play, UiIcon::Gear, UiIcon::Star};
    for (uint8_t r = 0u; r < 3u; ++r) {
        const int32_t ry = kCardY + 90 + static_cast<int32_t>(r) * 68;
        const bool sel = (game_hub_card_ == 0u && game_hub_row_ == r);
        const uint32_t fill = sel ? theme::kTextPrimary : rgba(255, 255, 255, 16);
        canvas.fill_rounded_rect(kX0 + 24, ry, kW0 - 48, 54, 14, fill);
        if (!sel) canvas.stroke_rounded_rect(kX0 + 24, ry, kW0 - 48, 54, 14, 1, theme::kGlassBorder);
        const uint32_t fg = sel ? theme::kBgAbyss : theme::kTextPrimary;
        font.draw_icon(canvas, kX0 + 44, ry + 16, c0_icons[r], FontSize::Body, fg);
        font.draw_text(canvas, kX0 + 78, ry + 16, c0_btns[r], sel ? FontSize::BodyBold : FontSize::Body, fg);
    }

    auto spec_row = [&](int32_t y, const char* k, const char* v, uint32_t vc = theme::kTextPrimary) {
        font.draw_text(canvas, kX0 + 30, y, k, FontSize::Caption, theme::kTextMuted);
        const int32_t vw = font.measure_text(v, FontSize::Body);
        font.draw_text(canvas, kX0 + kW0 - 30 - vw, y - 3, v, FontSize::Body, vc);
        canvas.fill_rect(kX0 + 30, y + 32, kW0 - 60, 1, rgba(255, 255, 255, 14));
    };
    spec_row(kCardY + 326, "Disc ID", g.disc_id[0] ? g.disc_id : "Homebrew");
    spec_row(kCardY + 380, "Version", g.disc_version[0] ? g.disc_version : "1.00");
    spec_row(kCardY + 434, "PSP Firmware", g.psp_system_ver[0] ? g.psp_system_ver : "1.50+");
    spec_row(kCardY + 488, "Size", sz[0] ? sz : "Built-in");
    spec_row(kCardY + 542, "Time played", pt);
    spec_row(kCardY + 596, "Profile", g.has_cfg ? "Custom" : "Default", g.has_cfg ? theme::kAccentBlueSoft : theme::kTextSecondary);

    draw_card_shell(kX1, kW1, 1u, UiIcon::Sliders, "Enhancements");
    const char* e_labels[5] = {
        "Display Shader", "Performance HUD",
        "Right Stick Camera", "DualSense Rumble", "Audio Filter",
    };
    char e_vals[5][48]{};
    std::snprintf(e_vals[0], sizeof(e_vals[0]), "%s", display_shader_long(active_game_cfg_.display_shader));
    std::snprintf(e_vals[1], sizeof(e_vals[1]), "%s", perf_hud_label(active_game_cfg_.perf_hud_mode));
    std::snprintf(e_vals[2], sizeof(e_vals[2]), "%s", rstick_label(active_game_cfg_.right_stick_mode));
    std::snprintf(e_vals[3], sizeof(e_vals[3]), "%u%%", static_cast<unsigned>(active_game_cfg_.rumble_strength));
    std::snprintf(e_vals[4], sizeof(e_vals[4]), "%s", audio_filter_name(active_game_cfg_.audio_filter));

    for (uint8_t r = 0u; r < 5u; ++r) {
        const int32_t ry = kCardY + 92 + static_cast<int32_t>(r) * 92;
        const bool sel = (game_hub_card_ == 1u && game_hub_row_ == r);
        canvas.fill_rounded_rect(kX1 + 24, ry, kW1 - 48, 74, 14, sel ? theme::kGlassFocus : rgba(255, 255, 255, 10));
        if (sel) canvas.stroke_rounded_rect(kX1 + 24, ry, kW1 - 48, 74, 14, 2, theme::kFocusRing);
        font.draw_text(canvas, kX1 + 42, ry + 12, e_labels[r], FontSize::Caption, theme::kTextSecondary);
        char vbuf[64];
        std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", e_vals[r]);
        font.draw_text(canvas, kX1 + 42, ry + 38, vbuf, sel ? FontSize::BodyBold : FontSize::Body,
                       sel ? theme::kTextPrimary : theme::kAccentBlueSoft);
    }
    canvas.fill_rounded_rect(kX1 + 24, kCardY + 572, kW1 - 48, 72, 14, rgba(255, 255, 255, 8));
    canvas.stroke_rounded_rect(kX1 + 24, kCardY + 572, kW1 - 48, 72, 14, 1, theme::kGlassBorder);
    font.draw_text(canvas, kX1 + 42, kCardY + 586, "Output Resolution", FontSize::Caption, theme::kTextMuted);
    font.draw_text(canvas, kX1 + 42, kCardY + 610, "HD 4X Fullscreen (Always Max)", FontSize::BodyBold, theme::kAccentEmerald);

    draw_card_shell(kX2, kW2, 2u, UiIcon::Save, "Saves & Captures");
    size_t matched_saves = 0u;
    for (size_t s = 0u; s < save_count_ && matched_saves < 4u; ++s) {
        const bool match = (g.disc_id[0] != '\0' && std::strncmp(saves_[s].folder, g.disc_id, std::strlen(g.disc_id)) == 0);
        if (!match) continue;
        const int32_t ry = kCardY + 90 + static_cast<int32_t>(matched_saves) * 98;
        canvas.fill_rounded_rect(kX2 + 24, ry, kW2 - 48, 84, 14, rgba(255, 255, 255, 12));
        canvas.stroke_rounded_rect(kX2 + 24, ry, kW2 - 48, 84, 14, 1, theme::kGlassBorder);
        if (saves_[s].icon_rgba && saves_[s].icon_w > 0u) {
            canvas.blit_image_rounded(kX2 + 36, ry + 12, 104, 60, saves_[s].icon_rgba, saves_[s].icon_w, saves_[s].icon_h, 8);
        } else {
            canvas.fill_rounded_rect(kX2 + 36, ry + 12, 104, 60, 8, theme::kGlassElevated);
            font.draw_text(canvas, kX2 + 64, ry + 32, "Save", FontSize::Caption, theme::kTextSecondary);
        }
        const char* stitle = saves_[s].savedata_title[0] ? saves_[s].savedata_title : saves_[s].folder;
        const char* sdet = saves_[s].savedata_detail[0] ? saves_[s].savedata_detail : "PSP Save Data";
        font.draw_text_ellipsis(canvas, kX2 + 154, ry + 16, kW2 - 190, stitle, FontSize::BodyBold, theme::kTextPrimary, false);
        font.draw_text_ellipsis(canvas, kX2 + 154, ry + 48, kW2 - 190, sdet, FontSize::Caption, theme::kTextSecondary, false);
        ++matched_saves;
    }
    if (matched_saves == 0u) {
        font.draw_text(canvas, kX2 + 32, kCardY + 114, "No saves for this game yet.", FontSize::Body, theme::kTextSecondary);
        font.draw_text(canvas, kX2 + 32, kCardY + 150, "In-game saves persist automatically.", FontSize::Caption, theme::kTextMuted);
    }

    size_t matched_shots = 0u;
    for (size_t i = 0u; i < screenshot_count_; ++i) {
        if (g.disc_id[0] != '\0' && std::strcmp(screenshots_[i].disc_id, g.disc_id) == 0) ++matched_shots;
    }
    canvas.fill_rounded_rect(kX2 + 24, kCardY + 516, kW2 - 48, 140, 16, rgba(255, 255, 255, 12));
    canvas.stroke_rounded_rect(kX2 + 24, kCardY + 516, kW2 - 48, 140, 16, 1, theme::kGlassBorder);
    font.draw_icon(canvas, kX2 + 44, kCardY + 538, UiIcon::Camera, FontSize::Body, theme::kTextPrimary);
    char cap_line[64];
    std::snprintf(cap_line, sizeof(cap_line), "Screenshots: %zu", matched_shots);
    font.draw_text(canvas, kX2 + 78, kCardY + 538, cap_line, FontSize::BodyBold, theme::kTextPrimary);
    font.draw_text(canvas, kX2 + 44, kCardY + 576, "Press Touchpad in-game to capture.", FontSize::Caption, theme::kTextSecondary);
    font.draw_text(canvas, kX2 + 44, kCardY + 608, "Press X to open Media gallery.", FontSize::Caption, theme::kAccentBlueSoft);

    int32_t bx = 96;
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Select", theme::kTextPrimary);
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "Back", theme::kTextSecondary);
    (void)font.draw_options_badge(canvas, bx, 1002, "Options", theme::kTextSecondary);
    draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
}

void UiShell::draw_games_grid_view(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    canvas.fill_frosted_glass(0, 0, 1920, 1080, 0, rgba(9, 11, 16, 206), 0u);

    int32_t fx = 96;
    constexpr int32_t fy = 148;
    for (uint8_t f = 0u; f < static_cast<uint8_t>(LibraryFilter::Count); ++f) {
        const auto ff = static_cast<LibraryFilter>(f);
        const bool active = (ff == filter_);
        const char* lbl = filter_name(ff);
        const FontSize fs = active ? FontSize::BodyBold : FontSize::Body;
        const int32_t tw = font.measure_text(lbl, fs);
        font.draw_text(canvas, fx, fy, lbl, fs, active ? theme::kTextPrimary : theme::kTextMuted);
        if (active) canvas.fill_pill(fx + (tw - 32) / 2, fy + 32, 32, 4, theme::kAccentPsBlue);
        fx += tw + 36;
    }

    char cnt[64];
    if (search_query_[0] != '\0') {
        std::snprintf(cnt, sizeof(cnt), "Search: \"%s\"  (%zu games)", search_query_, filtered_count_);
    } else {
        std::snprintf(cnt, sizeof(cnt), "%zu games", filtered_count_);
    }
    font.draw_text(canvas, 1824 - font.measure_text(cnt, FontSize::Body), fy, cnt, FontSize::Body,
                   search_query_[0] != '\0' ? theme::kAccentBlueSoft : theme::kTextSecondary);

    constexpr int32_t kTile = 340;
    constexpr int32_t kGapX = 122;
    constexpr int32_t kGapY = 64;
    constexpr int32_t kStartX = 96;
    constexpr int32_t kStartY = 216;
    const size_t top_row = (filtered_cursor_ / 4u >= 2u) ? (filtered_cursor_ / 4u - 1u) : 0u;

    for (size_t fi = top_row * 4u; fi < filtered_count_ && fi < (top_row + 2u) * 4u + 4u; ++fi) {
        const size_t rel = fi - top_row * 4u;
        const int32_t row = static_cast<int32_t>(rel / 4u);
        const int32_t col = static_cast<int32_t>(rel % 4u);
        if (row >= 2) break;
        const int32_t x = kStartX + col * (kTile + kGapX);
        const int32_t y = kStartY + row * (kTile + kGapY);
        const bool sel = (fi == filtered_cursor_);
        const auto& g = games_[filtered_indices_[fi]];

        canvas.draw_drop_shadow(x, y, kTile, kTile, 24, sel ? 14 : 8, sel ? 130u : 80u);
        if (g.has_icon && g.icon_rgba) {
            canvas.blit_image_cover_rounded(x, y, kTile, kTile, g.icon_rgba, g.icon_w, g.icon_h, 24, 255u);
        } else {
            draw_fallback_cover_tile(canvas, font, x, y, kTile, 24, g, sel);
        }

        if (sel) {
            canvas.stroke_rounded_rect(x - 2, y - 2, kTile + 4, kTile + 4, 26, 2, theme::kFocusRing);
        } else {
            canvas.stroke_rounded_rect(x, y, kTile, kTile, 24, 1, theme::kGlassBorder);
        }
        font.draw_text_ellipsis(canvas, x + 4, y + kTile + 14, kTile - 8, g.title,
                                sel ? FontSize::BodyBold : FontSize::Body,
                                sel ? theme::kTextPrimary : theme::kTextSecondary, true);
    }

    int32_t bx = 96;
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Play", theme::kTextPrimary);
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Triangle, "Search", theme::kTextSecondary);
    bx += font.draw_keycap_badge(canvas, bx, 1002, "L2/R2", "Filter", theme::kTextSecondary);
    bx += font.draw_options_badge(canvas, bx, 1002, "Options", theme::kTextSecondary);
    if (search_query_[0] != '\0') {
        (void)font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "Clear Search", theme::kAccentBlueSoft);
    }
    draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
}

void UiShell::draw_game_settings_drawer(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    // Authentic PS5-style floating right-side Options context menu (compact, sleek, ALL settings inside!)
    const float t = clamp_01(drawer_slide_.value);
    const uint8_t scrim_a = static_cast<uint8_t>(t * 140.0f);
    canvas.fill_rect(0, 0, 1920, 1080, rgba(5, 7, 11, scrim_a));

    constexpr int32_t kMW = 520;
    const int32_t row_h = (options_page_ == 0u) ? 62 : 70;
    const uint8_t nrows = (options_page_ == 0u) ? kOptionsRootCount
                        : (options_page_ == 1u) ? kOptionsGameCfgCount
                                                : kOptionsConsoleCfgCount;
    const int32_t kMH = std::min<int32_t>(840, 140 + static_cast<int32_t>(nrows) * row_h + 68);
    const int32_t mx = 1920 - static_cast<int32_t>(static_cast<float>(kMW + 64) * t);
    const int32_t my = (1080 - kMH) / 2;

    canvas.draw_drop_shadow(mx, my, kMW, kMH, 24, 18, 165u);
    canvas.fill_frosted_glass(mx, my, kMW, kMH, 24, rgba(17, 20, 29, 236), 52u);
    canvas.stroke_rounded_rect(mx, my, kMW, kMH, 24, 1, rgba(255, 255, 255, 42));

    const char* hdr = (options_page_ == 0u) ? "Options"
                    : (options_page_ == 1u) ? "Game Settings"
                                            : "Console Settings";
    font.draw_text(canvas, mx + 32, my + 28, hdr, FontSize::Heading, theme::kTextPrimary);
    if (options_page_ != 2u && selected_game_ < game_count_) {
        font.draw_text_ellipsis(canvas, mx + 32, my + 66, kMW - 64, games_[selected_game_].title,
                                FontSize::Caption, theme::kTextSecondary, false);
    } else if (options_page_ == 2u) {
        font.draw_text(canvas, mx + 32, my + 66, "Global Emulator Defaults", FontSize::Caption, theme::kTextSecondary);
    }
    canvas.fill_rect(mx + 32, my + 100, kMW - 64, 1, theme::kGlassBorder);

    if (options_page_ == 0u) {
        char fav_lbl[32];
        const bool is_fav = (selected_game_ < game_count_ && games_[selected_game_].favorite);
        std::snprintf(fav_lbl, sizeof(fav_lbl), "%s", is_fav ? "Remove from Favorites" : "Add to Favorites");

        const char* items[kOptionsRootCount] = {
            "Play Game",
            "Game Settings",
            "Console Settings",
            fav_lbl,
            "Game Details & Saves",
            delete_armed_ ? "Confirm Delete (Press X Again)" : "Delete Game",
            (hub_ == ConsoleHub::Library || grid_view_open_) ? "My Games Carousel" : "Library Grid View",
            "Rescan Games",
            "Emulator Debug",
        };
        const bool has_chevron[kOptionsRootCount] = {false, true, true, false, true, false, false, false, true};

        for (uint8_t r = 0u; r < kOptionsRootCount; ++r) {
            const int32_t ry = my + 114 + static_cast<int32_t>(r) * row_h;
            const bool sel = (r == game_drawer_row_);
            const bool is_del_armed = (r == 5u && delete_armed_);
            const uint32_t bg = is_del_armed ? theme::kAccentRose
                              : (sel ? theme::kTextPrimary : rgba(255, 255, 255, 0));
            canvas.fill_rounded_rect(mx + 22, ry, kMW - 44, row_h - 8, 14, bg);
            const uint32_t fg = is_del_armed ? theme::kTextPrimary
                              : (sel ? theme::kBgAbyss : ((r == 5u) ? theme::kAccentRose : theme::kTextPrimary));
            font.draw_text(canvas, mx + 40, ry + 15, items[r], sel ? FontSize::BodyBold : FontSize::Body, fg);
            if (has_chevron[r]) {
                font.draw_icon(canvas, mx + kMW - 54, ry + 15, UiIcon::ChevronRight, FontSize::Body,
                               sel ? theme::kBgAbyss : theme::kTextMuted);
            }
        }
    } else if (options_page_ == 1u) {
        const char* labels[kOptionsGameCfgCount] = {
            "Display Shader", "Performance HUD",
            "Right Stick Camera", "DualSense Rumble", "Audio Filter",
        };
        char vals[kOptionsGameCfgCount][48]{};
        std::snprintf(vals[0], sizeof(vals[0]), "%s", display_shader_long(active_game_cfg_.display_shader));
        std::snprintf(vals[1], sizeof(vals[1]), "%s", perf_hud_label(active_game_cfg_.perf_hud_mode));
        std::snprintf(vals[2], sizeof(vals[2]), "%s", rstick_label(active_game_cfg_.right_stick_mode));
        std::snprintf(vals[3], sizeof(vals[3]), "%u%%", static_cast<unsigned>(active_game_cfg_.rumble_strength));
        std::snprintf(vals[4], sizeof(vals[4]), "%s", audio_filter_name(active_game_cfg_.audio_filter));

        for (uint8_t r = 0u; r < kOptionsGameCfgCount; ++r) {
            const int32_t ry = my + 114 + static_cast<int32_t>(r) * row_h;
            const bool sel = (r == game_drawer_row_);
            canvas.fill_rounded_rect(mx + 22, ry, kMW - 44, row_h - 8, 14, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
            if (sel) canvas.stroke_rounded_rect(mx + 22, ry, kMW - 44, row_h - 8, 14, 2, theme::kFocusRing);
            font.draw_text(canvas, mx + 38, ry + 8, labels[r], FontSize::Caption, theme::kTextSecondary);
            char vbuf[60];
            std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", vals[r]);
            font.draw_text(canvas, mx + 38, ry + 32, vbuf, sel ? FontSize::BodyBold : FontSize::Body,
                           sel ? theme::kTextPrimary : theme::kAccentBlueSoft);
        }
    } else {
        const char* labels[kOptionsConsoleCfgCount] = {
            "Default Shader", "Default Perf HUD",
            "Audio Filter", "UI Sound Effects", "Game Hover Music", "Rumble Strength",
            "Menu Haptics", "Fast Boot",
        };
        char vals[kOptionsConsoleCfgCount][40]{};
        std::snprintf(vals[0], sizeof(vals[0]), "%s", display_shader_long(settings_.default_display_shader));
        std::snprintf(vals[1], sizeof(vals[1]), "%s", perf_hud_label(settings_.default_perf_hud_mode));
        std::snprintf(vals[2], sizeof(vals[2]), "%s", audio_filter_name(settings_.default_audio_filter));
        std::snprintf(vals[3], sizeof(vals[3]), "%s", settings_.sfx_enabled ? "On" : "Off");
        std::snprintf(vals[4], sizeof(vals[4]), "%s", settings_.hover_music_enabled ? "On" : "Off");
        std::snprintf(vals[5], sizeof(vals[5]), "%u%%", static_cast<unsigned>(settings_.default_rumble_strength));
        std::snprintf(vals[6], sizeof(vals[6]), "%s", settings_.ui_haptics_enabled ? "On" : "Off");
        std::snprintf(vals[7], sizeof(vals[7]), "%s", settings_.fast_boot ? "Fast" : "Standard");

        const int32_t c_row_h = 66;
        for (uint8_t r = 0u; r < kOptionsConsoleCfgCount; ++r) {
            const int32_t ry = my + 114 + static_cast<int32_t>(r) * c_row_h;
            const bool sel = (r == game_drawer_row_);
            canvas.fill_rounded_rect(mx + 22, ry, kMW - 44, c_row_h - 8, 12, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
            if (sel) canvas.stroke_rounded_rect(mx + 22, ry, kMW - 44, c_row_h - 8, 12, 2, theme::kFocusRing);
            font.draw_text(canvas, mx + 38, ry + 17, labels[r], sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary);
            char vbuf[52];
            std::snprintf(vbuf, sizeof(vbuf), sel ? "< %s >" : "%s", vals[r]);
            const int32_t vw = font.measure_text(vbuf, FontSize::Body);
            font.draw_text(canvas, mx + kMW - 38 - vw, ry + 17, vbuf, FontSize::Body,
                           sel ? theme::kTextPrimary : theme::kAccentBlueSoft);
        }
    }

    int32_t bx = mx + 32;
    const int32_t by = my + kMH - 46;
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Cross, options_page_ == 0u ? "Select" : "Change", theme::kTextPrimary);
    (void)font.draw_face_badge(canvas, bx, by, UiIcon::Circle, options_page_ == 0u ? "Close" : "Back", theme::kTextSecondary);
}

void UiShell::draw_debug_panel(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept {
    canvas.fill_rect(0, 0, 1920, 1080, rgba(5, 7, 11, 210));
    constexpr int32_t kX = 96;
    constexpr int32_t kY = 128;
    constexpr int32_t kW = 1728;
    constexpr int32_t kH = 842;

    canvas.draw_drop_shadow(kX, kY, kW, kH, 24, 16, 150u);
    canvas.fill_frosted_glass(kX, kY, kW, kH, 24, rgba(14, 17, 25, 240), 48u);
    canvas.stroke_rounded_rect(kX, kY, kW, kH, 24, 1, rgba(255, 255, 255, 46));

    font.draw_text(canvas, kX + 36, kY + 28, "P5PSP Emulator Debug", FontSize::Heading, theme::kTextPrimary);

    // 3 Debug Sub-tabs
    const char* dtabs[3] = {"Performance & Hardware", "Emulation Session", "Live Log Console"};
    int32_t tx = kX + 460;
    for (uint8_t i = 0u; i < 3u; ++i) {
        const bool active = (debug_tab_ == i);
        const FontSize fs = active ? FontSize::BodyBold : FontSize::Body;
        const int32_t tw = font.measure_text(dtabs[i], fs);
        font.draw_text(canvas, tx, kY + 32, dtabs[i], fs, active ? theme::kTextPrimary : theme::kTextMuted);
        if (active) canvas.fill_pill(tx + (tw - 48) / 2, kY + 64, 48, 4, theme::kAccentPsBlue);
        tx += tw + 44;
    }
    canvas.fill_rect(kX + 36, kY + 78, kW - 72, 1, theme::kGlassBorder);

    auto draw_kv = [&](int32_t x, int32_t y, int32_t w, const char* k, const char* v, uint32_t vc = theme::kTextPrimary) {
        font.draw_text(canvas, x, y, k, FontSize::Body, theme::kTextSecondary);
        const int32_t vw = font.measure_text(v, FontSize::BodyBold);
        font.draw_text(canvas, x + w - vw, y, v, FontSize::BodyBold, vc);
        canvas.fill_rect(x, y + 36, w, 1, rgba(255, 255, 255, 14));
    };

    if (debug_tab_ == 0u) {
        // Left Column: UI & GPU Profiler
        const int32_t lx = kX + 40;
        const int32_t col_w = 796;
        font.draw_text(canvas, lx, kY + 102, "UI & Renderer Telemetry", FontSize::BodyBold, theme::kAccentBlueSoft);

        char b1[48], b2[48], b3[48], b4[48], b5[48], b6[48], b7[48];
        std::snprintf(b1, sizeof(b1), "%.1f FPS  (#%llu)", diag_.ui_fps, static_cast<unsigned long long>(diag_.ui_frame_count));
        std::snprintf(b2, sizeof(b2), "%u us (%.2f ms)", diag_.ui_gpu_bg_us, static_cast<float>(diag_.ui_gpu_bg_us) * 0.001f);
        std::snprintf(b3, sizeof(b3), "%u us (%.2f ms)", diag_.ui_cpu_us, static_cast<float>(diag_.ui_cpu_us) * 0.001f);
        std::snprintf(b4, sizeof(b4), "%u us (%.2f ms)", diag_.ui_blit_us, static_cast<float>(diag_.ui_blit_us) * 0.001f);
        std::snprintf(b5, sizeof(b5), "%s  |  Blur=%s", diag_.rdna2_active ? "RDNA2 Active" : "CPU Fallback",
                      diag_.frosted_blur_active ? "On" : "Skipped");
        std::snprintf(b6, sizeof(b6), "%s  |  Queue=%u fr", diag_.audio_ready ? "48kHz Active" : "Offline", diag_.audio_queued_frames);
        std::snprintf(b7, sizeof(b7), "%s  (Setting=%s)",
                      (sfx && sfx->is_music_playing()) ? "PLAYING" : "STOPPED",
                      settings_.hover_music_enabled ? "On" : "Off");

        draw_kv(lx, kY + 148, col_w, "Launcher Frame Rate", b1, diag_.ui_fps >= 55.0f ? theme::kAccentEmerald : theme::kAccentGold);
        draw_kv(lx, kY + 202, col_w, "RDNA2 Backdrop Pass (gpu_bg)", b2);
        draw_kv(lx, kY + 256, col_w, "CPU UI Compositor (cpu_ui)", b3, diag_.ui_cpu_us < 8000u ? theme::kAccentEmerald : theme::kAccentRose);
        draw_kv(lx, kY + 310, col_w, "Tiled VideoOut Blit (blit)", b4);
        draw_kv(lx, kY + 364, col_w, "GPU Compute Pipeline", b5, diag_.rdna2_active ? theme::kAccentEmerald : theme::kAccentGold);
        draw_kv(lx, kY + 418, col_w, "Hardware Audio Ring", b6);
        draw_kv(lx, kY + 472, col_w, "SND0 Hover Theme Music", b7, (sfx && sfx->is_music_playing()) ? theme::kAccentGold : theme::kTextSecondary);

        // Right Column: Core Hardware Self-Test & Input
        const int32_t rx = kX + 892;
        font.draw_text(canvas, rx, kY + 102, "Core Diagnostics & Input", FontSize::BodyBold, theme::kAccentBlueSoft);

        char r1[96], r2[48], r3[64], r4[64], r5[64];
        std::snprintf(r1, sizeof(r1), "DMEM=%s MIR=%s CPU=%s VFPU=%s LDR=%s GE=%s",
                      diag_.memory_ready ? "OK" : "NO", diag_.mirror_ok ? "OK" : "NO",
                      diag_.cpu_ok ? "OK" : "NO", diag_.fpu_vfpu_ok ? "OK" : "NO",
                      diag_.loader_ok ? "OK" : "NO", diag_.hle_ge_ok ? "OK" : "NO");
        std::snprintf(r2, sizeof(r2), "%u lanes  |  Bus Faults=%llu", diag_.worker_lanes, static_cast<unsigned long long>(diag_.bus_faults));
        std::snprintf(r3, sizeof(r3), "%s  |  BTN=0x%06X", diag_.pad_connected ? "Connected" : "Waiting", diag_.pad_buttons);
        std::snprintf(r4, sizeof(r4), "L(%u,%u)  R(%u,%u)  L2=%u R2=%u",
                      diag_.pad_lx, diag_.pad_ly, diag_.pad_rx, diag_.pad_ry, diag_.pad_l2, diag_.pad_r2);
        std::snprintf(r5, sizeof(r5), "%zu games  |  %zu saves  |  %zu captures", game_count_, save_count_, screenshot_count_);

        draw_kv(rx, kY + 148, col_w, "Self-Test Matrix", diag_.self_test_passed() ? "PASS" : "FAIL",
                diag_.self_test_passed() ? theme::kAccentEmerald : theme::kAccentRose);
        font.draw_text(canvas, rx, kY + 196, r1, FontSize::Caption, theme::kTextSecondary);
        draw_kv(rx, kY + 240, col_w, "Zen 2 Worker Pool", r2);
        draw_kv(rx, kY + 294, col_w, "DualSense Controller", r3);
        draw_kv(rx, kY + 348, col_w, "Analog Axes & Triggers", r4);
        draw_kv(rx, kY + 402, col_w, "Indexed Storage", r5);

        font.draw_text(canvas, rx, kY + 468, "GPU Probe Summary", FontSize::Caption, theme::kTextMuted);
        font.draw_text_ellipsis(canvas, rx, kY + 494, col_w,
                                diag_.gpu_probe_summary[0] ? diag_.gpu_probe_summary : "RDNA2 gfx1013 Ready",
                                FontSize::Body, theme::kTextPrimary, false);

        // Export path hint banner
        canvas.fill_rounded_rect(lx, kY + 564, kW - 80, 152, 16, rgba(255, 255, 255, 8));
        canvas.stroke_rounded_rect(lx, kY + 564, kW - 80, 152, 16, 1, theme::kGlassBorder);
        font.draw_text(canvas, lx + 28, kY + 586, "Shareable Debug Report", FontSize::BodyBold, theme::kTextPrimary);
        font.draw_text(canvas, lx + 28, kY + 624, "Press X to dump full telemetry + last 64 emulator log lines to:", FontSize::Body, theme::kTextSecondary);
        font.draw_text(canvas, lx + 28, kY + 662, "/download0/debug/p5psp_debug_report.txt   &   /data/homebrew/PPSA99201/debug_report.txt",
                       FontSize::Caption, theme::kAccentBlueSoft);
    } else if (debug_tab_ == 1u) {
        const int32_t lx = kX + 40;
        const int32_t col_w = 796;
        const int32_t rx = kX + 892;
        font.draw_text(canvas, lx, kY + 102, "Last / Active PSP Emulation Session", FontSize::BodyBold, theme::kAccentBlueSoft);

        if (diag_.last_session_frames == 0u) {
            font.draw_text(canvas, lx, kY + 160, "No PSP game session recorded yet since launch.", FontSize::Heading, theme::kTextSecondary);
            font.draw_text(canvas, lx, kY + 210, "Launch any game and return here to inspect exact EMU / GE GPU / CPU cycle telemetry.",
                           FontSize::Body, theme::kTextMuted);
        } else {
            char s1[64], s2[64], s3[64], s4[64], s5[64], s6[64], s7[64], s8[64];
            std::snprintf(s1, sizeof(s1), "%.1f FPS  (%llu frames)", diag_.last_emu_fps, static_cast<unsigned long long>(diag_.last_session_frames));
            std::snprintf(s2, sizeof(s2), "%u us (%.2f ms)", diag_.last_emu_us, static_cast<float>(diag_.last_emu_us) * 0.001f);
            std::snprintf(s3, sizeof(s3), "%u us (%.2f ms)", diag_.last_blit_us, static_cast<float>(diag_.last_blit_us) * 0.001f);
            std::snprintf(s4, sizeof(s4), "%llu calls  (last %u us)", static_cast<unsigned long long>(diag_.last_ge_gpu_dispatches), diag_.last_ge_gpu_us);
            std::snprintf(s5, sizeof(s5), "%u cycles/frame", diag_.last_cycles_per_frame);
            std::snprintf(s6, sizeof(s6), "%u blocks", diag_.last_compiled_blocks);
            std::snprintf(s7, sizeof(s7), "%u NIDs", diag_.last_unresolved_nids);
            std::snprintf(s8, sizeof(s8), "%s  |  %s", render_mode_short(diag_.last_render_mode), display_shader_long(diag_.last_display_shader));

            draw_kv(lx, kY + 148, col_w, "Title", diag_.last_game_title[0] ? diag_.last_game_title : "Unknown");
            draw_kv(lx, kY + 202, col_w, "Disc ID", diag_.last_game_disc_id[0] ? diag_.last_game_disc_id : "LOCAL");
            draw_kv(lx, kY + 256, col_w, "Session Frame Rate", s1, diag_.last_emu_fps >= 28.0f ? theme::kAccentEmerald : theme::kAccentGold);
            draw_kv(lx, kY + 310, col_w, "Avg Emulation Frame (emu)", s2);
            draw_kv(lx, kY + 364, col_w, "Avg Present / Blit (blit)", s3);

            draw_kv(rx, kY + 148, col_w, "RDNA2 GE GPU Dispatches", s4);
            draw_kv(rx, kY + 202, col_w, "Allegrex CPU Cycles", s5);
            draw_kv(rx, kY + 256, col_w, "Compiled Threaded Blocks", s6);
            draw_kv(rx, kY + 310, col_w, "Unresolved HLE NIDs", s7, diag_.last_unresolved_nids == 0u ? theme::kAccentEmerald : theme::kAccentGold);
            draw_kv(rx, kY + 364, col_w, "Render Mode & Shader", s8);
        }
    } else {
        // Tab 2: Live Rolling [P5PSP] Log Console!
        char log_lines[platform::kDebugLogMaxEntries][platform::kDebugLogLineCap]{};
        uint64_t total_logs = 0u;
        const size_t n_logs = platform::get_recent_logs(log_lines, platform::kDebugLogMaxEntries, &total_logs);
        char lhdr[96];
        std::snprintf(lhdr, sizeof(lhdr), "Live Emulator Log Ring (%zu buffered / %llu total)  -  Up/Down to scroll",
                      n_logs, static_cast<unsigned long long>(total_logs));
        font.draw_text(canvas, kX + 40, kY + 98, lhdr, FontSize::BodyBold, theme::kAccentBlueSoft);

        canvas.fill_rounded_rect(kX + 36, kY + 138, kW - 72, 608, 16, rgba(8, 10, 15, 224));
        canvas.stroke_rounded_rect(kX + 36, kY + 138, kW - 72, 608, 16, 1, theme::kGlassBorder);

        constexpr size_t kVisRows = 20u;
        const size_t end_idx = (n_logs > debug_log_scroll_) ? (n_logs - debug_log_scroll_) : 0u;
        const size_t start_idx = (end_idx > kVisRows) ? (end_idx - kVisRows) : 0u;
        for (size_t i = start_idx; i < end_idx; ++i) {
            const int32_t ry = kY + 154 + static_cast<int32_t>(i - start_idx) * 29;
            font.draw_text_ellipsis(canvas, kX + 54, ry, kW - 108, log_lines[i], FontSize::Caption, theme::kTextSecondary, false);
        }
        if (n_logs == 0u) {
            font.draw_text(canvas, kX + 54, kY + 168, "No log entries captured yet.", FontSize::Body, theme::kTextMuted);
        }
    }

    int32_t bx = kX + 36;
    const int32_t by = kY + kH - 54;
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Cross, "Export Debug Report", theme::kTextPrimary);
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Triangle, debug_hud_enabled_ ? "Hide Live HUD" : "Show Live HUD", theme::kTextSecondary);
    bx += font.draw_face_badge(canvas, bx, by, UiIcon::Square, "Stop Audio", theme::kTextSecondary);
    bx += font.draw_keycap_badge(canvas, bx, by, "L2/R2", "Tab", theme::kTextSecondary);
    (void)font.draw_face_badge(canvas, bx, by, UiIcon::Circle, "Close", theme::kTextSecondary);
}

void UiShell::draw_live_debug_hud(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept {
    if (!debug_hud_enabled_) return;
    char bar[160];
    std::snprintf(bar,
                  sizeof(bar),
                  "DBG  %.0f FPS  |  GPU %uus  CPU %uus  BLIT %uus  |  %s  |  SND0:%s",
                  diag_.ui_fps,
                  diag_.ui_gpu_bg_us,
                  diag_.ui_cpu_us,
                  diag_.ui_blit_us,
                  diag_.rdna2_active ? "RDNA2" : "CPU",
                  (sfx && sfx->is_music_playing()) ? "ON" : "OFF");
    const int32_t bw = font.measure_text(bar, FontSize::Caption) + 32;
    canvas.fill_rounded_rect(96, 120, bw, 32, 12, rgba(9, 11, 16, 218));
    canvas.stroke_rounded_rect(96, 120, bw, 32, 12, 1, with_alpha(theme::kAccentPsBlue, 180u));
    font.draw_text(canvas, 112, 128, bar, FontSize::Caption, theme::kTextPrimary);
}

void UiShell::draw_saves_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const int32_t sx = static_cast<int32_t>(hub_slide_offset_.value);

    if (!tab_panel_open_) {
        // Clean single-column Media list — select an item with X to open its dedicated panel!
        constexpr int32_t kLW = 880;
        constexpr int32_t kLH = 588;
        const int32_t lx = (1920 - kLW) / 2 + sx;
        constexpr int32_t ly = 224;

        canvas.draw_drop_shadow(lx, ly, kLW, kLH, 24, 14, 118u);
        canvas.fill_frosted_glass(lx, ly, kLW, kLH, 24, rgba(16, 19, 27, 214), 46u);
        canvas.stroke_rounded_rect(lx, ly, kLW, kLH, 24, 1, theme::kGlassBorder);

        font.draw_text(canvas, lx + 42, ly + 32, "Media", FontSize::Heading, theme::kTextPrimary);
        canvas.fill_rect(lx + 42, ly + 82, kLW - 84, 1, theme::kGlassBorder);

        char sub0[64], sub1[64];
        std::snprintf(sub0, sizeof(sub0), "%zu PSP save folder%s stored on memory stick",
                      save_count_, save_count_ == 1u ? "" : "s");
        std::snprintf(sub1, sizeof(sub1), "%zu captured in-game screenshot%s",
                      screenshot_count_, screenshot_count_ == 1u ? "" : "s");
        const char* titles[4] = {"Saved Data", "Captures Gallery", "USB Backup & Restore", "Save States"};
        const char* subs[4] = {
            sub0,
            sub1,
            "Export or import saves and per-game configs",
            "Quick-resume emulator save state slots",
        };
        const UiIcon icons[4] = {UiIcon::Save, UiIcon::Camera, UiIcon::Folder, UiIcon::Sparkles};

        for (uint8_t i = 0u; i < 4u; ++i) {
            const int32_t ry = ly + 108 + static_cast<int32_t>(i) * 110;
            const bool sel = (i == media_menu_idx_);
            canvas.fill_rounded_rect(lx + 34, ry, kLW - 68, 92, 16, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
            if (sel) {
                canvas.stroke_rounded_rect(lx + 34, ry, kLW - 68, 92, 16, 2, theme::kFocusRing);
                canvas.fill_pill(lx + 34, ry + 20, 4, 52, theme::kAccentPsBlue);
            }
            font.draw_icon(canvas, lx + 64, ry + 32, icons[i], FontSize::Heading, sel ? theme::kTextPrimary : theme::kTextMuted);
            font.draw_text(canvas, lx + 114, ry + 18, titles[i], sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary);
            font.draw_text(canvas, lx + 114, ry + 52, subs[i], FontSize::Caption, theme::kTextSecondary);
            font.draw_icon(canvas, lx + kLW - 76, ry + 34, UiIcon::ChevronRight, FontSize::Body,
                           sel ? theme::kTextPrimary : theme::kTextMuted);
        }

        int32_t bx = 96;
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Open", theme::kTextPrimary);
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "My games", theme::kTextSecondary);
        (void)font.draw_options_badge(canvas, bx, 1002, "Options", theme::kTextSecondary);
        draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
        return;
    }

    // Dedicated opened panel for the chosen Media item
    constexpr int32_t kPW = 1360;
    constexpr int32_t kPH = 790;
    const int32_t px = (1920 - kPW) / 2 + sx;
    constexpr int32_t py = 156;

    canvas.draw_drop_shadow(px, py, kPW, kPH, 24, 14, 120u);
    canvas.fill_frosted_glass(px, py, kPW, kPH, 24, rgba(16, 19, 27, 224), 46u);
    canvas.stroke_rounded_rect(px, py, kPW, kPH, 24, 1, rgba(255, 255, 255, 42));

    const char* titles[4] = {"Saved Data", "Captures Gallery", "USB Backup & Restore", "Save States"};
    font.draw_text(canvas, px + 44, py + 32, titles[media_menu_idx_ < 4u ? media_menu_idx_ : 0u],
                   FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(px + 44, py + 82, kPW - 88, 1, theme::kGlassBorder);

    if (media_menu_idx_ == 0u) {
        if (save_count_ == 0u) {
            font.draw_text(canvas, px + 48, py + 128, "No PSP save folders yet.", FontSize::BodyBold, theme::kTextPrimary);
            font.draw_text(canvas, px + 48, py + 168, "In-game saves persist automatically across reboots.", FontSize::Body, theme::kTextSecondary);
        } else {
            const size_t vis = std::min<size_t>(save_count_, 6u);
            const size_t top = (selected_save_ >= vis) ? (selected_save_ - vis + 1u) : 0u;
            for (size_t row = 0u; row < vis; ++row) {
                const size_t idx = top + row;
                const int32_t ry = py + 106 + static_cast<int32_t>(row) * 106;
                const bool sel = (idx == selected_save_);
                canvas.fill_rounded_rect(px + 40, ry, kPW - 80, 90, 14, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
                if (sel) canvas.stroke_rounded_rect(px + 40, ry, kPW - 80, 90, 14, 2, theme::kFocusRing);
                if (saves_[idx].icon_rgba && saves_[idx].icon_w > 0u) {
                    canvas.blit_image_rounded(px + 58, ry + 15, 108, 60, saves_[idx].icon_rgba, saves_[idx].icon_w, saves_[idx].icon_h, 8);
                } else {
                    canvas.fill_rounded_rect(px + 58, ry + 15, 108, 60, 8, theme::kGlassElevated);
                    font.draw_text(canvas, px + 88, ry + 36, "Save", FontSize::Caption, theme::kTextSecondary);
                }
                const char* primary = saves_[idx].savedata_title[0] ? saves_[idx].savedata_title : saves_[idx].folder;
                const char* detail = saves_[idx].savedata_detail[0] ? saves_[idx].savedata_detail
                                                                    : (saves_[idx].disc_id[0] ? saves_[idx].disc_id : "PSP Save Data");
                font.draw_text_ellipsis(canvas, px + 188, ry + 18, kPW - 260, primary, sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary, false);
                font.draw_text_ellipsis(canvas, px + 188, ry + 52, kPW - 260, detail, FontSize::Caption, theme::kTextSecondary, false);
            }
        }
    } else if (media_menu_idx_ == 1u) {
        if (screenshot_count_ == 0u) {
            font.draw_text(canvas, px + 48, py + 128, "No captures yet.", FontSize::BodyBold, theme::kTextPrimary);
            font.draw_text(canvas, px + 48, py + 168, "Press Touchpad in-game to open Control Center and capture a screenshot.", FontSize::Body, theme::kTextSecondary);
        } else {
            for (size_t i = 0u; i < std::min<size_t>(screenshot_count_, 9u); ++i) {
                const int32_t col = static_cast<int32_t>(i % 3u);
                const int32_t row = static_cast<int32_t>(i / 3u);
                const int32_t tx = px + 56 + col * 424;
                const int32_t ty = py + 112 + row * 214;
                const bool sel = (i == selected_shot_);
                canvas.fill_rounded_rect(tx, ty, 396, 196, 16, rgba(255, 255, 255, 10));
                if (screenshots_[i].thumb_rgba && screenshots_[i].thumb_w > 0u) {
                    canvas.blit_image_rounded(tx + 10, ty + 10, 376, 144, screenshots_[i].thumb_rgba,
                                              screenshots_[i].thumb_w, screenshots_[i].thumb_h, 10);
                }
                font.draw_text_ellipsis(canvas, tx + 14, ty + 162, 368, screenshots_[i].label, FontSize::Caption,
                                        sel ? theme::kTextPrimary : theme::kTextSecondary, false);
                canvas.stroke_rounded_rect(tx, ty, 396, 196, 16, sel ? 2 : 1, sel ? theme::kFocusRing : theme::kGlassBorder);
            }
        }
    } else if (media_menu_idx_ == 2u) {
        const char* acts[2] = {"Export Saves & Configs to USB", "Import Saves & Configs from Backup"};
        for (uint8_t a = 0u; a < 2u; ++a) {
            const int32_t ay = py + 120 + static_cast<int32_t>(a) * 96;
            const bool sel = (media_backup_row_ == a);
            canvas.fill_rounded_rect(px + 44, ay, kPW - 88, 76, 14, sel ? theme::kTextPrimary : rgba(255, 255, 255, 10));
            if (!sel) canvas.stroke_rounded_rect(px + 44, ay, kPW - 88, 76, 14, 1, theme::kGlassBorder);
            font.draw_text(canvas, px + 72, ay + 25, acts[a], sel ? FontSize::BodyBold : FontSize::Body,
                           sel ? theme::kBgAbyss : theme::kTextPrimary);
        }
        font.draw_text(canvas, px + 48, py + 344, "Backs up all PSP SAVEDATA folders and per-game configuration files.",
                       FontSize::Body, theme::kTextSecondary);
    } else {
        // Real 5-Slot Instant Save States (for currently selected game)
        const char* active_title = (selected_game_ < game_count_) ? games_[selected_game_].title : "Selected Game";
        char hdr_sub[96];
        std::snprintf(hdr_sub, sizeof(hdr_sub), "Active Game: %s  -  Press Touchpad -> States in-game to save", active_title);
        font.draw_text_ellipsis(canvas, px + 44, py + 94, kPW - 88, hdr_sub, FontSize::Caption, theme::kTextSecondary, false);

        for (uint8_t s = 0u; s < kMaxSaveStates; ++s) {
            const int32_t sy = py + 132 + static_cast<int32_t>(s) * 124;
            const bool sel = (selected_state_slot_ == s);
            const auto& st = save_states_[s];
            canvas.fill_rounded_rect(px + 44, sy, kPW - 88, 108, 16, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
            if (sel) {
                canvas.stroke_rounded_rect(px + 44, sy, kPW - 88, 108, 16, 2, theme::kFocusRing);
            } else {
                canvas.stroke_rounded_rect(px + 44, sy, kPW - 88, 108, 16, 1, theme::kGlassBorder);
            }

            if (st.occupied && st.thumb_rgba && st.thumb_w > 0u && st.thumb_h > 0u) {
                canvas.blit_image_rounded(px + 60, sy + 12, 148, 84, st.thumb_rgba, st.thumb_w, st.thumb_h, 10);
            } else {
                canvas.fill_rounded_rect(px + 60, sy + 12, 148, 84, 10, rgba(255, 255, 255, 10));
                font.draw_text(canvas, px + 106, sy + 44, st.occupied ? "Saved" : "Empty", FontSize::Caption, theme::kTextMuted);
            }

            char slot_title[96];
            if (st.occupied) {
                std::snprintf(slot_title, sizeof(slot_title), "Slot %u  -  %s",
                              static_cast<unsigned>(s + 1u),
                              st.game_title[0] ? st.game_title : active_title);
                char sz_buf[24]{};
                format_bytes(st.file_size_bytes, sz_buf, sizeof(sz_buf));
                char detail[96];
                std::snprintf(detail, sizeof(detail), "Frame #%llu   |   %s   |   Press X to Resume Instant State",
                              static_cast<unsigned long long>(st.vblank_count),
                              sz_buf[0] ? sz_buf : "Ready");
                font.draw_text_ellipsis(canvas, px + 228, sy + 24, kPW - 296, slot_title,
                                        sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary, false);
                font.draw_text_ellipsis(canvas, px + 228, sy + 58, kPW - 296, detail,
                                        FontSize::Caption, sel ? theme::kAccentBlueSoft : theme::kTextSecondary, false);
            } else {
                std::snprintf(slot_title, sizeof(slot_title), "Slot %u  -  Empty", static_cast<unsigned>(s + 1u));
                font.draw_text(canvas, px + 228, sy + 30, slot_title,
                               sel ? FontSize::BodyBold : FontSize::Body, sel ? theme::kTextPrimary : theme::kTextMuted);
                font.draw_text(canvas, px + 228, sy + 62, "Save from in-game Control Center (Touchpad -> States)",
                               FontSize::Caption, theme::kTextMuted);
            }
        }
    }

    int32_t bx = 96;
    if (media_menu_idx_ == 1u || media_menu_idx_ == 2u) {
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, media_menu_idx_ == 1u ? "View" : "Select", theme::kTextPrimary);
    } else if (media_menu_idx_ == 3u) {
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Load & Resume", theme::kTextPrimary);
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Triangle, "Delete Slot", theme::kTextSecondary);
    }
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "Back", theme::kTextSecondary);
    draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
}

void UiShell::draw_multiplayer_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const int32_t sx = static_cast<int32_t>(hub_slide_offset_.value);

    if (!tab_panel_open_) {
        // Clean single-column Network list (4 sections: Profile, Social/Friends/Chat, Local LAN, Online Hub)
        constexpr int32_t kLW = 880;
        constexpr int32_t kLH = 588;
        const int32_t lx = (1920 - kLW) / 2 + sx;
        constexpr int32_t ly = 216;

        canvas.draw_drop_shadow(lx, ly, kLW, kLH, 24, 14, 118u);
        canvas.fill_frosted_glass(lx, ly, kLW, kLH, 24, rgba(16, 19, 27, 214), 46u);
        canvas.stroke_rounded_rect(lx, ly, kLW, kLH, 24, 1, theme::kGlassBorder);

        font.draw_text(canvas, lx + 42, ly + 32, "Network", FontSize::Heading, theme::kTextPrimary);
        canvas.fill_rect(lx + 42, ly + 82, kLW - 84, 1, theme::kGlassBorder);

        char prof_sub[96];
        if (hub_state_.account_signed_in && hub_state_.account_username[0] != '\0') {
            std::snprintf(prof_sub, sizeof(prof_sub), "Signed in as @%s  |  Hosted %u, Joined %u",
                          hub_state_.account_username,
                          static_cast<unsigned>(hub_state_.account_rooms_hosted),
                          static_cast<unsigned>(hub_state_.account_rooms_joined));
        } else if (hub_state_.discord_link_code[0] != '\0') {
            std::snprintf(prof_sub, sizeof(prof_sub), "Guest (%s)  |  Sign in or Link Code: %s",
                          settings_.player_nickname[0] ? settings_.player_nickname : "Player",
                          hub_state_.discord_link_code);
        } else {
            std::snprintf(prof_sub, sizeof(prof_sub), "Guest (%s)  |  P5PSP Account, MAC & Link Code",
                          settings_.player_nickname[0] ? settings_.player_nickname : "Player");
        }
        char social_sub[96];
        size_t req_cnt = 0u;
        for (size_t i = 0u; i < hub_state_.social_count; ++i) {
            if (hub_state_.social_entries[i].status == 3u) ++req_cnt;
        }
        if (hub_state_.account_signed_in) {
            std::snprintf(social_sub, sizeof(social_sub), "%u friend(s) online  |  %zu request(s)  |  Friend DMs & Room Chat",
                          static_cast<unsigned>(hub_state_.account_friends_online), req_cnt);
        } else {
            std::snprintf(social_sub, sizeof(social_sub), "Link in P5PSP Discord (/link-ps5) for Friends, DMs & Room Chat");
        }
        char online_sub[96];
        if (hub_state_.connected) {
            std::snprintf(online_sub, sizeof(online_sub), "Connected to %s:%u  |  %u online, %zu room(s)",
                          hub_state_.hub_host, static_cast<unsigned>(hub_state_.hub_port),
                          hub_state_.online_players, hub_state_.room_count);
        } else {
            std::snprintf(online_sub, sizeof(online_sub), "Server %s:%u  |  Live rooms, website & Discord sync",
                          hub_state_.hub_host[0] ? hub_state_.hub_host : "192.168.12.171",
                          static_cast<unsigned>(hub_state_.hub_port ? hub_state_.hub_port : 27312u));
        }
        const char* titles[4] = {"Player Profile", "Social, Friends & Chat", "Local LAN Lobbies", "P5PSP Online Hub"};
        const char* subs[4] = {
            prof_sub,
            social_sub,
            "Zero-config home Wi-Fi / LAN UDP Ad-Hoc room discovery (Port 27313)",
            online_sub,
        };
        const UiIcon icons[4] = {UiIcon::User, UiIcon::Sparkles, UiIcon::Wifi, UiIcon::Globe};

        for (uint8_t i = 0u; i < 4u; ++i) {
            const int32_t ry = ly + 108 + static_cast<int32_t>(i) * 110;
            const bool sel = (i == net_menu_idx_);
            canvas.fill_rounded_rect(lx + 34, ry, kLW - 68, 92, 16, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
            if (sel) {
                canvas.stroke_rounded_rect(lx + 34, ry, kLW - 68, 92, 16, 2, theme::kFocusRing);
                canvas.fill_pill(lx + 34, ry + 20, 4, 52, theme::kAccentPsBlue);
            }
            font.draw_icon(canvas, lx + 64, ry + 32, icons[i], FontSize::Heading, sel ? theme::kTextPrimary : theme::kTextMuted);
            font.draw_text(canvas, lx + 114, ry + 18, titles[i], sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary);
            font.draw_text(canvas, lx + 114, ry + 52, subs[i], FontSize::Caption, theme::kTextSecondary);
            font.draw_icon(canvas, lx + kLW - 76, ry + 34, UiIcon::ChevronRight, FontSize::Body,
                           sel ? theme::kTextPrimary : theme::kTextMuted);
        }

        int32_t bx = 96;
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Open", theme::kTextPrimary);
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "My games", theme::kTextSecondary);
        (void)font.draw_options_badge(canvas, bx, 1002, "Options", theme::kTextSecondary);
        draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
        return;
    }

    // Dedicated opened panel for the chosen Network item
    constexpr int32_t kPW = 1280;
    constexpr int32_t kPH = 768;
    const int32_t px = (1920 - kPW) / 2 + sx;
    constexpr int32_t py = 164;

    canvas.draw_drop_shadow(px, py, kPW, kPH, 24, 14, 120u);
    canvas.fill_frosted_glass(px, py, kPW, kPH, 24, rgba(16, 19, 27, 224), 46u);
    canvas.stroke_rounded_rect(px, py, kPW, kPH, 24, 1, rgba(255, 255, 255, 42));

    const char* titles[4] = {"Player Profile", "Social, Friends & Chat", "Local LAN Lobbies", "P5PSP Online Hub"};
    font.draw_text(canvas, px + 44, py + 32, titles[net_menu_idx_ < 4u ? net_menu_idx_ : 0u],
                   FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(px + 44, py + 82, kPW - 88, 1, theme::kGlassBorder);

    if (net_menu_idx_ == 0u) {
        if (avatar_rgba_ && avatar_w_ > 0u && avatar_h_ > 0u) {
            canvas.blit_image_cover_rounded(px + 62, py + 120, 84, 84, avatar_rgba_, avatar_w_, avatar_h_, 42, 255u);
        } else {
            canvas.fill_circle(static_cast<float>(px + 104), static_cast<float>(py + 162), 42.0f, rgba(44, 52, 68, 236));
            const int32_t uw = font.icon_width(UiIcon::User, FontSize::Hero);
            font.draw_icon(canvas, px + 104 - uw / 2, py + 138, UiIcon::User, FontSize::Hero, theme::kTextPrimary);
        }
        canvas.stroke_rounded_rect(px + 62, py + 120, 84, 84, 42, 1, rgba(255, 255, 255, 88));
        canvas.fill_circle(static_cast<float>(px + 134), static_cast<float>(py + 132), 8.5f,
                           diag_.net_connected ? theme::kAccentPsBlue : theme::kTextMuted);

        char header_name[64];
        if (hub_state_.account_signed_in && hub_state_.account_username[0] != '\0') {
            std::snprintf(header_name, sizeof(header_name), "%s  (@%s)",
                          hub_state_.account_display_name[0] ? hub_state_.account_display_name : settings_.player_nickname,
                          hub_state_.account_username);
        } else {
            std::snprintf(header_name, sizeof(header_name), "%s  (Guest)", settings_.player_nickname);
        }
        font.draw_text_ellipsis(canvas, px + 168, py + 130, 820, header_name, FontSize::Heading, theme::kTextPrimary, true);
        char status_sub[96];
        if (hub_state_.account_signed_in) {
            std::snprintf(status_sub, sizeof(status_sub), "P5PSP Account Verified  -  Hosted: %u  |  Joined: %u  |  Friends Online: %u",
                          static_cast<unsigned>(hub_state_.account_rooms_hosted),
                          static_cast<unsigned>(hub_state_.account_rooms_joined),
                          static_cast<unsigned>(hub_state_.account_friends_online));
        } else if (diag_.net_connected) {
            if (diag_.net_is_wifi) {
                std::snprintf(status_sub, sizeof(status_sub), "Online  -  Wi-Fi (%u%%)  |  Join P5PSP Discord & run /link-ps5",
                              static_cast<unsigned>(diag_.net_signal_percent));
            } else {
                std::snprintf(status_sub, sizeof(status_sub), "Online  -  Wired LAN  |  Join P5PSP Discord & run /link-ps5");
            }
        } else {
            std::snprintf(status_sub, sizeof(status_sub), "Offline  -  No Active Network Link");
        }
        font.draw_text(canvas, px + 168, py + 178, status_sub, FontSize::Body,
                       hub_state_.account_signed_in ? theme::kAccentEmerald
                                                    : (diag_.net_connected ? theme::kAccentBlueSoft : theme::kTextMuted));

        const uint8_t btn_count = hub_state_.account_signed_in ? 2u : 3u;
        const char* guest_btns[3] = {"Sign In", "Create Account", "Edit Nickname"};
        const char* signed_btns[2] = {"Sign Out", "Edit Nickname"};
        const int32_t btn_w = hub_state_.account_signed_in ? 320 : 280;
        const int32_t btn_gap = 20;
        for (uint8_t bi = 0u; bi < btn_count; ++bi) {
            const int32_t bx0 = px + 48 + static_cast<int32_t>(bi) * (btn_w + btn_gap);
            const bool sel = (bi == profile_btn_idx_);
            const uint32_t fill = sel ? theme::kTextPrimary
                                      : ((bi == 0u && !hub_state_.account_signed_in) ? with_alpha(theme::kAccentPsBlue, 180u)
                                                                                     : rgba(255, 255, 255, 18));
            canvas.fill_rounded_rect(bx0, py + 238, btn_w, 56, 14, fill);
            if (!sel) {
                canvas.stroke_rounded_rect(bx0, py + 238, btn_w, 56, 14, 1, theme::kGlassBorder);
            }
            const char* lbl = hub_state_.account_signed_in ? signed_btns[bi] : guest_btns[bi];
            const int32_t tw = font.measure_text(lbl, FontSize::BodyBold);
            font.draw_text(canvas, bx0 + (btn_w - tw) / 2, py + 254, lbl, FontSize::BodyBold,
                           sel ? theme::kBgAbyss : theme::kTextPrimary);
        }

        canvas.fill_rect(px + 48, py + 320, kPW - 96, 1, theme::kGlassBorder);

        auto kv = [&](int32_t y, const char* k, const char* v, uint32_t vc) {
            font.draw_text(canvas, px + 52, y, k, FontSize::Body, theme::kTextSecondary);
            const int32_t vw = font.measure_text(v, FontSize::BodyBold);
            font.draw_text(canvas, px + kPW - 52 - vw, y, v, FontSize::BodyBold, vc);
            canvas.fill_rect(px + 52, y + 40, kPW - 104, 1, rgba(255, 255, 255, 14));
        };
        char acct_val[80];
        if (hub_state_.account_signed_in) {
            std::snprintf(acct_val, sizeof(acct_val), "@%s  (Verified on %s)",
                          hub_state_.account_username,
                          hub_state_.hub_host[0] ? hub_state_.hub_host : "192.168.12.171");
        } else {
            std::snprintf(acct_val, sizeof(acct_val), "Not Signed In  (Press X on Sign In or Create Account)");
        }
        kv(py + 350, "P5PSP Account", acct_val,
           hub_state_.account_signed_in ? theme::kAccentEmerald : theme::kAccentAmber);
        kv(py + 420, "Console IP / Virtual MAC",
           diag_.net_ip[0] ? diag_.net_ip : (hub_state_.local_mac[0] ? hub_state_.local_mac : "02:50:55:13:60:01"),
           diag_.net_connected ? theme::kAccentEmerald : theme::kTextMuted);
        char link_val[96];
        if (hub_state_.discord_link_code[0] != '\0') {
            std::snprintf(link_val, sizeof(link_val), "%s  (Run /link-ps5 %s in P5PSP Discord)",
                          hub_state_.discord_link_code,
                          hub_state_.discord_link_code);
        } else {
            std::snprintf(link_val, sizeof(link_val), "Connect to Online Hub to generate Discord Link Code");
        }
        kv(py + 490, "Console Link Code", link_val,
           hub_state_.discord_link_code[0] ? theme::kAccentBlueSoft : theme::kTextSecondary);
        kv(py + 560, "Custom Avatar", avatar_rgba_ ? "Loaded (/download0/avatar.png)" : "Place /download0/avatar.png",
           avatar_rgba_ ? theme::kAccentEmerald : theme::kTextSecondary);
    } else if (net_menu_idx_ == 1u) {
        // Two-column Social Hub: Left = Friends & Requests, Right = Live Global / Room Chat
        const int32_t left_x = px + 44;
        const int32_t left_w = 576;
        const int32_t right_x = px + 644;
        const int32_t right_w = 592;

        font.draw_text(canvas, left_x, py + 102, "Friends & Incoming Requests", FontSize::BodyBold, theme::kAccentBlueSoft);
        font.draw_text(canvas, right_x, py + 102, "Room Chat & Friend Direct Messages", FontSize::BodyBold, theme::kAccentBlueSoft);

        if (!hub_state_.account_signed_in) {
            canvas.fill_rounded_rect(left_x, py + 144, left_w, 540, 16, rgba(255, 255, 255, 6));
            font.draw_text(canvas, left_x + 28, py + 190, "Sign In for Friends", FontSize::Heading, theme::kTextPrimary);
            font.draw_text(canvas, left_x + 28, py + 240, "Open Network -> Player Profile to sign in", FontSize::Body, theme::kTextSecondary);
            font.draw_text(canvas, left_x + 28, py + 274, "with your P5PSP account, send friend requests,", FontSize::Body, theme::kTextSecondary);
            font.draw_text(canvas, left_x + 28, py + 308, "and see mutual friends & live playtime.", FontSize::Body, theme::kTextSecondary);
        } else if (hub_state_.social_count == 0u) {
            canvas.fill_rounded_rect(left_x, py + 144, left_w, 540, 16, rgba(255, 255, 255, 6));
            font.draw_text(canvas, left_x + 28, py + 190, "No friends added yet", FontSize::Heading, theme::kTextPrimary);
            font.draw_text(canvas, left_x + 28, py + 240, "Press Square to send a friend request by @username.", FontSize::Body, theme::kTextSecondary);
            font.draw_text(canvas, left_x + 28, py + 276, "Press L2 to refresh friends & requests.", FontSize::Caption, theme::kTextMuted);
        } else {
            const size_t vis = hub_state_.social_count < 7u ? hub_state_.social_count : 7u;
            const size_t top = (social_cursor_ >= vis) ? (social_cursor_ - vis + 1u) : 0u;
            for (size_t row = 0u; row < vis; ++row) {
                const size_t idx = top + row;
                const auto& fe = hub_state_.social_entries[idx];
                const int32_t ry = py + 144 + static_cast<int32_t>(row) * 78;
                const bool sel = (idx == social_cursor_);
                canvas.fill_rounded_rect(left_x, ry, left_w, 68, 14, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
                if (sel) {
                    canvas.stroke_rounded_rect(left_x, ry, left_w, 68, 14, 2, theme::kFocusRing);
                }
                const uint32_t dot_col = (fe.status == 3u) ? theme::kAccentAmber
                                       : ((fe.status == 1u || fe.status == 2u) ? theme::kAccentEmerald : theme::kTextMuted);
                canvas.fill_circle(static_cast<float>(left_x + 24), static_cast<float>(ry + 34), 6.0f, dot_col);
                char fline[64];
                std::snprintf(fline, sizeof(fline), "@%s", fe.username);
                font.draw_text_ellipsis(canvas, left_x + 42, ry + 12, left_w - 170, fline,
                                        sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary, false);
                char fsub[64];
                if (fe.status == 3u) {
                    std::snprintf(fsub, sizeof(fsub), "Incoming Request  -  Press X to Accept, /\\ to Decline");
                } else if (fe.status == 2u && fe.playing[0] != '\0') {
                    std::snprintf(fsub, sizeof(fsub), "Playing %s", fe.playing);
                } else if (fe.status == 1u || fe.status == 2u) {
                    std::snprintf(fsub, sizeof(fsub), "Online on P5PSP");
                } else {
                    std::snprintf(fsub, sizeof(fsub), "Offline");
                }
                font.draw_text_ellipsis(canvas, left_x + 42, ry + 40, left_w - 56, fsub,
                                        FontSize::Caption, (fe.status == 3u) ? theme::kAccentAmber : theme::kTextSecondary, false);
            }
        }

        // Right column: Live Chat panel
        canvas.fill_rounded_rect(right_x, py + 144, right_w, 540, 16, rgba(9, 12, 18, 200));
        canvas.stroke_rounded_rect(right_x, py + 144, right_w, 540, 16, 1, theme::kGlassBorder);
        if (hub_state_.chat_count == 0u) {
            font.draw_text(canvas, right_x + 28, py + 188, "No direct or room messages yet.", FontSize::BodyBold, theme::kTextSecondary);
            font.draw_text(canvas, right_x + 28, py + 226, "Select a friend or join a room, then press R2 to send a message.", FontSize::Caption, theme::kTextMuted);
        } else {
            const size_t cvis = hub_state_.chat_count < 6u ? hub_state_.chat_count : 6u;
            for (size_t ci = 0u; ci < cvis; ++ci) {
                const auto& cm = hub_state_.chat_messages[ci];
                const int32_t cy = py + 162 + static_cast<int32_t>(ci) * 82;
                const char* ch_tag = (cm.channel_type == 1u) ? "Room" : ((cm.channel_type == 2u) ? "DM" : "Global");
                char hdr_c[48];
                std::snprintf(hdr_c, sizeof(hdr_c), "%s  [%s]",
                              cm.sender[0] ? cm.sender : "Player", ch_tag);
                font.draw_text_ellipsis(canvas, right_x + 24, cy, right_w - 48, hdr_c,
                                        FontSize::Caption, theme::kAccentBlueSoft, false);
                font.draw_text_ellipsis(canvas, right_x + 24, cy + 26, right_w - 48, cm.text,
                                        FontSize::Body, theme::kTextPrimary, false);
                canvas.fill_rect(right_x + 24, cy + 68, right_w - 48, 1, rgba(255, 255, 255, 14));
            }
        }
    } else {
        const bool is_lan = (net_menu_idx_ == 2u);

        // Top status pill bar inside panel
        char conn_lbl[120];
        uint32_t conn_col = theme::kTextMuted;
        if (is_lan) {
            std::snprintf(conn_lbl, sizeof(conn_lbl), "LOCAL LAN READY  -  UDP 27313  |  Host Mode: %s (L2/R2)",
                          host_allow_cheats_ ? "CHEATS ALLOWED" : "FAIR PLAY");
            conn_col = theme::kAccentEmerald;
        } else if (hub_state_.connected) {
            std::snprintf(conn_lbl, sizeof(conn_lbl), "HUB ONLINE  -  %s:%u  |  %u Online  |  Host: %s (L2/R2)",
                          hub_state_.hub_host, static_cast<unsigned>(hub_state_.hub_port),
                          hub_state_.online_players,
                          host_allow_cheats_ ? "CHEATS ALLOWED" : "FAIR PLAY");
            conn_col = theme::kAccentEmerald;
        } else if (hub_state_.connecting) {
            std::snprintf(conn_lbl, sizeof(conn_lbl), "CONNECTING TO %s:%u...",
                          hub_state_.hub_host, static_cast<unsigned>(hub_state_.hub_port));
            conn_col = theme::kAccentAmber;
        } else {
            std::snprintf(conn_lbl, sizeof(conn_lbl), "HUB OFFLINE (%s:%u)  -  Press Square to edit IP",
                          hub_state_.hub_host[0] ? hub_state_.hub_host : "192.168.12.171",
                          static_cast<unsigned>(hub_state_.hub_port ? hub_state_.hub_port : 27312u));
            conn_col = theme::kAccentRose;
        }
        font.draw_text(canvas, px + 48, py + 104, conn_lbl, FontSize::BodyBold, conn_col);

        // Row 0: Host New Room OR Active Room Leave Banner
        const bool row0_sel = (net_room_cursor_ == 0u);
        const int32_t r0y = py + 150;
        const bool in_room = (hub_state_.active_room_id != 0u);
        canvas.fill_rounded_rect(px + 48, r0y, kPW - 96, 86, 16,
                                 in_room ? with_alpha(theme::kAccentPsBlue, 76u)
                                         : (row0_sel ? theme::kGlassFocus : rgba(255, 255, 255, 10)));
        canvas.stroke_rounded_rect(px + 48, r0y, kPW - 96, 86, 16, row0_sel ? 2 : 1,
                                   row0_sel ? theme::kFocusRing : theme::kGlassBorder);
        if (row0_sel) {
            canvas.fill_pill(px + 48, r0y + 18, 4, 50, theme::kAccentPsBlue);
        }

        if (in_room) {
            char rm_title[112];
            std::snprintf(rm_title, sizeof(rm_title), "Active Room #%u: %s [%s]  %s",
                          hub_state_.active_room_id,
                          hub_state_.active_room_title[0] ? hub_state_.active_room_title : "Ad-Hoc Session",
                          hub_state_.active_room_disc[0] ? hub_state_.active_room_disc : "PSP",
                          hub_state_.active_room_allow_cheats ? "[CHEATS ON]" : "[FAIR PLAY]");
            font.draw_text_ellipsis(canvas, px + 74, r0y + 16, kPW - 220, rm_title, FontSize::BodyBold, theme::kTextPrimary, true);
            char rm_sub[112];
            std::snprintf(rm_sub, sizeof(rm_sub), "%u player(s) connected  -  Launch your game to play Ad-Hoc  |  Press X to Leave",
                          static_cast<unsigned>(hub_state_.active_room_peers ? hub_state_.active_room_peers : 1u));
            font.draw_text(canvas, px + 74, r0y + 50, rm_sub, FontSize::Caption, theme::kAccentBlueSoft);
        } else {
            const char* cur_game = (selected_game_ < game_count_ && games_[selected_game_].title[0])
                                       ? games_[selected_game_].title
                                       : "Selected PSP Title";
            char host_lbl[112];
            std::snprintf(host_lbl, sizeof(host_lbl), "+ Host New Room for %s  [%s]",
                          cur_game, host_allow_cheats_ ? "Cheats Allowed" : "Fair Play");
            font.draw_text_ellipsis(canvas, px + 74, r0y + 16, kPW - 180, host_lbl, FontSize::BodyBold, theme::kTextPrimary, true);
            font.draw_text(canvas, px + 74, r0y + 50,
                           is_lan ? "Broadcasts a Local LAN room  |  Press L2/R2 to toggle Cheats Allowed"
                                  : "Opens a live room on P5PSP Hub, Website & Discord  |  Press L2/R2 for Cheats Mode",
                           FontSize::Caption, theme::kTextSecondary);
        }

        // Discovered Rooms List
        font.draw_text(canvas, px + 52, py + 260,
                       is_lan ? "Discovered Local LAN Rooms" : "Live Online Hub Rooms",
                       FontSize::BodyBold, theme::kTextSecondary);
        canvas.fill_rect(px + 48, py + 292, kPW - 96, 1, theme::kGlassBorder);

        if (hub_state_.room_count == 0u) {
            canvas.fill_rounded_rect(px + 48, py + 314, kPW - 96, 220, 16, rgba(255, 255, 255, 6));
            font.draw_text(canvas, px + 84, py + 368, "No open rooms found yet", FontSize::Heading, theme::kTextPrimary);
            font.draw_text(canvas, px + 84, py + 418,
                           "Select '+ Host New Room' above to start a lobby, or press Triangle to refresh.",
                           FontSize::Body, theme::kTextSecondary);
        } else {
            const size_t vis = hub_state_.room_count < 5u ? hub_state_.room_count : 5u;
            for (size_t i = 0u; i < vis; ++i) {
                const auto& r = hub_state_.rooms[i];
                const int32_t ry = py + 310 + static_cast<int32_t>(i) * 82;
                const bool sel = (net_room_cursor_ == static_cast<uint8_t>(i + 1u));
                canvas.fill_rounded_rect(px + 48, ry, kPW - 96, 72, 14,
                                         sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
                if (sel) {
                    canvas.stroke_rounded_rect(px + 48, ry, kPW - 96, 72, 14, 2, theme::kFocusRing);
                    canvas.fill_pill(px + 48, ry + 14, 4, 44, theme::kAccentPsBlue);
                }
                font.draw_text_ellipsis(canvas, px + 74, ry + 12, 640, r.game_title, FontSize::BodyBold, theme::kTextPrimary, true);
                char meta[112];
                std::snprintf(meta, sizeof(meta), "[%s]   Host: %s   |   Room #%u   |   %s",
                              r.disc_id, r.host_nick, r.room_id,
                              r.allow_cheats ? "CHEATS ALLOWED" : "FAIR PLAY");
                font.draw_text(canvas, px + 74, ry + 42, meta, FontSize::Caption,
                               r.allow_cheats ? theme::kAccentAmber : theme::kTextSecondary);

                char slots[24];
                std::snprintf(slots, sizeof(slots), "%u / %u Players",
                              static_cast<unsigned>(r.players), static_cast<unsigned>(r.max_players));
                const int32_t sw = font.measure_text(slots, FontSize::BodyBold);
                font.draw_text(canvas, px + kPW - 74 - sw, ry + 24, slots, FontSize::BodyBold, theme::kAccentEmerald);
            }
        }
    }

    int32_t bx = 96;
    if (net_menu_idx_ == 0u) {
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Select", theme::kTextPrimary);
    } else if (net_menu_idx_ == 1u) {
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Accept / Sync", theme::kTextPrimary);
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Square, "Add Friend", theme::kTextSecondary);
        bx += font.draw_keycap_badge(canvas, bx, 1002, "R2", "Send Chat", theme::kTextSecondary);
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Triangle, "Decline / Remove", theme::kTextSecondary);
    } else {
        const char* cross_lbl = (hub_state_.active_room_id != 0u && net_room_cursor_ == 0u)
                                    ? "Leave Room"
                                    : (net_room_cursor_ == 0u ? "Host Room" : "Join Room");
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, cross_lbl, theme::kTextPrimary);
        bx += font.draw_keycap_badge(canvas, bx, 1002, "L2/R2", host_allow_cheats_ ? "Cheats: ON" : "Cheats: OFF", theme::kAccentAmber);
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Triangle, "Refresh", theme::kTextSecondary);
        if (net_menu_idx_ == 3u) {
            bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Square, "Hub Server IP", theme::kTextSecondary);
        }
    }
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "Back", theme::kTextSecondary);
    draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
}

void UiShell::draw_dualsense_diagram(UiCanvas& canvas,
                                     const UiFontAtlas& font,
                                     int32_t x,
                                     int32_t y,
                                     int32_t w,
                                     int32_t h) const noexcept {
    canvas.fill_rounded_rect(x, y, w, h, 18, rgba(255, 255, 255, 8));
    canvas.stroke_rounded_rect(x, y, w, h, 18, 1, theme::kGlassBorder);
    font.draw_icon(canvas, x + 24, y + 18, UiIcon::Controller, FontSize::Body, theme::kTextPrimary);
    font.draw_text(canvas, x + 58, y + 18, "DualSense Input Tester", FontSize::BodyBold, theme::kTextPrimary);

    const uint32_t b = diag_.pad_buttons;
    const int32_t cx = x + w / 2;
    const int32_t cy = y + h / 2 + 16;

    auto draw_trig = [&](int32_t tx, const char* lbl, uint8_t val, bool l1_held, const char* l1_lbl) {
        canvas.fill_rounded_rect(tx, y + 60, 160, 26, 8, l1_held ? theme::kTextPrimary : rgba(255, 255, 255, 16));
        font.draw_text(canvas, tx + 64, y + 65, l1_lbl, FontSize::Caption, l1_held ? theme::kBgAbyss : theme::kTextSecondary);
        canvas.fill_rounded_rect(tx, y + 94, 160, 14, 6, rgba(255, 255, 255, 14));
        const int32_t fw = (static_cast<int32_t>(val) * 156) / 255;
        if (fw > 2) canvas.fill_rounded_rect(tx + 2, y + 96, fw, 10, 4, theme::kAccentPsBlue);
        font.draw_text(canvas, tx + 168, y + 93, lbl, FontSize::Caption, theme::kTextMuted);
    };
    draw_trig(x + 48, "L2", diag_.pad_l2, (b & platform::kPadL1) != 0u, "L1");
    draw_trig(x + w - 248, "R2", diag_.pad_r2, (b & platform::kPadR1) != 0u, "R1");

    const bool tp = (b & platform::kPadTouchPad) != 0u;
    canvas.fill_rounded_rect(cx - 88, y + 64, 176, 62, 14, tp ? theme::kTextPrimary : rgba(255, 255, 255, 14));
    canvas.stroke_rounded_rect(cx - 88, y + 64, 176, 62, 14, 1, theme::kGlassBorder);
    font.draw_text(canvas, cx - 44, y + 86, "Touchpad", FontSize::Caption, tp ? theme::kBgAbyss : theme::kTextSecondary);

    const bool opt = (b & platform::kPadOptions) != 0u;
    canvas.fill_rounded_rect(cx + 112, y + 76, 86, 36, 12, opt ? theme::kTextPrimary : rgba(255, 255, 255, 14));
    canvas.stroke_rounded_rect(cx + 112, y + 76, 86, 36, 12, 1, theme::kGlassBorder);
    font.draw_text(canvas, cx + 124, y + 86, "Options", FontSize::Caption, opt ? theme::kBgAbyss : theme::kTextSecondary);

    const int32_t dpx = x + 132;
    const int32_t dpy = cy + 6;
    auto dbtn = [&](int32_t bx, int32_t by, bool on) {
        canvas.fill_rounded_rect(bx, by, 34, 34, 8, on ? theme::kTextPrimary : rgba(255, 255, 255, 18));
        canvas.stroke_rounded_rect(bx, by, 34, 34, 8, 1, theme::kGlassBorder);
    };
    dbtn(dpx - 17, dpy - 52, (b & platform::kPadUp) != 0u);
    dbtn(dpx - 17, dpy + 18, (b & platform::kPadDown) != 0u);
    dbtn(dpx - 52, dpy - 17, (b & platform::kPadLeft) != 0u);
    dbtn(dpx + 18, dpy - 17, (b & platform::kPadRight) != 0u);

    const int32_t fpx = x + w - 132;
    const int32_t fpy = cy + 6;
    auto fbtn = [&](float fx, float fy, UiIcon ic, uint32_t col, bool on) {
        canvas.fill_circle(fx, fy, 19.0f, on ? theme::kTextPrimary : rgba(255, 255, 255, 18));
        canvas.stroke_rounded_rect(static_cast<int32_t>(fx) - 19, static_cast<int32_t>(fy) - 19, 38, 38, 19, 1,
                                   on ? theme::kTextPrimary : theme::kGlassBorder);
        const int32_t iw = font.icon_width(ic, FontSize::Caption);
        font.draw_icon(canvas, static_cast<int32_t>(fx) - iw / 2, static_cast<int32_t>(fy) - 8, ic, FontSize::Caption,
                       on ? theme::kBgAbyss : col);
    };
    fbtn(static_cast<float>(fpx), static_cast<float>(fpy - 40), UiIcon::Triangle, theme::kTextPrimary, (b & platform::kPadTriangle) != 0u);
    fbtn(static_cast<float>(fpx), static_cast<float>(fpy + 40), UiIcon::Cross, theme::kTextPrimary, (b & platform::kPadCross) != 0u);
    fbtn(static_cast<float>(fpx - 40), static_cast<float>(fpy), UiIcon::Square, theme::kTextPrimary, (b & platform::kPadSquare) != 0u);
    fbtn(static_cast<float>(fpx + 40), static_cast<float>(fpy), UiIcon::Circle, theme::kTextPrimary, (b & platform::kPadCircle) != 0u);

    auto draw_stick = [&](float scx, float scy, uint8_t sx_v, uint8_t sy_v, bool pressed, const char* lbl) {
        canvas.fill_circle(scx, scy, 44.0f, rgba(255, 255, 255, 12));
        canvas.stroke_rounded_rect(static_cast<int32_t>(scx) - 44, static_cast<int32_t>(scy) - 44, 88, 88, 44, 1,
                                   pressed ? theme::kFocusRing : theme::kGlassBorder);
        const float dx = (static_cast<float>(sx_v) - 128.0f) * (28.0f / 128.0f);
        const float dy = (static_cast<float>(sy_v) - 128.0f) * (28.0f / 128.0f);
        canvas.draw_line(scx, scy, scx + dx, scy + dy, 2.5f, with_alpha(theme::kAccentPsBlue, 180u));
        canvas.fill_circle(scx + dx, scy + dy, 12.0f, pressed ? theme::kTextPrimary : theme::kAccentPsBlue);
        font.draw_text(canvas, static_cast<int32_t>(scx) - 10, static_cast<int32_t>(scy) + 50, lbl, FontSize::Caption, theme::kTextMuted);
    };
    draw_stick(static_cast<float>(cx - 106), static_cast<float>(cy + 34), diag_.pad_lx, diag_.pad_ly, (b & platform::kPadL3) != 0u, "L3");
    draw_stick(static_cast<float>(cx + 106), static_cast<float>(cy + 34), diag_.pad_rx, diag_.pad_ry, (b & platform::kPadR3) != 0u, "R3");
}

void UiShell::draw_controller_test_modal(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    canvas.fill_rect(0, 0, 1920, 1080, rgba(5, 7, 11, 212));
    constexpr int32_t kW = 1280;
    constexpr int32_t kH = 744;
    constexpr int32_t kX = (1920 - kW) / 2;
    constexpr int32_t kY = (1080 - kH) / 2;

    canvas.draw_drop_shadow(kX, kY, kW, kH, 24, 18, 165u);
    canvas.fill_frosted_glass(kX, kY, kW, kH, 24, rgba(15, 18, 27, 242), 52u);
    canvas.stroke_rounded_rect(kX, kY, kW, kH, 24, 2, theme::kFocusRing);

    font.draw_icon(canvas, kX + 40, kY + 30, UiIcon::Controller, FontSize::Heading, theme::kAccentBlueSoft);
    font.draw_text(canvas, kX + 84, kY + 28, "DualSense Controller Input Tester", FontSize::Heading, theme::kTextPrimary);
    font.draw_text(canvas, kX + 40, kY + 72,
                   "All inputs are isolated for live testing - pressing Circle, Cross, L1/R1, Options, or Touchpad will not navigate.",
                   FontSize::Caption, theme::kTextSecondary);
    canvas.fill_rect(kX + 40, kY + 104, kW - 80, 1, theme::kGlassBorder);

    draw_dualsense_diagram(canvas, font, kX + 40, kY + 122, kW - 80, 424);

    // Live raw telemetry readout bar
    char raw_line[160];
    std::snprintf(raw_line, sizeof(raw_line),
                  "Status: %s   |   Mask: 0x%06X   |   L-Stick: (%3u, %3u)   |   R-Stick: (%3u, %3u)   |   L2: %3u   R2: %3u",
                  diag_.pad_connected ? "Connected" : "Waiting",
                  diag_.pad_buttons,
                  diag_.pad_lx, diag_.pad_ly,
                  diag_.pad_rx, diag_.pad_ry,
                  diag_.pad_l2, diag_.pad_r2);
    canvas.fill_rounded_rect(kX + 40, kY + 566, kW - 80, 54, 12, rgba(255, 255, 255, 8));
    canvas.stroke_rounded_rect(kX + 40, kY + 566, kW - 80, 54, 12, 1, theme::kGlassBorder);
    font.draw_text(canvas, kX + 64, kY + 584, raw_line, FontSize::Caption, theme::kAccentBlueSoft);

    // Hold Circle (1.5s) to Exit progress bar
    const int32_t footer_y = kY + kH - 86;
    (void)font.draw_face_badge(canvas, kX + 40, footer_y + 12, UiIcon::Circle, "Hold O (1.5s) to Exit Tester", theme::kTextPrimary);

    constexpr int32_t kBarW = 420;
    constexpr int32_t kBarH = 16;
    const int32_t bar_x = kX + kW - 40 - kBarW;
    const int32_t bar_y = footer_y + 22;
    canvas.fill_rounded_rect(bar_x, bar_y, kBarW, kBarH, 8, rgba(255, 255, 255, 16));
    const int32_t fill_w = (static_cast<int32_t>(std::min<uint16_t>(controller_test_exit_hold_, 90u)) * (kBarW - 4)) / 90;
    if (fill_w > 2) {
        canvas.fill_rounded_rect(bar_x + 2, bar_y + 2, fill_w, kBarH - 4, 6, theme::kAccentPsBlue);
    }
    canvas.stroke_rounded_rect(bar_x, bar_y, kBarW, kBarH, 8, 1, theme::kGlassBorder);
}

void UiShell::draw_system_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const int32_t sx = static_cast<int32_t>(hub_slide_offset_.value);

    const char* cats[6] = {
        "Appearance",
        "Display & Video",
        "Audio",
        "Controller",
        "Storage & Backup",
        "Debug & System",
    };
    const char* cat_subs[6] = {
        "Accent theme, frosted glass & background motion",
        "Display shaders, Performance HUD & max resolution",
        "Audio resampler, UI sound effects & hover music",
        "Right stick camera, DualSense rumble & Input Tester",
        "USB backup/restore & game library rescan",
        "Emulator Debug Console, report export & hardware diagnostics",
    };
    const UiIcon cat_icons[6] = {
        UiIcon::Sparkles,
        UiIcon::Sliders,
        UiIcon::Volume,
        UiIcon::Controller,
        UiIcon::Folder,
        UiIcon::Gear,
    };

    if (!tab_panel_open_) {
        // Clean PS5-style single-column Settings Categories list — NO panel displayed open until user selects one!
        constexpr int32_t kLW = 920;
        constexpr int32_t kLH = 768;
        const int32_t lx = (1920 - kLW) / 2 + sx;
        constexpr int32_t ly = 160;

        canvas.draw_drop_shadow(lx, ly, kLW, kLH, 24, 14, 118u);
        canvas.fill_frosted_glass(lx, ly, kLW, kLH, 24, rgba(16, 19, 27, 214), 46u);
        canvas.stroke_rounded_rect(lx, ly, kLW, kLH, 24, 1, theme::kGlassBorder);

        font.draw_text(canvas, lx + 42, ly + 30, "Settings", FontSize::Heading, theme::kTextPrimary);
        canvas.fill_rect(lx + 42, ly + 78, kLW - 84, 1, theme::kGlassBorder);

        for (uint8_t c = 0u; c < 6u; ++c) {
            const int32_t ry = ly + 98 + static_cast<int32_t>(c) * 108;
            const bool sel = (c == sys_category_);
            canvas.fill_rounded_rect(lx + 32, ry, kLW - 64, 92, 16, sel ? theme::kGlassFocus : rgba(255, 255, 255, 8));
            if (sel) {
                canvas.stroke_rounded_rect(lx + 32, ry, kLW - 64, 92, 16, 2, theme::kFocusRing);
                canvas.fill_pill(lx + 32, ry + 20, 4, 52, theme::kAccentPsBlue);
            }
            font.draw_icon(canvas, lx + 62, ry + 32, cat_icons[c], FontSize::Heading, sel ? theme::kTextPrimary : theme::kTextMuted);
            font.draw_text(canvas, lx + 112, ry + 18, cats[c], sel ? FontSize::BodyBold : FontSize::Body, theme::kTextPrimary);
            font.draw_text(canvas, lx + 112, ry + 52, cat_subs[c], FontSize::Caption, theme::kTextSecondary);
            font.draw_icon(canvas, lx + kLW - 74, ry + 34, UiIcon::ChevronRight, FontSize::Body,
                           sel ? theme::kTextPrimary : theme::kTextMuted);
        }

        int32_t bx = 96;
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Open", theme::kTextPrimary);
        bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "My games", theme::kTextSecondary);
        (void)font.draw_options_badge(canvas, bx, 1002, "Options", theme::kTextSecondary);
        draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
        return;
    }

    // Dedicated opened panel for ONLY the selected Settings category!
    constexpr int32_t kPW = 1280;
    constexpr int32_t kPH = 788;
    const int32_t px = (1920 - kPW) / 2 + sx;
    constexpr int32_t py = 156;

    canvas.draw_drop_shadow(px, py, kPW, kPH, 24, 14, 120u);
    canvas.fill_frosted_glass(px, py, kPW, kPH, 24, rgba(16, 19, 27, 224), 46u);
    canvas.stroke_rounded_rect(px, py, kPW, kPH, 24, 1, rgba(255, 255, 255, 42));

    font.draw_icon(canvas, px + 44, py + 32, cat_icons[sys_category_], FontSize::Heading, theme::kAccentBlueSoft);
    char hdr[80];
    std::snprintf(hdr, sizeof(hdr), "Settings  >  %s", cats[sys_category_]);
    font.draw_text(canvas, px + 88, py + 30, hdr, FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(px + 44, py + 82, kPW - 88, 1, theme::kGlassBorder);

    auto draw_setting_row = [&](uint8_t idx, const char* name, const char* val, bool action_row = false) {
        const int32_t ry = py + 108 + static_cast<int32_t>(idx) * 96;
        const bool sel = (sys_item_ == idx);
        const uint32_t fill = sel ? (action_row ? theme::kTextPrimary : theme::kGlassFocus) : rgba(255, 255, 255, 8);
        canvas.fill_rounded_rect(px + 44, ry, kPW - 88, 78, 14, fill);
        if (sel && !action_row) {
            canvas.stroke_rounded_rect(px + 44, ry, kPW - 88, 78, 14, 2, theme::kFocusRing);
        } else if (!sel) {
            canvas.stroke_rounded_rect(px + 44, ry, kPW - 88, 78, 14, 1, theme::kGlassBorder);
        }
        const uint32_t fg = (sel && action_row) ? theme::kBgAbyss : theme::kTextPrimary;
        font.draw_text(canvas, px + 72, ry + 26, name, sel ? FontSize::BodyBold : FontSize::Body, fg);
        char vbuf[64];
        if (action_row) {
            std::snprintf(vbuf, sizeof(vbuf), "%s", val);
        } else {
            std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", val);
        }
        const int32_t vw = font.measure_text(vbuf, sel ? FontSize::BodyBold : FontSize::Body);
        font.draw_text(canvas, px + kPW - 72 - vw, ry + 26, vbuf, sel ? FontSize::BodyBold : FontSize::Body,
                       (sel && action_row) ? theme::kBgAbyss : (sel ? theme::kTextPrimary : theme::kAccentBlueSoft));
    };

    if (sys_category_ == 0u) {
        draw_setting_row(0u, "Accent Theme", theme_preset_label(settings_.theme_preset));
        draw_setting_row(1u, "Frosted Glass Blur", settings_.frosted_glass ? "Enabled" : "Off");
        draw_setting_row(2u, "Ambient Background Motion", settings_.show_waves ? "On" : "Off");
        draw_setting_row(3u, "Fast Boot", settings_.fast_boot ? "Fast" : "Standard");
    } else if (sys_category_ == 1u) {
        draw_setting_row(0u, "Display Shader", display_shader_long(settings_.default_display_shader));
        draw_setting_row(1u, "Performance HUD", perf_hud_label(settings_.default_perf_hud_mode));
        canvas.fill_rounded_rect(px + 44, py + 324, kPW - 88, 128, 16, rgba(255, 255, 255, 8));
        canvas.stroke_rounded_rect(px + 44, py + 324, kPW - 88, 128, 16, 1, theme::kGlassBorder);
        font.draw_text(canvas, px + 72, py + 350, "Maximum Resolution & Fullscreen Active", FontSize::BodyBold, theme::kAccentEmerald);
        font.draw_text(canvas, px + 72, py + 392,
                       "All games automatically render at maximum HD 4X resolution in full-screen output.",
                       FontSize::Body, theme::kTextSecondary);
    } else if (sys_category_ == 2u) {
        draw_setting_row(0u, "Default Audio Filter", audio_filter_name(settings_.default_audio_filter));
        draw_setting_row(1u, "UI Sound Effects", settings_.sfx_enabled ? "On" : "Off");
        draw_setting_row(2u, "Game Hover Music (SND0)", settings_.hover_music_enabled ? "On" : "Off");
    } else if (sys_category_ == 3u) {
        draw_setting_row(0u, "Default Right Stick", rstick_label(settings_.default_right_stick_mode));
        char rbuf[24];
        std::snprintf(rbuf, sizeof(rbuf), "%u%%", static_cast<unsigned>(settings_.default_rumble_strength));
        draw_setting_row(1u, "DualSense Rumble Strength", rbuf);
        draw_setting_row(2u, "Menu Haptics", settings_.ui_haptics_enabled ? "On" : "Off");
        draw_setting_row(3u, "Test Controller Inputs", "Press X to Start Isolated Test", true);
        canvas.fill_rounded_rect(px + 44, py + 508, kPW - 88, 112, 16, rgba(255, 255, 255, 8));
        canvas.stroke_rounded_rect(px + 44, py + 508, kPW - 88, 112, 16, 1, theme::kGlassBorder);
        font.draw_text(canvas, px + 72, py + 532, "Isolated DualSense Tester", FontSize::BodyBold, theme::kTextPrimary);
        font.draw_text(canvas, px + 72, py + 568,
                       "Select 'Test Controller Inputs' above to test all buttons, triggers & sticks without triggering emulator UI.",
                       FontSize::Caption, theme::kTextSecondary);
    } else if (sys_category_ == 4u) {
        draw_setting_row(0u, "Export Saves & Configs", "Press X to Backup", true);
        draw_setting_row(1u, "Import Saves & Configs", "Press X to Restore", true);
        draw_setting_row(2u, "Rescan Game Library", "Press X to Scan", true);
        char st_summary[128];
        std::snprintf(st_summary, sizeof(st_summary),
                      "Library: %zu games   |   Saves: %zu   |   Captures: %zu",
                      game_count_, save_count_, screenshot_count_);
        font.draw_text(canvas, px + 52, py + 432, st_summary, FontSize::Body, theme::kTextSecondary);
    } else {
        draw_setting_row(0u, "Open Emulator Debug Console", "Press X to Open", true);
        draw_setting_row(1u, "Export Shareable Debug Report", "Press X to Dump", true);

        char line1[128], line2[128], line3[128];
        std::snprintf(line1, sizeof(line1),
                      "Self-Test:  DMEM=%s  MIR=%s  CPU=%s  VFPU=%s  LDR=%s  GE=%s  [%s]",
                      diag_.memory_ready ? "OK" : "NO", diag_.mirror_ok ? "OK" : "NO",
                      diag_.cpu_ok ? "OK" : "NO", diag_.fpu_vfpu_ok ? "OK" : "NO",
                      diag_.loader_ok ? "OK" : "NO", diag_.hle_ge_ok ? "OK" : "NO",
                      diag_.self_test_passed() ? "PASS" : "FAIL");
        std::snprintf(line2, sizeof(line2),
                      "UI Perf:  %.1f FPS  |  gpu_bg=%uus  cpu_ui=%uus  blit=%uus  (%s)",
                      diag_.ui_fps, diag_.ui_gpu_bg_us, diag_.ui_cpu_us, diag_.ui_blit_us,
                      diag_.rdna2_active ? "RDNA2" : "CPU");
        std::snprintf(line3, sizeof(line3),
                      "Workers: %u lanes   |   Audio: %s   |   Bus Faults: %llu",
                      diag_.worker_lanes, diag_.audio_ready ? "48kHz" : "Offline",
                      static_cast<unsigned long long>(diag_.bus_faults));

        canvas.fill_rounded_rect(px + 44, py + 332, kPW - 88, 260, 16, rgba(255, 255, 255, 8));
        canvas.stroke_rounded_rect(px + 44, py + 332, kPW - 88, 260, 16, 1, theme::kGlassBorder);
        font.draw_text(canvas, px + 76, py + 364, line1, FontSize::Body, diag_.self_test_passed() ? theme::kAccentEmerald : theme::kAccentRose);
        font.draw_text(canvas, px + 76, py + 416, line2, FontSize::Body, theme::kAccentBlueSoft);
        font.draw_text(canvas, px + 76, py + 468, line3, FontSize::Body, theme::kTextSecondary);
        char gpu_line[224];
        std::snprintf(gpu_line, sizeof(gpu_line), "GPU:  %s",
                      diag_.gpu_probe_summary[0] ? diag_.gpu_probe_summary : "RDNA2 gfx1013 Ready");
        font.draw_text_ellipsis(canvas, px + 76, py + 520, kPW - 152, gpu_line, FontSize::Caption, theme::kTextPrimary, false);
    }

    int32_t bx = 96;
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Cross, "Select", theme::kTextPrimary);
    bx += font.draw_face_badge(canvas, bx, 1002, UiIcon::Circle, "Back to Settings", theme::kTextSecondary);
    draw_bottom_hw_status(canvas, font, diag_.pad_connected, diag_.pad_battery_bars, diag_.pad_charging);
}

void UiShell::draw_osk_modal(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    canvas.fill_rect(0, 0, 1920, 1080, rgba(5, 7, 11, 185));
    constexpr int32_t kW = 920;
    constexpr int32_t kH = 520;
    constexpr int32_t kX = (1920 - kW) / 2;
    constexpr int32_t kY = (1080 - kH) / 2;

    canvas.draw_drop_shadow(kX, kY, kW, kH, 24, 18, 155u);
    canvas.fill_frosted_glass(kX, kY, kW, kH, 24, rgba(18, 21, 30, 236), 54u);
    canvas.stroke_rounded_rect(kX, kY, kW, kH, 24, 1, rgba(255, 255, 255, 48));

    char osk_title_buf[80]{};
    const char* osk_title = nullptr;
    if (osk_search_mode_) {
        osk_title = "Search Game Library";
    } else if (osk_hub_mode_) {
        osk_title = "Hub Server IP (e.g. 192.168.12.171)";
    } else if (osk_account_mode_ == 1u) {
        osk_title = "P5PSP Sign In  -  Enter Username";
    } else if (osk_account_mode_ == 2u) {
        std::snprintf(osk_title_buf, sizeof(osk_title_buf), "Sign In (@%s)  -  Enter Password", osk_auth_user_);
        osk_title = osk_title_buf;
    } else if (osk_account_mode_ == 3u) {
        osk_title = "Create P5PSP Account  -  Choose Username";
    } else if (osk_account_mode_ == 4u) {
        std::snprintf(osk_title_buf, sizeof(osk_title_buf), "Create @%s  -  Choose Password", osk_auth_user_);
        osk_title = osk_title_buf;
    } else if (osk_account_mode_ == 5u) {
        osk_title = "Add Friend  -  Enter @username";
    } else if (osk_account_mode_ == 6u) {
        osk_title = hub_state_.active_room_id ? "Send Room Chat (_ = Space)" : "Send Friend DM (_ = Space)";
    } else {
        osk_title = "Edit Nickname";
    }
    font.draw_text(canvas, kX + 36, kY + 28, osk_title, FontSize::Heading, theme::kTextPrimary);
    if (osk_search_mode_) {
        char mcnt[48];
        std::snprintf(mcnt, sizeof(mcnt), "%zu of %zu games matched", filtered_count_, game_count_);
        const int32_t mw = font.measure_text(mcnt, FontSize::Body);
        font.draw_text(canvas, kX + kW - 36 - mw, kY + 34, mcnt, FontSize::Body, theme::kAccentBlueSoft);
    }

    canvas.fill_rounded_rect(kX + 36, kY + 80, kW - 72, 60, 14, rgba(9, 11, 16, 236));
    canvas.stroke_rounded_rect(kX + 36, kY + 80, kW - 72, 60, 14, 1, theme::kAccentPsBlue);
    char preview[88]{};
    const bool blink = (static_cast<uint32_t>(time_sec_ * 2.5f) & 1u) == 0u;
    if (osk_account_mode_ == 2u || osk_account_mode_ == 4u) {
        const size_t n = std::strlen(osk_buf_);
        size_t i = 0u;
        for (; i < n && i + 2u < sizeof(preview); ++i) preview[i] = '*';
        if (blink && i + 1u < sizeof(preview)) preview[i++] = '_';
        preview[i] = '\0';
    } else {
        std::snprintf(preview, sizeof(preview), "%s%s", osk_buf_, blink ? "_" : "");
    }
    font.draw_text_ellipsis(canvas, kX + 56, osk_account_mode_ == 6u ? (kY + 100) : (kY + 96),
                            kW - 112, preview, osk_account_mode_ == 6u ? FontSize::Body : FontSize::Heading,
                            theme::kTextPrimary, false);

    const char* const* rows = osk_upper_ ? kOskRowsUpper : kOskRowsLower;
    for (uint8_t r = 0u; r < 4u; ++r) {
        for (uint8_t c = 0u; c < 10u; ++c) {
            const int32_t kx = kX + 40 + static_cast<int32_t>(c) * 84;
            const int32_t ky = kY + 166 + static_cast<int32_t>(r) * 72;
            const bool sel = (r == osk_row_ && c == osk_col_);
            char ch = rows[r][c];
            if (osk_hub_mode_) {
                if (ch == '_') ch = '.';
                else if (ch == '-') ch = ':';
            }
            uint32_t fill = sel ? theme::kTextPrimary : rgba(255, 255, 255, 16);
            if (ch == '+' && !sel) fill = with_alpha(theme::kAccentPsBlue, 180u);
            canvas.fill_rounded_rect(kx, ky, 76, 60, 12, fill);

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
    bx += font.draw_face_badge(canvas, bx, kY + kH - 46, UiIcon::Cross, "Type", theme::kTextPrimary);
    bx += font.draw_face_badge(canvas, bx, kY + kH - 46, UiIcon::Square, "Delete", theme::kTextSecondary);
    bx += font.draw_face_badge(canvas, bx, kY + kH - 46, UiIcon::Triangle, osk_upper_ ? "Lowercase" : "Uppercase", theme::kTextSecondary);
    (void)font.draw_face_badge(canvas, bx, kY + kH - 46, UiIcon::Circle, "Cancel", theme::kTextSecondary);
}

void UiShell::draw_screenshot_lightbox(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    canvas.fill_rect(0, 0, 1920, 1080, rgba(5, 7, 11, 240));
    if (selected_shot_ >= screenshot_count_) return;
    const auto& s = screenshots_[selected_shot_];
    if (s.thumb_rgba && s.thumb_w > 0u) {
        canvas.draw_drop_shadow(160, 90, 1600, 900, 18, 18, 150u);
        canvas.blit_image_rounded(160, 90, 1600, 900, s.thumb_rgba, s.thumb_w, s.thumb_h, 18);
        canvas.stroke_rounded_rect(160, 90, 1600, 900, 18, 1, rgba(255, 255, 255, 56));
    }
    font.draw_text_shadow(canvas, 176, 40, s.label, FontSize::Heading, theme::kTextPrimary);
    int32_t bx = 176;
    bx += font.draw_face_badge(canvas, bx, 1004, UiIcon::Circle, "Close", theme::kTextPrimary);
    bx += font.draw_keycap_badge(canvas, bx, 1004, "L1/R1", "Navigate", theme::kTextSecondary);
    (void)font.draw_face_badge(canvas, bx, 1004, UiIcon::Triangle, "Delete", theme::kTextSecondary);
}

void UiShell::draw_toast(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    if (!toast_active_ || toast_slide_.value <= 0.01f) return;
    const float t = clamp_01(toast_slide_.value);
    constexpr int32_t kTW = 480;
    constexpr int32_t kTH = 80;
    const int32_t tx = 1920 - static_cast<int32_t>(static_cast<float>(kTW + 64) * t);
    constexpr int32_t ty = 128;

    canvas.draw_drop_shadow(tx, ty, kTW, kTH, 18, 12, 125u);
    canvas.fill_frosted_glass(tx, ty, kTW, kTH, 18, rgba(18, 21, 30, 228), 46u);
    canvas.stroke_rounded_rect(tx, ty, kTW, kTH, 18, 1, rgba(255, 255, 255, 42));
    canvas.fill_pill(tx + 14, ty + 16, 4, kTH - 32, toast_accent_);
    font.draw_text_ellipsis(canvas, tx + 32, ty + 15, kTW - 50, toast_title_, FontSize::BodyBold, theme::kTextPrimary, false);
    font.draw_text_ellipsis(canvas, tx + 32, ty + 46, kTW - 50, toast_sub_, FontSize::Caption, theme::kTextSecondary, false);
}

uint8_t UiShell::pic_fade_u8() const noexcept {
    return static_cast<uint8_t>(clamp_01(pic_fade_) * 255.0f + 0.5f);
}

void UiShell::draw_boot_splash(UiCanvas& canvas, const UiFontAtlas& font, bool backdrop_prerendered) const noexcept {
    if (!backdrop_prerendered) {
        canvas.draw_xmb_backdrop_parallel(time_sec_, nullptr, 0u, 0u, nullptr, 0u, 0u, 255u, false,
                                          active_accent1_rgb(), active_accent2_rgb());
    }
    const float total_f = settings_.fast_boot ? 20.0f : 46.0f;
    const float progress = 1.0f - (static_cast<float>(boot_frames_) / total_f);
    const float alpha_f = (progress < 0.7f) ? clamp_01(progress / 0.35f) : clamp_01((1.0f - progress) / 0.3f);
    const uint8_t a = static_cast<uint8_t>(alpha_f * 255.0f);

    const char* brand = "P5PSP";
    const int32_t bw = font.measure_text(brand, FontSize::Display);
    font.draw_text_shadow(canvas, (1920 - bw) / 2, 488, brand, FontSize::Display, with_alpha(theme::kTextPrimary, a), 160u);
    const int32_t line_w = static_cast<int32_t>(96.0f * ease_out_cubic(clamp_01(progress * 1.4f)));
    if (line_w > 6) {
        canvas.fill_pill((1920 - line_w) / 2, 568, line_w, 4, with_alpha(theme::kAccentPsBlue, a));
    }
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
                                          settings_.show_waves && !show_pic,
                                          active_accent1_rgb(),
                                          active_accent2_rgb(),
                                          cam_zoom(),
                                          cam_pan_x());
    }

    switch (hub_) {
        case ConsoleHub::Games:       draw_games_hub(canvas, font, sfx); break;
        case ConsoleHub::Saves:       draw_saves_hub(canvas, font); break;
        case ConsoleHub::Library:     draw_games_grid_view(canvas, font); break;
        case ConsoleHub::Multiplayer: draw_multiplayer_hub(canvas, font); break;
        case ConsoleHub::System:      draw_system_hub(canvas, font); break;
        default: break;
    }

    if (!lightbox_open_) {
        draw_top_bar(canvas, font);
    }

    draw_live_debug_hud(canvas, font, sfx);

    if (drawer_slide_.value > 0.01f) {
        draw_game_settings_drawer(canvas, font);
    }
    if (debug_panel_open_) {
        draw_debug_panel(canvas, font, sfx);
    }
    if (controller_test_active_) {
        draw_controller_test_modal(canvas, font);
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
