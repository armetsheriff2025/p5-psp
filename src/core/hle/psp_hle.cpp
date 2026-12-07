#include "core/hle/psp_hle.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace p5psp::hle {

namespace {

constexpr uint32_t kPspErrNoFreeMem = 0x800200D9u;
constexpr uint32_t kPspErrInvalidUid = 0x800200CBu;
constexpr uint32_t kPspErrFileNotFound = 0x80010002u;
constexpr uint32_t kPspErrWaitTimeout = 0x800201A8u;      // SCE_KERNEL_ERROR_WAIT_TIMEOUT
constexpr uint32_t kPspErrSemaZero = 0x800201ADu;         // SCE_KERNEL_ERROR_SEMA_ZERO
constexpr uint32_t kPspErrEvfCond = 0x800201AEu;          // SCE_KERNEL_ERROR_EVF_COND
constexpr uint32_t kPspErrMboxNoMsg = 0x800201B0u;        // SCE_KERNEL_ERROR_MBOX_NOMSG
constexpr uint32_t kPspErrLwMutexLockFail = 0x800201C6u;  // SCE_KERNEL_ERROR_LWMUTEX_LOCKED

[[nodiscard]] constexpr uint32_t align_up_u32(uint32_t v, uint32_t align) noexcept {
    return ((v + align - 1u) / align) * align;
}

void write_guest_cstr(core::PspMemory& mem, uint32_t addr, const char* s, size_t max_len) noexcept {
    if (!s || addr == 0u || max_len == 0u) {
        return;
    }
    size_t i = 0u;
    while (i + 1u < max_len && s[i] != '\0') {
        mem.write8(addr + static_cast<uint32_t>(i), static_cast<uint8_t>(s[i]));
        ++i;
    }
    mem.write8(addr + static_cast<uint32_t>(i), 0u);
}

void read_guest_cstr(const core::PspMemory& mem, uint32_t addr, char* dst, size_t cap) noexcept {
    if (!dst || cap == 0u) {
        return;
    }
    if (addr == 0u || !mem.is_valid_range(addr, 1u)) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0u;
    while (i + 1u < cap && mem.is_valid_range(addr + static_cast<uint32_t>(i), 1u)) {
        const uint8_t ch = mem.read8(addr + static_cast<uint32_t>(i));
        if (ch == 0u) {
            break;
        }
        dst[i++] = static_cast<char>(ch);
    }
    dst[i] = '\0';
}

const char* strip_disc_prefix(const char* path) noexcept {
    if (!path) {
        return "";
    }
    const char* colon = std::strchr(path, ':');
    const char* p = colon ? (colon + 1) : path;
    while (*p == '/') {
        ++p;
    }
    return p;
}

[[nodiscard]] bool is_ms0_path(const char* path) noexcept {
    if (!path) {
        return false;
    }
    auto eq_ci = [](const char* a, const char* b, size_t n) noexcept -> bool {
        for (size_t i = 0u; i < n; ++i) {
            char ca = a[i];
            char cb = b[i];
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca + ('a' - 'A'));
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb + ('a' - 'A'));
            if (ca != cb) return false;
        }
        return true;
    };
    return (std::strlen(path) >= 4u && eq_ci(path, "ms0:", 4u)) ||
           (std::strlen(path) >= 7u && eq_ci(path, "fatms0:", 7u));
}

/// Sanitize a guest ms0:/... path into <persistent_root>/memstick/<rel>, rejecting any ".." traversal.
[[nodiscard]] bool resolve_ms0_host_path(const char* guest_path, char* out_host, size_t out_cap) noexcept {
    if (!is_ms0_path(guest_path) || !out_host || out_cap < 32u) {
        return false;
    }
    const char* p = std::strchr(guest_path, ':');
    if (!p) {
        return false;
    }
    ++p;
    while (*p == '/' || *p == '\\') {
        ++p;
    }

    char clean[200]{};
    size_t clen = 0u;
    size_t seg_start = 0u;
    for (size_t i = 0u; ; ++i) {
        const char ch = p[i];
        const bool is_sep = (ch == '/' || ch == '\\' || ch == '\0');
        if (is_sep) {
            const size_t seg_len = clen - seg_start;
            if (seg_len == 2u && clean[seg_start] == '.' && clean[seg_start + 1u] == '.') {
                return false;  // Reject directory traversal.
            }
            if (seg_len == 1u && clean[seg_start] == '.') {
                clen = seg_start;
            }
            if (ch == '\0') {
                break;
            }
            if (clen > 0u && clean[clen - 1u] != '/') {
                if (clen + 1u >= sizeof(clean)) {
                    return false;
                }
                clean[clen++] = '/';
            }
            seg_start = clen;
        } else {
            if (clen + 1u >= sizeof(clean)) {
                return false;
            }
            clean[clen++] = ch;
        }
    }
    while (clen > 0u && clean[clen - 1u] == '/') {
        --clen;
    }
    clean[clen] = '\0';

    const char* root = platform::persistent_root_dir();
    const int n = (clen > 0u)
                      ? std::snprintf(out_host, out_cap, "%s/memstick/%s", root, clean)
                      : std::snprintf(out_host, out_cap, "%s/memstick", root);
    return n > 0 && static_cast<size_t>(n) < out_cap;
}

[[nodiscard]] uint8_t apply_stick_deadzone(uint8_t raw, uint8_t deadzone) noexcept {
    if (deadzone == 0u || deadzone >= 120u) {
        return raw;
    }
    const int32_t delta = static_cast<int32_t>(raw) - 128;
    const int32_t abs_d = (delta < 0) ? -delta : delta;
    if (abs_d <= static_cast<int32_t>(deadzone)) {
        return 128u;
    }
    const int32_t max_mag = (delta < 0) ? 128 : 127;
    const int32_t span = max_mag - static_cast<int32_t>(deadzone);
    const int32_t scaled = ((abs_d - static_cast<int32_t>(deadzone)) * max_mag) / span;
    const int32_t clamped = std::clamp<int32_t>(scaled, 0, max_mag);
    const int32_t out = (delta < 0) ? (128 - clamped) : (128 + clamped);
    return static_cast<uint8_t>(std::clamp<int32_t>(out, 0, 255));
}

}  // namespace

CtrlSnapshot map_pad_to_psp_ctrl(const platform::PadState& pad, const CtrlRemapConfig& cfg) noexcept {
    CtrlSnapshot out{};
    uint32_t b = 0u;
    const bool l2_held = (pad.buttons & platform::kPadL2) != 0u || pad.l2 > 64u;
    const bool r2_held = (pad.buttons & platform::kPadR2) != 0u || pad.r2 > 64u;
    const bool opt_held = (pad.buttons & platform::kPadOptions) != 0u;

    if (cfg.reserve_touchpad_for_overlay) {
        if (l2_held && opt_held) {
            b |= kPspCtrlSelect;
        } else {
            if (opt_held) b |= kPspCtrlStart;
            if ((pad.buttons & platform::kPadL1) != 0u || l2_held) b |= kPspCtrlLTrigger;
        }
    } else {
        if ((pad.buttons & (platform::kPadTouchPad | platform::kPadL3)) != 0u) b |= kPspCtrlSelect;
        if (opt_held) b |= kPspCtrlStart;
        if ((pad.buttons & platform::kPadL1) != 0u || l2_held) b |= kPspCtrlLTrigger;
    }
    if ((pad.buttons & platform::kPadR1) != 0u || r2_held) b |= kPspCtrlRTrigger;
    if ((pad.buttons & platform::kPadUp) != 0u) b |= kPspCtrlUp;
    if ((pad.buttons & platform::kPadRight) != 0u) b |= kPspCtrlRight;
    if ((pad.buttons & platform::kPadDown) != 0u) b |= kPspCtrlDown;
    if ((pad.buttons & platform::kPadLeft) != 0u) b |= kPspCtrlLeft;
    if ((pad.buttons & platform::kPadTriangle) != 0u) b |= kPspCtrlTriangle;
    if ((pad.buttons & platform::kPadCircle) != 0u) b |= kPspCtrlCircle;
    if ((pad.buttons & platform::kPadCross) != 0u) b |= kPspCtrlCross;
    if ((pad.buttons & platform::kPadSquare) != 0u) b |= kPspCtrlSquare;

    const int32_t rx_d = static_cast<int32_t>(pad.rx) - 128;
    const int32_t ry_d = static_cast<int32_t>(pad.ry) - 128;
    const int32_t thresh = static_cast<int32_t>(cfg.right_threshold);

    if (cfg.right_stick_mode == RightStickMode::DPadCamera) {
        if (rx_d <= -thresh) b |= kPspCtrlLeft;
        if (rx_d >= thresh)  b |= kPspCtrlRight;
        if (ry_d <= -thresh) b |= kPspCtrlUp;
        if (ry_d >= thresh)  b |= kPspCtrlDown;
        out.lx = apply_stick_deadzone(pad.lx, cfg.left_deadzone);
        out.ly = apply_stick_deadzone(pad.ly, cfg.left_deadzone);
    } else if (cfg.right_stick_mode == RightStickMode::FaceCamera) {
        if (rx_d <= -thresh) b |= kPspCtrlSquare;
        if (rx_d >= thresh)  b |= kPspCtrlCircle;
        if (ry_d <= -thresh) b |= kPspCtrlTriangle;
        if (ry_d >= thresh)  b |= kPspCtrlCross;
        out.lx = apply_stick_deadzone(pad.lx, cfg.left_deadzone);
        out.ly = apply_stick_deadzone(pad.ly, cfg.left_deadzone);
    } else if (cfg.right_stick_mode == RightStickMode::SwapSticks) {
        const int32_t lx_d = static_cast<int32_t>(pad.lx) - 128;
        const int32_t ly_d = static_cast<int32_t>(pad.ly) - 128;
        if (lx_d <= -thresh) b |= kPspCtrlLeft;
        if (lx_d >= thresh)  b |= kPspCtrlRight;
        if (ly_d <= -thresh) b |= kPspCtrlUp;
        if (ly_d >= thresh)  b |= kPspCtrlDown;
        out.lx = apply_stick_deadzone(pad.rx, cfg.left_deadzone);
        out.ly = apply_stick_deadzone(pad.ry, cfg.left_deadzone);
    } else {
        out.lx = apply_stick_deadzone(pad.lx, cfg.left_deadzone);
        out.ly = apply_stick_deadzone(pad.ly, cfg.left_deadzone);
    }

    out.buttons = b;
    return out;
}

CtrlSnapshot map_pad_to_psp_ctrl(const platform::PadState& pad) noexcept {
    return map_pad_to_psp_ctrl(pad, CtrlRemapConfig{});
}

int32_t catmull_rom_sample(int32_t y0, int32_t y1, int32_t y2, int32_t y3, uint32_t frac16) noexcept {
    const int64_t t = static_cast<int64_t>(frac16 & 0xFFFFu);
    if (t == 0) {
        return y1;
    }
    const int64_t c1 = static_cast<int64_t>(y2) - static_cast<int64_t>(y0);
    const int64_t c2 = 2 * static_cast<int64_t>(y0) - 5 * static_cast<int64_t>(y1) +
                       4 * static_cast<int64_t>(y2) - static_cast<int64_t>(y3);
    const int64_t c3 = -static_cast<int64_t>(y0) + 3 * static_cast<int64_t>(y1) -
                       3 * static_cast<int64_t>(y2) + static_cast<int64_t>(y3);
    // Keep 8 extra guard bits through Horner evaluation to prevent truncation noise.
    int64_t r = ((c3 << 8) * t) >> 16;
    r = ((r + (c2 << 8)) * t) >> 16;
    r = ((r + (c1 << 8)) * t) >> 17;  // divides by 2 * 65536
    return static_cast<int32_t>(static_cast<int64_t>(y1) + ((r + 128) >> 8));
}

int16_t soft_clip_s16(int32_t x) noexcept {
    constexpr int32_t kKnee = 26214;     // 80% full scale (-1.94 dBFS)
    constexpr int32_t kHeadroom = 6553;  // 32767 - 26214
    if (x >= -kKnee && x <= kKnee) {
        return static_cast<int16_t>(x);
    }
    const bool neg = (x < 0);
    const int64_t ax = neg ? -static_cast<int64_t>(x) : static_cast<int64_t>(x);
    const int64_t over = ax - kKnee;
    const int64_t compressed = (over * kHeadroom) / (over + kHeadroom);
    const int32_t mag = static_cast<int32_t>(kKnee + compressed);
    const int32_t signed_val = neg ? -mag : mag;
    return static_cast<int16_t>(std::clamp<int32_t>(signed_val, -32767, 32767));
}

void PspHleKernel::reset(core::PspMemory& mem) noexcept {
    bound_imports_.fill(BoundImport{});
    bound_count_ = 0u;
    unresolved_count_ = 0u;
    mem_blocks_.fill(MemBlock{});
    threads_.fill(HleThread{});
    syncs_.fill(SyncObject{});
    fpls_.fill(FplPool{});
    vpls_.fill(VplPool{});
    io_cwd_[0] = '\0';
    for (auto& f : files_) {
        if (f.used && f.is_host_file) {
            platform::close_file_stream(f.host_fs);
        }
    }
    files_.fill(OpenFile{});
    audio_channels_.fill(AudioChannel{});
    audio_mix_bus_.fill(0);
    audio_wide_delay_.fill(0);
    audio_wide_cursor_ = 0u;
    audio_mix_frames_ = 0u;
    audio_frames_emitted_ = 0u;
    current_thread_idx_ = 0u;
    next_uid_ = 0x100;
    heap_base_ = 0x08A00000u;
    heap_cursor_ = 0x08A00000u;
    const uint32_t ram_top = 0x08000000u + mem.main_ram_size();
    heap_limit_ = ram_top - 0x00400000u;
    stack_cursor_ = ram_top - 0x00010000u;
    display_ = DisplayState{};
    ge_.reset();
    ctrl_prev_buttons_ = 0u;
    impose_lang_ = 1;
    impose_button_ = 1;
    util_savedata_status_ = 0;
    util_msgdialog_status_ = 0;
    util_osk_status_ = 0;
    util_osk_param_ = 0u;
    util_netconf_status_ = 0;
    util_gdinstall_status_ = 0;
    util_screenshot_status_ = 0;
    util_savedata_param_ = 0u;
    util_msgdialog_param_ = 0u;
    util_gdinstall_param_ = 0u;
    sas_.reset();
    atrac_.reset();
    ge_active_qid_ = 0u;
    ge_active_pc_ = 0u;
    ge_active_cbid_ = -1;
    ge_active_open_ = false;
    ge_callbacks_.fill(GeCallbackEntry{});
    sub_intrs_.fill(SubIntrHandler{});
    in_callback_ = false;
    callback_done_ = false;
    std::memset(npdrm_licensee_key_, 0, sizeof(npdrm_licensee_key_));
    npdrm_has_licensee_key_ = false;
    exit_requested_ = false;
    cpu_halted_ = false;
    halt_pc_ = 0u;
    halt_instr_ = 0u;
    exit_code_ = 0;
    yield_requested_ = false;
    last_frame_cycles_ = 0u;
    total_cycles_ = 0u;
    for (auto& p : adhoc_pdp_ports_) p = 0u;
    for (auto& h : adhoc_ctl_handlers_) h = AdhocCtlHandler{};
    adhoc_matching_ = AdhocMatchingCtx{};
    std::memset(adhoc_group_name_, 0, sizeof(adhoc_group_name_));
    adhoc_ctl_state_ = 0u;
    adhoc_pdp_rx_head_ = 0u;
    adhoc_pdp_rx_tail_ = 0u;

    // Install thread-return trampoline (`addi $a0, $v0, 0; syscall kThreadReturnSyscall`)
    // and callback-return trampoline (`syscall kCallbackReturnSyscall; nop`).
    mem.write32(kThreadReturnTrampoline + 0u, 0x20440000u);
    mem.write32(kThreadReturnTrampoline + 4u, (kThreadReturnSyscall << 6) | 0x0Cu);
    mem.write32(kCallbackReturnTrampoline + 0u, (kCallbackReturnSyscall << 6) | 0x0Cu);
    mem.write32(kCallbackReturnTrampoline + 4u, 0u);
}

void PspHleKernel::set_log_callback(HleLogFn fn, void* user_data) noexcept {
    log_fn_ = fn;
    log_user_ = user_data;
}

void PspHleKernel::set_system_nickname(const char* nick) noexcept {
    if (!nick || nick[0] == '\0') {
        std::snprintf(system_nickname_, sizeof(system_nickname_), "PLAYER_PS5");
        return;
    }
    std::snprintf(system_nickname_, sizeof(system_nickname_), "%s", nick);
}

void PspHleKernel::log_line(const char* msg) const noexcept {
    if (log_fn_ && msg) {
        log_fn_(msg, log_user_);
    }
}

bool PspHleKernel::read_raw_iso_slice(const core::IsoFileLocation& loc,
                                      uint32_t file_offset,
                                      uint8_t* dst,
                                      uint32_t len) const noexcept {
    if (!disc_iso_ || !disc_iso_->is_open() || !dst) {
        return false;
    }
    if (file_offset >= loc.size) {
        return len == 0u;
    }
    const uint32_t avail = std::min(len, loc.size - file_offset);
    uint8_t sec[core::IsoImage::kSectorSize]{};
    uint32_t done = 0u;
    while (done < avail) {
        const uint32_t pos = file_offset + done;
        const uint32_t lba = loc.extent_lba + (pos / core::IsoImage::kSectorSize);
        const uint32_t sec_off = pos % core::IsoImage::kSectorSize;
        if (!disc_iso_->read_sector(lba, sec)) {
            return false;
        }
        const uint32_t chunk = std::min(avail - done, core::IsoImage::kSectorSize - sec_off);
        std::memcpy(dst + done, sec + sec_off, chunk);
        done += chunk;
    }
    return done == len;
}

bool PspHleKernel::init_pgd_on_file(OpenFile& f, const uint8_t* optional_key, uint32_t base_offset) noexcept {
    if (!f.used || !f.is_iso || !disc_iso_ || !disc_iso_->is_open()) {
        return false;
    }
    if (base_offset + 0x90u > f.iso_loc.size) {
        return false;
    }
    uint8_t hdr[0x90]{};
    if (!read_raw_iso_slice(f.iso_loc, base_offset, hdr, 0x90u)) {
        return false;
    }
    core::KirkEngine::PgdHeaderInfo info{};
    if (!kirk_.pgd_parse_header(hdr, optional_key, info)) {
        return false;
    }
    f.is_pgd = true;
    f.pgd_base_offset = base_offset;
    f.pgd = info;
    f.cursor = 0u;
    return true;
}

uint32_t PspHleKernel::alloc_user_mem(const core::PspMemory& mem, uint32_t size, uint32_t align) noexcept {
    (void)mem;
    if (size == 0u) {
        size = 16u;
    }
    if (align < 64u) {
        align = 64u;
    }
    const uint32_t aligned = align_up_u32(heap_cursor_, align);
    if (aligned <= heap_limit_ && size <= heap_limit_ - aligned) {
        heap_cursor_ = aligned + align_up_u32(size, 64u);
        return aligned;
    }
    // Fallback: first-fit scan across gaps left by freed partition blocks.
    const uint32_t req = align_up_u32(size, 64u);
    uint32_t cand = align_up_u32(heap_base_, align);
    for (uint32_t tries = 0u; tries <= kMaxMemBlocks && cand <= heap_limit_ && req <= heap_limit_ - cand; ++tries) {
        bool overlap = false;
        uint32_t next_cand = cand;
        for (const auto& blk : mem_blocks_) {
            if (!blk.used) continue;
            const uint32_t bend = blk.addr + align_up_u32(blk.size, 64u);
            if (cand < bend && cand + req > blk.addr) {
                overlap = true;
                if (bend > next_cand) next_cand = bend;
            }
        }
        if (!overlap) {
            return cand;
        }
        cand = align_up_u32(next_cand, align);
    }
    return 0u;
}

bool PspHleKernel::start_program(core::PspMemory& mem,
                                 core::AllegrexCpu& cpu,
                                 const core::LoadedElfInfo& elf_info,
                                 const char* args) noexcept {
    reset(mem);
    if (elf_info.status != core::ElfLoadStatus::Ok) {
        return false;
    }

    const uint32_t min_heap = align_up_u32(elf_info.image_end + 0x10000u, 0x10000u);
    if (min_heap > heap_cursor_ && min_heap < heap_limit_) {
        heap_cursor_ = min_heap;
    }
    heap_base_ = heap_cursor_;

    // Bind every imported (library, nid) slot and write `[jr $ra; syscall (kSyscallBase + slot)]`.
    for (uint32_t li = 0u; li < elf_info.library_count; ++li) {
        const auto& lib = elf_info.libraries[li];
        for (uint16_t f = 0u; f < lib.func_count; ++f) {
            if (bound_count_ >= kMaxBoundImports) {
                break;
            }
            const uint32_t nid = mem.is_valid_range(lib.nid_table_addr + f * 4u, 4u)
                                     ? mem.read32(lib.nid_table_addr + f * 4u)
                                     : 0u;
            const uint32_t slot = bound_count_++;
            std::snprintf(bound_imports_[slot].library, sizeof(bound_imports_[slot].library), "%s", lib.name);
            bound_imports_[slot].nid = nid;
            bound_imports_[slot].warn_logged = false;

            const uint32_t stub_va = lib.func_table_addr + f * 8u;
            if (mem.is_valid_range(stub_va, 8u)) {
                const uint32_t sc = ((kSyscallBase + slot) & 0xFFFFFu) << 6 | 0x0Cu;
                mem.write32(stub_va + 0u, 0x03E00008u);  // jr $ra
                mem.write32(stub_va + 4u, sc);           // syscall slot
            }
        }
    }

    // Write startup argument string onto main thread stack and initialize $k0 TLS area.
    constexpr uint32_t kMainStackSize = 0x40000u;  // 256 KiB stack for main thread
    const uint32_t stack_top = stack_cursor_;
    stack_cursor_ -= kMainStackSize;
    const uint32_t stack_bottom = stack_cursor_;
    for (uint32_t off = 0u; off < 256u; off += 4u) {
        mem.write32(stack_bottom + off, 0u);
    }
    const uint32_t argp = stack_top - 256u;
    const size_t arglen = args ? (std::strlen(args) + 1u) : 1u;
    write_guest_cstr(mem, argp, args ? args : "", 255u);

    HleThread& main_t = threads_[0u];
    main_t.uid = next_uid_++;
    main_t.status = ThreadStatus::Running;
    main_t.entry_pc = elf_info.entry_pc;
    main_t.stack_top = stack_top - 512u;
    main_t.stack_bottom = stack_bottom;
    main_t.stack_size = kMainStackSize;
    main_t.gp = elf_info.gp_value;
    main_t.priority = 32;
    std::snprintf(main_t.name, sizeof(main_t.name), "user_main");

    cpu.set_syscall_handler(&PspHleKernel::syscall_trampoline, this);
    cpu.reset(elf_info.entry_pc);
    cpu.state().set_reg(4u, static_cast<uint32_t>(arglen));  // $a0 = arglen
    cpu.state().set_reg(5u, argp);                            // $a1 = argp
    cpu.state().set_reg(26u, main_t.stack_bottom);            // $k0 = thread TLS base
    cpu.state().set_reg(28u, elf_info.gp_value);              // $gp
    cpu.state().set_reg(29u, main_t.stack_top);               // $sp
    cpu.state().set_reg(31u, kThreadReturnTrampoline);        // $ra -> exit_thread
    current_thread_idx_ = 0u;
    return true;
}

void PspHleKernel::save_current_thread(const core::AllegrexState& st) noexcept {
    threads_[current_thread_idx_].saved_state = st;
}

void PspHleKernel::restore_thread(core::AllegrexState& st, size_t idx) noexcept {
    current_thread_idx_ = idx;
    threads_[idx].status = ThreadStatus::Running;
    st = threads_[idx].saved_state;
}

bool PspHleKernel::has_live_threads() const noexcept {
    for (const auto& th : threads_) {
        if (th.status != ThreadStatus::Unused && th.status != ThreadStatus::Finished) {
            return true;
        }
    }
    return false;
}

bool PspHleKernel::switch_to_next_ready_thread(core::AllegrexState& st) noexcept {
    size_t best_idx = kMaxThreads;
    int32_t best_prio = 0x7FFFFFFF;
    for (size_t offset = 1u; offset <= kMaxThreads; ++offset) {
        const size_t cand = (current_thread_idx_ + offset) % kMaxThreads;
        if (threads_[cand].status == ThreadStatus::Ready && threads_[cand].priority < best_prio) {
            best_prio = threads_[cand].priority;
            best_idx = cand;
        }
    }
    if (best_idx < kMaxThreads) {
        restore_thread(st, best_idx);
        return true;
    }
    return false;
}

void PspHleKernel::wake_sema_waiters(int32_t sema_uid) noexcept {
    SyncObject* sema = nullptr;
    for (auto& s : syncs_) {
        if (s.used && s.uid == sema_uid) {
            sema = &s;
            break;
        }
    }
    if (!sema) {
        return;
    }
    for (auto& th : threads_) {
        if (th.status == ThreadStatus::WaitingSema && th.wait_uid == sema_uid) {
            const int32_t need = static_cast<int32_t>(th.wait_param0);
            if (sema->count >= need) {
                sema->count -= need;
                th.saved_state.set_reg(2u, 0u);
                th.status = ThreadStatus::Ready;
                th.wait_uid = 0;
                if (th.priority < threads_[current_thread_idx_].priority &&
                    threads_[current_thread_idx_].status == ThreadStatus::Running) {
                    threads_[current_thread_idx_].status = ThreadStatus::Ready;
                    yield_requested_ = true;
                }
            }
        }
    }
}

void PspHleKernel::wake_evf_waiters(core::PspMemory& mem, int32_t evf_uid) noexcept {
    SyncObject* evf = nullptr;
    for (auto& s : syncs_) {
        if (s.used && s.uid == evf_uid) {
            evf = &s;
            break;
        }
    }
    if (!evf) {
        return;
    }
    for (auto& th : threads_) {
        if (th.status == ThreadStatus::WaitingEventFlag && th.wait_uid == evf_uid) {
            const uint32_t pattern = th.wait_param0;
            const uint32_t mode = th.wait_param1;
            const bool is_or = (mode & 0x01u) != 0u;
            const bool matched = is_or ? ((evf->bits & pattern) != 0u) : ((evf->bits & pattern) == pattern);
            if (matched) {
                if (th.wait_out_ptr != 0u && mem.is_valid_range(th.wait_out_ptr, 4u)) {
                    mem.write32(th.wait_out_ptr, evf->bits);
                }
                if ((mode & 0x10u) != 0u) {
                    evf->bits = 0u;
                } else if ((mode & 0x20u) != 0u) {
                    evf->bits &= ~pattern;
                }
                th.saved_state.set_reg(2u, 0u);
                th.status = ThreadStatus::Ready;
                th.wait_uid = 0;
                if (th.priority < threads_[current_thread_idx_].priority &&
                    threads_[current_thread_idx_].status == ThreadStatus::Running) {
                    threads_[current_thread_idx_].status = ThreadStatus::Ready;
                    yield_requested_ = true;
                }
            }
        }
    }
}

void PspHleKernel::wake_mbx_waiters(core::PspMemory& mem, int32_t mbx_uid) noexcept {
    SyncObject* mbx = nullptr;
    for (auto& s : syncs_) {
        if (s.used && s.uid == mbx_uid) {
            mbx = &s;
            break;
        }
    }
    if (!mbx) {
        return;
    }
    for (auto& th : threads_) {
        if (th.status == ThreadStatus::WaitingMbx && th.wait_uid == mbx_uid && mbx->mbx_head != 0u) {
            const uint32_t pkt = mbx->mbx_head;
            const uint32_t next = mem.is_valid_range(pkt, 4u) ? mem.read32(pkt) : 0u;
            mbx->mbx_head = next;
            if (mbx->mbx_head == 0u) {
                mbx->mbx_tail = 0u;
            }
            if (mbx->mbx_count > 0u) {
                --mbx->mbx_count;
            }
            if (th.wait_out_ptr != 0u && mem.is_valid_range(th.wait_out_ptr, 4u)) {
                mem.write32(th.wait_out_ptr, pkt);
            }
            th.saved_state.set_reg(2u, 0u);
            th.status = ThreadStatus::Ready;
            th.wait_uid = 0;
        }
    }
}

void PspHleKernel::wake_mutex_waiters(int32_t mutex_uid) noexcept {
    SyncObject* mtx = nullptr;
    for (auto& s : syncs_) {
        if (s.used && s.uid == mutex_uid) {
            mtx = &s;
            break;
        }
    }
    if (!mtx || mtx->count > 0) {
        return;
    }
    for (auto& th : threads_) {
        if (th.status == ThreadStatus::WaitingMutex && th.wait_uid == mutex_uid) {
            const int32_t need = static_cast<int32_t>(th.wait_param0);
            mtx->count = (need > 0) ? need : 1;
            mtx->max_count = th.uid;  // owner thread UID
            th.saved_state.set_reg(2u, 0u);
            th.status = ThreadStatus::Ready;
            th.wait_uid = 0;
            if (th.priority < threads_[current_thread_idx_].priority &&
                threads_[current_thread_idx_].status == ThreadStatus::Running) {
                threads_[current_thread_idx_].status = ThreadStatus::Ready;
                yield_requested_ = true;
            }
            break;
        }
    }
}

void PspHleKernel::wake_thread_end_waiters(int32_t finished_uid) noexcept {
    for (auto& th : threads_) {
        if (th.status == ThreadStatus::WaitingThreadEnd && th.wait_uid == finished_uid) {
            th.saved_state.set_reg(2u, 0u);
            th.status = ThreadStatus::Ready;
            th.wait_uid = 0;
        }
    }
}

bool PspHleKernel::run_frame(core::PspMemory& mem,
                             core::AllegrexCpu& cpu,
                             uint32_t max_cycles_per_frame) noexcept {
    if (exit_requested_) {
        last_frame_cycles_ = 0u;
        return false;
    }

    // Wake VBlank-waiting, delayed, and timed-out sync waiters at the start of each frame tick.
    ++display_.vblank_count;
    for (auto& t : threads_) {
        if (t.status == ThreadStatus::WaitingVblank) {
            t.status = ThreadStatus::Ready;
        } else if (t.status == ThreadStatus::WaitingDelay && display_.vblank_count >= t.wakeup_vblank) {
            t.status = ThreadStatus::Ready;
        } else if ((t.status == ThreadStatus::WaitingSema ||
                    t.status == ThreadStatus::WaitingEventFlag ||
                    t.status == ThreadStatus::WaitingMbx ||
                    t.status == ThreadStatus::WaitingMutex ||
                    t.status == ThreadStatus::WaitingThreadEnd) &&
                   t.wakeup_vblank != 0u && display_.vblank_count >= t.wakeup_vblank) {
            if (t.wait_timeout_ptr != 0u && mem.is_valid_range(t.wait_timeout_ptr, 4u)) {
                mem.write32(t.wait_timeout_ptr, 0u);
            }
            t.saved_state.set_reg(2u, kPspErrWaitTimeout);
            t.status = ThreadStatus::Ready;
            t.wait_uid = 0;
            t.wakeup_vblank = 0u;
        }
    }

    // Always reschedule at the start of each VBlank tick so newly woken higher-priority threads
    // preempt lower-priority running/polling threads (matches PSP ThreadMan priority semantics).
    if (threads_[current_thread_idx_].status == ThreadStatus::Running) {
        save_current_thread(cpu.state());
        threads_[current_thread_idx_].status = ThreadStatus::Ready;
    }

    // Fire registered & enabled PSP_VBLANK_INT (30) sub-interrupt handlers before selecting the Ready thread,
    // using a dedicated top-of-RAM interrupt stack and each handler's captured $gp so worker stacks never overflow!
    active_cpu_ = &cpu;
    for (const auto& h : sub_intrs_) {
        if (h.used && h.enabled && h.intrno == 30 && h.handler_pc != 0u) {
            const core::AllegrexState orig_st = cpu.state();
            cpu.state().set_reg(28u, h.gp);
            cpu.state().set_reg(29u, 0x08000000u + mem.main_ram_size() - 0x400u);
            invoke_guest_callback(cpu.state(), mem, h.handler_pc, static_cast<uint32_t>(h.subno), h.arg);
            cpu.state() = orig_st;
        }
    }
    tick_adhoc_matching(mem, cpu);
    active_cpu_ = nullptr;

    if (!switch_to_next_ready_thread(cpu.state())) {
        last_frame_cycles_ = 0u;
        flush_audio_frame();
        return true;  // All threads sleeping cleanly until next VBlank/exit.
    }

    uint32_t executed = 0u;
    frame_start_cycles_ = cpu.state().cycles;
    vblank_waited_this_frame_ = false;
    yield_requested_ = false;
    active_cpu_ = &cpu;
    constexpr uint32_t kAntiStarveQuantum = 500000u;
    while (executed < max_cycles_per_frame && !exit_requested_) {
        stop_slice_ = false;
        const uint32_t rem = max_cycles_per_frame - executed;
        // Check if another Ready thread is waiting so a tight spin-loop cannot starve lower-priority threads forever.
        bool other_ready = false;
        for (size_t i = 0u; i < kMaxThreads; ++i) {
            if (i != current_thread_idx_ && threads_[i].status == ThreadStatus::Ready) {
                other_ready = true;
                break;
            }
        }
        const uint32_t slice_cap = (other_ready && rem > kAntiStarveQuantum) ? kAntiStarveQuantum : rem;
        const uint32_t ran = cpu.run_slice(slice_cap, &stop_slice_);
        executed += ran;
        total_cycles_ += ran;

        if (cpu.state().halted) {
            cpu_halted_ = true;
            halt_pc_ = cpu.state().pc;
            halt_instr_ = mem.is_valid_range(halt_pc_, 4u) ? mem.read32(halt_pc_) : 0u;
            exit_requested_ = true;
            char msg[128];
            std::snprintf(msg, sizeof(msg), "Guest CPU halted at PC=0x%08X instr=0x%08X", halt_pc_, halt_instr_);
            log_line(msg);
            break;
        }

        if (!yield_requested_ && other_ready && ran >= kAntiStarveQuantum &&
            threads_[current_thread_idx_].status == ThreadStatus::Running) {
            // Yield rest of this VBlank frame so starved Ready threads (e.g. user_main / CRI ADX) can progress.
            threads_[current_thread_idx_].status = ThreadStatus::WaitingDelay;
            threads_[current_thread_idx_].wakeup_vblank = display_.vblank_count + 1u;
            yield_requested_ = true;
        }

        if (yield_requested_) {
            yield_requested_ = false;
            save_current_thread(cpu.state());
            if (!switch_to_next_ready_thread(cpu.state())) {
                // No other Ready threads left for this frame slice!
                break;
            }
        }
    }
    active_cpu_ = nullptr;

    last_frame_cycles_ = executed;
    flush_audio_frame();
    if (threads_[current_thread_idx_].status == ThreadStatus::Running) {
        threads_[current_thread_idx_].saved_state = cpu.state();
    }
    return !exit_requested_;
}

uint32_t PspHleKernel::submit_audio_channel(core::PspMemory& mem,
                                            size_t ch_idx,
                                            int32_t vol_left,
                                            int32_t vol_right,
                                            uint32_t buf_va,
                                            bool blocking) noexcept {
    constexpr uint32_t kPspAudioErrInvalidCh = 0x80260003u;
    constexpr uint32_t kPspAudioErrNotReserved = 0x80260001u;
    if (ch_idx >= kMaxAudioChannels) {
        return kPspAudioErrInvalidCh;
    }
    AudioChannel& ch = audio_channels_[ch_idx];
    if (!ch.reserved) {
        return kPspAudioErrNotReserved;
    }

    if (vol_left >= 0) {
        ch.vol_left = std::min<int32_t>(vol_left, 0xFFFF);
    }
    if (vol_right >= 0) {
        ch.vol_right = std::min<int32_t>(vol_right, 0xFFFF);
    }

    const uint32_t n = ch.sample_count;
    if (n == 0u || buf_va == 0u) {
        return 0u;
    }

    const bool is_mono = (ch.format & 0x10u) != 0u;
    const size_t bytes_needed = static_cast<size_t>(n) * (is_mono ? 2u : 4u);
    const uint8_t* raw = mem.translate(buf_va, bytes_needed);

    auto read_sample = [&](uint32_t idx, int32_t& out_l, int32_t& out_r) noexcept {
        int16_t sl = 0;
        int16_t sr = 0;
        if (raw) {
            if (is_mono) {
                std::memcpy(&sl, raw + idx * 2u, 2u);
                sr = sl;
            } else {
                std::memcpy(&sl, raw + idx * 4u, 2u);
                std::memcpy(&sr, raw + idx * 4u + 2u, 2u);
            }
        } else {
            if (is_mono) {
                sl = static_cast<int16_t>(mem.read16(buf_va + idx * 2u));
                sr = sl;
            } else {
                sl = static_cast<int16_t>(mem.read16(buf_va + idx * 4u));
                sr = static_cast<int16_t>(mem.read16(buf_va + idx * 4u + 2u));
            }
        }
        out_l = (static_cast<int32_t>(sl) * ch.vol_left) >> 15;
        out_r = (static_cast<int32_t>(sr) * ch.vol_right) >> 15;
    };

    const uint32_t src_rate = ch.sample_rate != 0u ? ch.sample_rate : 44100u;
    const uint32_t step = static_cast<uint32_t>(
        (static_cast<uint64_t>(src_rate) << 16) / platform::kAudioSampleRate);
    uint32_t pos = ch.frac_pos;
    const bool use_cubic = (audio_filter_mode_ != AudioFilterMode::Standard);

    // Causal 4-tap lookup across [hist[0..2], buf[0..n-1]] where tap_idx = -3..n-1:
    //   -3 -> hist[0], -2 -> hist[1], -1 -> hist[2], >=0 -> buf[tap_idx].
    auto read_tap = [&](int32_t tap_idx, int32_t& out_l, int32_t& out_r) noexcept {
        if (tap_idx < 0) {
            const int32_t hi = std::clamp<int32_t>(tap_idx + 3, 0, 2);
            out_l = ch.hist_l[hi];
            out_r = ch.hist_r[hi];
        } else {
            read_sample(static_cast<uint32_t>(tap_idx), out_l, out_r);
        }
    };

    while ((pos >> 16) < n && ch.mix_cursor < kMaxAudioMixFrames) {
        const uint32_t idx = pos >> 16;
        const uint32_t frac = pos & 0xFFFFu;
        int32_t interp_l = 0;
        int32_t interp_r = 0;

        if (use_cubic) {
            int32_t y0_l = 0, y0_r = 0;
            int32_t y1_l = 0, y1_r = 0;
            int32_t y2_l = 0, y2_r = 0;
            int32_t y3_l = 0, y3_r = 0;
            const int32_t i = static_cast<int32_t>(idx);
            read_tap(i - 3, y0_l, y0_r);
            read_tap(i - 2, y1_l, y1_r);
            read_tap(i - 1, y2_l, y2_r);
            read_tap(i,     y3_l, y3_r);
            interp_l = catmull_rom_sample(y0_l, y1_l, y2_l, y3_l, frac);
            interp_r = catmull_rom_sample(y0_r, y1_r, y2_r, y3_r, frac);
        } else {
            int32_t a_l = 0, a_r = 0;
            int32_t b_l = 0, b_r = 0;
            read_tap(static_cast<int32_t>(idx) - 1, a_l, a_r);
            read_sample(idx, b_l, b_r);
            interp_l = a_l + (((b_l - a_l) * static_cast<int32_t>(frac)) >> 16);
            interp_r = a_r + (((b_r - a_r) * static_cast<int32_t>(frac)) >> 16);
        }

        const uint32_t out_i = ch.mix_cursor++;
        audio_mix_bus_[out_i * 2u + 0u] += interp_l;
        audio_mix_bus_[out_i * 2u + 1u] += interp_r;
        pos += step;
    }

    // Update 3-sample history window with the last 3 samples of this buffer.
    if (n >= 3u) {
        for (uint32_t k = 0u; k < 3u; ++k) {
            int32_t sl = 0, sr = 0;
            read_sample(n - 3u + k, sl, sr);
            ch.hist_l[k] = static_cast<int16_t>(std::clamp<int32_t>(sl, -32768, 32767));
            ch.hist_r[k] = static_cast<int16_t>(std::clamp<int32_t>(sr, -32768, 32767));
        }
    } else {
        for (uint32_t k = 0u; k < n; ++k) {
            ch.hist_l[0] = ch.hist_l[1];
            ch.hist_l[1] = ch.hist_l[2];
            ch.hist_r[0] = ch.hist_r[1];
            ch.hist_r[1] = ch.hist_r[2];
            int32_t sl = 0, sr = 0;
            read_sample(k, sl, sr);
            ch.hist_l[2] = static_cast<int16_t>(std::clamp<int32_t>(sl, -32768, 32767));
            ch.hist_r[2] = static_cast<int16_t>(std::clamp<int32_t>(sr, -32768, 32767));
        }
    }
    const uint32_t end_fp = n << 16;
    ch.frac_pos = (pos >= end_fp) ? (pos - end_fp) : 0u;

    if (ch.mix_cursor > audio_mix_frames_) {
        audio_mix_frames_ = ch.mix_cursor;
    }

    // Pace blocking audio worker threads cleanly using a sliding 800-frame/VBlank (48 kHz / 60 Hz) window:
    // wake once remaining buffered frames for this channel drop below 900 (leaving >= 100 frames of headroom).
    constexpr uint32_t kAudioFrameSlice = 800u;
    constexpr uint32_t kAudioPaceThreshold = 900u;
    if (blocking && ch.mix_cursor >= kAudioPaceThreshold) {
        const uint64_t sleep_vblanks = static_cast<uint64_t>((ch.mix_cursor - kAudioPaceThreshold) / kAudioFrameSlice) + 1u;
        threads_[current_thread_idx_].status = ThreadStatus::WaitingDelay;
        threads_[current_thread_idx_].wakeup_vblank = display_.vblank_count + sleep_vblanks;
        yield_requested_ = true;
    }
    return n;
}

void PspHleKernel::flush_audio_frame() noexcept {
    if (audio_mix_frames_ == 0u) {
        return;
    }
    constexpr uint32_t kAudioFrameSlice = 800u;
    constexpr uint32_t kAudioPaceThreshold = 900u;
    const uint32_t avail = std::min<uint32_t>(audio_mix_frames_, static_cast<uint32_t>(kMaxAudioMixFrames));
    // Continuous multi-frame streams (>= 900 buffered frames) drain exact 800-frame (16.67 ms) slices;
    // single-frame non-continuous submissions (e.g. 768 samples/VBlank) flush cleanly in full.
    const uint32_t count = (avail >= kAudioPaceThreshold) ? kAudioFrameSlice : avail;

    const bool wide_mode = (audio_filter_mode_ == AudioFilterMode::CubicWide);
    for (uint32_t i = 0u; i < count; ++i) {
        int32_t l = audio_mix_bus_[i * 2u + 0u];
        int32_t r = audio_mix_bus_[i * 2u + 1u];
        if (wide_mode) {
            // M/S stereo widening (1.3125x side gain) + subtle 12 ms cross-channel early reflection (-18 dB).
            const int32_t mid = (l + r) >> 1;
            const int32_t side = (l - r) >> 1;
            const int32_t wide_side = (side * 21) >> 4;
            const int32_t ref_l = audio_wide_delay_[audio_wide_cursor_ * 2u + 0u];
            const int32_t ref_r = audio_wide_delay_[audio_wide_cursor_ * 2u + 1u];
            const int32_t out_l = mid + wide_side + (ref_r >> 3);
            const int32_t out_r = mid - wide_side + (ref_l >> 3);
            audio_wide_delay_[audio_wide_cursor_ * 2u + 0u] = soft_clip_s16(l);
            audio_wide_delay_[audio_wide_cursor_ * 2u + 1u] = soft_clip_s16(r);
            audio_wide_cursor_ = (audio_wide_cursor_ + 1u) % static_cast<uint32_t>(kAudioWideDelayFrames);
            l = out_l;
            r = out_r;
        }
        audio_out_pcm_[i * 2u + 0u] = soft_clip_s16(l);
        audio_out_pcm_[i * 2u + 1u] = soft_clip_s16(r);
    }
    (void)platform::push_audio_frames(audio_out_pcm_.data(), count);
    audio_frames_emitted_ += count;

    const uint32_t remain = avail - count;
    if (remain > 0u) {
        std::memmove(audio_mix_bus_.data(),
                     audio_mix_bus_.data() + static_cast<size_t>(count) * 2u,
                     static_cast<size_t>(remain) * 2u * sizeof(int32_t));
        std::memset(audio_mix_bus_.data() + static_cast<size_t>(remain) * 2u,
                    0,
                    static_cast<size_t>(count) * 2u * sizeof(int32_t));
    } else {
        std::memset(audio_mix_bus_.data(), 0, static_cast<size_t>(avail) * 2u * sizeof(int32_t));
    }
    audio_mix_frames_ = remain;
    for (auto& ch : audio_channels_) {
        ch.mix_cursor = (ch.mix_cursor > count) ? (ch.mix_cursor - count) : 0u;
    }
}

void PspHleKernel::syscall_trampoline(core::AllegrexState& state,
                                      core::PspMemory& mem,
                                      uint32_t code,
                                      void* user_data) {
    auto* self = static_cast<PspHleKernel*>(user_data);
    if (self) {
        self->handle_syscall(state, mem, code);
    }
}

uint32_t PspHleKernel::invoke_guest_callback(core::AllegrexState& st,
                                             core::PspMemory& mem,
                                             uint32_t func_pc,
                                             uint32_t arg0,
                                             uint32_t arg1,
                                             uint32_t arg2,
                                             uint32_t arg3,
                                             uint32_t arg4) noexcept {
    if (!active_cpu_ || in_callback_ || func_pc == 0u || !mem.is_valid_range(func_pc, 4u)) {
        return 0u;
    }
    const core::AllegrexState saved_state = st;
    const bool saved_yield = yield_requested_;
    const bool saved_stop = stop_slice_;
    const uint32_t cb_sp = (saved_state.reg(29u) - 0x40u) & ~15u;

    in_callback_ = true;
    callback_done_ = false;
    st.pc = func_pc;
    st.next_pc = func_pc + 4u;
    st.branch_pending = false;
    st.in_delay_slot = false;
    st.halted = false;
    st.set_reg(4u, arg0);
    st.set_reg(5u, arg1);
    st.set_reg(6u, arg2);
    st.set_reg(7u, arg3);
    st.set_reg(8u, arg4);
    st.set_reg(29u, cb_sp);
    st.set_reg(31u, kCallbackReturnTrampoline);

    constexpr uint32_t kMaxCallbackSteps = 32768u;
    for (uint32_t step = 0u; step < kMaxCallbackSteps && !callback_done_ && !st.halted; ++step) {
        (void)active_cpu_->step();
    }

    const uint32_t ret_v0 = st.reg(2u);
    in_callback_ = false;
    callback_done_ = false;
    st = saved_state;
    yield_requested_ = saved_yield;
    stop_slice_ = saved_stop;
    return ret_v0;
}

void PspHleKernel::tick_adhoc_matching(core::PspMemory& mem, core::AllegrexCpu& cpu) noexcept {
    const uint32_t ram_top = 0x08000000u + mem.main_ram_size();
    const uint32_t cb_stack = ram_top - 0x400u;
    const uint32_t scratch_mac = ram_top - 0xC00u;
    const uint32_t scratch_opt = ram_top - 0xBE0u;

    // 1. Deliver pending sceNetAdhocctl state-change handler callbacks (CONNECTED=1 / DISCONNECTED=2)
    for (auto& h : adhoc_ctl_handlers_) {
        if (h.used && h.pc != 0u && h.pending_event >= 0) {
            const int32_t ev = h.pending_event;
            h.pending_event = -1;
            const core::AllegrexState orig_st = cpu.state();
            cpu.state().set_reg(28u, h.gp);
            cpu.state().set_reg(29u, cb_stack);
            (void)invoke_guest_callback(cpu.state(), mem, h.pc, static_cast<uint32_t>(ev), 0u, h.userdata);
            cpu.state() = orig_st;
        }
    }

    if (!adhoc_hub_) return;

    auto send_matching_pkt = [&](const uint8_t dst_mac[6], uint8_t msg_type, const uint8_t* opt, uint16_t opt_len) noexcept {
        if (!adhoc_matching_.used || adhoc_matching_.port == 0u) return;
        const uint16_t clamped = (opt && opt_len > 0u) ? ((opt_len <= 1024u) ? opt_len : 1024u) : 0u;
        uint8_t buf[8u + 1024u]{};
        buf[0] = 'P';
        buf[1] = '5';
        buf[2] = 'A';
        buf[3] = 'M';
        buf[4] = msg_type;
        buf[5] = static_cast<uint8_t>(adhoc_matching_.mode & 0xFF);
        buf[6] = static_cast<uint8_t>(clamped & 0xFFu);
        buf[7] = static_cast<uint8_t>((clamped >> 8u) & 0xFFu);
        if (clamped > 0u) {
            std::memcpy(buf + 8u, opt, clamped);
        }
        (void)adhoc_hub_->send_adhoc_packet(dst_mac, adhoc_matching_.port, adhoc_matching_.port, buf, 8u + clamped);
    };

    // 2. Broadcast periodic HELLO advertisement when Matching is started in HOST (1) or PTP (3) mode
    if (adhoc_matching_.used && adhoc_matching_.started &&
        (adhoc_matching_.mode == 1 || adhoc_matching_.mode == 3) &&
        adhoc_hub_->current_room_id() != 0u) {
        if (adhoc_matching_.last_hello_vblank == 0u ||
            display_.vblank_count >= adhoc_matching_.last_hello_vblank + 60u) {
            adhoc_matching_.last_hello_vblank = display_.vblank_count;
            static constexpr uint8_t kBcast[6]{0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
            send_matching_pkt(kBcast, 1u /*HELLO*/, adhoc_matching_.hello_opt, adhoc_matching_.hello_opt_len);
        }
    }

    // 3. Deliver any deferred matching events queued from inside callbacks (e.g. ESTABLISHED from SelectTarget)
    auto invoke_matching_cb = [&](uint32_t event_id, const uint8_t mac[6], const uint8_t* opt, uint16_t opt_len) noexcept {
        if (!adhoc_matching_.used || !adhoc_matching_.started || adhoc_matching_.callback_pc == 0u) return;
        for (uint32_t i = 0u; i < 6u; ++i) (void)mem.write8(scratch_mac + i, mac[i]);
        const uint16_t clamped = (opt && opt_len > 0u) ? ((opt_len <= 1024u) ? opt_len : 1024u) : 0u;
        for (uint32_t i = 0u; i < clamped; ++i) (void)mem.write8(scratch_opt + i, opt[i]);
        const core::AllegrexState orig_st = cpu.state();
        cpu.state().set_reg(28u, adhoc_matching_.gp);
        cpu.state().set_reg(29u, cb_stack);
        (void)invoke_guest_callback(cpu.state(),
                                    mem,
                                    adhoc_matching_.callback_pc,
                                    static_cast<uint32_t>(adhoc_matching_.id),
                                    event_id,
                                    scratch_mac,
                                    clamped,
                                    clamped > 0u ? scratch_opt : 0u);
        cpu.state() = orig_st;
    };

    if (adhoc_matching_.used && adhoc_matching_.started && adhoc_matching_.pending_event_count > 0u) {
        const uint32_t n_ev = adhoc_matching_.pending_event_count;
        AdhocMatchingCtx::PendingEvent copy[8]{};
        for (uint32_t i = 0u; i < n_ev && i < 8u; ++i) copy[i] = adhoc_matching_.pending_events[i];
        adhoc_matching_.pending_event_count = 0u;
        for (uint32_t i = 0u; i < n_ev && i < 8u; ++i) {
            invoke_matching_cb(copy[i].event_id, copy[i].mac, nullptr, 0u);
        }
    }

    // 4. Drain incoming hub packets: dispatch "P5AM" matching frames to callback, preserve raw PDP frames in ring!

    auto add_member = [&](const uint8_t mac[6]) noexcept {
        for (uint32_t i = 0u; i < adhoc_matching_.member_count; ++i) {
            if (std::memcmp(adhoc_matching_.members[i], mac, 6u) == 0) return;
        }
        if (adhoc_matching_.member_count < 8u) {
            std::memcpy(adhoc_matching_.members[adhoc_matching_.member_count++], mac, 6u);
        }
    };

    auto remove_member = [&](const uint8_t mac[6]) noexcept {
        for (uint32_t i = 0u; i < adhoc_matching_.member_count; ++i) {
            if (std::memcmp(adhoc_matching_.members[i], mac, 6u) == 0) {
                for (uint32_t j = i + 1u; j < adhoc_matching_.member_count; ++j) {
                    std::memcpy(adhoc_matching_.members[j - 1u], adhoc_matching_.members[j], 6u);
                }
                --adhoc_matching_.member_count;
                return;
            }
        }
    };

    core::AdhocPacket pkt{};
    for (int iter = 0; iter < 16 && adhoc_hub_->pop_adhoc_packet(pkt); ++iter) {
        const bool is_matching =
            adhoc_matching_.used && adhoc_matching_.started &&
            pkt.dport == adhoc_matching_.port && pkt.len >= 8u &&
            pkt.data[0] == 'P' && pkt.data[1] == '5' && pkt.data[2] == 'A' && pkt.data[3] == 'M';
        if (is_matching) {
            const uint8_t mtype = pkt.data[4];
            const uint16_t olen = static_cast<uint16_t>(pkt.data[6]) | (static_cast<uint16_t>(pkt.data[7]) << 8u);
            const uint16_t safe_len = (static_cast<size_t>(8u + olen) <= pkt.len) ? olen : static_cast<uint16_t>(pkt.len - 8u);
            const uint8_t* opt_ptr = (safe_len > 0u) ? (pkt.data + 8u) : nullptr;
            if (mtype == 1u) {          // HELLO -> PSP_ADHOC_MATCHING_EVENT_HELLO (1)
                invoke_matching_cb(1u, pkt.src_mac, opt_ptr, safe_len);
            } else if (mtype == 2u) {   // JOIN -> PSP_ADHOC_MATCHING_EVENT_JOIN (2)
                invoke_matching_cb(2u, pkt.src_mac, opt_ptr, safe_len);
            } else if (mtype == 3u) {   // ACCEPT -> ACCEPT (6) + COMPLETE (7)
                add_member(pkt.src_mac);
                invoke_matching_cb(6u, pkt.src_mac, opt_ptr, safe_len);
                invoke_matching_cb(7u, pkt.src_mac, nullptr, 0u);
            } else if (mtype == 4u) {   // CANCEL/REJECT -> REJECT (4)
                remove_member(pkt.src_mac);
                invoke_matching_cb(4u, pkt.src_mac, opt_ptr, safe_len);
            } else if (mtype == 5u) {   // DATA -> DATA (11) + send DATA_ACK (6)
                invoke_matching_cb(11u, pkt.src_mac, opt_ptr, safe_len);
                send_matching_pkt(pkt.src_mac, 6u, nullptr, 0u);
            } else if (mtype == 6u) {   // DATA_ACK -> DATA_CONFIRM (12)
                invoke_matching_cb(12u, pkt.src_mac, nullptr, 0u);
            } else if (mtype == 7u) {   // LEFT -> LEFT (3)
                remove_member(pkt.src_mac);
                invoke_matching_cb(3u, pkt.src_mac, nullptr, 0u);
            }
            continue;
        }
        // Raw PDP packet -> buffer for sceNetAdhocPdpRecv!
        const uint32_t next_tail = (adhoc_pdp_rx_tail_ + 1u) % 16u;
        if (next_tail == adhoc_pdp_rx_head_) {
            adhoc_pdp_rx_head_ = (adhoc_pdp_rx_head_ + 1u) % 16u;
        }
        adhoc_pdp_rx_[adhoc_pdp_rx_tail_] = pkt;
        adhoc_pdp_rx_tail_ = next_tail;
    }
}

void PspHleKernel::handle_syscall(core::AllegrexState& st, core::PspMemory& mem, uint32_t code) noexcept {
    if (code == kCallbackReturnSyscall) {
        callback_done_ = true;
        return;
    }
    if (code == kThreadReturnSyscall) {
        const int32_t fin_uid = threads_[current_thread_idx_].uid;
        threads_[current_thread_idx_].status = ThreadStatus::Finished;
        wake_thread_end_waiters(fin_uid);
        if (!has_live_threads()) {
            exit_requested_ = true;
            exit_code_ = static_cast<int32_t>(st.reg(4u));
        } else {
            yield_requested_ = true;
        }
        stop_slice_ = exit_requested_ || yield_requested_;
        return;
    }

    if (code < kSyscallBase) {
        return;
    }
    const uint32_t slot = code - kSyscallBase;
    if (slot >= bound_count_) {
        st.set_reg(2u, 0u);
        return;
    }
    BoundImport& imp = bound_imports_[slot];
    const uint32_t call_pc = st.reg(31u);
    const uint32_t call_a0 = st.reg(4u);
    const uint32_t call_a1 = st.reg(5u);
    const uint32_t call_a2 = st.reg(6u);
    const int32_t call_tid = threads_[current_thread_idx_].uid;
    if (!dispatch_nid(st, mem, imp.library, imp.nid, imp.warn_logged)) {
        if (!imp.warn_logged) {
            imp.warn_logged = true;
            ++unresolved_count_;
            char msg[128];
            std::snprintf(msg, sizeof(msg), "HLE stubbed NID: %s!0x%08X", imp.library, imp.nid);
            log_line(msg);
        }
        st.set_reg(2u, 0u);
    }
    auto& te = trace_ring_[trace_head_ % kTraceCap];
    te.lib = imp.library;
    te.nid = imp.nid;
    te.a0 = call_a0;
    te.a1 = call_a1;
    te.a2 = call_a2;
    te.v0 = st.reg(2u);
    te.pc = call_pc;
    te.tid = call_tid;
    ++trace_head_;
    if (trace_count_ < kTraceCap) ++trace_count_;
    stop_slice_ = exit_requested_ || yield_requested_;
}

void PspHleKernel::dump_diagnostics() const noexcept {
    std::printf("  --- HLE THREADS ---\n");
    for (size_t i = 0u; i < threads_.size(); ++i) {
        const auto& t = threads_[i];
        if (t.status == ThreadStatus::Unused) continue;
        std::printf("    T[%02zu] uid=%d name=%-20s st=%d prio=%d pc=0x%08X ra=0x%08X wait_uid=%d wake=%llu\n",
                    i, t.uid, t.name, static_cast<int>(t.status), t.priority,
                    t.saved_state.pc, t.saved_state.reg(31u), t.wait_uid,
                    static_cast<unsigned long long>(t.wakeup_vblank));
    }
    std::printf("  --- LAST %u HLE SYSCALLS ---\n", static_cast<unsigned>(trace_count_));
    const uint32_t start = (trace_head_ > trace_count_) ? (trace_head_ - trace_count_) : 0u;
    for (uint32_t i = start; i < trace_head_; ++i) {
        const auto& te = trace_ring_[i % kTraceCap];
        std::printf("    [%02u] tid=%d %-22s!0x%08X(a0=0x%X, a1=0x%X, a2=0x%X) -> v0=0x%08X @ra=0x%08X\n",
                    static_cast<unsigned>(i - start), te.tid, te.lib ? te.lib : "?",
                    te.nid, te.a0, te.a1, te.a2, te.v0, te.pc);
    }
}

bool PspHleKernel::dispatch_nid(core::AllegrexState& st,
                                core::PspMemory& mem,
                                const char* lib,
                                uint32_t nid,
                                bool& warn_flag) noexcept {
    (void)warn_flag;
    const uint32_t a0 = st.reg(4u);
    const uint32_t a1 = st.reg(5u);
    const uint32_t a2 = st.reg(6u);
    const uint32_t a3 = st.reg(7u);
    const uint32_t t0 = st.reg(8u);
    const uint32_t t1 = st.reg(9u);
    const uint32_t t2 = st.reg(10u);
    (void)t2;

    // ---------------------------------------------------------
    // sceDisplay / sceDisplay_driver
    // ---------------------------------------------------------
    if (std::strcmp(lib, "sceDisplay") == 0 || std::strcmp(lib, "sceDisplay_driver") == 0) {
        switch (nid) {
            case 0x0E20F177u:  // sceDisplaySetMode
                display_.mode = a0;
                display_.width = a1 != 0u ? a1 : 480u;
                display_.height = a2 != 0u ? a2 : 272u;
                st.set_reg(2u, 0u);
                return true;
            case 0x289D82FEu: {  // sceDisplaySetFrameBuf
                if (a0 != 0u) {
                    display_.framebuf_addr = a0;
                }
                display_.buffer_width = a1 != 0u ? a1 : 512u;
                display_.pixel_format = a2 & 3u;
                display_.sync = a3;
                // Pace uncapped sceDisplaySetFrameBuf loops (e.g. Ready At Dawn / God of War, which
                // flip framebuffers with sync=0 without calling sceDisplayWaitVblankStart) to 1 game
                // frame per host VBlank. Games that call sceDisplayWaitVblank* set waited_vblank_since_setbuf
                // to true before flipping, so they never double-wait.
                if (a0 != 0u) {
                    auto& cur = threads_[current_thread_idx_];
                    if (cur.waited_vblank_since_setbuf || vblank_waited_this_frame_) {
                        cur.waited_vblank_since_setbuf = false;
                    } else {
                        vblank_waited_this_frame_ = true;
                        cur.status = ThreadStatus::WaitingVblank;
                        yield_requested_ = true;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xEEDA2E54u:  // sceDisplayGetFrameBuf
                if (mem.is_valid_range(a0, 4u)) mem.write32(a0, display_.framebuf_addr);
                if (mem.is_valid_range(a1, 4u)) mem.write32(a1, display_.buffer_width);
                if (mem.is_valid_range(a2, 4u)) mem.write32(a2, display_.pixel_format);
                st.set_reg(2u, 0u);
                return true;
            case 0x984C27E7u:  // sceDisplayWaitVblankStart
            case 0x46F186C3u:  // sceDisplayWaitVblankStartCB
            case 0x36CDFADEu:  // sceDisplayWaitVblank
            case 0x8EB9EC49u:  // sceDisplayWaitVblankCB
                vblank_waited_this_frame_ = true;
                threads_[current_thread_idx_].waited_vblank_since_setbuf = true;
                threads_[current_thread_idx_].status = ThreadStatus::WaitingVblank;
                yield_requested_ = true;
                st.set_reg(2u, 0u);
                return true;
            case 0x9C6EAAD7u:  // sceDisplayGetVcount
                st.set_reg(2u, static_cast<uint32_t>(display_.vblank_count));
                return true;
            case 0x4D4E10ECu:  // sceDisplayIsVblank
                st.set_reg(2u, 0u);
                return true;
            case 0xDBA6C4C4u:  // sceDisplayGetFramePerSec (returns float in $f0)
                st.set_fpr_f(0u, 59.94006f);
                return true;
        }
    }

    // ---------------------------------------------------------
    // sceCtrl / sceCtrl_driver
    // ---------------------------------------------------------
    if (std::strcmp(lib, "sceCtrl") == 0 || std::strcmp(lib, "sceCtrl_driver") == 0) {
        switch (nid) {
            case 0x6A2774F3u:  // sceCtrlSetSamplingCycle
            case 0x1F4011E6u:  // sceCtrlSetSamplingMode
            case 0xA7144800u:  // sceCtrlSetIdleCancelThreshold
                st.set_reg(2u, 0u);
                return true;
            case 0x687660FAu:  // sceCtrlGetSamplingMode
                if (mem.is_valid_range(a0, 4u)) mem.write32(a0, 1u);
                st.set_reg(2u, 0u);
                return true;
            case 0x02BAAD91u:  // sceCtrlGetSamplingCycle
                if (mem.is_valid_range(a0, 4u)) mem.write32(a0, 0u);
                st.set_reg(2u, 0u);
                return true;
            case 0x1F803938u:  // sceCtrlReadBufferPositive
            case 0x3A622550u:  // sceCtrlPeekBufferPositive
            case 0x60B81F86u:  // sceCtrlReadBufferNegative
            case 0xC152080Au: {  // sceCtrlPeekBufferNegative
                const bool is_blocking_read = (nid == 0x1F803938u || nid == 0x60B81F86u);
                const bool negative = (nid == 0x60B81F86u || nid == 0xC152080Au);
                const uint32_t count = a1 == 0u ? 1u : std::min(a1, 64u);
                const uint32_t buttons = negative ? ~ctrl_.buttons : ctrl_.buttons;
                const uint32_t ts = static_cast<uint32_t>(display_.vblank_count * 16667u);
                for (uint32_t i = 0u; i < count; ++i) {
                    const uint32_t base = a0 + i * 16u;
                    if (!mem.is_valid_range(base, 16u)) {
                        break;
                    }
                    mem.write32(base + 0u, ts);
                    mem.write32(base + 4u, buttons);
                    mem.write8(base + 8u, ctrl_.lx);
                    mem.write8(base + 9u, ctrl_.ly);
                    mem.write8(base + 10u, 0u);
                    mem.write8(base + 11u, 0u);
                    mem.write32(base + 12u, 0u);
                }
                if (is_blocking_read) {
                    auto& cur = threads_[current_thread_idx_];
                    if (cur.last_ctrl_read_vblank == display_.vblank_count) {
                        cur.status = ThreadStatus::WaitingVblank;
                        yield_requested_ = true;
                    }
                    cur.last_ctrl_read_vblank = display_.vblank_count;
                }
                st.set_reg(2u, count);
                return true;
            }
            case 0x0B588501u: {  // sceCtrlReadLatch
                if (mem.is_valid_range(a0, 16u)) {
                    const uint32_t make = ctrl_.buttons & ~ctrl_prev_buttons_;
                    const uint32_t brk = ~ctrl_.buttons & ctrl_prev_buttons_;
                    mem.write32(a0 + 0u, make);
                    mem.write32(a0 + 4u, brk);
                    mem.write32(a0 + 8u, ctrl_.buttons);
                    mem.write32(a0 + 12u, ~ctrl_.buttons);
                    ctrl_prev_buttons_ = ctrl_.buttons;
                }
                st.set_reg(2u, 1u);
                return true;
            }
        }
    }

    // ---------------------------------------------------------
    // LoadExecForUser
    // ---------------------------------------------------------
    if (std::strcmp(lib, "LoadExecForUser") == 0) {
        switch (nid) {
            case 0x05572A5Fu:  // sceKernelExitGame
                exit_requested_ = true;
                exit_code_ = 0;
                st.set_reg(2u, 0u);
                return true;
            case 0x4AC57943u:  // sceKernelRegisterExitCallback
                st.set_reg(2u, 0u);
                return true;
        }
    }

    // ---------------------------------------------------------
    // SysMemUserForUser
    // ---------------------------------------------------------
    if (std::strcmp(lib, "SysMemUserForUser") == 0) {
        switch (nid) {
            case 0x237DBD4Fu: {  // sceKernelAllocPartitionMemory(part, name, type, size, addr)
                const uint32_t ptr = alloc_user_mem(mem, a3, 64u);
                if (ptr == 0u) {
                    st.set_reg(2u, kPspErrNoFreeMem);
                    return true;
                }
                for (auto& blk : mem_blocks_) {
                    if (!blk.used) {
                        blk.used = true;
                        blk.uid = next_uid_++;
                        blk.addr = ptr;
                        blk.size = a3;
                        st.set_reg(2u, static_cast<uint32_t>(blk.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            }
            case 0x9D9A5BA1u: {  // sceKernelGetBlockHeadAddr(uid)
                for (const auto& blk : mem_blocks_) {
                    if (blk.used && blk.uid == static_cast<int32_t>(a0)) {
                        st.set_reg(2u, blk.addr);
                        return true;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xB6D61D02u: {  // sceKernelFreePartitionMemory(uid)
                for (auto& blk : mem_blocks_) {
                    if (blk.used && blk.uid == static_cast<int32_t>(a0)) {
                        const uint32_t blk_end = blk.addr + align_up_u32(blk.size, 64u);
                        blk.used = false;
                        if (blk_end == heap_cursor_) {
                            heap_cursor_ = blk.addr;
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xA291F107u:  // sceKernelMaxFreeMemSize
            case 0xF919F628u:  // sceKernelTotalFreeMemSize
                st.set_reg(2u, heap_limit_ > heap_cursor_ ? (heap_limit_ - heap_cursor_) : 0u);
                return true;
            case 0x3FC9AE6Au:  // sceKernelDevkitVersion
                st.set_reg(2u, 0x06060110u);
                return true;
            case 0xFE707FDFu: {  // sceKernelAllocMemoryBlock(name, type, size, opt)
                const uint32_t ptr = alloc_user_mem(mem, a2, 64u);
                if (ptr == 0u) {
                    st.set_reg(2u, kPspErrNoFreeMem);
                    return true;
                }
                for (auto& blk : mem_blocks_) {
                    if (!blk.used) {
                        blk.used = true;
                        blk.uid = next_uid_++;
                        blk.addr = ptr;
                        blk.size = a2;
                        st.set_reg(2u, static_cast<uint32_t>(blk.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            }
            case 0xDB83A952u: {  // sceKernelGetMemoryBlockAddr(uid, void** out_addr)
                for (const auto& blk : mem_blocks_) {
                    if (blk.used && blk.uid == static_cast<int32_t>(a0)) {
                        if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                            mem.write32(a1, blk.addr);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x50F61D8Au: {  // sceKernelFreeMemoryBlock(uid)
                for (auto& blk : mem_blocks_) {
                    if (blk.used && blk.uid == static_cast<int32_t>(a0)) {
                        const uint32_t blk_end = blk.addr + align_up_u32(blk.size, 64u);
                        blk.used = false;
                        if (blk_end == heap_cursor_) {
                            heap_cursor_ = blk.addr;
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x7591C7DBu:  // sceKernelSetCompiledSdkVersion
            case 0x342061E5u:  // sceKernelSetCompiledSdkVersion370
            case 0x315AD3A0u:  // sceKernelSetCompiledSdkVersion380_390
            case 0xEBD5C3E6u:  // sceKernelSetCompiledSdkVersion395
            case 0x07C586A1u:  // sceKernelSetCompiledSdkVersion401_402
            case 0x91DE343Cu:  // sceKernelSetCompiledSdkVersion500_505
            case 0x7893F79Au:  // sceKernelSetCompiledSdkVersion507
            case 0x35669D4Cu:  // sceKernelSetCompiledSdkVersion600_602
            case 0x1B4217BCu:  // sceKernelSetCompiledSdkVersion603_605
            case 0x358CA1BBu:  // sceKernelSetCompiledSdkVersion606
            case 0xF77D77CBu:  // sceKernelSetCompilerVersion
                st.set_reg(2u, 0u);
                return true;
            case 0x13A5ABEFu: {  // sceKernelPrintf
                char fmt[128]{};
                read_guest_cstr(mem, a0, fmt, sizeof(fmt));
                if (fmt[0] != '\0') {
                    log_line(fmt);
                }
                st.set_reg(2u, 0u);
                return true;
            }
        }
    }

    // ---------------------------------------------------------
    // ThreadManForUser
    // ---------------------------------------------------------
    if (std::strcmp(lib, "ThreadManForUser") == 0) {
        switch (nid) {
            case 0x446D8DE6u: {  // sceKernelCreateThread(name, entry, prio, stackSize, attr, opt)
                for (auto& th : threads_) {
                    if (th.status == ThreadStatus::Unused) {
                        const uint32_t ssize = a3 < 0x1000u ? 0x4000u : align_up_u32(a3, 256u);
                        if (stack_cursor_ < heap_limit_ + ssize) {
                            st.set_reg(2u, kPspErrNoFreeMem);
                            return true;
                        }
                        const uint32_t top = stack_cursor_;
                        stack_cursor_ -= ssize;
                        const uint32_t bottom = stack_cursor_;
                        for (uint32_t off = 0u; off < 256u; off += 4u) {
                            mem.write32(bottom + off, 0u);
                        }
                        th = HleThread{};
                        th.uid = next_uid_++;
                        th.status = ThreadStatus::Sleeping;
                        th.entry_pc = a1;
                        th.stack_top = top - 64u;
                        th.stack_bottom = bottom;
                        th.stack_size = ssize;
                        th.gp = st.reg(28u);
                        th.priority = static_cast<int32_t>(a2);
                        read_guest_cstr(mem, a0, th.name, sizeof(th.name));
                        st.set_reg(2u, static_cast<uint32_t>(th.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            }
            case 0xF475845Du: {  // sceKernelStartThread(thid, arglen, argp)
                for (auto& th : threads_) {
                    if (th.status != ThreadStatus::Unused && th.uid == static_cast<int32_t>(a0)) {
                        uint32_t arg_copy_va = 0u;
                        uint32_t sp = th.stack_top;
                        if (a1 > 0u && a2 != 0u && a1 <= 4096u) {
                            sp = (sp - align_up_u32(a1, 16u)) & ~15u;
                            arg_copy_va = sp;
                            for (uint32_t i = 0u; i < a1; ++i) {
                                if (mem.is_valid_range(a2 + i, 1u) && mem.is_valid_range(arg_copy_va + i, 1u)) {
                                    mem.write8(arg_copy_va + i, mem.read8(a2 + i));
                                }
                            }
                            sp -= 64u;
                        }
                        th.saved_state.reset(th.entry_pc);
                        th.saved_state.set_reg(4u, a1);
                        th.saved_state.set_reg(5u, arg_copy_va != 0u ? arg_copy_va : a2);
                        th.saved_state.set_reg(26u, th.stack_bottom);  // $k0 = thread TLS base
                        th.saved_state.set_reg(28u, th.gp);
                        th.saved_state.set_reg(29u, sp);
                        th.saved_state.set_reg(31u, kThreadReturnTrampoline);
                        th.status = ThreadStatus::Ready;
                        if (th.priority < threads_[current_thread_idx_].priority) {
                            threads_[current_thread_idx_].status = ThreadStatus::Ready;
                            yield_requested_ = true;
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xAA73C935u:  // sceKernelExitThread
            case 0x809CE29Bu: {  // sceKernelExitDeleteThread
                const int32_t fin_uid = threads_[current_thread_idx_].uid;
                threads_[current_thread_idx_].status =
                    (nid == 0x809CE29Bu) ? ThreadStatus::Unused : ThreadStatus::Finished;
                wake_thread_end_waiters(fin_uid);
                if (!has_live_threads()) {
                    exit_requested_ = true;
                    exit_code_ = static_cast<int32_t>(a0);
                } else {
                    yield_requested_ = true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x9FA03CD3u:  // sceKernelDeleteThread
            case 0x616403BAu:  // sceKernelTerminateThread
            case 0x383F7BCCu:  // sceKernelTerminateDeleteThread
                for (auto& th : threads_) {
                    if (th.uid == static_cast<int32_t>(a0)) {
                        th.status = (nid == 0x616403BAu) ? ThreadStatus::Finished : ThreadStatus::Unused;
                        wake_thread_end_waiters(th.uid);
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            case 0xCEADEB47u:  // sceKernelDelayThread(usec)
            case 0x68DA9E36u: {  // sceKernelDelayThreadCB(usec)
                const uint64_t frames = (static_cast<uint64_t>(a0) + 8333u) / 16667u;
                threads_[current_thread_idx_].status = ThreadStatus::WaitingDelay;
                threads_[current_thread_idx_].wakeup_vblank = display_.vblank_count + (frames > 0u ? frames : 1u);
                yield_requested_ = true;
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xC8CD158Cu: {  // sceKernelUSec2SysClockWide(usec) -> u64 (v0=lo, v1=hi)
                st.set_reg(2u, a0);
                st.set_reg(3u, 0u);
                return true;
            }
            case 0xFCCFAD26u:  // sceKernelCancelWakeupThread(thid)
                st.set_reg(2u, 0u);
                return true;
            case 0x110DEC9Au: {  // sceKernelUSec2SysClock(usec, SceKernelSysClock* clock)
                if (a1 != 0u && mem.is_valid_range(a1, 8u)) {
                    mem.write32(a1 + 0u, a0);
                    mem.write32(a1 + 4u, 0u);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xE1619D7Cu: {  // sceKernelSysClock2USecWide(clock_lo, clock_hi, sec_out, usec_out)
                const uint64_t us = static_cast<uint64_t>(a0) | (static_cast<uint64_t>(a1) << 32);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, static_cast<uint32_t>(us / 1000000ULL));
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, static_cast<uint32_t>(us % 1000000ULL));
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x9ACE131Eu:  // sceKernelSleepThread
            case 0x82826F70u:  // sceKernelSleepThreadCB
                threads_[current_thread_idx_].status = ThreadStatus::Sleeping;
                yield_requested_ = true;
                st.set_reg(2u, 0u);
                return true;
            case 0xD59EAD2Fu:  // sceKernelWakeupThread
                for (auto& th : threads_) {
                    if (th.uid == static_cast<int32_t>(a0) && th.status == ThreadStatus::Sleeping) {
                        th.status = ThreadStatus::Ready;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x293B45B8u:  // sceKernelGetThreadId
                st.set_reg(2u, static_cast<uint32_t>(threads_[current_thread_idx_].uid));
                return true;
            case 0x71BC9871u: {  // sceKernelChangeThreadPriority(thid, priority)
                const int32_t target = (a0 == 0u) ? threads_[current_thread_idx_].uid : static_cast<int32_t>(a0);
                for (auto& th : threads_) {
                    if (th.status != ThreadStatus::Unused && th.uid == target) {
                        th.priority = static_cast<int32_t>(a1);
                        break;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xEA748E31u:  // sceKernelChangeCurrentThreadAttr
            case 0x912354A7u:  // sceKernelRotateThreadReadyQueue
                if (nid == 0x912354A7u) {
                    threads_[current_thread_idx_].status = ThreadStatus::Ready;
                    yield_requested_ = true;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x17C1684Eu: {  // sceKernelReferThreadStatus(thid, info_ptr)
                const int32_t target = (a0 == 0u) ? threads_[current_thread_idx_].uid : static_cast<int32_t>(a0);
                for (const auto& th : threads_) {
                    if (th.status != ThreadStatus::Unused && th.uid == target) {
                        if (mem.is_valid_range(a1, 0x6Cu)) {
                            for (uint32_t off = 0u; off < 0x6Cu; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, 0x6Cu);
                            write_guest_cstr(mem, a1 + 0x04u, th.name, 32u);
                            const uint32_t psp_st =
                                (th.status == ThreadStatus::Running)  ? 0x01u :
                                (th.status == ThreadStatus::Ready)    ? 0x02u :
                                (th.status == ThreadStatus::Finished) ? 0x10u :
                                                                        0x04u;
                            uint32_t wait_type = 0u;
                            switch (th.status) {
                                case ThreadStatus::Sleeping:         wait_type = 1u; break;
                                case ThreadStatus::WaitingDelay:     wait_type = 2u; break;
                                case ThreadStatus::WaitingSema:      wait_type = 3u; break;
                                case ThreadStatus::WaitingEventFlag: wait_type = 4u; break;
                                case ThreadStatus::WaitingMbx:       wait_type = 5u; break;
                                case ThreadStatus::WaitingThreadEnd: wait_type = 9u; break;
                                default:                             wait_type = 0u; break;
                            }
                            mem.write32(a1 + 0x28u, psp_st);
                            mem.write32(a1 + 0x2Cu, th.entry_pc);
                            mem.write32(a1 + 0x30u, th.stack_bottom);
                            mem.write32(a1 + 0x34u, th.stack_size);
                            mem.write32(a1 + 0x38u, th.gp);
                            mem.write32(a1 + 0x3Cu, static_cast<uint32_t>(th.priority));
                            mem.write32(a1 + 0x40u, static_cast<uint32_t>(th.priority));
                            mem.write32(a1 + 0x44u, wait_type);
                            mem.write32(a1 + 0x48u, wait_type != 0u ? static_cast<uint32_t>(th.wait_uid) : 0u);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xE81CAF8Fu:  // sceKernelCreateCallback
                st.set_reg(2u, static_cast<uint32_t>(next_uid_++));
                return true;
            case 0xEDBA5844u:  // sceKernelDeleteCallback
            case 0x349D6D6Cu:  // sceKernelCheckCallback
                st.set_reg(2u, 0u);
                return true;
            case 0x278C0DF5u:  // sceKernelWaitThreadEnd(thid, timeout)
            case 0x840E8133u: {  // sceKernelWaitThreadEndCB
                bool target_alive = false;
                for (const auto& th : threads_) {
                    if (th.uid == static_cast<int32_t>(a0) &&
                        th.status != ThreadStatus::Unused && th.status != ThreadStatus::Finished) {
                        target_alive = true;
                        break;
                    }
                }
                if (target_alive) {
                    auto& cur = threads_[current_thread_idx_];
                    cur.status = ThreadStatus::WaitingThreadEnd;
                    cur.wait_uid = static_cast<int32_t>(a0);
                    cur.wait_timeout_ptr = a1;
                    cur.wakeup_vblank = 0u;
                    if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                        const uint32_t usec = mem.read32(a1);
                        const uint64_t frames = (static_cast<uint64_t>(usec) + 16666u) / 16667u;
                        cur.wakeup_vblank = display_.vblank_count + (frames > 0u ? frames : 1u);
                    }
                    yield_requested_ = true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x94AA61EEu:  // sceKernelGetThreadCurrentPriority
                st.set_reg(2u, static_cast<uint32_t>(threads_[current_thread_idx_].priority));
                return true;
            case 0xBA6B92E2u: {  // sceKernelSysClock2USec(SceKernelSysClock* clock, u32* low, u32* high)
                uint64_t ticks = 0u;
                if (a0 != 0u && mem.is_valid_range(a0, 8u)) {
                    ticks = static_cast<uint64_t>(mem.read32(a0)) | (static_cast<uint64_t>(mem.read32(a0 + 4u)) << 32);
                }
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                    mem.write32(a1, static_cast<uint32_t>(ticks / 1000000ULL));
                }
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) {
                    mem.write32(a2, static_cast<uint32_t>(ticks % 1000000ULL));
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x9944F31Fu: {  // sceKernelSuspendThread(thid)
                const int32_t tid = static_cast<int32_t>(a0);
                for (auto& th : threads_) {
                    if (th.uid == tid && th.status != ThreadStatus::Unused && th.status != ThreadStatus::Finished) {
                        th.status = ThreadStatus::Sleeping;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x75156E8Fu: {  // sceKernelResumeThread(thid)
                const int32_t tid = static_cast<int32_t>(a0);
                for (auto& th : threads_) {
                    if (th.uid == tid && th.status == ThreadStatus::Sleeping) {
                        th.status = ThreadStatus::Ready;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x6652B8CAu:  // sceKernelSetAlarm(clock, handler, common)
            case 0xB2C25152u:  // sceKernelSetSysClockAlarm
                st.set_reg(2u, static_cast<uint32_t>(next_uid_++));
                return true;
            case 0x7E65B999u:  // sceKernelCancelAlarm
                st.set_reg(2u, 0u);
                return true;
            case 0xD6DA4BA1u:  // sceKernelCreateSema(name, attr, initVal, maxVal, opt)
                for (auto& s : syncs_) {
                    if (!s.used) {
                        s = SyncObject{};
                        s.used = true;
                        s.uid = next_uid_++;
                        s.attr = a1;
                        s.init_count = static_cast<int32_t>(a2);
                        s.count = static_cast<int32_t>(a2);
                        s.max_count = static_cast<int32_t>(a3);
                        read_guest_cstr(mem, a0, s.name, sizeof(s.name));
                        st.set_reg(2u, static_cast<uint32_t>(s.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            case 0x28B6489Cu:  // sceKernelDeleteSema
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) s.used = false;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x3F53E640u:  // sceKernelSignalSema(semid, signal)
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        s.count = std::min(s.max_count, s.count + static_cast<int32_t>(a1));
                        wake_sema_waiters(s.uid);
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            case 0x4E3A1105u:  // sceKernelWaitSema(semid, signal, timeout)
            case 0x6D212BACu: {  // sceKernelWaitSemaCB
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        const int32_t need = static_cast<int32_t>(a1);
                        if (s.count >= need) {
                            s.count -= need;
                            st.set_reg(2u, 0u);
                            return true;
                        }
                        auto& cur = threads_[current_thread_idx_];
                        cur.status = ThreadStatus::WaitingSema;
                        cur.wait_uid = s.uid;
                        cur.wait_param0 = a1;
                        cur.wait_timeout_ptr = a2;
                        cur.wakeup_vblank = 0u;
                        if (a2 != 0u && mem.is_valid_range(a2, 4u)) {
                            const uint32_t usec = mem.read32(a2);
                            const uint64_t frames = (static_cast<uint64_t>(usec) + 16666u) / 16667u;
                            cur.wakeup_vblank = display_.vblank_count + (frames > 0u ? frames : 1u);
                        }
                        yield_requested_ = true;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x58B1F937u: {  // sceKernelPollSema(semid, signal)
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        const int32_t need = static_cast<int32_t>(a1);
                        if (s.count >= need) {
                            s.count -= need;
                            st.set_reg(2u, 0u);
                        } else {
                            st.set_reg(2u, kPspErrSemaZero);
                        }
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xBC6FEBC5u: {  // sceKernelReferSemaStatus(semid, info_ptr)
                for (const auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        if (mem.is_valid_range(a1, 0x38u)) {
                            for (uint32_t off = 0u; off < 0x38u; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, 0x38u);
                            write_guest_cstr(mem, a1 + 0x04u, s.name, 32u);
                            mem.write32(a1 + 0x24u, s.attr);
                            mem.write32(a1 + 0x28u, static_cast<uint32_t>(s.init_count));
                            mem.write32(a1 + 0x2Cu, static_cast<uint32_t>(s.count));
                            mem.write32(a1 + 0x30u, static_cast<uint32_t>(s.max_count));
                            uint32_t waiters = 0u;
                            for (const auto& th : threads_) {
                                if (th.status == ThreadStatus::WaitingSema && th.wait_uid == s.uid) ++waiters;
                            }
                            mem.write32(a1 + 0x34u, waiters);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x55C20A00u:  // sceKernelCreateEventFlag(name, attr, bits, opt)
                for (auto& s : syncs_) {
                    if (!s.used) {
                        s = SyncObject{};
                        s.used = true;
                        s.uid = next_uid_++;
                        s.attr = a1;
                        s.bits = a2;
                        read_guest_cstr(mem, a0, s.name, sizeof(s.name));
                        st.set_reg(2u, static_cast<uint32_t>(s.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            case 0xEF9E4C70u:  // sceKernelDeleteEventFlag
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) s.used = false;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x1FB15A32u:  // sceKernelSetEventFlag(evfid, bits)
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        s.bits |= a1;
                        wake_evf_waiters(mem, s.uid);
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            case 0x812346E4u:  // sceKernelClearEventFlag(evfid, bits)
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        s.bits &= a1;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            case 0xA66B0120u: {  // sceKernelReferEventFlagStatus(evfid, SceKernelEventFlagInfo* info)
                for (const auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        if (a1 != 0u && mem.is_valid_range(a1, 56u)) {
                            mem.write32(a1 + 0u, 56u);
                            for (size_t i = 0u; i < 32u; ++i) {
                                mem.write8(a1 + 4u + static_cast<uint32_t>(i), static_cast<uint8_t>(s.name[i]));
                            }
                            mem.write32(a1 + 36u, s.attr);
                            mem.write32(a1 + 40u, s.bits);
                            mem.write32(a1 + 44u, s.bits);
                            uint32_t waiters = 0u;
                            for (const auto& th : threads_) {
                                if (th.status == ThreadStatus::WaitingEventFlag && th.wait_uid == s.uid) ++waiters;
                            }
                            mem.write32(a1 + 48u, waiters);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x402FCF22u:  // sceKernelWaitEventFlag(evfid, bits, wait, outBits, timeout)
            case 0x328C546Au:  // sceKernelWaitEventFlagCB
            case 0x30FD48F0u: {  // sceKernelPollEventFlag
                const bool is_poll = (nid == 0x30FD48F0u);
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        const bool is_or = (a2 & 0x01u) != 0u;
                        const bool matched = is_or ? ((s.bits & a1) != 0u) : ((s.bits & a1) == a1);
                        if (matched) {
                            if (a3 != 0u && mem.is_valid_range(a3, 4u)) {
                                mem.write32(a3, s.bits);
                            }
                            if ((a2 & 0x10u) != 0u) s.bits = 0u;
                            else if ((a2 & 0x20u) != 0u) s.bits &= ~a1;
                            st.set_reg(2u, 0u);
                            return true;
                        }
                        if (is_poll) {
                            st.set_reg(2u, kPspErrEvfCond);
                            return true;
                        }
                        auto& cur = threads_[current_thread_idx_];
                        cur.status = ThreadStatus::WaitingEventFlag;
                        cur.wait_uid = s.uid;
                        cur.wait_param0 = a1;
                        cur.wait_param1 = a2;
                        cur.wait_out_ptr = a3;
                        cur.wait_timeout_ptr = t0;
                        cur.wakeup_vblank = 0u;
                        if (t0 != 0u && mem.is_valid_range(t0, 4u)) {
                            const uint32_t usec = mem.read32(t0);
                            const uint64_t frames = (static_cast<uint64_t>(usec) + 16666u) / 16667u;
                            cur.wakeup_vblank = display_.vblank_count + (frames > 0u ? frames : 1u);
                        }
                        yield_requested_ = true;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x8125221Du:  // sceKernelCreateMbx(name, attr, opt)
                for (auto& s : syncs_) {
                    if (!s.used) {
                        s = SyncObject{};
                        s.used = true;
                        s.uid = next_uid_++;
                        s.attr = a1;
                        read_guest_cstr(mem, a0, s.name, sizeof(s.name));
                        st.set_reg(2u, static_cast<uint32_t>(s.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            case 0x86255ADAu:  // sceKernelDeleteMbx
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) s.used = false;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0xE9B3061Eu: {  // sceKernelSendMbx(mbxid, pkt_va)
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                            mem.write32(a1, 0u);
                            if (s.mbx_tail != 0u && mem.is_valid_range(s.mbx_tail, 4u)) {
                                mem.write32(s.mbx_tail, a1);
                            } else {
                                s.mbx_head = a1;
                            }
                            s.mbx_tail = a1;
                            ++s.mbx_count;
                            wake_mbx_waiters(mem, s.uid);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x0D81716Au:  // sceKernelPollMbx(mbxid, ppkt_out)
            case 0x18260574u:  // sceKernelReceiveMbx(mbxid, ppkt_out, timeout)
            case 0xF3986382u: {  // sceKernelReceiveMbxCB
                const bool is_poll = (nid == 0x0D81716Au);
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        if (s.mbx_head != 0u) {
                            const uint32_t pkt = s.mbx_head;
                            const uint32_t next = mem.is_valid_range(pkt, 4u) ? mem.read32(pkt) : 0u;
                            s.mbx_head = next;
                            if (s.mbx_head == 0u) s.mbx_tail = 0u;
                            if (s.mbx_count > 0u) --s.mbx_count;
                            if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                                mem.write32(a1, pkt);
                            }
                            st.set_reg(2u, 0u);
                            return true;
                        }
                        if (is_poll) {
                            st.set_reg(2u, kPspErrMboxNoMsg);
                            return true;
                        }
                        auto& cur = threads_[current_thread_idx_];
                        cur.status = ThreadStatus::WaitingMbx;
                        cur.wait_uid = s.uid;
                        cur.wait_out_ptr = a1;
                        cur.wait_timeout_ptr = a2;
                        cur.wakeup_vblank = 0u;
                        if (a2 != 0u && mem.is_valid_range(a2, 4u)) {
                            const uint32_t usec = mem.read32(a2);
                            const uint64_t frames = (static_cast<uint64_t>(usec) + 16666u) / 16667u;
                            cur.wakeup_vblank = display_.vblank_count + (frames > 0u ? frames : 1u);
                        }
                        yield_requested_ = true;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x19CFF145u: {  // sceKernelCreateLwMutex(workarea, name, attr, initCount, opt)
                if (a0 != 0u && mem.is_valid_range(a0, 32u)) {
                    for (uint32_t off = 0u; off < 32u; off += 4u) mem.write32(a0 + off, 0u);
                    mem.write32(a0 + 0u, a3);  // lockLevel
                    mem.write32(a0 + 4u, a3 != 0u ? static_cast<uint32_t>(threads_[current_thread_idx_].uid) : 0u);
                    mem.write32(a0 + 8u, a2);  // attr
                    mem.write32(a0 + 16u, static_cast<uint32_t>(next_uid_++));
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x60107536u: {  // sceKernelDeleteLwMutex(workarea)
                if (a0 != 0u && mem.is_valid_range(a0, 32u)) {
                    for (uint32_t off = 0u; off < 32u; off += 4u) mem.write32(a0 + off, 0u);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xB7D098C6u: {  // sceKernelCreateMutex(name, attr, initCount, opt)
                for (auto& s : syncs_) {
                    if (!s.used) {
                        s = SyncObject{};
                        s.used = true;
                        s.uid = next_uid_++;
                        s.attr = a1;
                        s.init_count = static_cast<int32_t>(a2);
                        s.count = static_cast<int32_t>(a2);
                        s.max_count = (s.count > 0) ? threads_[current_thread_idx_].uid : 0;
                        read_guest_cstr(mem, a0, s.name, sizeof(s.name));
                        st.set_reg(2u, static_cast<uint32_t>(s.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            }
            case 0xF8170FBEu: {  // sceKernelDeleteMutex(uid)
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        s.used = false;
                        s.count = 0;
                        s.max_count = 0;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xB011B11Fu:  // sceKernelLockMutex(uid, count, timeout)
            case 0x5BF4DD27u:  // sceKernelLockMutexCB(uid, count, timeout)
            case 0x0DDCD2C9u: {  // sceKernelTryLockMutex(uid, count)
                const int32_t req = (static_cast<int32_t>(a1) > 0) ? static_cast<int32_t>(a1) : 1;
                const int32_t cur_uid = threads_[current_thread_idx_].uid;
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        if (s.count == 0) {
                            s.count = req;
                            s.max_count = cur_uid;
                            st.set_reg(2u, 0u);
                            return true;
                        }
                        if (s.max_count == cur_uid) {
                            if ((s.attr & 0x200u) != 0u) {
                                s.count += req;
                                st.set_reg(2u, 0u);
                                return true;
                            }
                            st.set_reg(2u, 0x800201C5u);  // SCE_KERNEL_ERROR_MUTEX_RECURSIVE
                            return true;
                        }
                        if (nid == 0x0DDCD2C9u) {
                            st.set_reg(2u, 0x800201C4u);  // SCE_KERNEL_ERROR_MUTEX_FAILED_TO_OWN
                            return true;
                        }
                        auto& cur = threads_[current_thread_idx_];
                        cur.status = ThreadStatus::WaitingMutex;
                        cur.wait_uid = s.uid;
                        cur.wait_param0 = static_cast<uint32_t>(req);
                        cur.wait_timeout_ptr = a2;
                        cur.wakeup_vblank = 0u;
                        if (a2 != 0u && mem.is_valid_range(a2, 4u)) {
                            const uint32_t usec = mem.read32(a2);
                            const uint64_t frames = (static_cast<uint64_t>(usec) + 16666u) / 16667u;
                            cur.wakeup_vblank = display_.vblank_count + (frames > 0u ? frames : 1u);
                        }
                        yield_requested_ = true;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x6B30100Fu: {  // sceKernelUnlockMutex(uid, count)
                const int32_t rel = (static_cast<int32_t>(a1) > 0) ? static_cast<int32_t>(a1) : 1;
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        s.count = (s.count > rel) ? (s.count - rel) : 0;
                        if (s.count == 0) {
                            s.max_count = 0;
                            wake_mutex_waiters(s.uid);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x87D9223Cu: {  // sceKernelCancelMutex(uid, newCount, numWaitThreads)
                for (auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        s.count = (static_cast<int32_t>(a1) >= 0) ? static_cast<int32_t>(a1) : s.init_count;
                        if (s.count == 0) s.max_count = 0;
                        if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, 0u);
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xA9C2CB9Au: {  // sceKernelReferMutexStatus(uid, info)
                for (const auto& s : syncs_) {
                    if (s.used && s.uid == static_cast<int32_t>(a0)) {
                        if (a1 != 0u && mem.is_valid_range(a1, 0x3Cu)) {
                            for (uint32_t off = 0u; off < 0x3Cu; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, 0x3Cu);
                            write_guest_cstr(mem, a1 + 0x04u, s.name, 32u);
                            mem.write32(a1 + 0x24u, s.attr);
                            mem.write32(a1 + 0x28u, static_cast<uint32_t>(s.init_count));
                            mem.write32(a1 + 0x2Cu, static_cast<uint32_t>(s.count));
                            mem.write32(a1 + 0x30u, static_cast<uint32_t>(s.max_count));
                            mem.write32(a1 + 0x34u, 0u);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x56C039B5u: {  // sceKernelCreateVpl(name, part, attr, size, opt)
                const uint32_t pool_size = align_up_u32(a3, 16u);
                if (pool_size == 0u || pool_size > 0x03800000u) {
                    st.set_reg(2u, 0x800201C6u);
                    return true;
                }
                for (auto& vp : vpls_) {
                    if (!vp.used) {
                        const uint32_t base = alloc_user_mem(mem, pool_size, 64u);
                        if (base == 0u) {
                            st.set_reg(2u, kPspErrNoFreeMem);
                            return true;
                        }
                        vp = VplPool{};
                        vp.used = true;
                        vp.uid = next_uid_++;
                        vp.attr = a2;
                        vp.base_addr = base;
                        vp.total_size = pool_size;
                        vp.free_size = pool_size;
                        read_guest_cstr(mem, a0, vp.name, sizeof(vp.name));
                        st.set_reg(2u, static_cast<uint32_t>(vp.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            }
            case 0x89B3D48Cu: {  // sceKernelDeleteVpl(uid)
                for (auto& vp : vpls_) {
                    if (vp.used && vp.uid == static_cast<int32_t>(a0)) {
                        vp.used = false;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xBED27435u:  // sceKernelAllocateVpl(uid, size, data_ptr, timeout)
            case 0xEC0A693Fu:  // sceKernelAllocateVplCB
            case 0xAF36D708u: {  // sceKernelTryAllocateVpl(uid, size, data_ptr)
                const uint32_t req = align_up_u32(a1 == 0u ? 16u : a1, 16u);
                for (auto& vp : vpls_) {
                    if (vp.used && vp.uid == static_cast<int32_t>(a0)) {
                        // First-fit scan across sorted/unsorted used intervals in [0..vp.total_size].
                        uint32_t cand = 0u;
                        bool placed = false;
                        for (uint32_t tries = 0u; tries < 257u && cand + req <= vp.total_size; ++tries) {
                            bool overlap = false;
                            uint32_t next_cand = cand;
                            for (const auto& b : vp.blocks) {
                                if (!b.used) continue;
                                if (cand < b.offset + b.size && cand + req > b.offset) {
                                    overlap = true;
                                    if (b.offset + b.size > next_cand) next_cand = b.offset + b.size;
                                }
                            }
                            if (!overlap) {
                                placed = true;
                                break;
                            }
                            cand = align_up_u32(next_cand, 16u);
                        }
                        if (placed) {
                            for (auto& b : vp.blocks) {
                                if (!b.used) {
                                    b.used = true;
                                    b.offset = cand;
                                    b.size = req;
                                    vp.free_size = (vp.free_size >= req) ? (vp.free_size - req) : 0u;
                                    if (a2 != 0u && mem.is_valid_range(a2, 4u)) {
                                        mem.write32(a2, vp.base_addr + cand);
                                    }
                                    st.set_reg(2u, 0u);
                                    return true;
                                }
                            }
                        }
                        st.set_reg(2u, kPspErrNoFreeMem);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xB736E9FFu: {  // sceKernelFreeVpl(uid, data)
                for (auto& vp : vpls_) {
                    if (vp.used && vp.uid == static_cast<int32_t>(a0)) {
                        if (a1 >= vp.base_addr) {
                            const uint32_t off = a1 - vp.base_addr;
                            for (auto& b : vp.blocks) {
                                if (b.used && b.offset == off) {
                                    b.used = false;
                                    vp.free_size = std::min(vp.total_size, vp.free_size + b.size);
                                    st.set_reg(2u, 0u);
                                    return true;
                                }
                            }
                        }
                        st.set_reg(2u, 0x800201CBu);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x39810265u: {  // sceKernelReferVplStatus(uid, info)
                for (const auto& vp : vpls_) {
                    if (vp.used && vp.uid == static_cast<int32_t>(a0)) {
                        if (a1 != 0u && mem.is_valid_range(a1, 0x38u)) {
                            for (uint32_t off = 0u; off < 0x38u; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, 0x38u);
                            write_guest_cstr(mem, a1 + 0x04u, vp.name, 32u);
                            mem.write32(a1 + 0x24u, vp.attr);
                            mem.write32(a1 + 0x28u, vp.total_size);
                            mem.write32(a1 + 0x2Cu, vp.free_size);
                            mem.write32(a1 + 0x30u, 0u);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x1D371B8Au:  // sceKernelCancelVpl(uid, numWaitThreads)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, 0u);
                st.set_reg(2u, 0u);
                return true;
            case 0x627E6F3Au: {  // sceKernelReferSystemStatus(SceKernelSystemStatus* status)
                if (a0 != 0u && mem.is_valid_range(a0, 36u)) {
                    for (uint32_t off = 0u; off < 36u; off += 4u) mem.write32(a0 + off, 0u);
                    mem.write32(a0 + 0x00u, 36u);
                    mem.write32(a0 + 0x14u, static_cast<uint32_t>(display_.vblank_count));
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xC07BB470u: {  // sceKernelCreateFpl(name, part, attr, blockSize, numBlocks, opt)
                const uint32_t block_size = a3;
                const uint32_t num_blocks = st.reg(8u);
                const uint32_t opt_va = st.reg(9u);
                if (block_size == 0u || num_blocks == 0u || num_blocks > 512u) {
                    st.set_reg(2u, 0x800201C6u);  // SCE_KERNEL_ERROR_ILLEGAL_SIZE
                    return true;
                }
                uint32_t align = 16u;
                if (opt_va != 0u && mem.is_valid_range(opt_va, 8u)) {
                    const uint32_t opt_sz = mem.read32(opt_va);
                    if (opt_sz >= 8u) {
                        const uint32_t req_align = mem.read32(opt_va + 4u);
                        if (req_align >= 4u && (req_align & (req_align - 1u)) == 0u && req_align <= 4096u) {
                            align = req_align;
                        }
                    }
                }
                const uint32_t stride = (block_size + align - 1u) & ~(align - 1u);
                const uint64_t total_bytes = static_cast<uint64_t>(stride) * num_blocks;
                if (total_bytes == 0u || total_bytes > 0x03000000ULL) {
                    st.set_reg(2u, kPspErrNoFreeMem);
                    return true;
                }
                for (auto& fp : fpls_) {
                    if (!fp.used) {
                        const uint32_t base = alloc_user_mem(mem, static_cast<uint32_t>(total_bytes), align);
                        if (base == 0u) {
                            st.set_reg(2u, kPspErrNoFreeMem);
                            return true;
                        }
                        fp = FplPool{};
                        fp.used = true;
                        fp.uid = next_uid_++;
                        fp.attr = a2;
                        fp.base_addr = base;
                        fp.block_size = block_size;
                        fp.aligned_stride = stride;
                        fp.num_blocks = num_blocks;
                        fp.free_blocks = num_blocks;
                        read_guest_cstr(mem, a0, fp.name, sizeof(fp.name));
                        st.set_reg(2u, static_cast<uint32_t>(fp.uid));
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrNoFreeMem);
                return true;
            }
            case 0xED1410E0u: {  // sceKernelDeleteFpl(uid)
                for (auto& fp : fpls_) {
                    if (fp.used && fp.uid == static_cast<int32_t>(a0)) {
                        fp.used = false;
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xD979E9BFu:  // sceKernelAllocateFpl(uid, data_out, timeout)
            case 0xE7282CB6u:  // sceKernelAllocateFplCB
            case 0x623AE665u: {  // sceKernelTryAllocateFpl(uid, data_out)
                for (auto& fp : fpls_) {
                    if (fp.used && fp.uid == static_cast<int32_t>(a0)) {
                        for (uint32_t b = 0u; b < fp.num_blocks; ++b) {
                            const uint64_t bit = 1ULL << (b & 63u);
                            if ((fp.alloc_bits[b >> 6] & bit) == 0u) {
                                fp.alloc_bits[b >> 6] |= bit;
                                if (fp.free_blocks > 0u) --fp.free_blocks;
                                const uint32_t ptr = fp.base_addr + b * fp.aligned_stride;
                                if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                                    mem.write32(a1, ptr);
                                }
                                st.set_reg(2u, 0u);
                                return true;
                            }
                        }
                        st.set_reg(2u, kPspErrNoFreeMem);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xF6414A71u: {  // sceKernelFreeFpl(uid, data)
                for (auto& fp : fpls_) {
                    if (fp.used && fp.uid == static_cast<int32_t>(a0)) {
                        if (a1 >= fp.base_addr && fp.aligned_stride > 0u) {
                            const uint32_t off = a1 - fp.base_addr;
                            const uint32_t b = off / fp.aligned_stride;
                            if (b < fp.num_blocks && (off % fp.aligned_stride) == 0u) {
                                const uint64_t bit = 1ULL << (b & 63u);
                                if ((fp.alloc_bits[b >> 6] & bit) != 0u) {
                                    fp.alloc_bits[b >> 6] &= ~bit;
                                    ++fp.free_blocks;
                                }
                                st.set_reg(2u, 0u);
                                return true;
                            }
                        }
                        st.set_reg(2u, 0x800201CBu);  // SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0xD8199E4Cu: {  // sceKernelReferFplStatus(uid, info_ptr)
                for (const auto& fp : fpls_) {
                    if (fp.used && fp.uid == static_cast<int32_t>(a0)) {
                        if (a1 != 0u && mem.is_valid_range(a1, 0x38u)) {
                            for (uint32_t off = 0u; off < 0x38u; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, 0x38u);
                            write_guest_cstr(mem, a1 + 0x04u, fp.name, 32u);
                            mem.write32(a1 + 0x24u, fp.attr);
                            mem.write32(a1 + 0x28u, fp.block_size);
                            mem.write32(a1 + 0x2Cu, fp.num_blocks);
                            mem.write32(a1 + 0x30u, fp.free_blocks);
                            mem.write32(a1 + 0x34u, 0u);
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x3AD58B8Cu:  // sceKernelSuspendDispatchThread
                st.set_reg(2u, 1u);
                return true;
            case 0x27E22EC2u:  // sceKernelResumeDispatchThread
                st.set_reg(2u, 0u);
                return true;
            case 0x369ED59Du: {  // sceKernelGetSystemTimeLow
                const uint64_t intra = (st.cycles >= frame_start_cycles_)
                    ? std::min<uint64_t>(16600ULL, (st.cycles - frame_start_cycles_) / 222ULL)
                    : 0ULL;
                st.set_reg(2u, static_cast<uint32_t>(display_.vblank_count * 16667ULL + intra));
                return true;
            }
            case 0x82BC5777u: {  // sceKernelGetSystemTimeWide
                const uint64_t intra = (st.cycles >= frame_start_cycles_)
                    ? std::min<uint64_t>(16600ULL, (st.cycles - frame_start_cycles_) / 222ULL)
                    : 0ULL;
                const uint64_t us = display_.vblank_count * 16667ULL + intra;
                st.set_reg(2u, static_cast<uint32_t>(us & 0xFFFFFFFFULL));
                st.set_reg(3u, static_cast<uint32_t>(us >> 32));
                return true;
            }
            case 0xDB738F35u: {  // sceKernelGetSystemTime
                const uint64_t intra = (st.cycles >= frame_start_cycles_)
                    ? std::min<uint64_t>(16600ULL, (st.cycles - frame_start_cycles_) / 222ULL)
                    : 0ULL;
                const uint64_t us = display_.vblank_count * 16667ULL + intra;
                if (mem.is_valid_range(a0, 8u)) {
                    mem.write32(a0 + 0u, static_cast<uint32_t>(us & 0xFFFFFFFFULL));
                    mem.write32(a0 + 4u, static_cast<uint32_t>(us >> 32));
                }
                st.set_reg(2u, 0u);
                return true;
            }
        }
    }

    // ---------------------------------------------------------
    // Kernel_Library & sceDmac
    // ---------------------------------------------------------
    if (std::strcmp(lib, "Kernel_Library") == 0) {
        switch (nid) {
            case 0x092968F4u:  // sceKernelCpuSuspendIntr
                st.set_reg(2u, 1u);
                return true;
            case 0x5F10D406u:  // sceKernelCpuResumeIntr
            case 0x3B84732Du:  // sceKernelCpuResumeIntrWithSync
                st.set_reg(2u, 0u);
                return true;
            case 0x47A0B729u:  // sceKernelIsCpuIntrSuspended
            case 0xB55249D2u:  // sceKernelIsCpuIntrEnable
                st.set_reg(2u, 1u);
                return true;
            case 0x293B45B8u:  // sceKernelGetThreadId
                st.set_reg(2u, static_cast<uint32_t>(threads_[current_thread_idx_].uid));
                return true;
            case 0xBEA46419u:  // sceKernelLockLwMutex(workarea, count, timeout)
            case 0x1FC64E09u:  // sceKernelLockLwMutexCB
            case 0xDC692EE3u:  // sceKernelTryLockLwMutex
            case 0x37431849u: {  // sceKernelTryLockLwMutex_600
                const uint32_t tid = static_cast<uint32_t>(threads_[current_thread_idx_].uid);
                if (a0 != 0u && mem.is_valid_range(a0, 16u)) {
                    const uint32_t lvl = mem.read32(a0 + 0u);
                    const uint32_t owner = mem.read32(a0 + 4u);
                    const uint32_t attr = mem.read32(a0 + 8u);
                    const bool recursive = (attr & 0x200u) != 0u;
                    if (lvl == 0u || (owner == tid && recursive)) {
                        mem.write32(a0 + 0u, lvl + (a1 != 0u ? a1 : 1u));
                        mem.write32(a0 + 4u, tid);
                        st.set_reg(2u, 0u);
                    } else if (nid == 0xDC692EE3u || nid == 0x37431849u) {
                        st.set_reg(2u, kPspErrLwMutexLockFail);
                    } else {
                        // Yield briefly to owner thread; acquire if single-threaded fallback.
                        mem.write32(a0 + 0u, lvl + (a1 != 0u ? a1 : 1u));
                        mem.write32(a0 + 4u, tid);
                        st.set_reg(2u, 0u);
                    }
                    return true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x15B6446Bu: {  // sceKernelUnlockLwMutex(workarea, count)
                if (a0 != 0u && mem.is_valid_range(a0, 16u)) {
                    const uint32_t lvl = mem.read32(a0 + 0u);
                    const uint32_t dec = a1 != 0u ? a1 : 1u;
                    const uint32_t next = (lvl > dec) ? (lvl - dec) : 0u;
                    mem.write32(a0 + 0u, next);
                    if (next == 0u) mem.write32(a0 + 4u, 0u);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xA089ECA4u: {  // sceKernelMemset(dst, c, len)
                const uint8_t val = static_cast<uint8_t>(a1 & 0xFFu);
                if (uint8_t* p = mem.translate(a0, a2)) {
                    std::memset(p, val, a2);
                } else {
                    for (uint32_t i = 0u; i < a2; ++i) {
                        if (mem.is_valid_range(a0 + i, 1u)) mem.write8(a0 + i, val);
                    }
                }
                st.set_reg(2u, a0);
                return true;
            }
            case 0x1839852Au: {  // sceKernelMemcpy(dst, src, len)
                if (uint8_t* dp = mem.translate(a0, a2)) {
                    if (const uint8_t* sp = mem.translate(a1, a2)) {
                        std::memmove(dp, sp, a2);
                        st.set_reg(2u, a0);
                        return true;
                    }
                }
                for (uint32_t i = 0u; i < a2; ++i) {
                    if (mem.is_valid_range(a1 + i, 1u) && mem.is_valid_range(a0 + i, 1u)) {
                        mem.write8(a0 + i, mem.read8(a1 + i));
                    }
                }
                st.set_reg(2u, a0);
                return true;
            }
        }
    }

    if (std::strcmp(lib, "sceDmac") == 0) {
        if (nid == 0x617F3FE6u || nid == 0xD97F94D8u) {  // sceDmacMemcpy / sceDmacTryMemcpy
            if (uint8_t* dp = mem.translate(a0, a2)) {
                if (const uint8_t* sp = mem.translate(a1, a2)) {
                    std::memmove(dp, sp, a2);
                    st.set_reg(2u, 0u);
                    return true;
                }
            }
            for (uint32_t i = 0u; i < a2; ++i) {
                if (mem.is_valid_range(a1 + i, 1u) && mem.is_valid_range(a0 + i, 1u)) {
                    mem.write8(a0 + i, mem.read8(a1 + i));
                }
            }
            st.set_reg(2u, 0u);
            return true;
        }
    }

    if (std::strcmp(lib, "sceSuspendForUser") == 0) {
        switch (nid) {
            case 0x090CCB3Fu:  // sceKernelPowerTick
            case 0xEADB1BD7u:  // sceKernelPowerLock
            case 0x3AEE7261u:  // sceKernelPowerUnlock
            case 0xA569E425u:  // sceKernelVolatileMemUnlock
                st.set_reg(2u, 0u);
                return true;
            case 0x3E0271D3u:  // sceKernelVolatileMemLock(unk, ptr_out, size_out)
            case 0xA14F40B2u:  // sceKernelVolatileMemTryLock
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, 0x08400000u);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, 0x00400000u);
                st.set_reg(2u, 0u);
                return true;
        }
    }

    // ---------------------------------------------------------
    // IoFileMgrForUser (Sync + Async Disc I/O, Stat, Devctl)
    // ---------------------------------------------------------
    if (std::strcmp(lib, "IoFileMgrForUser") == 0) {
        auto write_guest_bytes = [&](uint32_t dst_va, const uint8_t* src, uint32_t len) noexcept {
            if (uint8_t* dst = mem.translate(dst_va, len)) {
                std::memcpy(dst, src, len);
            } else {
                for (uint32_t i = 0u; i < len; ++i) {
                    if (mem.is_valid_range(dst_va + i, 1u)) {
                        mem.write8(dst_va + i, src[i]);
                    }
                }
            }
        };

        auto read_iso_bytes = [&](OpenFile& f, uint32_t dst_va, uint32_t size) noexcept -> uint32_t {
            if (!f.is_iso || !disc_iso_) {
                return 0u;
            }
            if (f.is_block_device) {
                // PSP umd0: raw block device operates in 2048-byte sectors (both count and cursor).
                const uint32_t remain_sec = f.iso_loc.size > f.cursor ? (f.iso_loc.size - f.cursor) : 0u;
                const uint32_t to_read_sec = std::min(remain_sec, size);
                uint8_t sec[core::IsoImage::kSectorSize]{};
                uint32_t done_sec = 0u;
                while (done_sec < to_read_sec) {
                    if (!disc_iso_->read_sector(f.iso_loc.extent_lba + f.cursor + done_sec, sec)) {
                        break;
                    }
                    write_guest_bytes(dst_va + done_sec * core::IsoImage::kSectorSize, sec, core::IsoImage::kSectorSize);
                    ++done_sec;
                }
                f.cursor += done_sec;
                return done_sec;
            }
            if (f.is_pgd && f.pgd.valid) {
                const uint32_t remain = f.pgd.data_size > f.cursor ? (f.pgd.data_size - f.cursor) : 0u;
                const uint32_t to_read = std::min(remain, size);
                constexpr uint32_t kPgdChunk = 0x800u;
                uint8_t ct_buf[kPgdChunk]{};
                uint8_t pt_buf[kPgdChunk]{};
                uint32_t done = 0u;
                while (done < to_read) {
                    const uint32_t cur = f.cursor + done;
                    const uint32_t aligned_start = cur & ~15u;
                    const uint32_t lead = cur - aligned_start;
                    const uint32_t want = std::min(to_read - done, kPgdChunk - lead);
                    const uint32_t aligned_len = (lead + want + 15u) & ~15u;
                    const uint32_t raw_off = f.pgd_base_offset + f.pgd.data_offset + aligned_start;
                    const uint32_t raw_avail = (raw_off < f.iso_loc.size) ? (f.iso_loc.size - raw_off) : 0u;
                    const uint32_t raw_read = std::min(aligned_len, raw_avail);
                    if (raw_read == 0u) {
                        break;
                    }
                    if (raw_read < aligned_len) {
                        std::memset(ct_buf + raw_read, 0, aligned_len - raw_read);
                    }
                    if (!read_raw_iso_slice(f.iso_loc, raw_off, ct_buf, raw_read)) {
                        break;
                    }
                    kirk_.pgd_crypt_aligned(f.pgd, aligned_start, ct_buf, pt_buf, aligned_len);
                    write_guest_bytes(dst_va + done, pt_buf + lead, want);
                    done += want;
                }
                f.cursor += done;
                return done;
            }

            const uint32_t remain = f.iso_loc.size > f.cursor ? (f.iso_loc.size - f.cursor) : 0u;
            const uint32_t to_read = std::min(remain, size);
            uint8_t sec[core::IsoImage::kSectorSize]{};
            uint32_t done = 0u;
            while (done < to_read) {
                const uint32_t pos = f.cursor + done;
                const uint32_t lba = f.iso_loc.extent_lba + (pos / core::IsoImage::kSectorSize);
                const uint32_t sec_off = pos % core::IsoImage::kSectorSize;
                if (!disc_iso_->read_sector(lba, sec)) {
                    break;
                }
                const uint32_t chunk = std::min(to_read - done, core::IsoImage::kSectorSize - sec_off);
                write_guest_bytes(dst_va + done, sec + sec_off, chunk);
                done += chunk;
            }
            f.cursor += done;
            return done;
        };

        auto read_host_bytes = [&](OpenFile& f, uint32_t dst_va, uint32_t len) noexcept -> uint32_t {
            if (!f.is_host_file || f.host_fs.handle < 0 || len == 0u || f.cursor >= f.host_fs.size) {
                return 0u;
            }
            const uint32_t avail = static_cast<uint32_t>(
                std::min<uint64_t>(f.host_fs.size - f.cursor, 0xFFFFFFFFULL));
            const uint32_t to_read = std::min(len, avail);
            uint8_t buf[2048]{};
            uint32_t done = 0u;
            while (done < to_read) {
                const uint32_t chunk = std::min<uint32_t>(to_read - done, sizeof(buf));
                if (!platform::read_file_stream_at(&f.host_fs, static_cast<uint64_t>(f.cursor) + done, buf, chunk)) {
                    break;
                }
                write_guest_bytes(dst_va + done, buf, chunk);
                done += chunk;
            }
            f.cursor += done;
            return done;
        };

        auto write_host_bytes = [&](OpenFile& f, uint32_t src_va, uint32_t len) noexcept -> uint32_t {
            if (!f.is_host_file || f.host_fs.handle < 0 || len == 0u) {
                return 0u;
            }
            if ((f.host_open_flags & platform::kFileOpenAppend) != 0u) {
                f.cursor = static_cast<uint32_t>(std::min<uint64_t>(f.host_fs.size, 0xFFFFFFFFULL));
            }
            uint8_t buf[2048]{};
            uint32_t done = 0u;
            while (done < len) {
                const uint32_t chunk = std::min<uint32_t>(len - done, sizeof(buf));
                for (uint32_t i = 0u; i < chunk; ++i) {
                    buf[i] = mem.is_valid_range(src_va + done + i, 1u) ? mem.read8(src_va + done + i) : 0u;
                }
                const size_t w = platform::write_file_stream_at(
                    f.host_fs, static_cast<uint64_t>(f.cursor) + done, buf, chunk);
                done += static_cast<uint32_t>(w);
                if (w < chunk) {
                    break;
                }
            }
            f.cursor += done;
            return done;
        };

        auto resolve_guest_io_path = [&](const char* raw, char* out, size_t cap) noexcept {
            if (!raw || !out || cap == 0u) return;
            const bool has_device = (std::strchr(raw, ':') != nullptr);
            if (has_device || io_cwd_[0] == '\0') {
                std::snprintf(out, cap, "%s", raw);
            } else {
                const char* tail = raw;
                while (tail[0] == '/' || tail[0] == '\\') ++tail;
                const size_t cwd_len = std::strlen(io_cwd_);
                const bool need_slash = (cwd_len > 0u && io_cwd_[cwd_len - 1u] != '/' && io_cwd_[cwd_len - 1u] != ':');
                std::snprintf(out, cap, "%s%s%s", io_cwd_, need_slash ? "/" : "", tail);
            }
            for (size_t i = 0u; out[i] != '\0'; ++i) {
                if (out[i] == '\\') out[i] = '/';
            }
        };
        auto starts_with_ci_local = [](const char* s, const char* pref) noexcept -> bool {
            for (size_t i = 0u; pref[i] != '\0'; ++i) {
                char a = s[i];
                char b = pref[i];
                if (a == '\0') return false;
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
                if (a != b) return false;
            }
            return true;
        };

        switch (nid) {
            case 0x55F4717Du: {  // sceIoChdir(path)
                char raw[256]{};
                read_guest_cstr(mem, a0, raw, sizeof(raw));
                if (raw[0] != '\0') {
                    char resolved[256]{};
                    resolve_guest_io_path(raw, resolved, sizeof(resolved));
                    std::snprintf(io_cwd_, sizeof(io_cwd_), "%s", resolved);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x109F50BCu:  // sceIoOpen(file, flags, mode)
            case 0x89AA9906u: {  // sceIoOpenAsync(file, flags, mode)
                const bool is_async = (nid == 0x89AA9906u);
                const bool is_encrypt = (a1 & 0x40000000u) != 0u;
                char raw_path[256]{};
                char path[256]{};
                read_guest_cstr(mem, a0, raw_path, sizeof(raw_path));
                resolve_guest_io_path(raw_path, path, sizeof(path));
                char host_path[256]{};
                if (resolve_ms0_host_path(path, host_path, sizeof(host_path))) {
                    uint32_t pal_flags = 0u;
                    if ((a1 & 0x0001u) != 0u) pal_flags |= platform::kFileOpenRead;
                    if ((a1 & 0x0002u) != 0u) pal_flags |= platform::kFileOpenWrite;
                    if (pal_flags == 0u) pal_flags = platform::kFileOpenRead;
                    if ((a1 & 0x0100u) != 0u) pal_flags |= platform::kFileOpenAppend;
                    if ((a1 & 0x0200u) != 0u) pal_flags |= platform::kFileOpenCreate;
                    if ((a1 & 0x0400u) != 0u) pal_flags |= platform::kFileOpenTrunc;
                    platform::FileStream fs = platform::open_rw_file_stream(host_path, pal_flags);
                    if (fs.handle >= 0) {
                        for (size_t fd = 3u; fd < kMaxOpenFiles; ++fd) {
                            if (!files_[fd].used) {
                                files_[fd] = OpenFile{};
                                files_[fd].used = true;
                                files_[fd].is_host_file = true;
                                files_[fd].host_fs = fs;
                                files_[fd].host_open_flags = pal_flags;
                                files_[fd].cursor = ((pal_flags & platform::kFileOpenAppend) != 0u)
                                                        ? static_cast<uint32_t>(std::min<uint64_t>(fs.size, 0xFFFFFFFFULL))
                                                        : 0u;
                                std::snprintf(files_[fd].host_path, sizeof(files_[fd].host_path), "%s", host_path);
                                files_[fd].async_pending = is_async;
                                files_[fd].async_result = static_cast<int64_t>(fd);
                                st.set_reg(2u, static_cast<uint32_t>(fd));
                                return true;
                            }
                        }
                        platform::close_file_stream(fs);
                    }
                    st.set_reg(2u, kPspErrFileNotFound);
                    return true;
                }
                if (disc_iso_ && disc_iso_->is_open() &&
                    (starts_with_ci_local(path, "disc0:") || starts_with_ci_local(path, "umd0:") ||
                     starts_with_ci_local(path, "umd:") || starts_with_ci_local(path, "PSP_GAME") || path[0] == '/')) {
                    const char* rel = strip_disc_prefix(path);
                    core::IsoFileLocation loc{};
                    bool block_dev = false;
                    if (rel[0] == '\0' && (starts_with_ci_local(path, "umd0:") || starts_with_ci_local(path, "umd:"))) {
                        loc.found = true;
                        loc.is_dir = false;
                        loc.extent_lba = 0u;
                        loc.size = disc_iso_->volume_sector_count();
                        block_dev = true;
                    } else {
                        loc = disc_iso_->find_file(rel);
                    }
                    if (loc.found && !loc.is_dir) {
                        for (size_t fd = 3u; fd < kMaxOpenFiles; ++fd) {
                            if (!files_[fd].used) {
                                files_[fd] = OpenFile{};
                                files_[fd].used = true;
                                files_[fd].is_iso = true;
                                files_[fd].is_block_device = block_dev;
                                files_[fd].iso_loc = loc;
                                files_[fd].cursor = 0u;
                                if (is_encrypt && !block_dev) {
                                    (void)init_pgd_on_file(
                                        files_[fd],
                                        npdrm_has_licensee_key_ ? npdrm_licensee_key_ : nullptr,
                                        0u);
                                }
                                files_[fd].async_pending = is_async;
                                files_[fd].async_result = static_cast<int64_t>(fd);
                                st.set_reg(2u, static_cast<uint32_t>(fd));
                                return true;
                            }
                        }
                    }
                }
                st.set_reg(2u, kPspErrFileNotFound);
                return true;
            }
            case 0x810C4BC3u:  // sceIoClose
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    if (files_[a0].is_host_file) {
                        platform::close_file_stream(files_[a0].host_fs);
                    }
                    files_[a0] = OpenFile{};
                }
                st.set_reg(2u, 0u);
                return true;
            case 0xFF5940B6u:  // sceIoCloseAsync
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    files_[a0].async_pending = true;
                    files_[a0].async_close_on_wait = true;
                    files_[a0].async_result = 0;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x6A638D83u: {  // sceIoRead(fd, data, size)
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    const uint32_t done = files_[a0].is_host_file
                                              ? read_host_bytes(files_[a0], a1, a2)
                                              : read_iso_bytes(files_[a0], a1, a2);
                    st.set_reg(2u, done);
                    return true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xA0B5A7C2u: {  // sceIoReadAsync(fd, data, size)
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    const uint32_t done = files_[a0].is_host_file
                                              ? read_host_bytes(files_[a0], a1, a2)
                                              : read_iso_bytes(files_[a0], a1, a2);
                    files_[a0].async_pending = true;
                    files_[a0].async_result = static_cast<int64_t>(done);
                    st.set_reg(2u, 0u);
                    return true;
                }
                st.set_reg(2u, kPspErrInvalidUid);
                return true;
            }
            case 0x42EC03ACu:    // sceIoWrite(fd, data, size)
            case 0x0FACAB19u: {  // sceIoWriteAsync(fd, data, size)
                const bool is_async = (nid == 0x0FACAB19u);
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used && files_[a0].is_host_file) {
                    const uint32_t done = write_host_bytes(files_[a0], a1, a2);
                    if (is_async) {
                        files_[a0].async_pending = true;
                        files_[a0].async_result = static_cast<int64_t>(done);
                        st.set_reg(2u, 0u);
                    } else {
                        st.set_reg(2u, done);
                    }
                    return true;
                }
                if ((a0 == 1u || a0 == 2u) && a2 > 0u) {
                    char msg[128]{};
                    const size_t n = std::min<size_t>(a2, sizeof(msg) - 1u);
                    for (size_t i = 0u; i < n; ++i) {
                        const uint8_t ch = mem.is_valid_range(a1 + static_cast<uint32_t>(i), 1u)
                                               ? mem.read8(a1 + static_cast<uint32_t>(i))
                                               : 0u;
                        msg[i] = (ch == '\r' || ch == '\n') ? ' ' : static_cast<char>(ch);
                    }
                    log_line(msg);
                }
                st.set_reg(2u, is_async ? 0u : a2);
                return true;
            }
            case 0x68963324u:  // sceIoLseek32(fd, offset, whence)
            case 0x1B385D8Fu: {  // sceIoLseek32Async
                const bool is_async = (nid == 0x1B385D8Fu);
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    auto& f = files_[a0];
                    const uint32_t logical_size = f.is_host_file
                                                      ? static_cast<uint32_t>(std::min<uint64_t>(f.host_fs.size, 0xFFFFFFFFULL))
                                                      : ((f.is_pgd && f.pgd.valid) ? f.pgd.data_size : f.iso_loc.size);
                    const int32_t off = static_cast<int32_t>(a1);
                    int64_t next = f.cursor;
                    if (a2 == 0u) next = off;
                    else if (a2 == 1u) next = static_cast<int64_t>(f.cursor) + off;
                    else if (a2 == 2u) next = static_cast<int64_t>(logical_size) + off;
                    f.cursor = next < 0 ? 0u : static_cast<uint32_t>(next);
                    if (is_async) {
                        f.async_pending = true;
                        f.async_result = static_cast<int64_t>(f.cursor);
                        st.set_reg(2u, 0u);
                    } else {
                        st.set_reg(2u, f.cursor);
                    }
                    return true;
                }
                st.set_reg(2u, is_async ? kPspErrInvalidUid : 0u);
                return true;
            }
            case 0x27EB27B8u:  // sceIoLseek (64-bit arg in $a2:$a3, whence in $t0)
            case 0x71B19E77u: {  // sceIoLseekAsync
                const bool is_async = (nid == 0x71B19E77u);
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    auto& f = files_[a0];
                    const uint32_t logical_size = f.is_host_file
                                                      ? static_cast<uint32_t>(std::min<uint64_t>(f.host_fs.size, 0xFFFFFFFFULL))
                                                      : ((f.is_pgd && f.pgd.valid) ? f.pgd.data_size : f.iso_loc.size);
                    const int64_t off = static_cast<int64_t>(a2) | (static_cast<int64_t>(static_cast<int32_t>(a3)) << 32);
                    int64_t next = f.cursor;
                    if (t0 == 0u) next = off;
                    else if (t0 == 1u) next = static_cast<int64_t>(f.cursor) + off;
                    else if (t0 == 2u) next = static_cast<int64_t>(logical_size) + off;
                    f.cursor = next < 0 ? 0u : static_cast<uint32_t>(next);
                    if (is_async) {
                        f.async_pending = true;
                        f.async_result = static_cast<int64_t>(f.cursor);
                        st.set_reg(2u, 0u);
                    } else {
                        st.set_reg(2u, f.cursor);
                        st.set_reg(3u, 0u);
                    }
                    return true;
                }
                st.set_reg(2u, is_async ? kPspErrInvalidUid : 0u);
                if (!is_async) st.set_reg(3u, 0u);
                return true;
            }
            case 0xE23EEC33u:  // sceIoWaitAsync(fd, res_ptr)
            case 0x35DBD746u:  // sceIoWaitAsyncCB(fd, res_ptr)
            case 0x3251EA56u:  // sceIoPollAsync(fd, res_ptr)
            case 0xCB05F8D6u: {  // sceIoGetAsyncStat(fd, poll, res_ptr)
                const uint32_t res_va = (nid == 0xCB05F8D6u) ? a2 : a1;
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    auto& f = files_[a0];
                    if (res_va != 0u && mem.is_valid_range(res_va, 8u)) {
                        const uint64_t v = static_cast<uint64_t>(f.async_result);
                        mem.write32(res_va + 0u, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
                        mem.write32(res_va + 4u, static_cast<uint32_t>(v >> 32));
                    }
                    f.async_pending = false;
                    if (f.async_close_on_wait) {
                        if (f.is_host_file) {
                            platform::close_file_stream(f.host_fs);
                        }
                        f = OpenFile{};
                    }
                    st.set_reg(2u, 0u);
                    return true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xACE946E8u: {  // sceIoGetstat(file, SceIoStat* stat)
                char raw_path[256]{};
                char path[256]{};
                read_guest_cstr(mem, a0, raw_path, sizeof(raw_path));
                resolve_guest_io_path(raw_path, path, sizeof(path));
                char host_path[256]{};
                if (resolve_ms0_host_path(path, host_path, sizeof(host_path))) {
                    uint64_t fsize = 0u;
                    bool is_dir = false;
                    if (platform::file_stat(host_path, &fsize, &is_dir)) {
                        if (a1 != 0u && mem.is_valid_range(a1, 0x58u)) {
                            for (uint32_t off = 0u; off < 0x58u; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, is_dir ? 0x11FFu : 0x21FFu);
                            mem.write32(a1 + 0x04u, is_dir ? 0x10u : 0x20u);
                            mem.write32(a1 + 0x08u, static_cast<uint32_t>(fsize & 0xFFFFFFFFULL));
                            mem.write32(a1 + 0x0Cu, static_cast<uint32_t>(fsize >> 32));
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                    st.set_reg(2u, kPspErrFileNotFound);
                    return true;
                }
                if (disc_iso_ && disc_iso_->is_open() &&
                    (std::strncmp(path, "disc0:", 6u) == 0 || std::strncmp(path, "PSP_GAME", 8u) == 0)) {
                    const char* rel = strip_disc_prefix(path);
                    const auto loc = disc_iso_->find_file(rel);
                    if (loc.found) {
                        if (a1 != 0u && mem.is_valid_range(a1, 0x58u)) {
                            for (uint32_t off = 0u; off < 0x58u; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, loc.is_dir ? 0x116Du : 0x216Du);  // st_mode
                            mem.write32(a1 + 0x04u, loc.is_dir ? 0x10u : 0x20u);      // st_attr
                            mem.write32(a1 + 0x08u, loc.size);                        // st_size low
                            mem.write32(a1 + 0x0Cu, 0u);                              // st_size high
                            mem.write32(a1 + 0x40u, loc.extent_lba);                  // st_private[0] = LBA
                        }
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, kPspErrFileNotFound);
                return true;
            }
            case 0x06A70004u: {  // sceIoMkdir(dir, mode)
                char path[256]{};
                read_guest_cstr(mem, a0, path, sizeof(path));
                char host_path[256]{};
                if (resolve_ms0_host_path(path, host_path, sizeof(host_path))) {
                    st.set_reg(2u, platform::make_directory_recursive(host_path) ? 0u : kPspErrFileNotFound);
                    return true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xF27A9C51u: {  // sceIoRemove(file)
                char path[256]{};
                read_guest_cstr(mem, a0, path, sizeof(path));
                char host_path[256]{};
                if (resolve_ms0_host_path(path, host_path, sizeof(host_path))) {
                    st.set_reg(2u, platform::delete_file(host_path) ? 0u : kPspErrFileNotFound);
                    return true;
                }
                st.set_reg(2u, kPspErrFileNotFound);
                return true;
            }
            case 0x1117C65Fu: {  // sceIoRmdir(dir)
                char path[256]{};
                read_guest_cstr(mem, a0, path, sizeof(path));
                char host_path[256]{};
                if (resolve_ms0_host_path(path, host_path, sizeof(host_path))) {
                    st.set_reg(2u, platform::remove_directory(host_path) ? 0u : kPspErrFileNotFound);
                    return true;
                }
                st.set_reg(2u, kPspErrFileNotFound);
                return true;
            }
            case 0xB29DDF9Cu: {  // sceIoDopen(dirname)
                char raw_path[256]{};
                char path[256]{};
                read_guest_cstr(mem, a0, raw_path, sizeof(raw_path));
                resolve_guest_io_path(raw_path, path, sizeof(path));
                char host_path[256]{};
                bool is_dir = false;
                if (resolve_ms0_host_path(path, host_path, sizeof(host_path)) &&
                    platform::file_stat(host_path, nullptr, &is_dir) && is_dir) {
                    for (size_t fd = 3u; fd < kMaxOpenFiles; ++fd) {
                        if (!files_[fd].used) {
                            files_[fd] = OpenFile{};
                            files_[fd].used = true;
                            files_[fd].is_host_dir = true;
                            files_[fd].dir_index = 0u;
                            std::snprintf(files_[fd].host_path, sizeof(files_[fd].host_path), "%s", host_path);
                            st.set_reg(2u, static_cast<uint32_t>(fd));
                            return true;
                        }
                    }
                }
                if (disc_iso_ && disc_iso_->is_open() &&
                    (std::strncmp(path, "disc0:", 6u) == 0 || std::strncmp(path, "umd0:", 5u) == 0 ||
                     std::strncmp(path, "PSP_GAME", 8u) == 0 || path[0] == '/')) {
                    const char* rel = strip_disc_prefix(path);
                    const auto loc = disc_iso_->find_file(rel);
                    if (loc.found && loc.is_dir) {
                        for (size_t fd = 3u; fd < kMaxOpenFiles; ++fd) {
                            if (!files_[fd].used) {
                                files_[fd] = OpenFile{};
                                files_[fd].used = true;
                                files_[fd].is_iso_dir = true;
                                files_[fd].iso_loc = loc;
                                files_[fd].dir_index = 0u;
                                st.set_reg(2u, static_cast<uint32_t>(fd));
                                return true;
                            }
                        }
                    }
                }
                st.set_reg(2u, kPspErrFileNotFound);
                return true;
            }
            case 0xE3EB004Cu: {  // sceIoDread(fd, SceIoDirent* dir)
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used && files_[a0].is_iso_dir &&
                    disc_iso_ && disc_iso_->is_open()) {
                    core::IsoDirEntry ent{};
                    if (disc_iso_->read_dir_entry(files_[a0].iso_loc, files_[a0].dir_index, ent)) {
                        ++files_[a0].dir_index;
                        if (a1 != 0u && mem.is_valid_range(a1, 0x160u)) {
                            for (uint32_t off = 0u; off < 0x160u; off += 4u) mem.write32(a1 + off, 0u);
                            mem.write32(a1 + 0x00u, ent.is_dir ? 0x116Du : 0x216Du);
                            mem.write32(a1 + 0x04u, ent.is_dir ? 0x10u : 0x20u);
                            mem.write32(a1 + 0x08u, ent.size);
                            mem.write32(a1 + 0x0Cu, 0u);
                            mem.write32(a1 + 0x40u, ent.extent_lba);
                            write_guest_cstr(mem, a1 + 0x58u, ent.name, 256u);
                        }
                        st.set_reg(2u, 1u);
                        return true;
                    }
                    st.set_reg(2u, 0u);
                    return true;
                }
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used && files_[a0].is_host_dir) {
                    platform::FileEntry entries[48];
                    const size_t n = platform::list_directory(files_[a0].host_path, entries, 48u);
                    if (files_[a0].dir_index < n) {
                        const auto& e = entries[files_[a0].dir_index++];
                        if (a1 != 0u && mem.is_valid_range(a1, 0x160u)) {
                            for (uint32_t off = 0u; off < 0x160u; off += 4u) mem.write32(a1 + off, 0u);
                            uint64_t fsize = 0u;
                            bool is_dir = e.is_dir;
                            (void)platform::file_stat(e.full_path, &fsize, &is_dir);
                            mem.write32(a1 + 0x00u, is_dir ? 0x11FFu : 0x21FFu);
                            mem.write32(a1 + 0x04u, is_dir ? 0x10u : 0x20u);
                            mem.write32(a1 + 0x08u, static_cast<uint32_t>(fsize & 0xFFFFFFFFULL));
                            mem.write32(a1 + 0x0Cu, static_cast<uint32_t>(fsize >> 32));
                            write_guest_cstr(mem, a1 + 0x58u, e.name, 256u);
                        }
                        st.set_reg(2u, 1u);
                        return true;
                    }
                    st.set_reg(2u, 0u);
                    return true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xEB092469u: {  // sceIoDclose(fd)
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used &&
                    (files_[a0].is_host_dir || files_[a0].is_iso_dir)) {
                    files_[a0] = OpenFile{};
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x54F5FB11u: {  // sceIoDevctl(dev, cmd, indata, inlen, outdata, outlen)
                // cmd in a1, outdata in t0, outlen in t1
                if (a1 == 0x02425818u && a2 != 0u && mem.is_valid_range(a2, 4u)) {
                    // MS free space struct pointer stored at *indata
                    const uint32_t info_va = mem.read32(a2);
                    if (info_va != 0u && mem.is_valid_range(info_va, 20u)) {
                        mem.write32(info_va + 0u, 32768u);  // maxClusters
                        mem.write32(info_va + 4u, 32768u);  // freeClusters
                        mem.write32(info_va + 8u, 32768u);  // maxSectors
                        mem.write32(info_va + 12u, 512u);   // sectorSize
                        mem.write32(info_va + 16u, 64u);    // sectorCount (cluster=32KiB -> 1 GiB free)
                    }
                } else if (a1 == 0x02425823u && t0 != 0u && mem.is_valid_range(t0, 4u)) {
                    mem.write32(t0, 1u);  // Memory Stick inserted
                } else if (a1 == 0x01F20001u && t0 != 0u && mem.is_valid_range(t0, 8u)) {
                    mem.write32(t0 + 0u, 0xFFFFFFFFu);
                    mem.write32(t0 + 4u, 0x10u);  // PSP_UMD_TYPE_GAME
                } else if ((a1 == 0x01F20002u || a1 == 0x01F20003u) && t0 != 0u && mem.is_valid_range(t0, 4u)) {
                    const uint32_t sectors = (disc_iso_ && disc_iso_->is_open()) ? disc_iso_->volume_sector_count() : 0u;
                    mem.write32(t0, sectors);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xE95A012Bu:  // sceIoIoctlAsync(fd, cmd, indata, inlen, outdata, outlen)
            case 0x63632449u: {  // sceIoIoctl
                const bool is_async = (nid == 0xE95A012Bu);
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    auto& f = files_[a0];
                    if (a1 == 0x04100001u) {
                        uint8_t key_buf[16]{};
                        const uint8_t* key_ptr = npdrm_has_licensee_key_ ? npdrm_licensee_key_ : nullptr;
                        if (a2 != 0u && a3 >= 16u && mem.is_valid_range(a2, 16u)) {
                            for (uint32_t i = 0u; i < 16u; ++i) {
                                key_buf[i] = mem.read8(a2 + i);
                            }
                            key_ptr = key_buf;
                        }
                        (void)init_pgd_on_file(f, key_ptr, f.pgd_base_offset);
                    } else if (a1 == 0x04100002u && a2 != 0u && a3 >= 4u && mem.is_valid_range(a2, 4u)) {
                        const uint32_t off = mem.read32(a2);
                        const uint8_t* key_ptr = npdrm_has_licensee_key_ ? npdrm_licensee_key_ : nullptr;
                        (void)init_pgd_on_file(f, key_ptr, off);
                    }
                    if (is_async) {
                        f.async_pending = true;
                        f.async_result = 0;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x779103A0u: {  // sceIoRename(oldname, newname)
                char old_guest[256]{};
                char new_guest[256]{};
                char old_host[256]{};
                char new_host[256]{};
                read_guest_cstr(mem, a0, old_guest, sizeof(old_guest));
                read_guest_cstr(mem, a1, new_guest, sizeof(new_guest));
                if (resolve_ms0_host_path(old_guest, old_host, sizeof(old_host)) &&
                    resolve_ms0_host_path(new_guest, new_host, sizeof(new_host))) {
                    st.set_reg(2u, platform::rename_file(old_host, new_host) ? 0u : kPspErrFileNotFound);
                    return true;
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xB293727Fu:  // sceIoChangeAsyncPriority
            case 0xA12A0514u:  // sceIoSetAsyncCallback
            case 0xE8BC6571u:  // sceIoCancel
                st.set_reg(2u, 0u);
                return true;
        }
    }

    // ---------------------------------------------------------
    // UtilsForUser
    // ---------------------------------------------------------
    if (std::strcmp(lib, "UtilsForUser") == 0) {
        switch (nid) {
            case 0x920F104Au:  // sceKernelIcacheInvalidateAll
                if (active_cpu_) {
                    active_cpu_->invalidate_code_cache();
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x79D1C3FAu:  // sceKernelDcacheWritebackAll
            case 0xB435DEC5u:  // sceKernelDcacheWritebackInvalidateAll
            case 0xBFA98062u:  // sceKernelDcacheInvalidateRange
            case 0x3EE30821u:  // sceKernelDcacheWritebackRange
            case 0x34B9FA9Eu:  // sceKernelDcacheWritebackInvalidateRange
                st.set_reg(2u, 0u);
                return true;
            case 0x27CC57F0u: {  // sceKernelLibcTime(time_t* t)
                const uint32_t sec = 1796182800u + static_cast<uint32_t>(display_.vblank_count / 60u);
                if (mem.is_valid_range(a0, 4u)) mem.write32(a0, sec);
                st.set_reg(2u, sec);
                return true;
            }
            case 0x91E4F6A7u:  // sceKernelLibcClock
                st.set_reg(2u, static_cast<uint32_t>(display_.vblank_count * 16667u));
                return true;
            case 0x71EC4271u: {  // sceKernelLibcGettimeofday(timeval* tp, void* tzp)
                const uint64_t us = display_.vblank_count * 16667ULL;
                if (mem.is_valid_range(a0, 8u)) {
                    mem.write32(a0 + 0u, 1796182800u + static_cast<uint32_t>(us / 1000000ULL));
                    mem.write32(a0 + 4u, static_cast<uint32_t>(us % 1000000ULL));
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xE860E75Eu:  // sceKernelUtilsMt19937Init(ctx, seed)
                prng_state_[0] = a1 ^ 0x9E3779B9u;
                prng_state_[1] = a1 * 1812433253u + 1u;
                st.set_reg(2u, 0u);
                return true;
            case 0x06FB8A63u: {  // sceKernelUtilsMt19937UInt(ctx)
                uint32_t x = prng_state_[0] ^ (prng_state_[0] << 13);
                x ^= (x >> 17);
                x ^= (x << 5);
                prng_state_[0] = x;
                st.set_reg(2u, x);
                return true;
            }
            case 0x37FB5C42u:  // sceKernelGetGPI
            case 0x6AD345D7u:  // sceKernelSetGPO
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "InterruptManager") == 0) {
        switch (nid) {
            case 0xCA04A2B9u: {  // sceKernelRegisterSubIntrHandler(intrno, subno, handler, arg)
                const int32_t intrno = static_cast<int32_t>(a0);
                const int32_t subno = static_cast<int32_t>(a1);
                for (auto& h : sub_intrs_) {
                    if (h.used && h.intrno == intrno && h.subno == subno) {
                        h.handler_pc = a2;
                        h.arg = a3;
                        h.gp = st.reg(28u);
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                for (auto& h : sub_intrs_) {
                    if (!h.used) {
                        h.used = true;
                        h.enabled = false;
                        h.intrno = intrno;
                        h.subno = subno;
                        h.handler_pc = a2;
                        h.arg = a3;
                        h.gp = st.reg(28u);
                        st.set_reg(2u, 0u);
                        return true;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xD61E6961u: {  // sceKernelReleaseSubIntrHandler(intrno, subno)
                const int32_t intrno = static_cast<int32_t>(a0);
                const int32_t subno = static_cast<int32_t>(a1);
                for (auto& h : sub_intrs_) {
                    if (h.used && h.intrno == intrno && h.subno == subno) {
                        h = SubIntrHandler{};
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xFB8E22ECu: {  // sceKernelEnableSubIntr(intrno, subno)
                const int32_t intrno = static_cast<int32_t>(a0);
                const int32_t subno = static_cast<int32_t>(a1);
                for (auto& h : sub_intrs_) {
                    if (h.used && h.intrno == intrno && h.subno == subno) {
                        h.enabled = true;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x8A389411u: {  // sceKernelDisableSubIntr(intrno, subno)
                const int32_t intrno = static_cast<int32_t>(a0);
                const int32_t subno = static_cast<int32_t>(a1);
                for (auto& h : sub_intrs_) {
                    if (h.used && h.intrno == intrno && h.subno == subno) {
                        h.enabled = false;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
        }
    }

    if (std::strcmp(lib, "sceMpeg") == 0) {
        switch (nid) {
            case 0x682A619Bu:  // sceMpegInit
            case 0x874624D6u:  // sceMpegFinish
            case 0x13407F13u:  // sceMpegRingbufferDestruct
            case 0xD8C5F121u:  // sceMpegCreate
            case 0x606A4649u:  // sceMpegDelete
            case 0x4571CC64u:  // sceMpegAvcDecodeFlush
            case 0x707B7629u:  // sceMpegFlushAllStream
            case 0x591A4AA2u:  // sceMpegUnRegistStream
            case 0x167AFD9Eu:  // sceMpegInitAu
            case 0xA11C7026u:  // sceMpegAvcDecodeMode
            case 0x0E3C2E9Du:  // sceMpegAvcDecode
            case 0x740FCCD1u:  // sceMpegAvcDecodeStop
            case 0x800C44DFu:  // sceMpegAtracDecode
            case 0xCEB870B1u:  // sceMpegFreeAvcEsBuf
                st.set_reg(2u, 0u);
                return true;
            case 0x37295ED8u: {  // sceMpegRingbufferConstruct(rb, packets, data, size, cb, cb_arg)
                const uint32_t cb_arg = st.reg(9u);
                if (a0 != 0u && mem.is_valid_range(a0, 44u)) {
                    mem.write32(a0 + 0x00u, a1);        // iPackets
                    mem.write32(a0 + 0x04u, 0u);        // iReadPackets
                    mem.write32(a0 + 0x08u, 0u);        // iWritePackets
                    mem.write32(a0 + 0x0Cu, 0u);        // iUnk0
                    mem.write32(a0 + 0x10u, 2048u);     // iPacketSize
                    mem.write32(a0 + 0x14u, a2);        // pData
                    mem.write32(a0 + 0x18u, t0);        // Callback
                    mem.write32(a0 + 0x1Cu, cb_arg);    // pCBparam
                    mem.write32(a0 + 0x20u, a2 + a3);   // pDataUpperBound
                    mem.write32(a0 + 0x24u, 0u);        // iSemaID
                    mem.write32(a0 + 0x28u, 0u);        // pMpeg
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xB240A59Eu: {  // sceMpegRingbufferPut(rb, num_packets, available)
                // Clean EOF skip (0 packets put) until M7.2 H.264/PMF decoder is implemented so games
                // advance immediately past intro FMVs to playable menus (e.g. Manhunt 2).
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xA780CF7Eu:  // sceMpegMallocAvcEsBuf (must return non-null handle)
                st.set_reg(2u, static_cast<uint32_t>(next_uid_++));
                return true;
            case 0xC132E22Fu:  // sceMpegQueryMemSize(mode)
                st.set_reg(2u, 0x10000u);
                return true;
            case 0xD7A29F46u:  // sceMpegRingbufferQueryMemSize(packets)
                st.set_reg(2u, (a0 > 0u ? a0 : 16u) * 2048u);
                return true;
            case 0xB5F6DC87u: {  // sceMpegRingbufferAvailableSize
                uint32_t avail = 16u;
                if (a0 != 0u && mem.is_valid_range(a0, 4u)) {
                    const uint32_t pkts = mem.read32(a0 + 0x00u);
                    if (pkts > 0u && pkts <= 4096u) avail = pkts;
                }
                st.set_reg(2u, avail);
                return true;
            }
            case 0x42560F23u:  // sceMpegRegistStream
                st.set_reg(2u, 1u);
                return true;
            case 0x21FF80E4u:  // sceMpegQueryStreamOffset(mpeg, buf, offset_out)
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) {
                    uint32_t off = 0x800u;
                    if (a1 != 0u && mem.is_valid_range(a1, 16u)) {
                        const uint32_t be_off =
                            (static_cast<uint32_t>(mem.read8(a1 + 8u)) << 24) |
                            (static_cast<uint32_t>(mem.read8(a1 + 9u)) << 16) |
                            (static_cast<uint32_t>(mem.read8(a1 + 10u)) << 8) |
                            static_cast<uint32_t>(mem.read8(a1 + 11u));
                        if (be_off >= 0x800u && be_off <= 0x100000u) off = be_off;
                    }
                    mem.write32(a2, off);
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x611E9E11u:  // sceMpegQueryStreamSize(buf, size_out)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                    uint32_t sz = 0x10000u;
                    if (a0 != 0u && mem.is_valid_range(a0, 16u)) {
                        const uint32_t be_sz =
                            (static_cast<uint32_t>(mem.read8(a0 + 12u)) << 24) |
                            (static_cast<uint32_t>(mem.read8(a0 + 13u)) << 16) |
                            (static_cast<uint32_t>(mem.read8(a0 + 14u)) << 8) |
                            static_cast<uint32_t>(mem.read8(a0 + 15u));
                        if (be_sz > 0u) sz = be_sz;
                    }
                    mem.write32(a1, sz);
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x211A057Cu: {  // sceMpegAvcQueryYCbCrSize(mpeg, mode, width, height, result_ptr)
                const uint32_t w = (a2 > 0u && a2 <= 1024u) ? ((a2 + 15u) & ~15u) : 480u;
                const uint32_t h = (a3 > 0u && a3 <= 1024u) ? ((a3 + 15u) & ~15u) : 272u;
                const uint32_t sz = (w * h * 3u) / 2u + 0x1000u;
                if (t0 != 0u && mem.is_valid_range(t0, 4u)) {
                    mem.write32(t0, sz);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xF8DCB679u:  // sceMpegQueryAtracEsSize(mpeg, esSize_out, outSize_out)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, 0x0800u);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, 0x2000u);
                st.set_reg(2u, 0u);
                return true;
            case 0xFE246728u:  // sceMpegGetAvcAu
            case 0xE1CE83A7u:  // sceMpegGetAtracAu
                st.set_reg(2u, 0x80618001u);  // Clean EOF/no-data skip until M7.2 FMV decoder
                return true;
            default:
                st.set_reg(2u, 0u);
                return true;
        }
    }

    // ---------------------------------------------------------
    // sceGe_user
    // ---------------------------------------------------------
    if (std::strcmp(lib, "sceGe_user") == 0) {
        switch (nid) {
            case 0xE47E40E4u:  // sceGeEdramGetAddr
                st.set_reg(2u, 0x04000000u);
                return true;
            case 0x1F6752ADu:  // sceGeEdramGetSize
                st.set_reg(2u, 0x00200000u);
                return true;
            case 0xB77905EAu:  // sceGeEdramSetAddrTranslation(width)
                st.set_reg(2u, 0u);
                return true;
            case 0xAB49E76Au:  // sceGeListEnQueue(list, stall, cbid, arg)
            case 0x1C0D95A6u: {  // sceGeListEnQueueHead(list, stall, cbid, arg)
                uint32_t next_pc = a0;
                bool ended = false;
                (void)ge_.execute_list(mem, a0, a1, &next_pc, &ended);
                const uint32_t qid = static_cast<uint32_t>(ge_.lists_executed());
                const int32_t cbid = static_cast<int32_t>(a2);
                ge_active_qid_ = qid;
                ge_active_pc_ = next_pc;
                ge_active_cbid_ = cbid;
                ge_active_open_ = !ended && (a1 != 0u);
                if (cbid >= 0 && static_cast<size_t>(cbid) < kMaxGeCallbacks) {
                    const auto& cb = ge_callbacks_[static_cast<size_t>(cbid)];
                    if (cb.used && cb.signal_func != 0u) {
                        for (uint32_t si = 0u; si < ge_.signal_count(); ++si) {
                            invoke_guest_callback(st, mem, cb.signal_func, ge_.signal_arg(si), cb.signal_arg);
                        }
                    }
                    if (ended && cb.used && cb.finish_func != 0u) {
                        invoke_guest_callback(st, mem, cb.finish_func, ge_.last_finish_arg(), cb.finish_arg);
                    }
                }
                st.set_reg(2u, qid);
                return true;
            }
            case 0xE0D68148u: {  // sceGeListUpdateStallAddr(qid, stall)
                if (ge_active_open_ && a0 == ge_active_qid_) {
                    uint32_t next_pc = ge_active_pc_;
                    bool ended = false;
                    (void)ge_.execute_list(mem, ge_active_pc_, a1, &next_pc, &ended);
                    ge_active_pc_ = next_pc;
                    if (ge_active_cbid_ >= 0 && static_cast<size_t>(ge_active_cbid_) < kMaxGeCallbacks) {
                        const auto& cb = ge_callbacks_[static_cast<size_t>(ge_active_cbid_)];
                        if (cb.used && cb.signal_func != 0u) {
                            for (uint32_t si = 0u; si < ge_.signal_count(); ++si) {
                                invoke_guest_callback(st, mem, cb.signal_func, ge_.signal_arg(si), cb.signal_arg);
                            }
                        }
                        if (ended && cb.used && cb.finish_func != 0u) {
                            invoke_guest_callback(st, mem, cb.finish_func, ge_.last_finish_arg(), cb.finish_arg);
                        }
                    }
                    if (ended) {
                        ge_active_open_ = false;
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xA4FC06A4u: {  // sceGeSetCallback(PspGeCallbackData* cb)
                int32_t assigned = -1;
                for (size_t i = 0u; i < kMaxGeCallbacks; ++i) {
                    if (!ge_callbacks_[i].used) {
                        ge_callbacks_[i].used = true;
                        ge_callbacks_[i].signal_func = (a0 != 0u && mem.is_valid_range(a0, 16u)) ? mem.read32(a0 + 0u) : 0u;
                        ge_callbacks_[i].signal_arg = (a0 != 0u && mem.is_valid_range(a0, 16u)) ? mem.read32(a0 + 4u) : 0u;
                        ge_callbacks_[i].finish_func = (a0 != 0u && mem.is_valid_range(a0, 16u)) ? mem.read32(a0 + 8u) : 0u;
                        ge_callbacks_[i].finish_arg = (a0 != 0u && mem.is_valid_range(a0, 16u)) ? mem.read32(a0 + 12u) : 0u;
                        assigned = static_cast<int32_t>(i);
                        break;
                    }
                }
                st.set_reg(2u, static_cast<uint32_t>(assigned));
                return true;
            }
            case 0x05DB22CEu:  // sceGeUnsetCallback(cbid)
                if (a0 < kMaxGeCallbacks) {
                    ge_callbacks_[a0] = GeCallbackEntry{};
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x03444EB4u:  // sceGeListSync
            case 0xB287BD61u:  // sceGeDrawSync
                ge_.wait_hd_idle();
                st.set_reg(2u, 0u);
                return true;
            case 0x4C06E472u:  // sceGeContinue
            case 0xB448EC0Du:  // sceGeBreak
            case 0x438A385Au:  // sceGeSaveContext
            case 0x0BF608FBu:  // sceGeRestoreContext
                st.set_reg(2u, 0u);
                return true;
        }
    }

    // ---------------------------------------------------------
    // scePower / sceUmdUser / StdioForUser / ModuleMgrForUser
    // ---------------------------------------------------------
    if (std::strcmp(lib, "scePower") == 0) {
        switch (nid) {
            case 0x04B7766Eu:  // scePowerRegisterCallback
            case 0xDFA8BAF8u:  // scePowerUnregisterCallback
            case 0x737486F2u:  // scePowerSetClockFrequency
            case 0xEBD177D6u:  // scePowerSetClockFrequency (alias)
            case 0x843FBF43u:  // scePowerSetCpuClockFrequency
            case 0xB8D7B3FBu:  // scePowerSetBusClockFrequency
            case 0x469989ADu:  // scePower_469989ad (clock/power config)
            case 0x1E490401u:  // scePowerIsBatteryCharging / low-battery query
                st.set_reg(2u, 0u);
                return true;
            case 0x2085D15Du:  // scePowerGetBatteryLifePercent
                st.set_reg(2u, 100u);
                return true;
            case 0x87440F5Eu:  // scePowerIsPowerOnline
            case 0x0AFD0D8Bu:  // scePowerIsBatteryExist
                st.set_reg(2u, 1u);
                return true;
            case 0xFEE03A2Fu:  // scePowerGetCpuClockFrequency
            case 0xFDB5BFE9u:  // scePowerGetCpuClockFrequencyInt
            case 0x34F9C463u:  // scePowerGetPllClockFrequencyInt
                st.set_reg(2u, 333u);
                return true;
            case 0x478FE6F5u:  // scePowerGetBusClockFrequency
            case 0xBD681969u:  // scePowerGetBusClockFrequencyInt
                st.set_reg(2u, 166u);
                return true;
        }
    }

    if (std::strcmp(lib, "sceUmdUser") == 0) {
        switch (nid) {
            case 0x46EBB729u:  // sceUmdCheckMedium
                st.set_reg(2u, (disc_iso_ && disc_iso_->is_open()) ? 1u : 0u);
                return true;
            case 0x6B4A146Cu:  // sceUmdGetDriveStat
                st.set_reg(2u, (disc_iso_ && disc_iso_->is_open()) ? 0x32u : 0x01u);
                return true;
            case 0x340B7686u: {  // sceUmdGetDiscInfo(pspUmdInfo* info)
                if (a0 != 0u && mem.is_valid_range(a0, 8u)) {
                    mem.write32(a0 + 0u, 8u);
                    mem.write32(a0 + 4u, 0x10u);  // PSP_UMD_TYPE_GAME
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xC6183D47u:  // sceUmdActivate
            case 0xE83742BAu:  // sceUmdDeactivate
            case 0x8EF08FCEu:  // sceUmdWaitDriveStat
            case 0x56202973u:  // sceUmdWaitDriveStatWithTimer
            case 0x4A9E5E29u:  // sceUmdWaitDriveStatCB
            case 0xAEE7404Du:  // sceUmdRegisterUMDCallBack
            case 0xBD2BDE07u:  // sceUmdUnRegisterUMDCallBack
            case 0x87533940u:  // sceUmdReplaceProhibit
            case 0xCBE9F02Au:  // sceUmdReplacePermit
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "sceMp3") == 0) {
        switch (nid) {
            case 0x07EC321Au:  // sceMp3ReserveMp3Handle
                st.set_reg(2u, 0u);  // Handle 0
                return true;
            case 0x8F450998u:  // sceMp3GetSamplingRate
                st.set_reg(2u, 44100u);
                return true;
            case 0x7F696782u:  // sceMp3GetMp3ChannelNum
                st.set_reg(2u, 2u);
                return true;
            case 0x87677E40u:  // sceMp3GetBitRate
                st.set_reg(2u, 128u);
                return true;
            case 0x87C263D1u:  // sceMp3GetMaxOutputSample
                st.set_reg(2u, 1152u);
                return true;
            case 0xAE6D2027u:  // sceMp3GetVersion
                st.set_reg(2u, 1u);
                return true;
            case 0xA703FE0Fu:  // sceMp3GetInfoToAddStreamData(handle, dst_out, towrite_out, srcpos_out)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, 0u);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, 0u);
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, 0u);
                st.set_reg(2u, 0u);
                return true;
            case 0xD021C0FBu:  // sceMp3Decode(handle, dst_out)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, 0u);
                st.set_reg(2u, 0u);
                return true;
            default:  // InitResource (0x35750070), TermResource, Release, Init, CheckStreamDataNeeded, etc.
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "sceHprm") == 0) {
        switch (nid) {
            case 0x1910B327u:  // sceHprmPeekCurrentKey(u32* key)
            case 0x2BCEC83Eu:  // sceHprmPeekLatch(u32* latch)
            case 0x40D2F9F0u:  // sceHprmReadLatch(u32* latch)
                if (a0 != 0u && mem.is_valid_range(a0, 4u)) mem.write32(a0, 0u);
                st.set_reg(2u, 0u);
                return true;
            default:  // sceHprmIsHeadphoneExist (0x7E69EDA4), IsRemoteExist, IsMicrophoneExist, etc.
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "StdioForUser") == 0) {
        switch (nid) {
            case 0x172D316Eu: st.set_reg(2u, 0u); return true;  // sceKernelStdin
            case 0xA6BAB2E9u: st.set_reg(2u, 1u); return true;  // sceKernelStdout
            case 0xF78BA90Au: st.set_reg(2u, 2u); return true;  // sceKernelStderr
        }
    }

    if (std::strcmp(lib, "ModuleMgrForUser") == 0) {
        switch (nid) {
            case 0x977DE386u:  // sceKernelLoadModule(path, flags, opt)
            case 0xB7F46618u:  // sceKernelLoadModuleByID
            case 0x710F61B5u:  // sceKernelLoadModuleMs
                st.set_reg(2u, static_cast<uint32_t>(next_uid_++));
                return true;
            case 0x50F0C1ECu:  // sceKernelStartModule(modid, argsize, argp, status, opt)
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, 0u);
                st.set_reg(2u, a0);
                return true;
            case 0xD1FF982Au:  // sceKernelStopModule(modid, argsize, argp, status, opt)
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, 0u);
                st.set_reg(2u, 0u);
                return true;
            case 0x2E0911AAu:  // sceKernelUnloadModule
                st.set_reg(2u, 0u);
                return true;
            case 0xD8B73127u:  // sceKernelGetModuleIdByAddress
            case 0xF0A26395u:  // sceKernelGetModuleId
                st.set_reg(2u, 1u);
                return true;
            case 0xD675EBB8u:  // sceKernelSelfStopUnloadModule
            case 0x8F2DF740u:  // sceKernelStopUnloadSelfModuleWithStatus
                exit_requested_ = true;
                exit_code_ = 0;
                st.set_reg(2u, 0u);
                return true;
        }
    }

    // ---------------------------------------------------------
    // sceAudio / sceRtc
    // ---------------------------------------------------------
    if (std::strcmp(lib, "sceAudio") == 0) {
        constexpr uint32_t kPspAudioErrNoFreeCh = 0x80260005u;
        constexpr uint32_t kPspAudioErrInvalidCh = 0x80260003u;
        switch (nid) {
            case 0x5EC81C55u: {  // sceAudioChReserve(channel, samplecount, format)
                int32_t ch = static_cast<int32_t>(a0);
                if (ch < 0) {
                    for (int32_t i = 0; i < 8; ++i) {
                        if (!audio_channels_[static_cast<size_t>(i)].reserved) {
                            ch = i;
                            break;
                        }
                    }
                    if (ch < 0) {
                        st.set_reg(2u, kPspAudioErrNoFreeCh);
                        return true;
                    }
                } else if (ch >= 8) {
                    st.set_reg(2u, kPspAudioErrInvalidCh);
                    return true;
                }
                auto& slot = audio_channels_[static_cast<size_t>(ch)];
                slot = AudioChannel{};
                slot.reserved = true;
                slot.sample_count = (a1 >= 64u && a1 <= 4096u) ? (a1 & ~63u) : 1024u;
                slot.format = a2;
                slot.sample_rate = 44100u;
                st.set_reg(2u, static_cast<uint32_t>(ch));
                return true;
            }
            case 0x6FC46853u: {  // sceAudioChRelease(channel)
                if (a0 < 8u) {
                    audio_channels_[a0] = AudioChannel{};
                    st.set_reg(2u, 0u);
                } else {
                    st.set_reg(2u, kPspAudioErrInvalidCh);
                }
                return true;
            }
            case 0x8C1009B2u:  // sceAudioOutput(channel, vol, buf)
                st.set_reg(2u,
                           submit_audio_channel(mem,
                                                a0,
                                                static_cast<int32_t>(a1),
                                                static_cast<int32_t>(a1),
                                                a2,
                                                false));
                return true;
            case 0x136CAF51u:  // sceAudioOutputBlocking(channel, vol, buf)
                st.set_reg(2u,
                           submit_audio_channel(mem,
                                                a0,
                                                static_cast<int32_t>(a1),
                                                static_cast<int32_t>(a1),
                                                a2,
                                                true));
                return true;
            case 0xE2D56B2Du:  // sceAudioOutputPanned(channel, leftvol, rightvol, buf)
                st.set_reg(2u,
                           submit_audio_channel(mem,
                                                a0,
                                                static_cast<int32_t>(a1),
                                                static_cast<int32_t>(a2),
                                                a3,
                                                false));
                return true;
            case 0x13F592BCu:  // sceAudioOutputPannedBlocking(channel, leftvol, rightvol, buf)
                st.set_reg(2u,
                           submit_audio_channel(mem,
                                                a0,
                                                static_cast<int32_t>(a1),
                                                static_cast<int32_t>(a2),
                                                a3,
                                                true));
                return true;
            case 0xCB2E439Eu: {  // sceAudioSetChannelDataLen(channel, samplecount)
                if (a0 < 8u && audio_channels_[a0].reserved) {
                    if (a1 >= 64u && a1 <= 4096u) {
                        audio_channels_[a0].sample_count = a1 & ~63u;
                    }
                    st.set_reg(2u, 0u);
                } else {
                    st.set_reg(2u, kPspAudioErrInvalidCh);
                }
                return true;
            }
            case 0x95FD0C2Du:  // sceAudioChangeChannelConfig(channel, format)
                if (a0 < 8u && audio_channels_[a0].reserved) {
                    audio_channels_[a0].format = a1;
                    st.set_reg(2u, 0u);
                } else {
                    st.set_reg(2u, kPspAudioErrInvalidCh);
                }
                return true;
            case 0xB7E1D8E7u:  // sceAudioChangeChannelVolume(channel, leftvol, rightvol)
                if (a0 < 8u && audio_channels_[a0].reserved) {
                    if (static_cast<int32_t>(a1) >= 0) {
                        audio_channels_[a0].vol_left = std::min<int32_t>(static_cast<int32_t>(a1), 0xFFFF);
                    }
                    if (static_cast<int32_t>(a2) >= 0) {
                        audio_channels_[a0].vol_right = std::min<int32_t>(static_cast<int32_t>(a2), 0xFFFF);
                    }
                    st.set_reg(2u, 0u);
                } else {
                    st.set_reg(2u, kPspAudioErrInvalidCh);
                }
                return true;
            case 0xE9D97901u:  // sceAudioGetChannelRestLen
            case 0xB011922Fu:  // sceAudioGetChannelRestLength
            case 0x647CEF33u:  // sceAudioOutput2GetRestSample
                st.set_reg(2u, 0u);
                return true;
            case 0x38553111u: {  // sceAudioSRCChReserve(samplecount, freq, channels)
                auto& src = audio_channels_[8u];
                src = AudioChannel{};
                src.reserved = true;
                src.sample_count = (a0 >= 17u && a0 <= 4111u) ? a0 : 1024u;
                src.sample_rate = (a1 >= 8000u && a1 <= 48000u) ? a1 : 44100u;
                src.format = (a2 == 1u) ? 0x10u : 0x00u;
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x01562BA3u: {  // sceAudioOutput2Reserve(samplecount)
                auto& src = audio_channels_[8u];
                src = AudioChannel{};
                src.reserved = true;
                src.sample_count = (a0 >= 17u && a0 <= 4111u) ? a0 : 1024u;
                src.sample_rate = 44100u;
                src.format = 0x00u;
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x63F2889Cu:  // sceAudioOutput2ChangeLength(samplecount)
                if (audio_channels_[8u].reserved && a0 >= 17u && a0 <= 4111u) {
                    audio_channels_[8u].sample_count = a0;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x5C37C0AEu:  // sceAudioSRCChRelease
            case 0x43196845u:  // sceAudioOutput2Release
                audio_channels_[8u] = AudioChannel{};
                st.set_reg(2u, 0u);
                return true;
            case 0xE07270EDu:  // sceAudioSRCOutputBlocking(vol, buf)
            case 0x2D53F36Eu:  // sceAudioOutput2OutputBlocking(vol, buf)
                st.set_reg(2u,
                           submit_audio_channel(mem,
                                                8u,
                                                static_cast<int32_t>(a0),
                                                static_cast<int32_t>(a0),
                                                a1,
                                                true));
                return true;
        }
    }

    if (std::strcmp(lib, "sceRtc") == 0) {
        switch (nid) {
            case 0xC41C2853u:  // sceRtcGetTickResolution
                st.set_reg(2u, 1000000u);
                return true;
            case 0x3F7AD767u: {  // sceRtcGetCurrentTick
                const uint64_t tick = 63900000000000ULL + display_.vblank_count * 16667ULL;
                if (mem.is_valid_range(a0, 8u)) {
                    mem.write32(a0 + 0u, static_cast<uint32_t>(tick & 0xFFFFFFFFULL));
                    mem.write32(a0 + 4u, static_cast<uint32_t>(tick >> 32));
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x42842C77u:  // sceRtcConvertUtcToLocalTime(const u64* tickUTC, u64* tickLocal)
            case 0x34885E0Du: {  // sceRtcConvertLocalTimeToUTC(const u64* tickLocal, u64* tickUTC)
                if (a0 != 0u && a1 != 0u && mem.is_valid_range(a0, 8u) && mem.is_valid_range(a1, 8u)) {
                    const uint32_t lo = mem.read32(a0 + 0u);
                    const uint32_t hi = mem.read32(a0 + 4u);
                    mem.write32(a1 + 0u, lo);
                    mem.write32(a1 + 4u, hi);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xE7C27D1Bu:  // sceRtcGetCurrentClockLocalTime(ScePspDateTime*)
            case 0x4CFA57B0u: {  // sceRtcGetCurrentClock(ScePspDateTime*, int tz)
                if (a0 != 0u && mem.is_valid_range(a0, 16u)) {
                    const uint32_t sec_total = static_cast<uint32_t>(display_.vblank_count / 60u);
                    mem.write16(a0 + 0u, 2026u);
                    mem.write16(a0 + 2u, 12u);
                    mem.write16(a0 + 4u, 6u);
                    mem.write16(a0 + 6u, static_cast<uint16_t>((sec_total / 3600u) % 24u));
                    mem.write16(a0 + 8u, static_cast<uint16_t>((sec_total / 60u) % 60u));
                    mem.write16(a0 + 10u, static_cast<uint16_t>(sec_total % 60u));
                    mem.write32(a0 + 12u, static_cast<uint32_t>((display_.vblank_count % 60u) * 16667u));
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x27C4594Cu: {  // sceRtcGetTime_t(const ScePspDateTime*, time_t* out)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                    const uint32_t unix_sec = 1796544000u + static_cast<uint32_t>(display_.vblank_count / 60u);
                    mem.write32(a1, unix_sec);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0xE1C93E47u: {  // sceRtcGetTime64_t(const ScePspDateTime*, u64* out)
                if (a1 != 0u && mem.is_valid_range(a1, 8u)) {
                    const uint64_t unix_sec = 1796544000ULL + (display_.vblank_count / 60ULL);
                    mem.write32(a1 + 0u, static_cast<uint32_t>(unix_sec & 0xFFFFFFFFULL));
                    mem.write32(a1 + 4u, static_cast<uint32_t>(unix_sec >> 32));
                }
                st.set_reg(2u, 0u);
                return true;
            }
        }
    }

    // ---------------------------------------------------------
    // sceImpose / sceUtility / sceWlanDrv / sceNet* / scePspNpDrm
    // ---------------------------------------------------------
    if (std::strcmp(lib, "sceImpose") == 0) {
        switch (nid) {
            case 0x36AA6E91u:  // sceImposeSetLanguageMode(lang, btn)
                impose_lang_ = static_cast<int32_t>(a0);
                impose_button_ = static_cast<int32_t>(a1);
                st.set_reg(2u, 0u);
                return true;
            case 0x24FD7BCFu:  // sceImposeGetLanguageMode(lang_out, btn_out)
                if (a0 != 0u && mem.is_valid_range(a0, 4u)) mem.write32(a0, static_cast<uint32_t>(impose_lang_));
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, static_cast<uint32_t>(impose_button_));
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "sceUtility") == 0) {
        switch (nid) {
            case 0xA5DA2406u: {  // sceUtilityGetSystemParamInt(id, int* val)
                int32_t val = 0;
                switch (a0) {
                    case 1u: val = 1; break;     // Language: English
                    case 2u: val = 1; break;     // Date format: MM/DD/YYYY
                    case 3u: val = 0; break;     // Time format: 24h
                    case 4u: val = -300; break;  // Timezone
                    case 8u: val = 1; break;     // Button assignment: Cross confirm
                    case 9u: val = 0; break;     // Sound: Stereo
                    case 10u: val = 1; break;    // WLAN enabled
                    default: val = 0; break;
                }
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                    mem.write32(a1, static_cast<uint32_t>(val));
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x34B78343u: {  // sceUtilityGetSystemParamString(id, char* str, int len)
                if (a1 != 0u && a2 > 0u) {
                    const char* nick = system_nickname_[0] ? system_nickname_ : "PLAYER_PS5";
                    write_guest_cstr(mem, a1, (a0 == 1u) ? nick : "", a2);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            case 0x2A2B3DE0u:  // sceUtilityLoadModule
            case 0xE49BFE92u:  // sceUtilityUnloadModule
            case 0xC629AF26u:  // sceUtilityLoadAvModule
            case 0xF7D8D092u:  // sceUtilityUnloadAvModule
            case 0x1579A159u:  // sceUtilityLoadNetModule
            case 0x64D50C56u:  // sceUtilityUnloadNetModule
                st.set_reg(2u, 0u);
                return true;
            // Savedata dialog state machine: 0=NONE -> 2=VISIBLE -> 3=FINISHED -> 0=NONE
            case 0x50C4CD57u:  // sceUtilitySavedataInitStart
                util_savedata_param_ = a0;
                util_savedata_status_ = 2;
                st.set_reg(2u, 0u);
                return true;
            case 0xD4B95FFBu:  // sceUtilitySavedataUpdate
                if (util_savedata_status_ == 2) {
                    handle_savedata_update(mem);
                    util_savedata_status_ = 3;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x9790B33Cu:  // sceUtilitySavedataShutdownStart
                util_savedata_status_ = 0;
                st.set_reg(2u, 0u);
                return true;
            case 0x8874DBE0u:  // sceUtilitySavedataGetStatus
                st.set_reg(2u, static_cast<uint32_t>(util_savedata_status_));
                return true;
            // MsgDialog state machine
            case 0x2AD8E239u:  // sceUtilityMsgDialogInitStart
                util_msgdialog_param_ = a0;
                util_msgdialog_status_ = 2;
                st.set_reg(2u, 0u);
                return true;
            case 0x95FC253Bu:  // sceUtilityMsgDialogUpdate
                if (util_msgdialog_status_ == 2) {
                    if (util_msgdialog_param_ != 0u && mem.is_valid_range(util_msgdialog_param_ + 0x20u, 4u)) {
                        mem.write32(util_msgdialog_param_ + 0x1Cu, 0u);  // base.result
                    }
                    util_msgdialog_status_ = 3;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x67AF3428u:  // sceUtilityMsgDialogShutdownStart
            case 0x4928BD96u:  // sceUtilityMsgDialogAbort
                util_msgdialog_status_ = 0;
                st.set_reg(2u, 0u);
                return true;
            case 0x9A1C91D7u:  // sceUtilityMsgDialogGetStatus
                st.set_reg(2u, static_cast<uint32_t>(util_msgdialog_status_));
                return true;
            // OSK dialog state machine
            case 0xF6269B82u:  // sceUtilityOskInitStart
                util_osk_param_ = a0;
                util_osk_status_ = 2;
                st.set_reg(2u, 0u);
                return true;
            case 0x4B85C861u:  // sceUtilityOskUpdate
                if (util_osk_status_ == 2) {
                    if (util_osk_param_ != 0u && mem.is_valid_range(util_osk_param_ + 0x38u, 4u)) {
                        mem.write32(util_osk_param_ + 0x1Cu, 0u);  // pspUtilityDialogCommon::result = 0
                        const uint32_t datacount = std::min(mem.read32(util_osk_param_ + 0x30u), 8u);
                        const uint32_t data_ptr = mem.read32(util_osk_param_ + 0x34u);
                        const char* fallback_nick = system_nickname_[0] ? system_nickname_ : "PLAYER_PS5";
                        for (uint32_t di = 0u; di < datacount; ++di) {
                            const uint32_t item = data_ptr + di * 0x34u;
                            if (!mem.is_valid_range(item, 0x34u)) break;
                            const uint32_t desc_va = mem.read32(item + 0x1Cu);
                            const uint32_t intext = mem.read32(item + 0x20u);
                            const uint32_t outlen = mem.read32(item + 0x24u);
                            const uint32_t outtext = mem.read32(item + 0x28u);
                            const uint32_t outlimit = mem.read32(item + 0x30u);
                            uint32_t max_chars = (outlen > 1u) ? (outlen - 1u) : 0u;
                            if (outlimit > 0u && outlimit < max_chars) max_chars = outlimit;

                            char prompt_title[64]{};
                            if (desc_va != 0u && mem.is_valid_range(desc_va, 2u)) {
                                size_t o = 0u;
                                while (o + 1u < sizeof(prompt_title)) {
                                    const uint16_t ch = mem.read16(desc_va + static_cast<uint32_t>(o) * 2u);
                                    if (ch == 0u) break;
                                    prompt_title[o++] = (ch >= 32u && ch <= 126u) ? static_cast<char>(ch) : ' ';
                                }
                                prompt_title[o] = '\0';
                            }
                            if (prompt_title[0] == '\0') {
                                std::snprintf(prompt_title, sizeof(prompt_title), "Enter Player Name");
                            }

                            char init_ascii[32]{};
                            if (intext != 0u && mem.is_valid_range(intext, 2u) && mem.read16(intext) != 0u) {
                                size_t o = 0u;
                                while (o + 1u < sizeof(init_ascii)) {
                                    const uint16_t ch = mem.read16(intext + static_cast<uint32_t>(o) * 2u);
                                    if (ch == 0u) break;
                                    init_ascii[o++] = (ch >= 32u && ch <= 126u) ? static_cast<char>(ch) : ' ';
                                }
                                init_ascii[o] = '\0';
                            } else {
                                std::snprintf(init_ascii, sizeof(init_ascii), "%s", fallback_nick);
                            }

                            char entered[32]{};
                            std::snprintf(entered, sizeof(entered), "%s", init_ascii);
                            bool accepted = true;
                            if (osk_prompt_fn_) {
                                accepted = osk_prompt_fn_(prompt_title, init_ascii, entered, sizeof(entered), osk_prompt_user_);
                                if (accepted && entered[0] != '\0') {
                                    set_system_nickname(entered);
                                }
                            }

                            if (!accepted) {
                                mem.write32(item + 0x2Cu, 1u);  // PSP_UTILITY_OSK_RESULT_CANCELLED
                            } else {
                                if (outtext != 0u && max_chars > 0u) {
                                    uint32_t written = 0u;
                                    while (written < max_chars && entered[written] != '\0') {
                                        mem.write16(outtext + written * 2u, static_cast<uint8_t>(entered[written]));
                                        ++written;
                                    }
                                    mem.write16(outtext + written * 2u, 0u);
                                }
                                mem.write32(item + 0x2Cu, 2u);  // PSP_UTILITY_OSK_RESULT_CHANGED
                            }
                        }
                    }
                    util_osk_status_ = 3;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x3DFAEBA9u: util_osk_status_ = 0; st.set_reg(2u, 0u); return true;
            case 0xF3F76017u: st.set_reg(2u, static_cast<uint32_t>(util_osk_status_)); return true;
            // Netconf dialog state machine
            case 0x4DB1E739u: util_netconf_status_ = 2; st.set_reg(2u, 0u); return true;
            case 0x91E70E35u: if (util_netconf_status_ == 2) util_netconf_status_ = 3; st.set_reg(2u, 0u); return true;
            case 0xF88155F6u: util_netconf_status_ = 0; st.set_reg(2u, 0u); return true;
            case 0x6332AA39u: st.set_reg(2u, static_cast<uint32_t>(util_netconf_status_)); return true;
            // GamedataInstall dialog state machine
            case 0x24AC31EBu:
                util_gdinstall_param_ = a0;
                util_gdinstall_status_ = 2;
                st.set_reg(2u, 0u);
                return true;
            case 0x4AECD179u:
                if (util_gdinstall_status_ == 2) {
                    if (util_gdinstall_param_ != 0u && mem.is_valid_range(util_gdinstall_param_ + 0x20u, 4u)) {
                        mem.write32(util_gdinstall_param_ + 0x1Cu, 0u);
                    }
                    util_gdinstall_status_ = 3;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x32E32DCBu: util_gdinstall_status_ = 0; st.set_reg(2u, 0u); return true;
            case 0xB57E95D9u: st.set_reg(2u, static_cast<uint32_t>(util_gdinstall_status_)); return true;
            // Screenshot dialog state machine
            case 0x0251B134u: util_screenshot_status_ = 2; st.set_reg(2u, 0u); return true;
            case 0x86A03A27u: util_screenshot_status_ = 2; st.set_reg(2u, 0u); return true;
            case 0xAB083EA9u: if (util_screenshot_status_ == 2) util_screenshot_status_ = 3; st.set_reg(2u, 0u); return true;
            case 0xF9E0008Cu: util_screenshot_status_ = 0; st.set_reg(2u, 0u); return true;
            case 0xD81957B7u: st.set_reg(2u, static_cast<uint32_t>(util_screenshot_status_)); return true;
        }
    }

    if (std::strcmp(lib, "sceWlanDrv") == 0) {
        if (nid == 0x0C622081u) {  // sceWlanGetEtherAddr(uint8_t mac[6])
            constexpr uint8_t kMac[6] = {0x00u, 0x50u, 0x53u, 0x50u, 0x99u, 0x20u};
            if (a0 != 0u && mem.is_valid_range(a0, 6u)) {
                for (uint32_t i = 0u; i < 6u; ++i) mem.write8(a0 + i, kMac[i]);
            }
            st.set_reg(2u, 0u);
            return true;
        }
        st.set_reg(2u, 0u);
        return true;
    }

    if (std::strcmp(lib, "scePspNpDrm_user") == 0) {
        switch (nid) {
            case 0xA1336091u:  // sceNpDrmSetLicenseeKey(const u8* key)
                if (a0 != 0u && mem.is_valid_range(a0, 16u)) {
                    for (uint32_t i = 0u; i < 16u; ++i) {
                        npdrm_licensee_key_[i] = mem.read8(a0 + i);
                    }
                    npdrm_has_licensee_key_ = true;
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x08D98894u:  // sceNpDrmEdataSetupKey(SceUID fd)
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    (void)init_pgd_on_file(
                        files_[a0],
                        npdrm_has_licensee_key_ ? npdrm_licensee_key_ : nullptr,
                        files_[a0].pgd_base_offset);
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x219EF5CCu:  // sceNpDrmEdataGetDataSize(SceUID fd)
                if (a0 >= 3u && a0 < kMaxOpenFiles && files_[a0].used) {
                    const auto& f = files_[a0];
                    st.set_reg(2u, (f.is_pgd && f.pgd.valid) ? f.pgd.data_size : f.iso_loc.size);
                    return true;
                }
                st.set_reg(2u, 0u);
                return true;
            default:
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "sceNet") == 0 || std::strcmp(lib, "sceNetAdhoc") == 0 ||
        std::strcmp(lib, "sceNetAdhocctl") == 0 || std::strcmp(lib, "sceNetAdhocMatching") == 0) {
        if (std::strcmp(lib, "sceNet") == 0 && nid == 0x0BF0A3AEu) {  // sceNetGetLocalEtherAddr(uint8_t* mac)
            uint8_t mac[6]{0x02u, 0x50u, 0x55u, 0x13u, 0x60u, 0x01u};
            if (adhoc_hub_) {
                std::memcpy(mac, adhoc_hub_->local_mac(), 6u);
            }
            for (uint32_t i = 0u; i < 6u; ++i) {
                (void)mem.write8(a0 + i, mac[i]);
            }
            st.set_reg(2u, 0u);
            return true;
        }
        if (std::strcmp(lib, "sceNetAdhoc") == 0) {
            if (nid == 0x6F92741Bu) {  // sceNetAdhocPdpCreate(mac, port, bufsize, unk)
                for (uint32_t i = 0u; i < 8u; ++i) {
                    if (adhoc_pdp_ports_[i] == 0u) {
                        adhoc_pdp_ports_[i] = (a1 != 0u) ? static_cast<uint16_t>(a1 & 0xFFFFu) : static_cast<uint16_t>(0x3000u + i);
                        st.set_reg(2u, i + 1u);
                        return true;
                    }
                }
                st.set_reg(2u, 0x80410701u);
                return true;
            }
            if (nid == 0x7F27BB5Eu) {  // sceNetAdhocPdpDelete(id, unk)
                if (a0 >= 1u && a0 <= 8u) adhoc_pdp_ports_[a0 - 1u] = 0u;
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xABED3790u) {  // sceNetAdhocPdpSend(id, dstMacAddr, dport, dataAddr, len, timeout, flag)
                if (adhoc_hub_ && a0 >= 1u && a0 <= 8u && adhoc_pdp_ports_[a0 - 1u] != 0u &&
                    t0 > 0u && t0 <= core::AdhocPacket::kMaxPayload) {
                    uint8_t dst_mac[6]{};
                    for (uint32_t i = 0u; i < 6u; ++i) {
                        dst_mac[i] = mem.read8(a1 + i);
                    }
                    uint8_t payload[core::AdhocPacket::kMaxPayload];
                    for (uint32_t i = 0u; i < t0; ++i) {
                        payload[i] = mem.read8(a3 + i);
                    }
                    (void)adhoc_hub_->send_adhoc_packet(dst_mac,
                                                        adhoc_pdp_ports_[a0 - 1u],
                                                        static_cast<uint16_t>(a2 & 0xFFFFu),
                                                        payload,
                                                        t0);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xDFE53E03u) {  // sceNetAdhocPdpRecv(id, srcMacAddr, portAddr, dataAddr, lenAddr, timeout, flag)
                core::AdhocPacket pkt{};
                bool has_pkt = false;
                if (adhoc_pdp_rx_head_ != adhoc_pdp_rx_tail_) {
                    pkt = adhoc_pdp_rx_[adhoc_pdp_rx_head_];
                    adhoc_pdp_rx_head_ = (adhoc_pdp_rx_head_ + 1u) % 16u;
                    has_pkt = true;
                } else if (adhoc_hub_ && adhoc_hub_->pop_adhoc_packet(pkt)) {
                    has_pkt = true;
                }
                if (has_pkt) {
                    uint32_t cap = pkt.len;
                    if (t0 != 0u) {
                        const uint32_t guest_cap = mem.read32(t0);
                        if (guest_cap < cap) cap = guest_cap;
                    }
                    if (a1 != 0u) {
                        for (uint32_t i = 0u; i < 6u; ++i) (void)mem.write8(a1 + i, pkt.src_mac[i]);
                    }
                    if (a2 != 0u) (void)mem.write16(a2, pkt.sport);
                    if (a3 != 0u) {
                        for (uint32_t i = 0u; i < cap; ++i) (void)mem.write8(a3 + i, pkt.data[i]);
                    }
                    if (t0 != 0u) (void)mem.write32(t0, cap);
                    st.set_reg(2u, 0u);
                } else {
                    st.set_reg(2u, 0x80410709u);  // SCE_NET_ADHOC_NO_DATA_AVAILABLE
                }
                return true;
            }
        }
        if (std::strcmp(lib, "sceNetAdhocctl") == 0) {
            if (nid == 0x20B317A0u) {  // sceNetAdhocctlAddHandler(handler, userdata)
                for (uint32_t i = 0u; i < 4u; ++i) {
                    if (!adhoc_ctl_handlers_[i].used) {
                        adhoc_ctl_handlers_[i].used = true;
                        adhoc_ctl_handlers_[i].id = static_cast<int32_t>(i + 1u);
                        adhoc_ctl_handlers_[i].pc = a0;
                        adhoc_ctl_handlers_[i].userdata = a1;
                        adhoc_ctl_handlers_[i].gp = st.reg(28u);
                        adhoc_ctl_handlers_[i].pending_event = (adhoc_ctl_state_ == 1u) ? 1 : -1;
                        st.set_reg(2u, static_cast<uint32_t>(adhoc_ctl_handlers_[i].id));
                        return true;
                    }
                }
                st.set_reg(2u, 0x80410B03u);
                return true;
            }
            if (nid == 0x6402490Bu) {  // sceNetAdhocctlDelHandler(id)
                for (auto& h : adhoc_ctl_handlers_) {
                    if (h.used && h.id == static_cast<int32_t>(a0)) h = AdhocCtlHandler{};
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0x0AD043EDu || nid == 0xEC0635C1u || nid == 0xA5C055CEu || nid == 0x1FF89745u) {
                // Connect / Create / CreateEnterGameMode / JoinEnterGameMode
                std::memset(adhoc_group_name_, 0, sizeof(adhoc_group_name_));
                if (a0 != 0u) {
                    for (uint32_t i = 0u; i < 8u && mem.is_valid_range(a0 + i, 1u); ++i) {
                        const uint8_t ch = mem.read8(a0 + i);
                        adhoc_group_name_[i] = static_cast<char>(ch);
                        if (ch == 0u) break;
                    }
                }
                if (adhoc_hub_) {
                    const char* did = adhoc_hub_->current_room_disc_id()[0] ? adhoc_hub_->current_room_disc_id() : "PSP";
                    const char* ttl = adhoc_hub_->current_room_title()[0] ? adhoc_hub_->current_room_title() : did;
                    if (adhoc_hub_->current_room_id() == 0u) {
                        adhoc_hub_->host_or_join_room(did, ttl, 0u, 4u);
                    }
                }
                adhoc_ctl_state_ = 1u;
                for (auto& h : adhoc_ctl_handlers_) {
                    if (h.used) h.pending_event = 1;  // PSP_ADHOCCTL_EVENT_CONNECT
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0x34401D65u) {  // sceNetAdhocctlDisconnect
                adhoc_ctl_state_ = 0u;
                for (auto& h : adhoc_ctl_handlers_) {
                    if (h.used) h.pending_event = 2;  // PSP_ADHOCCTL_EVENT_DISCONNECT
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0x75ECD386u) {  // sceNetAdhocctlGetState(int* state)
                const uint32_t state = (adhoc_ctl_state_ != 0u || (adhoc_hub_ && adhoc_hub_->current_room_id() != 0u)) ? 1u : 0u;
                if (a0 != 0u) (void)mem.write32(a0, state);
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0x8916C003u) {  // sceNetAdhocctlGetNameByAddr(mac, nickname_out)
                if (a0 != 0u && a1 != 0u && adhoc_hub_) {
                    uint8_t mac[6]{};
                    for (uint32_t i = 0u; i < 6u; ++i) mac[i] = mem.read8(a0 + i);
                    const char* nick = system_nickname_;
                    const auto* peers = adhoc_hub_->peers();
                    for (size_t i = 0u; i < adhoc_hub_->peer_count() && peers; ++i) {
                        if (std::memcmp(peers[i].mac, mac, 6u) == 0 && peers[i].nickname[0] != '\0') {
                            nick = peers[i].nickname;
                            break;
                        }
                    }
                    for (uint32_t i = 0u; i < 128u; ++i) (void)mem.write8(a1 + i, 0u);
                    for (uint32_t i = 0u; i < 24u && nick[i] != '\0'; ++i) {
                        (void)mem.write8(a1 + i, static_cast<uint8_t>(nick[i]));
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xDED9D28Eu) {  // sceNetAdhocctlGetParameter(SceNetAdhocctlParams* params)
                if (a0 != 0u && mem.is_valid_range(a0, 148u)) {
                    for (uint32_t i = 0u; i < 148u; i += 4u) (void)mem.write32(a0 + i, 0u);
                    (void)mem.write32(a0 + 0u, 1u);  // channel 1
                    for (uint32_t i = 0u; i < 8u && adhoc_group_name_[i] != '\0'; ++i) {
                        (void)mem.write8(a0 + 4u + i, static_cast<uint8_t>(adhoc_group_name_[i]));
                    }
                    for (uint32_t i = 0u; i < 24u && system_nickname_[i] != '\0'; ++i) {
                        (void)mem.write8(a0 + 12u + i, static_cast<uint8_t>(system_nickname_[i]));
                    }
                    if (adhoc_hub_) {
                        for (uint32_t m = 0u; m < 6u; ++m) (void)mem.write8(a0 + 140u + m, adhoc_hub_->local_mac()[m]);
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xE162CB14u) {  // GetPeerList(int* buflen, void* buf)
                const size_t n_peers = adhoc_hub_ ? adhoc_hub_->peer_count() : 0u;
                constexpr uint32_t kPeerStructSize = 152u;
                const uint32_t total_bytes = static_cast<uint32_t>(n_peers) * kPeerStructSize;
                if (a1 == 0u) {
                    if (a0 != 0u) (void)mem.write32(a0, total_bytes);
                    st.set_reg(2u, 0u);
                    return true;
                }
                uint32_t avail = total_bytes;
                if (a0 != 0u) avail = mem.read32(a0);
                const uint32_t write_n = (avail / kPeerStructSize < n_peers) ? (avail / kPeerStructSize) : static_cast<uint32_t>(n_peers);
                const auto* peers = adhoc_hub_ ? adhoc_hub_->peers() : nullptr;
                for (uint32_t i = 0u; i < write_n && peers; ++i) {
                    const uint32_t base = a1 + i * kPeerStructSize;
                    for (uint32_t z = 0u; z < kPeerStructSize; z += 4u) (void)mem.write32(base + z, 0u);
                    const uint32_t next_ptr = (i + 1u < write_n) ? (base + kPeerStructSize) : 0u;
                    (void)mem.write32(base + 0u, next_ptr);
                    for (uint32_t c = 0u; c < 24u && peers[i].nickname[c] != '\0'; ++c) {
                        (void)mem.write8(base + 4u + c, static_cast<uint8_t>(peers[i].nickname[c]));
                    }
                    for (uint32_t m = 0u; m < 6u; ++m) {
                        (void)mem.write8(base + 132u + m, peers[i].mac[m]);
                    }
                }
                if (a0 != 0u) (void)mem.write32(a0, write_n * kPeerStructSize);
                st.set_reg(2u, 0u);
                return true;
            }
        }
        if (std::strcmp(lib, "sceNetAdhocMatching") == 0) {
            auto send_match_wire = [&](const uint8_t dst_mac[6], uint8_t msg_type, uint32_t opt_len, uint32_t opt_va) noexcept {
                if (!adhoc_hub_ || !adhoc_matching_.used || adhoc_matching_.port == 0u) return;
                const uint16_t clamped = (opt_va != 0u && opt_len > 0u)
                                             ? static_cast<uint16_t>((opt_len <= 1024u) ? opt_len : 1024u)
                                             : 0u;
                uint8_t buf[8u + 1024u]{};
                buf[0] = 'P';
                buf[1] = '5';
                buf[2] = 'A';
                buf[3] = 'M';
                buf[4] = msg_type;
                buf[5] = static_cast<uint8_t>(adhoc_matching_.mode & 0xFF);
                buf[6] = static_cast<uint8_t>(clamped & 0xFFu);
                buf[7] = static_cast<uint8_t>((clamped >> 8u) & 0xFFu);
                for (uint32_t i = 0u; i < clamped; ++i) buf[8u + i] = mem.read8(opt_va + i);
                (void)adhoc_hub_->send_adhoc_packet(dst_mac, adhoc_matching_.port, adhoc_matching_.port, buf, 8u + clamped);
            };

            if (nid == 0xCA5EDA6Fu) {  // sceNetAdhocMatchingCreate(mode, maxPeers, port, bufSize, hello, ping, init, msg, cb)
                const uint32_t sp = st.reg(29u);
                const uint32_t cb_pc = mem.is_valid_range(sp, 4u) ? mem.read32(sp) : 0u;
                adhoc_matching_ = AdhocMatchingCtx{};
                adhoc_matching_.used = true;
                adhoc_matching_.started = false;
                adhoc_matching_.id = 1;
                adhoc_matching_.mode = static_cast<int32_t>(a0);
                adhoc_matching_.max_peers = (a1 >= 2u && a1 <= 8u) ? static_cast<int32_t>(a1) : 4;
                adhoc_matching_.port = static_cast<uint16_t>(a2 & 0xFFFFu);
                adhoc_matching_.callback_pc = cb_pc;
                adhoc_matching_.gp = st.reg(28u);
                if (adhoc_hub_) {
                    std::memcpy(adhoc_matching_.members[0], adhoc_hub_->local_mac(), 6u);
                    adhoc_matching_.member_count = 1u;
                }
                st.set_reg(2u, static_cast<uint32_t>(adhoc_matching_.id));
                return true;
            }
            if (nid == 0x93EF3843u) {  // sceNetAdhocMatchingStart(id, evPri, evStk, inPri, inStk, optLen, optData)
                const uint32_t opt_len = st.reg(9u);   // $t1 (arg 5)
                const uint32_t opt_va = st.reg(10u);   // $t2 (arg 6)
                adhoc_matching_.started = true;
                adhoc_matching_.last_hello_vblank = 0u;  // broadcast HELLO on next VBlank tick!
                const uint16_t clamped = (opt_va != 0u && opt_len > 0u)
                                             ? static_cast<uint16_t>((opt_len <= sizeof(adhoc_matching_.hello_opt)) ? opt_len : sizeof(adhoc_matching_.hello_opt))
                                             : 0u;
                adhoc_matching_.hello_opt_len = clamped;
                for (uint32_t i = 0u; i < clamped; ++i) adhoc_matching_.hello_opt[i] = mem.read8(opt_va + i);
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0x32B156B3u || nid == 0xF16EAF4Fu) {  // Stop / Delete
                if (adhoc_matching_.started) {
                    static constexpr uint8_t kBcast[6]{0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
                    send_match_wire(kBcast, 7u /*LEFT*/, 0u, 0u);
                }
                adhoc_matching_.started = false;
                if (nid == 0xF16EAF4Fu) adhoc_matching_ = AdhocMatchingCtx{};
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0x5E3D4B79u) {  // sceNetAdhocMatchingSelectTarget(id, targetMac, optLen, optData)
                if (a1 != 0u) {
                    uint8_t tmac[6]{};
                    for (uint32_t i = 0u; i < 6u; ++i) tmac[i] = mem.read8(a1 + i);
                    const bool is_host = (adhoc_matching_.mode == 1);
                    send_match_wire(tmac, is_host ? 3u /*ACCEPT*/ : 2u /*JOIN*/, a2, a3);
                    if (is_host) {
                        bool exists = false;
                        for (uint32_t i = 0u; i < adhoc_matching_.member_count; ++i) {
                            if (std::memcmp(adhoc_matching_.members[i], tmac, 6u) == 0) exists = true;
                        }
                        if (!exists && adhoc_matching_.member_count < 8u) {
                            std::memcpy(adhoc_matching_.members[adhoc_matching_.member_count++], tmac, 6u);
                        }
                        // Defer PSP_ADHOC_MATCHING_EVENT_COMPLETE (7) delivery to next tick so it fires
                        // cleanly even when SelectTarget was called from inside the JOIN callback!
                        if (adhoc_matching_.pending_event_count < 8u) {
                            auto& ev = adhoc_matching_.pending_events[adhoc_matching_.pending_event_count++];
                            ev.event_id = 7u;  // PSP_ADHOC_MATCHING_EVENT_COMPLETE
                            std::memcpy(ev.mac, tmac, 6u);
                        }
                    }
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xEA3C6108u || nid == 0x8F5878ACu) {  // CancelTarget / CancelTargetWithOpt
                if (a1 != 0u) {
                    uint8_t tmac[6]{};
                    for (uint32_t i = 0u; i < 6u; ++i) tmac[i] = mem.read8(a1 + i);
                    send_match_wire(tmac, 4u /*CANCEL*/, (nid == 0x8F5878ACu) ? a2 : 0u, (nid == 0x8F5878ACu) ? a3 : 0u);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xF79472D7u) {  // sceNetAdhocMatchingSendData(id, targetMac, dataLen, data)
                if (a1 != 0u && a2 > 0u && a3 != 0u) {
                    uint8_t tmac[6]{};
                    for (uint32_t i = 0u; i < 6u; ++i) tmac[i] = mem.read8(a1 + i);
                    send_match_wire(tmac, 5u /*DATA*/, a2, a3);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xB58E61B7u) {  // sceNetAdhocMatchingSetHelloOpt(id, optLen, optData)
                const uint16_t clamped = (a2 != 0u && a1 > 0u)
                                             ? static_cast<uint16_t>((a1 <= sizeof(adhoc_matching_.hello_opt)) ? a1 : sizeof(adhoc_matching_.hello_opt))
                                             : 0u;
                adhoc_matching_.hello_opt_len = clamped;
                for (uint32_t i = 0u; i < clamped; ++i) adhoc_matching_.hello_opt[i] = mem.read8(a2 + i);
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xB5D96C2Au) {  // sceNetAdhocMatchingGetHelloOpt(id, optLenPtr, optData)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) {
                    const uint32_t cap = mem.read32(a1);
                    const uint32_t n = (a2 != 0u && cap < adhoc_matching_.hello_opt_len) ? cap : adhoc_matching_.hello_opt_len;
                    if (a2 != 0u) {
                        for (uint32_t i = 0u; i < n; ++i) (void)mem.write8(a2 + i, adhoc_matching_.hello_opt[i]);
                    }
                    (void)mem.write32(a1, n);
                }
                st.set_reg(2u, 0u);
                return true;
            }
            if (nid == 0xC58BCD9Eu) {  // sceNetAdhocMatchingGetMembers(id, buflenPtr, buf)
                constexpr uint32_t kMemberSize = 12u;  // next(4) + mac(6) + pad(2)
                const uint32_t total = adhoc_matching_.member_count * kMemberSize;
                if (a2 == 0u) {
                    if (a1 != 0u) (void)mem.write32(a1, total);
                    st.set_reg(2u, 0u);
                    return true;
                }
                uint32_t avail = total;
                if (a1 != 0u) avail = mem.read32(a1);
                const uint32_t n = (avail / kMemberSize < adhoc_matching_.member_count) ? (avail / kMemberSize) : adhoc_matching_.member_count;
                for (uint32_t i = 0u; i < n; ++i) {
                    const uint32_t base = a2 + i * kMemberSize;
                    (void)mem.write32(base + 0u, (i + 1u < n) ? (base + kMemberSize) : 0u);
                    for (uint32_t m = 0u; m < 6u; ++m) (void)mem.write8(base + 4u + m, adhoc_matching_.members[i][m]);
                    (void)mem.write16(base + 10u, 0u);
                }
                if (a1 != 0u) (void)mem.write32(a1, n * kMemberSize);
                st.set_reg(2u, 0u);
                return true;
            }
        }
        st.set_reg(2u, 0u);
        return true;
    }

    if (std::strcmp(lib, "sceSasCore") == 0) {
        switch (nid) {
            case 0x42778A9Fu:  // __sceSasInit(sas, grain, maxVoices, outputMode, sampleRate)
                sas_.init(a1, a2, a3, t0);
                st.set_reg(2u, 0u);
                return true;
            case 0xA3589D81u:  // __sceSasCore(sas, outBuf)
                sas_.render(mem, a1, false, 0, 0);
                st.set_reg(2u, 0u);
                return true;
            case 0x50A14DFCu:  // __sceSasCoreWithMix(sas, inOutBuf, lvol, rvol)
                sas_.render(mem, a1, true, static_cast<int32_t>(a2), static_cast<int32_t>(a3));
                st.set_reg(2u, 0u);
                return true;
            case 0x99944089u:  // __sceSasSetVoice(sas, voice, vagAddr, size, loopMode)
                sas_.set_voice_vag(a1, a2, a3, t0);
                st.set_reg(2u, 0u);
                return true;
            case 0xE1CD9561u:  // __sceSasSetVoicePCM(sas, voice, pcmAddr, sizeSamples, loopStart)
                sas_.set_voice_pcm(a1, a2, a3, static_cast<int32_t>(t0));
                st.set_reg(2u, 0u);
                return true;
            case 0xB7660A23u:  // __sceSasSetNoise(sas, voice, clock)
                sas_.set_voice_noise(a1, a2);
                st.set_reg(2u, 0u);
                return true;
            case 0xAD84D37Fu:  // __sceSasSetPitch(sas, voice, pitch)
                sas_.set_pitch(a1, a2);
                st.set_reg(2u, 0u);
                return true;
            case 0x440CA7D8u:  // __sceSasSetVolume(sas, voice, l, r, el, er)
                sas_.set_volume(a1,
                                static_cast<int32_t>(a2),
                                static_cast<int32_t>(a3),
                                static_cast<int32_t>(t0),
                                static_cast<int32_t>(t1));
                st.set_reg(2u, 0u);
                return true;
            case 0x019B25EBu:  // __sceSasSetADSR(sas, voice, flag, a, d, s, r)
                sas_.set_adsr(a1, a2, a3, t0, t1, t2);
                st.set_reg(2u, 0u);
                return true;
            case 0x9EC3676Au:  // __sceSasSetADSRmode(sas, voice, flag, am, dm, sm, rm)
                sas_.set_adsr_mode(a1, a2, a3, t0, t1, t2);
                st.set_reg(2u, 0u);
                return true;
            case 0xCBCD4F79u:  // __sceSasSetSimpleADSR(sas, voice, adsr1, adsr2)
                sas_.set_simple_adsr(a1, a2, a3);
                st.set_reg(2u, 0u);
                return true;
            case 0x5F9529F6u:  // __sceSasSetSL(sas, voice, sl)
                sas_.set_sustain_level(a1, a2);
                st.set_reg(2u, 0u);
                return true;
            case 0x76F01ACAu:  // __sceSasSetKeyOn(sas, voice)
                sas_.key_on(a1);
                st.set_reg(2u, 0u);
                return true;
            case 0xA0CF2FA4u:  // __sceSasSetKeyOff(sas, voice)
                sas_.key_off(a1);
                st.set_reg(2u, 0u);
                return true;
            case 0x787D04D5u:  // __sceSasSetPause(sas, voiceBit, setPause)
                sas_.set_pause(a1, a2 != 0u);
                st.set_reg(2u, 0u);
                return true;
            case 0x2C8E6AB3u:  // __sceSasGetPauseFlag(sas)
                st.set_reg(2u, sas_.pause_flags());
                return true;
            case 0x68A46B95u:  // __sceSasGetEndFlag(sas)
                st.set_reg(2u, sas_.end_flags());
                return true;
            case 0x74AE582Au:  // __sceSasGetEnvelopeHeight(sas, voice)
                st.set_reg(2u, static_cast<uint32_t>(sas_.envelope_height(a1)));
                return true;
            case 0x07F58C24u:  // __sceSasGetAllEnvelopeHeights(sas, outPtr)
                sas_.get_all_envelope_heights(mem, a1);
                st.set_reg(2u, 0u);
                return true;
            case 0xD1E0A01Eu:  // __sceSasSetGrain(sas, grain)
                sas_.set_grain(a1);
                st.set_reg(2u, 0u);
                return true;
            case 0xBD11B7C2u:  // __sceSasGetGrain(sas)
                st.set_reg(2u, sas_.grain());
                return true;
            case 0xE855BF76u:  // __sceSasSetOutputmode(sas, mode)
                sas_.set_output_mode(a1);
                st.set_reg(2u, 0u);
                return true;
            case 0xE175EF66u:  // __sceSasGetOutputmode(sas)
                st.set_reg(2u, sas_.output_mode());
                return true;
            default:
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "sceAtrac3plus") == 0) {
        switch (nid) {
            case 0x7A20E7AFu: {  // sceAtracSetDataAndGetID(buf, bufSize)
                const int32_t res = atrac_.set_data_and_get_id(mem, a0, a1, a1);
                st.set_reg(2u, static_cast<uint32_t>(res));
                return true;
            }
            case 0x0E2A73ABu: {  // sceAtracSetData(id, buf, bufSize)
                const int32_t res = atrac_.set_data_and_get_id(mem, a1, a2, a2, static_cast<int32_t>(a0));
                st.set_reg(2u, (res >= 0) ? 0u : static_cast<uint32_t>(res));
                return true;
            }
            case 0x3F6E26B5u: {  // sceAtracSetHalfwayBufferAndGetID(buf, readSize, bufSize)
                const int32_t res = atrac_.set_data_and_get_id(mem, a0, a1, a2);
                st.set_reg(2u, static_cast<uint32_t>(res));
                return true;
            }
            case 0x0FAE370Eu: {  // sceAtracSetHalfwayBuffer(id, buf, readSize, bufSize)
                const int32_t res = atrac_.set_data_and_get_id(mem, a1, a2, a3, static_cast<int32_t>(a0));
                st.set_reg(2u, (res >= 0) ? 0u : static_cast<uint32_t>(res));
                return true;
            }
            case 0x780F88D1u: {  // sceAtracGetAtracID(codecType)
                st.set_reg(2u, static_cast<uint32_t>(atrac_.alloc_id()));
                return true;
            }
            case 0x61EB33F5u: {  // sceAtracReleaseAtracID(id)
                st.set_reg(2u, static_cast<uint32_t>(atrac_.release_id(static_cast<int32_t>(a0))));
                return true;
            }
            case 0x6A8C3CD5u: {  // sceAtracDecodeData(id, out, samples, finish, remain)
                uint32_t samples = 0u;
                uint32_t finish = 0u;
                int32_t remain = 0;
                const uint32_t ret = atrac_.decode_data(mem, static_cast<int32_t>(a0), a1,
                                                        &samples, &finish, &remain);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, samples);
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, finish);
                if (t0 != 0u && mem.is_valid_range(t0, 4u)) mem.write32(t0, static_cast<uint32_t>(remain));
                st.set_reg(2u, ret);
                return true;
            }
            case 0x9AE849A7u: {  // sceAtracGetRemainFrame(id, remain_ptr)
                int32_t remain = -1;
                const uint32_t ret = atrac_.get_remain_frame(static_cast<int32_t>(a0), &remain);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, static_cast<uint32_t>(remain));
                st.set_reg(2u, ret);
                return true;
            }
            case 0x5D268707u: {  // sceAtracGetStreamDataInfo(id, writePtr, writableBytes, readPos)
                uint32_t write_ptr = 0u;
                uint32_t writable = 0u;
                uint32_t read_pos = 0u;
                const uint32_t ret = atrac_.get_stream_data_info(static_cast<int32_t>(a0),
                                                                 &write_ptr, &writable, &read_pos);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, write_ptr);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, writable);
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, read_pos);
                st.set_reg(2u, ret);
                return true;
            }
            case 0x7DB31251u: {  // sceAtracAddStreamData(id, bytesToAdd)
                st.set_reg(2u, atrac_.add_stream_data(static_cast<int32_t>(a0), a1));
                return true;
            }
            case 0x868120B5u: {  // sceAtracSetLoopNum(id, loopNum)
                st.set_reg(2u, atrac_.set_loop_num(static_cast<int32_t>(a0), static_cast<int32_t>(a1)));
                return true;
            }
            case 0xFAA4F89Bu: {  // sceAtracGetLoopStatus(id, loopNum_ptr, loopStatus_ptr)
                int32_t loop_num = 0;
                uint32_t loop_status = 0u;
                const uint32_t ret = atrac_.get_loop_status(static_cast<int32_t>(a0), &loop_num, &loop_status);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, static_cast<uint32_t>(loop_num));
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, loop_status);
                st.set_reg(2u, ret);
                return true;
            }
            case 0xECA32A99u: {  // sceAtracIsSecondBufferNeeded(id)
                st.set_reg(2u, atrac_.is_second_buffer_needed(static_cast<int32_t>(a0)));
                return true;
            }
            case 0x83E85EA0u: {  // sceAtracGetSecondBufferInfo(id, pos_ptr, bytes_ptr)
                uint32_t pos = 0u;
                uint32_t bytes = 0u;
                const uint32_t ret = atrac_.get_second_buffer_info(static_cast<int32_t>(a0), &pos, &bytes);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, pos);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, bytes);
                st.set_reg(2u, ret);
                return true;
            }
            case 0x83BF7AFDu: {  // sceAtracSetSecondBuffer(id, buf, bufSize)
                st.set_reg(2u, atrac_.set_second_buffer(static_cast<int32_t>(a0), a1, a2));
                return true;
            }
            case 0xD6A5F2F7u: {  // sceAtracGetMaxSample(id, out)
                uint32_t val = 2048u;
                const uint32_t ret = atrac_.get_max_sample(static_cast<int32_t>(a0), &val);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, val);
                st.set_reg(2u, ret);
                return true;
            }
            case 0x36FAABFBu: {  // sceAtracGetNextSample(id, out)
                uint32_t val = 2048u;
                const uint32_t ret = atrac_.get_next_sample(static_cast<int32_t>(a0), &val);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, val);
                st.set_reg(2u, ret);
                return true;
            }
            case 0x31668BAAu: {  // sceAtracGetChannel(id, out)
                uint32_t val = 2u;
                const uint32_t ret = atrac_.get_channel(static_cast<int32_t>(a0), &val);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, val);
                st.set_reg(2u, ret);
                return true;
            }
            case 0xB3B5D042u: {  // sceAtracGetOutputChannel(id, out)
                uint32_t val = 2u;
                const uint32_t ret = atrac_.get_output_channel(static_cast<int32_t>(a0), &val);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, val);
                st.set_reg(2u, ret);
                return true;
            }
            case 0xA2BBA8BEu: {  // sceAtracGetSoundSample(id, end, loopStart, loopEnd)
                uint32_t end_s = 0u;
                int32_t loop_s = -1;
                int32_t loop_e = -1;
                const uint32_t ret = atrac_.get_sound_sample(static_cast<int32_t>(a0), &end_s, &loop_s, &loop_e);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, end_s);
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, static_cast<uint32_t>(loop_s));
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, static_cast<uint32_t>(loop_e));
                st.set_reg(2u, ret);
                return true;
            }
            case 0xE23E3A35u: {  // sceAtracGetNextDecodePosition(id, pos)
                uint32_t pos = 0u;
                const uint32_t ret = atrac_.get_next_decode_position(static_cast<int32_t>(a0), &pos);
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, pos);
                st.set_reg(2u, ret);
                return true;
            }
            case 0x644E5607u: {  // sceAtracResetPlayPosition(id, sample, bytesFirst, bytesSecond)
                st.set_reg(2u, atrac_.reset_play_position(mem, static_cast<int32_t>(a0), a1));
                return true;
            }
            default:
                st.set_reg(2u, 0u);
                return true;
        }
    }

    if (std::strcmp(lib, "sceLibFont") == 0) {
        auto write_f32 = [&](uint32_t addr, float v) noexcept {
            uint32_t bits = 0u;
            std::memcpy(&bits, &v, 4u);
            if (mem.is_valid_range(addr, 4u)) mem.write32(addr, bits);
        };
        auto write_font_style = [&](uint32_t base) noexcept {
            if (base == 0u || !mem.is_valid_range(base, 0xA8u)) return;
            for (uint32_t off = 0u; off < 0xA8u; off += 4u) mem.write32(base + off, 0u);
            write_f32(base + 0x00u, 12.0f);   // fontH
            write_f32(base + 0x04u, 12.0f);   // fontV
            write_f32(base + 0x08u, 128.0f);  // fontHRes
            write_f32(base + 0x0Cu, 128.0f);  // fontVRes
            write_f32(base + 0x10u, 1.0f);    // fontWeight
            mem.write16(base + 0x14u, 1u);    // fontFamily (sans-serif)
            mem.write16(base + 0x16u, 1u);    // fontStyle (regular)
            mem.write16(base + 0x18u, 0u);    // fontStyleSub
            mem.write16(base + 0x1Au, 2u);    // fontLanguage (2 = Latin / 1 = Japanese)
            mem.write16(base + 0x1Cu, 1u);    // fontRegion
            mem.write16(base + 0x1Eu, 1u);    // fontCountry
            write_guest_cstr(mem, base + 0x20u, "NewRodin", 64u);   // fontName
            write_guest_cstr(mem, base + 0x60u, "ltn0.pgf", 64u);   // fontFileName
        };
        auto write_font_info = [&](uint32_t base) noexcept {
            if (base == 0u || !mem.is_valid_range(base, 0x108u)) return;
            for (uint32_t off = 0u; off < 0x108u; off += 4u) mem.write32(base + off, 0u);
            // Fixed-point 26.6 metrics (+0x00..+0x27)
            mem.write32(base + 0x00u, 16u << 6);  // maxGlyphWidthI
            mem.write32(base + 0x04u, 16u << 6);  // maxGlyphHeightI
            mem.write32(base + 0x08u, 14u << 6);  // maxGlyphAscenderI
            mem.write32(base + 0x0Cu, 2u << 6);   // maxGlyphDescenderI
            mem.write32(base + 0x10u, 0u);        // maxGlyphLeftXI
            mem.write32(base + 0x14u, 14u << 6);  // maxGlyphBaseYI
            mem.write32(base + 0x18u, 8u << 6);   // minGlyphCenterXI
            mem.write32(base + 0x1Cu, 14u << 6);  // maxGlyphTopYI
            mem.write32(base + 0x20u, 16u << 6);  // maxGlyphAdvanceXI
            mem.write32(base + 0x24u, 16u << 6);  // maxGlyphAdvanceYI
            // Float metrics (+0x28..+0x4F)
            write_f32(base + 0x28u, 16.0f);
            write_f32(base + 0x2Cu, 16.0f);
            write_f32(base + 0x30u, 14.0f);
            write_f32(base + 0x34u, 2.0f);
            write_f32(base + 0x38u, 0.0f);
            write_f32(base + 0x3Cu, 14.0f);
            write_f32(base + 0x40u, 8.0f);
            write_f32(base + 0x44u, 14.0f);
            write_f32(base + 0x48u, 16.0f);
            write_f32(base + 0x4Cu, 16.0f);
            mem.write16(base + 0x50u, 16u);       // maxGlyphWidth
            mem.write16(base + 0x52u, 16u);       // maxGlyphHeight
            mem.write32(base + 0x54u, 256u);      // numChars
            mem.write32(base + 0x58u, 0u);        // numSubChars
            write_font_style(base + 0x5Cu);       // embedded FontStyle (0xA8 bytes)
            mem.write8(base + 0x104u, 4u);        // BPP
        };
        switch (nid) {
            case 0x67F17ED7u:  // sceFontNewLib(params, errOut)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, 0u);
                st.set_reg(2u, static_cast<uint32_t>(next_uid_++));
                return true;
            case 0xA834319Du:  // sceFontOpen(lib, index, mode, errOut)
            case 0xBB8E7FE6u:  // sceFontOpenUserMemory(lib, addr, size, errOut)
            case 0x02D7F94Bu:  // sceFontOpenUserFile(lib, file, mode, errOut)
                if (a3 != 0u && mem.is_valid_range(a3, 4u)) mem.write32(a3, 0u);
                st.set_reg(2u, static_cast<uint32_t>(next_uid_++));
                return true;
            case 0x27F6E642u:  // sceFontGetNumFontList(lib, errOut)
                if (a1 != 0u && mem.is_valid_range(a1, 4u)) mem.write32(a1, 0u);
                st.set_reg(2u, 1u);
                return true;
            case 0xBC75D85Bu:  // sceFontGetFontList(lib, styles, num)
                if (a1 != 0u && a2 > 0u) {
                    write_font_style(a1);
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x099EF33Cu:  // sceFontFindOptimumFont(lib, style, errOut)
            case 0x3AEA8CB6u:  // sceFontFindFont(lib, style, errOut)
                if (a2 != 0u && mem.is_valid_range(a2, 4u)) mem.write32(a2, 0u);
                st.set_reg(2u, 0u);  // Index 0
                return true;
            case 0x0DA7535Eu:  // sceFontGetFontInfo(font, FontInfo* info)
                write_font_info(a1);
                st.set_reg(2u, 0u);
                return true;
            case 0x5333322Du:  // sceFontGetFontInfoByIndexNumber(lib, FontInfo* info, index)
                write_font_info(a1);
                st.set_reg(2u, 0u);
                return true;
            case 0xDCC80C2Fu:  // sceFontGetCharInfo(font, charCode, CharInfo* info)
                if (a2 != 0u && mem.is_valid_range(a2, 0x3Cu)) {
                    for (uint32_t off = 0u; off < 0x3Cu; off += 4u) mem.write32(a2 + off, 0u);
                    mem.write32(a2 + 0x00u, 10u);        // bitmapWidth
                    mem.write32(a2 + 0x04u, 12u);        // bitmapHeight
                    mem.write32(a2 + 0x08u, 1u);         // bitmapLeft
                    mem.write32(a2 + 0x0Cu, 11u);        // bitmapTop
                    mem.write32(a2 + 0x10u, 10u << 6);   // sfp26Width
                    mem.write32(a2 + 0x14u, 12u << 6);   // sfp26Height
                    mem.write32(a2 + 0x18u, 11u << 6);   // sfp26Ascender
                    mem.write32(a2 + 0x1Cu, 2u << 6);    // sfp26Descender
                    mem.write32(a2 + 0x20u, 1u << 6);    // sfp26BearingHX
                    mem.write32(a2 + 0x24u, 11u << 6);   // sfp26BearingHY
                    mem.write32(a2 + 0x30u, 12u << 6);   // sfp26AdvanceH
                    mem.write32(a2 + 0x34u, 14u << 6);   // sfp26AdvanceV
                }
                st.set_reg(2u, 0u);
                return true;
            case 0x2F67356Au:  // sceFontCalcMemorySize
                st.set_reg(2u, 0x40000u);
                return true;
            case 0x472694CDu:  // sceFontPointToPixelH
            case 0x3C4B7E82u:  // sceFontPointToPixelV
            case 0x74B21701u:  // sceFontPixelToPointH
            case 0xF8F0752Eu:  // sceFontPixelToPointV
                st.fpr[0] = st.fpr[12];  // Pass float arg through ($f12 -> $f0)
                st.set_reg(2u, 0u);
                return true;
            default:
                st.set_reg(2u, 0u);
                return true;
        }
    }

    return false;
}

void PspHleKernel::handle_savedata_update(core::PspMemory& mem) noexcept {
    constexpr uint32_t kErrLoadNoData = 0x80110307u;
    constexpr uint32_t kErrSaveWrite = 0x80110381u;
    constexpr uint32_t kErrDeleteNoData = 0x80110347u;
    constexpr uint32_t kErrSizesNoData = 0x801103C7u;
    constexpr uint32_t kSfoMetaSize = 0x504u;  // title[128] + savedataTitle[128] + detail[1024] + parental[4]
    constexpr uint32_t kMaxSaveDataBytes = 4u * 1024u * 1024u;

    const uint32_t p = util_savedata_param_;
    if (p == 0u || !mem.is_valid_range(p, 0x80u)) {
        return;
    }

    const uint32_t param_size = mem.read32(p + 0x00u);
    const uint32_t mode = mem.read32(p + 0x30u);

    auto sanitize_token = [](const char* src, char* dst, size_t cap) noexcept {
        size_t o = 0u;
        for (size_t i = 0u; src[i] != '\0' && o + 1u < cap; ++i) {
            const char c = src[i];
            if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
                continue;
            }
            if (c == '.' && i + 1u < cap && src[i + 1u] == '.') {
                continue;
            }
            dst[o++] = c;
        }
        dst[o] = '\0';
    };

    char raw_game[14]{};
    char raw_save[21]{};
    char raw_file[14]{};
    read_guest_cstr(mem, p + 0x3Cu, raw_game, sizeof(raw_game));
    read_guest_cstr(mem, p + 0x4Cu, raw_save, sizeof(raw_save));
    read_guest_cstr(mem, p + 0x64u, raw_file, sizeof(raw_file));

    char game_name[16]{};
    char save_name[24]{};
    char file_name[16]{};
    sanitize_token(raw_game, game_name, sizeof(game_name));
    if (game_name[0] == '\0') {
        std::snprintf(game_name, sizeof(game_name), "P5PSP0000");
    }
    if (std::strcmp(raw_save, "<>") != 0) {
        sanitize_token(raw_save, save_name, sizeof(save_name));
    }
    sanitize_token(raw_file, file_name, sizeof(file_name));
    if (file_name[0] == '\0') {
        std::snprintf(file_name, sizeof(file_name), "DATA.BIN");
    }

    const uint32_t save_list_va = mem.read32(p + 0x60u);
    const uint32_t data_buf_va = mem.read32(p + 0x74u);
    const uint32_t data_buf_size = mem.read32(p + 0x78u);
    const uint32_t data_size = mem.read32(p + 0x7Cu);

    const char* root = platform::persistent_root_dir();
    char savedata_root[256]{};
    std::snprintf(savedata_root, sizeof(savedata_root), "%s/memstick/PSP/SAVEDATA", root);

    auto build_slot_paths = [&](const char* slot_name,
                                char* out_dir,
                                size_t dir_cap,
                                char* out_data_file,
                                size_t file_cap,
                                char* out_meta_file,
                                size_t meta_cap) noexcept {
        std::snprintf(out_dir, dir_cap, "%s/%s%s", savedata_root, game_name, slot_name);
        std::snprintf(out_data_file, file_cap, "%s/%s", out_dir, file_name);
        std::snprintf(out_meta_file, meta_cap, "%s/PARAM.SFO.meta", out_dir);
    };

    const bool is_load_mode = (mode == 0u || mode == 2u || mode == 4u || mode == 15u || mode == 16u);
    const bool is_save_mode = (mode == 1u || mode == 3u || mode == 5u || mode == 13u || mode == 14u || mode == 17u || mode == 18u);
    const bool is_delete_mode = (mode == 6u || mode == 7u || mode == 9u || mode == 10u || mode == 19u || mode == 20u || mode == 21u);
    // Interactive UI picker modes on PSP:
    // Multi-slot LISTLOAD(2), LISTSAVE(3), LISTDELETE(7), or LOAD(0)/SAVE(1)/DELETE(6)/SINGLELOAD(15)
    // only when the game did not specify a concrete slot (empty/"<>" saveName) or passed saveNameList.
    // Single-slot boot checks (mode 0/1/15 with explicit saveName and no saveNameList) run silently so
    // games like Naruto can probe saves at boot and use their own in-game Load Game menus cleanly.
    const bool is_interactive_ui =
        (mode == 2u || mode == 3u || mode == 7u) ||
        ((mode == 0u || mode == 1u || mode == 6u || mode == 15u) &&
         (save_name[0] == '\0' || save_list_va != 0u));

    auto populate_slot_meta = [&](HleSaveSlotOption& opt, const char* slot_token) noexcept {
        std::snprintf(opt.save_name, sizeof(opt.save_name), "%s", slot_token);
        char d[256]{}, f[256]{}, m[256]{};
        build_slot_paths(slot_token, d, sizeof(d), f, sizeof(f), m, sizeof(m));
        uint64_t fsz = 0u;
        bool is_dir = false;
        opt.exists = platform::file_stat(f, &fsz, &is_dir) && !is_dir;
        opt.size_bytes = opt.exists ? fsz : 0u;
        opt.savedata_title[0] = '\0';
        opt.detail[0] = '\0';
        if (opt.exists) {
            uint8_t meta_buf[0x504]{};
            const size_t mr = platform::read_file_bytes(m, meta_buf, sizeof(meta_buf), nullptr);
            if (mr >= 0x180u) {
                // PARAM.SFO.meta: +0x00 title[128], +0x80 savedataTitle[128], +0x100 detail[1024]
                auto copy_ascii = [](const uint8_t* src, size_t max_in, char* dst, size_t cap) noexcept {
                    size_t o = 0u;
                    for (size_t i = 0u; i < max_in && src[i] != 0u && o + 1u < cap; ++i) {
                        const uint8_t c = src[i];
                        dst[o++] = (c >= 32u && c <= 126u) ? static_cast<char>(c) : ' ';
                    }
                    dst[o] = '\0';
                };
                copy_ascii(meta_buf + 0x80u, 128u, opt.savedata_title, sizeof(opt.savedata_title));
                if (opt.savedata_title[0] == '\0') {
                    copy_ascii(meta_buf + 0x00u, 128u, opt.savedata_title, sizeof(opt.savedata_title));
                }
                copy_ascii(meta_buf + 0x100u, 256u, opt.detail, sizeof(opt.detail));
            }
        }
    };

    // Interactive Save Data Slot Picker (when PS5 overlay callback is attached!)
    if (is_interactive_ui && save_picker_fn_ != nullptr) {
        HleSaveSlotOption options[16]{};
        size_t opt_count = 0u;

        if (save_list_va != 0u) {
            for (uint32_t idx = 0u; idx < 16u; ++idx) {
                const uint32_t ent_va = save_list_va + idx * 20u;
                if (!mem.is_valid_range(ent_va, 20u)) break;
                char raw_ent[21]{};
                read_guest_cstr(mem, ent_va, raw_ent, sizeof(raw_ent));
                if (raw_ent[0] == '\0') break;
                char clean_ent[24]{};
                sanitize_token(raw_ent, clean_ent, sizeof(clean_ent));
                if (clean_ent[0] == '\0') continue;
                populate_slot_meta(options[opt_count++], clean_ent);
            }
        }
        if (opt_count == 0u) {
            // Scan existing SAVEDATA directories matching game_name*
            platform::FileEntry dirs[32];
            const size_t found = platform::list_directory(savedata_root, dirs, 32u);
            const size_t glen = std::strlen(game_name);
            for (size_t i = 0u; i < found && opt_count < 16u; ++i) {
                if (!dirs[i].is_dir || std::strncmp(dirs[i].name, game_name, glen) != 0) continue;
                populate_slot_meta(options[opt_count++], dirs[i].name + glen);
            }
            if (save_name[0] != '\0') {
                bool already = false;
                for (size_t i = 0u; i < opt_count; ++i) {
                    if (std::strcmp(options[i].save_name, save_name) == 0) { already = true; break; }
                }
                if (!already && opt_count < 16u) {
                    populate_slot_meta(options[opt_count++], save_name);
                }
            } else if (opt_count == 0u && is_save_mode) {
                populate_slot_meta(options[opt_count++], "0000");
            }
        }

        // For LISTLOAD / LOAD / DELETE, only show slots that actually exist if any exist
        if (is_load_mode || is_delete_mode) {
            size_t write_i = 0u;
            for (size_t i = 0u; i < opt_count; ++i) {
                if (options[i].exists) {
                    if (write_i != i) options[write_i] = options[i];
                    ++write_i;
                }
            }
            if (write_i > 0u) opt_count = write_i;
        }

        if (opt_count > 0u) {
            size_t selected = 0u;
            if (save_name[0] != '\0') {
                for (size_t i = 0u; i < opt_count; ++i) {
                    if (std::strcmp(options[i].save_name, save_name) == 0) { selected = i; break; }
                }
            }
            const HleSavePickerKind pkind =
                is_save_mode ? HleSavePickerKind::Save : (is_delete_mode ? HleSavePickerKind::Delete : HleSavePickerKind::Load);
            const bool picked = save_picker_fn_(pkind, game_name, options, opt_count, selected, save_picker_user_);
            if (!picked) {
                // User cancelled dialog -> return PSP_UTILITY_DIALOG_RESULT_CANCEL (1) cleanly!
                if (mem.is_valid_range(p + 0x1Cu, 4u)) {
                    mem.write32(p + 0x1Cu, 1u);
                }
                return;
            }
            if (selected < opt_count) {
                std::snprintf(save_name, sizeof(save_name), "%s", options[selected].save_name);
            }
        }
    }

    // Resolve empty / wildcard "<>" saveName from saveNameList when provided (non-interactive / fallback).
    if (save_name[0] == '\0' && save_list_va != 0u) {
        char first_candidate[24]{};
        for (uint32_t idx = 0u; idx < 32u; ++idx) {
            const uint32_t ent_va = save_list_va + idx * 20u;
            if (!mem.is_valid_range(ent_va, 20u)) {
                break;
            }
            char raw_ent[21]{};
            read_guest_cstr(mem, ent_va, raw_ent, sizeof(raw_ent));
            if (raw_ent[0] == '\0') {
                break;
            }
            char clean_ent[24]{};
            sanitize_token(raw_ent, clean_ent, sizeof(clean_ent));
            if (clean_ent[0] == '\0') {
                continue;
            }
            if (first_candidate[0] == '\0') {
                std::snprintf(first_candidate, sizeof(first_candidate), "%s", clean_ent);
            }
            if (is_load_mode || is_delete_mode) {
                char d[256]{}, f[256]{}, m[256]{};
                build_slot_paths(clean_ent, d, sizeof(d), f, sizeof(f), m, sizeof(m));
                if (platform::file_stat(f)) {
                    std::snprintf(save_name, sizeof(save_name), "%s", clean_ent);
                    break;
                }
            } else {
                std::snprintf(save_name, sizeof(save_name), "%s", clean_ent);
                break;
            }
        }
        if (save_name[0] == '\0' && first_candidate[0] != '\0') {
            std::snprintf(save_name, sizeof(save_name), "%s", first_candidate);
        }
    }

    char slot_dir[256]{};
    char data_file[256]{};
    char meta_file[256]{};
    build_slot_paths(save_name, slot_dir, sizeof(slot_dir), data_file, sizeof(data_file), meta_file, sizeof(meta_file));

    auto write_guest_to_host_atomic = [&](const char* host_path, uint32_t guest_va, uint32_t bytes) noexcept -> bool {
        if (bytes == 0u) {
            uint8_t zero = 0u;
            return platform::write_file_atomic(host_path, &zero, 0u);
        }
        if (guest_va == 0u || bytes > kMaxSaveDataBytes) {
            return false;
        }
        const uint8_t* direct = mem.translate(guest_va, bytes);
        if (direct) {
            return platform::write_file_atomic(host_path, direct, bytes);
        }
        auto tmp = platform::allocate_guest_memory(bytes);
        if (!tmp.data) {
            return false;
        }
        auto* dst = static_cast<uint8_t*>(tmp.data);
        for (uint32_t i = 0u; i < bytes; ++i) {
            dst[i] = mem.is_valid_range(guest_va + i, 1u) ? mem.read8(guest_va + i) : 0u;
        }
        const bool ok = platform::write_file_atomic(host_path, dst, bytes);
        platform::free_guest_memory(tmp);
        return ok;
    };

    auto read_host_to_guest = [&](const char* host_path, uint32_t guest_va, uint32_t max_bytes, uint32_t& out_read) noexcept -> bool {
        out_read = 0u;
        uint64_t fsize = 0u;
        bool is_dir = false;
        if (!platform::file_stat(host_path, &fsize, &is_dir) || is_dir) {
            return false;
        }
        const uint32_t to_read = static_cast<uint32_t>(
            std::min<uint64_t>(fsize, std::min<uint32_t>(max_bytes, kMaxSaveDataBytes)));
        if (to_read == 0u) {
            return true;
        }
        if (guest_va == 0u) {
            return false;
        }
        platform::FileStream fs = platform::open_file_stream(host_path);
        if (fs.handle < 0) {
            return false;
        }
        uint8_t buf[2048]{};
        uint32_t done = 0u;
        while (done < to_read) {
            const uint32_t chunk = std::min<uint32_t>(to_read - done, sizeof(buf));
            if (!platform::read_file_stream_at(&fs, done, buf, chunk)) {
                platform::close_file_stream(fs);
                return false;
            }
            if (uint8_t* direct = mem.translate(guest_va + done, chunk)) {
                std::memcpy(direct, buf, chunk);
            } else {
                for (uint32_t i = 0u; i < chunk; ++i) {
                    if (mem.is_valid_range(guest_va + done + i, 1u)) {
                        mem.write8(guest_va + done + i, buf[i]);
                    }
                }
            }
            done += chunk;
        }
        platform::close_file_stream(fs);
        out_read = done;
        return true;
    };

    uint32_t result = 0u;

    if (is_save_mode) {
        (void)platform::make_directory_recursive(slot_dir);
        const uint32_t write_len = (data_buf_size > 0u) ? std::min(data_size, data_buf_size) : data_size;
        if (!write_guest_to_host_atomic(data_file, data_buf_va, write_len)) {
            result = kErrSaveWrite;
        } else {
            if (mem.is_valid_range(p + 0x80u, kSfoMetaSize)) {
                (void)write_guest_to_host_atomic(meta_file, p + 0x80u, kSfoMetaSize);
            }
            // Optional ICON0.PNG at +0x584 (buf, bufSize, size)
            if (param_size >= 0x594u && mem.is_valid_range(p + 0x584u, 12u)) {
                const uint32_t icon_va = mem.read32(p + 0x584u);
                const uint32_t icon_sz = mem.read32(p + 0x58Cu);
                if (icon_va != 0u && icon_sz > 0u && icon_sz <= 512u * 1024u) {
                    char icon_file[256]{};
                    std::snprintf(icon_file, sizeof(icon_file), "%s/ICON0.PNG", slot_dir);
                    (void)write_guest_to_host_atomic(icon_file, icon_va, icon_sz);
                }
            }
            write_guest_cstr(mem, p + 0x4Cu, save_name, 20u);
            char msg[192]{};
            std::snprintf(msg, sizeof(msg), "SaveData SAVE mode=%u %s%s/%s (%u B)", mode, game_name, save_name, file_name, write_len);
            log_line(msg);
        }
    } else if (is_load_mode) {
        uint32_t got = 0u;
        if (!read_host_to_guest(data_file, data_buf_va, data_buf_size, got)) {
            result = kErrLoadNoData;
        } else {
            mem.write32(p + 0x7Cu, got);  // dataSize
            uint32_t meta_got = 0u;
            if (mem.is_valid_range(p + 0x80u, kSfoMetaSize)) {
                (void)read_host_to_guest(meta_file, p + 0x80u, kSfoMetaSize, meta_got);
            }
            write_guest_cstr(mem, p + 0x4Cu, save_name, 20u);
            char msg[192]{};
            std::snprintf(msg, sizeof(msg), "SaveData LOAD mode=%u %s%s/%s (%u B)", mode, game_name, save_name, file_name, got);
            log_line(msg);
        }
    } else if (is_delete_mode) {
        const bool existed = platform::delete_file(data_file);
        if (mode != 19u && mode != 20u) {  // Full slot delete also removes meta/icon/dir
            (void)platform::delete_file(meta_file);
            char icon_file[256]{};
            std::snprintf(icon_file, sizeof(icon_file), "%s/ICON0.PNG", slot_dir);
            (void)platform::delete_file(icon_file);
            (void)platform::remove_directory(slot_dir);
        }
        result = existed ? 0u : kErrDeleteNoData;
    } else if (mode == 8u || mode == 22u) {  // SIZES / GETSIZE
        if (param_size >= 0x5D4u && mem.is_valid_range(p + 0x5D0u, 4u)) {
            const uint32_t ms_free_va = mem.read32(p + 0x5D0u);
            if (ms_free_va != 0u && mem.is_valid_range(ms_free_va, 20u)) {
                mem.write32(ms_free_va + 0x00u, 32768u);    // clusterSize
                mem.write32(ms_free_va + 0x04u, 4096u);     // freeClusters (128 MiB)
                mem.write32(ms_free_va + 0x08u, 131072u);   // freeSpaceKB
                write_guest_cstr(mem, ms_free_va + 0x0Cu, "128 MB", 8u);
            }
        }
        uint64_t fsize = 0u;
        bool is_dir = false;
        const bool exists = platform::file_stat(data_file, &fsize, &is_dir) && !is_dir;
        if (param_size >= 0x5D8u && mem.is_valid_range(p + 0x5D4u, 4u)) {
            const uint32_t ms_data_va = mem.read32(p + 0x5D4u);
            if (ms_data_va != 0u && mem.is_valid_range(ms_data_va + 0x24u, 20u)) {
                const uint32_t kb = exists ? static_cast<uint32_t>((fsize + 1023u) / 1024u) : 0u;
                const uint32_t cl = exists ? static_cast<uint32_t>((fsize + 32767u) / 32768u) : 0u;
                mem.write32(ms_data_va + 0x24u, cl);
                mem.write32(ms_data_va + 0x28u, kb);
            }
        }
        if (param_size >= 0x5DCu && mem.is_valid_range(p + 0x5D8u, 4u)) {
            const uint32_t util_data_va = mem.read32(p + 0x5D8u);
            if (util_data_va != 0u && mem.is_valid_range(util_data_va, 24u)) {
                mem.write32(util_data_va + 0x00u, 4u);    // usedClusters
                mem.write32(util_data_va + 0x04u, 128u);  // usedSpaceKB
                write_guest_cstr(mem, util_data_va + 0x08u, "128 KB", 8u);
            }
        }
        result = (mode == 22u && !exists) ? kErrSizesNoData : 0u;
    } else if (mode == 11u) {  // LIST (enumerate save slots matching gameName)
        if (param_size >= 0x5F8u && mem.is_valid_range(p + 0x5F4u, 4u)) {
            const uint32_t id_list_va = mem.read32(p + 0x5F4u);
            if (id_list_va != 0u && mem.is_valid_range(id_list_va, 12u)) {
                const uint32_t max_cnt = mem.read32(id_list_va + 0x00u);
                const uint32_t entries_va = mem.read32(id_list_va + 0x08u);
                platform::FileEntry dirs[32];
                const size_t found = platform::list_directory(savedata_root, dirs, 32u);
                const size_t glen = std::strlen(game_name);
                uint32_t out_cnt = 0u;
                for (size_t i = 0u; i < found && out_cnt < max_cnt; ++i) {
                    if (!dirs[i].is_dir || std::strncmp(dirs[i].name, game_name, glen) != 0) {
                        continue;
                    }
                    if (entries_va != 0u) {
                        // PspUtilitySavedataIdListEntry is 0x4C bytes (st_mode@0, ctime@4, atime@14, mtime@24, name[20]@34)
                        const uint32_t ev = entries_va + out_cnt * 0x4Cu;
                        if (mem.is_valid_range(ev, 0x4Cu)) {
                            for (uint32_t o = 0u; o < 0x4Cu; o += 4u) mem.write32(ev + o, 0u);
                            mem.write32(ev + 0x00u, 0x11FFu);
                            for (uint32_t dt_off : {0x04u, 0x14u, 0x24u}) {
                                mem.write16(ev + dt_off + 0u, 2026u);
                                mem.write16(ev + dt_off + 2u, 12u);
                                mem.write16(ev + dt_off + 4u, 6u);
                                mem.write16(ev + dt_off + 6u, 12u);
                                mem.write16(ev + dt_off + 8u, 0u);
                                mem.write16(ev + dt_off + 10u, 0u);
                            }
                            write_guest_cstr(mem, ev + 0x34u, dirs[i].name + glen, 20u);
                        }
                    }
                    ++out_cnt;
                }
                mem.write32(id_list_va + 0x04u, out_cnt);
            }
        }
        result = 0u;
    } else if (mode == 12u) {  // FILES (list files inside a save slot)
        bool is_dir = false;
        if (!platform::file_stat(slot_dir, nullptr, &is_dir) || !is_dir) {
            result = kErrLoadNoData;
        } else {
            if (param_size >= 0x5FCu && mem.is_valid_range(p + 0x5F8u, 4u)) {
                const uint32_t fl_va = mem.read32(p + 0x5F8u);
                if (fl_va != 0u && mem.is_valid_range(fl_va, 36u)) {
                    const uint32_t max_sec = mem.read32(fl_va + 0x00u);
                    const uint32_t sec_va = mem.read32(fl_va + 0x18u);
                    platform::FileEntry files[32];
                    const size_t found = platform::list_directory(slot_dir, files, 32u);
                    uint32_t out_cnt = 0u;
                    for (size_t i = 0u; i < found && out_cnt < max_sec; ++i) {
                        if (files[i].is_dir || std::strcmp(files[i].name, "PARAM.SFO.meta") == 0) {
                            continue;
                        }
                        if (sec_va != 0u) {
                            // PspUtilitySavedataFileListEntry is 0x50 bytes: mode@0, pad@4, size64@8, name[16]@0x40
                            const uint32_t ev = sec_va + out_cnt * 0x50u;
                            if (mem.is_valid_range(ev, 0x50u)) {
                                for (uint32_t o = 0u; o < 0x50u; o += 4u) mem.write32(ev + o, 0u);
                                uint64_t fsz = 0u;
                                (void)platform::file_stat(files[i].full_path, &fsz);
                                mem.write32(ev + 0x00u, 0x21FFu);
                                mem.write32(ev + 0x08u, static_cast<uint32_t>(fsz & 0xFFFFFFFFULL));
                                mem.write32(ev + 0x0Cu, static_cast<uint32_t>(fsz >> 32));
                                for (uint32_t dt_off : {0x10u, 0x20u, 0x30u}) {
                                    mem.write16(ev + dt_off + 0u, 2026u);
                                    mem.write16(ev + dt_off + 2u, 12u);
                                    mem.write16(ev + dt_off + 4u, 6u);
                                    mem.write16(ev + dt_off + 6u, 12u);
                                }
                                write_guest_cstr(mem, ev + 0x40u, files[i].name, 16u);
                            }
                        }
                        ++out_cnt;
                    }
                    mem.write32(fl_va + 0x0Cu, out_cnt);
                    mem.write32(fl_va + 0x10u, 0u);
                    mem.write32(fl_va + 0x14u, 0u);
                }
            }
            result = 0u;
        }
    }

    mem.write32(p + 0x1Cu, result);  // pspUtilityDialogCommon::result
}

bool PspHleKernel::capture_snapshot(core::AllegrexCpu& cpu, void* out_bytes, size_t out_cap) noexcept {
    if (!out_bytes || out_cap < sizeof(PspHleKernel)) {
        return false;
    }
    ge_.wait_hd_idle();
    save_current_thread(cpu.state());

    std::memcpy(out_bytes, static_cast<const void*>(this), sizeof(PspHleKernel));
    auto* snap = static_cast<PspHleKernel*>(out_bytes);
    snap->log_fn_ = nullptr;
    snap->log_user_ = nullptr;
    snap->disc_iso_ = nullptr;
    snap->active_cpu_ = nullptr;
    snap->ge_.clear_runtime_bindings();
    for (auto& f : snap->files_) {
        f.host_fs.handle = -1;
    }
    return true;
}

bool PspHleKernel::restore_snapshot(core::PspMemory& mem,
                                    core::AllegrexCpu& cpu,
                                    const void* in_bytes,
                                    size_t in_size) noexcept {
    if (!in_bytes || in_size != sizeof(PspHleKernel)) {
        return false;
    }
    ge_.wait_hd_idle();

    const HleLogFn saved_log_fn = log_fn_;
    void* const saved_log_user = log_user_;
    core::IsoImage* const saved_iso = disc_iso_;
    core::AdhocHubClient* const saved_hub = adhoc_hub_;
    const HleOskPromptFn saved_osk_fn = osk_prompt_fn_;
    void* const saved_osk_user = osk_prompt_user_;
    const HleSavePickerFn saved_save_fn = save_picker_fn_;
    void* const saved_save_user = save_picker_user_;
    char saved_nick[24]{};
    std::memcpy(saved_nick, system_nickname_, sizeof(saved_nick));
    const AudioFilterMode saved_audio_filter = audio_filter_mode_;
    const auto saved_ge = ge_.get_runtime_bindings();

    for (auto& f : files_) {
        if (f.used && f.is_host_file && f.host_fs.handle >= 0) {
            platform::close_file_stream(f.host_fs);
        }
    }

    std::memcpy(static_cast<void*>(this), in_bytes, sizeof(PspHleKernel));

    log_fn_ = saved_log_fn;
    log_user_ = saved_log_user;
    disc_iso_ = saved_iso;
    adhoc_hub_ = saved_hub;
    osk_prompt_fn_ = saved_osk_fn;
    osk_prompt_user_ = saved_osk_user;
    save_picker_fn_ = saved_save_fn;
    save_picker_user_ = saved_save_user;
    std::memcpy(system_nickname_, saved_nick, sizeof(saved_nick));
    audio_filter_mode_ = saved_audio_filter;
    active_cpu_ = &cpu;
    ge_.restore_runtime_bindings(saved_ge);

    for (auto& f : files_) {
        f.host_fs.handle = -1;
        if (f.used && f.is_host_file && f.host_path[0] != '\0') {
            f.host_fs = platform::open_rw_file_stream(f.host_path, f.host_open_flags);
        }
    }

    (void)mem;
    cpu.invalidate_code_cache();
    platform::clear_audio_queue();
    return true;
}

}  // namespace p5psp::hle