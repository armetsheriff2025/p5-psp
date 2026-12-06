#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "ui/ui_canvas.hpp"

namespace p5psp::ui {

enum class FontSize : uint8_t {
    Caption  = 0u,  // 16px Regular — badges, metadata, footer hints
    Body     = 1u,  // 22px Regular — menu items, descriptions, rows
    Heading  = 2u,  // 28px SemiBold — top hub nav bar, section titles
    Hero     = 3u,  // 44px Bold — selected game hero headline
    BodyBold = 4u,  // 22px Bold — active buttons, tabs, strong values
    Display  = 5u,  // 52px Bold — flagship splash & hero display titles
    Count    = 6u,
};

enum class UiIcon : uint8_t {
    Play         = 0u,   // ▶
    Cross        = 1u,   // ✕
    Circle       = 2u,   // ◯
    Square       = 3u,   // □
    Triangle     = 4u,   // △
    Gear         = 5u,   // ⚙
    Star         = 6u,   // ★
    Rewind       = 7u,   // ↺
    Music        = 8u,   // ♪
    Globe        = 9u,   // 🌐
    Save         = 10u,  // 💾
    Power        = 11u,  // ⏻
    Grid         = 12u,  // ⊞ (4-tile library grid)
    Clock        = 13u,  // ◷ (playtime / recent)
    Camera       = 14u,  // 📷 (screenshot capture / gallery)
    Sliders      = 15u,  // 🎚 (display & shader tuning)
    Controller   = 16u,  // 🎮 (DualSense controller)
    Folder       = 17u,  // 📁 (storage / backup)
    Sparkles     = 18u,  // ✦ (theme / visual FX)
    Check        = 19u,  // ✓ (verified / active)
    ChevronDown  = 20u,  // ⌄ (scroll down to Game Hub)
    ChevronRight = 21u,  // › (drill-in)
    Volume       = 22u,  // 🔊 (audio)
    Heart        = 23u,  // ♥ (favorite)
    Trophy       = 24u,  // 🏆 (trophy / milestone)
    Wifi         = 25u,  // Wi-Fi signal arcs
    Battery      = 26u,  // Controller battery bars
    Search       = 27u,  // Magnifying glass
    User         = 28u,  // Profile avatar bust
    OptionsPill  = 29u,  // DualSense Options vertical capsule
    Count        = 30u,
};

/// Clean-room anti-aliased multi-weight geometric sans-serif font + 30-glyph Console Icon atlas.
/// Pre-baked once at startup into a fixed-size flat alpha buffer (zero heap, zero libm, trivially destructible).
class UiFontAtlas {
public:
    static constexpr uint32_t kFirstAscii = 32u;
    static constexpr uint32_t kAsciiCount = 95u;  // 32..126
    static constexpr uint32_t kIconCount = static_cast<uint32_t>(UiIcon::Count);
    static constexpr uint32_t kTotalGlyphs = kAsciiCount + kIconCount;
    static constexpr uint32_t kSizeCount = static_cast<uint32_t>(FontSize::Count);
    static constexpr size_t kAtlasBytes = 960u * 1024u;  // 960 KiB covers all 6 multi-weight AA sizes + 30 icons cleanly

    UiFontAtlas() = default;

    /// Rasterize all 4 anti-aliased sizes into the internal atlas (call once at boot).
    void bake() noexcept;
    [[nodiscard]] bool is_ready() const noexcept { return ready_; }

    [[nodiscard]] int32_t line_height(FontSize size) const noexcept;
    [[nodiscard]] int32_t measure_text(std::string_view text, FontSize size) const noexcept;

    /// Draw anti-aliased proportional text at (x, y) where y is the top of the line box.
    void draw_text(UiCanvas& canvas,
                   int32_t x,
                   int32_t y,
                   std::string_view text,
                   FontSize size,
                   uint32_t color) const noexcept;

    /// Draw anti-aliased text with a crisp soft drop shadow for legibility over PIC1 artwork.
    void draw_text_shadow(UiCanvas& canvas,
                          int32_t x,
                          int32_t y,
                          std::string_view text,
                          FontSize size,
                          uint32_t color,
                          uint8_t shadow_alpha = 165u) const noexcept;

    /// Draw text truncated cleanly with "..." if it exceeds max_width pixels.
    void draw_text_ellipsis(UiCanvas& canvas,
                            int32_t x,
                            int32_t y,
                            int32_t max_width,
                            std::string_view text,
                            FontSize size,
                            uint32_t color,
                            bool shadow = true) const noexcept;

    /// Draw an anti-aliased PlayStation / Console OS vector icon.
    void draw_icon(UiCanvas& canvas,
                   int32_t x,
                   int32_t y,
                   UiIcon icon,
                   FontSize size,
                   uint32_t color) const noexcept;

    [[nodiscard]] int32_t icon_width(UiIcon icon, FontSize size) const noexcept;

    /// Draw a recessed PlayStation circular face-button badge (✕/○/□/△) + optional caption label.
    /// Returns total horizontal pixel width consumed (including trailing gap when label is non-empty).
    int32_t draw_face_badge(UiCanvas& canvas,
                            int32_t x,
                            int32_t y,
                            UiIcon face_icon,
                            const char* label = nullptr,
                            uint32_t label_color = theme::kTextSecondary) const noexcept;

    /// Draw a sculpted capsule keycap badge ("L1", "R1", "OPT", "TOUCH", "R3") + optional caption label.
    /// Returns total horizontal pixel width consumed.
    int32_t draw_keycap_badge(UiCanvas& canvas,
                              int32_t x,
                              int32_t y,
                              const char* cap_text,
                              const char* label = nullptr,
                              uint32_t label_color = theme::kTextSecondary) const noexcept;

    /// Draw a DualSense vertical Options pill badge + optional caption label.
    int32_t draw_options_badge(UiCanvas& canvas,
                               int32_t x,
                               int32_t y,
                               const char* label = "Options",
                               uint32_t label_color = theme::kTextSecondary) const noexcept;

    /// Measure width of draw_keycap_badge() for crisp right-aligned footer hints.
    [[nodiscard]] int32_t measure_keycap_badge(const char* cap_text, const char* label = nullptr) const noexcept;

private:
    struct GlyphMetric {
        uint32_t offset = 0u;
        uint16_t width = 0u;
        uint16_t height = 0u;
        int8_t bearing_x = 0;
        int8_t bearing_y = 0;
        int16_t advance = 0;
    };

    void blit_glyph(UiCanvas& canvas,
                    int32_t x,
                    int32_t y,
                    const GlyphMetric& g,
                    uint32_t color) const noexcept;

    bool ready_ = false;
    uint32_t used_bytes_ = 0u;
    int32_t line_heights_[kSizeCount]{17, 23, 28, 46, 23, 56};
    GlyphMetric metrics_[kSizeCount][kTotalGlyphs]{};
    uint8_t alpha_pool_[kAtlasBytes]{};
};

}  // namespace p5psp::ui
