#pragma once

#include <cstdint>

#include "core/cpu/float_math.hpp"

namespace p5psp::ui {

[[nodiscard]] constexpr uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) noexcept {
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

[[nodiscard]] constexpr uint32_t with_alpha(uint32_t color, uint8_t a) noexcept {
    return (color & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
}

[[nodiscard]] inline uint32_t lerp_rgba(uint32_t a, uint32_t b, uint8_t t) noexcept {
    if (t == 0u) return a;
    if (t == 255u) return b;
    const uint32_t it = 255u - static_cast<uint32_t>(t);
    const uint32_t tt = static_cast<uint32_t>(t);
    const uint32_t r = (((a & 0xFFu) * it) + ((b & 0xFFu) * tt) + 127u) / 255u;
    const uint32_t g = ((((a >> 8) & 0xFFu) * it) + (((b >> 8) & 0xFFu) * tt) + 127u) / 255u;
    const uint32_t bl = ((((a >> 16) & 0xFFu) * it) + (((b >> 16) & 0xFFu) * tt) + 127u) / 255u;
    const uint32_t al = ((((a >> 24) & 0xFFu) * it) + (((b >> 24) & 0xFFu) * tt) + 127u) / 255u;
    return r | (g << 8) | (bl << 16) | (al << 24);
}

/// P5PSP Minimalist PlayStation 5 Console OS — Clean Monochrome + Royal PS Blue canonical color tokens.
namespace theme {
inline constexpr uint32_t kBgAbyss       = rgba(9, 11, 16, 255);      // Deep cinema charcoal
inline constexpr uint32_t kBgDeep        = rgba(15, 18, 26, 255);     // Refined dark slate
inline constexpr uint32_t kObsidianDock  = rgba(14, 17, 24, 224);     // Smoked dark glass surface
inline constexpr uint32_t kGlassSurface  = rgba(18, 21, 30, 214);     // Clean dark frosted glass (84%)
inline constexpr uint32_t kGlassElevated = rgba(30, 34, 46, 228);     // Elevated subtle card surface
inline constexpr uint32_t kGlassFocus    = rgba(255, 255, 255, 28);   // Crisp subtle white focus wash
inline constexpr uint32_t kGlassBorder   = rgba(255, 255, 255, 28);   // Whisper-thin 1px hairline
inline constexpr uint32_t kFocusRing     = rgba(244, 247, 252, 234);  // Pure white PS5 focus border
inline constexpr uint32_t kSpecularTop   = rgba(255, 255, 255, 42);   // Crisp subtle glass rim light
inline constexpr uint32_t kAccentPsBlue  = rgba(58, 114, 255, 255);   // Authentic PS5 Royal Blue accent
inline constexpr uint32_t kAccentBlueSoft= rgba(118, 160, 255, 255);  // Soft atmospheric PS blue highlight
inline constexpr uint32_t kAccentGold    = rgba(232, 184, 52, 255);   // Trophy / Favorite warm gold
inline constexpr uint32_t kAccentAmber   = rgba(232, 184, 52, 255);   // Alias -> Trophy gold
inline constexpr uint32_t kAccentCyan    = rgba(118, 160, 255, 255);  // Alias -> Soft PS blue
inline constexpr uint32_t kAccentEmerald = rgba(72, 212, 146, 255);   // Verified / Save OK green
inline constexpr uint32_t kAccentViolet  = rgba(132, 148, 255, 255);  // Refined indigo-blue
inline constexpr uint32_t kAccentRose    = rgba(238, 92, 108, 255);   // Error / warning coral
inline constexpr uint32_t kTextPrimary   = rgba(247, 249, 252, 255);  // Pure crisp white
inline constexpr uint32_t kTextSecondary = rgba(188, 196, 210, 255);  // Clean light cool grey
inline constexpr uint32_t kTextMuted     = rgba(130, 138, 154, 255);  // Subtle graphite grey
// PlayStation face button glyph accents (used in live controller diagram)
inline constexpr uint32_t kBtnCross      = rgba(110, 178, 255, 255);
inline constexpr uint32_t kBtnCircle     = rgba(248, 112, 120, 255);
inline constexpr uint32_t kBtnSquare     = rgba(224, 134, 224, 255);
inline constexpr uint32_t kBtnTriangle   = rgba(86, 218, 164, 255);
}  // namespace theme

enum class ThemePreset : uint8_t {
    AdaptiveArt   = 0u,  // Hybrid: Obsidian shell + subtle key-art aura & DualSense lightbar
    ObsidianAmber = 1u,  // Signature Obsidian & Liquid Amber/Cyan locked
    Rdna2Cyan     = 2u,  // Electric RDNA2 Cyan primary + Silver highlights
    OledStealth   = 3u,  // Pure pitch-black OLED + Warm Platinum accents
    Count         = 4u,
};

/// Fast zero-heap dominant vibrant accent extractor for PSP PIC1.PNG / ICON0.PNG key art.
/// Returns a guaranteed vivid, legible RGBA8888 accent color (falls back to Liquid Amber if art is dark/grey).
[[nodiscard]] inline uint32_t extract_art_accent(const uint32_t* pixels,
                                                 uint32_t w,
                                                 uint32_t h,
                                                 uint32_t fallback = theme::kAccentAmber) noexcept {
    if (!pixels || w < 4u || h < 4u) return fallback;
    uint64_t sum_r = 0u, sum_g = 0u, sum_b = 0u, sum_w = 0u;
    const uint32_t step_x = (w > 24u) ? (w / 24u) : 1u;
    const uint32_t step_y = (h > 16u) ? (h / 16u) : 1u;
    for (uint32_t y = step_y / 2u; y < h; y += step_y) {
        for (uint32_t x = step_x / 2u; x < w; x += step_x) {
            const uint32_t px = pixels[static_cast<size_t>(y) * w + x];
            if ((px >> 24) < 128u) continue;
            const uint32_t r = px & 0xFFu;
            const uint32_t g = (px >> 8) & 0xFFu;
            const uint32_t b = (px >> 16) & 0xFFu;
            const uint32_t hi = (r > g) ? (r > b ? r : b) : (g > b ? g : b);
            const uint32_t lo = (r < g) ? (r < b ? r : b) : (g < b ? g : b);
            const uint32_t chroma = hi - lo;
            if (chroma < 32u || hi < 55u || lo > 215u) continue;
            // Weight vibrant mid-to-bright colors most strongly.
            const uint32_t wt = (chroma * chroma) / 32u + (hi >> 2);
            sum_r += static_cast<uint64_t>(r) * wt;
            sum_g += static_cast<uint64_t>(g) * wt;
            sum_b += static_cast<uint64_t>(b) * wt;
            sum_w += wt;
        }
    }
    if (sum_w < 64u) return fallback;
    uint32_t r = static_cast<uint32_t>(sum_r / sum_w);
    uint32_t g = static_cast<uint32_t>(sum_g / sum_w);
    uint32_t b = static_cast<uint32_t>(sum_b / sum_w);
    // Normalize brightness into a crisp luminous range [195..250] so glow & borders always pop on obsidian glass.
    const uint32_t hi = (r > g) ? (r > b ? r : b) : (g > b ? g : b);
    if (hi > 0u && hi < 220u) {
        const uint32_t scale = (232u * 256u) / hi;
        r = (r * scale) >> 8;
        g = (g * scale) >> 8;
        b = (b * scale) >> 8;
    }
    // Slight saturation lift away from luma
    const int32_t luma = static_cast<int32_t>((r * 77u + g * 150u + b * 29u) >> 8);
    int32_t rr = luma + ((static_cast<int32_t>(r) - luma) * 5) / 4;
    int32_t gg = luma + ((static_cast<int32_t>(g) - luma) * 5) / 4;
    int32_t bb = luma + ((static_cast<int32_t>(b) - luma) * 5) / 4;
    auto clamp_u8 = [](int32_t v) noexcept -> uint8_t {
        return static_cast<uint8_t>(v < 24 ? 24 : (v > 255 ? 255 : v));
    };
    return rgba(clamp_u8(rr), clamp_u8(gg), clamp_u8(bb), 255u);
}

/// Smoothly interpolated 60 Hz RGB color (for adaptive key-art aura & DualSense lightbar).
struct SmoothColor {
    float r = 255.0f;
    float g = 184.0f;
    float b = 56.0f;
    float tr = 255.0f;
    float tg = 184.0f;
    float tb = 56.0f;

    void snap(uint32_t col) noexcept {
        r = tr = static_cast<float>(col & 0xFFu);
        g = tg = static_cast<float>((col >> 8) & 0xFFu);
        b = tb = static_cast<float>((col >> 16) & 0xFFu);
    }

    void set_target(uint32_t col) noexcept {
        tr = static_cast<float>(col & 0xFFu);
        tg = static_cast<float>((col >> 8) & 0xFFu);
        tb = static_cast<float>((col >> 16) & 0xFFu);
    }

    void step_60hz(float rate = 0.14f) noexcept {
        r += (tr - r) * rate;
        g += (tg - g) * rate;
        b += (tb - b) * rate;
    }

    [[nodiscard]] uint32_t to_rgba(uint8_t a = 255u) const noexcept {
        auto c = [](float v) noexcept -> uint8_t {
            if (v < 0.0f) return 0u;
            if (v > 255.0f) return 255u;
            return static_cast<uint8_t>(v + 0.5f);
        };
        return rgba(c(r), c(g), c(b), a);
    }
};

[[nodiscard]] inline float clamp_01(float v) noexcept {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

[[nodiscard]] inline float ease_out_cubic(float t) noexcept {
    const float u = 1.0f - clamp_01(t);
    return 1.0f - u * u * u;
}

[[nodiscard]] inline float ease_in_out_cubic(float t) noexcept {
    const float x = clamp_01(t);
    if (x < 0.5f) {
        return 4.0f * x * x * x;
    }
    const float u = -2.0f * x + 2.0f;
    return 1.0f - (u * u * u) * 0.5f;
}

/// Critically damped 60 Hz UI spring (zero libm, zero heap, trivially copyable).
struct SpringValue {
    float value = 0.0f;
    float target = 0.0f;
    float velocity = 0.0f;

    void snap(float v) noexcept {
        value = v;
        target = v;
        velocity = 0.0f;
    }

    /// Advance by one 1/60s frame. omega in [12..28] gives crisp console snap (default 20 = ~160 ms settle).
    bool step_60hz(float omega = 20.0f) noexcept {
        constexpr float dt = 1.0f / 60.0f;
        const float dx = value - target;
        if (core::fmath::fabs_f(dx) < 0.0005f && core::fmath::fabs_f(velocity) < 0.005f) {
            value = target;
            velocity = 0.0f;
            return false;
        }
        // Semi-implicit critically damped spring: a = -omega^2 * (x - target) - 2*omega * v
        const float accel = -(omega * omega) * dx - (2.0f * omega) * velocity;
        velocity += accel * dt;
        value += velocity * dt;
        return true;
    }
};

}  // namespace p5psp::ui
