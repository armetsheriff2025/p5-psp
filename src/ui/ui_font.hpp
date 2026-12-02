#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "ui/ui_canvas.hpp"

namespace p5psp::ui {

enum class FontSize : uint8_t {
    Caption = 0u,  // 16px — badges, metadata, footer hints
    Body    = 1u,  // 22px — menu items, buttons, settings rows
    Heading = 2u,  // 28px — top hub nav bar, section titles
    Hero    = 3u,  // 42px — selected game hero headline
    Count   = 4u,
};

enum class UiIcon : uint8_t {
    Play     = 0u,  // ▶
    Cross    = 1u,  // ✕
    Circle   = 2u,  // ◯
    Square   = 3u,  // □
    Triangle = 4u,  // △
    Gear     = 5u,  // ⚙
    Star     = 6u,  // ★
    Rewind   = 7u,  // ↺
    Music    = 8u,  // ♪
    Globe    = 9u,  // 🌐
    Save     = 10u, // 💾
    Power    = 11u, // ⏻
    Count    = 12u,
};

/// Clean-room anti-aliased proportional geometric sans-serif font + Console Icon atlas.
/// Pre-baked once at startup into a fixed-size flat alpha buffer (zero heap, zero libm, trivially destructible).
class UiFontAtlas {
public:
    static constexpr uint32_t kFirstAscii = 32u;
    static constexpr uint32_t kAsciiCount = 95u;  // 32..126
    static constexpr uint32_t kIconCount = static_cast<uint32_t>(UiIcon::Count);
    static constexpr uint32_t kTotalGlyphs = kAsciiCount + kIconCount;
    static constexpr uint32_t kSizeCount = static_cast<uint32_t>(FontSize::Count);
    static constexpr size_t kAtlasBytes = 384u * 1024u;  // 384 KiB covers all 4 AA sizes cleanly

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

private:
    struct GlyphMetric {
        uint32_t offset = 0u;
        uint16_t width = 0u;
        uint16_t height = 0u;
        int16_t advance = 0;
    };

    void blit_glyph(UiCanvas& canvas,
                    int32_t x,
                    int32_t y,
                    const GlyphMetric& g,
                    uint32_t color) const noexcept;

    bool ready_ = false;
    uint32_t used_bytes_ = 0u;
    int32_t line_heights_[kSizeCount]{16, 22, 28, 42};
    GlyphMetric metrics_[kSizeCount][kTotalGlyphs]{};
    uint8_t alpha_pool_[kAtlasBytes]{};
};

}  // namespace p5psp::ui
