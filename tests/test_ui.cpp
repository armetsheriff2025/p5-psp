#include "test_harness.hpp"
#include "core/cheats/cwcheat.hpp"
#include "core/config/game_config.hpp"
#include "core/state/save_state.hpp"
#include "core/loader/png_decoder.hpp"
#include "core/loader/png_encoder.hpp"
#include "platform/ps5/ps5_rdna2_gpu.hpp"
#include "platform/ps5/ps5_rdna2_shaders.hpp"
#include "ui/ui_anim.hpp"
#include "ui/ui_canvas.hpp"
#include "ui/ui_control_center.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_sfx.hpp"
#include "ui/ui_shell.hpp"

#include <cstdio>
#include <memory>
#include <vector>

using namespace p5psp::ui;

P5_TEST(ui_spring_and_easing_curves) {
    P5_EXPECT_TRUE(ease_out_cubic(0.0f) == 0.0f);
    P5_EXPECT_TRUE(ease_out_cubic(1.0f) == 1.0f);
    P5_EXPECT_TRUE(ease_out_cubic(0.5f) > 0.85f);

    SpringValue sp{};
    sp.snap(0.0f);
    sp.target = 100.0f;
    bool moving = true;
    int steps = 0;
    while (moving && steps < 120) {
        moving = sp.step_60hz(22.0f);
        ++steps;
    }
    P5_EXPECT_TRUE(steps < 90);
    P5_EXPECT_TRUE(p5psp::core::fmath::fabs_f(sp.value - 100.0f) < 0.01f);
}

P5_TEST(ui_canvas_primitives_scissor_and_ps5_tile_parity) {
    // 1. Linear surface: scissor, AA rounded rect, stroke, circle, rounded image blit.
    constexpr uint32_t kW = 128u;
    constexpr uint32_t kH = 96u;
    std::vector<uint32_t> fb(kW * kH, theme::kBgAbyss);
    UiCanvas c;
    c.attach(fb.data(), kW, kH, SurfaceLayout::LinearRgba8);

    c.set_scissor(10, 10, 60, 50);
    c.fill_rect(0, 0, 128, 96, theme::kAccentPsBlue);
    P5_EXPECT_EQ(c.get_pixel(5, 5), theme::kBgAbyss);
    P5_EXPECT_EQ(c.get_pixel(10, 10), theme::kAccentPsBlue);
    P5_EXPECT_EQ(c.get_pixel(69, 59), theme::kAccentPsBlue);
    P5_EXPECT_EQ(c.get_pixel(70, 59), theme::kBgAbyss);

    c.reset_scissor();
    c.fill_rect(0, 0, kW, kH, theme::kBgAbyss);
    c.fill_rounded_rect(20, 20, 80, 50, 16, theme::kAccentEmerald);
    // Corner pixel (20,20) should be outside rounded corner -> still abyss; center (60,45) -> emerald.
    P5_EXPECT_EQ(c.get_pixel(20, 20), theme::kBgAbyss);
    P5_EXPECT_EQ(c.get_pixel(60, 45), theme::kAccentEmerald);

    // 2. Verify PS5 RDNA2-tiled layout matches Linear layout pixel-for-pixel on a 1920x1080 surface.
    std::vector<uint32_t> lin(1920u * 1080u, 0u);
    std::vector<uint32_t> tiled(0x870000u / sizeof(uint32_t), 0u);
    UiCanvas clin;
    UiCanvas ctiled;
    clin.attach(lin.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);
    ctiled.attach(tiled.data(), 1920u, 1080u, SurfaceLayout::Ps5TiledRgba8);

    clin.draw_xmb_backdrop_parallel(1.5f, nullptr, 0u, 0u, nullptr, 0u, 0u, 255u, true);
    ctiled.draw_xmb_backdrop_parallel(1.5f, nullptr, 0u, 0u, nullptr, 0u, 0u, 255u, true);
    clin.fill_rounded_rect(120, 200, 300, 160, 18, theme::kGlassElevated);
    ctiled.fill_rounded_rect(120, 200, 300, 160, 18, theme::kGlassElevated);

    P5_EXPECT_EQ(clin.get_pixel(0, 0), ctiled.get_pixel(0, 0));
    P5_EXPECT_EQ(clin.get_pixel(960, 540), ctiled.get_pixel(960, 540));
    P5_EXPECT_EQ(clin.get_pixel(125, 205), ctiled.get_pixel(125, 205));
    P5_EXPECT_EQ(clin.get_pixel(260, 280), ctiled.get_pixel(260, 280));
    P5_EXPECT_EQ(clin.get_pixel(1919, 1079), ctiled.get_pixel(1919, 1079));
}

P5_TEST(ui_font_atlas_bake_proportional_metrics_and_icons) {
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    P5_EXPECT_TRUE(font->is_ready());

    // Proportional typography: narrow letters strictly narrower than wide letters.
    const int32_t w_i = font->measure_text("IIII", FontSize::Heading);
    const int32_t w_w = font->measure_text("WWWW", FontSize::Heading);
    P5_EXPECT_TRUE(w_i > 0 && w_w > w_i * 2);

    // Sizes strictly increase from Caption -> Body -> Heading -> Hero.
    P5_EXPECT_TRUE(font->line_height(FontSize::Caption) < font->line_height(FontSize::Body));
    P5_EXPECT_TRUE(font->line_height(FontSize::Body) < font->line_height(FontSize::Heading));
    P5_EXPECT_TRUE(font->line_height(FontSize::Heading) < font->line_height(FontSize::Hero));

    // Render text and all 12 Console Icons onto a canvas and verify anti-aliased pixels are drawn.
    std::vector<uint32_t> fb(480u * 120u, rgba(0, 0, 0, 255));
    UiCanvas c;
    c.attach(fb.data(), 480u, 120u, SurfaceLayout::LinearRgba8);
    font->draw_text_shadow(c, 16, 12, "P5PSP Console OS", FontSize::Hero, theme::kTextPrimary);
    int32_t ix = 16;
    for (uint8_t k = 0u; k < static_cast<uint8_t>(UiIcon::Count); ++k) {
        const auto icon = static_cast<UiIcon>(k);
        font->draw_icon(c, ix, 72, icon, FontSize::Heading, theme::kAccentPsBlue);
        ix += font->icon_width(icon, FontSize::Heading) + 6;
    }

    uint32_t lit_pixels = 0u;
    uint32_t aa_pixels = 0u;
    for (uint32_t px : fb) {
        const uint32_t r = px & 0xFFu;
        const uint32_t b = (px >> 16) & 0xFFu;
        if (r > 0u || b > 0u) ++lit_pixels;
        if ((r > 10u && r < 235u) || (b > 10u && b < 235u)) ++aa_pixels;
    }
    P5_EXPECT_TRUE(lit_pixels > 500u);
    P5_EXPECT_TRUE(aa_pixels > 150u);  // Confirms smooth anti-aliased edge gradients!
}

P5_TEST(ui_soundscape_procedural_sfx_and_panning) {
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();
    sfx->set_haptics_enabled(false);

    // Confirm chime generates non-zero stereo audio and decays cleanly to silence.
    sfx->play(UiSound::Confirm);
    std::vector<int16_t> pcm(UiSoundscape::kFrameGrain * 2u, 0);
    sfx->render_mix_block(pcm.data(), UiSoundscape::kFrameGrain);
    int32_t peak = 0;
    for (int16_t s : pcm) {
        const int32_t a = s < 0 ? -int32_t(s) : int32_t(s);
        if (a > peak) peak = a;
    }
    P5_EXPECT_TRUE(peak > 1500);

    // After ~300 ms (18 blocks), confirm chime decays to silence.
    for (int b = 0; b < 20; ++b) {
        sfx->render_mix_block(pcm.data(), UiSoundscape::kFrameGrain);
    }
    int32_t tail_peak = 0;
    for (int16_t s : pcm) {
        const int32_t a = s < 0 ? -int32_t(s) : int32_t(s);
        if (a > tail_peak) tail_peak = a;
    }
    P5_EXPECT_EQ(tail_peak, 0);

    // TabLeft pans left louder than right; TabRight pans right louder than left.
    sfx->reset();
    sfx->play(UiSound::TabLeft);
    sfx->render_mix_block(pcm.data(), UiSoundscape::kFrameGrain);
    int64_t sum_l = 0, sum_r = 0;
    for (uint32_t i = 0u; i < UiSoundscape::kFrameGrain; ++i) {
        sum_l += std::abs(int32_t(pcm[i * 2u + 0u]));
        sum_r += std::abs(int32_t(pcm[i * 2u + 1u]));
    }
    P5_EXPECT_TRUE(sum_l > sum_r);

    sfx->reset();
    sfx->play(UiSound::TabRight);
    sfx->render_mix_block(pcm.data(), UiSoundscape::kFrameGrain);
    sum_l = 0; sum_r = 0;
    for (uint32_t i = 0u; i < UiSoundscape::kFrameGrain; ++i) {
        sum_l += std::abs(int32_t(pcm[i * 2u + 0u]));
        sum_r += std::abs(int32_t(pcm[i * 2u + 1u]));
    }
    P5_EXPECT_TRUE(sum_r > sum_l);
}

P5_TEST(ui_shell_hub_navigation_hover_and_all_hub_renders) {
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();
    sfx->set_haptics_enabled(false);
    auto shell = std::make_unique<UiShell>();
    shell->init(ShellSettings{}, false);

    ShellGameItem items[3]{};
    std::snprintf(items[0].title, sizeof(items[0].title), "Naruto Shippuden: Impact");
    std::snprintf(items[0].disc_id, sizeof(items[0].disc_id), "ULUS10582");
    items[0].has_save = true;
    std::snprintf(items[1].title, sizeof(items[1].title), "P5BREW Demo");
    std::snprintf(items[1].disc_id, sizeof(items[1].disc_id), "P5BREW");
    std::snprintf(items[2].title, sizeof(items[2].title), "Built-in ELF Demo");
    items[2].is_builtin = true;
    shell->set_games(items, 3u);

    p5psp::platform::PadState idle{};
    idle.connected = true;

    // 1. Move right in carousel -> selects game 1 and triggers PIC1 refresh.
    p5psp::platform::PadState right = idle;
    right.buttons = p5psp::platform::kPadRight;
    auto st = shell->update_60hz(right, sfx.get());
    P5_EXPECT_EQ(shell->selected_game(), 1u);
    P5_EXPECT_TRUE(st.need_pic1_refresh);

    // 2. Hover for 24 frames -> triggers SND0.AT3 hover music request once.
    bool got_snd0 = false;
    for (int f = 0; f < 30; ++f) {
        auto h = shell->update_60hz(idle, sfx.get());
        if (h.need_snd0_load) {
            got_snd0 = true;
            P5_EXPECT_EQ(h.game_index, 1u);
        }
    }
    P5_EXPECT_TRUE(got_snd0);

    // 3. Cycle all 5 Console Hubs via R1 (My games, Media, Library, Network, Settings) and render each cleanly.
    std::vector<uint32_t> fb(1920u * 1080u, 0u);
    UiCanvas canvas;
    canvas.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);

    p5psp::platform::PadState r1 = idle;
    r1.buttons = p5psp::platform::kPadR1;
    for (int h = 0; h < static_cast<int>(ConsoleHub::Count); ++h) {
        P5_EXPECT_EQ(static_cast<int>(shell->active_hub()), h);
        shell->render(canvas, *font, sfx.get());
        P5_EXPECT_TRUE(canvas.get_pixel(960, 540) != 0u);
        (void)shell->update_60hz(r1, sfx.get());
        (void)shell->update_60hz(idle, sfx.get());
    }
    P5_EXPECT_TRUE(shell->active_hub() == ConsoleHub::Games);

    // 4. Press Cross on Games Hub -> LaunchGame for selected game 1.
    p5psp::platform::PadState cross = idle;
    cross.buttons = p5psp::platform::kPadCross;
    auto launch = shell->update_60hz(cross, sfx.get());
    P5_EXPECT_TRUE(launch.action == ShellActionKind::LaunchGame);
    P5_EXPECT_EQ(launch.game_index, 1u);
}

P5_TEST(rdna2_shaders_and_shell_prerendered_backdrop) {
    using namespace p5psp::platform::rdna2_shaders;

    // 1. Validate all 6 compiled gfx1013 Wave32 compute kernel binaries.
    P5_EXPECT_TRUE(kKernel_xmb_backdrop_1080p.isa_dword_count > 64u);
    P5_EXPECT_EQ(kKernel_xmb_backdrop_1080p.group_x, 8u);
    P5_EXPECT_EQ(kKernel_xmb_backdrop_1080p.group_y, 8u);
    P5_EXPECT_EQ(kKernel_xmb_backdrop_1080p.kernarg_size, 80u);
    P5_EXPECT_TRUE(kKernel_xmb_backdrop_1080p.pgm_rsrc1 != 0u);
    P5_EXPECT_TRUE(kKernel_xmb_backdrop_1080p.pgm_rsrc2 != 0u);

    P5_EXPECT_TRUE(kKernel_ui_blur_downsample_h.isa_dword_count > 32u);
    P5_EXPECT_EQ(kKernel_ui_blur_downsample_h.group_x, 8u);
    P5_EXPECT_EQ(kKernel_ui_blur_downsample_h.group_y, 8u);
    P5_EXPECT_EQ(kKernel_ui_blur_downsample_h.kernarg_size, 28u);

    P5_EXPECT_TRUE(kKernel_ui_blur_v.isa_dword_count > 32u);
    P5_EXPECT_EQ(kKernel_ui_blur_v.group_x, 8u);
    P5_EXPECT_EQ(kKernel_ui_blur_v.group_y, 8u);
    P5_EXPECT_EQ(kKernel_ui_blur_v.kernarg_size, 24u);

    P5_EXPECT_TRUE(kKernel_blit_linear_to_ps5_tiled.isa_dword_count > 16u);
    P5_EXPECT_EQ(kKernel_blit_linear_to_ps5_tiled.group_x, 8u);
    P5_EXPECT_EQ(kKernel_blit_linear_to_ps5_tiled.group_y, 8u);
    P5_EXPECT_EQ(kKernel_blit_linear_to_ps5_tiled.kernarg_size, 32u);

    P5_EXPECT_TRUE(kKernel_psp_present_upscale_tiled.isa_dword_count > 64u);
    P5_EXPECT_EQ(kKernel_psp_present_upscale_tiled.group_x, 8u);
    P5_EXPECT_EQ(kKernel_psp_present_upscale_tiled.group_y, 8u);
    P5_EXPECT_EQ(kKernel_psp_present_upscale_tiled.kernarg_size, 56u);

    P5_EXPECT_TRUE(kKernel_ge_bin_coarse_tiles.isa_dword_count > 64u);
    P5_EXPECT_EQ(kKernel_ge_bin_coarse_tiles.group_x, 64u);
    P5_EXPECT_EQ(kKernel_ge_bin_coarse_tiles.group_y, 1u);
    P5_EXPECT_EQ(kKernel_ge_bin_coarse_tiles.kernarg_size, 40u);

    P5_EXPECT_TRUE(kKernel_ge_rasterize_hd_tiles.isa_dword_count > 512u);
    P5_EXPECT_EQ(kKernel_ge_rasterize_hd_tiles.group_x, 8u);
    P5_EXPECT_EQ(kKernel_ge_rasterize_hd_tiles.group_y, 8u);
    P5_EXPECT_EQ(kKernel_ge_rasterize_hd_tiles.kernarg_size, 80u);
    P5_EXPECT_TRUE((kKernel_ge_rasterize_hd_tiles.pgm_rsrc2 & (0x1FFu << 15)) != 0u);  // LDS_SIZE baked!

    // 2. Host no-op runtime safety check (Ps5Rdna2Gpu must return false cleanly on host).
    p5psp::platform::Ps5Rdna2Gpu gpu;
    P5_EXPECT_TRUE(!gpu.ready());
    P5_EXPECT_TRUE(!gpu.init());
    P5_EXPECT_TRUE(!gpu.ready());

    // 3. Verify UiShell::render(..., backdrop_prerendered = true) preserves a pre-rendered
    //    GPU backdrop pixel in open background space while still drawing UI elements.
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    auto shell = std::make_unique<UiShell>();
    shell->init(ShellSettings{}, false);

    constexpr uint32_t kSentinel = 0xFF332211u;
    std::vector<uint32_t> fb(1920u * 1080u, kSentinel);
    UiCanvas canvas;
    canvas.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);

    shell->render(canvas, *font, nullptr, /*backdrop_prerendered=*/true);
    // Open lower-right backdrop margin should retain the GPU-prerendered sentinel pixel.
    P5_EXPECT_EQ(canvas.get_pixel(1860, 140), kSentinel);
    // Top bar / UI chrome should have been drawn on top.
    bool drew_ui = false;
    for (uint32_t y = 20u; y < 80u && !drew_ui; ++y) {
        for (uint32_t x = 40u; x < 300u; ++x) {
            if (canvas.get_pixel(x, y) != kSentinel) {
                drew_ui = true;
                break;
            }
        }
    }
    P5_EXPECT_TRUE(drew_ui);
}

P5_TEST(ui_frosted_glass_adaptive_accent_game_hub_and_grid_view) {
    // 1. Dominant key-art accent extraction produces vibrant warm/cool tones.
    std::vector<uint32_t> art(64u * 32u, rgba(220, 60, 40));
    const uint32_t acc = extract_art_accent(art.data(), 64u, 32u);
    P5_EXPECT_TRUE((acc & 0xFFu) > 200u);
    P5_EXPECT_TRUE(((acc >> 16) & 0xFFu) < 120u);

    // 2. Frosted glass blur + specular sweep + focus glow draw cleanly.
    std::vector<uint32_t> fb(1920u * 1080u, rgba(20, 40, 80));
    std::vector<uint32_t> blur_tmp(960u * 540u, 0u);
    std::vector<uint32_t> blur_fb(960u * 540u, 0u);
    UiCanvas c;
    c.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);
    c.fill_rect(200, 200, 400, 200, rgba(255, 180, 40));
    c.compute_frosted_blur_cpu(blur_fb.data(), blur_tmp.data());
    c.attach_blur_backdrop(blur_fb.data(), 960u, 540u);
    c.draw_focus_glow(220, 220, 240, 120, 18, theme::kAccentAmber, 1.0f);
    c.fill_frosted_glass(220, 220, 240, 120, 18, rgba(12, 14, 22, 185));
    c.draw_specular_sweep(220, 220, 240, 120, 18, 0.45f, 80u);
    P5_EXPECT_TRUE(c.get_pixel(300, 270) != rgba(255, 180, 40));

    // 3. Home: D-Pad Down must NOT pop open Game Hub; Options -> Game Details opens Hub; R3 toggles Grid View.
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();
    auto shell = std::make_unique<UiShell>();
    shell->init(ShellSettings{}, false);

    ShellGameItem items[2]{};
    std::snprintf(items[0].title, sizeof(items[0].title), "Naruto Shippuden");
    std::snprintf(items[0].disc_id, sizeof(items[0].disc_id), "ULUS10582");
    std::snprintf(items[0].region_tag, sizeof(items[0].region_tag), "USA");
    items[0].playtime_seconds = 7420u;
    std::snprintf(items[1].title, sizeof(items[1].title), "God of War");
    std::snprintf(items[1].disc_id, sizeof(items[1].disc_id), "UCUS98737");
    shell->set_games(items, 2u);

    p5psp::platform::PadState idle{};
    idle.connected = true;
    p5psp::platform::PadState down = idle;
    down.buttons = p5psp::platform::kPadDown;
    (void)shell->update_60hz(down, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(!shell->in_game_hub());

    // Open Per-Game Hub via Options -> row 4 ("Game Details & Saves") -> Cross
    p5psp::platform::PadState opt = idle; opt.buttons = p5psp::platform::kPadOptions;
    p5psp::platform::PadState cross = idle; cross.buttons = p5psp::platform::kPadCross;
    (void)shell->update_60hz(opt, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    for (int i = 0; i < 4; ++i) {
        (void)shell->update_60hz(down, sfx.get());
        (void)shell->update_60hz(idle, sfx.get());
    }
    (void)shell->update_60hz(cross, sfx.get());
    P5_EXPECT_TRUE(shell->in_game_hub());
    for (int f = 0; f < 30; ++f) (void)shell->update_60hz(idle, sfx.get());
    shell->render(c, *font, sfx.get(), false);

    p5psp::platform::PadState circ = idle;
    circ.buttons = p5psp::platform::kPadCircle;
    (void)shell->update_60hz(circ, sfx.get());
    P5_EXPECT_TRUE(!shell->in_game_hub());

    p5psp::platform::PadState r3 = idle;
    r3.buttons = p5psp::platform::kPadR3;
    (void)shell->update_60hz(r3, sfx.get());
    P5_EXPECT_TRUE(shell->in_grid_view());
    for (int f = 0; f < 30; ++f) (void)shell->update_60hz(idle, sfx.get());
    shell->render(c, *font, sfx.get(), false);
}

P5_TEST(ui_control_center_perf_hud_and_png_encoder_roundtrip) {
    // 1. Clean-room PNG encoder -> decoder lossless RGB24 round-trip!
    constexpr uint32_t kW = 64u;
    constexpr uint32_t kH = 36u;
    std::vector<uint32_t> src(kW * kH);
    for (uint32_t y = 0u; y < kH; ++y) {
        for (uint32_t x = 0u; x < kW; ++x) {
            src[y * kW + x] = rgba(static_cast<uint8_t>(x * 4u),
                                   static_cast<uint8_t>(y * 7u),
                                   static_cast<uint8_t>((x + y) * 2u),
                                   255u);
        }
    }
    std::vector<uint8_t> png_bytes(p5psp::core::max_encoded_png_bytes(kW, kH));
    const size_t png_len = p5psp::core::encode_png_rgb24(src.data(), kW, kH, kW, png_bytes.data(), png_bytes.size());
    P5_EXPECT_TRUE(png_len > 100u);

    std::vector<uint32_t> decoded(kW * kH, 0u);
    std::vector<uint8_t> scratch(128u * 1024u, 0u);
    p5psp::core::PngInfo info{};
    P5_EXPECT_TRUE(p5psp::core::decode_png_rgba(png_bytes.data(), png_len, decoded.data(), decoded.size(),
                                                scratch.data(), scratch.size(), info));
    P5_EXPECT_EQ(info.width, kW);
    P5_EXPECT_EQ(info.height, kH);
    P5_EXPECT_EQ(decoded[0], src[0]);
    P5_EXPECT_EQ(decoded[17u * kW + 33u], src[17u * kW + 33u]);

    // 2. PS5 Control Center navigation, live display shader cycling & Perf HUD rendering.
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();

    p5psp::core::GameConfig cfg{};
    cfg.render_mode = 3u;
    cfg.display_shader = 0u;
    cfg.perf_hud_mode = 2u;

    float hist[32]{};
    for (int i = 0; i < 32; ++i) hist[i] = 16.5f + static_cast<float>(i % 4) * 0.4f;
    PerfHudTelemetry perf{};
    perf.fps = 59.8f;
    perf.frame_ms = 16.7f;
    perf.emu_us = 6200u;
    perf.blit_us = 420u;
    perf.jit_blocks = 1240u;
    perf.render_mode = 3u;
    perf.display_shader = 2u;
    perf.frame_ms_history = hist;
    perf.history_count = 32u;

    UiControlCenter cc{};
    cc.open("Naruto Shippuden: Ultimate Ninja Impact", "ULUS10582", cfg, perf);

    p5psp::platform::PadState idle{};
    idle.connected = true;
    // Release touchpad, move right to Display tab (1), enter card (Cross) -> row 0 is Display Shader, press Right -> Crisp(1)!
    (void)cc.update_60hz(idle, cfg, sfx.get());
    p5psp::platform::PadState right = idle; right.buttons = p5psp::platform::kPadRight;
    (void)cc.update_60hz(right, cfg, sfx.get());
    P5_EXPECT_EQ(cc.selected_dock(), 1u);
    (void)cc.update_60hz(idle, cfg, sfx.get());
    p5psp::platform::PadState cross = idle; cross.buttons = p5psp::platform::kPadCross;
    (void)cc.update_60hz(cross, cfg, sfx.get());
    (void)cc.update_60hz(idle, cfg, sfx.get());
    auto st = cc.update_60hz(right, cfg, sfx.get());
    P5_EXPECT_TRUE(st.config_changed);
    P5_EXPECT_EQ(cfg.display_shader, 1u);
    P5_EXPECT_EQ(cfg.render_mode, 3u);
    P5_EXPECT_EQ(cfg.fullscreen_zoom, 1u);

    std::vector<uint32_t> fb(1920u * 1080u, rgba(20, 30, 50));
    UiCanvas canvas;
    canvas.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);
    cc.render(canvas, *font, cfg);
    UiControlCenter::draw_perf_hud(canvas, *font, 2u, perf);
    P5_EXPECT_TRUE(canvas.get_pixel(960, 600) != rgba(20, 30, 50));
}

P5_TEST(ui_shell_on_demand_tabs_options_menu_and_debug_console) {
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();
    sfx->set_haptics_enabled(false);
    auto shell = std::make_unique<UiShell>();
    shell->init(ShellSettings{}, false);

    p5psp::platform::log_info("Debug ring unit-test probe line");
    char logs[p5psp::platform::kDebugLogMaxEntries][p5psp::platform::kDebugLogLineCap]{};
    uint64_t total_logs = 0u;
    const size_t got_logs = p5psp::platform::get_recent_logs(logs, 8u, &total_logs);
    P5_EXPECT_TRUE(got_logs >= 1u && total_logs >= 1u);

    p5psp::platform::PadState idle{};
    idle.connected = true;
    p5psp::platform::PadState l1 = idle; l1.buttons = p5psp::platform::kPadL1;
    p5psp::platform::PadState down = idle; down.buttons = p5psp::platform::kPadDown;
    p5psp::platform::PadState cross = idle; cross.buttons = p5psp::platform::kPadCross;
    p5psp::platform::PadState circ = idle; circ.buttons = p5psp::platform::kPadCircle;
    p5psp::platform::PadState opt = idle; opt.buttons = p5psp::platform::kPadOptions;
    p5psp::platform::PadState touch = idle; touch.buttons = p5psp::platform::kPadTouchPad;

    // 1. Touchpad MUST NOT open Emulator Debug Console anymore!
    (void)shell->update_60hz(touch, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(!shell->in_debug_panel());

    // 2. Switching to Settings via L1 shows the Categories List directly (no right panel open yet).
    //    D-Pad Down moves down the category list (never opens a panel like X!).
    (void)shell->update_60hz(l1, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->active_hub() == ConsoleHub::System);
    P5_EXPECT_TRUE(!shell->in_tab_panel());

    // Move Down 3 times to Controller (cat 3), verify panel is STILL closed until Cross is pressed!
    for (int i = 0; i < 3; ++i) {
        (void)shell->update_60hz(down, sfx.get());
        (void)shell->update_60hz(idle, sfx.get());
    }
    P5_EXPECT_TRUE(!shell->in_tab_panel());

    // 3. Press Cross -> opens Controller category panel; navigate to "Test Controller Inputs" (row 3) and start!
    (void)shell->update_60hz(cross, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->in_tab_panel());

    for (int i = 0; i < 3; ++i) {
        (void)shell->update_60hz(down, sfx.get());
        (void)shell->update_60hz(idle, sfx.get());
    }
    (void)shell->update_60hz(cross, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->in_controller_test());

    // 4. Inside Controller Tester, tapping Circle, Options, or L1 MUST NOT close or navigate!
    (void)shell->update_60hz(circ, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    (void)shell->update_60hz(opt, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    (void)shell->update_60hz(l1, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->in_controller_test());
    P5_EXPECT_TRUE(!shell->in_options_menu());
    P5_EXPECT_TRUE(shell->active_hub() == ConsoleHub::System);

    // Holding Circle continuously for 90 frames (1.5s) exits the Controller Tester cleanly!
    for (int f = 0; f < 90; ++f) {
        (void)shell->update_60hz(circ, sfx.get());
    }
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(!shell->in_controller_test());
    P5_EXPECT_TRUE(shell->in_tab_panel());

    // Press Circle -> returns to Settings Categories list.
    (void)shell->update_60hz(circ, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(!shell->in_tab_panel());

    // 5. Open Emulator Debug Console via Options -> Emulator Debug (row 8) -> Cross!
    (void)shell->update_60hz(opt, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->in_options_menu());
    for (int i = 0; i < 8; ++i) {
        (void)shell->update_60hz(down, sfx.get());
        (void)shell->update_60hz(idle, sfx.get());
    }
    (void)shell->update_60hz(cross, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->in_debug_panel());

    // 6. Press Cross inside Debug Console -> triggers ExportDebugReport!
    auto exp = shell->update_60hz(cross, sfx.get());
    P5_EXPECT_TRUE(exp.action == ShellActionKind::ExportDebugReport);

    std::vector<uint32_t> fb(1920u * 1080u, 0u);
    UiCanvas canvas;
    canvas.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);
    shell->render(canvas, *font, sfx.get(), false);
    P5_EXPECT_TRUE(canvas.get_pixel(960, 540) != 0u);
}

P5_TEST(ui_triangle_search_live_filter_and_save_state_roundtrip) {
    // 1. Triangle Search overlay live-filters the library and Circle clears it.
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();
    sfx->set_haptics_enabled(false);
    auto shell = std::make_unique<UiShell>();
    shell->init(ShellSettings{}, false);

    ShellGameItem items[2]{};
    std::snprintf(items[0].title, sizeof(items[0].title), "God of War: Ghost of Sparta");
    std::snprintf(items[0].disc_id, sizeof(items[0].disc_id), "UCUS98737");
    std::snprintf(items[1].title, sizeof(items[1].title), "Naruto Shippuden: Ultimate Ninja Impact");
    std::snprintf(items[1].disc_id, sizeof(items[1].disc_id), "ULUS10582");
    shell->set_games(items, 2u);

    p5psp::platform::PadState idle{}; idle.connected = true;
    p5psp::platform::PadState tri = idle; tri.buttons = p5psp::platform::kPadTriangle;
    p5psp::platform::PadState down = idle; down.buttons = p5psp::platform::kPadDown;
    p5psp::platform::PadState right = idle; right.buttons = p5psp::platform::kPadRight;
    p5psp::platform::PadState cross = idle; cross.buttons = p5psp::platform::kPadCross;
    p5psp::platform::PadState opt = idle; opt.buttons = p5psp::platform::kPadOptions;
    p5psp::platform::PadState circ = idle; circ.buttons = p5psp::platform::kPadCircle;

    // Open Search with Triangle, move to row 3 col 5 ('N') and type 'N' -> matches Naruto (index 1)!
    (void)shell->update_60hz(tri, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->in_search());
    for (int i = 0; i < 2; ++i) { (void)shell->update_60hz(down, sfx.get()); (void)shell->update_60hz(idle, sfx.get()); }
    for (int i = 0; i < 5; ++i) { (void)shell->update_60hz(right, sfx.get()); (void)shell->update_60hz(idle, sfx.get()); }
    (void)shell->update_60hz(cross, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_EQ(shell->selected_game(), 1u);

    // Apply search via Options, then clear via Circle.
    (void)shell->update_60hz(opt, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(!shell->in_search());
    P5_EXPECT_TRUE(shell->search_query()[0] == 'N');
    (void)shell->update_60hz(circ, sfx.get());
    (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->search_query()[0] == '\0');

    // 2. Full core Save State round-trip (CPU + HLE + RAM + VRAM + 160x90 thumbnail)!
    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    P5_EXPECT_TRUE(mem.is_ready());
    p5psp::core::AllegrexCpu cpu(mem);
    auto hle = std::make_unique<p5psp::hle::PspHleKernel>();
    hle->reset(mem);

    mem.write32(0x08900000u, 0xCAFEBABEu);
    mem.write32(0x04000040u, 0x11223344u);
    cpu.state().set_reg(4u, 0xDEAD1337u);
    cpu.state().pc = 0x08804120u;

    std::vector<uint32_t> thumb(p5psp::core::kSaveStateThumbW * p5psp::core::kSaveStateThumbH, rgba(40, 120, 255));
    P5_EXPECT_TRUE(p5psp::core::save_state_to_slot("TEST99999", "Unit Test Game", 0u, mem, cpu, *hle, thumb.data()));

    // Mutate memory & CPU registers
    mem.write32(0x08900000u, 0x00000000u);
    mem.write32(0x04000040u, 0x00000000u);
    cpu.state().set_reg(4u, 0u);
    cpu.state().pc = 0x08800000u;

    // Probe metadata + thumbnail
    p5psp::core::SaveStateSlotInfo sinfo{};
    std::vector<uint32_t> read_thumb(p5psp::core::kSaveStateThumbW * p5psp::core::kSaveStateThumbH, 0u);
    P5_EXPECT_TRUE(p5psp::core::probe_save_state_slot("TEST99999", 0u, sinfo, read_thumb.data()));
    P5_EXPECT_TRUE(sinfo.occupied);
    P5_EXPECT_EQ(read_thumb[0], rgba(40, 120, 255));

    // Load save state -> verifies exact RAM, VRAM & CPU register restoration!
    P5_EXPECT_TRUE(p5psp::core::load_state_from_slot("TEST99999", 0u, mem, cpu, *hle));
    P5_EXPECT_EQ(mem.read32(0x08900000u), 0xCAFEBABEu);
    P5_EXPECT_EQ(mem.read32(0x04000040u), 0x11223344u);
    P5_EXPECT_EQ(cpu.state().reg(4u), 0xDEAD1337u);
    P5_EXPECT_EQ(cpu.state().pc, 0x08804120u);

    P5_EXPECT_TRUE(p5psp::core::delete_save_state_slot("TEST99999", 0u));
}

P5_TEST(adhoc_hub_client_and_network_tab_actions) {
    // 1. PAL IPv4 parsing/formatting & AdhocHubClient endpoint/MAC helpers.
    uint32_t ip_be = 0u;
    P5_EXPECT_TRUE(p5psp::platform::net_parse_ipv4("192.168.12.157", ip_be));
    char formatted[32]{};
    p5psp::platform::net_format_ipv4(ip_be, formatted, sizeof(formatted));
    P5_EXPECT_TRUE(std::strcmp(formatted, "192.168.12.157") == 0);
    P5_EXPECT_TRUE(!p5psp::platform::net_parse_ipv4("999.1.2.3", ip_be));

    auto hub = std::make_unique<p5psp::core::AdhocHubClient>();
    hub->init("TesterPS5", "127.0.0.1");
    P5_EXPECT_TRUE(hub->set_hub_endpoint("127.0.0.1:27399", 27312u, false));
    P5_EXPECT_EQ(hub->hub_port(), 27399u);
    char mac_str[24]{};
    hub->format_local_mac(mac_str, sizeof(mac_str));
    P5_EXPECT_TRUE(std::strncmp(mac_str, "02:50:55:", 9u) == 0);
    hub->shutdown();

    // 2. Network tab Online Hub panel renders live rooms and emits Host/Join/Refresh actions.
    auto font = std::make_unique<UiFontAtlas>();
    font->bake();
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();
    auto shell = std::make_unique<UiShell>();
    shell->init(ShellSettings{}, false);

    ShellGameItem games[1]{};
    std::snprintf(games[0].title, sizeof(games[0].title), "Naruto Shippuden");
    std::snprintf(games[0].disc_id, sizeof(games[0].disc_id), "ULUS10582");
    shell->set_games(games, 1u);

    ShellHubState hs{};
    hs.connected = true;
    hs.online_mode = true;
    hs.online_players = 3u;
    std::snprintf(hs.hub_host, sizeof(hs.hub_host), "192.168.12.157");
    hs.hub_port = 27312u;
    std::snprintf(hs.local_mac, sizeof(hs.local_mac), "02:50:55:12:00:01");
    std::snprintf(hs.discord_link_code, sizeof(hs.discord_link_code), "A3F91C");
    hs.room_count = 1u;
    hs.rooms[0].room_id = 7u;
    std::snprintf(hs.rooms[0].disc_id, sizeof(hs.rooms[0].disc_id), "ULUS10582");
    std::snprintf(hs.rooms[0].game_title, sizeof(hs.rooms[0].game_title), "Naruto Shippuden");
    std::snprintf(hs.rooms[0].host_nick, sizeof(hs.rooms[0].host_nick), "ArmetPS5");
    hs.rooms[0].players = 1u;
    hs.rooms[0].max_players = 4u;
    shell->set_hub_state(hs);
    shell->set_active_hub(ConsoleHub::Multiplayer);

    p5psp::platform::PadState idle{}; idle.connected = true;
    p5psp::platform::PadState down = idle; down.buttons = p5psp::platform::kPadDown;
    p5psp::platform::PadState cross = idle; cross.buttons = p5psp::platform::kPadCross;

    // Move to item 3 ("P5PSP Online Hub") and press Cross -> opens Online Hub panel & emits HubSetModeOnline
    (void)shell->update_60hz(down, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    (void)shell->update_60hz(down, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    (void)shell->update_60hz(down, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    const auto open_step = shell->update_60hz(cross, sfx.get());
    P5_EXPECT_EQ(static_cast<uint8_t>(open_step.action), static_cast<uint8_t>(ShellActionKind::HubSetModeOnline));
    (void)shell->update_60hz(idle, sfx.get());

    // Render panel to verify zero crashes & valid bounds
    std::vector<uint32_t> fb(1920u * 1080u, 0u);
    UiCanvas c;
    c.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);
    shell->render(c, *font, sfx.get(), false);

    // Toggle L2/R2 to enable Cheats Allowed on hosted room, press Cross on Row 0 -> HubHostRoom(allow_cheats=true)
    p5psp::platform::PadState r2 = idle; r2.buttons = p5psp::platform::kPadR2;
    (void)shell->update_60hz(r2, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    const auto host_step = shell->update_60hz(cross, sfx.get());
    P5_EXPECT_EQ(static_cast<uint8_t>(host_step.action), static_cast<uint8_t>(ShellActionKind::HubHostRoom));
    P5_EXPECT_TRUE(host_step.hub_allow_cheats);
    (void)shell->update_60hz(idle, sfx.get());

    // Move down to Room #7 and press Cross -> emits HubJoinRoom with room_id=7
    (void)shell->update_60hz(down, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    const auto join_step = shell->update_60hz(cross, sfx.get());
    P5_EXPECT_EQ(static_cast<uint8_t>(join_step.action), static_cast<uint8_t>(ShellActionKind::HubJoinRoom));
    P5_EXPECT_EQ(join_step.hub_room_id, 7u);
}

P5_TEST(cwcheat_persistence_library_only_filter_and_delete_game_confirm) {
    // 1. CWCheat engine parse, apply (32/16/8-bit + button conditional), toggle & save/load roundtrip.
    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    P5_EXPECT_TRUE(mem.is_ready());
    mem.write32(0x08900010u, 0u);
    mem.write16(0x08900020u, 0u);
    mem.write32(0x08900030u, 0u);

    const char* ini =
        "_S TEST00001\n"
        "_G Unit Test Cheats\n"
        "_C1 Infinite Health\n"
        "_L 0x20100010 0x000003E7\n"
        "_L 0x10100020 0x00001234\n"
        "_C0 L-Trigger Boost\n"
        "_L 0xD0000001 0x10000100\n"
        "_L 0x20100030 0x0000CAFE\n";

    p5psp::core::CwCheatEngine engine{};
    P5_EXPECT_TRUE(engine.parse_buffer(ini, std::strlen(ini), "TEST00001", "Unit Test Cheats"));
    P5_EXPECT_EQ(engine.cheat_count(), 2u);
    P5_EXPECT_EQ(engine.enabled_count(), 1u);

    engine.apply_frame(mem, 0u);
    P5_EXPECT_EQ(mem.read32(0x08900010u), 0x000003E7u);
    P5_EXPECT_EQ(mem.read16(0x08900020u), 0x1234u);
    P5_EXPECT_EQ(mem.read32(0x08900030u), 0u);

    P5_EXPECT_TRUE(engine.toggle_cheat(1u, true));
    P5_EXPECT_EQ(engine.enabled_count(), 2u);
    engine.apply_frame(mem, 0x00000100u);  // L trigger pressed!
    P5_EXPECT_EQ(mem.read32(0x08900030u), 0x0000CAFEu);

    p5psp::core::CwCheatEngine reloaded{};
    P5_EXPECT_TRUE(reloaded.load_for_disc("TEST00001", "Unit Test Cheats"));
    P5_EXPECT_EQ(reloaded.cheat_count(), 2u);
    P5_EXPECT_EQ(reloaded.enabled_count(), 2u);

    // 2. My games tab ignores L2/R2 library filter; Library tab allows L2/R2 filtering.
    auto sfx = std::make_unique<UiSoundscape>();
    sfx->reset();
    auto shell = std::make_unique<UiShell>();
    shell->init(ShellSettings{}, false);
    ShellGameItem items[1]{};
    std::snprintf(items[0].title, sizeof(items[0].title), "God of War: Ghost of Sparta");
    std::snprintf(items[0].disc_id, sizeof(items[0].disc_id), "UCUS98737");
    std::snprintf(items[0].path, sizeof(items[0].path), "/mnt/usb0/ISO/gow.iso");
    shell->set_games(items, 1u);

    p5psp::platform::PadState idle{}; idle.connected = true;
    p5psp::platform::PadState r2 = idle; r2.buttons = p5psp::platform::kPadR2;
    (void)shell->update_60hz(r2, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_EQ(static_cast<uint8_t>(shell->active_filter()), static_cast<uint8_t>(LibraryFilter::All));

    shell->set_active_hub(ConsoleHub::Library);
    (void)shell->update_60hz(r2, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    P5_EXPECT_TRUE(shell->active_filter() != LibraryFilter::All);

    // 3. Options -> Row 5 ("Delete Game") requires 2 Cross presses and emits ShellActionKind::DeleteGame.
    p5psp::platform::PadState opt = idle; opt.buttons = p5psp::platform::kPadOptions;
    p5psp::platform::PadState down = idle; down.buttons = p5psp::platform::kPadDown;
    p5psp::platform::PadState cross = idle; cross.buttons = p5psp::platform::kPadCross;
    (void)shell->update_60hz(opt, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    for (int i = 0; i < 5; ++i) {
        (void)shell->update_60hz(down, sfx.get()); (void)shell->update_60hz(idle, sfx.get());
    }
    const auto arm = shell->update_60hz(cross, sfx.get());
    P5_EXPECT_EQ(static_cast<uint8_t>(arm.action), static_cast<uint8_t>(ShellActionKind::None));
    (void)shell->update_60hz(idle, sfx.get());
    const auto del = shell->update_60hz(cross, sfx.get());
    P5_EXPECT_EQ(static_cast<uint8_t>(del.action), static_cast<uint8_t>(ShellActionKind::DeleteGame));
    P5_EXPECT_EQ(del.game_index, 0u);
}

P5_TEST(ge_hd_stencil_and_pixel_mask_hud_bars) {
    // Verify 2-pass Naruto-style HUD bar masking in PspGe HD mode:
    // Pass 1 writes stencil ref=0x7F into alpha channel only (PMSKC=0xFFFFFF preserves RGB).
    // Pass 2 draws a green bar across the whole screen with STST=(EQUAL 0x7F) & PMSKA=0xFF.
    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    P5_EXPECT_TRUE(mem.is_ready());
    auto hd_ctx = std::make_unique<p5psp::gpu::PspGe::HdRenderContext>();
    p5psp::gpu::PspGe ge;
    ge.reset();
    ge.attach_hd_context(hd_ctx.get());
    P5_EXPECT_TRUE(ge.set_hd_scale(2u, 1u));

    // Write vertex buffer for 3 sprites (thru-mode 2D: 32-bit color + int16 x,y,z + 2B pad = 12B/vtx)
    const uint32_t vb_addr = 0x08900000u;
    auto write_vtx = [&](uint32_t idx, uint32_t abgr, int16_t x, int16_t y, int16_t z) {
        const uint32_t a = vb_addr + idx * 12u;
        mem.write32(a + 0u, abgr);
        mem.write16(a + 4u, static_cast<uint16_t>(x));
        mem.write16(a + 6u, static_cast<uint16_t>(y));
        mem.write16(a + 8u, static_cast<uint16_t>(z));
        mem.write16(a + 10u, 0u);
    };
    // Sprite 0: clear full 480x272 to dark blue (alpha=0)
    write_vtx(0, 0x00402010u, 0, 0, 0);
    write_vtx(1, 0x00402010u, 480, 272, 0);
    // Sprite 1: stencil mask box [20..80, 10..30]
    write_vtx(2, 0x7F0000FFu, 20, 10, 0);
    write_vtx(3, 0x7F0000FFu, 80, 30, 0);
    // Sprite 2: full green health bar [0..200, 0..50] masked by stencil == 0x7F
    write_vtx(4, 0xFF00FF00u, 0, 0, 0);
    write_vtx(5, 0xFF00FF00u, 200, 50, 0);

    const uint32_t dl_addr = 0x08901000u;
    uint32_t pc = dl_addr;
    auto emit = [&](uint8_t cmd, uint32_t arg) {
        mem.write32(pc, (static_cast<uint32_t>(cmd) << 24) | (arg & 0x00FFFFFFu));
        pc += 4u;
    };
    emit(0x9Cu, 0x000000u);  // FBP = 0x04000000
    emit(0x9Du, 0x040200u);  // FBW = 512, high byte 0x04
    emit(0xD2u, 3u);         // RGBA8888
    emit(0x15u, 0u);         // REGION1 = (0,0)
    emit(0x16u, (271u << 10) | 479u);  // REGION2
    emit(0xD4u, 0u);         // SCISSOR1
    emit(0xD5u, (271u << 10) | 479u);  // SCISSOR2
    // VTYPE: through (1<<23) | pos=int16 (2<<7) | col=8888 (7<<2)
    emit(0x12u, (1u << 23) | (2u << 7) | (7u << 2));
    emit(0x10u, 0x080000u);  // BASE high bits
    emit(0x01u, vb_addr & 0x00FFFFFFu);  // VADDR
    // Clear full screen (color + alpha)
    emit(0xD3u, 0x0301u);    // CLEAR_MODE: enable | color | alpha
    emit(0x04u, (6u << 16) | 2u);  // PRIM_SPRITES count=2
    emit(0xD3u, 0u);         // CLEAR_MODE off
    // Pass 1: Write stencil=0x7F only (PMSKC=0xFFFFFF, PMSKA=0x00, STENCIL ALWAYS -> REPLACE)
    emit(0xE8u, 0xFFFFFFu);  // PMSKC mask all RGB
    emit(0xE9u, 0x00u);      // PMSKA allow alpha/stencil write
    emit(0x24u, 1u);         // STENCIL_TEST enable
    emit(0xDCu, (0xFFu << 16) | (0x7Fu << 8) | 1u);  // STST: ALWAYS, ref=0x7F, mask=0xFF
    emit(0xDDu, (2u << 16) | (0u << 8) | 0u);        // SOP: zpass=REPLACE
    emit(0x04u, (6u << 16) | 2u);  // Sprite 1 [20..80, 10..30]
    // Pass 2: Draw green health bar where stencil == 0x7F (PMSKC=0, PMSKA=0xFF)
    emit(0xE8u, 0x000000u);  // PMSKC allow RGB
    emit(0xE9u, 0xFFu);      // PMSKA preserve stencil
    emit(0xDCu, (0xFFu << 16) | (0x7Fu << 8) | 2u);  // STST: EQUAL 0x7F
    emit(0xDDu, 0u);         // SOP: KEEP
    emit(0x04u, (6u << 16) | 2u);  // Sprite 2 [0..200, 0..50]
    emit(0x0Fu, 0u);         // FINISH
    emit(0x0Cu, 0u);         // END

    (void)ge.execute_list(mem, dl_addr, 0u, nullptr, nullptr);
    ge.flush_hd_for_present(mem);

    const uint32_t* fb = ge.hd_frame_for(0x04000000u);
    P5_EXPECT_TRUE(fb != nullptr);
    // Inside mask (PSP x=50, y=20 -> HD2x x=100, y=40): green RGB (0x00FF00) + preserved stencil alpha 0x7F!
    const uint32_t inside = fb[40u * p5psp::gpu::PspGe::kHdWidth + 100u];
    P5_EXPECT_EQ(inside, 0x7F00FF00u);
    // Outside mask (PSP x=120, y=20 -> HD2x x=240, y=40): untouched dark blue background (0x00402010)!
    const uint32_t outside = fb[40u * p5psp::gpu::PspGe::kHdWidth + 240u];
    P5_EXPECT_EQ(outside, 0x00402010u);
}

P5_TEST(ge_hd_2d_sprite_uv_clamp_and_subregion_portrait) {
    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    p5psp::gpu::PspGe ge;
    auto hd_ctx = std::make_unique<p5psp::gpu::PspGe::HdRenderContext>();
    ge.reset();
    ge.attach_hd_context(hd_ctx.get());
    ge.set_hd_enabled(true);
    P5_EXPECT_TRUE(ge.set_hd_scale(4u, 1u));

    // Build an 8x8 RGBA8888 texture atlas: left half (u=0..3) solid red, right half (u=4..7) solid blue.
    const uint32_t tex_addr = 0x08910000u;
    for (uint32_t y = 0u; y < 8u; ++y) {
        for (uint32_t x = 0u; x < 8u; ++x) {
            const uint32_t px = (x < 4u) ? 0xFF0000FFu : 0xFFFF0000u;  // ABGR: red vs blue
            mem.write32(tex_addr + (y * 8u + x) * 4u, px);
        }
    }

    // Vertex buffer: VTYPE = through(1<<23) | tex=int16(2) | col=8888(7<<2) | pos=int16(2<<7)
    // Layout: u16 u, u16 v, u32 col, i16 x, i16 y, i16 z, pad(2) => stride = 16 bytes
    const uint32_t vb_addr = 0x08912000u;
    auto write_tvtx = [&](uint32_t idx, uint16_t u, uint16_t v, uint32_t col, int16_t x, int16_t y) {
        const uint32_t a = vb_addr + idx * 16u;
        mem.write16(a + 0u, u);
        mem.write16(a + 2u, v);
        mem.write32(a + 4u, col);
        mem.write16(a + 8u, static_cast<uint16_t>(x));
        mem.write16(a + 10u, static_cast<uint16_t>(y));
        mem.write16(a + 12u, 0u);
        mem.write16(a + 14u, 0u);
    };
    // Sprite 0: Clear full screen to black
    write_tvtx(0, 0, 0, 0xFF000000u, 0, 0);
    write_tvtx(1, 0, 0, 0xFF000000u, 480, 272);
    // Sprite 1: Draw left-half atlas tile [u=0..4, v=0..8] onto PSP [10..30, 10..30] with bilinear enabled
    write_tvtx(2, 0, 0, 0xFFFFFFFFu, 10, 10);
    write_tvtx(3, 4, 8, 0xFFFFFFFFu, 30, 30);
    // Sprite 2: Draw solid green portrait inside small sub-region [50..130, 40..140] (80x100 < 240x136!)
    write_tvtx(4, 0, 0, 0xFF00FF00u, 50, 40);
    write_tvtx(5, 0, 0, 0xFF00FF00u, 130, 140);

    const uint32_t dl_addr = 0x08914000u;
    uint32_t pc = dl_addr;
    auto emit = [&](uint8_t cmd, uint32_t arg) {
        mem.write32(pc, (static_cast<uint32_t>(cmd) << 24) | (arg & 0x00FFFFFFu));
        pc += 4u;
    };
    emit(0x9Cu, 0x000000u);
    emit(0x9Du, 0x040200u);  // FB = 0x04000000, stride 512
    emit(0xD2u, 3u);         // RGBA8888
    emit(0x15u, 0u);
    emit(0x16u, (271u << 10) | 479u);
    emit(0xD4u, 0u);
    emit(0xD5u, (271u << 10) | 479u);
    emit(0x12u, (1u << 23) | 2u | (7u << 2) | (2u << 7));
    emit(0x10u, 0x080000u);
    emit(0x01u, vb_addr & 0x00FFFFFFu);
    // Clear screen
    emit(0xD3u, 0x0301u);
    emit(0x04u, (6u << 16) | 2u);
    emit(0xD3u, 0u);
    // Bind 8x8 RGBA8888 texture with bilinear filter + REPLACE
    emit(0x1Eu, 1u);                         // TEXTURE_ENABLE
    emit(0xA0u, tex_addr & 0x00FFFFFFu);     // TBP0
    emit(0xA8u, ((tex_addr >> 8) & 0xFF0000u) | 8u);  // TBW0=8
    emit(0xB8u, (3u << 8) | 3u);             // TSIZE0 = 8x8
    emit(0xC2u, 0u);                         // linear
    emit(0xC3u, 3u);                         // RGBA8888
    emit(0xC6u, 0x101u);                     // bilinear mag+min
    emit(0xC9u, 3u);                         // REPLACE
    emit(0x04u, (6u << 16) | 2u);            // Sprite 1 (atlas tile [0..4))
    // Now narrow REGION1/REGION2 to small portrait sub-viewport (80x100 < 240x136) on the active FB!
    emit(0x1Eu, 0u);                         // untextured green portrait
    emit(0x15u, (40u << 10) | 50u);          // REGION1 = (50, 40)
    emit(0x16u, (140u << 10) | 130u);        // REGION2 = (130, 140)
    emit(0x04u, (6u << 16) | 2u);            // Sprite 2 (portrait)
    emit(0x0Fu, 0u);
    emit(0x0Cu, 0u);

    (void)ge.execute_list(mem, dl_addr, 0u, nullptr, nullptr);
    ge.flush_hd_for_present(mem);

    const uint32_t* fb = ge.hd_frame_for(0x04000000u);
    P5_EXPECT_TRUE(fb != nullptr);
    // Check rightmost HD pixel of Sprite 1 (PSP x=30 -> HD x=119, y=80): must be pure red (0 blue bleed)!
    const uint32_t right_edge = fb[80u * p5psp::gpu::PspGe::kHdWidth + 119u];
    P5_EXPECT_EQ(right_edge & 0x00FF0000u, 0u);  // ZERO blue bleed from adjacent atlas sprite!
    P5_EXPECT_EQ(right_edge & 0x000000FFu, 0xFFu);
    // Check center of sub-region portrait (PSP x=90, y=90 -> HD x=360, y=360): must be solid green!
    const uint32_t portrait_px = fb[360u * p5psp::gpu::PspGe::kHdWidth + 360u];
    P5_EXPECT_EQ(portrait_px & 0x00FFFFFFu, 0x0000FF00u);
}
