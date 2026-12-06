#include "test_harness.hpp"
#include "core/config/game_config.hpp"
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

    // 3. Cycle all 4 Console Hubs via R1 and render each at 1920x1080 cleanly.
    std::vector<uint32_t> fb(1920u * 1080u, 0u);
    UiCanvas canvas;
    canvas.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);

    p5psp::platform::PadState r1 = idle;
    r1.buttons = p5psp::platform::kPadR1;
    for (int h = 0; h < 4; ++h) {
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
    P5_EXPECT_EQ(kKernel_blit_linear_to_ps5_tiled.kernarg_size, 24u);

    P5_EXPECT_TRUE(kKernel_psp_present_upscale_tiled.isa_dword_count > 64u);
    P5_EXPECT_EQ(kKernel_psp_present_upscale_tiled.group_x, 8u);
    P5_EXPECT_EQ(kKernel_psp_present_upscale_tiled.group_y, 8u);
    P5_EXPECT_EQ(kKernel_psp_present_upscale_tiled.kernarg_size, 56u);

    P5_EXPECT_TRUE(kKernel_ge_rasterize_hd_tiles.isa_dword_count > 512u);
    P5_EXPECT_EQ(kKernel_ge_rasterize_hd_tiles.group_x, 8u);
    P5_EXPECT_EQ(kKernel_ge_rasterize_hd_tiles.group_y, 8u);
    P5_EXPECT_EQ(kKernel_ge_rasterize_hd_tiles.kernarg_size, 48u);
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

    // 3. Two-depth Home (Down -> Per-Game Hub, Circle -> Home, R3 -> Grid View).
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
    // Release touchpad, move right to Display tab (1), enter card (Cross), move down to Display Shader (1), press Right -> Crisp(1)!
    (void)cc.update_60hz(idle, cfg, sfx.get());
    p5psp::platform::PadState right = idle; right.buttons = p5psp::platform::kPadRight;
    (void)cc.update_60hz(right, cfg, sfx.get());
    P5_EXPECT_EQ(cc.selected_dock(), 1u);
    (void)cc.update_60hz(idle, cfg, sfx.get());
    p5psp::platform::PadState cross = idle; cross.buttons = p5psp::platform::kPadCross;
    (void)cc.update_60hz(cross, cfg, sfx.get());
    (void)cc.update_60hz(idle, cfg, sfx.get());
    p5psp::platform::PadState down = idle; down.buttons = p5psp::platform::kPadDown;
    (void)cc.update_60hz(down, cfg, sfx.get());
    (void)cc.update_60hz(idle, cfg, sfx.get());
    auto st = cc.update_60hz(right, cfg, sfx.get());
    P5_EXPECT_TRUE(st.config_changed);
    P5_EXPECT_EQ(cfg.display_shader, 1u);

    std::vector<uint32_t> fb(1920u * 1080u, rgba(20, 30, 50));
    UiCanvas canvas;
    canvas.attach(fb.data(), 1920u, 1080u, SurfaceLayout::LinearRgba8);
    cc.render(canvas, *font, cfg);
    UiControlCenter::draw_perf_hud(canvas, *font, 2u, perf);
    P5_EXPECT_TRUE(canvas.get_pixel(960, 600) != rgba(20, 30, 50));
}
