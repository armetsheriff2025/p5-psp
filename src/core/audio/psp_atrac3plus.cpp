#include "core/audio/psp_atrac3plus.hpp"
#include "core/audio/psp_atrac3plus_tables.hpp"
#include "core/cpu/float_math.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

namespace p5psp::audio {

namespace {

using namespace atrac3p_tables;

constexpr int32_t kPowerCompOff = 15;
constexpr uint32_t kVlcPoolSize = 160000u;

struct VlcEntry {
    uint8_t sym = 0u;
    uint8_t len = 0u;
};

struct VlcTable {
    const VlcEntry* entries = nullptr;
    uint32_t bits = 0u;
};

// Static canonical Huffman pool + DSP tables (initialized once, zero heap allocation).
bool g_static_ready = false;
VlcEntry g_vlc_pool[kVlcPoolSize]{};
VlcTable g_wl_vlc[4]{};
VlcTable g_ct_vlc[4]{};
VlcTable g_sf_vlc[8]{};
VlcTable g_spec_vlc[112]{};
VlcTable g_gain_vlc[11]{};
VlcTable g_tone_vlc[7]{};

float g_sine_table[2048]{};
float g_hann_window[256]{};
float g_amp_sf_tab[64]{};
float g_sine_win_128[128]{};
float g_sine_win_64[64]{};
float g_gain_tab1[16]{};
float g_gain_tab2[31]{};

// Precomputed twiddles for 128-pt DCT-IV (via 64-pt radix-2 FFT) and 16-pt IPQF DCT-IV.
float g_dct128_cos[64]{};
float g_dct128_sin[64]{};
float g_fft64_cos[32]{};
float g_fft64_sin[32]{};
uint8_t g_bitrev64[64]{};
float g_ipqf_dct16[16][16]{};

[[nodiscard]] inline int32_t sign_extend(uint32_t val, uint32_t bits) noexcept {
    const uint32_t shift = 32u - bits;
    return static_cast<int32_t>(val << shift) >> shift;
}

[[nodiscard]] inline uint32_t zero_extend(uint32_t val, uint32_t bits) noexcept {
    return val & ((1u << bits) - 1u);
}

[[nodiscard]] inline int32_t floor_log2(int32_t v) noexcept {
    if (v <= 0) return 0;
    return 31 - static_cast<int32_t>(std::countl_zero(static_cast<uint32_t>(v)));
}

class BitReader {
public:
    BitReader(const uint8_t* data, uint32_t size_bytes) noexcept
        : data_(data), total_bits_(size_bytes * 8u), pos_(0u) {}

    [[nodiscard]] uint32_t bits_left() const noexcept {
        return (pos_ < total_bits_) ? (total_bits_ - pos_) : 0u;
    }

    [[nodiscard]] uint32_t peek(uint32_t n) const noexcept {
        if (n == 0u) return 0u;
        uint32_t byte_pos = pos_ >> 3;
        const uint32_t bit_off = pos_ & 7u;
        const uint32_t total_bytes = total_bits_ >> 3;
        uint32_t acc = 0u;
        for (uint32_t i = 0u; i < 4u; ++i) {
            acc <<= 8;
            if (byte_pos + i < total_bytes) {
                acc |= data_[byte_pos + i];
            }
        }
        acc <<= bit_off;
        return acc >> (32u - n);
    }

    void skip(uint32_t n) noexcept {
        pos_ += n;
    }

    [[nodiscard]] uint32_t get_bits(uint32_t n) noexcept {
        if (n == 0u) return 0u;
        const uint32_t v = peek(n);
        pos_ += n;
        return v;
    }

    [[nodiscard]] uint32_t get_bit() noexcept {
        if (pos_ >= total_bits_) {
            ++pos_;
            return 0u;
        }
        const uint32_t b = (data_[pos_ >> 3] >> (7u - (pos_ & 7u))) & 1u;
        ++pos_;
        return b;
    }

    [[nodiscard]] int32_t get_vlc(const VlcTable& vlc) noexcept {
        const uint32_t idx = peek(vlc.bits);
        const VlcEntry e = vlc.entries[idx];
        pos_ += e.len ? e.len : 1u;
        return static_cast<int32_t>(e.sym);
    }

private:
    const uint8_t* data_ = nullptr;
    uint32_t total_bits_ = 0u;
    uint32_t pos_ = 0u;
};

template <typename CountT>
void build_canonical_vlc(const CountT counts[12],
                         const uint8_t*& xlat,
                         uint32_t& pool_off,
                         VlcTable& out_vlc) noexcept {
    uint8_t lens[256]{};
    uint32_t sym_count = 0u;
    uint32_t max_len = 1u;
    for (uint32_t b = 1u; b <= 12u; ++b) {
        const uint32_t c = static_cast<uint32_t>(counts[b - 1u]);
        for (uint32_t k = 0u; k < c && sym_count < 256u; ++k) {
            lens[sym_count++] = static_cast<uint8_t>(b);
            max_len = b;
        }
    }

    const uint32_t table_size = 1u << max_len;
    if (pool_off + table_size > kVlcPoolSize) {
        out_vlc.entries = g_vlc_pool;
        out_vlc.bits = 1u;
        xlat += sym_count;
        return;
    }

    VlcEntry* tbl = &g_vlc_pool[pool_off];
    for (uint32_t i = 0u; i < table_size; ++i) {
        tbl[i] = VlcEntry{0u, 1u};
    }

    uint32_t code = 0u;
    uint32_t sym_idx = 0u;
    for (uint32_t len = 1u; len <= max_len; ++len) {
        while (sym_idx < sym_count && lens[sym_idx] == len) {
            const uint8_t sym = xlat[sym_idx++];
            const uint32_t shift = max_len - len;
            const uint32_t base = code << shift;
            const uint32_t rep = 1u << shift;
            for (uint32_t r = 0u; r < rep && (base + r) < table_size; ++r) {
                tbl[base + r] = VlcEntry{sym, static_cast<uint8_t>(len)};
            }
            ++code;
        }
        code <<= 1;
    }

    out_vlc.entries = tbl;
    out_vlc.bits = max_len;
    pool_off += table_size;
    xlat += sym_count;
}

void init_all_static_tables() noexcept {
    if (g_static_ready) return;

    uint32_t pool_off = 0u;

    const uint8_t* xlat = kWlCtXlats;
    for (uint32_t i = 0u; i < 4u; ++i) {
        build_canonical_vlc(kWlCbs[i], xlat, pool_off, g_wl_vlc[i]);
        build_canonical_vlc(kCtCbs[i], xlat, pool_off, g_ct_vlc[i]);
    }

    xlat = kSfXlats;
    for (uint32_t i = 0u; i < 8u; ++i) {
        build_canonical_vlc(kSfCbs[i], xlat, pool_off, g_sf_vlc[i]);
    }

    xlat = kSpectraXlats;
    for (uint32_t i = 0u; i < 112u; ++i) {
        if (kSpectraCbs[i][0] >= 0) {
            build_canonical_vlc(kSpectraCbs[i], xlat, pool_off, g_spec_vlc[i]);
        } else {
            g_spec_vlc[i] = g_spec_vlc[static_cast<uint32_t>(-kSpectraCbs[i][0])];
        }
    }

    xlat = kGainXlats;
    for (uint32_t i = 0u; i < 11u; ++i) {
        build_canonical_vlc(kGainCbs[i], xlat, pool_off, g_gain_vlc[i]);
    }

    xlat = kToneXlats;
    for (uint32_t i = 0u; i < 7u; ++i) {
        build_canonical_vlc(kToneCbs[i], xlat, pool_off, g_tone_vlc[i]);
    }

    // DSP tables via core::fmath (vfpu_sin_f / vfpu_cos_f take quadrants: 1.0f == pi/2)
    for (uint32_t i = 0u; i < 2048u; ++i) {
        g_sine_table[i] = core::fmath::vfpu_sin_f(static_cast<float>(i) * (4.0f / 2048.0f));
    }
    for (uint32_t i = 0u; i < 256u; ++i) {
        g_hann_window[i] = (1.0f - core::fmath::vfpu_cos_f(static_cast<float>(i) * (4.0f / 256.0f))) * 0.5f;
    }
    for (int32_t i = 0; i < 64; ++i) {
        g_amp_sf_tab[i] = core::fmath::exp2_f(static_cast<float>(i - 3) * 0.25f);
    }
    for (uint32_t i = 0u; i < 128u; ++i) {
        g_sine_win_128[i] = core::fmath::vfpu_sin_f((static_cast<float>(i) + 0.5f) * (1.0f / 128.0f));
    }
    for (uint32_t i = 0u; i < 64u; ++i) {
        g_sine_win_64[i] = core::fmath::vfpu_sin_f((static_cast<float>(i) + 0.5f) * (1.0f / 64.0f));
    }

    // Gain compensation tables (id2exp_offset = 6, loc_scale = 2, loc_size = 4)
    for (int32_t i = 0; i < 16; ++i) {
        g_gain_tab1[i] = core::fmath::exp2_f(static_cast<float>(6 - i));
    }
    for (int32_t i = -15; i < 16; ++i) {
        g_gain_tab2[i + 15] = core::fmath::exp2_f(-0.25f * static_cast<float>(i));
    }

    // 128-pt DCT-IV twiddles: angle = (pi / 128) * (j + 0.125) -> quadrants = (j + 0.125) / 64.0
    for (uint32_t j = 0u; j < 64u; ++j) {
        const float q = (static_cast<float>(j) + 0.125f) * (1.0f / 64.0f);
        g_dct128_cos[j] = core::fmath::vfpu_cos_f(q);
        g_dct128_sin[j] = core::fmath::vfpu_sin_f(q);
    }
    // 64-pt radix-2 FFT twiddles: W_64^k = exp(-i * 2*pi*k/64) -> quadrants = k / 16.0
    for (uint32_t k = 0u; k < 32u; ++k) {
        const float q = static_cast<float>(k) * (1.0f / 16.0f);
        g_fft64_cos[k] = core::fmath::vfpu_cos_f(q);
        g_fft64_sin[k] = core::fmath::vfpu_sin_f(q);
    }
    for (uint32_t i = 0u; i < 64u; ++i) {
        uint32_t r = 0u;
        for (uint32_t b = 0u; b < 6u; ++b) {
            r = (r << 1) | ((i >> b) & 1u);
        }
        g_bitrev64[i] = static_cast<uint8_t>(r);
    }

    // 16-pt half-IMDCT (reversed DCT-IV) matrix for IPQF, scale = 32.0 / 32768.0:
    //   out[n] = scale * sum_{k=0..15} in[k] * cos(pi/16 * (15.5 - n) * (k + 0.5))
    constexpr float kIpqfScale = 32.0f / 32768.0f;
    for (uint32_t n = 0u; n < 16u; ++n) {
        for (uint32_t k = 0u; k < 16u; ++k) {
            const float q = ((15.5f - static_cast<float>(n)) * (static_cast<float>(k) + 0.5f)) * (1.0f / 8.0f);
            g_ipqf_dct16[n][k] = kIpqfScale * core::fmath::vfpu_cos_f(q);
        }
    }

    g_static_ready = true;
}

/// Fast 128-point full IMDCT (scale = -1.0f) -> 256 real samples using 64-pt radix-2 FFT.
void imdct_128_full(const float in[128], float out[256]) noexcept {
    float re[64];
    float im[64];

    // Step 1: Pack & pre-twiddle (x[2j] + i*x[127-2j]) * exp(-i*pi/128*(j+1/8)), store bit-reversed.
    for (uint32_t j = 0u; j < 64u; ++j) {
        const float xr = in[2u * j];
        const float xi = in[127u - 2u * j];
        const float c = g_dct128_cos[j];
        const float s = g_dct128_sin[j];
        const uint32_t idx = g_bitrev64[j];
        re[idx] = xr * c + xi * s;
        im[idx] = xi * c - xr * s;
    }

    // Step 2: 64-point in-place radix-2 DIT FFT (exp(-i*2*pi*k/len))
    for (uint32_t half = 1u; half < 64u; half <<= 1) {
        const uint32_t step = half << 1;
        const uint32_t tw_step = 32u / half;
        for (uint32_t base = 0u; base < 64u; base += step) {
            uint32_t tw = 0u;
            for (uint32_t k = 0u; k < half; ++k) {
                const float wr = g_fft64_cos[tw];
                const float wi = -g_fft64_sin[tw];
                tw += tw_step;
                const uint32_t i0 = base + k;
                const uint32_t i1 = i0 + half;
                const float tr = re[i1] * wr - im[i1] * wi;
                const float ti = re[i1] * wi + im[i1] * wr;
                re[i1] = re[i0] - tr;
                im[i1] = im[i0] - ti;
                re[i0] += tr;
                im[i0] += ti;
            }
        }
    }

    // Step 3: Post-twiddle -> 128-pt DCT-IV C[0..127]
    float c_out[128];
    for (uint32_t r = 0u; r < 64u; ++r) {
        const float c = g_dct128_cos[r];
        const float s = g_dct128_sin[r];
        const float vr = re[r];
        const float vi = im[r];
        c_out[2u * r] = vr * c + vi * s;
        c_out[127u - 2u * r] = -(vi * c - vr * s);
    }

    // Step 4: Expand DCT-IV C[0..127] to 256-sample full IMDCT:
    //   out[n] = +sum_{k=0..127} X[k] * cos(pi/128 * (n + 64.5) * (k + 0.5))
    for (uint32_t n = 0u; n < 64u; ++n) {
        out[n] = c_out[64u + n];
    }
    for (uint32_t n = 64u; n < 192u; ++n) {
        out[n] = -c_out[191u - n];
    }
    for (uint32_t n = 192u; n < 256u; ++n) {
        out[n] = -c_out[n - 192u];
    }
}

void unpack_vq_shape(int32_t start_val, const int8_t* shape_vec, int32_t* dst, int32_t num_values) noexcept {
    if (num_values <= 0) return;
    dst[0] = start_val;
    if (num_values > 1) dst[1] = start_val;
    if (num_values > 2) dst[2] = start_val;
    for (int32_t i = 3; i < num_values; ++i) {
        dst[i] = start_val - shape_vec[kQuNumToSeg[i] - 1u];
    }
}

int32_t get_subband_flags(BitReader& br, uint8_t* out, int32_t num_flags) noexcept {
    std::memset(out, 0, static_cast<size_t>(num_flags));
    const int32_t result = static_cast<int32_t>(br.get_bit());
    if (result) {
        if (br.get_bit()) {
            for (int32_t i = 0; i < num_flags; ++i) {
                out[i] = static_cast<uint8_t>(br.get_bit());
            }
        } else {
            std::memset(out, 1, static_cast<size_t>(num_flags));
        }
    }
    return result;
}

void apply_gain_compensation(const float* in,
                             float* prev,
                             const Atrac3pDecoder::GainInfo& gc_now,
                             const Atrac3pDecoder::GainInfo& gc_next,
                             float* out) noexcept {
    constexpr int32_t kNumSamples = 128;
    constexpr int32_t kLocScale = 2;
    constexpr int32_t kLocSize = 4;
    constexpr int32_t kId2ExpOffset = 6;

    const float gc_scale = (gc_next.num_points > 0) ? g_gain_tab1[gc_next.lev_code[0] & 15] : 1.0f;

    if (gc_now.num_points <= 0) {
        for (int32_t pos = 0; pos < kNumSamples; ++pos) {
            out[pos] = in[pos] * gc_scale + prev[pos];
        }
    } else {
        int32_t pos = 0;
        for (int32_t i = 0; i < gc_now.num_points; ++i) {
            const int32_t lastpos = std::min(kNumSamples, gc_now.loc_code[i] << kLocScale);
            float lev = g_gain_tab1[gc_now.lev_code[i] & 15];
            const int32_t next_lev = (i + 1 < gc_now.num_points) ? gc_now.lev_code[i + 1] : kId2ExpOffset;
            const int32_t diff_idx = std::clamp(next_lev - gc_now.lev_code[i] + 15, 0, 30);
            const float gain_inc = g_gain_tab2[diff_idx];

            for (; pos < lastpos; ++pos) {
                out[pos] = (in[pos] * gc_scale + prev[pos]) * lev;
            }
            const int32_t ramp_end = std::min(kNumSamples, lastpos + kLocSize);
            for (; pos < ramp_end; ++pos) {
                out[pos] = (in[pos] * gc_scale + prev[pos]) * lev;
                lev *= gain_inc;
            }
        }
        for (; pos < kNumSamples; ++pos) {
            out[pos] = in[pos] * gc_scale + prev[pos];
        }
    }

    std::memcpy(prev, &in[kNumSamples], static_cast<size_t>(kNumSamples) * sizeof(float));
}

void synthesize_waves(const Atrac3pDecoder::WaveSynthParams& synth_param,
                      const Atrac3pDecoder::WavesData& waves_info,
                      const Atrac3pDecoder::WaveEnvelope& env,
                      bool invert_phase,
                      int32_t reg_offset,
                      float out[128]) noexcept {
    for (int32_t wn = 0; wn < waves_info.num_wavs; ++wn) {
        const int32_t idx = waves_info.start_index + wn;
        if (idx < 0 || idx >= 48) break;
        const auto& wp = synth_param.waves[idx];
        const float amp = g_amp_sf_tab[wp.amp_sf & 63] *
            (!synth_param.amplitude_mode ? (static_cast<float>(wp.amp_index + 1) / 15.13f) : 1.0f);
        const int32_t inc = wp.freq_index;
        int32_t pos = (((wp.phase_index & 0x1F) << 6) - (reg_offset ^ 128) * inc) & 2047;
        for (int32_t i = 0; i < 128; ++i) {
            out[i] += g_sine_table[pos] * amp;
            pos = (pos + inc) & 2047;
        }
    }

    if (invert_phase) {
        for (int32_t i = 0; i < 128; ++i) {
            out[i] = -out[i];
        }
    }

    if (env.has_start_point) {
        const int32_t pos = (env.start_pos << 2) - reg_offset;
        if (pos > 0 && pos <= 128) {
            std::memset(out, 0, static_cast<size_t>(pos) * sizeof(float));
            if (!env.has_stop_point || env.start_pos != env.stop_pos) {
                if (pos + 0 < 128) out[pos + 0] *= g_hann_window[0];
                if (pos + 1 < 128) out[pos + 1] *= g_hann_window[32];
                if (pos + 2 < 128) out[pos + 2] *= g_hann_window[64];
                if (pos + 3 < 128) out[pos + 3] *= g_hann_window[96];
            }
        }
    }

    if (env.has_stop_point) {
        const int32_t pos = ((env.stop_pos + 1) << 2) - reg_offset;
        if (pos > 0 && pos <= 128) {
            if (pos >= 4) out[pos - 4] *= g_hann_window[96];
            if (pos >= 3) out[pos - 3] *= g_hann_window[64];
            if (pos >= 2) out[pos - 2] *= g_hann_window[32];
            if (pos >= 1) out[pos - 1] *= g_hann_window[0];
            if (pos < 128) {
                std::memset(&out[pos], 0, static_cast<size_t>(128 - pos) * sizeof(float));
            }
        }
    }
}

void run_ipqf(Atrac3pDecoder::IpqfHistory& hist, const float in[2048], float out[2048]) noexcept {
    static constexpr int32_t kMod23[26] = {
        23, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
        12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 0
    };

    std::memset(out, 0, 2048u * sizeof(float));
    float idct_in[16];
    float idct_out[16];

    for (uint32_t s = 0u; s < 128u; ++s) {
        for (uint32_t sb = 0u; sb < 16u; ++sb) {
            idct_in[sb] = in[sb * 128u + s];
        }
        for (uint32_t n = 0u; n < 16u; ++n) {
            float sum = 0.0f;
            const float* row = g_ipqf_dct16[n];
            for (uint32_t k = 0u; k < 16u; ++k) {
                sum += row[k] * idct_in[k];
            }
            idct_out[n] = sum;
        }

        for (uint32_t i = 0u; i < 8u; ++i) {
            hist.buf1[hist.pos][i] = idct_out[i + 8u];
            hist.buf2[hist.pos][i] = idct_out[7u - i];
        }

        int32_t pos_now = hist.pos;
        int32_t pos_next = kMod23[pos_now + 2];
        float* dst = &out[s * 16u];

        for (uint32_t t = 0u; t < 12u; ++t) {
            const float* b1 = hist.buf1[pos_now];
            const float* b2 = hist.buf2[pos_next];
            const float* c1 = kIpqfCoeffs1[t];
            const float* c2 = kIpqfCoeffs2[t];
            for (uint32_t i = 0u; i < 8u; ++i) {
                dst[i]      += b1[i] * c1[i] + b2[i] * c2[i];
                dst[i + 8u] += b1[7u - i] * c1[i + 8u] + b2[7u - i] * c2[i + 8u];
            }
            pos_now = kMod23[pos_next + 2];
            pos_next = kMod23[pos_now + 2];
        }

        hist.pos = kMod23[hist.pos];
    }
}

[[nodiscard]] inline int16_t float_to_pcm16(float x) noexcept {
    const float scaled = std::clamp(x * 32767.0f, -32768.0f, 32767.0f);
    return static_cast<int16_t>(scaled >= 0.0f ? (scaled + 0.5f) : (scaled - 0.5f));
}

}  // namespace

void Atrac3pDecoder::ensure_static_tables() noexcept {
    init_all_static_tables();
}

void Atrac3pDecoder::reset(uint32_t channels) noexcept {
    ensure_static_tables();
    channels_ = (channels == 1u) ? 1u : 2u;
    unit_type_ = (channels_ == 1u) ? 0 : 1;
    num_quant_units_ = 0;
    num_subbands_ = 0;
    used_quant_units_ = 0;
    num_coded_subbands_ = 0;
    mute_flag_ = 0;
    use_full_table_ = 0;
    noise_present_ = 0;
    noise_level_index_ = 0;
    noise_table_index_ = 0;
    std::memset(swap_channels_, 0, sizeof(swap_channels_));
    std::memset(negate_coeffs_, 0, sizeof(negate_coeffs_));
    std::memset(ch_, 0, sizeof(ch_));
    ch_[0].ch_num = 0;
    ch_[1].ch_num = 1;
    std::memset(wave_synth_hist_, 0, sizeof(wave_synth_hist_));
    waves_cur_ = 0u;
    std::memset(ipqf_, 0, sizeof(ipqf_));
    std::memset(prev_buf_, 0, sizeof(prev_buf_));
}

bool Atrac3pDecoder::decode_frame(const uint8_t* packet,
                                  uint32_t packet_size,
                                  Scratch& scratch,
                                  float out_pcm[2][kFrameSamples]) noexcept {
    ensure_static_tables();
    if (!packet || packet_size < 4u) {
        return false;
    }

    BitReader br(packet, packet_size);
    if (br.get_bit() != 0u) {
        return false;  // Invalid start bit
    }

    const int32_t ch_unit_id = static_cast<int32_t>(br.get_bits(2u));
    if (ch_unit_id == 3) {
        // Terminator immediately -> silence frame
        std::memset(out_pcm[0], 0, kFrameSamples * sizeof(float));
        std::memset(out_pcm[1], 0, kFrameSamples * sizeof(float));
        return true;
    }
    if (ch_unit_id != 0 && ch_unit_id != 1) {
        return false;
    }

    unit_type_ = ch_unit_id;
    const int32_t num_channels = ch_unit_id + 1;

    // 1. Sound header
    num_quant_units_ = static_cast<int32_t>(br.get_bits(5u)) + 1;
    if (num_quant_units_ > 28 && num_quant_units_ < 32) {
        return false;
    }
    mute_flag_ = static_cast<int32_t>(br.get_bit());

    // 2. Word lengths
    auto read_num_coded_units = [&](ChannelParams& chan) noexcept -> bool {
        chan.fill_mode = static_cast<int32_t>(br.get_bits(2u));
        if (chan.fill_mode == 0) {
            chan.num_coded_vals = num_quant_units_;
        } else {
            chan.num_coded_vals = static_cast<int32_t>(br.get_bits(5u));
            if (chan.num_coded_vals > num_quant_units_) return false;
            if (chan.fill_mode == 3) {
                chan.split_point = static_cast<int32_t>(br.get_bits(2u)) + (chan.ch_num << 1) + 1;
            }
        }
        return true;
    };

    for (int32_t c = 0; c < num_channels; ++c) {
        ChannelParams& chan = ch_[c];
        const ChannelParams& ref = ch_[0];
        std::memset(chan.qu_wordlen, 0, sizeof(chan.qu_wordlen));
        chan.fill_mode = 0;
        int32_t weight_idx = 0;

        const uint32_t mode = br.get_bits(2u);
        switch (mode) {
            case 0u:
                for (int32_t i = 0; i < num_quant_units_; ++i) {
                    chan.qu_wordlen[i] = static_cast<int32_t>(br.get_bits(3u));
                }
                break;
            case 1u:
                if (c != 0) {
                    if (!read_num_coded_units(chan)) return false;
                    if (chan.num_coded_vals > 0) {
                        const VlcTable& vt = g_wl_vlc[br.get_bits(2u)];
                        for (int32_t i = 0; i < chan.num_coded_vals; ++i) {
                            chan.qu_wordlen[i] = (ref.qu_wordlen[i] + br.get_vlc(vt)) & 7;
                        }
                    }
                } else {
                    weight_idx = static_cast<int32_t>(br.get_bits(2u));
                    if (!read_num_coded_units(chan)) return false;
                    if (chan.num_coded_vals > 0) {
                        const int32_t pos = static_cast<int32_t>(br.get_bits(5u));
                        if (pos > chan.num_coded_vals) return false;
                        const uint32_t delta_bits = br.get_bits(2u);
                        const int32_t min_val = static_cast<int32_t>(br.get_bits(3u));
                        for (int32_t i = 0; i < pos; ++i) {
                            chan.qu_wordlen[i] = static_cast<int32_t>(br.get_bits(3u));
                        }
                        for (int32_t i = pos; i < chan.num_coded_vals; ++i) {
                            chan.qu_wordlen[i] = (min_val + static_cast<int32_t>(br.get_bits(delta_bits))) & 7;
                        }
                    }
                }
                break;
            case 2u:
                if (!read_num_coded_units(chan)) return false;
                if (c != 0 && chan.num_coded_vals > 0) {
                    const VlcTable& vt = g_wl_vlc[br.get_bits(2u)];
                    chan.qu_wordlen[0] = (ref.qu_wordlen[0] + br.get_vlc(vt)) & 7;
                    for (int32_t i = 1; i < chan.num_coded_vals; ++i) {
                        const int32_t diff = ref.qu_wordlen[i] - ref.qu_wordlen[i - 1];
                        chan.qu_wordlen[i] = (chan.qu_wordlen[i - 1] + diff + br.get_vlc(vt)) & 7;
                    }
                } else if (chan.num_coded_vals > 0) {
                    const uint32_t flag = br.get_bit();
                    const VlcTable& vt = g_wl_vlc[br.get_bit()];
                    const int32_t start_val = static_cast<int32_t>(br.get_bits(3u));
                    const uint32_t shape_idx = br.get_bits(4u);
                    unpack_vq_shape(start_val, kWlShapes[start_val][shape_idx], chan.qu_wordlen, chan.num_coded_vals);
                    if (!flag) {
                        for (int32_t i = 0; i < chan.num_coded_vals; ++i) {
                            chan.qu_wordlen[i] = (chan.qu_wordlen[i] + br.get_vlc(vt)) & 7;
                        }
                    } else {
                        int32_t i = 0;
                        for (; i < (chan.num_coded_vals & ~1); i += 2) {
                            if (!br.get_bit()) {
                                chan.qu_wordlen[i]     = (chan.qu_wordlen[i] + br.get_vlc(vt)) & 7;
                                chan.qu_wordlen[i + 1] = (chan.qu_wordlen[i + 1] + br.get_vlc(vt)) & 7;
                            }
                        }
                        if (chan.num_coded_vals & 1) {
                            chan.qu_wordlen[i] = (chan.qu_wordlen[i] + br.get_vlc(vt)) & 7;
                        }
                    }
                }
                break;
            case 3u:
                weight_idx = static_cast<int32_t>(br.get_bits(2u));
                if (!read_num_coded_units(chan)) return false;
                if (chan.num_coded_vals > 0) {
                    const VlcTable& vt = g_wl_vlc[br.get_bits(2u)];
                    chan.qu_wordlen[0] = static_cast<int32_t>(br.get_bits(3u));
                    for (int32_t i = 1; i < chan.num_coded_vals; ++i) {
                        chan.qu_wordlen[i] = (chan.qu_wordlen[i - 1] + br.get_vlc(vt)) & 7;
                    }
                }
                break;
        }

        if (chan.fill_mode == 2) {
            for (int32_t i = chan.num_coded_vals; i < num_quant_units_; ++i) {
                chan.qu_wordlen[i] = c ? static_cast<int32_t>(br.get_bit()) : 1;
            }
        } else if (chan.fill_mode == 3) {
            int32_t pos = c ? (chan.num_coded_vals + chan.split_point)
                            : (num_quant_units_ - chan.split_point);
            if (pos > 32) pos = 32;
            for (int32_t i = chan.num_coded_vals; i < pos; ++i) {
                chan.qu_wordlen[i] = 1;
            }
        }

        if (weight_idx != 0) {
            const int8_t* wtab = kWlWeights[c * 3 + weight_idx - 1];
            for (int32_t i = 0; i < num_quant_units_; ++i) {
                chan.qu_wordlen[i] += wtab[i];
                if (chan.qu_wordlen[i] < 0 || chan.qu_wordlen[i] > 7) return false;
            }
        }
    }

    int32_t last_qu = num_quant_units_ - 1;
    for (; last_qu >= 0; --last_qu) {
        if (ch_[0].qu_wordlen[last_qu] != 0 || (num_channels == 2 && ch_[1].qu_wordlen[last_qu] != 0)) {
            break;
        }
    }
    used_quant_units_ = last_qu + 1;
    num_subbands_ = static_cast<int32_t>(kQuToSubband[num_quant_units_ - 1]) + 1;
    num_coded_subbands_ = (used_quant_units_ > 0)
        ? (static_cast<int32_t>(kQuToSubband[used_quant_units_ - 1]) + 1)
        : 0;

    // 3. Scale factors
    if (used_quant_units_ > 0) {
        for (int32_t c = 0; c < num_channels; ++c) {
            ChannelParams& chan = ch_[c];
            const ChannelParams& ref = ch_[0];
            std::memset(chan.qu_sf_idx, 0, sizeof(chan.qu_sf_idx));
            int32_t weight_idx = 0;

            const uint32_t mode = br.get_bits(2u);
            switch (mode) {
                case 0u:
                    for (int32_t i = 0; i < used_quant_units_; ++i) {
                        chan.qu_sf_idx[i] = static_cast<int32_t>(br.get_bits(6u));
                    }
                    break;
                case 1u:
                    if (c != 0) {
                        const VlcTable& vt = g_sf_vlc[br.get_bits(2u)];
                        for (int32_t i = 0; i < used_quant_units_; ++i) {
                            chan.qu_sf_idx[i] = (ref.qu_sf_idx[i] + br.get_vlc(vt)) & 0x3F;
                        }
                    } else {
                        weight_idx = static_cast<int32_t>(br.get_bits(2u));
                        if (weight_idx == 3) {
                            const int32_t sv = static_cast<int32_t>(br.get_bits(6u));
                            const uint32_t si = br.get_bits(6u);
                            unpack_vq_shape(sv, kSfShapes[si], chan.qu_sf_idx, used_quant_units_);
                            const int32_t num_long = static_cast<int32_t>(br.get_bits(5u));
                            const uint32_t delta_bits = br.get_bits(2u);
                            const int32_t min_val = static_cast<int32_t>(br.get_bits(4u)) - 7;
                            if (num_long > used_quant_units_) return false;
                            for (int32_t i = 0; i < num_long; ++i) {
                                chan.qu_sf_idx[i] = (chan.qu_sf_idx[i] + static_cast<int32_t>(br.get_bits(4u)) - 7) & 0x3F;
                            }
                            for (int32_t i = num_long; i < used_quant_units_; ++i) {
                                chan.qu_sf_idx[i] = (chan.qu_sf_idx[i] + min_val + static_cast<int32_t>(br.get_bits(delta_bits))) & 0x3F;
                            }
                        } else {
                            const int32_t num_long = static_cast<int32_t>(br.get_bits(5u));
                            const uint32_t delta_bits = br.get_bits(3u);
                            const int32_t min_val = static_cast<int32_t>(br.get_bits(6u));
                            if (num_long > used_quant_units_ || delta_bits == 7u) return false;
                            for (int32_t i = 0; i < num_long; ++i) {
                                chan.qu_sf_idx[i] = static_cast<int32_t>(br.get_bits(6u));
                            }
                            for (int32_t i = num_long; i < used_quant_units_; ++i) {
                                chan.qu_sf_idx[i] = (min_val + static_cast<int32_t>(br.get_bits(delta_bits))) & 0x3F;
                            }
                        }
                    }
                    break;
                case 2u:
                    if (c != 0) {
                        const VlcTable& vt = g_sf_vlc[br.get_bits(2u)];
                        chan.qu_sf_idx[0] = (ref.qu_sf_idx[0] + br.get_vlc(vt)) & 0x3F;
                        for (int32_t i = 1; i < used_quant_units_; ++i) {
                            const int32_t diff = ref.qu_sf_idx[i] - ref.qu_sf_idx[i - 1];
                            chan.qu_sf_idx[i] = (chan.qu_sf_idx[i - 1] + diff + br.get_vlc(vt)) & 0x3F;
                        }
                    } else {
                        const VlcTable& vt = g_sf_vlc[br.get_bits(2u) + 4u];
                        const int32_t sv = static_cast<int32_t>(br.get_bits(6u));
                        const uint32_t si = br.get_bits(6u);
                        unpack_vq_shape(sv, kSfShapes[si], chan.qu_sf_idx, used_quant_units_);
                        for (int32_t i = 0; i < used_quant_units_; ++i) {
                            const int32_t delta = sign_extend(static_cast<uint32_t>(br.get_vlc(vt)), 4u);
                            chan.qu_sf_idx[i] = (chan.qu_sf_idx[i] + delta) & 0x3F;
                        }
                    }
                    break;
                case 3u:
                    if (c != 0) {
                        for (int32_t i = 0; i < used_quant_units_; ++i) {
                            chan.qu_sf_idx[i] = ref.qu_sf_idx[i];
                        }
                    } else {
                        weight_idx = static_cast<int32_t>(br.get_bits(2u));
                        const uint32_t vlc_sel = br.get_bits(2u);
                        if (weight_idx == 3) {
                            const VlcTable& vt = g_sf_vlc[vlc_sel + 4u];
                            const int32_t sv = static_cast<int32_t>(br.get_bits(6u));
                            const uint32_t si = br.get_bits(6u);
                            unpack_vq_shape(sv, kSfShapes[si], chan.qu_sf_idx, used_quant_units_);
                            int32_t diff = (static_cast<int32_t>(br.get_bits(4u)) + 56) & 0x3F;
                            chan.qu_sf_idx[0] = (chan.qu_sf_idx[0] + diff) & 0x3F;
                            for (int32_t i = 1; i < used_quant_units_; ++i) {
                                const int32_t delta = sign_extend(static_cast<uint32_t>(br.get_vlc(vt)), 4u);
                                diff = (diff + delta) & 0x3F;
                                chan.qu_sf_idx[i] = (diff + chan.qu_sf_idx[i]) & 0x3F;
                            }
                        } else {
                            const VlcTable& vt = g_sf_vlc[vlc_sel];
                            chan.qu_sf_idx[0] = static_cast<int32_t>(br.get_bits(6u));
                            for (int32_t i = 1; i < used_quant_units_; ++i) {
                                chan.qu_sf_idx[i] = (chan.qu_sf_idx[i - 1] + br.get_vlc(vt)) & 0x3F;
                            }
                        }
                    }
                    break;
            }

            if (weight_idx == 1 || weight_idx == 2) {
                const int8_t* wtab = kSfWeights[weight_idx - 1];
                for (int32_t i = 0; i < used_quant_units_; ++i) {
                    chan.qu_sf_idx[i] -= wtab[i];
                    if (chan.qu_sf_idx[i] < 0 || chan.qu_sf_idx[i] > 63) return false;
                }
            }
        }
    }

    // 4. Code table indexes
    if (used_quant_units_ > 0) {
        use_full_table_ = static_cast<int32_t>(br.get_bit());
        const int32_t ct_mask = use_full_table_ ? 7 : 3;

        for (int32_t c = 0; c < num_channels; ++c) {
            ChannelParams& chan = ch_[c];
            const ChannelParams& ref = ch_[0];
            std::memset(chan.qu_tab_idx, 0, sizeof(chan.qu_tab_idx));
            chan.table_type = static_cast<int32_t>(br.get_bit());
            const uint32_t mode = br.get_bits(2u);

            auto get_num_ct = [&]() noexcept -> int32_t {
                if (br.get_bit()) {
                    const int32_t n = static_cast<int32_t>(br.get_bits(5u));
                    return (n <= used_quant_units_) ? n : -1;
                }
                return used_quant_units_;
            };

            switch (mode) {
                case 0u: {
                    const uint32_t nbits = static_cast<uint32_t>(use_full_table_ + 2);
                    const int32_t nvals = get_num_ct();
                    if (nvals < 0) return false;
                    for (int32_t i = 0; i < nvals; ++i) {
                        if (chan.qu_wordlen[i] != 0) chan.qu_tab_idx[i] = static_cast<int32_t>(br.get_bits(nbits));
                        else if (c != 0 && ref.qu_wordlen[i] != 0) chan.qu_tab_idx[i] = static_cast<int32_t>(br.get_bit());
                    }
                    break;
                }
                case 1u: {
                    const VlcTable& vt = use_full_table_ ? g_ct_vlc[1] : g_ct_vlc[0];
                    const int32_t nvals = get_num_ct();
                    if (nvals < 0) return false;
                    for (int32_t i = 0; i < nvals; ++i) {
                        if (chan.qu_wordlen[i] != 0) chan.qu_tab_idx[i] = br.get_vlc(vt);
                        else if (c != 0 && ref.qu_wordlen[i] != 0) chan.qu_tab_idx[i] = static_cast<int32_t>(br.get_bit());
                    }
                    break;
                }
                case 2u: {
                    const VlcTable& vt = use_full_table_ ? g_ct_vlc[1] : g_ct_vlc[0];
                    const VlcTable& dvt = use_full_table_ ? g_ct_vlc[2] : g_ct_vlc[0];
                    const int32_t nvals = get_num_ct();
                    if (nvals < 0) return false;
                    int32_t pred = 0;
                    for (int32_t i = 0; i < nvals; ++i) {
                        if (chan.qu_wordlen[i] != 0) {
                            chan.qu_tab_idx[i] = (i == 0) ? br.get_vlc(vt) : ((pred + br.get_vlc(dvt)) & ct_mask);
                            pred = chan.qu_tab_idx[i];
                        } else if (c != 0 && ref.qu_wordlen[i] != 0) {
                            chan.qu_tab_idx[i] = static_cast<int32_t>(br.get_bit());
                        }
                    }
                    break;
                }
                case 3u: {
                    if (c != 0) {
                        const VlcTable& vt = use_full_table_ ? g_ct_vlc[3] : g_ct_vlc[0];
                        const int32_t nvals = get_num_ct();
                        if (nvals < 0) return false;
                        for (int32_t i = 0; i < nvals; ++i) {
                            if (chan.qu_wordlen[i] != 0) chan.qu_tab_idx[i] = (ref.qu_tab_idx[i] + br.get_vlc(vt)) & ct_mask;
                            else if (ref.qu_wordlen[i] != 0) chan.qu_tab_idx[i] = static_cast<int32_t>(br.get_bit());
                        }
                    }
                    break;
                }
            }
        }
    }

    // 5. Spectrum decoding & power compensation levels
    for (int32_t c = 0; c < num_channels; ++c) {
        ChannelParams& chan = ch_[c];
        std::memset(chan.spectrum, 0, sizeof(chan.spectrum));
        std::memset(chan.power_levs, static_cast<int>(kPowerCompOff), sizeof(chan.power_levs));

        for (int32_t qu = 0; qu < used_quant_units_; ++qu) {
            const int32_t spec_start = kQuToSpecPos[qu];
            const int32_t num_specs = kQuToSpecPos[qu + 1] - spec_start;
            const int32_t wordlen = chan.qu_wordlen[qu];
            int32_t codetab = chan.qu_tab_idx[qu];
            if (wordlen != 0) {
                if (!use_full_table_) {
                    codetab = kCtRestrictedToFull[chan.table_type][wordlen - 1][codetab & 3];
                }
                const int32_t tab_index = (chan.table_type * 8 + codetab) * 7 + wordlen - 1;
                const SpecCodeTab& tab = kSpectraTabs[tab_index];
                const VlcTable& vt = g_spec_vlc[tab_index];
                int16_t* dst = &chan.spectrum[spec_start];

                for (int32_t pos = 0; pos < num_specs;) {
                    if (tab.group_size == 1u || br.get_bit() != 0u) {
                        for (uint32_t j = 0u; j < tab.group_size; ++j) {
                            uint32_t val = static_cast<uint32_t>(br.get_vlc(vt));
                            for (uint32_t i = 0u; i < tab.num_coeffs; ++i) {
                                int32_t cf = static_cast<int32_t>(zero_extend(val, tab.bits));
                                if (tab.is_signed) {
                                    cf = sign_extend(static_cast<uint32_t>(cf), tab.bits);
                                } else if (cf != 0 && br.get_bit() != 0u) {
                                    cf = -cf;
                                }
                                if (pos < num_specs) dst[pos++] = static_cast<int16_t>(cf);
                                val >>= tab.bits;
                            }
                        }
                    } else {
                        pos += static_cast<int32_t>(tab.group_size) * static_cast<int32_t>(tab.num_coeffs);
                    }
                }
            } else if (c != 0 && ch_[0].qu_wordlen[qu] != 0 && codetab == 0) {
                std::memcpy(&chan.spectrum[spec_start], &ch_[0].spectrum[spec_start],
                            static_cast<size_t>(num_specs) * sizeof(int16_t));
                chan.qu_wordlen[qu] = ch_[0].qu_wordlen[qu];
            }
        }

        if (used_quant_units_ > 2 && num_coded_subbands_ > 0) {
            const uint32_t ng = kSubbandToNumPowgrps[num_coded_subbands_ - 1];
            for (uint32_t i = 0u; i < ng; ++i) {
                chan.power_levs[i] = static_cast<uint8_t>(br.get_bits(4u));
            }
        }
    }

    // 6. Joint-stereo subband flags
    if (num_channels == 2) {
        get_subband_flags(br, swap_channels_, num_coded_subbands_);
        get_subband_flags(br, negate_coeffs_, num_coded_subbands_);
    }

    // 7. IMDCT window shapes
    for (int32_t c = 0; c < num_channels; ++c) {
        get_subband_flags(br, ch_[c].wnd_shape_hist[ch_[c].wnd_cur], num_subbands_);
    }

    // 8. Gain control data
    auto gainc_level_mode3s = [](GainInfo& dst, const GainInfo& ref) noexcept {
        for (int32_t i = 0; i < dst.num_points; ++i) {
            dst.lev_code[i] = (i >= ref.num_points) ? 7 : ref.lev_code[i];
        }
    };
    auto gainc_level_mode1m = [&](GainInfo& dst) noexcept {
        if (dst.num_points > 0) {
            dst.lev_code[0] = br.get_vlc(g_gain_vlc[2]);
        }
        for (int32_t i = 1; i < dst.num_points; ++i) {
            dst.lev_code[i] = (dst.lev_code[i - 1] + br.get_vlc(g_gain_vlc[3])) & 0xF;
        }
    };
    auto gainc_loc_mode0 = [&](GainInfo& dst, int32_t pos) noexcept {
        if (pos == 0 || dst.loc_code[pos - 1] < 15) {
            dst.loc_code[pos] = static_cast<int32_t>(br.get_bits(5u));
        } else if (dst.loc_code[pos - 1] >= 30) {
            dst.loc_code[pos] = 31;
        } else {
            const uint32_t db = static_cast<uint32_t>(floor_log2(30 - dst.loc_code[pos - 1]) + 1);
            dst.loc_code[pos] = dst.loc_code[pos - 1] + static_cast<int32_t>(br.get_bits(db)) + 1;
        }
    };
    auto gainc_loc_mode1 = [&](GainInfo& dst) noexcept {
        if (dst.num_points <= 0) return;
        dst.loc_code[0] = static_cast<int32_t>(br.get_bits(5u));
        for (int32_t i = 1; i < dst.num_points; ++i) {
            const VlcTable& vt = (dst.lev_code[i] <= dst.lev_code[i - 1]) ? g_gain_vlc[7] : g_gain_vlc[9];
            dst.loc_code[i] = dst.loc_code[i - 1] + br.get_vlc(vt);
        }
    };

    for (int32_t c = 0; c < num_channels; ++c) {
        ChannelParams& chan = ch_[c];
        GainInfo* gdata = chan.gain_data_hist[chan.gain_cur];
        const GainInfo* ref_gdata = ch_[0].gain_data_hist[ch_[0].gain_cur];
        std::memset(gdata, 0, sizeof(GainInfo) * kSubbands);

        if (br.get_bit()) {
            const int32_t coded_sb = static_cast<int32_t>(br.get_bits(4u)) + 1;
            chan.num_gain_subbands = br.get_bit() ? (static_cast<int32_t>(br.get_bits(4u)) + 1) : coded_sb;

            // 8a. num_points
            switch (br.get_bits(2u)) {
                case 0u:
                    for (int32_t sb = 0; sb < coded_sb; ++sb) gdata[sb].num_points = static_cast<int32_t>(br.get_bits(3u));
                    break;
                case 1u:
                    for (int32_t sb = 0; sb < coded_sb; ++sb) gdata[sb].num_points = br.get_vlc(g_gain_vlc[0]);
                    break;
                case 2u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            gdata[sb].num_points = (ref_gdata[sb].num_points + br.get_vlc(g_gain_vlc[1])) & 7;
                        }
                    } else {
                        gdata[0].num_points = br.get_vlc(g_gain_vlc[0]);
                        for (int32_t sb = 1; sb < coded_sb; ++sb) {
                            gdata[sb].num_points = (gdata[sb - 1].num_points + br.get_vlc(g_gain_vlc[1])) & 7;
                        }
                    }
                    break;
                case 3u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) gdata[sb].num_points = ref_gdata[sb].num_points;
                    } else {
                        const uint32_t db = br.get_bits(2u);
                        const int32_t mv = static_cast<int32_t>(br.get_bits(3u));
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            gdata[sb].num_points = mv + static_cast<int32_t>(br.get_bits(db));
                            if (gdata[sb].num_points > 7) return false;
                        }
                    }
                    break;
            }

            // 8b. levels
            switch (br.get_bits(2u)) {
                case 0u:
                    for (int32_t sb = 0; sb < coded_sb; ++sb)
                        for (int32_t i = 0; i < gdata[sb].num_points; ++i)
                            gdata[sb].lev_code[i] = static_cast<int32_t>(br.get_bits(4u));
                    break;
                case 1u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            for (int32_t i = 0; i < gdata[sb].num_points; ++i) {
                                const int32_t pred = (i >= ref_gdata[sb].num_points) ? 7 : ref_gdata[sb].lev_code[i];
                                gdata[sb].lev_code[i] = (pred + br.get_vlc(g_gain_vlc[5])) & 0xF;
                            }
                        }
                    } else {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) gainc_level_mode1m(gdata[sb]);
                    }
                    break;
                case 2u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            if (gdata[sb].num_points > 0) {
                                if (br.get_bit()) gainc_level_mode1m(gdata[sb]);
                                else gainc_level_mode3s(gdata[sb], ref_gdata[sb]);
                            }
                        }
                    } else {
                        if (gdata[0].num_points > 0) gainc_level_mode1m(gdata[0]);
                        for (int32_t sb = 1; sb < coded_sb; ++sb) {
                            for (int32_t i = 0; i < gdata[sb].num_points; ++i) {
                                const int32_t pred = (i >= gdata[sb - 1].num_points) ? 7 : gdata[sb - 1].lev_code[i];
                                gdata[sb].lev_code[i] = (pred + br.get_vlc(g_gain_vlc[4])) & 0xF;
                            }
                        }
                    }
                    break;
                case 3u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) gainc_level_mode3s(gdata[sb], ref_gdata[sb]);
                    } else {
                        const uint32_t db = br.get_bits(2u);
                        const int32_t mv = static_cast<int32_t>(br.get_bits(4u));
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            for (int32_t i = 0; i < gdata[sb].num_points; ++i) {
                                gdata[sb].lev_code[i] = mv + static_cast<int32_t>(br.get_bits(db));
                                if (gdata[sb].lev_code[i] > 15) return false;
                            }
                        }
                    }
                    break;
            }

            // 8c. locations
            switch (br.get_bits(2u)) {
                case 0u:
                    for (int32_t sb = 0; sb < coded_sb; ++sb)
                        for (int32_t i = 0; i < gdata[sb].num_points; ++i)
                            gainc_loc_mode0(gdata[sb], i);
                    break;
                case 1u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            GainInfo& dst = gdata[sb];
                            const GainInfo& ref = ref_gdata[sb];
                            if (dst.num_points <= 0) continue;
                            const int32_t pred0 = (ref.num_points > 0) ? ref.loc_code[0] : 0;
                            dst.loc_code[0] = (pred0 + br.get_vlc(g_gain_vlc[10])) & 0x1F;
                            for (int32_t i = 1; i < dst.num_points; ++i) {
                                const bool more = (i >= ref.num_points);
                                if (dst.lev_code[i] > dst.lev_code[i - 1]) {
                                    if (more) {
                                        dst.loc_code[i] = dst.loc_code[i - 1] + br.get_vlc(g_gain_vlc[9]);
                                    } else if (br.get_bit()) {
                                        gainc_loc_mode0(dst, i);
                                    } else {
                                        dst.loc_code[i] = ref.loc_code[i];
                                    }
                                } else {
                                    const VlcTable& vt = more ? g_gain_vlc[7] : g_gain_vlc[10];
                                    const int32_t delta = br.get_vlc(vt);
                                    dst.loc_code[i] = more ? (dst.loc_code[i - 1] + delta) : ((ref.loc_code[i] + delta) & 0x1F);
                                }
                            }
                        }
                    } else {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) gainc_loc_mode1(gdata[sb]);
                    }
                    break;
                case 2u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            GainInfo& dst = gdata[sb];
                            const GainInfo& ref = ref_gdata[sb];
                            if (dst.num_points <= 0) continue;
                            if (dst.num_points > ref.num_points || br.get_bit()) {
                                gainc_loc_mode1(dst);
                            } else {
                                for (int32_t i = 0; i < dst.num_points; ++i) dst.loc_code[i] = ref.loc_code[i];
                            }
                        }
                    } else {
                        for (int32_t i = 0; i < gdata[0].num_points; ++i) gainc_loc_mode0(gdata[0], i);
                        for (int32_t sb = 1; sb < coded_sb; ++sb) {
                            GainInfo& dst = gdata[sb];
                            if (dst.num_points <= 0) continue;
                            const int32_t pred0 = (gdata[sb - 1].num_points > 0) ? gdata[sb - 1].loc_code[0] : 0;
                            dst.loc_code[0] = (pred0 + br.get_vlc(g_gain_vlc[6])) & 0x1F;
                            for (int32_t i = 1; i < dst.num_points; ++i) {
                                const int32_t more = (i >= gdata[sb - 1].num_points) ? 1 : 0;
                                const int32_t asc = (dst.lev_code[i] > dst.lev_code[i - 1]) ? 1 : 0;
                                const VlcTable& vt = g_gain_vlc[asc * 2 + more + 6];
                                const int32_t delta = br.get_vlc(vt);
                                dst.loc_code[i] = more ? (dst.loc_code[i - 1] + delta) : ((gdata[sb - 1].loc_code[i] + delta) & 0x1F);
                            }
                        }
                    }
                    break;
                case 3u:
                    if (c != 0) {
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            for (int32_t i = 0; i < gdata[sb].num_points; ++i) {
                                if (i >= ref_gdata[sb].num_points) gainc_loc_mode0(gdata[sb], i);
                                else gdata[sb].loc_code[i] = ref_gdata[sb].loc_code[i];
                            }
                        }
                    } else {
                        const uint32_t db = br.get_bits(2u) + 1u;
                        const int32_t mv = static_cast<int32_t>(br.get_bits(5u));
                        for (int32_t sb = 0; sb < coded_sb; ++sb) {
                            for (int32_t i = 0; i < gdata[sb].num_points; ++i) {
                                gdata[sb].loc_code[i] = mv + i + static_cast<int32_t>(br.get_bits(db));
                            }
                        }
                    }
                    break;
            }

            // Validate & replicate high-band gain data
            for (int32_t sb = 0; sb < coded_sb; ++sb) {
                for (int32_t i = 0; i < gdata[sb].num_points; ++i) {
                    if (gdata[sb].loc_code[i] < 0 || gdata[sb].loc_code[i] > 31 ||
                        (i > 0 && gdata[sb].loc_code[i] <= gdata[sb].loc_code[i - 1])) {
                        return false;
                    }
                }
            }
            for (int32_t sb = coded_sb; sb < chan.num_gain_subbands && sb < static_cast<int32_t>(kSubbands); ++sb) {
                gdata[sb] = gdata[sb - 1];
            }
        } else {
            chan.num_gain_subbands = 0;
        }
    }

    // 9. GHA tonal waves
    WaveSynthParams& waves_cur = wave_synth_hist_[waves_cur_];
    for (int32_t c = 0; c < num_channels; ++c) {
        std::memset(ch_[c].tones_info_hist[ch_[c].tones_cur], 0, sizeof(WavesData) * kSubbands);
    }
    waves_cur.tones_present = static_cast<int32_t>(br.get_bit());
    if (waves_cur.tones_present) {
        std::memset(waves_cur.waves, 0, sizeof(waves_cur.waves));
        waves_cur.amplitude_mode = static_cast<int32_t>(br.get_bit());
        if (!waves_cur.amplitude_mode) {
            return false;
        }
        waves_cur.num_tone_bands = br.get_vlc(g_tone_vlc[0]) + 1;
        if (waves_cur.num_tone_bands > static_cast<int32_t>(kSubbands)) return false;

        if (num_channels == 2) {
            get_subband_flags(br, waves_cur.tone_sharing, waves_cur.num_tone_bands);
            get_subband_flags(br, waves_cur.tone_master, waves_cur.num_tone_bands);
            get_subband_flags(br, waves_cur.invert_phase, waves_cur.num_tone_bands);
        }
        waves_cur.tones_index = 0;

        for (int32_t c = 0; c < num_channels; ++c) {
            int32_t band_has_tones[kSubbands]{};
            for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                band_has_tones[sb] = (c == 0) ? 1 : (!waves_cur.tone_sharing[sb] ? 1 : 0);
            }
            WavesData* dst = ch_[c].tones_info_hist[ch_[c].tones_cur];
            const WavesData* ref = ch_[0].tones_info_hist[ch_[0].tones_cur];

            // 9a. envelope
            if (c == 0 || !br.get_bit()) {
                for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                    if (!band_has_tones[sb]) continue;
                    dst[sb].pend_env.has_start_point = static_cast<int32_t>(br.get_bit());
                    dst[sb].pend_env.start_pos = dst[sb].pend_env.has_start_point ? static_cast<int32_t>(br.get_bits(5u)) : -1;
                    dst[sb].pend_env.has_stop_point = static_cast<int32_t>(br.get_bit());
                    dst[sb].pend_env.stop_pos = dst[sb].pend_env.has_stop_point ? static_cast<int32_t>(br.get_bits(5u)) : 32;
                }
            } else {
                for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                    if (!band_has_tones[sb]) continue;
                    dst[sb].pend_env = ref[sb].pend_env;
                }
            }

            // 9b. num_wavs
            switch (br.get_bits(static_cast<uint32_t>(c + 1))) {
                case 0u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb)
                        if (band_has_tones[sb]) dst[sb].num_wavs = static_cast<int32_t>(br.get_bits(4u));
                    break;
                case 1u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb)
                        if (band_has_tones[sb]) dst[sb].num_wavs = br.get_vlc(g_tone_vlc[1]);
                    break;
                case 2u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                        if (band_has_tones[sb]) {
                            const int32_t delta = sign_extend(static_cast<uint32_t>(br.get_vlc(g_tone_vlc[2])), 3u);
                            dst[sb].num_wavs = (ref[sb].num_wavs + delta) & 0xF;
                        }
                    }
                    break;
                case 3u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb)
                        if (band_has_tones[sb]) dst[sb].num_wavs = ref[sb].num_wavs;
                    break;
            }

            for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                if (band_has_tones[sb]) {
                    if (waves_cur.tones_index + dst[sb].num_wavs > 48) return false;
                    dst[sb].start_index = waves_cur.tones_index;
                    waves_cur.tones_index += dst[sb].num_wavs;
                }
            }

            // 9c. frequencies
            if (c == 0 || !br.get_bit()) {
                for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                    if (!band_has_tones[sb] || dst[sb].num_wavs <= 0) continue;
                    WaveParam* iwav = &waves_cur.waves[dst[sb].start_index];
                    const uint32_t dir = (dst[sb].num_wavs > 1) ? br.get_bit() : 0u;
                    if (dir) {
                        iwav[dst[sb].num_wavs - 1].freq_index = static_cast<int32_t>(br.get_bits(10u));
                        for (int32_t i = dst[sb].num_wavs - 2; i >= 0; --i) {
                            const uint32_t nb = static_cast<uint32_t>(floor_log2(iwav[i + 1].freq_index) + 1);
                            iwav[i].freq_index = static_cast<int32_t>(br.get_bits(nb));
                        }
                    } else {
                        for (int32_t i = 0; i < dst[sb].num_wavs; ++i) {
                            if (i == 0 || iwav[i - 1].freq_index < 512) {
                                iwav[i].freq_index = static_cast<int32_t>(br.get_bits(10u));
                            } else {
                                const uint32_t nb = static_cast<uint32_t>(floor_log2(1023 - iwav[i - 1].freq_index) + 1);
                                iwav[i].freq_index = static_cast<int32_t>(br.get_bits(nb)) + 1024 - (1 << nb);
                            }
                        }
                    }
                }
            } else {
                for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                    if (!band_has_tones[sb] || dst[sb].num_wavs <= 0) continue;
                    const WaveParam* iwav = &waves_cur.waves[ref[sb].start_index];
                    WaveParam* owav = &waves_cur.waves[dst[sb].start_index];
                    for (int32_t i = 0; i < dst[sb].num_wavs; ++i) {
                        const int32_t delta = sign_extend(static_cast<uint32_t>(br.get_vlc(g_tone_vlc[6])), 8u);
                        const int32_t pred = (i < ref[sb].num_wavs)
                            ? iwav[i].freq_index
                            : (ref[sb].num_wavs > 0 ? iwav[ref[sb].num_wavs - 1].freq_index : 0);
                        owav[i].freq_index = (pred + delta) & 0x3FF;
                    }
                }
            }

            // 9d. amplitudes
            int32_t refwaves[48]{};
            if (c != 0) {
                for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                    if (!band_has_tones[sb] || dst[sb].num_wavs <= 0) continue;
                    const WaveParam* wsrc = &waves_cur.waves[dst[sb].start_index];
                    const WaveParam* wref = &waves_cur.waves[ref[sb].start_index];
                    for (int32_t j = 0; j < dst[sb].num_wavs; ++j) {
                        int32_t fi = 0;
                        int32_t maxdiff = 1024;
                        for (int32_t i = 0; i < ref[sb].num_wavs; ++i) {
                            const int32_t diff = std::abs(wsrc[j].freq_index - wref[i].freq_index);
                            if (diff < maxdiff) {
                                maxdiff = diff;
                                fi = i;
                            }
                        }
                        if (maxdiff < 8) refwaves[dst[sb].start_index + j] = fi + ref[sb].start_index;
                        else if (j < ref[sb].num_wavs) refwaves[dst[sb].start_index + j] = j + ref[sb].start_index;
                        else refwaves[dst[sb].start_index + j] = -1;
                    }
                }
            }

            switch (br.get_bits(static_cast<uint32_t>(c + 1))) {
                case 0u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                        if (!band_has_tones[sb] || dst[sb].num_wavs <= 0) continue;
                        if (waves_cur.amplitude_mode) {
                            for (int32_t i = 0; i < dst[sb].num_wavs; ++i)
                                waves_cur.waves[dst[sb].start_index + i].amp_sf = static_cast<int32_t>(br.get_bits(6u));
                        } else {
                            waves_cur.waves[dst[sb].start_index].amp_sf = static_cast<int32_t>(br.get_bits(6u));
                        }
                    }
                    break;
                case 1u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                        if (!band_has_tones[sb] || dst[sb].num_wavs <= 0) continue;
                        if (waves_cur.amplitude_mode) {
                            for (int32_t i = 0; i < dst[sb].num_wavs; ++i)
                                waves_cur.waves[dst[sb].start_index + i].amp_sf = br.get_vlc(g_tone_vlc[3]) + 20;
                        } else {
                            waves_cur.waves[dst[sb].start_index].amp_sf = br.get_vlc(g_tone_vlc[4]) + 24;
                        }
                    }
                    break;
                case 2u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                        if (!band_has_tones[sb] || dst[sb].num_wavs <= 0) continue;
                        for (int32_t i = 0; i < dst[sb].num_wavs; ++i) {
                            const int32_t delta = sign_extend(static_cast<uint32_t>(br.get_vlc(g_tone_vlc[5])), 5u);
                            const int32_t rw = refwaves[dst[sb].start_index + i];
                            const int32_t pred = (rw >= 0) ? waves_cur.waves[rw].amp_sf : 34;
                            waves_cur.waves[dst[sb].start_index + i].amp_sf = (pred + delta) & 0x3F;
                        }
                    }
                    break;
                case 3u:
                    for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                        if (!band_has_tones[sb]) continue;
                        for (int32_t i = 0; i < dst[sb].num_wavs; ++i) {
                            const int32_t rw = refwaves[dst[sb].start_index + i];
                            waves_cur.waves[dst[sb].start_index + i].amp_sf = (rw >= 0) ? waves_cur.waves[rw].amp_sf : 32;
                        }
                    }
                    break;
            }

            // 9e. phase
            for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                if (!band_has_tones[sb]) continue;
                WaveParam* wp = &waves_cur.waves[dst[sb].start_index];
                for (int32_t i = 0; i < dst[sb].num_wavs; ++i) {
                    wp[i].phase_index = static_cast<int32_t>(br.get_bits(5u));
                }
            }
        }

        if (num_channels == 2) {
            WavesData* t0 = ch_[0].tones_info_hist[ch_[0].tones_cur];
            WavesData* t1 = ch_[1].tones_info_hist[ch_[1].tones_cur];
            for (int32_t sb = 0; sb < waves_cur.num_tone_bands; ++sb) {
                if (waves_cur.tone_sharing[sb]) t1[sb] = t0[sb];
                if (waves_cur.tone_master[sb]) std::swap(t0[sb], t1[sb]);
            }
        }
    }

    // 10. Global noise info
    noise_present_ = static_cast<int32_t>(br.get_bit());
    if (noise_present_) {
        noise_level_index_ = static_cast<int32_t>(br.get_bits(4u));
        noise_table_index_ = static_cast<int32_t>(br.get_bits(4u));
    }

    // 11. Dequantize residual spectrum + power compensation + joint stereo
    if (mute_flag_) {
        for (int32_t c = 0; c < num_channels; ++c) {
            std::memset(scratch.samples[c], 0, kFrameSamples * sizeof(float));
        }
    } else {
        int32_t sb_rng_index[kSubbands]{};
        int32_t rng_index = 0;
        for (int32_t qu = 0; qu < used_quant_units_; ++qu) {
            rng_index += ch_[0].qu_sf_idx[qu] + ((num_channels == 2) ? ch_[1].qu_sf_idx[qu] : 0);
        }
        for (int32_t sb = 0; sb < num_coded_subbands_; ++sb, rng_index += 128) {
            sb_rng_index[sb] = rng_index & 0x3FC;
        }

        for (int32_t c = 0; c < num_channels; ++c) {
            std::memset(scratch.samples[c], 0, kFrameSamples * sizeof(float));
            for (int32_t qu = 0; qu < used_quant_units_; ++qu) {
                const int32_t wl = ch_[c].qu_wordlen[qu];
                if (wl > 0) {
                    const uint32_t sp_start = kQuToSpecPos[qu];
                    const uint32_t nlines = kQuToSpecPos[qu + 1] - sp_start;
                    const float q = kSfTab[ch_[c].qu_sf_idx[qu]] * kMantTab[wl];
                    const int16_t* src = &ch_[c].spectrum[sp_start];
                    float* dst = &scratch.samples[c][sp_start];
                    for (uint32_t i = 0u; i < nlines; ++i) {
                        dst[i] = static_cast<float>(src[i]) * q;
                    }
                }
            }

            // Power compensation per subband
            for (int32_t sb = 0; sb < num_coded_subbands_; ++sb) {
                const int32_t swap_ch = (unit_type_ == 1 && swap_channels_[sb]) ? 1 : 0;
                const ChannelParams& pchan = ch_[c ^ swap_ch];
                const uint8_t plev = pchan.power_levs[kSubbandToPowgrp[sb]];
                if (plev == kPowerCompOff) continue;

                float pwcsp[128];
                int32_t ridx = sb_rng_index[sb];
                for (int32_t i = 0; i < 128; ++i, ++ridx) {
                    pwcsp[i] = kNoiseTab[ridx & 0x3FF];
                }

                const GainInfo& g1 = pchan.gain_data_hist[pchan.gain_cur][sb];
                const GainInfo& g2 = pchan.gain_data_hist[pchan.gain_cur ^ 1u][sb];
                const int32_t gain_lev = (g1.num_points > 0) ? (6 - g1.lev_code[0]) : 0;
                int32_t gcv = 0;
                for (int32_t i = 0; i < g2.num_points; ++i) {
                    gcv = std::max(gcv, gain_lev - (g2.lev_code[i] - 6));
                }
                for (int32_t i = 0; i < g1.num_points; ++i) {
                    gcv = std::max(gcv, 6 - g1.lev_code[i]);
                }
                const float grp_lev = kPwcLevs[plev] / static_cast<float>(1u << std::clamp(gcv, 0, 24));

                const int32_t qu_start = static_cast<int32_t>(kSubbandToQu[sb]) + (sb == 0 ? 2 : 0);
                const int32_t qu_end = static_cast<int32_t>(kSubbandToQu[sb + 1]);
                for (int32_t qu = qu_start; qu < qu_end; ++qu) {
                    const int32_t wl = ch_[c].qu_wordlen[qu];
                    if (wl <= 0) continue;
                    const float qu_lev = (kSfTab[ch_[c].qu_sf_idx[qu]] * kMantTab[wl] /
                                          static_cast<float>(1u << wl)) * grp_lev;
                    const uint32_t sp_start = kQuToSpecPos[qu];
                    const uint32_t nsp = kQuToSpecPos[qu + 1] - sp_start;
                    float* dst = &scratch.samples[c][sp_start];
                    for (uint32_t i = 0u; i < nsp; ++i) {
                        dst[i] += pwcsp[i] * qu_lev;
                    }
                }
            }
        }

        if (unit_type_ == 1) {
            for (int32_t sb = 0; sb < num_coded_subbands_; ++sb) {
                if (swap_channels_[sb]) {
                    for (uint32_t i = 0u; i < 128u; ++i) {
                        std::swap(scratch.samples[0][sb * 128u + i], scratch.samples[1][sb * 128u + i]);
                    }
                }
                if (negate_coeffs_[sb]) {
                    for (uint32_t i = 0u; i < 128u; ++i) {
                        scratch.samples[1][sb * 128u + i] = -scratch.samples[1][sb * 128u + i];
                    }
                }
            }
        }
    }

    // 12. IMDCT + windowing + gain compensation + GHA tones + IPQF synthesis
    const WaveSynthParams& waves_prev = wave_synth_hist_[waves_cur_ ^ 1u];

    for (int32_t c = 0; c < num_channels; ++c) {
        const uint8_t* wnd_cur = ch_[c].wnd_shape_hist[ch_[c].wnd_cur];
        const uint8_t* wnd_prev = ch_[c].wnd_shape_hist[ch_[c].wnd_cur ^ 1u];
        const GainInfo* gain_cur = ch_[c].gain_data_hist[ch_[c].gain_cur];
        const GainInfo* gain_prev = ch_[c].gain_data_hist[ch_[c].gain_cur ^ 1u];

        for (int32_t sb = 0; sb < num_subbands_; ++sb) {
            float* spec = &scratch.samples[c][sb * 128];
            if (sb & 1) {
                for (uint32_t i = 0u; i < 64u; ++i) {
                    std::swap(spec[i], spec[127u - i]);
                }
            }

            float imdct_out[256];
            imdct_128_full(spec, imdct_out);

            const uint32_t wind_id = (static_cast<uint32_t>(wnd_prev[sb]) << 1) | static_cast<uint32_t>(wnd_cur[sb]);
            if (wind_id & 2u) {
                std::memset(imdct_out, 0, 32u * sizeof(float));
                for (uint32_t i = 0u; i < 64u; ++i) imdct_out[32u + i] *= g_sine_win_64[i];
            } else {
                for (uint32_t i = 0u; i < 128u; ++i) imdct_out[i] *= g_sine_win_128[i];
            }
            if (wind_id & 1u) {
                for (uint32_t i = 0u; i < 64u; ++i) imdct_out[160u + i] *= g_sine_win_64[63u - i];
                std::memset(&imdct_out[224], 0, 32u * sizeof(float));
            } else {
                for (uint32_t i = 0u; i < 128u; ++i) imdct_out[128u + i] *= g_sine_win_128[127u - i];
            }

            apply_gain_compensation(imdct_out,
                                    &prev_buf_[c][sb * 128],
                                    gain_prev[sb],
                                    gain_cur[sb],
                                    &scratch.time_buf[c][sb * 128]);
        }

        if (num_subbands_ < static_cast<int32_t>(kSubbands)) {
            const size_t rem = static_cast<size_t>(kSubbands - static_cast<uint32_t>(num_subbands_)) * 128u;
            std::memset(&prev_buf_[c][num_subbands_ * 128], 0, rem * sizeof(float));
            std::memset(&scratch.time_buf[c][num_subbands_ * 128], 0, rem * sizeof(float));
        }

        // GHA tonal resynthesis
        if (waves_cur.tones_present || waves_prev.tones_present) {
            WavesData* tones_now_arr = ch_[c].tones_info_hist[ch_[c].tones_cur ^ 1u];
            WavesData* tones_next_arr = ch_[c].tones_info_hist[ch_[c].tones_cur];
            for (int32_t sb = 0; sb < num_subbands_; ++sb) {
                WavesData& tones_now = tones_now_arr[sb];
                WavesData& tones_next = tones_next_arr[sb];
                if (tones_now.num_wavs == 0 && tones_next.num_wavs == 0) continue;

                if (tones_next.pend_env.has_start_point &&
                    tones_next.pend_env.start_pos < tones_next.pend_env.stop_pos) {
                    tones_next.curr_env.has_start_point = 1;
                    tones_next.curr_env.start_pos = tones_next.pend_env.start_pos + 32;
                } else if (tones_now.pend_env.has_start_point) {
                    tones_next.curr_env.has_start_point = 1;
                    tones_next.curr_env.start_pos = tones_now.pend_env.start_pos;
                } else {
                    tones_next.curr_env.has_start_point = 0;
                    tones_next.curr_env.start_pos = 0;
                }

                if (tones_now.pend_env.has_stop_point &&
                    tones_now.pend_env.stop_pos >= tones_next.curr_env.start_pos) {
                    tones_next.curr_env.has_stop_point = 1;
                    tones_next.curr_env.stop_pos = tones_now.pend_env.stop_pos;
                } else if (tones_next.pend_env.has_stop_point) {
                    tones_next.curr_env.has_stop_point = 1;
                    tones_next.curr_env.stop_pos = tones_next.pend_env.stop_pos + 32;
                } else {
                    tones_next.curr_env.has_stop_point = 0;
                    tones_next.curr_env.stop_pos = 64;
                }

                const bool reg1_nz = (tones_now.curr_env.stop_pos >= 32);
                const bool reg2_nz = (tones_next.curr_env.start_pos < 32);

                float wavreg1[128]{};
                float wavreg2[128]{};
                if (tones_now.num_wavs && reg1_nz) {
                    synthesize_waves(waves_prev, tones_now, tones_now.curr_env,
                                     (waves_prev.invert_phase[sb] & c) != 0, 128, wavreg1);
                }
                if (tones_next.num_wavs && reg2_nz) {
                    synthesize_waves(waves_cur, tones_next, tones_next.curr_env,
                                     (waves_cur.invert_phase[sb] & c) != 0, 0, wavreg2);
                }

                if (tones_now.num_wavs && tones_next.num_wavs && reg1_nz && reg2_nz) {
                    for (int32_t i = 0; i < 128; ++i) {
                        wavreg1[i] *= g_hann_window[128 + i];
                        wavreg2[i] *= g_hann_window[i];
                    }
                } else {
                    if (tones_now.num_wavs && !tones_now.curr_env.has_stop_point) {
                        for (int32_t i = 0; i < 128; ++i) wavreg1[i] *= g_hann_window[128 + i];
                    }
                    if (tones_next.num_wavs && !tones_next.curr_env.has_start_point) {
                        for (int32_t i = 0; i < 128; ++i) wavreg2[i] *= g_hann_window[i];
                    }
                }

                float* dst = &scratch.time_buf[c][sb * 128];
                for (int32_t i = 0; i < 128; ++i) {
                    dst[i] += wavreg1[i] + wavreg2[i];
                }
            }
        }

        // 16-band IPQF synthesis filterbank
        run_ipqf(ipqf_[c], scratch.time_buf[c], out_pcm[c]);
    }

    if (num_channels == 1) {
        std::memcpy(out_pcm[1], out_pcm[0], kFrameSamples * sizeof(float));
    }

    // Flip double-buffered history indexes
    for (int32_t c = 0; c < num_channels; ++c) {
        ch_[c].wnd_cur ^= 1u;
        ch_[c].gain_cur ^= 1u;
        ch_[c].tones_cur ^= 1u;
    }
    waves_cur_ ^= 1u;
    return true;
}

// ============================================================================
// PspAtracEngine (Multi-slot sceAtrac3plus HLE)
// ============================================================================

void PspAtracEngine::reset() noexcept {
    Atrac3pDecoder::ensure_static_tables();
    for (auto& s : slots_) {
        s = Slot{};
    }
}

bool PspAtracEngine::valid_slot(int32_t id) const noexcept {
    return id >= 0 && static_cast<uint32_t>(id) < kMaxSlots && slots_[static_cast<uint32_t>(id)].active;
}

int32_t PspAtracEngine::compute_remain_frames(const Slot& s) const noexcept {
    if (s.resident || s.file_write_pos >= s.file_size) {
        return -1;  // All remaining file data is resident in memory
    }
    if (s.block_align == 0u) return 0;
    return static_cast<int32_t>(s.buffered_bytes / s.block_align);
}

int32_t PspAtracEngine::alloc_id() noexcept {
    for (uint32_t i = 0u; i < kMaxSlots; ++i) {
        if (!slots_[i].active) {
            slots_[i] = Slot{};
            slots_[i].active = true;
            return static_cast<int32_t>(i);
        }
    }
    return static_cast<int32_t>(kErrNoMoreId);
}

int32_t PspAtracEngine::set_data_and_get_id(const core::PspMemory& mem,
                                            uint32_t buf_va,
                                            uint32_t read_size,
                                            uint32_t buf_size,
                                            int32_t fixed_id) noexcept {
    if (buf_va == 0u || read_size < 44u || buf_size < read_size) {
        return static_cast<int32_t>(kErrBufferTooSmall);
    }

    int32_t id = fixed_id;
    if (id < 0) {
        for (uint32_t i = 0u; i < kMaxSlots; ++i) {
            if (!slots_[i].active) {
                id = static_cast<int32_t>(i);
                break;
            }
        }
        if (id < 0) {
            return static_cast<int32_t>(kErrNoMoreId);
        }
    } else if (static_cast<uint32_t>(id) >= kMaxSlots) {
        return static_cast<int32_t>(kErrBadAtracId);
    }

    Slot& s = slots_[static_cast<uint32_t>(id)];
    s = Slot{};
    s.active = true;
    s.buf_va = buf_va;
    s.buf_size = buf_size;
    s.output_channels = 2u;  // PSP sceAtrac3plus default output is stereo

    // Parse RIFF / WAVE header from guest RAM
    uint8_t hdr[512]{};
    const uint32_t hdr_len = std::min<uint32_t>(read_size, static_cast<uint32_t>(sizeof(hdr)));
    for (uint32_t i = 0u; i < hdr_len; ++i) {
        hdr[i] = mem.read8(buf_va + i);
    }

    auto rd16 = [&](uint32_t off) noexcept -> uint16_t {
        return static_cast<uint16_t>(hdr[off]) | (static_cast<uint16_t>(hdr[off + 1u]) << 8);
    };
    auto rd32 = [&](uint32_t off) noexcept -> uint32_t {
        return static_cast<uint32_t>(hdr[off]) |
               (static_cast<uint32_t>(hdr[off + 1u]) << 8) |
               (static_cast<uint32_t>(hdr[off + 2u]) << 16) |
               (static_cast<uint32_t>(hdr[off + 3u]) << 24);
    };

    if (hdr_len >= 16u &&
        std::memcmp(hdr, "RIFF", 4u) == 0 &&
        std::memcmp(hdr + 8u, "WAVE", 4u) == 0) {
        const uint32_t riff_len = rd32(4u);
        s.file_size = riff_len + 8u;

        uint32_t pos = 12u;
        bool has_fmt = false;
        bool has_data = false;
        uint32_t fact_samples = 0u;
        uint32_t fact_delay = 0u;

        while (pos + 8u <= hdr_len) {
            const uint32_t csz = rd32(pos + 4u);
            if (std::memcmp(hdr + pos, "fmt ", 4u) == 0 && pos + 8u + 16u <= hdr_len) {
                const uint16_t fmt_tag = rd16(pos + 8u);
                const uint16_t ch = rd16(pos + 10u);
                const uint32_t sr = rd32(pos + 12u);
                const uint16_t ba = rd16(pos + 20u);
                s.channels = (ch == 1u) ? 1u : 2u;
                s.sample_rate = (sr != 0u) ? sr : 44100u;
                s.block_align = (ba >= 8u && ba <= 2048u) ? ba : 376u;
                // ATRAC3+ uses WAVEFORMATEXTENSIBLE (0xFFFE) with GUID E923AABF-CB58-4471-A119-FFFA01E4CE62
                if (fmt_tag == 0xFFFEu && pos + 8u + 40u <= hdr_len) {
                    static constexpr uint8_t kAtrac3pGuid[16] = {
                        0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44,
                        0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62
                    };
                    if (std::memcmp(hdr + pos + 8u + 24u, kAtrac3pGuid, 16u) == 0) {
                        s.valid_atrac3p = true;
                    }
                }
                has_fmt = true;
            } else if (std::memcmp(hdr + pos, "fact", 4u) == 0 && pos + 8u + 8u <= hdr_len) {
                fact_samples = rd32(pos + 8u);
                fact_delay = rd32(pos + 12u);
            } else if (std::memcmp(hdr + pos, "smpl", 4u) == 0 && pos + 8u + 36u <= hdr_len) {
                const uint32_t nloops = rd32(pos + 8u + 28u);
                if (nloops > 0u && pos + 8u + 36u + 24u <= hdr_len) {
                    s.loop_start_sample = static_cast<int32_t>(rd32(pos + 8u + 36u + 8u));
                    s.loop_end_sample = static_cast<int32_t>(rd32(pos + 8u + 36u + 12u));
                }
            } else if (std::memcmp(hdr + pos, "data", 4u) == 0) {
                s.data_offset = pos + 8u;
                s.data_size = csz;
                has_data = true;
                break;
            }
            if (csz > 0x10000000u) break;
            pos += 8u + csz + (csz & 1u);
        }

        if (has_fmt && has_data) {
            const uint32_t total_frames = (s.block_align > 0u) ? (s.data_size / s.block_align) : 0u;
            const uint32_t raw_total = total_frames * Atrac3pDecoder::kFrameSamples;
            s.delay_samples = (fact_delay < raw_total) ? fact_delay : 0u;
            if (fact_samples > 0u && fact_samples <= raw_total) {
                s.end_sample = fact_samples;
            } else if (raw_total > s.delay_samples) {
                s.end_sample = raw_total - s.delay_samples;
            } else {
                s.end_sample = raw_total;
            }
            // Adjust smpl loop points from file-raw sample coordinates into post-delay coordinates if needed
            if (s.loop_start_sample >= 0 && s.loop_end_sample > s.loop_start_sample) {
                if (static_cast<uint32_t>(s.loop_start_sample) >= s.delay_samples) {
                    s.loop_start_sample -= static_cast<int32_t>(s.delay_samples);
                    s.loop_end_sample -= static_cast<int32_t>(s.delay_samples);
                }
            }
        }
    }

    if (s.data_offset == 0u || s.data_offset > read_size) {
        s.data_offset = 0u;
        s.data_size = read_size;
        s.file_size = read_size;
    }

    s.resident = (read_size >= s.data_offset + s.data_size) || (read_size >= s.file_size);
    s.read_off = s.data_offset;
    s.write_off = read_size % s.buf_size;
    s.buffered_bytes = (read_size > s.data_offset) ? (read_size - s.data_offset) : 0u;
    s.file_write_pos = read_size;
    s.cur_frame = 0u;
    s.current_sample = 0u;
    s.skip_samples = s.delay_samples;
    s.finished = false;
    s.decoder.reset(s.channels);

    return id;
}

int32_t PspAtracEngine::release_id(int32_t id) noexcept {
    if (!valid_slot(id)) {
        return static_cast<int32_t>(kErrBadAtracId);
    }
    slots_[static_cast<uint32_t>(id)] = Slot{};
    return 0;
}

bool PspAtracEngine::read_packet(const core::PspMemory& mem, Slot& s, uint8_t* dst, uint32_t len) noexcept {
    if (len == 0u || len > 2048u) return false;
    if (s.resident) {
        const uint32_t byte_pos = s.data_offset + s.cur_frame * s.block_align;
        if (byte_pos + len > s.data_offset + s.data_size) {
            return false;
        }
        if (const uint8_t* p = mem.translate(s.buf_va + byte_pos, len)) {
            std::memcpy(dst, p, len);
        } else {
            for (uint32_t i = 0u; i < len; ++i) dst[i] = mem.read8(s.buf_va + byte_pos + i);
        }
        ++s.cur_frame;
        return true;
    }

    if (s.buffered_bytes < len) {
        return false;
    }
    const uint32_t first = std::min(len, s.buf_size - s.read_off);
    if (const uint8_t* p = mem.translate(s.buf_va + s.read_off, first)) {
        std::memcpy(dst, p, first);
    } else {
        for (uint32_t i = 0u; i < first; ++i) dst[i] = mem.read8(s.buf_va + s.read_off + i);
    }
    if (first < len) {
        const uint32_t second = len - first;
        if (const uint8_t* p = mem.translate(s.buf_va, second)) {
            std::memcpy(dst + first, p, second);
        } else {
            for (uint32_t i = 0u; i < second; ++i) dst[first + i] = mem.read8(s.buf_va + i);
        }
    }
    s.read_off = (s.read_off + len) % s.buf_size;
    s.buffered_bytes -= len;
    ++s.cur_frame;
    return true;
}

uint32_t PspAtracEngine::decode_data(core::PspMemory& mem,
                                     int32_t id,
                                     uint32_t out_va,
                                     uint32_t* out_samples,
                                     uint32_t* out_finish,
                                     int32_t* out_remain) noexcept {
    if (!valid_slot(id)) {
        return kErrBadAtracId;
    }
    Slot& s = slots_[static_cast<uint32_t>(id)];
    if (s.finished) {
        if (out_samples) *out_samples = 0u;
        if (out_finish) *out_finish = 1u;
        if (out_remain) *out_remain = 0;
        return kErrAllDataDecoded;
    }

    uint32_t produced = 0u;
    uint32_t finished_now = 0u;
    uint8_t pkt[2048]{};

    // If initial codec priming delay exceeds a full 2048-sample frame, decode until we have audio to output.
    for (int attempt = 0; attempt < 4 && produced == 0u && !finished_now; ++attempt) {
        if (!read_packet(mem, s, pkt, s.block_align)) {
            // Reached end of data or underrun
            if (s.resident || s.file_write_pos >= s.file_size) {
                if (s.loop_num != 0) {
                    if (s.loop_num > 0) --s.loop_num;
                    const uint32_t target_raw = (s.loop_start_sample >= 0)
                        ? (static_cast<uint32_t>(s.loop_start_sample) + s.delay_samples)
                        : s.delay_samples;
                    s.cur_frame = target_raw / Atrac3pDecoder::kFrameSamples;
                    s.skip_samples = target_raw % Atrac3pDecoder::kFrameSamples;
                    s.current_sample = (s.loop_start_sample >= 0) ? static_cast<uint32_t>(s.loop_start_sample) : 0u;
                    s.decoder.reset(s.channels);
                    if (!s.resident) {
                        const uint32_t target_byte = s.data_offset + s.cur_frame * s.block_align;
                        s.read_off = 0u;
                        s.write_off = 0u;
                        s.buffered_bytes = 0u;
                        s.file_write_pos = target_byte;
                        std::memset(scratch_.out_buf, 0, sizeof(scratch_.out_buf));
                        produced = Atrac3pDecoder::kFrameSamples;
                        break;
                    }
                    continue;
                }
                s.finished = true;
                finished_now = 1u;
                break;
            }
            // Streaming buffer momentarily dry: emit silence so game can call GetStreamDataInfo/AddStreamData
            std::memset(scratch_.out_buf, 0, sizeof(scratch_.out_buf));
            produced = Atrac3pDecoder::kFrameSamples;
            break;
        }

        const bool ok = s.valid_atrac3p &&
            s.decoder.decode_frame(pkt, s.block_align, scratch_, scratch_.out_buf);
        if (!ok) {
            std::memset(scratch_.out_buf, 0, sizeof(scratch_.out_buf));
        }

        uint32_t frame_start = 0u;
        uint32_t frame_count = Atrac3pDecoder::kFrameSamples;
        if (s.skip_samples >= frame_count) {
            s.skip_samples -= frame_count;
            continue;
        }
        if (s.skip_samples > 0u) {
            frame_start = s.skip_samples;
            frame_count -= s.skip_samples;
            s.skip_samples = 0u;
        }

        // Check loop end or stream end
        const uint32_t limit_sample =
            (s.loop_num != 0 && s.loop_end_sample > 0 && static_cast<uint32_t>(s.loop_end_sample) < s.end_sample)
            ? static_cast<uint32_t>(s.loop_end_sample + 1)
            : s.end_sample;

        bool hit_end = false;
        if (limit_sample > 0u && s.current_sample + frame_count >= limit_sample) {
            frame_count = (limit_sample > s.current_sample) ? (limit_sample - s.current_sample) : 0u;
            hit_end = true;
        }

        if (out_va != 0u && frame_count > 0u) {
            const uint32_t out_bytes = frame_count * s.output_channels * 2u;
            int16_t pcm_tmp[Atrac3pDecoder::kFrameSamples * 2u];
            if (s.output_channels == 2u) {
                for (uint32_t i = 0u; i < frame_count; ++i) {
                    pcm_tmp[i * 2u + 0u] = float_to_pcm16(scratch_.out_buf[0][frame_start + i]);
                    pcm_tmp[i * 2u + 1u] = float_to_pcm16(scratch_.out_buf[1][frame_start + i]);
                }
            } else {
                for (uint32_t i = 0u; i < frame_count; ++i) {
                    pcm_tmp[i] = float_to_pcm16(scratch_.out_buf[0][frame_start + i]);
                }
            }
            if (uint8_t* dst = mem.translate(out_va, out_bytes)) {
                std::memcpy(dst, pcm_tmp, out_bytes);
            } else {
                const auto* src_bytes = reinterpret_cast<const uint8_t*>(pcm_tmp);
                for (uint32_t i = 0u; i < out_bytes; ++i) mem.write8(out_va + i, src_bytes[i]);
            }
        }

        produced = frame_count;
        s.current_sample += frame_count;

        if (hit_end) {
            if (s.loop_num != 0) {
                if (s.loop_num > 0) --s.loop_num;
                const uint32_t target_raw = (s.loop_start_sample >= 0)
                    ? (static_cast<uint32_t>(s.loop_start_sample) + s.delay_samples)
                    : s.delay_samples;
                s.cur_frame = target_raw / Atrac3pDecoder::kFrameSamples;
                s.skip_samples = target_raw % Atrac3pDecoder::kFrameSamples;
                s.current_sample = (s.loop_start_sample >= 0) ? static_cast<uint32_t>(s.loop_start_sample) : 0u;
                if (!s.resident) {
                    const uint32_t target_byte = s.data_offset + s.cur_frame * s.block_align;
                    s.read_off = 0u;
                    s.write_off = 0u;
                    s.buffered_bytes = 0u;
                    s.file_write_pos = target_byte;
                }
                s.decoder.reset(s.channels);
            } else {
                s.finished = true;
                finished_now = 1u;
            }
        }
    }

    if (out_samples) *out_samples = produced;
    if (out_finish) *out_finish = finished_now;
    if (out_remain) *out_remain = finished_now ? 0 : compute_remain_frames(s);
    return 0u;
}

uint32_t PspAtracEngine::get_remain_frame(int32_t id, int32_t* out_remain) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    const Slot& s = slots_[static_cast<uint32_t>(id)];
    if (out_remain) *out_remain = s.finished ? 0 : compute_remain_frames(s);
    return 0u;
}

uint32_t PspAtracEngine::get_stream_data_info(int32_t id,
                                              uint32_t* out_write_ptr,
                                              uint32_t* out_writable_bytes,
                                              uint32_t* out_read_pos) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    const Slot& s = slots_[static_cast<uint32_t>(id)];
    if (s.resident || s.file_write_pos >= s.file_size) {
        if (out_write_ptr) *out_write_ptr = s.buf_va;
        if (out_writable_bytes) *out_writable_bytes = 0u;
        if (out_read_pos) *out_read_pos = s.file_size;
        return 0u;
    }
    const uint32_t free_space = (s.buf_size > s.buffered_bytes) ? (s.buf_size - s.buffered_bytes) : 0u;
    const uint32_t contig = s.buf_size - s.write_off;
    const uint32_t file_rem = s.file_size - s.file_write_pos;
    const uint32_t writable = std::min({free_space, contig, file_rem});
    if (out_write_ptr) *out_write_ptr = s.buf_va + s.write_off;
    if (out_writable_bytes) *out_writable_bytes = writable;
    if (out_read_pos) *out_read_pos = s.file_write_pos;
    return 0u;
}

uint32_t PspAtracEngine::add_stream_data(int32_t id, uint32_t bytes_to_add) noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    Slot& s = slots_[static_cast<uint32_t>(id)];
    if (s.resident || bytes_to_add == 0u) return 0u;
    const uint32_t free_space = (s.buf_size > s.buffered_bytes) ? (s.buf_size - s.buffered_bytes) : 0u;
    const uint32_t added = std::min(bytes_to_add, free_space);
    s.write_off = (s.write_off + added) % s.buf_size;
    s.buffered_bytes += added;
    s.file_write_pos += added;
    return 0u;
}

uint32_t PspAtracEngine::set_loop_num(int32_t id, int32_t loop_num) noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    slots_[static_cast<uint32_t>(id)].loop_num = loop_num;
    return 0u;
}

uint32_t PspAtracEngine::get_loop_status(int32_t id, int32_t* out_loop_num, uint32_t* out_loop_status) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    const Slot& s = slots_[static_cast<uint32_t>(id)];
    if (out_loop_num) *out_loop_num = s.loop_num;
    if (out_loop_status) *out_loop_status = (s.loop_start_sample >= 0 && s.loop_end_sample > s.loop_start_sample) ? 1u : 0u;
    return 0u;
}

uint32_t PspAtracEngine::is_second_buffer_needed(int32_t id) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    return 0u;
}

uint32_t PspAtracEngine::get_second_buffer_info(int32_t id, uint32_t* out_pos, uint32_t* out_bytes) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    if (out_pos) *out_pos = 0u;
    if (out_bytes) *out_bytes = 0u;
    return 0u;
}

uint32_t PspAtracEngine::set_second_buffer(int32_t id, uint32_t, uint32_t) noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    return 0u;
}

uint32_t PspAtracEngine::get_max_sample(int32_t id, uint32_t* out_val) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    if (out_val) *out_val = Atrac3pDecoder::kFrameSamples;
    return 0u;
}

uint32_t PspAtracEngine::get_next_sample(int32_t id, uint32_t* out_val) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    const Slot& s = slots_[static_cast<uint32_t>(id)];
    if (out_val) {
        if (s.finished) *out_val = 0u;
        else {
            const uint32_t rem = (s.end_sample > s.current_sample) ? (s.end_sample - s.current_sample) : 0u;
            *out_val = std::min<uint32_t>(rem, Atrac3pDecoder::kFrameSamples);
        }
    }
    return 0u;
}

uint32_t PspAtracEngine::get_channel(int32_t id, uint32_t* out_val) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    if (out_val) *out_val = slots_[static_cast<uint32_t>(id)].channels;
    return 0u;
}

uint32_t PspAtracEngine::get_output_channel(int32_t id, uint32_t* out_val) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    if (out_val) *out_val = slots_[static_cast<uint32_t>(id)].output_channels;
    return 0u;
}

uint32_t PspAtracEngine::set_output_channel(int32_t id, uint32_t channels) noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    slots_[static_cast<uint32_t>(id)].output_channels = (channels == 1u) ? 1u : 2u;
    return 0u;
}

uint32_t PspAtracEngine::get_sound_sample(int32_t id,
                                          uint32_t* out_end,
                                          int32_t* out_loop_start,
                                          int32_t* out_loop_end) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    const Slot& s = slots_[static_cast<uint32_t>(id)];
    if (out_end) *out_end = s.end_sample;
    if (out_loop_start) *out_loop_start = s.loop_start_sample;
    if (out_loop_end) *out_loop_end = s.loop_end_sample;
    return 0u;
}

uint32_t PspAtracEngine::get_next_decode_position(int32_t id, uint32_t* out_pos) const noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    const Slot& s = slots_[static_cast<uint32_t>(id)];
    if (s.finished) return kErrAllDataDecoded;
    if (out_pos) *out_pos = s.current_sample;
    return 0u;
}

uint32_t PspAtracEngine::reset_play_position(const core::PspMemory&, int32_t id, uint32_t sample) noexcept {
    if (!valid_slot(id)) return kErrBadAtracId;
    Slot& s = slots_[static_cast<uint32_t>(id)];
    const uint32_t target_raw = sample + s.delay_samples;
    s.cur_frame = target_raw / Atrac3pDecoder::kFrameSamples;
    s.skip_samples = target_raw % Atrac3pDecoder::kFrameSamples;
    s.current_sample = sample;
    s.finished = false;
    if (!s.resident) {
        s.read_off = 0u;
        s.write_off = 0u;
        s.buffered_bytes = 0u;
        s.file_write_pos = s.data_offset + s.cur_frame * s.block_align;
    }
    s.decoder.reset(s.channels);
    return 0u;
}

}  // namespace p5psp::audio
