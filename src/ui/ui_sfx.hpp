#pragma once

#include <cstddef>
#include <cstdint>

#include "core/audio/psp_atrac3plus.hpp"

namespace p5psp::ui {

enum class UiSound : uint8_t {
    Boot = 0u,
    Move,
    Confirm,
    Back,
    TabLeft,
    TabRight,
    Toast,
    Error,
    Bump,
    OverlayOpen,
    OverlayClose,
    Favorite,
    Shutter,
};

/// Clean-room Console OS 48 kHz Soundscape:
/// - 4-voice polyphonic procedural PlayStation-style UI SFX synthesizer (zero libm, zero heap)
/// - Subtle DualSense micro-haptic ticks synchronized to UI interactions
/// - Live PSP SND0.AT3 (ATRAC3+) hover theme music streamer with smooth fade-in & drawer ducking
class UiSoundscape {
public:
    static constexpr uint32_t kSampleRate = 48000u;
    static constexpr uint32_t kFrameGrain = 800u;  // Exact 1/60s @ 48 kHz
    static constexpr size_t kMaxSnd0Bytes = 512u * 1024u;

    UiSoundscape() = default;

    void reset() noexcept;

    void set_sfx_enabled(bool enabled) noexcept { sfx_enabled_ = enabled; }
    [[nodiscard]] bool sfx_enabled() const noexcept { return sfx_enabled_; }

    void set_music_enabled(bool enabled) noexcept;
    [[nodiscard]] bool music_enabled() const noexcept { return music_enabled_; }

    void set_haptics_enabled(bool enabled) noexcept { haptics_enabled_ = enabled; }
    [[nodiscard]] bool haptics_enabled() const noexcept { return haptics_enabled_; }

    void set_music_ducked(bool ducked) noexcept { music_ducked_ = ducked; }

    /// Trigger a procedural UI sound effect (and subtle DualSense micro-haptic tick if enabled).
    /// pan in [-1.0 .. +1.0] optionally shifts stereo balance to match on-screen card position!
    void play(UiSound sound, float pan = 0.0f) noexcept;

    /// Load a PSP SND0.AT3 RIFF/ATRAC3+ blob for hover preview playback (copies into internal buffer).
    /// Returns true if valid ATRAC3+ stream was loaded and started.
    bool load_snd0_at3(const uint8_t* data, size_t size) noexcept;

    /// Stop hover music immediately (silences cleanly on next mix tick).
    void stop_music() noexcept;

    [[nodiscard]] bool is_music_playing() const noexcept { return music_active_ && music_enabled_; }

    /// Render one 16.67 ms (800-frame) stereo 48 kHz mix block into dst_stereo_pcm (1600 int16s).
    void render_mix_block(int16_t* dst_stereo_pcm, uint32_t frame_count) noexcept;

    /// Call once per 60 Hz launcher VBlank: updates DualSense haptic pulse and feeds platform audio ring.
    void tick_60hz() noexcept;

private:
    struct SfxVoice {
        bool active = false;
        uint32_t delay_samples = 0u;
        uint32_t pos = 0u;
        uint32_t dur = 0u;
        float freq0 = 0.0f;
        float freq1 = 0.0f;
        float phase = 0.0f;
        float gain_l = 0.0f;
        float gain_r = 0.0f;
        bool add_harmonic = false;
    };

    void spawn_voice(uint32_t delay_ms,
                     uint32_t dur_ms,
                     float freq0,
                     float freq1,
                     float gain_l,
                     float gain_r,
                     bool add_harmonic = false) noexcept;

    bool decode_next_music_frame() noexcept;

    bool sfx_enabled_ = true;
    bool music_enabled_ = true;
    bool haptics_enabled_ = true;
    bool music_ducked_ = false;

    uint8_t haptic_frames_left_ = 0u;
    SfxVoice voices_[8]{};
    uint32_t next_voice_ = 0u;

    // Live SND0.AT3 streaming state
    bool music_active_ = false;
    uint32_t snd0_size_ = 0u;
    uint32_t snd0_data_off_ = 0u;
    uint32_t snd0_data_end_ = 0u;
    uint32_t snd0_cursor_ = 0u;
    uint32_t snd0_block_align_ = 0u;
    uint32_t snd0_channels_ = 2u;
    uint32_t snd0_sample_rate_ = 44100u;
    uint32_t music_frac_pos_ = 0u;
    uint32_t music_pcm_len_ = 0u;
    float music_gain_cur_ = 0.0f;

    audio::Atrac3pDecoder atrac_dec_{};
    audio::Atrac3pDecoder::Scratch atrac_scratch_{};
    float music_pcm_[2][audio::Atrac3pDecoder::kFrameSamples]{};
    int16_t mix_scratch_[kFrameGrain * 2u]{};
    uint8_t snd0_buf_[kMaxSnd0Bytes]{};
};

}  // namespace p5psp::ui
