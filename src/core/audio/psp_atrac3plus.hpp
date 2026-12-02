#pragma once

#include <array>
#include <cstdint>

#include "core/memory/psp_memory.hpp"

namespace p5psp::audio {

/// Clean-room Sony ATRAC3+ frame decoder (mono & stereo, 2048 samples/frame).
/// Zero dynamic heap allocations and zero libm dependencies (uses core::fmath).
class Atrac3pDecoder {
public:
    static constexpr uint32_t kSubbands = 16u;
    static constexpr uint32_t kSubbandSamples = 128u;
    static constexpr uint32_t kFrameSamples = kSubbands * kSubbandSamples;  // 2048
    static constexpr uint32_t kPqfFirLen = 12u;

    struct GainInfo {
        int32_t num_points = 0;
        int32_t lev_code[7]{};
        int32_t loc_code[7]{};
    };

    struct WaveEnvelope {
        int32_t has_start_point = 0;
        int32_t has_stop_point = 0;
        int32_t start_pos = 0;
        int32_t stop_pos = 0;
    };

    struct WavesData {
        WaveEnvelope pend_env{};
        WaveEnvelope curr_env{};
        int32_t num_wavs = 0;
        int32_t start_index = 0;
    };

    struct WaveParam {
        int32_t freq_index = 0;
        int32_t amp_sf = 0;
        int32_t amp_index = 0;
        int32_t phase_index = 0;
    };

    struct WaveSynthParams {
        int32_t tones_present = 0;
        int32_t amplitude_mode = 0;
        int32_t num_tone_bands = 0;
        uint8_t tone_sharing[kSubbands]{};
        uint8_t tone_master[kSubbands]{};
        uint8_t invert_phase[kSubbands]{};
        int32_t tones_index = 0;
        WaveParam waves[48]{};
    };

    struct ChannelParams {
        int32_t ch_num = 0;
        int32_t num_coded_vals = 0;
        int32_t fill_mode = 0;
        int32_t split_point = 0;
        int32_t table_type = 0;
        int32_t qu_wordlen[32]{};
        int32_t qu_sf_idx[32]{};
        int32_t qu_tab_idx[32]{};
        int16_t spectrum[kFrameSamples]{};
        uint8_t power_levs[5]{};

        uint8_t wnd_shape_hist[2][kSubbands]{};
        uint32_t wnd_cur = 0u;

        GainInfo gain_data_hist[2][kSubbands]{};
        uint32_t gain_cur = 0u;
        int32_t num_gain_subbands = 0;

        WavesData tones_info_hist[2][kSubbands]{};
        uint32_t tones_cur = 0u;
    };

    struct IpqfHistory {
        float buf1[kPqfFirLen * 2u][8]{};
        float buf2[kPqfFirLen * 2u][8]{};
        int32_t pos = 0;
    };

    struct Scratch {
        float samples[2][kFrameSamples]{};
        float mdct_buf[2][kFrameSamples + 128u]{};
        float time_buf[2][kFrameSamples]{};
        float out_buf[2][kFrameSamples]{};
    };

    Atrac3pDecoder() noexcept { reset(2u); }

    /// Initialize static VLC & DSP lookup tables once (thread-safe idempotent).
    static void ensure_static_tables() noexcept;

    /// Reset decoder filterbank and overlap history for a new stream (1=mono, 2=stereo).
    void reset(uint32_t channels) noexcept;

    /// Decode one ATRAC3+ frame (block_align bytes) into out_pcm[ch][0..2047] (float in [-1, 1]).
    /// Returns true on success.
    bool decode_frame(const uint8_t* packet,
                      uint32_t packet_size,
                      Scratch& scratch,
                      float out_pcm[2][kFrameSamples]) noexcept;

private:
    uint32_t channels_ = 2u;
    int32_t unit_type_ = 1;
    int32_t num_quant_units_ = 0;
    int32_t num_subbands_ = 0;
    int32_t used_quant_units_ = 0;
    int32_t num_coded_subbands_ = 0;
    int32_t mute_flag_ = 0;
    int32_t use_full_table_ = 0;
    int32_t noise_present_ = 0;
    int32_t noise_level_index_ = 0;
    int32_t noise_table_index_ = 0;
    uint8_t swap_channels_[kSubbands]{};
    uint8_t negate_coeffs_[kSubbands]{};
    ChannelParams ch_[2]{};
    WaveSynthParams wave_synth_hist_[2]{};
    uint32_t waves_cur_ = 0u;
    IpqfHistory ipqf_[2]{};
    float prev_buf_[2][kFrameSamples]{};
};

/// Multi-slot PSP sceAtrac3plus HLE engine supporting simultaneous BGM + character voices.
/// Supports full resident RIFF/WAVE .at3 buffers, circular streaming refills, and smpl loop points.
class PspAtracEngine {
public:
    static constexpr uint32_t kMaxSlots = 6u;
    static constexpr uint32_t kErrAllDataDecoded = 0x80630024u;
    static constexpr uint32_t kErrBadAtracId = 0x80630005u;
    static constexpr uint32_t kErrNoMoreId = 0x80630003u;
    static constexpr uint32_t kErrBufferTooSmall = 0x80630010u;

    PspAtracEngine() noexcept { reset(); }
    void reset() noexcept;

    /// Allocate an uninitialized Atrac ID [0..kMaxSlots-1] for later sceAtracSetData, or negative error.
    int32_t alloc_id() noexcept;

    /// Parse RIFF/WAVE ATRAC3+ buffer and allocate an Atrac ID [0..kMaxSlots-1], or negative error.
    int32_t set_data_and_get_id(const core::PspMemory& mem,
                                uint32_t buf_va,
                                uint32_t read_size,
                                uint32_t buf_size,
                                int32_t fixed_id = -1) noexcept;

    int32_t release_id(int32_t id) noexcept;

    /// Decode up to one ATRAC3+ frame into guest out_va (interleaved 16-bit PCM).
    uint32_t decode_data(core::PspMemory& mem,
                         int32_t id,
                         uint32_t out_va,
                         uint32_t* out_samples,
                         uint32_t* out_finish,
                         int32_t* out_remain) noexcept;

    uint32_t get_remain_frame(int32_t id, int32_t* out_remain) const noexcept;
    uint32_t get_stream_data_info(int32_t id,
                                  uint32_t* out_write_ptr,
                                  uint32_t* out_writable_bytes,
                                  uint32_t* out_read_pos) const noexcept;
    uint32_t add_stream_data(int32_t id, uint32_t bytes_to_add) noexcept;
    uint32_t set_loop_num(int32_t id, int32_t loop_num) noexcept;
    uint32_t get_loop_status(int32_t id, int32_t* out_loop_num, uint32_t* out_loop_status) const noexcept;
    uint32_t is_second_buffer_needed(int32_t id) const noexcept;
    uint32_t get_second_buffer_info(int32_t id, uint32_t* out_pos, uint32_t* out_bytes) const noexcept;
    uint32_t set_second_buffer(int32_t id, uint32_t buf_va, uint32_t buf_size) noexcept;

    uint32_t get_max_sample(int32_t id, uint32_t* out_val) const noexcept;
    uint32_t get_next_sample(int32_t id, uint32_t* out_val) const noexcept;
    uint32_t get_channel(int32_t id, uint32_t* out_val) const noexcept;
    uint32_t get_output_channel(int32_t id, uint32_t* out_val) const noexcept;
    uint32_t set_output_channel(int32_t id, uint32_t channels) noexcept;
    uint32_t get_sound_sample(int32_t id, uint32_t* out_end, int32_t* out_loop_start, int32_t* out_loop_end) const noexcept;
    uint32_t get_next_decode_position(int32_t id, uint32_t* out_pos) const noexcept;
    uint32_t reset_play_position(const core::PspMemory& mem, int32_t id, uint32_t sample) noexcept;

private:
    struct Slot {
        bool active = false;
        bool valid_atrac3p = false;
        bool finished = false;
        uint32_t buf_va = 0u;
        uint32_t buf_size = 0u;
        uint32_t file_size = 0u;
        uint32_t data_offset = 0u;
        uint32_t data_size = 0u;
        uint32_t block_align = 376u;
        uint32_t channels = 2u;
        uint32_t output_channels = 2u;
        uint32_t sample_rate = 44100u;

        // Sample timeline (in raw decoded samples before delay trimming)
        uint32_t delay_samples = 0u;
        uint32_t end_sample = 0u;        // Last valid sample index (inclusive) in file
        int32_t loop_start_sample = -1;  // -1 if no loop
        int32_t loop_end_sample = -1;
        int32_t loop_num = 0;            // 0 = no loop, >0 = remaining loops, -1 = infinite

        // Decode cursor & ring-buffer streaming state
        bool resident = true;            // True if entire file is already in [buf_va, buf_va+buf_size)
        uint32_t cur_frame = 0u;         // Frame index within data chunk
        uint32_t current_sample = 0u;    // Next output sample index (0-based after delay)
        uint32_t skip_samples = 0u;      // Remaining initial/loop-seek samples to skip
        uint32_t read_off = 0u;          // Byte offset in guest buffer for next packet
        uint32_t write_off = 0u;         // Byte offset in guest buffer for next AddStreamData
        uint32_t buffered_bytes = 0u;    // Valid unread bytes currently in guest buffer
        uint32_t file_write_pos = 0u;    // Next file byte offset to request via GetStreamDataInfo

        Atrac3pDecoder decoder{};
    };

    [[nodiscard]] bool valid_slot(int32_t id) const noexcept;
    [[nodiscard]] int32_t compute_remain_frames(const Slot& s) const noexcept;
    bool read_packet(const core::PspMemory& mem, Slot& s, uint8_t* dst, uint32_t len) noexcept;

    std::array<Slot, kMaxSlots> slots_{};
    Atrac3pDecoder::Scratch scratch_{};
};

}  // namespace p5psp::audio
