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

constexpr const char* kHubNames[4] = {"GAMES", "SAVES & STATES", "MULTIPLAYER", "SYSTEM"};

}  // namespace

void UiShell::init(const ShellSettings& settings, bool play_boot_splash) noexcept {
    settings_ = settings;
    hub_ = ConsoleHub::Games;
    games_row_ = 0u;
    hero_btn_ = 0u;
    game_drawer_open_ = false;
    game_drawer_row_ = 0u;
    sys_category_ = 0u;
    sys_item_ = 0u;
    sys_focus_right_ = false;
    saves_focus_col_ = 0u;
    time_sec_ = 0.0f;
    boot_frames_ = play_boot_splash ? 46u : 0u;
    hover_frames_ = 0u;
    snd0_requested_for_sel_ = false;
    pic_fade_ = 1.0f;
    carousel_scroll_.snap(0.0f);
    focus_scale_.snap(1.0f);
    drawer_slide_.snap(0.0f);
    tab_indicator_x_.snap(96.0f);
    tab_indicator_w_.snap(100.0f);
    toast_active_ = false;
    toast_frames_left_ = 0u;
    toast_slide_.snap(0.0f);
    prev_buttons_ = 0u;
    stick_dir_prev_ = 0u;
    repeat_timer_ = 0u;
    held_nav_mask_ = 0u;
    apply_hub_lightbar();
}

void UiShell::set_games(const ShellGameItem* items, size_t count) noexcept {
    game_count_ = std::min(count, kMaxGames);
    for (size_t i = 0u; i < game_count_; ++i) {
        games_[i] = items[i];
    }
    if (selected_game_ >= game_count_) {
        selected_game_ = 0u;
    }
    carousel_scroll_.target = static_cast<float>(selected_game_);
    hover_frames_ = 0u;
    snd0_requested_for_sel_ = false;
    sync_selected_game_config();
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

void UiShell::set_backdrop_art(const uint32_t* curr_rgba,
                               uint32_t curr_w,
                               uint32_t curr_h,
                               const uint32_t* prev_rgba,
                               uint32_t prev_w,
                               uint32_t prev_h) noexcept {
    pic_curr_ = curr_rgba;
    pic_curr_w_ = curr_w;
    pic_curr_h_ = curr_h;
    pic_prev_ = prev_rgba;
    pic_prev_w_ = prev_w;
    pic_prev_h_ = prev_h;
    pic_fade_ = (prev_rgba != nullptr) ? 0.0f : 1.0f;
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

    if (selected_game_ < game_count_ && games_[selected_game_].disc_id[0] != '\0' &&
        !games_[selected_game_].is_builtin) {
        core::GameConfig loaded{};
        if (core::load_game_config(games_[selected_game_].disc_id, loaded)) {
            active_game_cfg_ = loaded;
            games_[selected_game_].has_cfg = true;
        }
    }
}

void UiShell::apply_hub_lightbar() const noexcept {
    switch (hub_) {
        case ConsoleHub::Games:       platform::set_pad_lightbar(255u, 150u, 28u); break;
        case ConsoleHub::Saves:       platform::set_pad_lightbar(40u, 210u, 140u); break;
        case ConsoleHub::Multiplayer: platform::set_pad_lightbar(160u, 100u, 255u); break;
        case ConsoleHub::System:      platform::set_pad_lightbar(36u, 205u, 245u); break;
        default: break;
    }
}

ShellStepResult UiShell::update_60hz(const platform::PadState& pad, UiSoundscape* sfx) noexcept {
    ShellStepResult res{};
    time_sec_ += 1.0f / 60.0f;

    if (pic_fade_ < 1.0f) {
        pic_fade_ += 1.0f / 16.0f;  // ~260 ms smooth crossfade
        if (pic_fade_ > 1.0f) pic_fade_ = 1.0f;
    }

    (void)carousel_scroll_.step_60hz(20.0f);
    (void)focus_scale_.step_60hz(24.0f);
    drawer_slide_.target = game_drawer_open_ ? 1.0f : 0.0f;
    (void)drawer_slide_.step_60hz(22.0f);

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
        sfx->set_music_ducked(game_drawer_open_ || hub_ != ConsoleHub::Games);
    }

    // Boot splash countdown
    if (boot_frames_ > 0u) {
        if (boot_frames_ == 45u && sfx) {
            sfx->play(UiSound::Boot);
        }
        --boot_frames_;
        prev_buttons_ = pad.buttons;
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // Combine D-Pad + Left Stick into unified directional navigation with held-repeat.
    uint8_t stick_dir = 0u;
    if (pad.lx < 64u) stick_dir |= 1u;
    if (pad.lx > 192u) stick_dir |= 2u;
    if (pad.ly < 64u) stick_dir |= 4u;
    if (pad.ly > 192u) stick_dir |= 8u;

    uint32_t newly_pressed = pad.buttons & ~prev_buttons_;
    const uint8_t stick_new = stick_dir & static_cast<uint8_t>(~stick_dir_prev_);
    if (stick_new & 1u) newly_pressed |= platform::kPadLeft;
    if (stick_new & 2u) newly_pressed |= platform::kPadRight;
    if (stick_new & 4u) newly_pressed |= platform::kPadUp;
    if (stick_new & 8u) newly_pressed |= platform::kPadDown;

    uint32_t cur_nav = pad.buttons & (platform::kPadLeft | platform::kPadRight | platform::kPadUp | platform::kPadDown);
    if (stick_dir & 1u) cur_nav |= platform::kPadLeft;
    if (stick_dir & 2u) cur_nav |= platform::kPadRight;
    if (stick_dir & 4u) cur_nav |= platform::kPadUp;
    if (stick_dir & 8u) cur_nav |= platform::kPadDown;

    if (cur_nav != 0u && cur_nav == held_nav_mask_) {
        ++repeat_timer_;
        if (repeat_timer_ >= 20u && ((repeat_timer_ - 20u) % 6u) == 0u) {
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
    const bool p_opt   = (newly_pressed & platform::kPadOptions) != 0u;
    const bool p_l1    = (newly_pressed & platform::kPadL1) != 0u;
    const bool p_r1    = (newly_pressed & platform::kPadR1) != 0u;

    // 1. Per-Game Settings Drawer (modal on top of GAMES hub)
    if (game_drawer_open_) {
        if (p_circ || p_opt) {
            game_drawer_open_ = false;
            if (sfx) sfx->play(UiSound::Back);
        } else if (p_up) {
            game_drawer_row_ = (game_drawer_row_ == 0u) ? 4u : static_cast<uint8_t>(game_drawer_row_ - 1u);
            if (sfx) sfx->play(UiSound::Move);
        } else if (p_down) {
            game_drawer_row_ = static_cast<uint8_t>((game_drawer_row_ + 1u) % 5u);
            if (sfx) sfx->play(UiSound::Move);
        } else if (p_left || p_right || p_cross) {
            const int dir = p_left ? -1 : 1;
            switch (game_drawer_row_) {
                case 0u: active_game_cfg_.render_mode = static_cast<uint8_t>((active_game_cfg_.render_mode + dir + 4) % 4); break;
                case 1u: active_game_cfg_.fullscreen_zoom = active_game_cfg_.fullscreen_zoom ? 0u : 1u; break;
                case 2u: active_game_cfg_.right_stick_mode = static_cast<uint8_t>((active_game_cfg_.right_stick_mode + dir + 4) % 4); break;
                case 3u: active_game_cfg_.rumble_strength = step_rumble(active_game_cfg_.rumble_strength, dir); break;
                case 4u: active_game_cfg_.audio_filter = static_cast<uint8_t>((active_game_cfg_.audio_filter + dir + 3) % 3); break;
                default: break;
            }
            if (selected_game_ < game_count_ && games_[selected_game_].disc_id[0] != '\0' &&
                !games_[selected_game_].is_builtin) {
                (void)core::save_game_config(games_[selected_game_].disc_id, active_game_cfg_);
                games_[selected_game_].has_cfg = true;
            }
            if (sfx) sfx->play(UiSound::Confirm);
        }
        if (sfx) sfx->tick_60hz();
        return res;
    }

    // 2. Top-level Console Hub switching (L1 / R1)
    if (p_l1) {
        const uint8_t cur = static_cast<uint8_t>(hub_);
        hub_ = static_cast<ConsoleHub>((cur + 3u) % 4u);
        apply_hub_lightbar();
        if (sfx) sfx->play(UiSound::TabLeft);
    } else if (p_r1) {
        const uint8_t cur = static_cast<uint8_t>(hub_);
        hub_ = static_cast<ConsoleHub>((cur + 1u) % 4u);
        apply_hub_lightbar();
        if (sfx) sfx->play(UiSound::TabRight);
    }

    // 3. Per-hub interaction
    if (hub_ == ConsoleHub::Games) {
        if (games_row_ == 0u) {
            if ((p_left || p_right) && game_count_ > 1u) {
                if (p_left) {
                    selected_game_ = (selected_game_ == 0u) ? (game_count_ - 1u) : (selected_game_ - 1u);
                } else {
                    selected_game_ = (selected_game_ + 1u) % game_count_;
                }
                carousel_scroll_.target = static_cast<float>(selected_game_);
                focus_scale_.snap(0.92f);
                focus_scale_.target = 1.0f;
                hover_frames_ = 0u;
                snd0_requested_for_sel_ = false;
                if (sfx) {
                    sfx->stop_music();
                    sfx->play(UiSound::Move);
                }
                sync_selected_game_config();
                res.need_pic1_refresh = true;
            } else if ((p_up || p_down) && game_count_ > 0u) {
                games_row_ = 1u;
                hero_btn_ = 0u;
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_cross && selected_game_ < game_count_) {
                if (sfx) {
                    sfx->stop_music();
                    sfx->play(UiSound::Confirm);
                }
                res.action = ShellActionKind::LaunchGame;
                res.game_index = selected_game_;
            } else if (p_opt && selected_game_ < game_count_) {
                sync_selected_game_config();
                game_drawer_open_ = true;
                game_drawer_row_ = 0u;
                if (sfx) sfx->play(UiSound::Confirm);
            } else if (p_sq && selected_game_ < game_count_) {
                games_[selected_game_].favorite = !games_[selected_game_].favorite;
                show_toast(games_[selected_game_].favorite ? "ADDED TO FAVORITES" : "REMOVED FROM FAVORITES",
                           games_[selected_game_].title,
                           theme::kAccentAmber);
                if (sfx) sfx->play(UiSound::Toast);
            } else if (p_tri) {
                if (sfx) sfx->play(UiSound::Confirm);
                res.action = ShellActionKind::RescanLibrary;
            }
        } else {
            // Row 1: Hero Action Bar [0=PLAY, 1=SETTINGS, 2=FAVORITE, 3=RESCAN]
            if (p_down || p_up || p_circ) {
                games_row_ = 0u;
                if (sfx) sfx->play(p_circ ? UiSound::Back : UiSound::Move);
            } else if (p_left) {
                hero_btn_ = (hero_btn_ == 0u) ? 3u : static_cast<uint8_t>(hero_btn_ - 1u);
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_right) {
                hero_btn_ = static_cast<uint8_t>((hero_btn_ + 1u) % 4u);
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_cross && selected_game_ < game_count_) {
                if (hero_btn_ == 0u) {
                    if (sfx) {
                        sfx->stop_music();
                        sfx->play(UiSound::Confirm);
                    }
                    res.action = ShellActionKind::LaunchGame;
                    res.game_index = selected_game_;
                } else if (hero_btn_ == 1u) {
                    sync_selected_game_config();
                    game_drawer_open_ = true;
                    game_drawer_row_ = 0u;
                    if (sfx) sfx->play(UiSound::Confirm);
                } else if (hero_btn_ == 2u) {
                    games_[selected_game_].favorite = !games_[selected_game_].favorite;
                    show_toast(games_[selected_game_].favorite ? "ADDED TO FAVORITES" : "REMOVED FROM FAVORITES",
                               games_[selected_game_].title,
                               theme::kAccentAmber);
                    if (sfx) sfx->play(UiSound::Toast);
                } else {
                    if (sfx) sfx->play(UiSound::Confirm);
                    res.action = ShellActionKind::RescanLibrary;
                }
            }
        }

        // Trigger SND0.AT3 hover music after lingering ~400 ms on a title.
        if (settings_.hover_music_enabled && game_count_ > 0u && !snd0_requested_for_sel_) {
            ++hover_frames_;
            if (hover_frames_ >= 24u) {
                snd0_requested_for_sel_ = true;
                res.need_snd0_load = true;
                res.game_index = selected_game_;
            }
        }
    } else if (hub_ == ConsoleHub::Saves) {
        if (p_left || p_right) {
            saves_focus_col_ ^= 1u;
            if (sfx) sfx->play(UiSound::Move);
        } else if (saves_focus_col_ == 0u && save_count_ > 0u) {
            if (p_up) {
                selected_save_ = (selected_save_ == 0u) ? (save_count_ - 1u) : (selected_save_ - 1u);
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_down) {
                selected_save_ = (selected_save_ + 1u) % save_count_;
                if (sfx) sfx->play(UiSound::Move);
            }
        } else if (saves_focus_col_ == 1u) {
            if (p_up || p_down) {
                selected_save_ = (selected_save_ == 0u) ? 1u : 0u;  // reuse as 0=Export, 1=Import
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_cross) {
                if (sfx) sfx->play(UiSound::Confirm);
                res.action = (selected_save_ & 1u) ? ShellActionKind::ImportBackup : ShellActionKind::ExportBackup;
            }
        }
        if (p_sq) {
            if (sfx) sfx->play(UiSound::Confirm);
            res.action = ShellActionKind::ExportBackup;
        } else if (p_tri) {
            if (sfx) sfx->play(UiSound::Confirm);
            res.action = ShellActionKind::ImportBackup;
        }
    } else if (hub_ == ConsoleHub::Multiplayer) {
        if (p_left || p_right) {
            mp_mode_ ^= 1u;
            if (sfx) sfx->play(UiSound::Move);
        } else if (p_cross) {
            show_toast("MULTIPLAYER ENGINE",
                       "Ad-Hoc Lobby UI ready — live libSceNet sockets arrive in Phase NET-1",
                       theme::kAccentViolet);
            if (sfx) sfx->play(UiSound::Toast);
        }
    } else if (hub_ == ConsoleHub::System) {
        if (!sys_focus_right_) {
            if (p_up) {
                sys_category_ = (sys_category_ == 0u) ? 4u : static_cast<uint8_t>(sys_category_ - 1u);
                sys_item_ = 0u;
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_down) {
                sys_category_ = static_cast<uint8_t>((sys_category_ + 1u) % 5u);
                sys_item_ = 0u;
                if (sfx) sfx->play(UiSound::Move);
            } else if ((p_right || p_cross) && sys_category_ < 4u) {
                sys_focus_right_ = true;
                sys_item_ = 0u;
                if (sfx) sfx->play(UiSound::Confirm);
            }
        } else {
            const uint8_t max_items = (sys_category_ == 0u || sys_category_ == 1u || sys_category_ == 2u) ? 3u : 3u;
            if (p_circ) {
                sys_focus_right_ = false;
                if (sfx) sfx->play(UiSound::Back);
            } else if (p_up) {
                sys_item_ = (sys_item_ == 0u) ? static_cast<uint8_t>(max_items - 1u)
                                              : static_cast<uint8_t>(sys_item_ - 1u);
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_down) {
                sys_item_ = static_cast<uint8_t>((sys_item_ + 1u) % max_items);
                if (sfx) sfx->play(UiSound::Move);
            } else if (p_left || p_right || p_cross) {
                const int dir = p_left ? -1 : 1;
                if (sys_category_ == 0u) {
                    if (sys_item_ == 0u) settings_.default_render_mode = static_cast<uint8_t>((settings_.default_render_mode + dir + 4) % 4);
                    else if (sys_item_ == 1u) settings_.default_fullscreen_4x = settings_.default_fullscreen_4x ? 0u : 1u;
                    else settings_.show_waves = !settings_.show_waves;
                } else if (sys_category_ == 1u) {
                    if (sys_item_ == 0u) settings_.default_audio_filter = static_cast<uint8_t>((settings_.default_audio_filter + dir + 3) % 3);
                    else if (sys_item_ == 1u) settings_.sfx_enabled = !settings_.sfx_enabled;
                    else settings_.hover_music_enabled = !settings_.hover_music_enabled;
                } else if (sys_category_ == 2u) {
                    if (sys_item_ == 0u) settings_.default_right_stick_mode = static_cast<uint8_t>((settings_.default_right_stick_mode + dir + 4) % 4);
                    else if (sys_item_ == 1u) settings_.default_rumble_strength = step_rumble(settings_.default_rumble_strength, dir);
                    else settings_.ui_haptics_enabled = !settings_.ui_haptics_enabled;
                } else if (sys_category_ == 3u && p_cross) {
                    if (sys_item_ == 0u) res.action = ShellActionKind::ExportBackup;
                    else if (sys_item_ == 1u) res.action = ShellActionKind::ImportBackup;
                    else res.action = ShellActionKind::RescanLibrary;
                }
                sync_selected_game_config();
                if (sfx) sfx->play(UiSound::Confirm);
            }
        }
    }

    if (sfx) sfx->tick_60hz();
    return res;
}

void UiShell::draw_top_bar(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    // Feather top obsidian veil for unobstructed upper PIC1 artwork
    canvas.fill_gradient_v(0, 0, 1920, 126, rgba(7, 8, 13, 214), rgba(7, 8, 13, 0));

    // Left: Custom Sculpted P5PSP Obsidian Brand Emblem Pill (dual Amber + Cyan dots)
    canvas.draw_drop_shadow(72, 34, 176, 48, 24, 10, 90u);
    canvas.fill_pill(72, 34, 176, 48, theme::kGlassElevated);
    canvas.stroke_rounded_rect(72, 34, 176, 48, 24, 1, with_alpha(theme::kAccentAmber, 120u));
    canvas.fill_circle(98.0f, 54.0f, 5.5f, theme::kAccentAmber);
    canvas.fill_circle(107.0f, 62.0f, 4.5f, theme::kAccentCyan);
    font.draw_text(canvas, 124, 46, "P5PSP", FontSize::Body, theme::kTextPrimary);

    // Center: Floating Obsidian Glass Hub Switcher Pill
    const uint8_t active_idx = static_cast<uint8_t>(hub_);
    int32_t tab_widths[4]{};
    int32_t total_tabs_w = 16;
    for (uint8_t i = 0u; i < 4u; ++i) {
        tab_widths[i] = font.measure_text(kHubNames[i], FontSize::Body) + 44;
        total_tabs_w += tab_widths[i] + 8;
    }
    const int32_t pill_x = (1920 - total_tabs_w) / 2;
    canvas.draw_drop_shadow(pill_x, 32, total_tabs_w, 52, 26, 12, 100u);
    canvas.fill_pill(pill_x, 32, total_tabs_w, 52, theme::kObsidianDock);
    canvas.stroke_rounded_rect(pill_x, 32, total_tabs_w, 52, 26, 1, theme::kGlassBorder);

    uint32_t hub_accent = theme::kAccentAmber;
    if (hub_ == ConsoleHub::Saves) hub_accent = theme::kAccentEmerald;
    else if (hub_ == ConsoleHub::Multiplayer) hub_accent = theme::kAccentViolet;
    else if (hub_ == ConsoleHub::System) hub_accent = theme::kAccentCyan;

    int32_t tx = pill_x + 8;
    for (uint8_t i = 0u; i < 4u; ++i) {
        const bool is_cur = (i == active_idx);
        if (is_cur) {
            canvas.fill_pill(tx, 38, tab_widths[i], 40, hub_accent);
        }
        const int32_t tw = font.measure_text(kHubNames[i], FontSize::Body);
        const int32_t text_x = tx + (tab_widths[i] - tw) / 2;
        font.draw_text(canvas,
                       text_x,
                       47,
                       kHubNames[i],
                       FontSize::Body,
                       is_cur ? theme::kBgAbyss : theme::kTextSecondary);
        tx += tab_widths[i] + 8;
    }

    // Right: Compact Obsidian Hardware Status Strip (RDNA2 + 48kHz + P1)
    canvas.fill_pill(1494, 38, 128, 40, theme::kGlassSurface);
    canvas.stroke_rounded_rect(1494, 38, 128, 40, 20, 1, with_alpha(theme::kAccentCyan, 100u));
    canvas.fill_circle(1515.0f, 58.0f, 4.5f, theme::kAccentCyan);
    font.draw_text(canvas, 1529, 50, "RDNA2", FontSize::Caption, theme::kTextPrimary);

    canvas.fill_pill(1632, 38, 120, 40, theme::kGlassSurface);
    canvas.stroke_rounded_rect(1632, 38, 120, 40, 20, 1, theme::kGlassBorder);
    canvas.fill_circle(1652.0f, 58.0f, 4.5f, diag_.audio_ready ? theme::kAccentEmerald : theme::kAccentAmber);
    font.draw_text(canvas, 1666, 50, diag_.audio_ready ? "48KHZ" : "MUTE", FontSize::Caption, theme::kTextPrimary);

    canvas.fill_pill(1762, 38, 86, 40, theme::kGlassSurface);
    canvas.stroke_rounded_rect(1762, 38, 86, 40, 20, 1, theme::kGlassBorder);
    canvas.fill_circle(1783.0f, 58.0f, 4.5f, diag_.pad_connected ? theme::kAccentAmber : theme::kTextMuted);
    font.draw_text(canvas, 1797, 50, "P1", FontSize::Caption, diag_.pad_connected ? theme::kTextPrimary : theme::kTextMuted);
}

void UiShell::draw_games_hub(UiCanvas& canvas, const UiFontAtlas& font, const UiSoundscape* sfx) const noexcept {
    // Rich two-stage bottom-dock obsidian scrim (upper showcase stays vivid, hero & dock get crisp readability)
    canvas.fill_gradient_v(0, 440, 1920, 260, rgba(7, 8, 13, 0), rgba(7, 8, 13, 196));
    canvas.fill_gradient_v(0, 700, 1920, 380, rgba(7, 8, 13, 196), rgba(7, 8, 13, 248));

    // 1. Cinematic Hero Stage (anchored directly above the Floating Bottom Dock)
    if (selected_game_ < game_count_) {
        const auto& g = games_[selected_game_];

        // Eyebrow badge in smoked obsidian pill with glowing amber pip
        const char* eyebrow = g.favorite ? "FAVORITE TITLE" : (g.is_builtin ? "BUILT-IN HOMEBREW" : "PSP LIBRARY");
        const int32_t ew = font.measure_text(eyebrow, FontSize::Caption) + 40;
        canvas.fill_pill(80, 540, ew, 28, rgba(10, 11, 17, 215));
        canvas.stroke_rounded_rect(80, 540, ew, 28, 14, 1, with_alpha(theme::kAccentAmber, 125u));
        canvas.fill_circle(96.0f, 554.0f, 4.0f, theme::kAccentAmber);
        font.draw_text(canvas, 108, 546, eyebrow, FontSize::Caption, theme::kAccentGold);

        // Bold Hero Game Title
        font.draw_text_ellipsis(canvas, 80, 578, 1080, g.title, FontSize::Hero, theme::kTextPrimary, true);

        // Technical Metadata Chips
        int32_t px = 80;
        auto draw_pill = [&](const char* label, uint32_t col, bool with_music_icon = false) {
            const int32_t ic_w = with_music_icon ? (font.icon_width(UiIcon::Music, FontSize::Caption) + 6) : 0;
            const int32_t tw = font.measure_text(label, FontSize::Caption);
            const int32_t bw = ic_w + tw + 26;
            canvas.fill_pill(px, 646, bw, 32, rgba(13, 15, 23, 224));
            canvas.stroke_rounded_rect(px, 646, bw, 32, 16, 1, with_alpha(col, 135u));
            int32_t tx = px + 13;
            if (with_music_icon) {
                font.draw_icon(canvas, tx, 654, UiIcon::Music, FontSize::Caption, col);
                tx += ic_w;
            }
            font.draw_text(canvas, tx, 654, label, FontSize::Caption, col);
            px += bw + 10;
        };

        draw_pill(g.disc_id[0] ? g.disc_id : "LOCAL", theme::kTextSecondary);
        draw_pill(render_mode_short(active_game_cfg_.render_mode), theme::kAccentCyan);
        draw_pill(audio_filter_name(active_game_cfg_.audio_filter), theme::kAccentViolet);
        if (g.has_save) draw_pill("SAVE", theme::kAccentEmerald);
        if (g.has_cfg) draw_pill("CFG", theme::kAccentAmber);
        if (sfx && sfx->is_music_playing()) draw_pill("THEME", theme::kAccentGold, true);

        // Sculpted Right-Aligned Hero Action Bar (PLAY GAME + compact icon pills)
        struct BtnSpec {
            UiIcon icon;
            const char* label;
            int32_t w;
        };
        const BtnSpec btns[4] = {
            {UiIcon::Play,   "PLAY GAME", 224},
            {UiIcon::Gear,   "SETTINGS",  164},
            {UiIcon::Star,   g.favorite ? "SAVED" : "FAV", 118},
            {UiIcon::Rewind, "SCAN",      118},
        };
        const int32_t bar_total_w = btns[0].w + btns[1].w + btns[2].w + btns[3].w + 3 * 12;
        int32_t bx = 1840 - bar_total_w;
        constexpr int32_t by = 626;
        for (uint8_t b = 0u; b < 4u; ++b) {
            const bool primary = (b == 0u);
            const bool focused = (games_row_ == 1u && hero_btn_ == b);
            const uint32_t fill = focused ? theme::kAccentGold
                                          : (primary ? theme::kAccentAmber : theme::kGlassElevated);
            const uint32_t fg = (focused || primary) ? theme::kBgAbyss : theme::kTextPrimary;
            if (focused || primary) {
                canvas.draw_drop_shadow(bx, by, btns[b].w, 56, 28, focused ? 16 : 10, 120u);
            }
            canvas.fill_pill(bx, by, btns[b].w, 56, fill);
            if (focused) {
                canvas.stroke_rounded_rect(bx - 3, by - 3, btns[b].w + 6, 62, 31, 2, theme::kTextPrimary);
            } else if (!primary) {
                canvas.stroke_rounded_rect(bx, by, btns[b].w, 56, 28, 1, theme::kGlassBorder);
            }
            const int32_t ic_w = font.icon_width(btns[b].icon, FontSize::Body);
            const int32_t lw = font.measure_text(btns[b].label, FontSize::Body);
            const int32_t content_x = bx + (btns[b].w - (ic_w + 10 + lw)) / 2;
            font.draw_icon(canvas, content_x, by + 17, btns[b].icon, FontSize::Body, fg);
            font.draw_text(canvas, content_x + ic_w + 10, by + 17, btns[b].label, FontSize::Body, fg);
            bx += btns[b].w + 12;
        }
    }

    // 2. Floating Smoked-Obsidian Bottom Game Dock
    constexpr int32_t kDockX = 72;
    constexpr int32_t kDockY = 726;
    constexpr int32_t kDockW = 1776;
    constexpr int32_t kDockH = 244;
    canvas.draw_drop_shadow(kDockX, kDockY, kDockW, kDockH, 28, 18, 140u);
    canvas.fill_rounded_rect(kDockX, kDockY, kDockW, kDockH, 28, theme::kObsidianDock);
    canvas.stroke_rounded_rect(kDockX,
                               kDockY,
                               kDockW,
                               kDockH,
                               28,
                               1,
                               games_row_ == 0u ? with_alpha(theme::kAccentAmber, 110u) : theme::kGlassBorder);
    // Subtle warm top specular highlight line across dock roof
    canvas.fill_rect(kDockX + 48, kDockY + 1, kDockW - 96, 1, theme::kSpecularTop);

    // Dock header strip (compact counter on top-right)
    if (game_count_ > 0u) {
        char cnt_buf[32];
        std::snprintf(cnt_buf, sizeof(cnt_buf), "%02u / %02u",
                      static_cast<unsigned>(selected_game_ + 1u),
                      static_cast<unsigned>(game_count_));
        const int32_t cw = font.measure_text(cnt_buf, FontSize::Caption);
        font.draw_text(canvas, kDockX + kDockW - cw - 28, kDockY + 14, cnt_buf, FontSize::Caption, theme::kTextMuted);
    }

    // Smooth horizontal ICON0.PNG cards inside the floating bottom dock
    constexpr int32_t kFocusW = 312;
    constexpr int32_t kFocusH = 174;
    constexpr int32_t kCardW = 248;
    constexpr int32_t kCardH = 138;
    constexpr int32_t kCardGap = 22;
    constexpr int32_t kAnchorX = kDockX + 34;
    constexpr int32_t kAnchorY = kDockY + 35;

    canvas.set_scissor(kDockX + 16, kDockY + 8, kDockW - 32, kDockH - 16);
    const float scroll = carousel_scroll_.value;
    for (size_t i = 0u; i < game_count_; ++i) {
        const float rel = static_cast<float>(i) - scroll;
        if (rel < -1.5f || rel > 6.5f) continue;

        const bool is_sel = (i == selected_game_);
        const float boost = is_sel ? clamp_01(focus_scale_.value) : 0.0f;
        const int32_t cw = is_sel ? static_cast<int32_t>(kCardW + (kFocusW - kCardW) * boost) : kCardW;
        const int32_t ch = is_sel ? static_cast<int32_t>(kCardH + (kFocusH - kCardH) * boost) : kCardH;

        int32_t cx = kAnchorX;
        if (rel >= 0.0f) {
            if (is_sel) {
                cx = kAnchorX + static_cast<int32_t>(rel * static_cast<float>(kCardW + kCardGap));
            } else {
                const float extra = (rel > 0.0f) ? static_cast<float>(kFocusW - kCardW + 10) : 0.0f;
                cx = kAnchorX + static_cast<int32_t>(rel * static_cast<float>(kCardW + kCardGap) + extra);
            }
        } else {
            cx = kAnchorX + static_cast<int32_t>(rel * static_cast<float>(kCardW + kCardGap));
        }
        const int32_t cy = kAnchorY + (kFocusH - ch) / 2 - (is_sel ? 4 : 0);

        canvas.draw_drop_shadow(cx, cy, cw, ch, 18, is_sel ? 16 : 8, is_sel ? 136u : 75u);
        if (games_[i].has_icon && games_[i].icon_rgba) {
            canvas.blit_image_rounded(
                cx, cy, cw, ch, games_[i].icon_rgba, games_[i].icon_w, games_[i].icon_h, 16, is_sel ? 255u : 200u);
        } else {
            canvas.fill_rounded_rect(cx, cy, cw, ch, 16, is_sel ? theme::kGlassFocus : theme::kGlassSurface);
            font.draw_text_ellipsis(canvas,
                                    cx + 18,
                                    cy + (ch / 2) - 11,
                                    cw - 36,
                                    games_[i].title,
                                    FontSize::Body,
                                    is_sel ? theme::kTextPrimary : theme::kTextSecondary,
                                    true);
        }
        if (is_sel) {
            const uint32_t ring = (games_row_ == 0u) ? theme::kAccentAmber : with_alpha(theme::kAccentAmber, 130u);
            canvas.stroke_rounded_rect(cx - 3, cy - 3, cw + 6, ch + 6, 19, 3, ring);
            // Glowing amber indicator pip centered under the focused card
            canvas.fill_pill(cx + (cw - 48) / 2, cy + ch + 10, 48, 4, ring);
        } else {
            canvas.stroke_rounded_rect(cx, cy, cw, ch, 16, 1, theme::kGlassBorder);
        }
        if (games_[i].favorite) {
            canvas.fill_circle(static_cast<float>(cx + cw - 20), static_cast<float>(cy + 20), 12.0f, rgba(7, 8, 13, 210));
            font.draw_icon(canvas, cx + cw - 28, cy + 12, UiIcon::Star, FontSize::Caption, theme::kAccentAmber);
        }
    }
    canvas.reset_scissor();

    // 3. Minimal Bottom Console Legend
    int32_t hx = 80;
    auto hint = [&](UiIcon ic, const char* label, uint32_t col) {
        font.draw_icon(canvas, hx, 1006, ic, FontSize::Caption, col);
        hx += font.icon_width(ic, FontSize::Caption) + 7;
        font.draw_text_shadow(canvas, hx, 1006, label, FontSize::Caption, theme::kTextSecondary);
        hx += font.measure_text(label, FontSize::Caption) + 28;
    };
    hint(UiIcon::Cross, "Launch", theme::kAccentAmber);
    hint(UiIcon::Triangle, "Rescan", theme::kAccentCyan);
    hint(UiIcon::Square, "Favorite", theme::kAccentGold);
    font.draw_text_shadow(canvas, hx, 1006, "UP  Action Bar     OPT  Game Settings", FontSize::Caption, theme::kTextSecondary);
    const char* hub_hint = "L1 / R1  Switch Hub";
    font.draw_text_shadow(canvas, 1848 - font.measure_text(hub_hint, FontSize::Caption), 1006, hub_hint, FontSize::Caption, theme::kTextSecondary);

    if (drawer_slide_.value > 0.01f) {
        draw_game_settings_drawer(canvas, font);
    }
}

void UiShell::draw_game_settings_drawer(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const float t = clamp_01(drawer_slide_.value);
    const uint8_t scrim_a = static_cast<uint8_t>(t * 155.0f);
    canvas.fill_rect(0, 0, 1920, 1080, rgba(4, 5, 10, scrim_a));

    constexpr int32_t kDW = 660;
    const int32_t dx = 1920 - static_cast<int32_t>(static_cast<float>(kDW) * t);
    canvas.draw_drop_shadow(dx, 0, kDW, 1080, 0, 24, 160u);
    canvas.fill_rect(dx, 0, kDW, 1080, rgba(11, 13, 20, 246));
    canvas.fill_rect(dx, 0, 2, 1080, with_alpha(theme::kAccentAmber, 200u));

    font.draw_icon(canvas, dx + 42, 62, UiIcon::Gear, FontSize::Heading, theme::kAccentAmber);
    font.draw_text_shadow(canvas, dx + 82, 60, "GAME SETTINGS", FontSize::Heading, theme::kTextPrimary);
    if (selected_game_ < game_count_) {
        font.draw_text_ellipsis(
            canvas, dx + 42, 104, kDW - 84, games_[selected_game_].title, FontSize::Caption, theme::kTextSecondary, false);
    }
    canvas.fill_rect(dx + 42, 138, kDW - 84, 1, theme::kGlassBorder);

    char vals[5][48]{};
    std::snprintf(vals[0], sizeof(vals[0]), "%s", render_mode_long(active_game_cfg_.render_mode));
    std::snprintf(vals[1], sizeof(vals[1]), "%s", active_game_cfg_.fullscreen_zoom ? "4X Fullscreen (1080p)" : "3X Centered + HUD");
    std::snprintf(vals[2], sizeof(vals[2]), "%s", rstick_label(active_game_cfg_.right_stick_mode));
    std::snprintf(vals[3], sizeof(vals[3]), "%u%%", static_cast<unsigned>(active_game_cfg_.rumble_strength));
    std::snprintf(vals[4], sizeof(vals[4]), "%s", audio_filter_name(active_game_cfg_.audio_filter));

    const char* labels[5] = {
        "Internal Resolution",
        "Display Zoom",
        "Right Stick Camera",
        "DualSense SFX Rumble",
        "Audio Resampler & Spatial",
    };

    for (uint8_t r = 0u; r < 5u; ++r) {
        const int32_t ry = 172 + static_cast<int32_t>(r) * 102;
        const bool sel = (r == game_drawer_row_);
        canvas.fill_rounded_rect(dx + 36, ry, kDW - 72, 84, 14, sel ? theme::kGlassFocus : theme::kGlassSurface);
        if (sel) {
            canvas.stroke_rounded_rect(dx + 36, ry, kDW - 72, 84, 14, 2, theme::kAccentAmber);
        } else {
            canvas.stroke_rounded_rect(dx + 36, ry, kDW - 72, 84, 14, 1, theme::kGlassBorder);
        }
        font.draw_text(canvas, dx + 58, ry + 14, labels[r], FontSize::Caption, theme::kTextSecondary);
        char vbuf[64];
        std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", vals[r]);
        font.draw_text(canvas, dx + 58, ry + 42, vbuf, FontSize::Body, sel ? theme::kAccentGold : theme::kTextPrimary);
    }

    font.draw_text(canvas, dx + 42, 980, "Changes auto-save to /download0/config/", FontSize::Caption, theme::kTextMuted);
    font.draw_text(canvas, dx + 42, 1010, "Left/Right/X: Adjust    Circle/OPT: Close", FontSize::Caption, theme::kAccentCyan);
}

void UiShell::draw_saves_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    // Left Panel: Memory Card (/download0/memstick/PSP/SAVEDATA)
    canvas.draw_drop_shadow(96, 152, 960, 816, 20, 14, 110u);
    canvas.fill_rounded_rect(96, 152, 960, 816, 20, theme::kGlassSurface);
    canvas.stroke_rounded_rect(96, 152, 960, 816, 20, saves_focus_col_ == 0u ? 2 : 1,
                               saves_focus_col_ == 0u ? theme::kAccentEmerald : theme::kGlassBorder);

    font.draw_icon(canvas, 128, 184, UiIcon::Save, FontSize::Heading, theme::kAccentEmerald);
    font.draw_text_shadow(canvas, 168, 182, "MEMORY CARD (/download0)", FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(128, 226, 896, 1, theme::kGlassBorder);

    if (save_count_ == 0u) {
        font.draw_text(canvas, 140, 290, "No PSP save folders yet.", FontSize::Body, theme::kTextSecondary);
        font.draw_text(canvas, 140, 328, "Save in any PSP game — it persists automatically across reboots.", FontSize::Caption, theme::kTextMuted);
    } else {
        const size_t vis = std::min<size_t>(save_count_, 7u);
        const size_t top = (selected_save_ >= vis) ? (selected_save_ - vis + 1u) : 0u;
        for (size_t row = 0u; row < vis; ++row) {
            const size_t idx = top + row;
            const int32_t ry = 248 + static_cast<int32_t>(row) * 92;
            const bool sel = (saves_focus_col_ == 0u && idx == selected_save_);
            canvas.fill_rounded_rect(124, ry, 904, 78, 14, sel ? theme::kGlassFocus : rgba(10, 11, 17, 170));
            if (sel) {
                canvas.stroke_rounded_rect(124, ry, 904, 78, 14, 2, theme::kAccentEmerald);
            }
            if (saves_[idx].icon_rgba && saves_[idx].icon_w > 0u) {
                canvas.blit_image_rounded(140, ry + 11, 100, 56, saves_[idx].icon_rgba, saves_[idx].icon_w, saves_[idx].icon_h, 8);
            } else {
                canvas.fill_rounded_rect(140, ry + 11, 100, 56, 8, theme::kGlassElevated);
                font.draw_text(canvas, 166, ry + 28, "SAVE", FontSize::Caption, theme::kAccentEmerald);
            }
            font.draw_text_ellipsis(canvas, 258, ry + 16, 740, saves_[idx].folder, FontSize::Body, theme::kTextPrimary, false);
            font.draw_text(canvas, 258, ry + 48, saves_[idx].disc_id[0] ? saves_[idx].disc_id : "PSP SAVEDATA", FontSize::Caption, theme::kTextSecondary);
        }
    }

    // Right Panel: USB Backup + 5-Slot Save States Preview
    canvas.draw_drop_shadow(1088, 152, 736, 816, 20, 14, 110u);
    canvas.fill_rounded_rect(1088, 152, 736, 816, 20, theme::kGlassSurface);
    canvas.stroke_rounded_rect(1088, 152, 736, 816, 20, saves_focus_col_ == 1u ? 2 : 1,
                               saves_focus_col_ == 1u ? theme::kAccentAmber : theme::kGlassBorder);

    font.draw_text_shadow(canvas, 1122, 182, "BACKUP & SAVE STATES", FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(1122, 226, 668, 1, theme::kGlassBorder);

    const char* acts[2] = {"Export Saves & Configs to USB / Memstick", "Import Saves & Configs from Backup"};
    for (size_t a = 0u; a < 2u; ++a) {
        const int32_t ay = 252 + static_cast<int32_t>(a) * 86;
        const bool sel = (saves_focus_col_ == 1u && ((selected_save_ & 1u) == a));
        canvas.fill_rounded_rect(1122, ay, 668, 68, 14, sel ? theme::kAccentAmber : theme::kGlassElevated);
        if (!sel) canvas.stroke_rounded_rect(1122, ay, 668, 68, 14, 1, theme::kGlassBorder);
        font.draw_text(canvas, 1150, ay + 23, acts[a], FontSize::Body, sel ? theme::kBgAbyss : theme::kTextPrimary);
    }

    font.draw_text(canvas, 1122, 460, "INSTANT SAVE STATES (5 SLOTS)", FontSize::Body, theme::kAccentGold);
    for (int s = 0; s < 5; ++s) {
        const int32_t sy = 502 + s * 78;
        canvas.fill_rounded_rect(1122, sy, 668, 64, 12, rgba(10, 11, 17, 185));
        canvas.stroke_rounded_rect(1122, sy, 668, 64, 12, 1, theme::kGlassBorder);
        char slot_lbl[64];
        std::snprintf(slot_lbl, sizeof(slot_lbl), "Slot %d  —  Empty (Unlocks in Milestone 4)", s + 1);
        font.draw_text(canvas, 1146, sy + 22, slot_lbl, FontSize::Caption, theme::kTextMuted);
    }

    font.draw_text_shadow(canvas, 96, 1000, "Left/Right: Switch Panel   X: Run Action   Square: Quick Export   Triangle: Quick Import", FontSize::Caption, theme::kTextSecondary);
}

void UiShell::draw_multiplayer_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    // Left Panel: Player Profile
    canvas.draw_drop_shadow(96, 152, 540, 816, 20, 14, 110u);
    canvas.fill_rounded_rect(96, 152, 540, 816, 20, theme::kGlassSurface);
    canvas.stroke_rounded_rect(96, 152, 540, 816, 20, 1, theme::kGlassBorder);

    canvas.fill_circle(166.0f, 224.0f, 38.0f, theme::kAccentViolet);
    font.draw_text_shadow(canvas, 145, 209, "P1", FontSize::Heading, theme::kTextPrimary);
    font.draw_text_shadow(canvas, 224, 198, "PLAYER_PS5", FontSize::Heading, theme::kTextPrimary);
    font.draw_text(canvas, 224, 236, "Ad-Hoc Profile Ready", FontSize::Caption, theme::kAccentEmerald);
    canvas.fill_rect(128, 286, 476, 1, theme::kGlassBorder);

    auto kv = [&](int32_t y, const char* k, const char* v, uint32_t vc) {
        font.draw_text(canvas, 132, y, k, FontSize::Caption, theme::kTextSecondary);
        font.draw_text(canvas, 132, y + 24, v, FontSize::Body, vc);
    };
    kv(316, "Virtual PSP MAC Address", "02:P5:50:13:60:01", theme::kTextPrimary);
    kv(392, "Ad-Hoc Channel", "Auto (Channel 1)", theme::kTextPrimary);
    kv(468, "PS5 Network Stack", "libSceNet + libSceNetCtl Verified", theme::kAccentEmerald);
    kv(544, "Interop Protocol", "Local LAN + PRO Ad-Hoc (PPSSPP / PSP)", theme::kAccentPsBlue);

    canvas.fill_rounded_rect(128, 646, 476, 142, 16, rgba(16, 17, 25, 195));
    canvas.stroke_rounded_rect(128, 646, 476, 142, 16, 1, with_alpha(theme::kAccentViolet, 120u));
    font.draw_text(canvas, 152, 668, "LOCAL CO-OP (ROADMAP)", FontSize::Caption, theme::kAccentViolet);
    font.draw_text(canvas, 152, 700, "2-Controller split-screen local", FontSize::Caption, theme::kTextSecondary);
    font.draw_text(canvas, 152, 726, "multiplayer planned after NET-2.", FontSize::Caption, theme::kTextSecondary);

    // Right Panel: Ad-Hoc Lobbies
    canvas.draw_drop_shadow(668, 152, 1156, 816, 20, 14, 110u);
    canvas.fill_rounded_rect(668, 152, 1156, 816, 20, theme::kGlassSurface);
    canvas.stroke_rounded_rect(668, 152, 1156, 816, 20, 2, with_alpha(theme::kAccentViolet, 180u));

    font.draw_icon(canvas, 704, 184, UiIcon::Globe, FontSize::Heading, theme::kAccentViolet);
    font.draw_text_shadow(canvas, 746, 182, "AD-HOC PRO LOBBIES", FontSize::Heading, theme::kTextPrimary);

    // Mode toggle pills
    canvas.fill_pill(1330, 178, 204, 40, mp_mode_ == 0u ? theme::kAccentViolet : theme::kGlassElevated);
    font.draw_text(canvas, 1372, 188, "LOCAL LAN", FontSize::Body, mp_mode_ == 0u ? theme::kBgAbyss : theme::kTextSecondary);
    canvas.fill_pill(1552, 178, 232, 40, mp_mode_ == 1u ? theme::kAccentViolet : theme::kGlassElevated);
    font.draw_text(canvas, 1588, 188, "ONLINE PRO", FontSize::Body, mp_mode_ == 1u ? theme::kBgAbyss : theme::kTextSecondary);

    canvas.fill_rect(704, 238, 1084, 1, theme::kGlassBorder);

    const char* mode_desc = (mp_mode_ == 0u)
                                ? "Zero-config home Wi-Fi / LAN room discovery between PS5s & PPSSPP"
                                : "Connect to open PRO Ad-Hoc relay servers (e.g. socom.cc:27312)";
    font.draw_text(canvas, 704, 264, mode_desc, FontSize::Body, theme::kTextSecondary);

    canvas.fill_rounded_rect(704, 326, 1084, 360, 18, rgba(10, 11, 17, 190));
    canvas.stroke_rounded_rect(704, 326, 1084, 360, 18, 1, theme::kGlassBorder);
    font.draw_text_shadow(canvas, 744, 376, "Multiplayer Hub Shell Ready", FontSize::Heading, theme::kTextPrimary);
    font.draw_text(canvas, 744, 426, "Games auto-match by DISC_ID when you enter an in-game Ad-Hoc lobby.", FontSize::Body, theme::kTextSecondary);
    font.draw_text(canvas, 744, 468, "Next phases: UI-5 (Profile Editor + OSK) -> NET-1 (libSceNet + sceNetAdhoc)", FontSize::Caption, theme::kAccentPsBlue);
    font.draw_text(canvas, 744, 502, "-> NET-2 (LAN UDP Discovery & PRO Ad-Hoc Server Protocol).", FontSize::Caption, theme::kAccentPsBlue);

    font.draw_text_shadow(canvas, 96, 1000, "Left/Right: Switch LAN / Online PRO   X: Status Info   L1/R1: Switch Hub", FontSize::Caption, theme::kTextSecondary);
}

void UiShell::draw_system_hub(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    // Left Category Rail
    canvas.draw_drop_shadow(96, 152, 460, 816, 20, 14, 110u);
    canvas.fill_rounded_rect(96, 152, 460, 816, 20, theme::kGlassSurface);
    canvas.stroke_rounded_rect(96, 152, 460, 816, 20, !sys_focus_right_ ? 2 : 1,
                               !sys_focus_right_ ? theme::kAccentPsBlue : theme::kGlassBorder);

    const char* cats[5] = {
        "Display & Video",
        "Audio & Soundscape",
        "DualSense Pro",
        "Storage & Backup",
        "System & Diagnostics",
    };
    for (uint8_t c = 0u; c < 5u; ++c) {
        const int32_t cy = 192 + static_cast<int32_t>(c) * 86;
        const bool sel = (c == sys_category_);
        canvas.fill_rounded_rect(122, cy, 408, 68, 14, sel ? rgba(18, 34, 46, 232) : rgba(10, 11, 17, 140));
        if (sel) {
            canvas.fill_pill(122, cy + 12, 5, 44, theme::kAccentCyan);
        }
        font.draw_text(canvas, 148, cy + 22, cats[c], FontSize::Body, sel ? theme::kTextPrimary : theme::kTextSecondary);
    }

    // Right Details Panel
    canvas.draw_drop_shadow(588, 152, 1236, 816, 20, 14, 110u);
    canvas.fill_rounded_rect(588, 152, 1236, 816, 20, theme::kGlassSurface);
    canvas.stroke_rounded_rect(588, 152, 1236, 816, 20, sys_focus_right_ ? 2 : 1,
                               sys_focus_right_ ? theme::kAccentPsBlue : theme::kGlassBorder);

    font.draw_text_shadow(canvas, 632, 184, cats[sys_category_], FontSize::Heading, theme::kTextPrimary);
    canvas.fill_rect(632, 228, 1148, 1, theme::kGlassBorder);

    auto draw_setting_row = [&](uint8_t idx, const char* name, const char* val) {
        const int32_t ry = 256 + static_cast<int32_t>(idx) * 100;
        const bool sel = sys_focus_right_ && (sys_item_ == idx);
        canvas.fill_rounded_rect(632, ry, 1148, 82, 14, sel ? theme::kGlassFocus : rgba(10, 11, 17, 175));
        if (sel) canvas.stroke_rounded_rect(632, ry, 1148, 82, 14, 2, theme::kAccentAmber);
        font.draw_text(canvas, 662, ry + 29, name, FontSize::Body, theme::kTextPrimary);
        char vbuf[64];
        std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", val);
        const int32_t vw = font.measure_text(vbuf, FontSize::Body);
        font.draw_text(canvas, 1750 - vw, ry + 29, vbuf, FontSize::Body, sel ? theme::kAccentGold : theme::kAccentCyan);
    };

    if (sys_category_ == 0u) {
        draw_setting_row(0u, "Default Internal Resolution", render_mode_long(settings_.default_render_mode));
        draw_setting_row(1u, "Default Display Zoom", settings_.default_fullscreen_4x ? "4X Fullscreen (1080p)" : "3X Centered + HUD");
        draw_setting_row(2u, "Animated PSP XMB Silk Waves", settings_.show_waves ? "On (60 fps)" : "Off");
    } else if (sys_category_ == 1u) {
        draw_setting_row(0u, "Default Audio Filter", audio_filter_name(settings_.default_audio_filter));
        draw_setting_row(1u, "Console UI Sound Effects", settings_.sfx_enabled ? "On" : "Off");
        draw_setting_row(2u, "Hover Game Music (SND0.AT3)", settings_.hover_music_enabled ? "On" : "Off");
    } else if (sys_category_ == 2u) {
        draw_setting_row(0u, "Default Right-Stick Camera", rstick_label(settings_.default_right_stick_mode));
        char rbuf[24];
        std::snprintf(rbuf, sizeof(rbuf), "%u%%", static_cast<unsigned>(settings_.default_rumble_strength));
        draw_setting_row(1u, "Default DualSense SFX Rumble", rbuf);
        draw_setting_row(2u, "Menu Micro-Haptic Ticks", settings_.ui_haptics_enabled ? "On" : "Off");
    } else if (sys_category_ == 3u) {
        draw_setting_row(0u, "Export Saves & Per-Game Configs", "Press X to Backup");
        draw_setting_row(1u, "Import Saves & Configs from USB", "Press X to Restore");
        draw_setting_row(2u, "Rescan ISO / Homebrew Library", "Press X to Scan");
    } else {
        // Clean Hardware Diagnostics view (formerly cluttered on Home!)
        char line1[128], line2[128], line3[128], line4[128];
        std::snprintf(line1,
                      sizeof(line1),
                      "Self-Test:  DMEM=%s  MIR=%s  CPU=%s  VFPU=%s  LDR=%s  GE=%s  [%s]",
                      diag_.memory_ready ? "OK" : "NO",
                      diag_.mirror_ok ? "OK" : "NO",
                      diag_.cpu_ok ? "OK" : "NO",
                      diag_.fpu_vfpu_ok ? "OK" : "NO",
                      diag_.loader_ok ? "OK" : "NO",
                      diag_.hle_ge_ok ? "OK" : "NO",
                      diag_.self_test_passed() ? "PASS" : "FAIL");
        std::snprintf(line2,
                      sizeof(line2),
                      "Runtime:  PS5 FW 13.60 (PPSA99201)   Zen 2 Worker Lanes: %u   Bus Faults: %llu",
                      diag_.worker_lanes,
                      static_cast<unsigned long long>(diag_.bus_faults));
        std::snprintf(line3,
                      sizeof(line3),
                      "Audio:  %s (48 kHz S16 Stereo, Catmull-Rom Cubic + Soft Limiter)",
                      diag_.audio_ready ? "Active" : "Offline");
        std::snprintf(line4,
                      sizeof(line4),
                      "DualSense Live:  Connected=%s   BTN=0x%06X   L=(%u,%u)   R=(%u,%u)",
                      diag_.pad_connected ? "YES" : "WAIT",
                      diag_.pad_buttons,
                      diag_.pad_lx,
                      diag_.pad_ly,
                      diag_.pad_rx,
                      diag_.pad_ry);

        canvas.fill_rounded_rect(632, 260, 1148, 410, 16, rgba(10, 11, 17, 190));
        canvas.stroke_rounded_rect(632, 260, 1148, 410, 16, 1, theme::kGlassBorder);
        font.draw_text(canvas, 664, 296, line1, FontSize::Body, diag_.self_test_passed() ? theme::kAccentEmerald : theme::kAccentRose);
        font.draw_text(canvas, 664, 354, line2, FontSize::Body, theme::kTextPrimary);
        font.draw_text(canvas, 664, 412, line3, FontSize::Body, theme::kTextSecondary);
        font.draw_text(canvas, 664, 470, line4, FontSize::Body, theme::kAccentPsBlue);
        char gpu_line[224];
        std::snprintf(gpu_line,
                      sizeof(gpu_line),
                      "GPU Probe (M5.1):  %s",
                      diag_.gpu_probe_summary[0] ? diag_.gpu_probe_summary : "Not Run");
        font.draw_text_ellipsis(canvas, 664, 532, 1084, gpu_line, FontSize::Body, theme::kAccentViolet, false);
        font.draw_text(canvas, 664, 604, "Persistent Storage: /download0  (Atomic Fsync + CRC32 Configs)", FontSize::Caption, theme::kTextMuted);
    }

    font.draw_text_shadow(canvas,
                          96,
                          1000,
                          sys_focus_right_ ? "Up/Down: Select   Left/Right/X: Change   Circle: Categories"
                                           : "Up/Down: Category   Right/X: Edit Options   L1/R1: Switch Hub",
                          FontSize::Caption,
                          theme::kTextSecondary);
}

void UiShell::draw_toast(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    if (!toast_active_ || toast_slide_.value <= 0.01f) return;
    const float t = clamp_01(toast_slide_.value);
    constexpr int32_t kTW = 520;
    constexpr int32_t kTH = 82;
    const int32_t tx = 1920 - static_cast<int32_t>(static_cast<float>(kTW + 48) * t);
    constexpr int32_t ty = 112;

    canvas.draw_drop_shadow(tx, ty, kTW, kTH, 16, 12, 130u);
    canvas.fill_rounded_rect(tx, ty, kTW, kTH, 16, rgba(16, 18, 28, 242));
    canvas.stroke_rounded_rect(tx, ty, kTW, kTH, 16, 1, with_alpha(toast_accent_, 180u));
    canvas.fill_pill(tx + 12, ty + 14, 5, kTH - 28, toast_accent_);
    font.draw_text_ellipsis(canvas, tx + 30, ty + 16, kTW - 48, toast_title_, FontSize::Body, theme::kTextPrimary, false);
    font.draw_text_ellipsis(canvas, tx + 30, ty + 48, kTW - 48, toast_sub_, FontSize::Caption, theme::kTextSecondary, false);
}

uint8_t UiShell::pic_fade_u8() const noexcept {
    return static_cast<uint8_t>(clamp_01(pic_fade_) * 255.0f + 0.5f);
}

void UiShell::draw_boot_splash(UiCanvas& canvas, const UiFontAtlas& font, bool backdrop_prerendered) const noexcept {
    if (!backdrop_prerendered) {
        canvas.draw_xmb_backdrop_parallel(time_sec_, nullptr, 0u, 0u, nullptr, 0u, 0u, 255u, true);
    }
    const float progress = 1.0f - (static_cast<float>(boot_frames_) / 46.0f);
    const float alpha_f = (progress < 0.7f) ? clamp_01(progress / 0.35f) : clamp_01((1.0f - progress) / 0.3f);
    const uint8_t a = static_cast<uint8_t>(alpha_f * 255.0f);

    // Sculpted Obsidian Emblem Card with dual Amber/Cyan rim accents
    constexpr int32_t kEW = 560;
    constexpr int32_t kEH = 210;
    constexpr int32_t kEX = (1920 - kEW) / 2;
    constexpr int32_t kEY = (1080 - kEH) / 2;
    canvas.draw_drop_shadow(kEX, kEY, kEW, kEH, 30, 20, static_cast<uint8_t>((a * 120u) / 255u));
    canvas.fill_rounded_rect(kEX, kEY, kEW, kEH, 30, with_alpha(theme::kObsidianDock, static_cast<uint8_t>((a * 230u) / 255u)));
    canvas.stroke_rounded_rect(kEX, kEY, kEW, kEH, 30, 2, with_alpha(theme::kAccentAmber, static_cast<uint8_t>((a * 180u) / 255u)));
    canvas.fill_pill(kEX + 120, kEY + 24, 150, 4, with_alpha(theme::kAccentAmber, a));
    canvas.fill_pill(kEX + 290, kEY + 24, 150, 4, with_alpha(theme::kAccentCyan, a));

    const char* brand = "P5PSP";
    const char* sub = "OBSIDIAN RDNA2 CONSOLE OS";
    const int32_t bw = font.measure_text(brand, FontSize::Hero);
    const int32_t sw = font.measure_text(sub, FontSize::Body);
    font.draw_text_shadow(canvas, (1920 - bw) / 2, kEY + 66, brand, FontSize::Hero, with_alpha(theme::kTextPrimary, a));
    font.draw_text_shadow(canvas, (1920 - sw) / 2, kEY + 138, sub, FontSize::Body, with_alpha(theme::kAccentGold, a));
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
                                          settings_.show_waves);
    }

    draw_top_bar(canvas, font);

    switch (hub_) {
        case ConsoleHub::Games:       draw_games_hub(canvas, font, sfx); break;
        case ConsoleHub::Saves:       draw_saves_hub(canvas, font); break;
        case ConsoleHub::Multiplayer: draw_multiplayer_hub(canvas, font); break;
        case ConsoleHub::System:      draw_system_hub(canvas, font); break;
        default: break;
    }

    draw_toast(canvas, font);
}

}  // namespace p5psp::ui
