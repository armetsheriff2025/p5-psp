#pragma once

#include <cstdint>

#include "core/cpu/cpu_state.hpp"
#include "core/memory/psp_memory.hpp"

namespace p5psp::core {

/// Callback invoked when Allegrex executes a MIPS SYSCALL instruction.
using SyscallCallback = void (*)(AllegrexState& state, PspMemory& mem, uint32_t code, void* user_data);

/// Clean-room Allegrex (MIPS32r2 + FPU + VFPU) interpreter.
class AllegrexCpu {
public:
    explicit AllegrexCpu(PspMemory& memory);
    ~AllegrexCpu();

    AllegrexCpu(const AllegrexCpu&) = delete;
    AllegrexCpu& operator=(const AllegrexCpu&) = delete;

    void reset(uint32_t entry_pc = 0x08800000u) noexcept;
    void set_syscall_handler(SyscallCallback cb, void* user_data = nullptr) noexcept;

    /// Invalidate all pre-decoded instruction blocks (call after loading code or I-cache flush).
    void invalidate_code_cache() noexcept;

    /// Execute one Allegrex instruction (honoring MIPS branch delay slots).
    bool step();

    /// Execute up to max_cycles via Fastmem + pre-decoded threaded block cache, stopping early if
    /// halted or if (*stop_flag) becomes true after a syscall. Returns exact cycles executed.
    uint32_t run_slice(uint32_t max_cycles, const bool* stop_flag = nullptr);

    /// Run up to max_cycles instructions or until halted.
    uint64_t run(uint64_t max_cycles);

    [[nodiscard]] AllegrexState& state() noexcept { return state_; }
    [[nodiscard]] const AllegrexState& state() const noexcept { return state_; }
    [[nodiscard]] uint64_t compiled_block_count() const noexcept { return compiled_blocks_; }

private:
    struct CodeBlock;

    void ensure_code_cache() noexcept;
    CodeBlock* get_or_decode_block(uint32_t pc) noexcept;
    void schedule_branch(uint32_t target) noexcept;
    void exec_special(uint32_t instr);
    void exec_regimm(uint32_t instr, bool& skip_delay_slot);
    void exec_special3(uint32_t instr);
    void exec_cop0(uint32_t instr, bool& skip_step_advance);
    void exec_cop1(uint32_t instr, bool& skip_delay_slot);

    // Implemented in vfpu.cpp
    void exec_cop2(uint32_t instr, bool& skip_delay_slot);
    void exec_vfpu_ldst(uint32_t instr);
    void exec_vfpu0(uint32_t instr);
    void exec_vfpu1(uint32_t instr);
    void exec_vfpu3(uint32_t instr);
    void exec_vfpu4(uint32_t instr);
    void exec_vfpu5(uint32_t instr);
    void exec_vfpu6(uint32_t instr);

    PspMemory& memory_;
    AllegrexState state_{};
    SyscallCallback syscall_cb_ = nullptr;
    void* syscall_user_data_ = nullptr;
    platform::GuestMemoryBlock code_cache_mem_{};
    CodeBlock* code_cache_ = nullptr;
    uint64_t compiled_blocks_ = 0u;
    uint32_t cache_evict_tick_ = 0u;
};

}  // namespace p5psp::core