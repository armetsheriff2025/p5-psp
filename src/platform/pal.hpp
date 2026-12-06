#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::platform {

struct PlatformCapabilities {
    const char* name;
    uint32_t page_size_bytes;
    bool supports_direct_rwx_jit;
    const char* default_memstick_dir;
    const char* default_usb_dir;
};

struct GuestMemoryBlock {
    void* data = nullptr;
    size_t size = 0;
    size_t mapped_size = 0;
    int64_t physical_start = -1;
};

enum PadButton : uint32_t {
    kPadNone     = 0u,
    kPadL3       = 0x00000002u,
    kPadR3       = 0x00000004u,
    kPadOptions  = 0x00000008u,
    kPadUp       = 0x00000010u,
    kPadRight    = 0x00000020u,
    kPadDown     = 0x00000040u,
    kPadLeft     = 0x00000080u,
    kPadL2       = 0x00000100u,
    kPadR2       = 0x00000200u,
    kPadL1       = 0x00000400u,
    kPadR1       = 0x00000800u,
    kPadTriangle = 0x00001000u,
    kPadCircle   = 0x00002000u,
    kPadCross    = 0x00004000u,
    kPadSquare   = 0x00008000u,
    kPadTouchPad = 0x00100000u,
};

struct PadState {
    bool connected = false;
    int32_t handle = -1;
    uint32_t buttons = 0;
    uint8_t lx = 128u;
    uint8_t ly = 128u;
    uint8_t rx = 128u;
    uint8_t ry = 128u;
    uint8_t l2 = 0u;
    uint8_t r2 = 0u;
    uint8_t battery_bars = 3u;  // 0..3 bars (live DualSense status)
    bool is_charging = false;   // true when USB wired / charging
};

struct NetworkStatus {
    bool connected = false;
    bool is_wifi = true;
    uint8_t signal_percent = 100u;  // 0..100 Wi-Fi RSSI (100 when Ethernet wired)
    char ip_address[24]{};
};

struct FileEntry {
    static constexpr size_t kMaxNameLen = 128u;
    static constexpr size_t kMaxPathLen = 256u;

    char name[kMaxNameLen]{};
    char full_path[kMaxPathLen]{};
    bool is_dir = false;
    bool is_game = false;
};

struct GameEntry {
    char title[64]{};
    char path[FileEntry::kMaxPathLen]{};
    bool from_eboot_dir = false;
};

struct FileStream {
    intptr_t handle = -1;
    uint64_t size = 0u;
};

enum FileOpenFlag : uint32_t {
    kFileOpenRead   = 0x01u,
    kFileOpenWrite  = 0x02u,
    kFileOpenCreate = 0x04u,
    kFileOpenTrunc  = 0x08u,
    kFileOpenAppend = 0x10u,
};

/// Return runtime capabilities for the active host (macOS/Linux) or PS5 Prospero target.
[[nodiscard]] PlatformCapabilities query_capabilities() noexcept;

/// Allocate zero-initialized host/PS5-direct memory suitable for PSP guest RAM/VRAM.
[[nodiscard]] GuestMemoryBlock allocate_guest_memory(size_t bytes) noexcept;

/// Release memory previously returned by allocate_guest_memory().
void free_guest_memory(GuestMemoryBlock& block) noexcept;

/// Initialize platform controller input subsystem (UserService + DualSense on PS5).
bool init_pad() noexcept;

/// Poll latest controller button and stick state (auto-reconnects if initialized).
[[nodiscard]] PadState poll_pad() noexcept;

/// Release platform controller handle cleanly.
void shutdown_pad() noexcept;

/// Drive DualSense vibration motors (0..255 each; cached to avoid redundant IPC calls).
void set_pad_vibration(uint8_t small_motor, uint8_t large_motor) noexcept;

/// Set DualSense lightbar RGB color (cached to avoid redundant IPC calls).
void set_pad_lightbar(uint8_t r, uint8_t g, uint8_t b) noexcept;

/// Restore DualSense lightbar to the system default color.
void reset_pad_lightbar() noexcept;

inline constexpr uint32_t kAudioSampleRate = 48000u;
inline constexpr uint32_t kAudioGrainFrames = 256u;

/// Initialize platform 48 kHz S16 stereo audio output (libSceAudioOut + worker thread on PS5).
bool init_audio() noexcept;

/// Return whether platform audio output is initialized and active.
[[nodiscard]] bool is_audio_ready() noexcept;

/// Enqueue interleaved 48 kHz S16 stereo PCM frames (2 int16 values per frame) into the lock-free ring.
size_t push_audio_frames(const int16_t* stereo_pcm, size_t frame_count) noexcept;

/// Drain up to max_frames interleaved 48 kHz S16 stereo PCM frames from the ring (for host tests/tools).
size_t pop_audio_frames(int16_t* out_stereo_pcm, size_t max_frames) noexcept;

/// Discard any queued PCM frames (e.g. when returning to launcher menu).
void clear_audio_queue() noexcept;

/// Query number of stereo frames currently queued in the audio ring buffer.
[[nodiscard]] size_t queued_audio_frames() noexcept;

/// Total stereo frames ever submitted via push_audio_frames().
[[nodiscard]] uint64_t total_audio_frames_submitted() noexcept;

/// Stop audio worker thread and close hardware audio port cleanly.
void shutdown_audio() noexcept;

/// Monotonic high-resolution timestamp in microseconds for frame/CPU profiling.
[[nodiscard]] uint64_t monotonic_time_us() noexcept;

/// Return current local wall-clock hour (0..23) and minute (0..59) for Console OS status bar.
bool get_local_time_hm(uint32_t& out_hour24, uint32_t& out_minute) noexcept;

/// Fetch the signed-in PS5 user profile name (sceUserServiceGetUserName) or host username.
bool get_system_user_name(char* out_name, size_t cap) noexcept;

/// Query live PS5 network link state, connection type (Wi-Fi/LAN), RSSI %, and IP address (rate-limited).
[[nodiscard]] NetworkStatus query_network_status() noexcept;

struct NetSocket {
    int32_t fd = -1;
    [[nodiscard]] bool valid() const noexcept { return fd >= 0; }
};

enum class NetIoResult : uint8_t {
    Ok = 0,
    WouldBlock = 1,
    Closed = 2,
    Error = 3,
};

/// Initialize platform socket stack (libSceNet on PS5; no-op on POSIX host).
bool net_init() noexcept;

/// Parse dotted-quad IPv4 string ("192.168.12.157") into network-byte-order uint32_t.
[[nodiscard]] bool net_parse_ipv4(const char* ipv4_str, uint32_t& out_ip_be) noexcept;

/// Format network-byte-order IPv4 uint32_t into dotted-quad ASCII string.
void net_format_ipv4(uint32_t ip_be, char* out_str, size_t cap) noexcept;

/// Open a non-blocking TCP socket and initiate connection to (ip_be, port_host).
[[nodiscard]] NetSocket net_tcp_connect_nb(uint32_t ip_be, uint16_t port_host) noexcept;

/// Poll non-blocking TCP connect state: Ok=connected, WouldBlock=still connecting, Error=failed.
[[nodiscard]] NetIoResult net_tcp_poll_connect(NetSocket sock, uint32_t ip_be, uint16_t port_host) noexcept;

/// Non-blocking TCP send; writes bytes sent into out_sent.
[[nodiscard]] NetIoResult net_tcp_send(NetSocket sock,
                                       const uint8_t* data,
                                       size_t len,
                                       size_t& out_sent) noexcept;

/// Non-blocking TCP recv; writes bytes received into out_recv.
[[nodiscard]] NetIoResult net_tcp_recv(NetSocket sock,
                                       uint8_t* dst,
                                       size_t cap,
                                       size_t& out_recv) noexcept;

/// Open a non-blocking UDP socket, optionally bound to bind_port_host (0 = ephemeral).
[[nodiscard]] NetSocket net_udp_open_nb(uint16_t bind_port_host, bool enable_broadcast) noexcept;

/// Non-blocking UDP sendto (ip_be in network byte order, port_host in host byte order).
[[nodiscard]] NetIoResult net_udp_send_to(NetSocket sock,
                                          uint32_t ip_be,
                                          uint16_t port_host,
                                          const uint8_t* data,
                                          size_t len) noexcept;

/// Non-blocking UDP recvfrom; outputs sender IP (network byte order), port (host byte order), and bytes read.
[[nodiscard]] NetIoResult net_udp_recv_from(NetSocket sock,
                                            uint8_t* dst,
                                            size_t cap,
                                            size_t& out_recv,
                                            uint32_t& out_src_ip_be,
                                            uint16_t& out_src_port_host) noexcept;

/// Close a TCP or UDP socket opened by PAL networking functions.
void net_close(NetSocket& sock) noexcept;

/// Callback invoked for each item [0..count-1] in parallel_for().
using ParallelJobFn = void (*)(uint32_t item_index, void* ctx) noexcept;

/// Spawn up to max_workers persistent background worker threads (PS5 Zen 2 cores / host threads).
uint32_t init_worker_pool(uint32_t max_workers = 4u) noexcept;

/// Return total parallel execution lanes (1 main thread + active workers).
[[nodiscard]] uint32_t worker_pool_size() noexcept;

/// Execute fn(0..count-1, ctx) across the calling thread and active worker threads (dynamic work-stealing).
void parallel_for(uint32_t count, ParallelJobFn fn, void* ctx) noexcept;

/// Kick fn(0..count-1, ctx) asynchronously across the background worker threads and return immediately.
/// Any previous async job is awaited first. Call parallel_wait() before reading/reusing ctx or outputs.
void parallel_for_async(uint32_t count, ParallelJobFn fn, void* ctx) noexcept;

/// Help drain any remaining items of an in-flight parallel_for_async() job and wait until all workers finish.
void parallel_wait() noexcept;

/// Return whether a parallel_for_async() job has been kicked and not yet awaited via parallel_wait().
[[nodiscard]] bool parallel_is_busy() noexcept;

/// Stop persistent worker threads cleanly.
void shutdown_worker_pool() noexcept;

/// Safely probe whether the runtime sandbox permits dual-mapped executable JIT pages.
[[nodiscard]] bool probe_jit_support(uint32_t* out_error_code = nullptr) noexcept;

/// List files and subdirectories inside dir_path without dynamic heap allocation.
[[nodiscard]] size_t list_directory(const char* dir_path,
                                    FileEntry* out_entries,
                                    size_t max_entries) noexcept;

/// Scan candidate PSP roots for .iso/.cso/.pbp/.elf files and <Subdir>/EBOOT.PBP bundles.
[[nodiscard]] size_t scan_psp_games(const char* const* root_dirs,
                                    size_t root_count,
                                    GameEntry* out_games,
                                    size_t max_games) noexcept;

/// Read up to max_bytes from a host/PS5 file into dst; optionally report full file size.
[[nodiscard]] size_t read_file_bytes(const char* path,
                                     uint8_t* dst,
                                     size_t max_bytes,
                                     size_t* out_total_size = nullptr) noexcept;

/// Open a persistent read-only file stream for random-access ISO/CSO sector reads.
[[nodiscard]] FileStream open_file_stream(const char* path) noexcept;

/// Random-access read compatible with core::DiscReadCallback (`void*` points to FileStream).
[[nodiscard]] bool read_file_stream_at(void* file_stream_ptr,
                                         uint64_t offset,
                                         uint8_t* dst,
                                         size_t len) noexcept;

/// Close a stream opened by open_file_stream() or open_rw_file_stream().
void close_file_stream(FileStream& fs) noexcept;

/// Return writable persistent storage root ("/download0" on PS5; default "./p5psp_data" on host).
[[nodiscard]] const char* persistent_root_dir() noexcept;

/// Override persistent storage root directory (used by host tests / CLI).
void set_persistent_root_dir(const char* dir) noexcept;

/// Create dir_path and any missing parent directories.
bool make_directory_recursive(const char* dir_path) noexcept;

/// Query whether path exists, whether it is a directory, and its byte size (if regular file).
[[nodiscard]] bool file_stat(const char* path,
                             uint64_t* out_size = nullptr,
                             bool* out_is_dir = nullptr) noexcept;

/// Atomically write data[0..size) to path via <path>.tmp + fsync + rename (creating parent dirs).
bool write_file_atomic(const char* path, const uint8_t* data, size_t size) noexcept;

/// Delete a regular file, remove an empty directory, or rename a file/directory.
bool delete_file(const char* path) noexcept;
bool remove_directory(const char* path) noexcept;
bool rename_file(const char* old_path, const char* new_path) noexcept;

/// Open a persistent read/write file handle using FileOpenFlag bits (for ms0: HLE file I/O).
[[nodiscard]] FileStream open_rw_file_stream(const char* path, uint32_t open_flags) noexcept;

/// Write len bytes at offset into a stream opened by open_rw_file_stream(); updates fs.size on growth.
[[nodiscard]] size_t write_file_stream_at(FileStream& fs,
                                          uint64_t offset,
                                          const uint8_t* src,
                                          size_t len) noexcept;

/// Recursively copy files/subdirectories from src_dir into dst_dir (bounded depth, zero heap).
/// Returns number of files successfully copied.
size_t copy_directory_tree(const char* src_dir, const char* dst_dir, uint32_t max_depth = 6u) noexcept;

/// Check whether a filename ends with a PSP runnable/disc extension (.iso/.cso/.pbp/.elf/.prx).
[[nodiscard]] bool is_psp_game_filename(const char* name) noexcept;

/// Log an informational line to stdout (host) and kernel debug output / klog (PS5),
/// and record it into the in-memory circular debug log buffer for the Emulator Debug Panel.
void log_info(const char* message) noexcept;

/// Copy up to max_lines most-recent [P5PSP] log entries (oldest -> newest) into out_lines.
/// Returns number of lines written; optionally reports total log count since boot.
static constexpr size_t kDebugLogLineCap = 160u;
static constexpr size_t kDebugLogMaxEntries = 64u;
[[nodiscard]] size_t get_recent_logs(char (*out_lines)[kDebugLogLineCap],
                                     size_t max_lines,
                                     uint64_t* out_total_count = nullptr) noexcept;

}  // namespace p5psp::platform
