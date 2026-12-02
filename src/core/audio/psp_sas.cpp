#include "core/audio/psp_sas.hpp"

#include <algorithm>
#include <cstring>

namespace p5psp::audio {

namespace {

// Standard Sony PS-ADPCM / VAG 2-tap prediction coefficients (scaled by 64).
constexpr int32_t kVagFilter0[5] = {0, 60, 115, 98, 122};
constexpr int32_t kVagFilter1[5] = {0, 0, -52, -55, -60};

[[nodiscard]] inline int16_t clamp_s16(int32_t v) noexcept {
    if (v < -32768) return -32768;
    if (v > 32767) return 32767;
    return static_cast<int16_t>(v);
}

[[nodiscard]] uint32_t simple_rate_to_sas_rate(uint32_t code, bool is_release) noexcept {
    // Approximate PSP hardware SPU simple ADSR rate curve into per-sample 30-bit steps.
    const uint32_t max_code = is_release ? 31u : 127u;
    if (code >= max_code) {
        return 0u;  // Infinite / hold
    }
    if (code == 0u) {
        return 0x7FFFFFFFu;  // Instant
    }
    const uint32_t shift = is_release ? (code >> 1) : (code >> 2);
    if (shift >= 24u) {
        return 0x400u;
    }
    return 0x40000000u >> shift;
}

}  // namespace

void PspSasEngine::reset() noexcept {
    for (auto& v : voices_) {
        v = Voice{};
    }
    grain_ = 256u;
    max_voices_ = kMaxVoices;
    output_mode_ = 0u;
    sample_rate_ = 44100u;
    samples_rendered_ = 0u;
    last_peak_amplitude_ = 0u;
    peak_since_consume_ = 0u;
}

void PspSasEngine::init(uint32_t grain, uint32_t max_voices, uint32_t output_mode, uint32_t sample_rate) noexcept {
    reset();
    set_grain(grain);
    max_voices_ = std::clamp(max_voices, 1u, kMaxVoices);
    output_mode_ = output_mode;
    sample_rate_ = (sample_rate != 0u) ? sample_rate : 44100u;
}

void PspSasEngine::set_grain(uint32_t grain) noexcept {
    if (grain < 64u) grain = 64u;
    if (grain > kMaxGrain) grain = kMaxGrain;
    grain_ = grain;
}

void PspSasEngine::set_voice_vag(uint32_t voice, uint32_t addr, uint32_t size, uint32_t loop_mode) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    v.type = (addr != 0u && size >= 16u) ? VoiceType::Vag : VoiceType::None;
    v.start_addr = addr;
    v.size_bytes = size;
    v.loop_enabled = (loop_mode != 0u);
    v.cur_block_addr = addr;
    v.loop_block_addr = addr;
    v.vag_hist1 = 0;
    v.vag_hist2 = 0;
    v.vag_sample_idx = 28u;
    v.vag_block_end = false;
    v.vag_block_loop = false;
    v.frac_pos = 0u;
    v.primed = false;
    if (v.type == VoiceType::None) {
        v.playing = false;
        v.ended = true;
    }
}

void PspSasEngine::set_voice_pcm(uint32_t voice, uint32_t addr, uint32_t sample_count, int32_t loop_start) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    v.type = (addr != 0u && sample_count > 0u) ? VoiceType::Pcm : VoiceType::None;
    v.start_addr = addr;
    v.pcm_samples = sample_count;
    v.pcm_loop_start = loop_start;
    v.pcm_pos = 0u;
    v.loop_enabled = (loop_start >= 0);
    v.frac_pos = 0u;
    v.primed = false;
    if (v.type == VoiceType::None) {
        v.playing = false;
        v.ended = true;
    }
}

void PspSasEngine::set_voice_noise(uint32_t voice, uint32_t clock) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    v.type = VoiceType::Noise;
    v.noise_clock = clock & 0x3Fu;
    v.primed = false;
}

void PspSasEngine::set_pitch(uint32_t voice, uint32_t pitch) noexcept {
    if (voice >= kMaxVoices) return;
    voices_[voice].pitch = std::clamp(pitch, 1u, 0x4000u);
}

void PspSasEngine::set_volume(uint32_t voice, int32_t left, int32_t right, int32_t eff_left, int32_t eff_right) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    v.vol_left = std::clamp(left, -0x1000, 0x1000);
    v.vol_right = std::clamp(right, -0x1000, 0x1000);
    v.eff_left = std::clamp(eff_left, -0x1000, 0x1000);
    v.eff_right = std::clamp(eff_right, -0x1000, 0x1000);
}

void PspSasEngine::set_adsr(uint32_t voice, uint32_t flag, uint32_t a, uint32_t d, uint32_t s, uint32_t r) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    if ((flag & 1u) != 0u) v.attack_rate = a;
    if ((flag & 2u) != 0u) v.decay_rate = d;
    if ((flag & 4u) != 0u) v.sustain_rate = s;
    if ((flag & 8u) != 0u) v.release_rate = r;
}

void PspSasEngine::set_adsr_mode(uint32_t voice, uint32_t flag, uint32_t am, uint32_t dm, uint32_t sm, uint32_t rm) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    if ((flag & 1u) != 0u) v.attack_mode = am;
    if ((flag & 2u) != 0u) v.decay_mode = dm;
    if ((flag & 4u) != 0u) v.sustain_mode = sm;
    if ((flag & 8u) != 0u) v.release_mode = rm;
}

void PspSasEngine::set_simple_adsr(uint32_t voice, uint32_t adsr1, uint32_t adsr2) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    const uint32_t sl_code = adsr1 & 0xFu;
    const uint32_t dr_code = (adsr1 >> 4) & 0xFu;
    const uint32_t ar_code = (adsr1 >> 8) & 0x7Fu;
    const uint32_t rr_code = adsr2 & 0x1Fu;
    const uint32_t sr_code = (adsr2 >> 6) & 0x7Fu;

    v.sustain_level = static_cast<int32_t>((sl_code + 1u) * (static_cast<uint32_t>(kMaxEnvelope) >> 4));
    v.attack_rate = simple_rate_to_sas_rate(ar_code, false);
    v.decay_rate = simple_rate_to_sas_rate(dr_code << 3, false);
    v.sustain_rate = simple_rate_to_sas_rate(sr_code, false);
    v.release_rate = simple_rate_to_sas_rate(rr_code, true);
    v.attack_mode = ((adsr1 >> 15) & 1u) ? 2u : 0u;
    v.decay_mode = 3u;
    v.sustain_mode = ((adsr2 >> 14) & 1u) ? (((adsr2 >> 15) & 1u) ? 3u : 1u) : (((adsr2 >> 15) & 1u) ? 2u : 0u);
    v.release_mode = ((adsr2 >> 5) & 1u) ? 3u : 1u;
}

void PspSasEngine::set_sustain_level(uint32_t voice, uint32_t sl) noexcept {
    if (voice >= kMaxVoices) return;
    voices_[voice].sustain_level = std::clamp<int32_t>(static_cast<int32_t>(sl), 0, kMaxEnvelope);
}

void PspSasEngine::key_on(uint32_t voice) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    if (v.type == VoiceType::None) {
        v.playing = false;
        v.ended = true;
        return;
    }
    v.playing = true;
    v.ended = false;
    v.cur_block_addr = v.start_addr;
    v.loop_block_addr = v.start_addr;
    v.vag_hist1 = 0;
    v.vag_hist2 = 0;
    v.vag_sample_idx = 28u;
    v.vag_block_end = false;
    v.vag_block_loop = false;
    v.pcm_pos = 0u;
    v.frac_pos = 0u;
    v.primed = false;
    v.env_stage = EnvStage::Attack;
    v.env_height = 0;
}

void PspSasEngine::key_off(uint32_t voice) noexcept {
    if (voice >= kMaxVoices) return;
    Voice& v = voices_[voice];
    if (v.playing) {
        v.env_stage = EnvStage::Release;
    }
}

void PspSasEngine::set_pause(uint32_t voice_mask, bool pause) noexcept {
    for (uint32_t i = 0u; i < kMaxVoices; ++i) {
        if ((voice_mask & (1u << i)) != 0u) {
            voices_[i].paused = pause;
        }
    }
}

uint32_t PspSasEngine::end_flags() const noexcept {
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < kMaxVoices; ++i) {
        if (voices_[i].ended) {
            mask |= (1u << i);
        }
    }
    return mask;
}

uint32_t PspSasEngine::pause_flags() const noexcept {
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < kMaxVoices; ++i) {
        if (voices_[i].paused) {
            mask |= (1u << i);
        }
    }
    return mask;
}

int32_t PspSasEngine::envelope_height(uint32_t voice) const noexcept {
    if (voice >= kMaxVoices) return 0;
    return voices_[voice].env_height;
}

void PspSasEngine::get_all_envelope_heights(core::PspMemory& mem, uint32_t out_addr) const noexcept {
    if (out_addr == 0u || !mem.is_valid_range(out_addr, kMaxVoices * 4u)) {
        return;
    }
    for (uint32_t i = 0u; i < kMaxVoices; ++i) {
        mem.write32(out_addr + i * 4u, static_cast<uint32_t>(voices_[i].env_height));
    }
}

bool PspSasEngine::decode_next_vag_block(const core::PspMemory& mem, Voice& v) noexcept {
    if (v.vag_block_end) {
        // Real PSP SPU hardware only loops when BOTH the VAG block carries the LOOP_REPEAT
        // bit (flags == 0x03) AND __sceSasSetVoice enabled loop_mode != 0.
        // One-shot VAG streams end with flags == 0x01 (no 0x02 bit) even when loop_mode == 1!
        if (v.vag_block_loop && v.loop_enabled) {
            v.cur_block_addr = v.loop_block_addr;
            v.vag_block_end = false;
            v.vag_block_loop = false;
        } else {
            return false;
        }
    }

    const uint32_t end_addr = v.start_addr + v.size_bytes;
    if (v.cur_block_addr + 16u > end_addr || !mem.is_valid_range(v.cur_block_addr, 16u)) {
        return false;
    }

    uint8_t blk[16];
    if (const uint8_t* p = mem.translate(v.cur_block_addr, 16u)) {
        std::memcpy(blk, p, 16u);
    } else {
        for (uint32_t i = 0u; i < 16u; ++i) {
            blk[i] = mem.read8(v.cur_block_addr + i);
        }
    }

    const uint32_t flags = blk[1];
    if (flags == 0x07u) {
        // Explicit silent end-of-stream marker block in PSP VAG streams.
        return false;
    }
    if ((flags & 0x04u) != 0u) {
        v.loop_block_addr = v.cur_block_addr;
    }
    v.vag_block_end = ((flags & 0x01u) != 0u);
    v.vag_block_loop = ((flags & 0x03u) == 0x03u);

    uint32_t shift = blk[0] & 0x0Fu;
    if (shift > 12u) shift = 9u;
    uint32_t pred = (blk[0] >> 4) & 0x0Fu;
    if (pred > 4u) pred = 0u;

    const int32_t f0 = kVagFilter0[pred];
    const int32_t f1 = kVagFilter1[pred];
    int32_t h1 = v.vag_hist1;
    int32_t h2 = v.vag_hist2;

    for (uint32_t i = 0u; i < 14u; ++i) {
        const uint8_t byte = blk[2u + i];
        const int32_t n0 = static_cast<int16_t>((byte & 0x0Fu) << 12) >> shift;
        const int32_t s0 = clamp_s16(n0 + ((h1 * f0 + h2 * f1 + 32) >> 6));
        h2 = h1;
        h1 = s0;
        v.vag_block[i * 2u] = static_cast<int16_t>(s0);

        const int32_t n1 = static_cast<int16_t>((byte & 0xF0u) << 8) >> shift;
        const int32_t s1 = clamp_s16(n1 + ((h1 * f0 + h2 * f1 + 32) >> 6));
        h2 = h1;
        h1 = s1;
        v.vag_block[i * 2u + 1u] = static_cast<int16_t>(s1);
    }

    v.vag_hist1 = h1;
    v.vag_hist2 = h2;
    v.cur_block_addr += 16u;
    v.vag_sample_idx = 0u;
    return true;
}

int16_t PspSasEngine::pull_raw_sample(const core::PspMemory& mem, Voice& v) noexcept {
    if (v.type == VoiceType::Vag) {
        if (v.vag_sample_idx >= 28u) {
            if (!decode_next_vag_block(mem, v)) {
                v.playing = false;
                v.ended = true;
                v.env_stage = EnvStage::Off;
                v.env_height = 0;
                return 0;
            }
        }
        return v.vag_block[v.vag_sample_idx++];
    }
    if (v.type == VoiceType::Pcm) {
        if (v.pcm_pos >= v.pcm_samples) {
            if (v.pcm_loop_start >= 0 && static_cast<uint32_t>(v.pcm_loop_start) < v.pcm_samples) {
                v.pcm_pos = static_cast<uint32_t>(v.pcm_loop_start);
            } else {
                v.playing = false;
                v.ended = true;
                v.env_stage = EnvStage::Off;
                v.env_height = 0;
                return 0;
            }
        }
        const int16_t s = static_cast<int16_t>(mem.read16(v.start_addr + v.pcm_pos * 2u));
        ++v.pcm_pos;
        return s;
    }
    if (v.type == VoiceType::Noise) {
        const uint32_t bit = ((v.noise_state >> 0) ^ (v.noise_state >> 2) ^
                              (v.noise_state >> 3) ^ (v.noise_state >> 5)) & 1u;
        v.noise_state = (v.noise_state >> 1) | (bit << 15);
        return static_cast<int16_t>(static_cast<int32_t>(v.noise_state) - 32768);
    }
    return 0;
}

void PspSasEngine::step_envelope(Voice& v) noexcept {
    switch (v.env_stage) {
        case EnvStage::Off:
            v.env_height = 0;
            break;
        case EnvStage::Attack: {
            if (v.attack_rate == 0u || v.attack_rate >= static_cast<uint32_t>(kMaxEnvelope)) {
                v.env_height = kMaxEnvelope;
                v.env_stage = EnvStage::Decay;
            } else {
                const int64_t next = static_cast<int64_t>(v.env_height) + static_cast<int64_t>(v.attack_rate);
                if (next >= kMaxEnvelope) {
                    v.env_height = kMaxEnvelope;
                    v.env_stage = EnvStage::Decay;
                } else {
                    v.env_height = static_cast<int32_t>(next);
                }
            }
            break;
        }
        case EnvStage::Decay: {
            if (v.env_height <= v.sustain_level || v.decay_rate == 0u) {
                v.env_height = v.sustain_level;
                v.env_stage = EnvStage::Sustain;
            } else {
                int64_t step = static_cast<int64_t>(v.decay_rate);
                if (v.decay_mode == 3u) {
                    step = std::max<int64_t>(1, (step * v.env_height) >> 30);
                }
                const int64_t next = static_cast<int64_t>(v.env_height) - step;
                if (next <= v.sustain_level) {
                    v.env_height = v.sustain_level;
                    v.env_stage = EnvStage::Sustain;
                } else {
                    v.env_height = static_cast<int32_t>(next);
                }
            }
            break;
        }
        case EnvStage::Sustain: {
            if (v.sustain_rate == 0u) {
                break;
            }
            const bool dec = (v.sustain_mode == 1u || v.sustain_mode == 3u);
            int64_t step = static_cast<int64_t>(v.sustain_rate);
            if (v.sustain_mode == 3u) {
                step = std::max<int64_t>(1, (step * v.env_height) >> 30);
            }
            if (dec) {
                v.env_height = static_cast<int32_t>(std::max<int64_t>(0, static_cast<int64_t>(v.env_height) - step));
            } else {
                v.env_height = static_cast<int32_t>(std::min<int64_t>(kMaxEnvelope, static_cast<int64_t>(v.env_height) + step));
            }
            break;
        }
        case EnvStage::Release: {
            if (v.release_rate == 0u || v.release_rate >= static_cast<uint32_t>(kMaxEnvelope)) {
                v.env_height = 0;
            } else {
                int64_t step = static_cast<int64_t>(v.release_rate);
                if (v.release_mode == 3u) {
                    step = std::max<int64_t>(256, (step * v.env_height) >> 30);
                }
                v.env_height = static_cast<int32_t>(std::max<int64_t>(0, static_cast<int64_t>(v.env_height) - step));
            }
            if (v.env_height <= 0) {
                v.env_height = 0;
                v.env_stage = EnvStage::Off;
                v.playing = false;
                v.ended = true;
            }
            break;
        }
    }
}

void PspSasEngine::render(core::PspMemory& mem,
                          uint32_t out_addr,
                          bool mix_existing,
                          int32_t in_lvol,
                          int32_t in_rvol) noexcept {
    if (out_addr == 0u || grain_ == 0u) {
        return;
    }

    const uint32_t n = std::min(grain_, kMaxGrain);
    int32_t mix_l[kMaxGrain];
    int32_t mix_r[kMaxGrain];

    uint8_t* raw = mem.translate(out_addr, n * 4u);
    if (mix_existing) {
        for (uint32_t i = 0u; i < n; ++i) {
            int16_t il = 0, ir = 0;
            if (raw) {
                std::memcpy(&il, raw + i * 4u, 2u);
                std::memcpy(&ir, raw + i * 4u + 2u, 2u);
            } else {
                il = static_cast<int16_t>(mem.read16(out_addr + i * 4u));
                ir = static_cast<int16_t>(mem.read16(out_addr + i * 4u + 2u));
            }
            mix_l[i] = (static_cast<int32_t>(il) * in_lvol) >> 12;
            mix_r[i] = (static_cast<int32_t>(ir) * in_rvol) >> 12;
        }
    } else {
        std::memset(mix_l, 0, n * sizeof(int32_t));
        std::memset(mix_r, 0, n * sizeof(int32_t));
    }

    int32_t sas_voice_peak = 0;

    for (uint32_t vi = 0u; vi < max_voices_; ++vi) {
        Voice& v = voices_[vi];
        if (!v.playing || v.paused || v.ended || v.type == VoiceType::None) {
            continue;
        }
        if (!v.primed) {
            v.cur_sample = pull_raw_sample(mem, v);
            if (!v.playing) continue;
            v.next_sample = pull_raw_sample(mem, v);
            v.primed = true;
        }

        // Use dry voice gain; fall back to wet/effect gain only when dry is muted.
        const int32_t vl = std::clamp((v.vol_left != 0) ? v.vol_left : v.eff_left, -0x1000, 0x1000);
        const int32_t vr = std::clamp((v.vol_right != 0) ? v.vol_right : v.eff_right, -0x1000, 0x1000);

        for (uint32_t i = 0u; i < n; ++i) {
            if (!v.playing || v.ended) break;

            step_envelope(v);
            if (!v.playing) break;

            const int32_t frac = static_cast<int32_t>(v.frac_pos & 0xFFFu);
            const int32_t interp = static_cast<int32_t>(v.cur_sample) +
                                   (((static_cast<int32_t>(v.next_sample) - static_cast<int32_t>(v.cur_sample)) * frac) >> 12);
            const int32_t env15 = v.env_height >> 15;  // 0..32768
            const int32_t scaled = (interp * env15) >> 15;

            const int32_t dl = (scaled * vl) >> 12;
            const int32_t dr = (scaled * vr) >> 12;
            mix_l[i] += dl;
            mix_r[i] += dr;
            if (mix_existing) {
                const int32_t al = (dl < 0) ? -dl : dl;
                const int32_t ar = (dr < 0) ? -dr : dr;
                if (al > sas_voice_peak) sas_voice_peak = al;
                if (ar > sas_voice_peak) sas_voice_peak = ar;
            }

            v.frac_pos += v.pitch;
            while (v.frac_pos >= kUnityPitch) {
                v.frac_pos -= kUnityPitch;
                v.cur_sample = v.next_sample;
                v.next_sample = pull_raw_sample(mem, v);
                if (!v.playing) break;
            }
        }
    }

    int32_t out_peak = 0;
    if (raw) {
        for (uint32_t i = 0u; i < n; ++i) {
            const int16_t ol = clamp_s16(mix_l[i]);
            const int16_t or_ = clamp_s16(mix_r[i]);
            if (!mix_existing) {
                const int32_t al = (ol < 0) ? -static_cast<int32_t>(ol) : static_cast<int32_t>(ol);
                const int32_t ar = (or_ < 0) ? -static_cast<int32_t>(or_) : static_cast<int32_t>(or_);
                if (al > out_peak) out_peak = al;
                if (ar > out_peak) out_peak = ar;
            }
            std::memcpy(raw + i * 4u, &ol, 2u);
            std::memcpy(raw + i * 4u + 2u, &or_, 2u);
        }
    } else {
        for (uint32_t i = 0u; i < n; ++i) {
            const int16_t ol = clamp_s16(mix_l[i]);
            const int16_t or_ = clamp_s16(mix_r[i]);
            if (!mix_existing) {
                const int32_t al = (ol < 0) ? -static_cast<int32_t>(ol) : static_cast<int32_t>(ol);
                const int32_t ar = (or_ < 0) ? -static_cast<int32_t>(or_) : static_cast<int32_t>(or_);
                if (al > out_peak) out_peak = al;
                if (ar > out_peak) out_peak = ar;
            }
            mem.write16(out_addr + i * 4u, static_cast<uint16_t>(ol));
            mem.write16(out_addr + i * 4u + 2u, static_cast<uint16_t>(or_));
        }
    }
    const int32_t grain_peak = std::min<int32_t>(mix_existing ? sas_voice_peak : out_peak, 32767);
    last_peak_amplitude_ = static_cast<uint16_t>(grain_peak);
    if (last_peak_amplitude_ > peak_since_consume_) {
        peak_since_consume_ = last_peak_amplitude_;
    }
    samples_rendered_ += n;
}

}  // namespace p5psp::audio
