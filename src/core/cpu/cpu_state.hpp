#pragma once

#include <array>
#include <bit>
#include <cstdint>

namespace p5psp::core {

/// Full architectural register state of the PSP Allegrex (MIPS32r2 + FPU + VFPU).
struct AllegrexState {
    std::array<uint32_t, 32> gpr{};
    uint32_t pc = 0x08800000u;
    uint32_t next_pc = 0x08800004u;
    uint32_t hi = 0;
    uint32_t lo = 0;

    // COP1 single-precision FPU bank & control register.
    std::array<uint32_t, 32> fpr{};
    uint32_t fcr31 = 0;

    // COP0 system control registers.
    std::array<uint32_t, 32> cop0{};

    // COP2 VFPU: 128 32-bit single-precision registers (8 4x4 matrices) + control bank.
    // vfpu_ctrl[0]=SPFX, [1]=TPFX, [2]=DPFX, [3]=CC, [4]=INF4, ...
    std::array<uint32_t, 128> vpr{};
    std::array<uint32_t, 16> vfpu_ctrl{};
    bool vfpu_spfx_active = false;
    bool vfpu_tpfx_active = false;
    bool vfpu_dpfx_active = false;

    bool in_delay_slot = false;
    bool branch_pending = false;
    uint32_t branch_target = 0;
    bool halted = false;
    uint64_t cycles = 0;
    uint32_t last_break_code = 0;

    void reset(uint32_t entry_pc = 0x08800000u) noexcept {
        gpr.fill(0);
        fpr.fill(0);
        cop0.fill(0);
        vpr.fill(0);
        vfpu_ctrl.fill(0);
        vfpu_ctrl[8u] = 0x3F800001u;
        vfpu_ctrl[9u] = 0x6C078965u;
        vfpu_ctrl[10u] = 0x5D588B65u;
        vfpu_ctrl[11u] = 0x00269EC3u;
        vfpu_spfx_active = false;
        vfpu_tpfx_active = false;
        vfpu_dpfx_active = false;
        pc = entry_pc;
        next_pc = entry_pc + 4u;
        hi = 0;
        lo = 0;
        fcr31 = 0;
        in_delay_slot = false;
        branch_pending = false;
        branch_target = 0;
        halted = false;
        cycles = 0;
        last_break_code = 0;
    }

    [[nodiscard]] uint32_t reg(uint32_t index) const noexcept {
        return index == 0 ? 0u : gpr[index & 31u];
    }

    void set_reg(uint32_t index, uint32_t value) noexcept {
        const uint32_t idx = index & 31u;
        if (idx != 0) {
            gpr[idx] = value;
        }
    }

    [[nodiscard]] float fpr_f(uint32_t index) const noexcept {
        return std::bit_cast<float>(fpr[index & 31u]);
    }

    void set_fpr_f(uint32_t index, float value) noexcept {
        fpr[index & 31u] = std::bit_cast<uint32_t>(value);
    }

    [[nodiscard]] bool cop1_cc() const noexcept {
        return (fcr31 & 0x00800000u) != 0u;
    }

    void set_cop1_cc(bool value) noexcept {
        if (value) {
            fcr31 |= 0x00800000u;
        } else {
            fcr31 &= ~0x00800000u;
        }
    }

    [[nodiscard]] float vpr_f(uint32_t index) const noexcept {
        return std::bit_cast<float>(vpr[index & 127u]);
    }

    void set_vpr_f(uint32_t index, float value) noexcept {
        vpr[index & 127u] = std::bit_cast<uint32_t>(value);
    }

    void clear_vfpu_prefixes() noexcept {
        vfpu_spfx_active = false;
        vfpu_tpfx_active = false;
        vfpu_dpfx_active = false;
    }
};

}  // namespace p5psp::core