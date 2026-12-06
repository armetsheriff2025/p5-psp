// Clean-room macOS CoreText TrueType -> pre-baked RLE alpha atlas generator for P5PSP UiFontAtlas.
// Compile & run on macOS host:
//   clang++ -std=c++20 -O2 -ObjC++ ps5/tools/bake_font.mm -framework CoreText -framework CoreGraphics -framework CoreFoundation -o /tmp/bake_font && /tmp/bake_font src/ui/ui_font_baked.hpp

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

struct SizeSpec {
    const char* name;
    int32_t line_height;
    float pt_size;
    float weight;  // CoreText kCTFontWeightTrait (-1..+1): 0.0=Regular, 0.23=Medium, 0.30=Semibold, 0.40=Bold
};

static constexpr SizeSpec kSizes[6] = {
    {"Caption",  18, 16.0f, 0.00f},
    {"Body",     24, 21.5f, 0.00f},
    {"Heading",  30, 27.5f, 0.26f},
    {"Hero",     48, 44.0f, 0.32f},
    {"BodyBold", 24, 21.5f, 0.30f},
    {"Display",  60, 56.0f, 0.36f},
};

struct BakedMetric {
    uint32_t rle_offset;
    uint16_t width;
    uint16_t height;
    int8_t bearing_x;
    int8_t bearing_y;
    int16_t advance;
};

static CTFontRef make_ui_font(float pt_size, float weight) {
    // Use macOS System Sans-Serif (SF Pro) with explicit weight trait (visually matches PS5 SST / Inter).
    CTFontRef base = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, pt_size, nullptr);
    if (!base) {
        base = CTFontCreateWithName(CFSTR("Helvetica Neue"), pt_size, nullptr);
    }
    CFNumberRef wnum = CFNumberCreate(kCFAllocatorDefault, kCFNumberFloatType, &weight);
    const void* tkeys[1] = {kCTFontWeightTrait};
    const void* tvals[1] = {wnum};
    CFDictionaryRef traits = CFDictionaryCreate(kCFAllocatorDefault, tkeys, tvals, 1,
                                                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void* akeys[1] = {kCTFontTraitsAttribute};
    const void* avals[1] = {traits};
    CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, akeys, avals, 1,
                                               &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef desc = CTFontDescriptorCreateWithAttributes(attrs);
    CTFontRef weighted = CTFontCreateCopyWithAttributes(base, pt_size, nullptr, desc);

    CFRelease(desc);
    CFRelease(attrs);
    CFRelease(traits);
    CFRelease(wnum);
    if (weighted) {
        CFRelease(base);
        return weighted;
    }
    return base;
}

// Simple fast byte RLE:
// - 0x00, count (1..255): run of `count` transparent (0) pixels
// - 0xFF, count (1..255): run of `count` opaque (255) pixels
// - any other byte b (1..254): literal single pixel alpha value b
static void rle_encode(const uint8_t* pixels, size_t n, std::vector<uint8_t>& out) {
    size_t i = 0;
    while (i < n) {
        const uint8_t v = pixels[i];
        if (v == 0u || v == 255u) {
            size_t run = 1;
            while (i + run < n && pixels[i + run] == v && run < 255) {
                ++run;
            }
            out.push_back(v);
            out.push_back(static_cast<uint8_t>(run));
            i += run;
        } else {
            out.push_back(v);
            ++i;
        }
    }
}

int main(int argc, char** argv) {
    const char* out_path = (argc > 1) ? argv[1] : "src/ui/ui_font_baked.hpp";

    constexpr uint32_t kFirstAscii = 32u;
    constexpr uint32_t kAsciiCount = 95u;
    constexpr int kCanvasW = 128;
    constexpr int kCanvasH = 128;

    std::vector<uint8_t> rle_stream;
    rle_stream.reserve(128 * 1024);
    BakedMetric metrics[6][kAsciiCount]{};

    std::vector<uint8_t> buf(kCanvasW * kCanvasH, 0u);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceGray();
    CGContextRef ctx = CGBitmapContextCreate(buf.data(), kCanvasW, kCanvasH, 8, kCanvasW, cs, kCGImageAlphaNone);
    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetAllowsFontSmoothing(ctx, false);
    CGContextSetShouldSmoothFonts(ctx, false);
    CGContextSetAllowsFontSubpixelPositioning(ctx, true);
    CGContextSetShouldSubpixelPositionFonts(ctx, true);

    size_t raw_total = 0;
    for (int si = 0; si < 6; ++si) {
        const auto& spec = kSizes[si];
        CTFontRef font = make_ui_font(spec.pt_size, spec.weight);
        const CGFloat ascent = CTFontGetAscent(font);
        // Baseline positioned cleanly inside the line_height box (~80% down).
        const int baseline_from_top = static_cast<int>(std::lround(ascent));
        const int pad_x = 16;
        const int pad_top = 16;

        for (uint32_t gi = 0u; gi < kAsciiCount; ++gi) {
            const UniChar uch = static_cast<UniChar>(kFirstAscii + gi);
            CGGlyph glyph = 0;
            bool ok = CTFontGetGlyphsForCharacters(font, &uch, &glyph, 1);
            CGSize adv_sz{};
            if (ok) {
                CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &glyph, &adv_sz, 1);
            }
            const int16_t adv = static_cast<int16_t>(std::max<int>(3, static_cast<int>(std::lround(adv_sz.width))));

            std::memset(buf.data(), 0, buf.size());
            if (ok && uch != ' ') {
                CGContextSetGrayFillColor(ctx, 1.0, 1.0);
                // CoreGraphics origin is bottom-left: y = kCanvasH - (pad_top + baseline_from_top)
                const CGPoint pos = CGPointMake(static_cast<CGFloat>(pad_x),
                                                static_cast<CGFloat>(kCanvasH - (pad_top + baseline_from_top)));
                CTFontDrawGlyphs(font, &glyph, &pos, 1, ctx);
            }

            int min_x = kCanvasW, min_y = kCanvasH, max_x = -1, max_y = -1;
            for (int y = 0; y < kCanvasH; ++y) {
                for (int x = 0; x < kCanvasW; ++x) {
                    if (buf[y * kCanvasW + x] >= 4u) {
                        min_x = std::min(min_x, x);
                        min_y = std::min(min_y, y);
                        max_x = std::max(max_x, x);
                        max_y = std::max(max_y, y);
                    }
                }
            }

            BakedMetric& m = metrics[si][gi];
            m.advance = adv;
            if (max_x < min_x || max_y < min_y) {
                m.rle_offset = 0u;
                m.width = 0u;
                m.height = 0u;
                m.bearing_x = 0;
                m.bearing_y = 0;
            } else {
                const int gw = max_x - min_x + 1;
                const int gh = max_y - min_y + 1;
                m.width = static_cast<uint16_t>(gw);
                m.height = static_cast<uint16_t>(gh);
                m.bearing_x = static_cast<int8_t>(std::clamp(min_x - pad_x, -120, 120));
                m.bearing_y = static_cast<int8_t>(std::clamp(min_y - pad_top, -120, 120));
                m.rle_offset = static_cast<uint32_t>(rle_stream.size());

                std::vector<uint8_t> tight(gw * gh);
                for (int py = 0; py < gh; ++py) {
                    for (int px = 0; px < gw; ++px) {
                        uint8_t a = buf[(min_y + py) * kCanvasW + (min_x + px)];
                        // Subtle gamma boost on AA edges for crisp TV legibility on dark surfaces
                        if (a > 0u && a < 255u) {
                            const float f = std::pow(static_cast<float>(a) / 255.0f, 0.88f);
                            a = static_cast<uint8_t>(std::clamp(std::lround(f * 255.0f), 1L, 254L));
                        }
                        tight[py * gw + px] = a;
                    }
                }
                raw_total += tight.size();
                rle_encode(tight.data(), tight.size(), rle_stream);
            }
        }
        CFRelease(font);
    }

    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);

    FILE* f = std::fopen(out_path, "wb");
    if (!f) {
        std::fprintf(stderr, "Failed to open %s for writing\n", out_path);
        return 1;
    }

    std::fprintf(f, "#pragma once\n");
    std::fprintf(f, "// Auto-generated by ps5/tools/bake_font.mm — TrueType multi-weight filled sans-serif atlas.\n");
    std::fprintf(f, "// Raw pixels: %zu bytes, RLE-compressed: %zu bytes.\n", raw_total, rle_stream.size());
    std::fprintf(f, "#include <cstddef>\n#include <cstdint>\n\n");
    std::fprintf(f, "namespace p5psp::ui::baked_font {\n\n");
    std::fprintf(f, "struct BakedGlyph {\n");
    std::fprintf(f, "    uint32_t rle_offset;\n");
    std::fprintf(f, "    uint16_t width;\n");
    std::fprintf(f, "    uint16_t height;\n");
    std::fprintf(f, "    int8_t bearing_x;\n");
    std::fprintf(f, "    int8_t bearing_y;\n");
    std::fprintf(f, "    int16_t advance;\n");
    std::fprintf(f, "};\n\n");
    std::fprintf(f, "inline constexpr int32_t kLineHeights[6] = {%d, %d, %d, %d, %d, %d};\n\n",
                 kSizes[0].line_height, kSizes[1].line_height, kSizes[2].line_height,
                 kSizes[3].line_height, kSizes[4].line_height, kSizes[5].line_height);
    std::fprintf(f, "inline constexpr BakedGlyph kGlyphs[6][95] = {\n");
    for (int si = 0; si < 6; ++si) {
        std::fprintf(f, "    {\n");
        for (uint32_t gi = 0u; gi < kAsciiCount; ++gi) {
            const auto& m = metrics[si][gi];
            std::fprintf(f, "        {%uu,%uu,%uu,%d,%d,%d},",
                         m.rle_offset, m.width, m.height,
                         static_cast<int>(m.bearing_x), static_cast<int>(m.bearing_y), static_cast<int>(m.advance));
            if ((gi % 4u) == 3u || gi + 1u == kAsciiCount) std::fprintf(f, "\n");
        }
        std::fprintf(f, "    },\n");
    }
    std::fprintf(f, "};\n\n");

    std::fprintf(f, "inline constexpr size_t kRleBytes = %zuu;\n", rle_stream.size());
    std::fprintf(f, "inline constexpr uint8_t kRleData[%zuu] = {\n", rle_stream.size());
    for (size_t i = 0; i < rle_stream.size(); ++i) {
        if ((i % 24u) == 0u) std::fprintf(f, "    ");
        std::fprintf(f, "%u,", static_cast<unsigned>(rle_stream[i]));
        if ((i % 24u) == 23u || i + 1u == rle_stream.size()) std::fprintf(f, "\n");
    }
    std::fprintf(f, "};\n\n");
    std::fprintf(f, "}  // namespace p5psp::ui::baked_font\n");
    std::fclose(f);

    std::printf("Baked TrueType atlas -> %s (raw=%zu bytes, rle=%zu bytes)\n",
                out_path, raw_total, rle_stream.size());
    return 0;
}
