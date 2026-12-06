#include "ui/ui_font.hpp"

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

// Coordinate system: y=0.08 top of cap, y=0.35 x-height, y=0.78 baseline, y=0.95 descender.
// Clean modern geometric sans-serif (PlayStation SST / Avant Garde inspired).
void build_ascii_glyph(char ch, GlyphBuilder& g) noexcept {
    constexpr float kTop = 0.12f;
    constexpr float kMid = 0.45f;
    constexpr float kXTop = 0.36f;
    constexpr float kBase = 0.78f;
    constexpr float kDesc = 0.94f;
    constexpr float L = 0.08f;

    g.seg_count = 0;
    g.dot_count = 0;
    g.width_norm = 0.56f;

    switch (ch) {
        case ' ': g.width_norm = 0.28f; break;
        case '!':
            g.width_norm = 0.26f;
            g.line(0.13f, kTop, 0.13f, 0.62f);
            g.dot(0.13f, kBase - 0.02f);
            break;
        case '"':
            g.width_norm = 0.36f;
            g.line(0.12f, kTop, 0.12f, 0.28f);
            g.line(0.24f, kTop, 0.24f, 0.28f);
            break;
        case '#':
            g.width_norm = 0.58f;
            g.line(0.22f, kTop, 0.16f, kBase);
            g.line(0.42f, kTop, 0.36f, kBase);
            g.line(0.08f, 0.36f, 0.50f, 0.36f);
            g.line(0.06f, 0.56f, 0.48f, 0.56f);
            break;
        case '$':
            g.width_norm = 0.56f;
            g.line(0.28f, 0.06f, 0.28f, 0.84f);
            g.arc(0.28f, 0.30f, 0.17f, 0.15f, 180.0f, 350.0f, 8);
            g.arc(0.28f, 0.30f, 0.17f, 0.15f, 90.0f, 180.0f, 5);
            g.arc(0.28f, 0.61f, 0.18f, 0.16f, -90.0f, 170.0f, 10);
            break;
        case '%':
            g.width_norm = 0.68f;
            g.line(0.12f, kBase, 0.56f, kTop);
            g.arc(0.19f, 0.23f, 0.09f, 0.09f, 0.0f, 360.0f, 10);
            g.arc(0.49f, 0.67f, 0.09f, 0.09f, 0.0f, 360.0f, 10);
            break;
        case '&':
            g.width_norm = 0.62f;
            g.arc(0.26f, 0.26f, 0.12f, 0.13f, 130.0f, 410.0f, 10);
            g.line(0.17f, 0.35f, 0.52f, kBase);
            g.arc(0.26f, 0.61f, 0.17f, 0.17f, 35.0f, 225.0f, 10);
            g.line(0.50f, 0.50f, 0.36f, 0.72f);
            break;
        case '\'':
            g.width_norm = 0.22f;
            g.line(0.11f, kTop, 0.11f, 0.28f);
            break;
        case '(':
            g.width_norm = 0.32f;
            g.arc(0.28f, 0.46f, 0.16f, 0.38f, 115.0f, 245.0f, 10);
            break;
        case ')':
            g.width_norm = 0.32f;
            g.arc(0.04f, 0.46f, 0.16f, 0.38f, -65.0f, 65.0f, 10);
            break;
        case '*':
            g.width_norm = 0.44f;
            g.line(0.22f, 0.16f, 0.22f, 0.42f);
            g.line(0.10f, 0.22f, 0.34f, 0.36f);
            g.line(0.34f, 0.22f, 0.10f, 0.36f);
            break;
        case '+':
            g.width_norm = 0.52f;
            g.line(0.26f, 0.28f, 0.26f, 0.64f);
            g.line(0.08f, 0.46f, 0.44f, 0.46f);
            break;
        case ',':
            g.width_norm = 0.26f;
            g.dot(0.13f, kBase - 0.02f);
            g.line(0.14f, kBase, 0.09f, 0.88f);
            break;
        case '-':
            g.width_norm = 0.38f;
            g.line(0.08f, 0.48f, 0.30f, 0.48f);
            break;
        case '.':
            g.width_norm = 0.24f;
            g.dot(0.12f, kBase - 0.02f);
            break;
        case '/':
            g.width_norm = 0.42f;
            g.line(0.08f, kBase + 0.04f, 0.34f, kTop - 0.02f);
            break;
        case '0':
            g.width_norm = 0.56f;
            g.arc(0.28f, kMid, 0.20f, 0.33f, 0.0f, 360.0f, 16);
            break;
        case '1':
            g.width_norm = 0.44f;
            g.line(0.12f, 0.24f, 0.26f, kTop);
            g.line(0.26f, kTop, 0.26f, kBase);
            g.line(0.12f, kBase, 0.38f, kBase);
            break;
        case '2':
            g.width_norm = 0.54f;
            g.arc(0.27f, 0.29f, 0.18f, 0.17f, 190.0f, 395.0f, 10);
            g.line(0.42f, 0.39f, 0.09f, kBase);
            g.line(0.09f, kBase, 0.46f, kBase);
            break;
        case '3':
            g.width_norm = 0.54f;
            g.arc(0.26f, 0.28f, 0.17f, 0.16f, 200.0f, 450.0f, 10);
            g.arc(0.26f, 0.61f, 0.19f, 0.17f, -90.0f, 165.0f, 10);
            break;
        case '4':
            g.width_norm = 0.56f;
            g.line(0.38f, kBase, 0.38f, kTop);
            g.line(0.38f, kTop, 0.08f, 0.56f);
            g.line(0.08f, 0.56f, 0.48f, 0.56f);
            break;
        case '5':
            g.width_norm = 0.54f;
            g.line(0.44f, kTop, 0.12f, kTop);
            g.line(0.12f, kTop, 0.11f, 0.43f);
            g.arc(0.26f, 0.59f, 0.19f, 0.19f, -125.0f, 160.0f, 12);
            break;
        case '6':
            g.width_norm = 0.56f;
            g.arc(0.29f, 0.45f, 0.20f, 0.33f, 180.0f, 330.0f, 8);
            g.arc(0.28f, 0.59f, 0.19f, 0.19f, 0.0f, 360.0f, 14);
            break;
        case '7':
            g.width_norm = 0.52f;
            g.line(0.08f, kTop, 0.44f, kTop);
            g.line(0.44f, kTop, 0.19f, kBase);
            break;
        case '8':
            g.width_norm = 0.56f;
            g.arc(0.28f, 0.28f, 0.16f, 0.16f, 0.0f, 360.0f, 12);
            g.arc(0.28f, 0.61f, 0.19f, 0.17f, 0.0f, 360.0f, 14);
            break;
        case '9':
            g.width_norm = 0.56f;
            g.arc(0.28f, 0.31f, 0.19f, 0.19f, 0.0f, 360.0f, 14);
            g.arc(0.27f, 0.45f, 0.20f, 0.33f, 0.0f, 150.0f, 8);
            break;
        case ':':
            g.width_norm = 0.24f;
            g.dot(0.12f, 0.40f);
            g.dot(0.12f, kBase - 0.02f);
            break;
        case ';':
            g.width_norm = 0.26f;
            g.dot(0.13f, 0.40f);
            g.dot(0.13f, kBase - 0.02f);
            g.line(0.14f, kBase, 0.09f, 0.88f);
            break;
        case '<':
            g.width_norm = 0.50f;
            g.line(0.40f, 0.24f, 0.10f, 0.46f);
            g.line(0.10f, 0.46f, 0.40f, 0.68f);
            break;
        case '=':
            g.width_norm = 0.52f;
            g.line(0.08f, 0.38f, 0.44f, 0.38f);
            g.line(0.08f, 0.56f, 0.44f, 0.56f);
            break;
        case '>':
            g.width_norm = 0.50f;
            g.line(0.10f, 0.24f, 0.40f, 0.46f);
            g.line(0.40f, 0.46f, 0.10f, 0.68f);
            break;
        case '?':
            g.width_norm = 0.50f;
            g.arc(0.25f, 0.27f, 0.16f, 0.15f, 190.0f, 415.0f, 10);
            g.line(0.34f, 0.39f, 0.25f, 0.50f);
            g.line(0.25f, 0.50f, 0.25f, 0.62f);
            g.dot(0.25f, kBase - 0.02f);
            break;
        case '@':
            g.width_norm = 0.74f;
            g.arc(0.37f, 0.47f, 0.28f, 0.31f, 50.0f, 360.0f, 16);
            g.arc(0.37f, 0.48f, 0.14f, 0.15f, 0.0f, 360.0f, 12);
            g.line(0.51f, 0.35f, 0.51f, 0.61f);
            break;
        case 'A':
            g.width_norm = 0.62f;
            g.line(0.07f, kBase, 0.31f, kTop);
            g.line(0.31f, kTop, 0.55f, kBase);
            g.line(0.16f, 0.57f, 0.46f, 0.57f);
            break;
        case 'B':
            g.width_norm = 0.58f;
            g.line(L, kTop, L, kBase);
            g.line(L, kTop, 0.32f, kTop);
            g.line(L, 0.44f, 0.34f, 0.44f);
            g.line(L, kBase, 0.34f, kBase);
            g.arc(0.32f, 0.28f, 0.16f, 0.16f, -90.0f, 90.0f, 8);
            g.arc(0.34f, 0.61f, 0.17f, 0.17f, -90.0f, 90.0f, 8);
            break;
        case 'C':
            g.width_norm = 0.60f;
            g.arc(0.33f, kMid, 0.24f, 0.33f, 42.0f, 318.0f, 14);
            break;
        case 'D':
            g.width_norm = 0.62f;
            g.line(L, kTop, L, kBase);
            g.line(L, kTop, 0.28f, kTop);
            g.line(L, kBase, 0.28f, kBase);
            g.arc(0.28f, kMid, 0.26f, 0.33f, -90.0f, 90.0f, 12);
            break;
        case 'E':
            g.width_norm = 0.52f;
            g.line(L, kTop, L, kBase);
            g.line(L, kTop, 0.45f, kTop);
            g.line(L, kMid, 0.40f, kMid);
            g.line(L, kBase, 0.46f, kBase);
            break;
        case 'F':
            g.width_norm = 0.50f;
            g.line(L, kTop, L, kBase);
            g.line(L, kTop, 0.44f, kTop);
            g.line(L, kMid, 0.38f, kMid);
            break;
        case 'G':
            g.width_norm = 0.64f;
            g.arc(0.34f, kMid, 0.25f, 0.33f, 20.0f, 320.0f, 14);
            g.line(0.57f, 0.48f, 0.57f, 0.72f);
            g.line(0.36f, 0.48f, 0.57f, 0.48f);
            break;
        case 'H':
            g.width_norm = 0.60f;
            g.line(L, kTop, L, kBase);
            g.line(0.52f, kTop, 0.52f, kBase);
            g.line(L, kMid, 0.52f, kMid);
            break;
        case 'I':
            g.width_norm = 0.26f;
            g.line(0.13f, kTop, 0.13f, kBase);
            break;
        case 'J':
            g.width_norm = 0.46f;
            g.line(0.36f, kTop, 0.36f, 0.60f);
            g.arc(0.21f, 0.60f, 0.15f, 0.18f, 0.0f, 165.0f, 8);
            break;
        case 'K':
            g.width_norm = 0.58f;
            g.line(L, kTop, L, kBase);
            g.line(0.50f, kTop, L + 0.02f, 0.48f);
            g.line(0.20f, 0.41f, 0.52f, kBase);
            break;
        case 'L':
            g.width_norm = 0.48f;
            g.line(L, kTop, L, kBase);
            g.line(L, kBase, 0.43f, kBase);
            break;
        case 'M':
            g.width_norm = 0.74f;
            g.line(L, kBase, L, kTop);
            g.line(L, kTop, 0.37f, 0.58f);
            g.line(0.37f, 0.58f, 0.66f, kTop);
            g.line(0.66f, kTop, 0.66f, kBase);
            break;
        case 'N':
            g.width_norm = 0.62f;
            g.line(L, kBase, L, kTop);
            g.line(L, kTop, 0.54f, kBase);
            g.line(0.54f, kBase, 0.54f, kTop);
            break;
        case 'O':
            g.width_norm = 0.66f;
            g.arc(0.33f, kMid, 0.25f, 0.33f, 0.0f, 360.0f, 16);
            break;
        case 'P':
            g.width_norm = 0.56f;
            g.line(L, kTop, L, kBase);
            g.line(L, kTop, 0.31f, kTop);
            g.line(L, 0.49f, 0.31f, 0.49f);
            g.arc(0.31f, 0.305f, 0.18f, 0.185f, -90.0f, 90.0f, 10);
            break;
        case 'Q':
            g.width_norm = 0.66f;
            g.arc(0.33f, kMid, 0.25f, 0.33f, 0.0f, 360.0f, 16);
            g.line(0.41f, 0.62f, 0.59f, 0.83f);
            break;
        case 'R':
            g.width_norm = 0.58f;
            g.line(L, kTop, L, kBase);
            g.line(L, kTop, 0.31f, kTop);
            g.line(L, 0.48f, 0.31f, 0.48f);
            g.arc(0.31f, 0.30f, 0.18f, 0.18f, -90.0f, 90.0f, 10);
            g.line(0.31f, 0.48f, 0.51f, kBase);
            break;
        case 'S':
            g.width_norm = 0.56f;
            g.arc(0.28f, 0.28f, 0.18f, 0.16f, 95.0f, 335.0f, 10);
            g.line(0.24f, 0.44f, 0.32f, 0.45f);
            g.arc(0.28f, 0.61f, 0.19f, 0.17f, -85.0f, 165.0f, 10);
            break;
        case 'T':
            g.width_norm = 0.54f;
            g.line(0.05f, kTop, 0.49f, kTop);
            g.line(0.27f, kTop, 0.27f, kBase);
            break;
        case 'U':
            g.width_norm = 0.60f;
            g.line(L, kTop, L, 0.56f);
            g.line(0.52f, kTop, 0.52f, 0.56f);
            g.arc(0.30f, 0.56f, 0.22f, 0.22f, 0.0f, 180.0f, 10);
            break;
        case 'V':
            g.width_norm = 0.60f;
            g.line(0.06f, kTop, 0.30f, kBase);
            g.line(0.30f, kBase, 0.54f, kTop);
            break;
        case 'W':
            g.width_norm = 0.80f;
            g.line(0.06f, kTop, 0.22f, kBase);
            g.line(0.22f, kBase, 0.40f, 0.34f);
            g.line(0.40f, 0.34f, 0.58f, kBase);
            g.line(0.58f, kBase, 0.74f, kTop);
            break;
        case 'X':
            g.width_norm = 0.56f;
            g.line(0.07f, kTop, 0.49f, kBase);
            g.line(0.49f, kTop, 0.07f, kBase);
            break;
        case 'Y':
            g.width_norm = 0.56f;
            g.line(0.06f, kTop, 0.28f, 0.47f);
            g.line(0.50f, kTop, 0.28f, 0.47f);
            g.line(0.28f, 0.47f, 0.28f, kBase);
            break;
        case 'Z':
            g.width_norm = 0.54f;
            g.line(0.07f, kTop, 0.47f, kTop);
            g.line(0.47f, kTop, 0.07f, kBase);
            g.line(0.07f, kBase, 0.47f, kBase);
            break;
        case '[':
            g.width_norm = 0.32f;
            g.line(0.24f, kTop - 0.02f, 0.11f, kTop - 0.02f);
            g.line(0.11f, kTop - 0.02f, 0.11f, kBase + 0.04f);
            g.line(0.11f, kBase + 0.04f, 0.24f, kBase + 0.04f);
            break;
        case '\\':
            g.width_norm = 0.42f;
            g.line(0.08f, kTop - 0.02f, 0.34f, kBase + 0.04f);
            break;
        case ']':
            g.width_norm = 0.32f;
            g.line(0.08f, kTop - 0.02f, 0.21f, kTop - 0.02f);
            g.line(0.21f, kTop - 0.02f, 0.21f, kBase + 0.04f);
            g.line(0.21f, kBase + 0.04f, 0.08f, kBase + 0.04f);
            break;
        case '^':
            g.width_norm = 0.44f;
            g.line(0.08f, 0.34f, 0.22f, 0.14f);
            g.line(0.22f, 0.14f, 0.36f, 0.34f);
            break;
        case '_':
            g.width_norm = 0.50f;
            g.line(0.05f, 0.86f, 0.45f, 0.86f);
            break;
        case '`':
            g.width_norm = 0.28f;
            g.line(0.10f, 0.12f, 0.19f, 0.24f);
            break;
        case 'a':
            g.width_norm = 0.52f;
            g.arc(0.25f, 0.57f, 0.18f, 0.21f, 0.0f, 360.0f, 14);
            g.line(0.43f, kXTop, 0.43f, kBase);
            break;
        case 'b':
            g.width_norm = 0.54f;
            g.line(0.09f, kTop, 0.09f, kBase);
            g.arc(0.28f, 0.57f, 0.19f, 0.21f, 0.0f, 360.0f, 14);
            break;
        case 'c':
            g.width_norm = 0.48f;
            g.arc(0.26f, 0.57f, 0.19f, 0.21f, 40.0f, 320.0f, 12);
            break;
        case 'd':
            g.width_norm = 0.54f;
            g.line(0.45f, kTop, 0.45f, kBase);
            g.arc(0.26f, 0.57f, 0.19f, 0.21f, 0.0f, 360.0f, 14);
            break;
        case 'e':
            g.width_norm = 0.52f;
            g.arc(0.26f, 0.57f, 0.19f, 0.21f, 35.0f, 360.0f, 14);
            g.line(0.08f, 0.57f, 0.45f, 0.57f);
            break;
        case 'f':
            g.width_norm = 0.34f;
            g.arc(0.26f, 0.22f, 0.10f, 0.10f, 180.0f, 290.0f, 6);
            g.line(0.16f, 0.22f, 0.16f, kBase);
            g.line(0.06f, kXTop, 0.29f, kXTop);
            break;
        case 'g':
            g.width_norm = 0.54f;
            g.arc(0.26f, 0.56f, 0.19f, 0.20f, 0.0f, 360.0f, 14);
            g.line(0.45f, kXTop, 0.45f, 0.80f);
            g.arc(0.27f, 0.80f, 0.18f, 0.14f, 0.0f, 165.0f, 8);
            break;
        case 'h':
            g.width_norm = 0.52f;
            g.line(0.09f, kTop, 0.09f, kBase);
            g.arc(0.26f, 0.52f, 0.17f, 0.16f, 180.0f, 360.0f, 8);
            g.line(0.43f, 0.52f, 0.43f, kBase);
            break;
        case 'i':
            g.width_norm = 0.24f;
            g.dot(0.12f, 0.18f);
            g.line(0.12f, kXTop, 0.12f, kBase);
            break;
        case 'j':
            g.width_norm = 0.28f;
            g.dot(0.17f, 0.18f);
            g.line(0.17f, kXTop, 0.17f, 0.82f);
            g.arc(0.07f, 0.82f, 0.10f, 0.12f, 0.0f, 130.0f, 6);
            break;
        case 'k':
            g.width_norm = 0.48f;
            g.line(0.09f, kTop, 0.09f, kBase);
            g.line(0.41f, kXTop, 0.11f, 0.59f);
            g.line(0.21f, 0.52f, 0.42f, kBase);
            break;
        case 'l':
            g.width_norm = 0.24f;
            g.line(0.12f, kTop, 0.12f, kBase);
            break;
        case 'm':
            g.width_norm = 0.76f;
            g.line(0.08f, kXTop, 0.08f, kBase);
            g.arc(0.23f, 0.51f, 0.15f, 0.15f, 180.0f, 360.0f, 8);
            g.line(0.38f, 0.51f, 0.38f, kBase);
            g.arc(0.53f, 0.51f, 0.15f, 0.15f, 180.0f, 360.0f, 8);
            g.line(0.68f, 0.51f, 0.68f, kBase);
            break;
        case 'n':
            g.width_norm = 0.52f;
            g.line(0.09f, kXTop, 0.09f, kBase);
            g.arc(0.26f, 0.52f, 0.17f, 0.16f, 180.0f, 360.0f, 8);
            g.line(0.43f, 0.52f, 0.43f, kBase);
            break;
        case 'o':
            g.width_norm = 0.54f;
            g.arc(0.27f, 0.57f, 0.19f, 0.21f, 0.0f, 360.0f, 14);
            break;
        case 'p':
            g.width_norm = 0.54f;
            g.line(0.09f, kXTop, 0.09f, kDesc);
            g.arc(0.28f, 0.57f, 0.19f, 0.21f, 0.0f, 360.0f, 14);
            break;
        case 'q':
            g.width_norm = 0.54f;
            g.line(0.45f, kXTop, 0.45f, kDesc);
            g.arc(0.26f, 0.57f, 0.19f, 0.21f, 0.0f, 360.0f, 14);
            break;
        case 'r':
            g.width_norm = 0.34f;
            g.line(0.09f, kXTop, 0.09f, kBase);
            g.arc(0.24f, 0.50f, 0.15f, 0.14f, 180.0f, 290.0f, 6);
            break;
        case 's':
            g.width_norm = 0.46f;
            g.arc(0.23f, 0.46f, 0.14f, 0.10f, 95.0f, 335.0f, 8);
            g.line(0.20f, 0.56f, 0.26f, 0.57f);
            g.arc(0.23f, 0.67f, 0.15f, 0.11f, -85.0f, 165.0f, 8);
            break;
        case 't':
            g.width_norm = 0.34f;
            g.line(0.16f, 0.20f, 0.16f, 0.69f);
            g.arc(0.24f, 0.69f, 0.08f, 0.09f, 85.0f, 180.0f, 5);
            g.line(0.06f, kXTop, 0.28f, kXTop);
            break;
        case 'u':
            g.width_norm = 0.52f;
            g.line(0.09f, kXTop, 0.09f, 0.62f);
            g.arc(0.26f, 0.62f, 0.17f, 0.16f, 0.0f, 180.0f, 8);
            g.line(0.43f, kXTop, 0.43f, kBase);
            break;
        case 'v':
            g.width_norm = 0.50f;
            g.line(0.07f, kXTop, 0.25f, kBase);
            g.line(0.25f, kBase, 0.43f, kXTop);
            break;
        case 'w':
            g.width_norm = 0.70f;
            g.line(0.06f, kXTop, 0.19f, kBase);
            g.line(0.19f, kBase, 0.35f, 0.46f);
            g.line(0.35f, 0.46f, 0.51f, kBase);
            g.line(0.51f, kBase, 0.64f, kXTop);
            break;
        case 'x':
            g.width_norm = 0.48f;
            g.line(0.08f, kXTop, 0.40f, kBase);
            g.line(0.40f, kXTop, 0.08f, kBase);
            break;
        case 'y':
            g.width_norm = 0.50f;
            g.line(0.07f, kXTop, 0.25f, kBase);
            g.line(0.43f, kXTop, 0.17f, kDesc);
            break;
        case 'z':
            g.width_norm = 0.46f;
            g.line(0.08f, kXTop, 0.38f, kXTop);
            g.line(0.38f, kXTop, 0.08f, kBase);
            g.line(0.08f, kBase, 0.38f, kBase);
            break;
        case '{':
            g.width_norm = 0.34f;
            g.arc(0.26f, 0.24f, 0.09f, 0.12f, 180.0f, 270.0f, 5);
            g.line(0.17f, 0.24f, 0.17f, 0.38f);
            g.line(0.17f, 0.38f, 0.09f, 0.46f);
            g.line(0.09f, 0.46f, 0.17f, 0.54f);
            g.line(0.17f, 0.54f, 0.17f, 0.68f);
            g.arc(0.26f, 0.68f, 0.09f, 0.12f, 90.0f, 180.0f, 5);
            break;
        case '|':
            g.width_norm = 0.24f;
            g.line(0.12f, kTop - 0.02f, 0.12f, kBase + 0.08f);
            break;
        case '}':
            g.width_norm = 0.34f;
            g.arc(0.08f, 0.24f, 0.09f, 0.12f, -90.0f, 0.0f, 5);
            g.line(0.17f, 0.24f, 0.17f, 0.38f);
            g.line(0.17f, 0.38f, 0.25f, 0.46f);
            g.line(0.25f, 0.46f, 0.17f, 0.54f);
            g.line(0.17f, 0.54f, 0.17f, 0.68f);
            g.arc(0.08f, 0.68f, 0.09f, 0.12f, 0.0f, 90.0f, 5);
            break;
        case '~':
            g.width_norm = 0.52f;
            g.arc(0.17f, 0.48f, 0.09f, 0.07f, 180.0f, 360.0f, 6);
            g.arc(0.35f, 0.48f, 0.09f, 0.07f, 0.0f, 180.0f, 6);
            break;
        default:
            g.width_norm = 0.46f;
            g.line(0.08f, kTop, 0.38f, kTop);
            g.line(0.38f, kTop, 0.38f, kBase);
            g.line(0.38f, kBase, 0.08f, kBase);
            g.line(0.08f, kBase, 0.08f, kTop);
            break;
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
            // 2x2 rounded grid tiles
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
        default:
            break;
    }
}

// Optical kerning adjustments (negative = tighten pair) scaled by glyph line height.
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
        k = -std::max<int32_t>(1, h / 14);
    } else if ((prev == 'f' && (curr == 'i' || curr == 'l')) ||
               (prev == 'r' && (curr == 'a' || curr == 'o' || curr == 'e'))) {
        k = -std::max<int32_t>(1, h / 22);
    }
    return k;
}

}  // namespace

void UiFontAtlas::bake() noexcept {
    // Multi-weight optical hierarchy: Caption (Regular), Body (Regular), Heading (SemiBold),
    // Hero (Bold), BodyBold (Bold 22px for CTAs/tabs), Display (Extra-Bold 52px for flagship titles).
    constexpr int32_t kHeights[kSizeCount] = {16, 22, 28, 44, 22, 52};
    constexpr float kStrokeRadii[kSizeCount] = {0.84f, 1.08f, 1.66f, 2.58f, 1.48f, 3.12f};

    used_bytes_ = 0u;
    std::memset(metrics_, 0, sizeof(metrics_));

    for (uint32_t si = 0u; si < kSizeCount; ++si) {
        const int32_t h = kHeights[si];
        line_heights_[si] = h;
        const float hf = static_cast<float>(h);
        const float stroke_r = kStrokeRadii[si];

        for (uint32_t gi = 0u; gi < kTotalGlyphs; ++gi) {
            GlyphBuilder b{};
            if (gi < kAsciiCount) {
                build_ascii_glyph(static_cast<char>(kFirstAscii + gi), b);
            } else {
                build_console_icon(static_cast<UiIcon>(gi - kAsciiCount), b);
            }

            const float weight_pad = (stroke_r > 1.35f) ? (stroke_r * 1.15f) : 0.0f;
            const int32_t adv = std::max<int32_t>(3, static_cast<int32_t>(b.width_norm * hf + 1.5f + weight_pad * 0.45f));
            const uint16_t gw = (b.seg_count == 0 && b.dot_count == 0)
                                    ? 0u
                                    : static_cast<uint16_t>(std::max<int32_t>(adv + static_cast<int32_t>(stroke_r * 2.0f) + 2, 4));
            const uint16_t gh = (gw == 0u) ? 0u : static_cast<uint16_t>(h);

            GlyphMetric& m = metrics_[si][gi];
            m.advance = static_cast<int16_t>(adv);
            m.width = gw;
            m.height = gh;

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

            // Scale geometry into pixel coordinates once per glyph.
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
                    // Smooth 1.1px anti-aliased edge ramp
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
    const uint8_t* src = alpha_pool_ + g.offset;
    for (uint16_t py = 0u; py < g.height; ++py) {
        const uint8_t* row = src + static_cast<size_t>(py) * g.width;
        for (uint16_t px = 0u; px < g.width; ++px) {
            const uint8_t ga = row[px];
            if (ga == 0u) continue;
            const uint8_t a = (base_a == 255u)
                                  ? ga
                                  : static_cast<uint8_t>((base_a * static_cast<uint32_t>(ga) + 127u) / 255u);
            canvas.put_pixel_alpha(x + px, y + py, color, a);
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
    uint32_t icon_col = theme::kTextPrimary;
    switch (face_icon) {
        case UiIcon::Cross:    icon_col = theme::kBtnCross; break;
        case UiIcon::Circle:   icon_col = theme::kBtnCircle; break;
        case UiIcon::Square:   icon_col = theme::kBtnSquare; break;
        case UiIcon::Triangle: icon_col = theme::kBtnTriangle; break;
        default: break;
    }
    constexpr int32_t kDia = 26;
    const float cx = static_cast<float>(x) + 13.0f;
    const float cy = static_cast<float>(y) + 8.0f;
    canvas.fill_circle(cx, cy, 13.0f, rgba(16, 19, 28, 232));
    canvas.stroke_rounded_rect(x, y - 5, kDia, kDia, 13, 1, with_alpha(icon_col, 150u));
    const int32_t iw = icon_width(face_icon, FontSize::Caption);
    draw_icon(canvas, x + (kDia - iw) / 2, y, face_icon, FontSize::Caption, icon_col);
    int32_t adv = kDia;
    if (label && label[0] != '\0') {
        draw_text_shadow(canvas, x + kDia + 8, y, label, FontSize::Caption, label_color);
        adv += 8 + measure_text(label, FontSize::Caption) + 22;
    }
    return adv;
}

int32_t UiFontAtlas::measure_keycap_badge(const char* cap_text, const char* label) const noexcept {
    if (!cap_text) return 0;
    const int32_t cw = std::max<int32_t>(28, measure_text(cap_text, FontSize::Caption) + 16);
    if (label && label[0] != '\0') {
        return cw + 8 + measure_text(label, FontSize::Caption) + 22;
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
    const int32_t cw = std::max<int32_t>(28, tw + 16);
    canvas.fill_rounded_rect(x, y - 4, cw, 24, 8, rgba(20, 23, 34, 232));
    canvas.stroke_rounded_rect(x, y - 4, cw, 24, 8, 1, rgba(255, 255, 255, 76));
    draw_text(canvas, x + (cw - tw) / 2, y, cap_text, FontSize::Caption, theme::kTextPrimary);
    int32_t adv = cw;
    if (label && label[0] != '\0') {
        draw_text_shadow(canvas, x + cw + 8, y, label, FontSize::Caption, label_color);
        adv += 8 + measure_text(label, FontSize::Caption) + 22;
    }
    return adv;
}

}  // namespace p5psp::ui
