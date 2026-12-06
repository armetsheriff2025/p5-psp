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

/// P5PSP Custom Console OS — Obsidian & Liquid Amber/Cyan canonical color tokens.
namespace theme {
inline constexpr uint32_t kBgAbyss       = rgba(7, 8, 13, 255);      // Pure matte obsidian
inline constexpr uint32_t kBgDeep        = rgba(14, 16, 24, 255);    // Brushed slate-obsidian
inline constexpr uint32_t kObsidianDock  = rgba(11, 13, 20, 224);    // Floating bottom dock tray (88%)
inline constexpr uint32_t kGlassSurface  = rgba(15, 17, 26, 214);    // Smoked obsidian glass (84%)
inline constexpr uint32_t kGlassElevated = rgba(24, 27, 39, 234);    // Elevated titanium glass (92%)
inline constexpr uint32_t kGlassFocus    = rgba(42, 34, 22, 238);    // Warm amber-lit obsidian focus
inline constexpr uint32_t kGlassBorder   = rgba(255, 255, 255, 32);  // Subtle specular hairline
inline constexpr uint32_t kSpecularTop   = rgba(255, 248, 230, 52);  // Warm top-edge highlight
inline constexpr uint32_t kAccentAmber   = rgba(255, 184, 56, 255);  // Molten liquid amber (primary)
inline constexpr uint32_t kAccentGold    = rgba(255, 212, 112, 255); // Bright liquid gold crest
inline constexpr uint32_t kAccentCyan    = rgba(56, 217, 245, 255);  // Electric RDNA2 cyan (secondary)
inline constexpr uint32_t kAccentPsBlue  = rgba(56, 217, 245, 255);  // Alias -> Electric RDNA2 cyan
inline constexpr uint32_t kAccentEmerald = rgba(68, 224, 152, 255);  // Verified / Save OK emerald
inline constexpr uint32_t kAccentViolet  = rgba(168, 122, 255, 255); // Audio / Multiplayer violet
inline constexpr uint32_t kAccentRose    = rgba(245, 86, 108, 255);  // Error / warning rose
inline constexpr uint32_t kTextPrimary   = rgba(247, 248, 252, 255); // Alabaster white
inline constexpr uint32_t kTextSecondary = rgba(176, 184, 200, 255); // Warm silver-grey
inline constexpr uint32_t kTextMuted     = rgba(112, 120, 138, 255); // Muted graphite
}  // namespace theme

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
