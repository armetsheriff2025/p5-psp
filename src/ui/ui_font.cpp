#include "ui/ui_font.hpp"
#include "ui/ui_font_baked.hpp"

#include <algorithm>
#include <cstring>

#include "core/cpu/float_math.hpp"

namespace p5psp::ui {

namespace {

constexpr float kDegToQuadrant = 1.0f / 90.0f;  // vfpu_sin_f(1.0f) == sin(90 deg)

struct Seg {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
};

struct Dot {
    float cx = 0.0f;
    float cy = 0.0f;
    float r = 0.0f;
};

struct GlyphBuilder {
    static constexpr int kMaxSegs = 96;
    static constexpr int kMaxDots = 8;

    Seg segs[kMaxSegs]{};
    int seg_count = 0;
    Dot dots[kMaxDots]{};
    int dot_count = 0;
    float width_norm = 0.56f;  // Proportional advance width in units of cap-height

    void line(float x0, float y0, float x1, float y1) noexcept {
        if (seg_count < kMaxSegs) {
            segs[seg_count++] = Seg{x0, y0, x1, y1};
        }
    }

    void dot(float cx, float cy, float r = 0.042f) noexcept {
        if (dot_count < kMaxDots) {
            dots[dot_count++] = Dot{cx, cy, r};
        }
    }

    // Elliptical arc from deg0 to deg1 (0 deg = +X right, 90 deg = +Y down).
    void arc(float cx, float cy, float rx, float ry, float deg0, float deg1, int steps = 10) noexcept {
        if (steps < 2) steps = 2;
        const float step = (deg1 - deg0) / static_cast<float>(steps);
        float prev_x = cx + rx * core::fmath::vfpu_sin_f((deg0 + 90.0f) * kDegToQuadrant);
        float prev_y = cy + ry * core::fmath::vfpu_sin_f(deg0 * kDegToQuadrant);
        for (int i = 1; i <= steps; ++i) {
            const float deg = deg0 + step * static_cast<float>(i);
            const float nx = cx + rx * core::fmath::vfpu_sin_f((deg + 90.0f) * kDegToQuadrant);
            const float ny = cy + ry * core::fmath::vfpu_sin_f(deg * kDegToQuadrant);
            line(prev_x, prev_y, nx, ny);
            prev_x = nx;
            prev_y = ny;
        }
    }
};

[[nodiscard]] inline float dist_to_segment(float px, float py, const Seg& s) noexcept {
    const float vx = s.x1 - s.x0;
    const float vy = s.y1 - s.y0;
    const float wx = px - s.x0;
    const float wy = py - s.y0;
    const float len2 = vx * vx + vy * vy;
    float t = 0.0f;
    if (len2 > 1e-6f) {
        t = (wx * vx + wy * vy) / len2;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
    }
    const float dx = wx - vx * t;
    const float dy = wy - vy * t;
    return core::fmath::sqrt_f(dx * dx + dy * dy);
}

void rle_decode_glyph(const uint8_t* rle_base,
                      size_t rle_total,
                      uint32_t rle_offset,
                      uint8_t* dst,
                      size_t dst_pixels) noexcept {
    size_t si = rle_offset;
    size_t di = 0u;
    while (di < dst_pixels && si < rle_total) {
        const uint8_t b = rle_base[si++];
        if (b == 0u || b == 255u) {
            if (si >= rle_total) break;
            const uint8_t run = rle_base[si++];
            const size_t n = std::min<size_t>(run, dst_pixels - di);
            std::memset(dst + di, b, n);
            di += n;
        } else {
            dst[di++] = b;
        }
    }
    if (di < dst_pixels) {
        std::memset(dst + di, 0, dst_pixels - di);
    }
}

void build_console_icon(UiIcon icon, GlyphBuilder& g) noexcept {
    g.seg_count = 0;
    g.dot_count = 0;
    g.width_norm = 0.84f;

    switch (icon) {
        case UiIcon::Play:
            g.line(0.22f, 0.16f, 0.72f, 0.46f);
            g.line(0.72f, 0.46f, 0.22f, 0.76f);
            g.line(0.22f, 0.76f, 0.22f, 0.16f);
            g.line(0.30f, 0.29f, 0.56f, 0.46f);
            g.line(0.56f, 0.46f, 0.30f, 0.63f);
            g.line(0.30f, 0.63f, 0.30f, 0.29f);
            break;
        case UiIcon::Cross:
            g.line(0.16f, 0.20f, 0.68f, 0.72f);
            g.line(0.68f, 0.20f, 0.16f, 0.72f);
            break;
        case UiIcon::Circle:
            g.arc(0.42f, 0.46f, 0.28f, 0.28f, 0.0f, 360.0f, 16);
            break;
        case UiIcon::Square:
            g.line(0.16f, 0.20f, 0.68f, 0.20f);
            g.line(0.68f, 0.20f, 0.68f, 0.72f);
            g.line(0.68f, 0.72f, 0.16f, 0.72f);
            g.line(0.16f, 0.72f, 0.16f, 0.20f);
            break;
        case UiIcon::Triangle:
            g.line(0.42f, 0.16f, 0.72f, 0.72f);
            g.line(0.72f, 0.72f, 0.12f, 0.72f);
            g.line(0.12f, 0.72f, 0.42f, 0.16f);
            break;
        case UiIcon::Gear:
            g.arc(0.42f, 0.46f, 0.15f, 0.15f, 0.0f, 360.0f, 12);
            g.arc(0.42f, 0.46f, 0.27f, 0.27f, 0.0f, 360.0f, 14);
            for (int k = 0; k < 6; ++k) {
                const float deg = static_cast<float>(k * 60);
                const float dx = core::fmath::vfpu_sin_f((deg + 90.0f) * kDegToQuadrant);
                const float dy = core::fmath::vfpu_sin_f(deg * kDegToQuadrant);
                g.line(0.42f + dx * 0.26f, 0.46f + dy * 0.26f, 0.42f + dx * 0.35f, 0.46f + dy * 0.35f);
            }
            break;
        case UiIcon::Star: {
            float px[10]{}, py[10]{};
            for (int k = 0; k < 10; ++k) {
                const float deg = -90.0f + static_cast<float>(k) * 36.0f;
                const float rad = (k % 2 == 0) ? 0.32f : 0.14f;
                px[k] = 0.42f + rad * core::fmath::vfpu_sin_f((deg + 90.0f) * kDegToQuadrant);
                py[k] = 0.48f + rad * core::fmath::vfpu_sin_f(deg * kDegToQuadrant);
            }
            for (int k = 0; k < 10; ++k) {
                g.line(px[k], py[k], px[(k + 1) % 10], py[(k + 1) % 10]);
            }
            break;
        }
        case UiIcon::Rewind:
            g.arc(0.44f, 0.46f, 0.26f, 0.26f, -155.0f, 130.0f, 14);
            g.line(0.18f, 0.36f, 0.18f, 0.18f);
            g.line(0.18f, 0.36f, 0.36f, 0.36f);
            break;
        case UiIcon::Music:
            g.line(0.30f, 0.66f, 0.30f, 0.22f);
            g.line(0.64f, 0.60f, 0.64f, 0.16f);
            g.line(0.30f, 0.22f, 0.64f, 0.16f);
            g.dot(0.24f, 0.68f, 0.08f);
            g.dot(0.58f, 0.62f, 0.08f);
            break;
        case UiIcon::Globe:
            g.arc(0.42f, 0.46f, 0.29f, 0.29f, 0.0f, 360.0f, 16);
            g.arc(0.42f, 0.46f, 0.14f, 0.29f, 0.0f, 360.0f, 12);
            g.line(0.14f, 0.46f, 0.70f, 0.46f);
            break;
        case UiIcon::Save:
            g.line(0.16f, 0.18f, 0.58f, 0.18f);
            g.line(0.58f, 0.18f, 0.68f, 0.28f);
            g.line(0.68f, 0.28f, 0.68f, 0.74f);
            g.line(0.68f, 0.74f, 0.16f, 0.74f);
            g.line(0.16f, 0.74f, 0.16f, 0.18f);
            g.line(0.28f, 0.18f, 0.28f, 0.38f);
            g.line(0.28f, 0.38f, 0.54f, 0.38f);
            g.line(0.54f, 0.38f, 0.54f, 0.18f);
            g.line(0.28f, 0.54f, 0.56f, 0.54f);
            g.line(0.28f, 0.54f, 0.28f, 0.74f);
            g.line(0.56f, 0.54f, 0.56f, 0.74f);
            break;
        case UiIcon::Power:
            g.arc(0.42f, 0.49f, 0.26f, 0.26f, -52.0f, 232.0f, 14);
            g.line(0.42f, 0.14f, 0.42f, 0.44f);
            break;
        case UiIcon::Grid:
            g.line(0.14f, 0.18f, 0.36f, 0.18f); g.line(0.36f, 0.18f, 0.36f, 0.40f);
            g.line(0.36f, 0.40f, 0.14f, 0.40f); g.line(0.14f, 0.40f, 0.14f, 0.18f);
            g.line(0.48f, 0.18f, 0.70f, 0.18f); g.line(0.70f, 0.18f, 0.70f, 0.40f);
            g.line(0.70f, 0.40f, 0.48f, 0.40f); g.line(0.48f, 0.40f, 0.48f, 0.18f);
            g.line(0.14f, 0.52f, 0.36f, 0.52f); g.line(0.36f, 0.52f, 0.36f, 0.74f);
            g.line(0.36f, 0.74f, 0.14f, 0.74f); g.line(0.14f, 0.74f, 0.14f, 0.52f);
            g.line(0.48f, 0.52f, 0.70f, 0.52f); g.line(0.70f, 0.52f, 0.70f, 0.74f);
            g.line(0.70f, 0.74f, 0.48f, 0.74f); g.line(0.48f, 0.74f, 0.48f, 0.52f);
            break;
        case UiIcon::Clock:
            g.arc(0.42f, 0.46f, 0.29f, 0.29f, 0.0f, 360.0f, 16);
            g.line(0.42f, 0.46f, 0.42f, 0.27f);
            g.line(0.42f, 0.46f, 0.57f, 0.53f);
            break;
        case UiIcon::Camera:
            g.line(0.12f, 0.28f, 0.27f, 0.28f); g.line(0.27f, 0.28f, 0.33f, 0.18f);
            g.line(0.33f, 0.18f, 0.51f, 0.18f); g.line(0.51f, 0.18f, 0.57f, 0.28f);
            g.line(0.57f, 0.28f, 0.72f, 0.28f); g.line(0.72f, 0.28f, 0.72f, 0.72f);
            g.line(0.72f, 0.72f, 0.12f, 0.72f); g.line(0.12f, 0.72f, 0.12f, 0.28f);
            g.arc(0.42f, 0.50f, 0.14f, 0.14f, 0.0f, 360.0f, 12);
            break;
        case UiIcon::Sliders:
            g.line(0.14f, 0.26f, 0.70f, 0.26f); g.dot(0.32f, 0.26f, 0.07f);
            g.line(0.14f, 0.48f, 0.70f, 0.48f); g.dot(0.56f, 0.48f, 0.07f);
            g.line(0.14f, 0.70f, 0.70f, 0.70f); g.dot(0.28f, 0.70f, 0.07f);
            break;
        case UiIcon::Controller:
            g.line(0.22f, 0.28f, 0.62f, 0.28f);
            g.arc(0.22f, 0.48f, 0.14f, 0.20f, 90.0f, 270.0f, 8);
            g.arc(0.62f, 0.48f, 0.14f, 0.20f, -90.0f, 90.0f, 8);
            g.line(0.22f, 0.66f, 0.34f, 0.56f); g.line(0.34f, 0.56f, 0.50f, 0.56f);
            g.line(0.50f, 0.56f, 0.62f, 0.66f);
            g.line(0.20f, 0.46f, 0.30f, 0.46f); g.line(0.25f, 0.41f, 0.25f, 0.51f);
            g.dot(0.58f, 0.42f, 0.045f); g.dot(0.64f, 0.48f, 0.045f);
            break;
        case UiIcon::Folder:
            g.line(0.12f, 0.22f, 0.36f, 0.22f); g.line(0.36f, 0.22f, 0.44f, 0.30f);
            g.line(0.44f, 0.30f, 0.72f, 0.30f); g.line(0.72f, 0.30f, 0.72f, 0.72f);
            g.line(0.72f, 0.72f, 0.12f, 0.72f); g.line(0.12f, 0.72f, 0.12f, 0.22f);
            break;
        case UiIcon::Sparkles:
            g.line(0.42f, 0.14f, 0.42f, 0.78f);
            g.line(0.12f, 0.46f, 0.72f, 0.46f);
            g.line(0.24f, 0.28f, 0.60f, 0.64f);
            g.line(0.60f, 0.28f, 0.24f, 0.64f);
            break;
        case UiIcon::Check:
            g.line(0.16f, 0.48f, 0.34f, 0.68f);
            g.line(0.34f, 0.68f, 0.70f, 0.24f);
            break;
        case UiIcon::ChevronDown:
            g.line(0.18f, 0.34f, 0.42f, 0.60f);
            g.line(0.42f, 0.60f, 0.66f, 0.34f);
            break;
        case UiIcon::ChevronRight:
            g.line(0.30f, 0.22f, 0.56f, 0.46f);
            g.line(0.56f, 0.46f, 0.30f, 0.70f);
            break;
        case UiIcon::Volume:
            g.line(0.14f, 0.38f, 0.28f, 0.38f); g.line(0.28f, 0.38f, 0.44f, 0.22f);
            g.line(0.44f, 0.22f, 0.44f, 0.70f); g.line(0.44f, 0.70f, 0.28f, 0.54f);
            g.line(0.28f, 0.54f, 0.14f, 0.54f); g.line(0.14f, 0.54f, 0.14f, 0.38f);
            g.arc(0.48f, 0.46f, 0.14f, 0.18f, -50.0f, 50.0f, 6);
            g.arc(0.50f, 0.46f, 0.24f, 0.28f, -55.0f, 55.0f, 8);
            break;
        case UiIcon::Heart:
            g.arc(0.30f, 0.34f, 0.14f, 0.14f, 150.0f, 360.0f, 8);
            g.arc(0.54f, 0.34f, 0.14f, 0.14f, 180.0f, 390.0f, 8);
            g.line(0.17f, 0.40f, 0.42f, 0.72f);
            g.line(0.67f, 0.40f, 0.42f, 0.72f);
            break;
        case UiIcon::Trophy:
            g.line(0.24f, 0.18f, 0.60f, 0.18f);
            g.line(0.24f, 0.18f, 0.27f, 0.46f);
            g.line(0.60f, 0.18f, 0.57f, 0.46f);
            g.arc(0.42f, 0.42f, 0.15f, 0.16f, 0.0f, 180.0f, 10);
            g.arc(0.22f, 0.31f, 0.09f, 0.10f, 95.0f, 265.0f, 8);
            g.arc(0.62f, 0.31f, 0.09f, 0.10f, -85.0f, 85.0f, 8);
            g.line(0.42f, 0.58f, 0.42f, 0.72f);
            g.line(0.27f, 0.74f, 0.57f, 0.74f);
            break;
        case UiIcon::Wifi:
            g.arc(0.42f, 0.68f, 0.38f, 0.38f, 224.0f, 316.0f, 12);
            g.arc(0.42f, 0.68f, 0.25f, 0.25f, 222.0f, 318.0f, 10);
            g.arc(0.42f, 0.68f, 0.13f, 0.13f, 220.0f, 320.0f, 8);
            g.dot(0.42f, 0.69f, 0.055f);
            break;
        case UiIcon::Battery:
            g.width_norm = 1.06f;
            g.line(0.10f, 0.26f, 0.84f, 0.26f);
            g.line(0.84f, 0.26f, 0.84f, 0.68f);
            g.line(0.84f, 0.68f, 0.10f, 0.68f);
            g.line(0.10f, 0.68f, 0.10f, 0.26f);
            g.line(0.92f, 0.39f, 0.92f, 0.55f);
            g.line(0.24f, 0.38f, 0.24f, 0.56f);
            g.line(0.44f, 0.38f, 0.44f, 0.56f);
            g.line(0.64f, 0.38f, 0.64f, 0.56f);
            break;
        case UiIcon::Search:
            g.arc(0.38f, 0.42f, 0.22f, 0.22f, 0.0f, 360.0f, 14);
            g.line(0.54f, 0.58f, 0.72f, 0.76f);
            break;
        case UiIcon::User:
            g.arc(0.42f, 0.30f, 0.14f, 0.14f, 0.0f, 360.0f, 12);
            g.arc(0.42f, 0.76f, 0.26f, 0.22f, 195.0f, 345.0f, 12);
            break;
        case UiIcon::OptionsPill:
            g.width_norm = 0.48f;
            g.arc(0.24f, 0.28f, 0.11f, 0.11f, 180.0f, 360.0f, 8);
            g.arc(0.24f, 0.64f, 0.11f, 0.11f, 0.0f, 180.0f, 8);
            g.line(0.13f, 0.28f, 0.13f, 0.64f);
            g.line(0.35f, 0.28f, 0.35f, 0.64f);
            break;
        default:
            break;
    }
}

// Subtle optical kerning adjustments (negative = tighten pair) scaled by glyph line height.
[[nodiscard]] int32_t optical_kern(char prev, char curr, int32_t h) noexcept {
    int32_t k = 0;
    if ((prev == 'A' && (curr == 'V' || curr == 'W' || curr == 'Y' || curr == 'T')) ||
        (prev == 'V' && (curr == 'A' || curr == 'a' || curr == 'o')) ||
        (prev == 'W' && (curr == 'A' || curr == 'a' || curr == 'o')) ||
        (prev == 'Y' && (curr == 'A' || curr == 'a' || curr == 'o')) ||
        (prev == 'T' && (curr == 'A' || curr == 'a' || curr == 'o' || curr == 'e' || curr == 'r')) ||
        (prev == 'L' && (curr == 'T' || curr == 'V' || curr == 'W' || curr == 'Y')) ||
        (prev == 'F' && (curr == 'A' || curr == 'a' || curr == 'o')) ||
        (prev == 'P' && (curr == 'A' || curr == 'a'))) {
        k = -std::max<int32_t>(1, h / 22);
    }
    return k;
}

}  // namespace

void UiFontAtlas::bake() noexcept {
    // TrueType filled multi-weight sans-serif typography (baked in ui_font_baked.hpp) +
    // 30 crisp anti-aliased vector Console OS icons.
    constexpr float kIconStrokeRadii[kSizeCount] = {0.86f, 1.10f, 1.48f, 2.30f, 1.40f, 2.80f};

    used_bytes_ = 0u;
    std::memset(metrics_, 0, sizeof(metrics_));

    for (uint32_t si = 0u; si < kSizeCount; ++si) {
        const int32_t h = baked_font::kLineHeights[si];
        line_heights_[si] = h;

        // 1. Decompress baked TrueType filled ASCII glyphs (32..126) directly into alpha_pool_.
        for (uint32_t gi = 0u; gi < kAsciiCount; ++gi) {
            const auto& bg = baked_font::kGlyphs[si][gi];
            GlyphMetric& m = metrics_[si][gi];
            m.advance = bg.advance;
            m.width = bg.width;
            m.height = bg.height;
            m.bearing_x = bg.bearing_x;
            m.bearing_y = bg.bearing_y;

            const size_t bytes = static_cast<size_t>(bg.width) * static_cast<size_t>(bg.height);
            if (bytes == 0u) {
                m.offset = 0u;
                continue;
            }
            if (used_bytes_ + bytes > kAtlasBytes) {
                m.width = 0u;
                m.height = 0u;
                continue;
            }
            m.offset = used_bytes_;
            rle_decode_glyph(baked_font::kRleData, baked_font::kRleBytes, bg.rle_offset, alpha_pool_ + used_bytes_, bytes);
            used_bytes_ += static_cast<uint32_t>(bytes);
        }

        // 2. Rasterize the 30 crisp PlayStation / Console OS vector icons at matching optical heights.
        const float hf = static_cast<float>(h);
        const float stroke_r = kIconStrokeRadii[si];
        for (uint32_t ii = 0u; ii < kIconCount; ++ii) {
            const uint32_t gi = kAsciiCount + ii;
            GlyphBuilder b{};
            build_console_icon(static_cast<UiIcon>(ii), b);

            const int32_t adv = std::max<int32_t>(4, static_cast<int32_t>(b.width_norm * hf + 1.5f));
            const uint16_t gw = (b.seg_count == 0 && b.dot_count == 0)
                                    ? 0u
                                    : static_cast<uint16_t>(std::max<int32_t>(adv + static_cast<int32_t>(stroke_r * 2.0f) + 2, 4));
            const uint16_t gh = (gw == 0u) ? 0u : static_cast<uint16_t>(h);

            GlyphMetric& m = metrics_[si][gi];
            m.advance = static_cast<int16_t>(adv);
            m.width = gw;
            m.height = gh;
            m.bearing_x = 0;
            m.bearing_y = 0;

            const size_t bytes = static_cast<size_t>(gw) * static_cast<size_t>(gh);
            if (bytes == 0u) {
                m.offset = 0u;
                continue;
            }
            if (used_bytes_ + bytes > kAtlasBytes) {
                m.width = 0u;
                m.height = 0u;
                continue;
            }
            m.offset = used_bytes_;
            uint8_t* dst = alpha_pool_ + used_bytes_;
            used_bytes_ += static_cast<uint32_t>(bytes);

            Seg p_segs[GlyphBuilder::kMaxSegs]{};
            for (int k = 0; k < b.seg_count; ++k) {
                p_segs[k] = Seg{b.segs[k].x0 * hf + 1.0f,
                                b.segs[k].y0 * hf,
                                b.segs[k].x1 * hf + 1.0f,
                                b.segs[k].y1 * hf};
            }
            Dot p_dots[GlyphBuilder::kMaxDots]{};
            for (int k = 0; k < b.dot_count; ++k) {
                p_dots[k] = Dot{b.dots[k].cx * hf + 1.0f,
                                b.dots[k].cy * hf,
                                std::max(b.dots[k].r * hf, stroke_r * 1.15f)};
            }

            for (uint16_t py = 0u; py < gh; ++py) {
                const float fy = static_cast<float>(py) + 0.5f;
                for (uint16_t px = 0u; px < gw; ++px) {
                    const float fx = static_cast<float>(px) + 0.5f;
                    float min_d = 1e6f;
                    for (int k = 0; k < b.seg_count; ++k) {
                        const float d = dist_to_segment(fx, fy, p_segs[k]) - stroke_r;
                        if (d < min_d) min_d = d;
                    }
                    for (int k = 0; k < b.dot_count; ++k) {
                        const float dx = fx - p_dots[k].cx;
                        const float dy = fy - p_dots[k].cy;
                        const float d = core::fmath::sqrt_f(dx * dx + dy * dy) - p_dots[k].r;
                        if (d < min_d) min_d = d;
                    }
                    const float cov = clamp_01((0.55f - min_d) * 0.92f);
                    dst[static_cast<size_t>(py) * gw + px] = static_cast<uint8_t>(cov * 255.0f + 0.5f);
                }
            }
        }
    }
    ready_ = true;
}

int32_t UiFontAtlas::line_height(FontSize size) const noexcept {
    const uint32_t si = std::min<uint32_t>(static_cast<uint32_t>(size), kSizeCount - 1u);
    return line_heights_[si];
}

int32_t UiFontAtlas::measure_text(std::string_view text, FontSize size) const noexcept {
    if (!ready_) return 0;
    const uint32_t si = std::min<uint32_t>(static_cast<uint32_t>(size), kSizeCount - 1u);
    const int32_t lh = line_heights_[si];
    int32_t total = 0;
    char prev = '\0';
    for (char c : text) {
        if (prev != '\0') total += optical_kern(prev, c, lh);
        const uint32_t code = static_cast<uint8_t>(c);
        const uint32_t gi = (code >= kFirstAscii && code < kFirstAscii + kAsciiCount) ? (code - kFirstAscii) : 0u;
        total += metrics_[si][gi].advance;
        prev = c;
    }
    return total;
}

void UiFontAtlas::blit_glyph(UiCanvas& canvas,
                             int32_t x,
                             int32_t y,
                             const GlyphMetric& g,
                             uint32_t color) const noexcept {
    if (g.width == 0u || g.height == 0u) return;
    const uint32_t base_a = color >> 24;
    if (base_a == 0u) return;
    const int32_t gx = x + static_cast<int32_t>(g.bearing_x);
    const int32_t gy = y + static_cast<int32_t>(g.bearing_y);
    const uint8_t* src = alpha_pool_ + g.offset;
    for (uint16_t py = 0u; py < g.height; ++py) {
        const uint8_t* row = src + static_cast<size_t>(py) * g.width;
        for (uint16_t px = 0u; px < g.width; ++px) {
            const uint8_t ga = row[px];
            if (ga == 0u) continue;
            const uint8_t a = (base_a == 255u)
                                  ? ga
                                  : static_cast<uint8_t>((base_a * static_cast<uint32_t>(ga) + 127u) / 255u);
            canvas.put_pixel_alpha(gx + px, gy + py, color, a);
        }
    }
}

void UiFontAtlas::draw_text(UiCanvas& canvas,
                            int32_t x,
                            int32_t y,
                            std::string_view text,
                            FontSize size,
                            uint32_t color) const noexcept {
    if (!ready_) return;
    const uint32_t si = std::min<uint32_t>(static_cast<uint32_t>(size), kSizeCount - 1u);
    const int32_t lh = line_heights_[si];
    int32_t cur_x = x;
    char prev = '\0';
    for (char c : text) {
        if (prev != '\0') cur_x += optical_kern(prev, c, lh);
        const uint32_t code = static_cast<uint8_t>(c);
        const uint32_t gi = (code >= kFirstAscii && code < kFirstAscii + kAsciiCount) ? (code - kFirstAscii) : 0u;
        const GlyphMetric& m = metrics_[si][gi];
        blit_glyph(canvas, cur_x, y, m, color);
        cur_x += m.advance;
        prev = c;
    }
}

void UiFontAtlas::draw_text_shadow(UiCanvas& canvas,
                                   int32_t x,
                                   int32_t y,
                                   std::string_view text,
                                   FontSize size,
                                   uint32_t color,
                                   uint8_t shadow_alpha) const noexcept {
    const uint32_t col_a = color >> 24;
    const uint8_t sa = static_cast<uint8_t>((static_cast<uint32_t>(shadow_alpha) * col_a + 127u) / 255u);
    const int32_t off = (size == FontSize::Hero || size == FontSize::Display) ? 2 : 1;
    draw_text(canvas, x + off, y + off + 1, text, size, rgba(0, 0, 0, sa));
    draw_text(canvas, x, y, text, size, color);
}

void UiFontAtlas::draw_text_ellipsis(UiCanvas& canvas,
                                     int32_t x,
                                     int32_t y,
                                     int32_t max_width,
                                     std::string_view text,
                                     FontSize size,
                                     uint32_t color,
                                     bool shadow) const noexcept {
    if (!ready_ || max_width <= 0) return;
    if (measure_text(text, size) <= max_width) {
        if (shadow) draw_text_shadow(canvas, x, y, text, size, color);
        else draw_text(canvas, x, y, text, size, color);
        return;
    }
    const int32_t dots_w = measure_text("...", size);
    const uint32_t si = std::min<uint32_t>(static_cast<uint32_t>(size), kSizeCount - 1u);
    int32_t w = 0;
    size_t keep = 0u;
    for (size_t i = 0u; i < text.size(); ++i) {
        const uint32_t code = static_cast<uint8_t>(text[i]);
        const uint32_t gi = (code >= kFirstAscii && code < kFirstAscii + kAsciiCount) ? (code - kFirstAscii) : 0u;
        const int32_t adv = metrics_[si][gi].advance;
        if (w + adv + dots_w > max_width) break;
        w += adv;
        keep = i + 1u;
    }
    const std::string_view prefix = text.substr(0u, keep);
    if (shadow) {
        draw_text_shadow(canvas, x, y, prefix, size, color);
        draw_text_shadow(canvas, x + w, y, "...", size, color);
    } else {
        draw_text(canvas, x, y, prefix, size, color);
        draw_text(canvas, x + w, y, "...", size, color);
    }
}

void UiFontAtlas::draw_icon(UiCanvas& canvas,
                            int32_t x,
                            int32_t y,
                            UiIcon icon,
                            FontSize size,
                            uint32_t color) const noexcept {
    if (!ready_) return;
    const uint32_t si = std::min<uint32_t>(static_cast<uint32_t>(size), kSizeCount - 1u);
    const uint32_t ii = static_cast<uint32_t>(icon);
    if (ii >= kIconCount) return;
    blit_glyph(canvas, x, y, metrics_[si][kAsciiCount + ii], color);
}

int32_t UiFontAtlas::icon_width(UiIcon icon, FontSize size) const noexcept {
    if (!ready_) return 0;
    const uint32_t si = std::min<uint32_t>(static_cast<uint32_t>(size), kSizeCount - 1u);
    const uint32_t ii = static_cast<uint32_t>(icon);
    if (ii >= kIconCount) return 0;
    return metrics_[si][kAsciiCount + ii].advance;
}

int32_t UiFontAtlas::draw_face_badge(UiCanvas& canvas,
                                     int32_t x,
                                     int32_t y,
                                     UiIcon face_icon,
                                     const char* label,
                                     uint32_t label_color) const noexcept {
    // Authentic PS5 monochrome white circular face-button badge with crisp dark glyph
    constexpr int32_t kDia = 28;
    const float cx = static_cast<float>(x) + 14.0f;
    const float cy = static_cast<float>(y) + 11.0f;
    canvas.fill_circle(cx, cy, 14.0f, rgba(235, 240, 248, 228));
    const int32_t iw = icon_width(face_icon, FontSize::Caption);
    draw_icon(canvas, x + (kDia - iw) / 2, y + 3, face_icon, FontSize::Caption, rgba(16, 19, 26, 255));
    int32_t adv = kDia;
    if (label && label[0] != '\0') {
        draw_text_shadow(canvas, x + kDia + 10, y + 1, label, FontSize::Body, label_color, 130u);
        adv += 10 + measure_text(label, FontSize::Body) + 34;
    }
    return adv;
}

int32_t UiFontAtlas::draw_options_badge(UiCanvas& canvas,
                                        int32_t x,
                                        int32_t y,
                                        const char* label,
                                        uint32_t label_color) const noexcept {
    // Sleek vertical DualSense Options pill icon (matches PS5 bottom bar)
    constexpr int32_t kPW = 14;
    constexpr int32_t kPH = 26;
    canvas.fill_rounded_rect(x, y - 1, kPW, kPH, 7, rgba(220, 226, 236, 214));
    int32_t adv = kPW;
    if (label && label[0] != '\0') {
        draw_text_shadow(canvas, x + kPW + 12, y + 1, label, FontSize::Body, label_color, 130u);
        adv += 12 + measure_text(label, FontSize::Body) + 34;
    }
    return adv;
}

int32_t UiFontAtlas::measure_keycap_badge(const char* cap_text, const char* label) const noexcept {
    if (!cap_text) return 0;
    const int32_t cw = std::max<int32_t>(30, measure_text(cap_text, FontSize::Caption) + 16);
    if (label && label[0] != '\0') {
        return cw + 10 + measure_text(label, FontSize::Body) + 30;
    }
    return cw;
}

int32_t UiFontAtlas::draw_keycap_badge(UiCanvas& canvas,
                                       int32_t x,
                                       int32_t y,
                                       const char* cap_text,
                                       const char* label,
                                       uint32_t label_color) const noexcept {
    if (!cap_text) return 0;
    const int32_t tw = measure_text(cap_text, FontSize::Caption);
    const int32_t cw = std::max<int32_t>(30, tw + 16);
    canvas.fill_rounded_rect(x, y - 1, cw, 25, 10, rgba(255, 255, 255, 36));
    canvas.stroke_rounded_rect(x, y - 1, cw, 25, 10, 1, rgba(255, 255, 255, 86));
    draw_text(canvas, x + (cw - tw) / 2, y + 3, cap_text, FontSize::Caption, rgba(235, 240, 248, 240));
    int32_t adv = cw;
    if (label && label[0] != '\0') {
        draw_text_shadow(canvas, x + cw + 10, y + 1, label, FontSize::Body, label_color, 130u);
        adv += 10 + measure_text(label, FontSize::Body) + 30;
    }
    return adv;
}

}  // namespace p5psp::ui
