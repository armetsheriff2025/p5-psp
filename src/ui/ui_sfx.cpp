#include "ui/ui_sfx.hpp"

#include <algorithm>
#include <cstring>

#include "core/cpu/float_math.hpp"
#include "core/hle/psp_hle.hpp"
#include "platform/pal.hpp"

namespace p5psp::ui {

namespace {

[[nodiscard]] inline uint16_t rd_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

[[nodiscard]] inline uint32_t rd_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

}  // namespace

void UiSoundscape::reset() noexcept {
    for (auto& v : voices_) {
        v = SfxVoice{};
    }
    next_voice_ = 0u;
    haptic_frames_left_ = 0u;
    stop_music();
    platform::set_pad_vibration(0u, 0u);
}

void UiSoundscape::set_music_enabled(bool enabled) noexcept {
    music_enabled_ = enabled;
    if (!enabled) {
        music_gain_cur_ = 0.0f;
    }
}

void UiSoundscape::spawn_voice(uint32_t delay_ms,
                               uint32_t dur_ms,
                               float freq0,
                               float freq1,
                               float gain_l,
                               float gain_r,
                               bool add_harmonic) noexcept {
    SfxVoice& v = voices_[next_voice_ & 7u];
    next_voice_ = (next_voice_ + 1u) & 7u;
    v.active = true;
    v.delay_samples = (delay_ms * kSampleRate) / 1000u;
    v.pos = 0u;
    v.dur = std::max<uint32_t>(1u, (dur_ms * kSampleRate) / 1000u);
    v.freq0 = freq0;
    v.freq1 = freq1;
    v.phase = 0.0f;
    v.gain_l = gain_l;
    v.gain_r = gain_r;
    v.add_harmonic = add_harmonic;
}

void UiSoundscape::play(UiSound sound, float pan) noexcept {
    if (haptics_enabled_) {
        uint8_t small_pulse = 0u;
        uint8_t large_pulse = 0u;
        uint8_t frames = 0u;
        switch (sound) {
            case UiSound::Move:         small_pulse = 26u; frames = 1u; break;
            case UiSound::Confirm:      small_pulse = 54u; frames = 2u; break;
            case UiSound::Back:         small_pulse = 20u; frames = 1u; break;
            case UiSound::TabLeft:
            case UiSound::TabRight:     small_pulse = 34u; frames = 2u; break;
            case UiSound::Bump:         large_pulse = 38u; frames = 2u; break;
            case UiSound::OverlayOpen:  small_pulse = 44u; frames = 2u; break;
            case UiSound::OverlayClose: small_pulse = 24u; frames = 1u; break;
            case UiSound::Favorite:     small_pulse = 48u; frames = 2u; break;
            case UiSound::Shutter:      small_pulse = 64u; large_pulse = 32u; frames = 2u; break;
            case UiSound::Error:        small_pulse = 72u; large_pulse = 40u; frames = 3u; break;
            default: break;
        }
        if (small_pulse > 0u || large_pulse > 0u) {
            platform::set_pad_vibration(small_pulse, large_pulse);
            haptic_frames_left_ = frames;
        }
    }

    if (!sfx_enabled_) {
        return;
    }

    const float p = std::clamp(pan, -0.6f, 0.6f);
    const float gl = 1.0f - std::max(0.0f, p);
    const float gr = 1.0f + std::min(0.0f, p);

    switch (sound) {
        case UiSound::Boot:
            // Warm PlayStation-style glassy 3-note rising triad (C5 - G5 - D6)
            spawn_voice(0u,   420u, 523.25f, 523.25f, 0.16f, 0.14f, true);
            spawn_voice(75u,  440u, 783.99f, 783.99f, 0.14f, 0.17f, true);
            spawn_voice(155u, 480u, 1174.66f, 1174.66f, 0.13f, 0.13f, false);
            break;
        case UiSound::Move:
            // Crisp tactile woody click subtly stereo-panned to focused card X position
            spawn_voice(0u, 15u, 1750.0f, 1180.0f, 0.15f * gl, 0.15f * gr, false);
            spawn_voice(0u, 18u, 720.0f, 520.0f, 0.10f * gl, 0.10f * gr, false);
            break;
        case UiSound::Confirm:
            // Bright two-tone crystal confirm chime
            spawn_voice(0u,  95u, 880.0f, 880.0f, 0.15f, 0.13f, true);
            spawn_voice(42u, 130u, 1318.51f, 1318.51f, 0.13f, 0.16f, true);
            break;
        case UiSound::Back:
            // Soft downward air swoosh
            spawn_voice(0u, 110u, 640.0f, 350.0f, 0.13f, 0.13f, false);
            break;
        case UiSound::TabLeft:
            // Stereo-panned hub switch (right -> left feel)
            spawn_voice(0u, 115u, 540.0f, 760.0f, 0.17f, 0.08f, true);
            break;
        case UiSound::TabRight:
            // Stereo-panned hub switch (left -> right feel)
            spawn_voice(0u, 115u, 540.0f, 760.0f, 0.08f, 0.17f, true);
            break;
        case UiSound::Toast:
            // Gentle bell ping
            spawn_voice(0u, 165u, 1046.5f, 1046.5f, 0.14f, 0.14f, true);
            break;
        case UiSound::Bump:
            // Low weighted tactile boundary thud (PlayStation list-edge feel)
            spawn_voice(0u, 42u, 185.0f, 92.0f, 0.17f * gl, 0.17f * gr, false);
            break;
        case UiSound::OverlayOpen:
            // Rising frosted-glass chord
            spawn_voice(0u,  130u, 440.0f, 659.25f, 0.13f, 0.11f, true);
            spawn_voice(35u, 160u, 659.25f, 987.77f, 0.11f, 0.14f, true);
            break;
        case UiSound::OverlayClose:
            // Soft descending glass settle
            spawn_voice(0u, 120u, 783.99f, 440.0f, 0.12f, 0.12f, false);
            break;
        case UiSound::Favorite:
            // Warm liquid-gold two-note shimmer
            spawn_voice(0u,  95u, 987.77f, 987.77f, 0.13f, 0.13f, true);
            spawn_voice(55u, 180u, 1479.98f, 1479.98f, 0.13f, 0.15f, true);
            break;
        case UiSound::Shutter:
            // Crisp mechanical camera shutter click
            spawn_voice(0u,  14u, 2600.0f, 900.0f, 0.18f, 0.18f, false);
            spawn_voice(26u, 22u, 1950.0f, 680.0f, 0.15f, 0.15f, false);
            break;
        case UiSound::Error:
            // Muted low double thud
            spawn_voice(0u,  65u, 220.0f, 180.0f, 0.18f, 0.18f, false);
            spawn_voice(80u, 75u, 190.0f, 150.0f, 0.18f, 0.18f, false);
            break;
    }
}

void UiSoundscape::stop_music() noexcept {
    music_active_ = false;
    snd0_size_ = 0u;
    snd0_data_off_ = 0u;
    snd0_data_end_ = 0u;
    snd0_cursor_ = 0u;
    music_pcm_len_ = 0u;
    music_frac_pos_ = 0u;
    music_gain_cur_ = 0.0f;
}

bool UiSoundscape::load_snd0_at3(const uint8_t* data, size_t size) noexcept {
    stop_music();
    if (!data || size < 64u || size > kMaxSnd0Bytes) {
        return false;
    }
    if (std::memcmp(data, "RIFF", 4u) != 0 || std::memcmp(data + 8u, "WAVE", 4u) != 0) {
        return false;
    }

    uint16_t format_tag = 0u;
    uint16_t channels = 0u;
    uint32_t sample_rate = 0u;
    uint16_t block_align = 0u;
    uint32_t data_off = 0u;
    uint32_t data_sz = 0u;

    size_t pos = 12u;
    while (pos + 8u <= size) {
        const uint8_t* tag = data + pos;
        const uint32_t csize = rd_le32(data + pos + 4u);
        const size_t body = pos + 8u;
        if (csize > size - body) {
            break;
        }
        if (std::memcmp(tag, "fmt ", 4u) == 0 && csize >= 16u) {
            format_tag = rd_le16(data + body + 0u);
            channels = rd_le16(data + body + 2u);
            sample_rate = rd_le32(data + body + 4u);
            block_align = rd_le16(data + body + 12u);
        } else if (std::memcmp(tag, "data", 4u) == 0) {
            data_off = static_cast<uint32_t>(body);
            data_sz = csize;
            break;
        }
        pos = body + csize + (csize & 1u);
    }

    // Standard PSP SND0.AT3 uses WAVE_FORMAT_EXTENSIBLE (0xFFFE) ATRAC3+.
    if (format_tag != 0xFFFEu || (channels != 1u && channels != 2u) ||
        block_align < 16u || block_align > 4096u || data_off == 0u || data_sz < block_align) {
        return false;
    }

    std::memcpy(snd0_buf_, data, size);
    snd0_size_ = static_cast<uint32_t>(size);
    snd0_data_off_ = data_off;
    snd0_data_end_ = data_off + data_sz;
    snd0_cursor_ = data_off;
    snd0_block_align_ = block_align;
    snd0_channels_ = channels;
    snd0_sample_rate_ = (sample_rate >= 8000u && sample_rate <= 96000u) ? sample_rate : 44100u;

    audio::Atrac3pDecoder::ensure_static_tables();
    atrac_dec_.reset(snd0_channels_);
    music_pcm_len_ = 0u;
    music_frac_pos_ = 0u;
    music_gain_cur_ = 0.0f;
    music_active_ = decode_next_music_frame();
    return music_active_;
}

bool UiSoundscape::decode_next_music_frame() noexcept {
    if (snd0_block_align_ == 0u || snd0_data_end_ <= snd0_data_off_) {
        return false;
    }
    if (snd0_cursor_ + snd0_block_align_ > snd0_data_end_) {
        // Loop back seamlessly to start of SND0.AT3 stream.
        snd0_cursor_ = snd0_data_off_;
        atrac_dec_.reset(snd0_channels_);
    }
    const uint8_t* pkt = snd0_buf_ + snd0_cursor_;
    snd0_cursor_ += snd0_block_align_;
    if (!atrac_dec_.decode_frame(pkt, snd0_block_align_, atrac_scratch_, music_pcm_)) {
        return false;
    }
    music_pcm_len_ = audio::Atrac3pDecoder::kFrameSamples;
    return true;
}

void UiSoundscape::render_mix_block(int16_t* dst_stereo_pcm, uint32_t frame_count) noexcept {
    if (!dst_stereo_pcm || frame_count == 0u) return;

    const float target_music_gain = (music_active_ && music_enabled_) ? (music_ducked_ ? 0.22f : 0.45f) : 0.0f;
    const uint32_t music_step = static_cast<uint32_t>(
        (static_cast<uint64_t>(snd0_sample_rate_ ? snd0_sample_rate_ : 44100u) << 16) / kSampleRate);

    for (uint32_t i = 0u; i < frame_count; ++i) {
        float mix_l = 0.0f;
        float mix_r = 0.0f;

        // 1. Mix procedural PlayStation UI SFX voices (using clean-room vfpu_sin_f, 4.0f == 1 cycle).
        for (auto& v : voices_) {
            if (!v.active) continue;
            if (v.delay_samples > 0u) {
                --v.delay_samples;
                continue;
            }
            const float u = static_cast<float>(v.pos) / static_cast<float>(v.dur);
            // Smooth 3 ms attack + quadratic release envelope (zero clicks).
            float env = 1.0f - u;
            env = env * env;
            if (v.pos < 96u) {
                env *= static_cast<float>(v.pos) / 96.0f;
            }
            const float freq = v.freq0 + (v.freq1 - v.freq0) * u;
            // vfpu_sin_f expects quadrants (4.0f per full cycle).
            v.phase += (4.0f * freq) / static_cast<float>(kSampleRate);
            if (v.phase >= 4.0f) v.phase -= 4.0f;

            float sig = core::fmath::vfpu_sin_f(v.phase);
            if (v.add_harmonic) {
                float p2 = v.phase * 2.0f;
                if (p2 >= 4.0f) p2 -= 4.0f;
                sig = sig * 0.78f + core::fmath::vfpu_sin_f(p2) * 0.22f;
            }
            const float s = sig * env;
            mix_l += s * v.gain_l;
            mix_r += s * v.gain_r;

            ++v.pos;
            if (v.pos >= v.dur) {
                v.active = false;
            }
        }

        // 2. Mix live SND0.AT3 hover theme music with smooth ~300 ms ramp / ducking.
        if (music_active_) {
            music_gain_cur_ += (target_music_gain - music_gain_cur_) * 0.00025f;
            if (music_gain_cur_ > 0.0005f || target_music_gain > 0.0f) {
                uint32_t idx = music_frac_pos_ >> 16;
                if (idx >= music_pcm_len_) {
                    if (!decode_next_music_frame()) {
                        music_active_ = false;
                    } else {
                        music_frac_pos_ -= (music_pcm_len_ << 16);
                        idx = music_frac_pos_ >> 16;
                    }
                }
                if (music_active_ && idx < music_pcm_len_) {
                    const uint32_t idx1 = (idx + 1u < music_pcm_len_) ? (idx + 1u) : idx;
                    const float frac = static_cast<float>(music_frac_pos_ & 0xFFFFu) * (1.0f / 65536.0f);
                    const float ml = music_pcm_[0][idx] + (music_pcm_[0][idx1] - music_pcm_[0][idx]) * frac;
                    const float mr = (snd0_channels_ > 1u)
                                         ? (music_pcm_[1][idx] + (music_pcm_[1][idx1] - music_pcm_[1][idx]) * frac)
                                         : ml;
                    mix_l += ml * music_gain_cur_;
                    mix_r += mr * music_gain_cur_;
                    music_frac_pos_ += music_step;
                }
            }
        }

        const int32_t il = static_cast<int32_t>(mix_l * 32767.0f);
        const int32_t ir = static_cast<int32_t>(mix_r * 32767.0f);
        dst_stereo_pcm[i * 2u + 0u] = hle::soft_clip_s16(il);
        dst_stereo_pcm[i * 2u + 1u] = hle::soft_clip_s16(ir);
    }
}

void UiSoundscape::tick_60hz() noexcept {
    if (haptic_frames_left_ > 0u) {
        --haptic_frames_left_;
        if (haptic_frames_left_ == 0u) {
            platform::set_pad_vibration(0u, 0u);
        }
    }

    if (!platform::is_audio_ready()) {
        return;
    }

    // Keep ~2-3 frames of audio buffered for rock-solid zero-underrun playback.
    bool any_voice = music_active_ && music_enabled_;
    if (!any_voice) {
        for (const auto& v : voices_) {
            if (v.active) {
                any_voice = true;
                break;
            }
        }
    }
    if (!any_voice && platform::queued_audio_frames() >= kFrameGrain) {
        return;
    }

    while (platform::queued_audio_frames() < kFrameGrain * 2u) {
        render_mix_block(mix_scratch_, kFrameGrain);
        if (platform::push_audio_frames(mix_scratch_, kFrameGrain) == 0u) {
            break;
        }
        if (!any_voice) {
            break;
        }
    }
}

}  // namespace p5psp::ui
