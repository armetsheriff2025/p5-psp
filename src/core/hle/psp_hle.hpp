#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "core/audio/psp_atrac3plus.hpp"
#include "core/audio/psp_sas.hpp"
#include "core/cpu/allegrex.hpp"
#include "core/crypto/kirk_engine.hpp"
#include "core/gpu/psp_ge.hpp"
#include "core/loader/elf_loader.hpp"
#include "core/loader/iso_loader.hpp"
#include "core/memory/psp_memory.hpp"
#include "core/net/adhoc_hub.hpp"
#include "platform/pal.hpp"

namespace p5psp::hle {

enum class ThreadStatus : uint8_t {
    Unused = 0,
    Ready,
    Running,
    WaitingVblank,
    WaitingDelay,
    WaitingSema,
    WaitingEventFlag,
    WaitingMbx,
    WaitingMutex,
    WaitingThreadEnd,
    Sleeping,
    Finished,
};

struct HleThread {
    int32_t uid = 0;
    ThreadStatus status = ThreadStatus::Unused;
    uint32_t entry_pc = 0u;
    uint32_t stack_top = 0u;
    uint32_t stack_bottom = 0u;
    uint32_t stack_size = 0u;
    uint32_t gp = 0u;
    int32_t priority = 32;
    uint64_t wakeup_vblank = 0u;
    int32_t wait_uid = 0;
    uint32_t wait_param0 = 0u;
    uint32_t wait_param1 = 0u;
    uint32_t wait_out_ptr = 0u;
    uint32_t wait_timeout_ptr = 0u;
    bool waited_vblank_since_setbuf = true;
    uint64_t last_ctrl_read_vblank = ~0ULL;
    core::AllegrexState saved_state{};
    char name[32]{};
};

struct DisplayState {
    uint32_t mode = 0u;
    uint32_t width = 480u;
    uint32_t height = 272u;
    uint32_t framebuf_addr = 0x04000000u;
    uint32_t buffer_width = 512u;
    uint32_t pixel_format = 3u;  // 0=565, 1=5551, 2=4444, 3=8888
    uint32_t sync = 0u;
    uint64_t vblank_count = 0u;
};

enum PspCtrlButton : uint32_t {
    kPspCtrlSelect   = 0x000001u,
    kPspCtrlStart    = 0x000008u,
    kPspCtrlUp       = 0x000010u,
    kPspCtrlRight    = 0x000020u,
    kPspCtrlDown     = 0x000040u,
    kPspCtrlLeft     = 0x000080u,
    kPspCtrlLTrigger = 0x000100u,
    kPspCtrlRTrigger = 0x000200u,
    kPspCtrlTriangle = 0x001000u,
    kPspCtrlCircle   = 0x002000u,
    kPspCtrlCross    = 0x004000u,
    kPspCtrlSquare   = 0x008000u,
};

struct CtrlSnapshot {
    uint32_t buttons = 0u;  // Standard PSP SCE_CTRL_* bitmask
    uint8_t lx = 128u;
    uint8_t ly = 128u;
};

enum class RightStickMode : uint8_t {
    Off = 0u,
    DPadCamera = 1u,
    FaceCamera = 2u,
    SwapSticks = 3u,
};

struct CtrlRemapConfig {
    RightStickMode right_stick_mode = RightStickMode::Off;
    uint8_t left_deadzone = 0u;
    uint8_t right_threshold = 48u;
    bool reserve_touchpad_for_overlay = false;
};

/// Map a platform DualSense / host PadState into standard PSP SCE_CTRL_* buttons + analog stick.
[[nodiscard]] CtrlSnapshot map_pad_to_psp_ctrl(const platform::PadState& pad,
                                                const CtrlRemapConfig& cfg) noexcept;
[[nodiscard]] CtrlSnapshot map_pad_to_psp_ctrl(const platform::PadState& pad) noexcept;

/// Audio resampling & output post-processing mode.
enum class AudioFilterMode : uint8_t {
    Standard = 0u,   // 2-tap linear SRC + smooth soft-clip limiter
    Cubic = 1u,      // 4-tap Catmull-Rom cubic SRC + smooth soft-clip limiter
    CubicWide = 2u,  // 4-tap Catmull-Rom cubic SRC + M/S stereo widening & early reflection + soft-clip limiter
};

/// 4-tap Catmull-Rom cubic interpolation at 16-bit fractional offset frac16 in [0..65535].
[[nodiscard]] int32_t catmull_rom_sample(int32_t y0, int32_t y1, int32_t y2, int32_t y3, uint32_t frac16) noexcept;

/// Smooth C1-continuous fixed-point soft-clip limiter (linear up to +/-26214, asymptotic to +/-32767).
[[nodiscard]] int16_t soft_clip_s16(int32_t x) noexcept;

using HleLogFn = void (*)(const char* line, void* user_data) noexcept;

struct HleSaveSlotOption {
    char save_name[24]{};
    char savedata_title[64]{};
    char detail[96]{};
    bool exists = false;
    uint64_t size_bytes = 0u;
};

enum class HleSavePickerKind : uint8_t {
    Load = 0u,
    Save = 1u,
    Delete = 2u,
};

using HleSavePickerFn = bool (*)(HleSavePickerKind kind,
                                 const char* game_name,
                                 const HleSaveSlotOption* slots,
                                 size_t slot_count,
                                 size_t& in_out_selected,
                                 void* user_data) noexcept;

using HleOskPromptFn = bool (*)(const char* prompt_title,
                                const char* initial_text,
                                char* out_text,
                                size_t out_cap,
                                void* user_data) noexcept;

/// Clean-room PSP HLE OS kernel (SysMem, ThreadMan, LoadExec, Display, Ctrl, IoFileMgr, GE, Audio, Rtc, Utils).
class PspHleKernel {
public:
    static constexpr size_t kMaxBoundImports = 1024u;
    static constexpr size_t kMaxMemBlocks = 128u;
    static constexpr size_t kMaxThreads = 64u;
    static constexpr size_t kMaxSyncObjects = 128u;
    static constexpr size_t kMaxOpenFiles = 32u;
    static constexpr size_t kMaxGeCallbacks = 16u;
    static constexpr size_t kMaxAudioChannels = 9u;     // 0..7 standard + 8 SRC/Output2
    static constexpr size_t kMaxAudioMixFrames = 8192u; // Sliding 48 kHz stereo mix bus
    static constexpr uint32_t kSyscallBase = 0x00010000u;
    static constexpr uint32_t kCallbackReturnSyscall = 0x0001FFFEu;
    static constexpr uint32_t kThreadReturnSyscall = 0x0001FFFFu;
    static constexpr uint32_t kThreadReturnTrampoline = 0x08001000u;
    static constexpr uint32_t kCallbackReturnTrampoline = 0x08001010u;

    PspHleKernel() = default;

    void reset(core::PspMemory& mem) noexcept;
    void set_log_callback(HleLogFn fn, void* user_data = nullptr) noexcept;
    void set_disc_image(core::IsoImage* iso) noexcept { disc_iso_ = iso; }
    void set_ctrl_input(const CtrlSnapshot& ctrl) noexcept { ctrl_ = ctrl; }
    void set_audio_filter_mode(AudioFilterMode mode) noexcept { audio_filter_mode_ = mode; }
    [[nodiscard]] AudioFilterMode audio_filter_mode() const noexcept { return audio_filter_mode_; }

    /// Attach guest executable metadata, bind all imported NIDs to syscall trampolines, and spawn main thread.
    bool start_program(core::PspMemory& mem,
                       core::AllegrexCpu& cpu,
                       const core::LoadedElfInfo& elf_info,
                       const char* args = "ms0:/PSP/GAME/EBOOT/EBOOT.PBP") noexcept;

    /// Advance one frame (~max_cycles_per_frame or until active threads hit VBlank/sleep or exit).
    bool run_frame(core::PspMemory& mem,
                   core::AllegrexCpu& cpu,
                   uint32_t max_cycles_per_frame = 2000000u) noexcept;

    /// Dispatch callback invoked directly by AllegrexCpu on SYSCALL.
    static void syscall_trampoline(core::AllegrexState& state,
                                   core::PspMemory& mem,
                                   uint32_t code,
                                   void* user_data);

    [[nodiscard]] const DisplayState& display() const noexcept { return display_; }
    [[nodiscard]] const gpu::PspGe& ge() const noexcept { return ge_; }
    [[nodiscard]] gpu::PspGe& ge_mut() noexcept { return ge_; }
    [[nodiscard]] const audio::PspSasEngine& sas() const noexcept { return sas_; }
    [[nodiscard]] audio::PspSasEngine& sas_mut() noexcept { return sas_; }
    [[nodiscard]] const audio::PspAtracEngine& atrac() const noexcept { return atrac_; }
    void set_adhoc_hub(core::AdhocHubClient* hub) noexcept { adhoc_hub_ = hub; }
    [[nodiscard]] core::AdhocHubClient* adhoc_hub() const noexcept { return adhoc_hub_; }
    void set_system_nickname(const char* nick) noexcept;
    [[nodiscard]] const char* system_nickname() const noexcept { return system_nickname_; }
    void set_osk_prompt_callback(HleOskPromptFn fn, void* user_data) noexcept {
        osk_prompt_fn_ = fn;
        osk_prompt_user_ = user_data;
    }
    void set_save_picker_callback(HleSavePickerFn fn, void* user_data) noexcept {
        save_picker_fn_ = fn;
        save_picker_user_ = user_data;
    }
    [[nodiscard]] bool exit_requested() const noexcept { return exit_requested_; }
    [[nodiscard]] bool cpu_halted() const noexcept { return cpu_halted_; }
    [[nodiscard]] uint32_t halt_pc() const noexcept { return halt_pc_; }
    [[nodiscard]] uint32_t halt_instr() const noexcept { return halt_instr_; }
    [[nodiscard]] int32_t exit_code() const noexcept { return exit_code_; }
    [[nodiscard]] uint32_t unresolved_nid_count() const noexcept { return unresolved_count_; }
    [[nodiscard]] uint32_t bound_import_count() const noexcept { return bound_count_; }
    [[nodiscard]] uint32_t last_frame_cycles() const noexcept { return last_frame_cycles_; }
    [[nodiscard]] uint64_t total_cycles() const noexcept { return total_cycles_; }
    [[nodiscard]] uint64_t audio_frames_emitted() const noexcept { return audio_frames_emitted_; }
    void dump_diagnostics() const noexcept;

    /// Snapshot/restore full HLE kernel state (preserving host/PS5 runtime pointers & open file handles).
    [[nodiscard]] static constexpr size_t snapshot_byte_size() noexcept { return sizeof(PspHleKernel); }
    bool capture_snapshot(core::AllegrexCpu& cpu, void* out_bytes, size_t out_cap) noexcept;
    bool restore_snapshot(core::PspMemory& mem,
                          core::AllegrexCpu& cpu,
                          const void* in_bytes,
                          size_t in_size) noexcept;

private:
    struct BoundImport {
        char library[32]{};
        uint32_t nid = 0u;
        bool warn_logged = false;
    };

    struct MemBlock {
        bool used = false;
        int32_t uid = 0;
        uint32_t addr = 0u;
        uint32_t size = 0u;
    };

    struct SyncObject {
        bool used = false;
        int32_t uid = 0;
        int32_t init_count = 0;
        int32_t count = 0;
        int32_t max_count = 1;
        uint32_t attr = 0u;
        uint32_t bits = 0u;
        uint32_t cb_func = 0u;
        uint32_t cb_arg = 0u;
        uint32_t mbx_head = 0u;
        uint32_t mbx_tail = 0u;
        uint32_t mbx_count = 0u;
        char name[32]{};
    };

    struct FplPool {
        bool used = false;
        int32_t uid = 0;
        uint32_t attr = 0u;
        uint32_t base_addr = 0u;
        uint32_t block_size = 0u;
        uint32_t aligned_stride = 0u;
        uint32_t num_blocks = 0u;
        uint32_t free_blocks = 0u;
        uint64_t alloc_bits[8]{};  // 1 = allocated, up to 512 blocks
        char name[32]{};
    };

    struct VplBlock {
        uint32_t offset = 0u;
        uint32_t size = 0u;
        bool used = false;
    };

    struct VplPool {
        bool used = false;
        int32_t uid = 0;
        uint32_t attr = 0u;
        uint32_t base_addr = 0u;
        uint32_t total_size = 0u;
        uint32_t free_size = 0u;
        VplBlock blocks[256]{};
        char name[32]{};
    };

    struct OpenFile {
        bool used = false;
        bool is_iso = false;
        bool is_host_file = false;
        bool is_host_dir = false;
        bool is_iso_dir = false;
        bool async_pending = false;
        bool async_close_on_wait = false;
        bool is_block_device = false;
        bool is_pgd = false;
        uint32_t pgd_base_offset = 0u;
        core::KirkEngine::PgdHeaderInfo pgd{};
        core::IsoFileLocation iso_loc{};
        platform::FileStream host_fs{};
        uint32_t host_open_flags = 0u;
        uint32_t dir_index = 0u;
        char host_path[256]{};
        uint32_t cursor = 0u;
        int64_t async_result = 0;
    };

    struct AudioChannel {
        bool reserved = false;
        uint32_t sample_count = 1024u;
        uint32_t format = 0u;  // 0x00 = STEREO, 0x10 = MONO
        int32_t vol_left = 0x8000;
        int32_t vol_right = 0x8000;
        uint32_t sample_rate = 44100u;
        uint32_t frac_pos = 0u;
        int16_t hist_l[3]{};
        int16_t hist_r[3]{};
        uint32_t mix_cursor = 0u;
    };

    struct GeCallbackEntry {
        bool used = false;
        uint32_t signal_func = 0u;
        uint32_t signal_arg = 0u;
        uint32_t finish_func = 0u;
        uint32_t finish_arg = 0u;
    };

    struct SubIntrHandler {
        bool used = false;
        bool enabled = false;
        int32_t intrno = 0;
        int32_t subno = 0;
        uint32_t handler_pc = 0u;
        uint32_t arg = 0u;
        uint32_t gp = 0u;
    };

    void handle_syscall(core::AllegrexState& st, core::PspMemory& mem, uint32_t code) noexcept;
    uint32_t invoke_guest_callback(core::AllegrexState& st,
                                   core::PspMemory& mem,
                                   uint32_t func_pc,
                                   uint32_t arg0,
                                   uint32_t arg1,
                                   uint32_t arg2 = 0u,
                                   uint32_t arg3 = 0u,
                                   uint32_t arg4 = 0u) noexcept;
    void tick_adhoc_matching(core::PspMemory& mem, core::AllegrexCpu& cpu) noexcept;
    bool dispatch_nid(core::AllegrexState& st,
                      core::PspMemory& mem,
                      const char* lib,
                      uint32_t nid,
                      bool& warn_flag) noexcept;

    uint32_t submit_audio_channel(core::PspMemory& mem,
                                  size_t ch_idx,
                                  int32_t vol_left,
                                  int32_t vol_right,
                                  uint32_t buf_va,
                                  bool blocking) noexcept;
    void flush_audio_frame() noexcept;

    uint32_t alloc_user_mem(const core::PspMemory& mem, uint32_t size, uint32_t align = 64u) noexcept;
    void save_current_thread(const core::AllegrexState& st) noexcept;
    void restore_thread(core::AllegrexState& st, size_t idx) noexcept;
    bool switch_to_next_ready_thread(core::AllegrexState& st) noexcept;
    bool has_live_threads() const noexcept;
    void wake_sema_waiters(int32_t sema_uid) noexcept;
    void wake_evf_waiters(core::PspMemory& mem, int32_t evf_uid) noexcept;
    void wake_mbx_waiters(core::PspMemory& mem, int32_t mbx_uid) noexcept;
    void wake_mutex_waiters(int32_t mutex_uid) noexcept;
    void wake_thread_end_waiters(int32_t finished_uid) noexcept;
    bool init_pgd_on_file(OpenFile& f, const uint8_t* optional_key, uint32_t base_offset) noexcept;
    void handle_savedata_update(core::PspMemory& mem) noexcept;
    bool read_raw_iso_slice(const core::IsoFileLocation& loc,
                            uint32_t file_offset,
                            uint8_t* dst,
                            uint32_t len) const noexcept;
    void log_line(const char* msg) const noexcept;

    HleLogFn log_fn_ = nullptr;
    void* log_user_ = nullptr;
    core::IsoImage* disc_iso_ = nullptr;
    CtrlSnapshot ctrl_{};
    DisplayState display_{};
    gpu::PspGe ge_{};

    std::array<BoundImport, kMaxBoundImports> bound_imports_{};
    uint32_t bound_count_ = 0u;
    uint32_t unresolved_count_ = 0u;

    std::array<MemBlock, kMaxMemBlocks> mem_blocks_{};
    uint32_t heap_base_ = 0x08A00000u;
    uint32_t heap_cursor_ = 0x08A00000u;
    uint32_t heap_limit_ = 0x09E00000u;

    std::array<HleThread, kMaxThreads> threads_{};
    size_t current_thread_idx_ = 0u;
    int32_t next_uid_ = 0x100;
    uint32_t stack_cursor_ = 0x09FF0000u;

    std::array<SyncObject, kMaxSyncObjects> syncs_{};
    std::array<FplPool, 32u> fpls_{};
    std::array<VplPool, 32u> vpls_{};
    std::array<OpenFile, kMaxOpenFiles> files_{};
    char io_cwd_[256]{};
    static constexpr size_t kAudioWideDelayFrames = 576u;  // 12 ms @ 48 kHz early reflection ring
    std::array<AudioChannel, kMaxAudioChannels> audio_channels_{};
    std::array<int32_t, kMaxAudioMixFrames * 2u> audio_mix_bus_{};
    std::array<int16_t, kMaxAudioMixFrames * 2u> audio_out_pcm_{};
    std::array<int16_t, kAudioWideDelayFrames * 2u> audio_wide_delay_{};
    uint32_t audio_wide_cursor_ = 0u;
    AudioFilterMode audio_filter_mode_ = AudioFilterMode::Cubic;
    uint32_t audio_mix_frames_ = 0u;
    uint64_t audio_frames_emitted_ = 0u;
    uint32_t prng_state_[4]{0x12345678u, 0x9ABCDEF0u, 0x13579BDFu, 0x2468ACE0u};
    uint32_t ctrl_prev_buttons_ = 0u;
    int32_t impose_lang_ = 1;
    int32_t impose_button_ = 1;
    int32_t util_savedata_status_ = 0;
    int32_t util_msgdialog_status_ = 0;
    int32_t util_osk_status_ = 0;
    uint32_t util_osk_param_ = 0u;
    int32_t util_netconf_status_ = 0;
    int32_t util_gdinstall_status_ = 0;
    int32_t util_screenshot_status_ = 0;
    uint32_t util_savedata_param_ = 0u;
    uint32_t util_msgdialog_param_ = 0u;
    uint32_t util_gdinstall_param_ = 0u;
    audio::PspSasEngine sas_{};
    audio::PspAtracEngine atrac_{};
    uint32_t ge_active_qid_ = 0u;
    uint32_t ge_active_pc_ = 0u;
    int32_t ge_active_cbid_ = -1;
    bool ge_active_open_ = false;
    std::array<GeCallbackEntry, kMaxGeCallbacks> ge_callbacks_{};
    std::array<SubIntrHandler, 16u> sub_intrs_{};
    bool in_callback_ = false;
    bool callback_done_ = false;
    core::KirkEngine kirk_{};
    uint8_t npdrm_licensee_key_[16]{};
    bool npdrm_has_licensee_key_ = false;
    bool exit_requested_ = false;
    bool cpu_halted_ = false;
    uint32_t halt_pc_ = 0u;
    uint32_t halt_instr_ = 0u;
    int32_t exit_code_ = 0;
    bool yield_requested_ = false;
    bool stop_slice_ = false;
    core::AllegrexCpu* active_cpu_ = nullptr;
    core::AdhocHubClient* adhoc_hub_ = nullptr;
    HleOskPromptFn osk_prompt_fn_ = nullptr;
    void* osk_prompt_user_ = nullptr;
    HleSavePickerFn save_picker_fn_ = nullptr;
    void* save_picker_user_ = nullptr;
    char system_nickname_[24]{'P','L','A','Y','E','R','_','P','S','5','\0'};
    uint16_t adhoc_pdp_ports_[8]{};
    struct AdhocCtlHandler {
        bool used = false;
        int32_t id = 0;
        uint32_t pc = 0u;
        uint32_t userdata = 0u;
        uint32_t gp = 0u;
        int32_t pending_event = -1;
    };
    struct AdhocMatchingCtx {
        bool used = false;
        bool started = false;
        int32_t id = 0;
        int32_t mode = 0;       // 1=HOST, 2=CLIENT, 3=PTP
        int32_t max_peers = 4;
        uint16_t port = 0u;
        uint32_t callback_pc = 0u;
        uint32_t gp = 0u;
        uint16_t hello_opt_len = 0u;
        uint8_t hello_opt[256]{};
        uint64_t last_hello_vblank = 0u;
        uint8_t members[8][6]{};
        uint32_t member_count = 0u;
        struct PendingEvent {
            uint32_t event_id = 0u;
            uint8_t mac[6]{};
        };
        PendingEvent pending_events[8]{};
        uint32_t pending_event_count = 0u;
    };
    AdhocCtlHandler adhoc_ctl_handlers_[4]{};
    AdhocMatchingCtx adhoc_matching_{};
    char adhoc_group_name_[16]{};
    uint32_t adhoc_ctl_state_ = 0u;
    core::AdhocPacket adhoc_pdp_rx_[16]{};
    uint32_t adhoc_pdp_rx_head_ = 0u;
    uint32_t adhoc_pdp_rx_tail_ = 0u;
    uint32_t last_frame_cycles_ = 0u;
    uint64_t frame_start_cycles_ = 0u;
    bool vblank_waited_this_frame_ = false;
    uint64_t total_cycles_ = 0u;
    struct SyscallTraceEntry {
        const char* lib = nullptr;
        uint32_t nid = 0u;
        uint32_t a0 = 0u;
        uint32_t a1 = 0u;
        uint32_t a2 = 0u;
        uint32_t v0 = 0u;
        uint32_t pc = 0u;
        int32_t tid = 0;
    };
    static constexpr size_t kTraceCap = 48u;
    SyscallTraceEntry trace_ring_[kTraceCap]{};
    uint32_t trace_head_ = 0u;
    uint32_t trace_count_ = 0u;
};

}  // namespace p5psp::hle