#pragma once

#include <array>
#include <cstdint>

#include "core/memory/psp_memory.hpp"

namespace p5psp::audio {

/// Clean-room 32-voice PSP hardware SAS (sceSasCore) synthesizer.
/// Supports Sony VAG (4-bit PS-ADPCM), 16-bit mono PCM, LFSR noise, fractional pitch
/// resampling, 4-stage ADSR envelopes, and stereo L/R mixing with zero heap allocation.
class PspSasEngine {
public:
    static constexpr uint32_t kMaxVoices = 32u;
    static constexpr uint32_t kMaxGrain = 2048u;
    static constexpr int32_t kMaxEnvelope = 0x40000000;
    static constexpr uint32_t kUnityPitch = 0x1000u;

    PspSasEngine() noexcept { reset(); }

    void reset() noexcept;
    void init(uint32_t grain, uint32_t max_voices, uint32_t output_mode, uint32_t sample_rate) noexcept;

    void set_grain(uint32_t grain) noexcept;
    [[nodiscard]] uint32_t grain() const noexcept { return grain_; }
    void set_output_mode(uint32_t mode) noexcept { output_mode_ = mode; }
    [[nodiscard]] uint32_t output_mode() const noexcept { return output_mode_; }

    void set_voice_vag(uint32_t voice, uint32_t addr, uint32_t size, uint32_t loop_mode) noexcept;
    void set_voice_pcm(uint32_t voice, uint32_t addr, uint32_t sample_count, int32_t loop_start) noexcept;
    void set_voice_noise(uint32_t voice, uint32_t clock) noexcept;

    void set_pitch(uint32_t voice, uint32_t pitch) noexcept;
    void set_volume(uint32_t voice, int32_t left, int32_t right, int32_t eff_left, int32_t eff_right) noexcept;
    void set_adsr(uint32_t voice, uint32_t flag, uint32_t a, uint32_t d, uint32_t s, uint32_t r) noexcept;
    void set_adsr_mode(uint32_t voice, uint32_t flag, uint32_t am, uint32_t dm, uint32_t sm, uint32_t rm) noexcept;
    void set_simple_adsr(uint32_t voice, uint32_t adsr1, uint32_t adsr2) noexcept;
    void set_sustain_level(uint32_t voice, uint32_t sl) noexcept;

    void key_on(uint32_t voice) noexcept;
    void key_off(uint32_t voice) noexcept;
    void set_pause(uint32_t voice_mask, bool pause) noexcept;

    [[nodiscard]] uint32_t end_flags() const noexcept;
    [[nodiscard]] uint32_t pause_flags() const noexcept;
    [[nodiscard]] int32_t envelope_height(uint32_t voice) const noexcept;
    void get_all_envelope_heights(core::PspMemory& mem, uint32_t out_addr) const noexcept;

    /// Render grain_ stereo S16 frames into out_addr.
    /// If mix_existing is true (__sceSasCoreWithMix), existing stereo samples at out_addr are
    /// scaled by (in_lvol, in_rvol) [0x1000 = 1.0] and added to the synthesized SAS output.
    void render(core::PspMemory& mem,
                uint32_t out_addr,
                bool mix_existing = false,
                int32_t in_lvol = 0,
                int32_t in_rvol = 0) noexcept;

    [[nodiscard]] uint64_t samples_rendered() const noexcept { return samples_rendered_; }

    /// Peak absolute SAS sample amplitude [0..32767] from the most recent render() grain.
    [[nodiscard]] uint16_t last_peak_amplitude() const noexcept { return last_peak_amplitude_; }

    /// Return and clear the maximum SAS peak amplitude observed since the previous call
    /// (ideal for 60 Hz frame-paced DualSense SFX rumble envelopes).
    [[nodiscard]] uint16_t consume_peak_amplitude() noexcept {
        const uint16_t peak = peak_since_consume_;
        peak_since_consume_ = 0u;
        return peak;
    }

private:
    enum class VoiceType : uint8_t {
        None = 0,
        Vag,
        Pcm,
        Noise,
    };

    enum class EnvStage : uint8_t {
        Off = 0,
        Attack,
        Decay,
        Sustain,
        Release,
    };

    struct Voice {
        VoiceType type = VoiceType::None;
        bool playing = false;
        bool paused = false;
        bool ended = true;
        bool loop_enabled = false;

        uint32_t start_addr = 0u;
        uint32_t size_bytes = 0u;
        uint32_t cur_block_addr = 0u;
        uint32_t loop_block_addr = 0u;
        uint32_t pcm_samples = 0u;
        int32_t pcm_loop_start = -1;
        uint32_t pcm_pos = 0u;

        // VAG decoded block buffer (28 samples per 16-byte Sony ADPCM block)
        int16_t vag_block[28]{};
        int32_t vag_hist1 = 0;
        int32_t vag_hist2 = 0;
        uint32_t vag_sample_idx = 28u;
        bool vag_block_end = false;
        bool vag_block_loop = false;

        // Fractional resampling (12-bit fractional position, unity pitch = 0x1000)
        uint32_t pitch = kUnityPitch;
        uint32_t frac_pos = 0u;
        int16_t cur_sample = 0;
        int16_t next_sample = 0;
        bool primed = false;

        // Stereo volumes (signed 12-bit, 0x1000 = 1.0)
        int32_t vol_left = 0x1000;
        int32_t vol_right = 0x1000;
        int32_t eff_left = 0;
        int32_t eff_right = 0;

        // ADSR envelope (height in [0, kMaxEnvelope])
        EnvStage env_stage = EnvStage::Off;
        int32_t env_height = 0;
        uint32_t attack_rate = 0x7FFFFFFFu;
        uint32_t decay_rate = 0u;
        uint32_t sustain_rate = 0u;
        uint32_t release_rate = 0x7FFFFFFFu;
        int32_t sustain_level = kMaxEnvelope;
        uint32_t attack_mode = 0u;
        uint32_t decay_mode = 1u;
        uint32_t sustain_mode = 1u;
        uint32_t release_mode = 1u;

        uint32_t noise_state = 0xACE1u;
        uint32_t noise_clock = 0u;
    };

    bool decode_next_vag_block(const core::PspMemory& mem, Voice& v) noexcept;
    int16_t pull_raw_sample(const core::PspMemory& mem, Voice& v) noexcept;
    void step_envelope(Voice& v) noexcept;

    std::array<Voice, kMaxVoices> voices_{};
    uint32_t grain_ = 256u;
    uint32_t max_voices_ = kMaxVoices;
    uint32_t output_mode_ = 0u;
    uint32_t sample_rate_ = 44100u;
    uint64_t samples_rendered_ = 0u;
    uint16_t last_peak_amplitude_ = 0u;
    uint16_t peak_since_consume_ = 0u;
};

}  // namespace p5psp::audio
