#pragma once

#include <bit>
#include <cstdint>

namespace p5psp::core::fmath {

[[nodiscard]] inline uint32_t f32_bits(float v) noexcept {
    return std::bit_cast<uint32_t>(v);
}

[[nodiscard]] inline float f32_from_bits(uint32_t bits) noexcept {
    return std::bit_cast<float>(bits);
}

[[nodiscard]] inline bool is_nan(float v) noexcept {
    const uint32_t b = f32_bits(v);
    return ((b & 0x7F800000u) == 0x7F800000u) && ((b & 0x007FFFFFu) != 0u);
}

[[nodiscard]] inline bool is_inf(float v) noexcept {
    const uint32_t b = f32_bits(v);
    return (b & 0x7FFFFFFFu) == 0x7F800000u;
}

[[nodiscard]] inline bool is_finite(float v) noexcept {
    return (f32_bits(v) & 0x7F800000u) != 0x7F800000u;
}

[[nodiscard]] inline float fabs_f(float v) noexcept {
    return f32_from_bits(f32_bits(v) & 0x7FFFFFFFu);
}

[[nodiscard]] inline float copysign_f(float mag, float sgn) noexcept {
    return f32_from_bits((f32_bits(mag) & 0x7FFFFFFFu) | (f32_bits(sgn) & 0x80000000u));
}

[[nodiscard]] inline float trunc_f(float v) noexcept {
    const uint32_t b = f32_bits(v);
    const int exp = static_cast<int>((b >> 23) & 0xFFu) - 127;
    if (exp >= 23) {
        return v;
    }
    if (exp < 0) {
        return f32_from_bits(b & 0x80000000u);
    }
    const uint32_t frac_mask = 0x007FFFFFu >> exp;
    return f32_from_bits(b & ~frac_mask);
}

[[nodiscard]] inline float floor_f(float v) noexcept {
    if (!is_finite(v)) {
        return v;
    }
    const float t = trunc_f(v);
    if (t > v) {
        return t - 1.0f;
    }
    return t;
}

[[nodiscard]] inline float ceil_f(float v) noexcept {
    if (!is_finite(v)) {
        return v;
    }
    const float t = trunc_f(v);
    if (t < v) {
        return t + 1.0f;
    }
    return t;
}

[[nodiscard]] inline float round_nearest_even_f(float v) noexcept {
    if (!is_finite(v) || fabs_f(v) >= 8388608.0f) {
        return v;
    }
    const float t = trunc_f(v);
    const float diff = fabs_f(v - t);
    if (diff > 0.5f) {
        return v >= 0.0f ? (t + 1.0f) : (t - 1.0f);
    }
    if (diff < 0.5f) {
        return t;
    }
    // Tie: round to even integer magnitude.
    const int64_t ti = static_cast<int64_t>(t);
    if ((ti & 1) != 0) {
        return v >= 0.0f ? (t + 1.0f) : (t - 1.0f);
    }
    return t;
}

[[nodiscard]] inline int32_t float_to_int32_sat(float v, uint32_t rounding_mode) noexcept {
    if (is_nan(v)) {
        return 0x7FFFFFFF;
    }
    float rounded = v;
    switch (rounding_mode & 3u) {
        case 0u:
            rounded = round_nearest_even_f(v);
            break;
        case 1u:
            rounded = trunc_f(v);
            break;
        case 2u:
            rounded = ceil_f(v);
            break;
        case 3u:
            rounded = floor_f(v);
            break;
    }
    if (rounded >= 2147483648.0f) {
        return 0x7FFFFFFF;
    }
    if (rounded < -2147483648.0f) {
        return static_cast<int32_t>(0x80000000u);
    }
    return static_cast<int32_t>(rounded);
}

[[nodiscard]] inline float sqrt_f(float v) noexcept {
    if (is_nan(v) || v < 0.0f) {
        return f32_from_bits(0x7FC00000u);
    }
    if (v == 0.0f) {
        return v;  // Preserve +0.0f / -0.0f.
    }
    if (is_inf(v)) {
        return v;
    }

    // Use double Newton-Raphson seeded from half-exponent approximation for exact float32 rounding.
    const double vd = static_cast<double>(v);
    const uint32_t bits = f32_bits(v);
    const uint32_t guess_bits = (bits + 0x3F800000u) >> 1;
    double x = static_cast<double>(f32_from_bits(guess_bits));
    for (int i = 0; i < 6; ++i) {
        x = 0.5 * (x + vd / x);
    }
    return static_cast<float>(x);
}

[[nodiscard]] inline float exp2_f(float v) noexcept {
    if (is_nan(v)) {
        return v;
    }
    if (v >= 128.0f) {
        return f32_from_bits(0x7F800000u);
    }
    if (v <= -150.0f) {
        return 0.0f;
    }

    const int k = static_cast<int>(floor_f(v));
    const double f = static_cast<double>(v) - static_cast<double>(k);
    // Minimax/Taylor expansion for 2^f = exp(f * ln(2)) on f in [0, 1).
    constexpr double kLn2 = 0.693147180559945309417;
    const double x = f * kLn2;
    double term = 1.0;
    double sum = 1.0;
    for (int n = 1; n <= 9; ++n) {
        term *= x / static_cast<double>(n);
        sum += term;
    }
    const double scale = static_cast<double>(f32_from_bits(static_cast<uint32_t>((k + 127) << 23)));
    if (k < -126) {
        // Handle subnormal range accurately by shifting via two steps.
        const double pow_k1 = static_cast<double>(f32_from_bits(static_cast<uint32_t>((127 + k + 32) << 23)));
        constexpr double kPowNeg32 = 1.0 / 4294967296.0;
        return static_cast<float>((sum * pow_k1) * kPowNeg32);
    }
    return static_cast<float>(sum * scale);
}

[[nodiscard]] inline float log2_f(float v) noexcept {
    if (is_nan(v) || v < 0.0f) {
        return f32_from_bits(0x7FC00000u);
    }
    if (v == 0.0f) {
        return f32_from_bits(0xFF800000u);
    }
    if (is_inf(v)) {
        return v;
    }

    uint32_t b = f32_bits(v);
    int exp = static_cast<int>(b >> 23) - 127;
    if ((b & 0x7F800000u) == 0u) {
        // Normalize subnormal.
        while ((b & 0x00800000u) == 0u) {
            b <<= 1;
            --exp;
        }
    }
    const double m = static_cast<double>(f32_from_bits((b & 0x007FFFFFu) | 0x3F800000u));
    // Shift mantissa into [sqrt(0.5), sqrt(2)] for rapid series convergence.
    double norm = m;
    if (norm > 1.4142135623730950488) {
        norm *= 0.5;
        ++exp;
    }
    const double t = (norm - 1.0) / (norm + 1.0);
    const double t2 = t * t;
    double p = t;
    double ln_norm = 0.0;
    for (int k = 1; k <= 13; k += 2) {
        ln_norm += p / static_cast<double>(k);
        p *= t2;
    }
    constexpr double kTwoOverLn2 = 2.8853900817779268147;
    return static_cast<float>(static_cast<double>(exp) + kTwoOverLn2 * ln_norm);
}

[[nodiscard]] inline float sin_quadrant_unit(double r) noexcept {
    constexpr double kPiOver2 = 1.57079632679489661923;
    const double u = r * kPiOver2;
    const double u2 = u * u;
    double term = u;
    double sum = u;
    for (int n = 1; n <= 5; ++n) {
        const double d = static_cast<double>((2 * n) * (2 * n + 1));
        term *= -u2 / d;
        sum += term;
    }
    return static_cast<float>(sum);
}

[[nodiscard]] inline float cos_quadrant_unit(double r) noexcept {
    constexpr double kPiOver2 = 1.57079632679489661923;
    const double u = r * kPiOver2;
    const double u2 = u * u;
    double term = 1.0;
    double sum = 1.0;
    for (int n = 1; n <= 5; ++n) {
        const double d = static_cast<double>((2 * n - 1) * (2 * n));
        term *= -u2 / d;
        sum += term;
    }
    return static_cast<float>(sum);
}

/// Allegrex VFPU VSIN: input x is in quadrants (1.0f == pi/2 radians == 90 degrees).
[[nodiscard]] inline float vfpu_sin_f(float x) noexcept {
    if (!is_finite(x)) {
        return f32_from_bits(0x7FC00000u);
    }
    const float qf = round_nearest_even_f(x);
    const double r = static_cast<double>(x) - static_cast<double>(qf);
    const int64_t q = static_cast<int64_t>(qf) & 3;
    switch (q) {
        case 0:
            return sin_quadrant_unit(r);
        case 1:
            return cos_quadrant_unit(r);
        case 2:
            return -sin_quadrant_unit(r);
        case 3:
            return -cos_quadrant_unit(r);
        default:
            return 0.0f;
    }
}

/// Allegrex VFPU VCOS: input x is in quadrants (1.0f == pi/2 radians == 90 degrees).
[[nodiscard]] inline float vfpu_cos_f(float x) noexcept {
    if (!is_finite(x)) {
        return f32_from_bits(0x7FC00000u);
    }
    const float qf = round_nearest_even_f(x);
    const double r = static_cast<double>(x) - static_cast<double>(qf);
    const int64_t q = static_cast<int64_t>(qf) & 3;
    switch (q) {
        case 0:
            return cos_quadrant_unit(r);
        case 1:
            return -sin_quadrant_unit(r);
        case 2:
            return -cos_quadrant_unit(r);
        case 3:
            return sin_quadrant_unit(r);
        default:
            return 0.0f;
    }
}

/// Allegrex VFPU VASIN: output is in quadrants (1.0f == pi/2 radians).
[[nodiscard]] inline float vfpu_asin_f(float x) noexcept {
    if (is_nan(x) || fabs_f(x) > 1.0f) {
        return f32_from_bits(0x7FC00000u);
    }
    const double ax = static_cast<double>(fabs_f(x));
    double rad = 0.0;
    if (ax <= 0.5) {
        const double x2 = ax * ax;
        rad = ax;
        double coeff = 1.0;
        double powx = ax;
        for (int n = 1; n <= 14; ++n) {
            coeff *= static_cast<double>(2 * n - 1) / static_cast<double>(2 * n);
            powx *= x2;
            rad += (coeff * powx) / static_cast<double>(2 * n + 1);
        }
    } else {
        const float half_rem = sqrt_f(static_cast<float>(0.5 * (1.0 - ax)));
        const double u = static_cast<double>(half_rem);
        const double u2 = u * u;
        double asin_u = u;
        double coeff = 1.0;
        double powu = u;
        for (int n = 1; n <= 14; ++n) {
            coeff *= static_cast<double>(2 * n - 1) / static_cast<double>(2 * n);
            powu *= u2;
            asin_u += (coeff * powu) / static_cast<double>(2 * n + 1);
        }
        constexpr double kPiOver2 = 1.57079632679489661923;
        rad = kPiOver2 - 2.0 * asin_u;
    }
    constexpr double kTwoOverPi = 0.63661977236758134308;
    const float quad = static_cast<float>(rad * kTwoOverPi);
    return x < 0.0f ? -quad : quad;
}

[[nodiscard]] inline float half_to_float(uint16_t h) noexcept {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t frac = h & 0x03FFu;

    if (exp == 0u) {
        if (frac == 0u) {
            return f32_from_bits(sign);
        }
        // Normalize subnormal binary16.
        uint32_t e = 127u - 14u;
        while ((frac & 0x0400u) == 0u) {
            frac <<= 1;
            --e;
        }
        frac &= 0x03FFu;
        return f32_from_bits(sign | (e << 23) | (frac << 13));
    }
    if (exp == 0x1Fu) {
        return f32_from_bits(sign | 0x7F800000u | (frac << 13));
    }
    return f32_from_bits(sign | ((exp + 112u) << 23) | (frac << 13));
}

[[nodiscard]] inline uint16_t float_to_half(float v) noexcept {
    const uint32_t b = f32_bits(v);
    const uint32_t sign = (b >> 16) & 0x8000u;
    const int exp = static_cast<int>((b >> 23) & 0xFFu) - 127 + 15;
    uint32_t frac = b & 0x007FFFFFu;

    if ((b & 0x7FFFFFFFu) == 0u) {
        return static_cast<uint16_t>(sign);
    }
    if ((b & 0x7F800000u) == 0x7F800000u) {
        const uint16_t nan_payload = (frac != 0u) ? static_cast<uint16_t>((frac >> 13) | 1u) : 0u;
        return static_cast<uint16_t>(sign | 0x7C00u | nan_payload);
    }
    if (exp <= 0) {
        if (exp < -10) {
            return static_cast<uint16_t>(sign);
        }
        frac |= 0x00800000u;
        const int shift = 14 - exp;
        return static_cast<uint16_t>(sign | (frac >> shift));
    }
    if (exp >= 31) {
        return static_cast<uint16_t>(sign | 0x7C00u);
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (frac >> 13));
}

}  // namespace p5psp::core::fmath