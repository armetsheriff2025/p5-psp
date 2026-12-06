#include "ui/ui_control_center.hpp"

#include <algorithm>
#include <cstdio>

namespace p5psp::ui {

namespace {

const char* cc_render_mode_label(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "HD 2X (960x544)";
        case 2u: return "1X Parallel (480x272)";
        case 3u: return "HD 4X (1080p RDNA2)";
        default: return "HD 1.5X (720x408)";
    }
}

const char* cc_render_mode_short(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "HD 2X";
        case 2u: return "1X PAR";
        case 3u: return "HD 4X";
        default: return "HD 1.5X";
    }
}

const char* cc_shader_label(uint8_t s) noexcept {
    switch (s) {
        case 1u: return "Crisp Sharp Pixel";
        case 2u: return "PSP LCD Subpixel Grid";
        case 3u: return "Retro CRT Scanlines";
        default: return "Clean Bilinear";
    }
}

const char* cc_shader_short(uint8_t s) noexcept {
    switch (s) {
        case 1u: return "CRISP";
        case 2u: return "PSP LCD";
        case 3u: return "CRT";
        default: return "BILINEAR";
    }
}

const char* cc_perf_label(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "Compact FPS Pill";
        case 2u: return "Full Telemetry Graph";
        default: return "Off";
    }
}

const char* cc_rstick_label(uint8_t m) noexcept {
    switch (m) {
        case 1u: return "D-Pad Camera";
        case 2u: return "Face Camera";
        case 3u: return "Swap Sticks";
        default: return "Off";
    }
}

const char* cc_audio_label(uint8_t m) noexcept {
    switch (m) {
        case 0u: return "Standard";
        case 2u: return "Cubic + Wide";
        default: return "Cubic SRC";
    }
}

uint8_t cc_step_rumble(uint8_t cur, int dir) noexcept {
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

uint8_t row_count_for_dock(uint8_t dock) noexcept {
    switch (dock) {
        case 0u: return 2u;  // Resume, Return to Home
        case 1u: return 4u;  // Resolution, Display Shader, Zoom, Perf HUD
        case 2u: return 2u;  // Right Stick, DualSense Rumble
        case 3u: return 1u;  // Audio Filter
        case 4u: return 1u;  // Capture Screenshot
        case 5u: return 1u;  // Export Saves & Configs
        default: return 1u;  // Return to Home
    }
}

}  // namespace

void UiControlCenter::open(const char* game_title,
                           const char* disc_id,
                           const core::GameConfig& cfg,
                           const PerfHudTelemetry& perf) noexcept {
    (void)cfg;
    std::snprintf(title_, sizeof(title_), "%s", game_title ? game_title : "PSP Game");
    std::snprintf(disc_id_, sizeof(disc_id_), "%s", disc_id ? disc_id : "LOCAL");
    std::snprintf(status_msg_, sizeof(status_msg_), "L2 + Options sends PSP SELECT in-game");
    status_accent_ = theme::kAccentCyan;
    perf_ = perf;
    dock_idx_ = 0u;
    card_row_ = 0u;
    focus_card_ = false;
    time_sec_ = 0.0f;
    open_slide_.snap(0.0f);
    open_slide_.target = 1.0f;
    dock_cursor_.snap(0.0f);
    prev_buttons_ = platform::kPadTouchPad;
    wait_touchpad_release_ = true;
    stick_dir_prev_ = 0u;
}

void UiControlCenter::set_status_message(const char* msg, uint32_t accent_color) noexcept {
    std::snprintf(status_msg_, sizeof(status_msg_), "%s", msg ? msg : "");
    status_accent_ = accent_color;
}

ControlCenterStep UiControlCenter::update_60hz(const platform::PadState& pad,
                                               core::GameConfig& cfg,
                                               UiSoundscape* sfx) noexcept {
    ControlCenterStep step{};
    time_sec_ += 1.0f / 60.0f;
    (void)open_slide_.step_60hz(22.0f);
    (void)dock_cursor_.step_60hz(24.0f);

    if (wait_touchpad_release_ && (pad.buttons & platform::kPadTouchPad) == 0u) {
        wait_touchpad_release_ = false;
    }

    uint8_t stick_dir = 0u;
    if (pad.lx < 64u) stick_dir |= 1u;
    if (pad.lx > 192u) stick_dir |= 2u;
    if (pad.ly < 64u) stick_dir |= 4u;
    if (pad.ly > 192u) stick_dir |= 8u;

    uint32_t pressed = pad.buttons & ~prev_buttons_;
    if ((stick_dir & 1u) && !(stick_dir_prev_ & 1u)) pressed |= platform::kPadLeft;
    if ((stick_dir & 2u) && !(stick_dir_prev_ & 2u)) pressed |= platform::kPadRight;
    if ((stick_dir & 4u) && !(stick_dir_prev_ & 4u)) pressed |= platform::kPadUp;
    if ((stick_dir & 8u) && !(stick_dir_prev_ & 8u)) pressed |= platform::kPadDown;
    prev_buttons_ = pad.buttons;
    stick_dir_prev_ = stick_dir;

    const bool p_left  = (pressed & platform::kPadLeft) != 0u;
    const bool p_right = (pressed & platform::kPadRight) != 0u;
    const bool p_up    = (pressed & platform::kPadUp) != 0u;
    const bool p_down  = (pressed & platform::kPadDown) != 0u;
    const bool p_cross = (pressed & platform::kPadCross) != 0u;
    const bool p_circ  = (pressed & platform::kPadCircle) != 0u;
    const bool p_touch = !wait_touchpad_release_ && (pressed & platform::kPadTouchPad) != 0u;
    const bool p_l1    = (pressed & platform::kPadL1) != 0u;
    const bool p_r1    = (pressed & platform::kPadR1) != 0u;

    auto play = [&](UiSound s, float pan = 0.0f) {
        if (sfx) sfx->play(s, pan);
    };

    if (p_touch) {
        step.action = ControlCenterAction::ResumeGame;
        play(UiSound::OverlayClose);
        return step;
    }
    if (p_circ) {
        if (focus_card_) {
            focus_card_ = false;
            play(UiSound::Back);
        } else {
            step.action = ControlCenterAction::ResumeGame;
            play(UiSound::OverlayClose);
        }
        return step;
    }

    // L1/R1 always switch Dock icons cleanly even while inside a Quick Card!
    if (p_l1 || p_r1) {
        dock_idx_ = p_l1 ? static_cast<uint8_t>((dock_idx_ + kDockCount - 1u) % kDockCount)
                         : static_cast<uint8_t>((dock_idx_ + 1u) % kDockCount);
        dock_cursor_.target = static_cast<float>(dock_idx_);
        card_row_ = 0u;
        play(UiSound::Move, (static_cast<float>(dock_idx_) / 6.0f - 0.5f) * 0.5f);
        return step;
    }

    const uint8_t nrows = row_count_for_dock(dock_idx_);

    if (!focus_card_) {
        if (p_left) {
            dock_idx_ = static_cast<uint8_t>((dock_idx_ + kDockCount - 1u) % kDockCount);
            dock_cursor_.target = static_cast<float>(dock_idx_);
            card_row_ = 0u;
            play(UiSound::Move, (static_cast<float>(dock_idx_) / 6.0f - 0.5f) * 0.5f);
        } else if (p_right) {
            dock_idx_ = static_cast<uint8_t>((dock_idx_ + 1u) % kDockCount);
            dock_cursor_.target = static_cast<float>(dock_idx_);
            card_row_ = 0u;
            play(UiSound::Move, (static_cast<float>(dock_idx_) / 6.0f - 0.5f) * 0.5f);
        } else if (p_up) {
            focus_card_ = true;
            card_row_ = (nrows > 0u) ? static_cast<uint8_t>(nrows - 1u) : 0u;
            play(UiSound::Move);
        } else if (p_cross) {
            if (dock_idx_ == 0u) {
                step.action = ControlCenterAction::ResumeGame;
                play(UiSound::Confirm);
            } else if (dock_idx_ == 4u) {
                step.action = ControlCenterAction::CaptureScreenshot;
                play(UiSound::Shutter);
            } else if (dock_idx_ == 5u) {
                step.action = ControlCenterAction::ExportBackup;
                play(UiSound::Confirm);
            } else if (dock_idx_ == 6u) {
                step.action = ControlCenterAction::ReturnToHome;
                play(UiSound::Back);
            } else {
                focus_card_ = true;
                card_row_ = 0u;
                play(UiSound::Confirm);
            }
        }
    } else {
        if (p_up) {
            if (card_row_ > 0u) {
                --card_row_;
                play(UiSound::Move);
            } else {
                play(UiSound::Bump);
            }
        } else if (p_down) {
            if (card_row_ + 1u < nrows) {
                ++card_row_;
                play(UiSound::Move);
            } else {
                focus_card_ = false;
                play(UiSound::Move);
            }
        } else if (p_left || p_right || p_cross) {
            const int dir = p_left ? -1 : 1;
            if (dock_idx_ == 0u) {
                if (p_cross) {
                    step.action = (card_row_ == 0u) ? ControlCenterAction::ResumeGame : ControlCenterAction::ReturnToHome;
                    play(UiSound::Confirm);
                }
            } else if (dock_idx_ == 1u) {
                if (card_row_ == 0u) {
                    cfg.render_mode = static_cast<uint8_t>((cfg.render_mode + dir + 4) % 4);
                    step.render_mode_changed = true;
                    set_status_message(cc_render_mode_label(cfg.render_mode), theme::kAccentCyan);
                } else if (card_row_ == 1u) {
                    cfg.display_shader = static_cast<uint8_t>((cfg.display_shader + dir + 4) % 4);
                    set_status_message(cc_shader_label(cfg.display_shader), theme::kAccentViolet);
                } else if (card_row_ == 2u) {
                    cfg.fullscreen_zoom ^= 1u;
                    set_status_message(cfg.fullscreen_zoom ? "4X Fullscreen (1080p)" : "3X Centered + HUD", theme::kAccentAmber);
                } else {
                    cfg.perf_hud_mode = static_cast<uint8_t>((cfg.perf_hud_mode + dir + 3) % 3);
                    set_status_message(cc_perf_label(cfg.perf_hud_mode), theme::kAccentEmerald);
                }
                step.config_changed = true;
                play(UiSound::Confirm);
            } else if (dock_idx_ == 2u) {
                if (card_row_ == 0u) {
                    cfg.right_stick_mode = static_cast<uint8_t>((cfg.right_stick_mode + dir + 4) % 4);
                    set_status_message(cc_rstick_label(cfg.right_stick_mode), theme::kAccentCyan);
                } else {
                    cfg.rumble_strength = cc_step_rumble(cfg.rumble_strength, dir);
                    step.rumble_test_pulse = static_cast<uint8_t>((cfg.rumble_strength * 140u) / 100u);
                    char rb[48];
                    std::snprintf(rb, sizeof(rb), "DualSense Rumble: %u%%", static_cast<unsigned>(cfg.rumble_strength));
                    set_status_message(rb, theme::kAccentAmber);
                }
                step.config_changed = true;
                play(UiSound::Confirm);
            } else if (dock_idx_ == 3u) {
                cfg.audio_filter = static_cast<uint8_t>((cfg.audio_filter + dir + 3) % 3);
                step.audio_filter_changed = true;
                step.config_changed = true;
                set_status_message(cc_audio_label(cfg.audio_filter), theme::kAccentViolet);
                play(UiSound::Confirm);
            } else if (dock_idx_ == 4u && p_cross) {
                step.action = ControlCenterAction::CaptureScreenshot;
                play(UiSound::Shutter);
            } else if (dock_idx_ == 5u && p_cross) {
                step.action = ControlCenterAction::ExportBackup;
                play(UiSound::Confirm);
            } else if (dock_idx_ == 6u && p_cross) {
                step.action = ControlCenterAction::ReturnToHome;
                play(UiSound::Back);
            }
        }
    }

    if (sfx) sfx->tick_60hz();
    return step;
}

void UiControlCenter::draw_quick_card(UiCanvas& canvas,
                                      const UiFontAtlas& font,
                                      const core::GameConfig& cfg) const noexcept {
    const float slide = clamp_01(open_slide_.value);
    const int32_t y_off = static_cast<int32_t>((1.0f - slide) * 140.0f);

    constexpr int32_t kCW = 880;
    constexpr int32_t kCH = 436;
    constexpr int32_t kCX = (1920 - kCW) / 2;
    const int32_t kCY = 414 + y_off;

    canvas.draw_drop_shadow(kCX, kCY, kCW, kCH, 28, 24, 165u);
    canvas.fill_frosted_glass(kCX, kCY, kCW, kCH, 28, rgba(12, 14, 22, 198), 72u);
    canvas.stroke_rounded_rect(kCX, kCY, kCW, kCH, 28, focus_card_ ? 2 : 1,
                               focus_card_ ? theme::kAccentAmber : rgba(255, 255, 255, 48));

    static constexpr const char* kTitles[kDockCount] = {
        "ACTIVE SESSION",
        "DISPLAY & SHADERS",
        "DUALSENSE & CONTROLS",
        "AUDIO SOUNDSCAPE",
        "SCREENSHOT CAPTURE",
        "SAVES & BACKUP",
        "RETURN TO P5PSP HOME",
    };
    static constexpr UiIcon kIcons[kDockCount] = {
        UiIcon::Play, UiIcon::Sliders, UiIcon::Controller, UiIcon::Volume,
        UiIcon::Camera, UiIcon::Save, UiIcon::Power,
    };

    font.draw_icon(canvas, kCX + 34, kCY + 28, kIcons[dock_idx_], FontSize::Heading, theme::kAccentAmber);
    font.draw_text_shadow(canvas, kCX + 76, kCY + 26, kTitles[dock_idx_], FontSize::Heading, theme::kTextPrimary);
    font.draw_text_ellipsis(canvas, kCX + 34, kCY + 66, kCW - 68, title_, FontSize::Caption, theme::kTextSecondary, false);
    canvas.fill_rect(kCX + 34, kCY + 96, kCW - 68, 1, theme::kGlassBorder);

    auto draw_row = [&](uint8_t idx, const char* label, const char* val, bool accent_cta = false) {
        const int32_t ry = kCY + 114 + static_cast<int32_t>(idx) * 70;
        const bool sel = focus_card_ && (card_row_ == idx);
        const uint32_t fill = sel ? (accent_cta ? theme::kAccentAmber : theme::kGlassFocus) : rgba(16, 18, 28, 180);
        canvas.fill_rounded_rect(kCX + 32, ry, kCW - 64, 58, 14, fill);
        if (sel) {
            canvas.stroke_rounded_rect(kCX + 32, ry, kCW - 64, 58, 14, 2, accent_cta ? theme::kTextPrimary : theme::kAccentAmber);
        } else {
            canvas.stroke_rounded_rect(kCX + 32, ry, kCW - 64, 58, 14, 1, theme::kGlassBorder);
        }
        const uint32_t fg = (sel && accent_cta) ? theme::kBgAbyss : theme::kTextPrimary;
        font.draw_text(canvas, kCX + 52, ry + 18, label, sel ? FontSize::BodyBold : FontSize::Body, fg);
        if (val && val[0] != '\0') {
            char vbuf[72];
            std::snprintf(vbuf, sizeof(vbuf), sel ? "<  %s  >" : "%s", val);
            const int32_t vw = font.measure_text(vbuf, sel ? FontSize::BodyBold : FontSize::Body);
            font.draw_text(canvas, kCX + kCW - 52 - vw, ry + 18, vbuf, sel ? FontSize::BodyBold : FontSize::Body,
                           sel ? theme::kAccentGold : theme::kAccentCyan);
        }
    };

    if (dock_idx_ == 0u) {
        draw_row(0u, "Resume Active Gameplay", "TOUCHPAD / O", true);
        draw_row(1u, "Return to P5PSP Console OS", "Saves Playtime", false);
        char perf_line[128];
        std::snprintf(perf_line, sizeof(perf_line),
                      "Live Telemetry: %.1f FPS  |  EMU %.1f ms  |  %s  |  %s",
                      perf_.fps,
                      static_cast<float>(perf_.emu_us) * 0.001f,
                      cc_render_mode_short(cfg.render_mode),
                      cc_shader_short(cfg.display_shader));
        font.draw_text(canvas, kCX + 38, kCY + 278, perf_line, FontSize::Body, theme::kAccentCyan);
        font.draw_text(canvas, kCX + 38, kCY + 318, "Press UP to focus card rows, or LEFT/RIGHT along the Control Center dock.", FontSize::Caption, theme::kTextMuted);
    } else if (dock_idx_ == 1u) {
        draw_row(0u, "Internal Resolution", cc_render_mode_label(cfg.render_mode));
        draw_row(1u, "Presentation Shader (RDNA2)", cc_shader_label(cfg.display_shader));
        draw_row(2u, "Display Zoom", cfg.fullscreen_zoom ? "4X Fullscreen (1080p)" : "3X Centered + HUD");
        draw_row(3u, "In-Game Performance HUD", cc_perf_label(cfg.perf_hud_mode));
    } else if (dock_idx_ == 2u) {
        draw_row(0u, "Right Stick Camera", cc_rstick_label(cfg.right_stick_mode));
        char rbuf[24];
        std::snprintf(rbuf, sizeof(rbuf), "%u%%", static_cast<unsigned>(cfg.rumble_strength));
        draw_row(1u, "DualSense SFX Rumble", rbuf);
        // Clean DualSense -> PSP binding reference card
        canvas.fill_rounded_rect(kCX + 32, kCY + 266, kCW - 64, 108, 14, rgba(10, 12, 19, 186));
        canvas.stroke_rounded_rect(kCX + 32, kCY + 266, kCW - 64, 108, 14, 1, theme::kGlassBorder);
        font.draw_text(canvas, kCX + 52, kCY + 282, "DUALSENSE SHORTCUTS", FontSize::Caption, theme::kAccentGold);
        font.draw_text(canvas, kCX + 52, kCY + 308, "L2 + OPTIONS = PSP SELECT     |     L3 = Cycle Resolution     |     R3 = Toggle 4X/3X", FontSize::Caption, theme::kTextSecondary);
        font.draw_text(canvas, kCX + 52, kCY + 336, "TOUCHPAD = Control Center      |     L1 + R1 + OPTIONS = Emergency Return Home", FontSize::Caption, theme::kTextSecondary);
    } else if (dock_idx_ == 3u) {
        draw_row(0u, "Audio Resampler & Spatializer", cc_audio_label(cfg.audio_filter));
        font.draw_text(canvas, kCX + 38, kCY + 206, "48 kHz S16 Stereo Hardware Ring with Catmull-Rom Cubic Interpolation & Soft Limiter.", FontSize::Caption, theme::kTextSecondary);
    } else if (dock_idx_ == 4u) {
        draw_row(0u, "Capture Crisp PNG Screenshot Now", "Press X", true);
        font.draw_text(canvas, kCX + 38, kCY + 206, "Saves directly to /download0/screenshots/ and appears in Saves & Media Gallery!", FontSize::Body, theme::kTextSecondary);
    } else if (dock_idx_ == 5u) {
        draw_row(0u, "Export All Saves & Per-Game Configs", "USB / Memstick", true);
        font.draw_text(canvas, kCX + 38, kCY + 206, "Copies /download0/memstick/PSP/SAVEDATA + /config to USB (or internal backup).", FontSize::Body, theme::kTextSecondary);
    } else {
        draw_row(0u, "Exit Game & Return to P5PSP Home", "Press X to Confirm", true);
        font.draw_text(canvas, kCX + 38, kCY + 206, "Session playtime and all per-game settings are committed atomically before exit.", FontSize::Body, theme::kTextSecondary);
    }

    // Card Footer Status Bar
    canvas.fill_rect(kCX + 34, kCY + kCH - 46, kCW - 68, 1, theme::kGlassBorder);
    font.draw_text_ellipsis(canvas, kCX + 38, kCY + kCH - 34, kCW - 76, status_msg_, FontSize::Caption, status_accent_, false);
}

void UiControlCenter::draw_dock_bar(UiCanvas& canvas, const UiFontAtlas& font) const noexcept {
    const float slide = clamp_01(open_slide_.value);
    const int32_t y_off = static_cast<int32_t>((1.0f - slide) * 180.0f);

    constexpr int32_t kDW = 820;
    constexpr int32_t kDH = 104;
    constexpr int32_t kDX = (1920 - kDW) / 2;
    const int32_t kDY = 886 + y_off;

    canvas.draw_drop_shadow(kDX, kDY, kDW, kDH, 32, 22, 165u);
    canvas.fill_frosted_glass(kDX, kDY, kDW, kDH, 32, rgba(10, 12, 20, 200), 76u);
    canvas.stroke_rounded_rect(kDX, kDY, kDW, kDH, 32, !focus_card_ ? 2 : 1,
                               !focus_card_ ? with_alpha(theme::kAccentAmber, 175u) : theme::kGlassBorder);

    static constexpr UiIcon kIcons[kDockCount] = {
        UiIcon::Play, UiIcon::Sliders, UiIcon::Controller, UiIcon::Volume,
        UiIcon::Camera, UiIcon::Save, UiIcon::Power,
    };
    static constexpr const char* kShortLabels[kDockCount] = {
        "Resume", "Display", "Controls", "Audio", "Capture", "Backup", "Home",
    };

    constexpr int32_t kStride = 108;
    const int32_t start_x = kDX + (kDW - (kStride * (kDockCount - 1) + 64)) / 2;
    const float sweep = (time_sec_ * 0.4f) - static_cast<float>(static_cast<int>(time_sec_ * 0.4f));

    for (uint8_t i = 0u; i < kDockCount; ++i) {
        const bool sel = (i == dock_idx_);
        const int32_t ix = start_x + static_cast<int32_t>(i) * kStride;
        const int32_t iy = kDY + (sel ? 10 : 14);
        const int32_t sz = sel ? 64 : 58;
        const int32_t rad = sz / 2;

        if (sel) {
            canvas.draw_focus_glow(ix, iy, sz, sz, rad, theme::kAccentAmber, focus_card_ ? 0.45f : 0.95f);
            canvas.fill_rounded_rect(ix, iy, sz, sz, rad, theme::kAccentAmber);
            canvas.draw_specular_sweep(ix, iy, sz, sz, rad, sweep, 84u);
            if (!focus_card_) {
                canvas.stroke_rounded_rect(ix - 2, iy - 2, sz + 4, sz + 4, rad + 2, 2, theme::kTextPrimary);
            }
        } else {
            canvas.fill_rounded_rect(ix + 3, iy, sz, sz, rad, rgba(22, 25, 38, 210));
            canvas.stroke_rounded_rect(ix + 3, iy, sz, sz, rad, 1, theme::kGlassBorder);
        }

        const int32_t iw = font.icon_width(kIcons[i], FontSize::Heading);
        const int32_t icon_x = (sel ? ix : (ix + 3)) + (sz - iw) / 2;
        const int32_t icon_y = iy + (sz - font.line_height(FontSize::Heading)) / 2;
        font.draw_icon(canvas, icon_x, icon_y, kIcons[i], FontSize::Heading, sel ? theme::kBgAbyss : theme::kTextPrimary);

        const int32_t lw = font.measure_text(kShortLabels[i], FontSize::Caption);
        font.draw_text(canvas, (sel ? ix : (ix + 3)) + (sz - lw) / 2, kDY + 78, kShortLabels[i], FontSize::Caption,
                       sel ? theme::kAccentGold : theme::kTextMuted);
    }

    // Minimal Controller Legend underneath the Dock
    int32_t bx = 576;
    bx += font.draw_face_badge(canvas, bx, 1018, UiIcon::Cross, focus_card_ ? "Adjust" : "Select");
    bx += font.draw_face_badge(canvas, bx, 1018, UiIcon::Circle, focus_card_ ? "Back to Dock" : "Resume Game");
    bx += font.draw_keycap_badge(canvas, bx, 1018, "L1/R1", "Switch Tab");
    (void)font.draw_keycap_badge(canvas, bx, 1018, "TOUCH", "Close");
}

void UiControlCenter::render(UiCanvas& canvas,
                             const UiFontAtlas& font,
                             const core::GameConfig& cfg) const noexcept {
    // Rich frosted-glass backdrop over the live blurred gameplay frame
    canvas.fill_frosted_glass(0, 0, 1920, 1080, 0, rgba(7, 8, 14, 152), 0u);

    // Subtle top floating pill showing P5PSP Control Center identity
    canvas.fill_frosted_glass(72, 34, 340, 44, 22, rgba(12, 14, 22, 194), 56u);
    canvas.stroke_rounded_rect(72, 34, 340, 44, 22, 1, with_alpha(theme::kAccentAmber, 130u));
    canvas.fill_circle(96.0f, 56.0f, 5.0f, theme::kAccentAmber);
    font.draw_text(canvas, 114, 46, "P5PSP CONTROL CENTER", FontSize::BodyBold, theme::kTextPrimary);

    draw_quick_card(canvas, font, cfg);
    draw_dock_bar(canvas, font);
}

void UiControlCenter::draw_perf_hud(UiCanvas& canvas,
                                    const UiFontAtlas& font,
                                    uint8_t perf_hud_mode,
                                    const PerfHudTelemetry& perf) noexcept {
    if (perf_hud_mode == 0u) return;

    if (perf_hud_mode == 1u) {
        // Compact SteamOS-style FPS pill (top-left)
        char line[96];
        std::snprintf(line, sizeof(line), "%.0f FPS  |  %.1f ms  |  %s",
                      perf.fps, perf.frame_ms, cc_render_mode_short(perf.render_mode));
        const int32_t w = font.measure_text(line, FontSize::Caption) + 46;
        canvas.fill_rounded_rect(26, 22, w, 34, 17, rgba(8, 10, 16, 212));
        canvas.stroke_rounded_rect(26, 22, w, 34, 17, 1, with_alpha(theme::kAccentCyan, 130u));
        const uint32_t dot_col = (perf.fps >= 55.0f) ? theme::kAccentEmerald
                               : (perf.fps >= 30.0f) ? theme::kAccentAmber
                                                     : theme::kAccentRose;
        canvas.fill_circle(44.0f, 39.0f, 4.5f, dot_col);
        font.draw_text(canvas, 56, 31, line, FontSize::Caption, theme::kTextPrimary);
        return;
    }

    // Full SteamOS / MangoHud-style Telemetry Card with Rolling Frame-Time Sparkline!
    constexpr int32_t kX = 26;
    constexpr int32_t kY = 22;
    constexpr int32_t kW = 336;
    constexpr int32_t kH = 148;
    canvas.fill_rounded_rect(kX, kY, kW, kH, 16, rgba(8, 10, 16, 218));
    canvas.stroke_rounded_rect(kX, kY, kW, kH, 16, 1, with_alpha(theme::kAccentCyan, 140u));

    const uint32_t fps_col = (perf.fps >= 55.0f) ? theme::kAccentEmerald
                           : (perf.fps >= 30.0f) ? theme::kAccentAmber
                                                 : theme::kAccentRose;
    char hdr[64];
    std::snprintf(hdr, sizeof(hdr), "%.1f FPS", perf.fps);
    font.draw_text(canvas, kX + 16, kY + 12, hdr, FontSize::BodyBold, fps_col);

    char mode_lbl[48];
    std::snprintf(mode_lbl, sizeof(mode_lbl), "%s  %s", cc_render_mode_short(perf.render_mode), cc_shader_short(perf.display_shader));
    const int32_t mw = font.measure_text(mode_lbl, FontSize::Caption);
    font.draw_text(canvas, kX + kW - 16 - mw, kY + 16, mode_lbl, FontSize::Caption, theme::kAccentCyan);

    char sub[96];
    std::snprintf(sub, sizeof(sub), "EMU %.1fms  |  BLIT %.1fms  |  JIT %u",
                  static_cast<float>(perf.emu_us) * 0.001f,
                  static_cast<float>(perf.blit_us) * 0.001f,
                  static_cast<unsigned>(perf.jit_blocks));
    font.draw_text(canvas, kX + 16, kY + 42, sub, FontSize::Caption, theme::kTextSecondary);

    // Frame-time sparkline box (target 16.67ms hairline + live curve up to 33.3ms)
    canvas.fill_rounded_rect(kX + 14, kY + 68, kW - 28, 66, 10, rgba(14, 17, 26, 210));
    canvas.fill_rect(kX + 16, kY + 101, kW - 32, 1, with_alpha(theme::kAccentEmerald, 80u));
    if (perf.frame_ms_history && perf.history_count >= 2u) {
        canvas.draw_sparkline(kX + 16, kY + 70, kW - 32, 62, perf.frame_ms_history, perf.history_count,
                              33.33f, theme::kAccentAmber, with_alpha(theme::kAccentAmber, 38u));
    }
}

}  // namespace p5psp::ui
