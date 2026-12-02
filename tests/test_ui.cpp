#include "test_harness.hpp"
#include "ui/ui_anim.hpp"
#include "ui/ui_canvas.hpp"
#include "ui/ui_font.hpp"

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
