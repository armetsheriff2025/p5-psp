#include "core/cpu/allegrex.hpp"
#include "core/cpu/float_math.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>

namespace p5psp::core {

namespace {

constexpr size_t kBlockCacheSets = 8192u;
constexpr size_t kBlockCacheWays = 4u;
constexpr size_t kBlockCacheSlots = kBlockCacheSets * kBlockCacheWays;
constexpr size_t kBlockCacheSetMask = kBlockCacheSets - 1u;
constexpr size_t kMaxBlockOps = 64u;
constexpr uint32_t kInvalidBlockPc = 0xFFFFFFFFu;

enum class MicroOp : uint8_t {
    Nop = 0,
    // Immediate ALU (rd != 0 guaranteed by decoder)
    Addiu,
    Slti,
    Sltiu,
    Andi,
    Ori,
    Xori,
    Lui,
    // Register ALU (rd != 0 guaranteed by decoder)
    Addu,
    Subu,
    And,
    Or,
    Xor,
    Nor,
    Slt,
    Sltu,
    Sll,
    Srl,
    Sra,
    Rotr,
    Sllv,
    Srlv,
    Rotrv,
    Srav,
    Movz,
    Movn,
    Min,
    Max,
    Clz,
    Clo,
    // SPECIAL3 bit/byte ops
    Ext,
    Ins,
    Seb,
    Seh,
    Wsbh,
    Wsbw,
    Bitrev,
    // Multiply / Divide / HI / LO
    Mult,
    Multu,
    Div,
    Divu,
    Mfhi,
    Mthi,
    Mflo,
    Mtlo,
    // Fastmem Loads & Stores (rd != 0 guaranteed for integer loads)
    Lw,
    Sw,
    Lb,
    Lbu,
    Lh,
    Lhu,
    Sb,
    Sh,
    Lwc1,
    Swc1,
    // Inline COP1 FPU & VFPU Ops (keep 3D math blocks intact without falling back to step())
    FpuMfc1,
    FpuMtc1,
    FpuCfc1,
    FpuCtc1,
    FpuAddS,
    FpuSubS,
    FpuMulS,
    FpuDivS,
    FpuSqrtS,
    FpuAbsS,
    FpuMovS,
    FpuNegS,
    FpuRoundWS,
    FpuTruncWS,
    FpuCeilWS,
    FpuFloorWS,
    FpuCvtWS,
    FpuCvtSW,
    FpuCmpS,
    LvS,
    SvS,
    VfpuOp,
    // General Peephole Fused Loop Ops
    SwAddiu,      // sw rt, 0(rs); addiu rs, rs, imm (rs != rt)
    LwAddiu,      // lw rd, 0(rs); addiu rs, rs, imm (rs != rd)
    WordFillLoop, // [sw rt, 0(rs); addiu rs, rs, 4; bne rs, rd, start_pc; nop] (rd = end_reg)
    // Fused-NOP Self-Loop & Branch Terminators (end block directly)
    BneSelfLoop,
    BeqSelfLoop,
    BeqNop,
    BneNop,
    BlezNop,
    BgtzNop,
    BltzNop,
    BgezNop,
    Bc1fNop,
    Bc1tNop,
    JumpNop,
    JalNop,
    JrNop,
    JrSyscall,
    // General Delay-Slot Branches (latch next_pc, execute 1 delay-slot op, then EndDelaySlot*)
    BeqDs,
    BneDs,
    BlezDs,
    BgtzDs,
    BltzDs,
    BgezDs,
    Bc1fDs,
    Bc1tDs,
    BeqlDs,
    BnelDs,
    BlezlDs,
    BgtzlDs,
    BltzlDs,
    BgezlDs,
    Bc1flDs,
    Bc1tlDs,
    JumpDs,
    JalDs,
    JrDs,
    JalrDs,
    // Block Epilogues
    EndDelaySlotBranch,
    EndDelaySlotTaken,
    EndDelaySlotIndirect,
    EndFallthrough,
};

struct DecodedOp {
    MicroOp op = MicroOp::Nop;
    uint8_t rd = 0u;
    uint8_t rs = 0u;
    uint8_t rt = 0u;
    uint32_t imm = 0u;
};
static_assert(sizeof(DecodedOp) == 8u, "DecodedOp must stay compact (8 bytes)");

[[nodiscard]] constexpr uint32_t op_field(uint32_t instr) noexcept { return (instr >> 26) & 0x3Fu; }
[[nodiscard]] constexpr uint32_t rs_field(uint32_t instr) noexcept { return (instr >> 21) & 0x1Fu; }
[[nodiscard]] constexpr uint32_t rt_field(uint32_t instr) noexcept { return (instr >> 16) & 0x1Fu; }
[[nodiscard]] constexpr uint32_t rd_field(uint32_t instr) noexcept { return (instr >> 11) & 0x1Fu; }
[[nodiscard]] constexpr uint32_t sa_field(uint32_t instr) noexcept { return (instr >> 6) & 0x1Fu; }
[[nodiscard]] constexpr uint32_t funct_field(uint32_t instr) noexcept { return instr & 0x3Fu; }
[[nodiscard]] constexpr uint32_t uimm16(uint32_t instr) noexcept { return instr & 0xFFFFu; }
[[nodiscard]] constexpr int32_t simm16(uint32_t instr) noexcept {
    return static_cast<int32_t>(static_cast<int16_t>(instr & 0xFFFFu));
}

[[nodiscard]] constexpr uint32_t bit_reverse32(uint32_t v) noexcept {
    v = ((v & 0x55555555u) << 1) | ((v >> 1) & 0x55555555u);
    v = ((v & 0x33333333u) << 2) | ((v >> 2) & 0x33333333u);
    v = ((v & 0x0F0F0F0Fu) << 4) | ((v >> 4) & 0x0F0F0F0Fu);
    v = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
    return (v << 16) | (v >> 16);
}

[[nodiscard]] constexpr uint32_t swap_bytes_halfwords(uint32_t v) noexcept {
    return ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
}

[[nodiscard]] constexpr uint32_t swap_bytes_word(uint32_t v) noexcept {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

[[nodiscard]] constexpr int64_t hi_lo_signed(uint32_t hi, uint32_t lo) noexcept {
    const uint64_t raw = (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
    return static_cast<int64_t>(raw);
}

[[nodiscard]] constexpr uint64_t hi_lo_unsigned(uint32_t hi, uint32_t lo) noexcept {
    return (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
}

[[nodiscard]] constexpr size_t block_cache_set(uint32_t pc) noexcept {
    // Multiplicative Fibonacci hash eliminates stride collisions across large (.text > 2 MB) binaries.
    return (((pc >> 2) * 2654435761u) >> 19) & kBlockCacheSetMask;
}

}  // namespace

struct AllegrexCpu::CodeBlock {
    uint32_t start_pc = kInvalidBlockPc;
    uint32_t first_word = 0u;
    uint32_t end_pc = 0u;
    uint32_t generation = 0u;
    uint16_t op_count = 0u;
    uint16_t full_cycles = 0u;
    uint32_t link_taken_gen = 0u;
    uint32_t link_fallthrough_gen = 0u;
    CodeBlock* link_taken = nullptr;
    CodeBlock* link_fallthrough = nullptr;
    DecodedOp ops[kMaxBlockOps]{};
};

AllegrexCpu::AllegrexCpu(PspMemory& memory) : memory_(memory) {
    state_.reset();
}

AllegrexCpu::~AllegrexCpu() {
    code_cache_ = nullptr;
    platform::free_guest_memory(code_cache_mem_);
}

void AllegrexCpu::reset(uint32_t entry_pc) noexcept {
    state_.reset(entry_pc);
    invalidate_code_cache();
}

void AllegrexCpu::ensure_code_cache() noexcept {
    if (code_cache_ != nullptr) {
        return;
    }
    code_cache_mem_ = platform::allocate_guest_memory(kBlockCacheSlots * sizeof(CodeBlock));
    code_cache_ = static_cast<CodeBlock*>(code_cache_mem_.data);
    if (code_cache_) {
        for (size_t i = 0u; i < kBlockCacheSlots; ++i) {
            code_cache_[i].start_pc = kInvalidBlockPc;
            code_cache_[i].generation = 1u;
        }
    }
}

void AllegrexCpu::invalidate_code_cache() noexcept {
    if (!code_cache_) {
        return;
    }
    for (size_t i = 0u; i < kBlockCacheSlots; ++i) {
        code_cache_[i].start_pc = kInvalidBlockPc;
        uint32_t g = code_cache_[i].generation + 1u;
        code_cache_[i].generation = (g == 0u) ? 1u : g;
        code_cache_[i].link_taken = nullptr;
        code_cache_[i].link_fallthrough = nullptr;
        code_cache_[i].link_taken_gen = 0u;
        code_cache_[i].link_fallthrough_gen = 0u;
    }
}

void AllegrexCpu::set_syscall_handler(SyscallCallback cb, void* user_data) noexcept {
    syscall_cb_ = cb;
    syscall_user_data_ = user_data;
}

void AllegrexCpu::schedule_branch(uint32_t target) noexcept {
    state_.branch_pending = true;
    state_.branch_target = target;
}

bool AllegrexCpu::step() {
    if (state_.halted) {
        return false;
    }

    const uint32_t cur_pc = state_.pc;
    const uint32_t instr = memory_.fast_read32(cur_pc);

    // Default sequential advance; branch instructions overwrite branch_target for the slot after next.
    const bool executing_delay_slot = state_.branch_pending;
    const uint32_t resolved_target = state_.branch_target;
    state_.branch_pending = false;
    state_.in_delay_slot = executing_delay_slot;

    const uint32_t rs = rs_field(instr);
    const uint32_t rt = rt_field(instr);
    const uint32_t imm_u = uimm16(instr);
    const int32_t imm_s = simm16(instr);
    const uint32_t branch_addr = cur_pc + 4u + static_cast<uint32_t>(imm_s << 2);

    bool skip_delay_slot = false;
    bool skip_step_advance = false;

    switch (op_field(instr)) {
        case 0x00u:  // SPECIAL
            exec_special(instr);
            break;
        case 0x01u:  // REGIMM
            exec_regimm(instr, skip_delay_slot);
            break;
        case 0x02u:  // J
            schedule_branch((cur_pc & 0xF0000000u) | ((instr & 0x03FFFFFFu) << 2));
            break;
        case 0x03u:  // JAL
            state_.set_reg(31u, cur_pc + 8u);
            schedule_branch((cur_pc & 0xF0000000u) | ((instr & 0x03FFFFFFu) << 2));
            break;
        case 0x04u:  // BEQ
            if (state_.reg(rs) == state_.reg(rt)) {
                schedule_branch(branch_addr);
            }
            break;
        case 0x05u:  // BNE
            if (state_.reg(rs) != state_.reg(rt)) {
                schedule_branch(branch_addr);
            }
            break;
        case 0x06u:  // BLEZ
            if (static_cast<int32_t>(state_.reg(rs)) <= 0) {
                schedule_branch(branch_addr);
            }
            break;
        case 0x07u:  // BGTZ
            if (static_cast<int32_t>(state_.reg(rs)) > 0) {
                schedule_branch(branch_addr);
            }
            break;
        case 0x08u:  // ADDI
        case 0x09u:  // ADDIU
            state_.set_reg(rt, state_.reg(rs) + static_cast<uint32_t>(imm_s));
            break;
        case 0x0Au:  // SLTI
            state_.set_reg(rt, static_cast<int32_t>(state_.reg(rs)) < imm_s ? 1u : 0u);
            break;
        case 0x0Bu:  // SLTIU
            state_.set_reg(rt, state_.reg(rs) < static_cast<uint32_t>(imm_s) ? 1u : 0u);
            break;
        case 0x0Cu:  // ANDI
            state_.set_reg(rt, state_.reg(rs) & imm_u);
            break;
        case 0x0Du:  // ORI
            state_.set_reg(rt, state_.reg(rs) | imm_u);
            break;
        case 0x0Eu:  // XORI
            state_.set_reg(rt, state_.reg(rs) ^ imm_u);
            break;
        case 0x0Fu:  // LUI
            state_.set_reg(rt, imm_u << 16);
            break;
        case 0x10u:  // COP0
            exec_cop0(instr, skip_step_advance);
            break;
        case 0x11u:  // COP1 (FPU)
            exec_cop1(instr, skip_delay_slot);
            break;
        case 0x12u:  // COP2 (VFPU moves & branches)
            exec_cop2(instr, skip_delay_slot);
            break;
        case 0x14u:  // BEQL
            if (state_.reg(rs) == state_.reg(rt)) {
                schedule_branch(branch_addr);
            } else {
                skip_delay_slot = true;
            }
            break;
        case 0x15u:  // BNEL
            if (state_.reg(rs) != state_.reg(rt)) {
                schedule_branch(branch_addr);
            } else {
                skip_delay_slot = true;
            }
            break;
        case 0x16u:  // BLEZL
            if (static_cast<int32_t>(state_.reg(rs)) <= 0) {
                schedule_branch(branch_addr);
            } else {
                skip_delay_slot = true;
            }
            break;
        case 0x17u:  // BGTZL
            if (static_cast<int32_t>(state_.reg(rs)) > 0) {
                schedule_branch(branch_addr);
            } else {
                skip_delay_slot = true;
            }
            break;
        case 0x18u:  // VFPU0
            exec_vfpu0(instr);
            break;
        case 0x19u:  // VFPU1
            exec_vfpu1(instr);
            break;
        case 0x1Bu:  // VFPU3
            exec_vfpu3(instr);
            break;
        case 0x1Fu:  // SPECIAL3
            exec_special3(instr);
            break;
        case 0x20u: {  // LB
            const uint32_t addr = state_.reg(rs) + static_cast<uint32_t>(imm_s);
            state_.set_reg(rt, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(memory_.fast_read8(addr)))));
            break;
        }
        case 0x21u: {  // LH
            const uint32_t addr = state_.reg(rs) + static_cast<uint32_t>(imm_s);
            state_.set_reg(rt, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(memory_.fast_read16(addr)))));
            break;
        }
        case 0x22u: {  // LWL (little-endian unaligned left merge)
            const uint32_t addr = state_.reg(rs) + static_cast<uint32_t>(imm_s);
            const uint32_t word = memory_.fast_read32(addr & ~3u);
            const uint32_t shift = (3u - (addr & 3u)) * 8u;
            const uint32_t mask = 0xFFFFFFFFu << shift;
            state_.set_reg(rt, (state_.reg(rt) & ~mask) | (word << shift));
            break;
        }
        case 0x23u:  // LW
        case 0x30u:  // LL (treat as LW in single-core interpreter)
            state_.set_reg(rt, memory_.fast_read32(state_.reg(rs) + static_cast<uint32_t>(imm_s)));
            break;
        case 0x24u:  // LBU
            state_.set_reg(rt, memory_.fast_read8(state_.reg(rs) + static_cast<uint32_t>(imm_s)));
            break;
        case 0x25u:  // LHU
            state_.set_reg(rt, memory_.fast_read16(state_.reg(rs) + static_cast<uint32_t>(imm_s)));
            break;
        case 0x26u: {  // LWR (little-endian unaligned right merge)
            const uint32_t addr = state_.reg(rs) + static_cast<uint32_t>(imm_s);
            const uint32_t word = memory_.fast_read32(addr & ~3u);
            const uint32_t shift = (addr & 3u) * 8u;
            const uint32_t mask = 0xFFFFFFFFu >> shift;
            state_.set_reg(rt, (state_.reg(rt) & ~mask) | (word >> shift));
            break;
        }
        case 0x28u:  // SB
            memory_.fast_write8(state_.reg(rs) + static_cast<uint32_t>(imm_s), static_cast<uint8_t>(state_.reg(rt)));
            break;
        case 0x29u:  // SH
            memory_.fast_write16(state_.reg(rs) + static_cast<uint32_t>(imm_s), static_cast<uint16_t>(state_.reg(rt)));
            break;
        case 0x2Au: {  // SWL (little-endian unaligned left store)
            const uint32_t addr = state_.reg(rs) + static_cast<uint32_t>(imm_s);
            const uint32_t aligned = addr & ~3u;
            const uint32_t shift = (3u - (addr & 3u)) * 8u;
            const uint32_t mask = 0xFFFFFFFFu >> shift;
            const uint32_t old = memory_.fast_read32(aligned);
            memory_.fast_write32(aligned, (old & ~mask) | (state_.reg(rt) >> shift));
            break;
        }
        case 0x2Bu:  // SW
            memory_.fast_write32(state_.reg(rs) + static_cast<uint32_t>(imm_s), state_.reg(rt));
            break;
        case 0x2Eu: {  // SWR (little-endian unaligned right store)
            const uint32_t addr = state_.reg(rs) + static_cast<uint32_t>(imm_s);
            const uint32_t aligned = addr & ~3u;
            const uint32_t shift = (addr & 3u) * 8u;
            const uint32_t mask = 0xFFFFFFFFu << shift;
            const uint32_t old = memory_.fast_read32(aligned);
            memory_.fast_write32(aligned, (old & ~mask) | (state_.reg(rt) << shift));
            break;
        }
        case 0x2Fu:  // CACHE (only invalidate code cache on I-cache invalidate/fill ops, never D-cache ops >= 0x10)
            if (rt == 0x04u || rt == 0x08u || rt == 0x0Au) {
                invalidate_code_cache();
            }
            break;
        case 0x31u:  // LWC1
            state_.fpr[rt] = memory_.fast_read32(state_.reg(rs) + static_cast<uint32_t>(imm_s));
            break;
        case 0x32u:  // LV.S
        case 0x35u:  // LVL.Q / LVR.Q / ULV.Q
        case 0x36u:  // LV.Q
        case 0x3Au:  // SV.S
        case 0x3Du:  // SVL.Q / SVR.Q / USV.Q
        case 0x3Eu:  // SV.Q
            exec_vfpu_ldst(instr);
            break;
        case 0x34u:  // VFPU4
            exec_vfpu4(instr);
            break;
        case 0x37u:  // VFPU5
            exec_vfpu5(instr);
            break;
        case 0x38u:  // SC (atomic store conditional succeeds -> rt = 1)
            memory_.fast_write32(state_.reg(rs) + static_cast<uint32_t>(imm_s), state_.reg(rt));
            state_.set_reg(rt, 1u);
            break;
        case 0x39u:  // SWC1
            memory_.fast_write32(state_.reg(rs) + static_cast<uint32_t>(imm_s), state_.fpr[rt]);
            break;
        case 0x3Cu:  // VFPU6
            exec_vfpu6(instr);
            break;
        case 0x3Fu:  // VFPU7: VNOP (0xFFFF0000), VSYNC (0xFFFF0320), VFLUSH (0xFFFF040D)
            if ((instr >> 16) != 0xFFFFu) {
                state_.halted = true;
            }
            break;
        default:
            state_.halted = true;
            break;
    }

    if (!state_.halted && !skip_step_advance) {
        if (executing_delay_slot) {
            state_.pc = resolved_target;
        } else if (skip_delay_slot) {
            state_.pc = cur_pc + 8u;
        } else {
            state_.pc = cur_pc + 4u;
        }
        state_.next_pc = state_.pc + 4u;
    }

    ++state_.cycles;
    return !state_.halted;
}

void AllegrexCpu::exec_special(uint32_t instr) {
    const uint32_t rs = rs_field(instr);
    const uint32_t rt = rt_field(instr);
    const uint32_t rd = rd_field(instr);
    const uint32_t sa = sa_field(instr);

    switch (funct_field(instr)) {
        case 0x00u:  // SLL
            state_.set_reg(rd, state_.reg(rt) << sa);
            break;
        case 0x02u:  // SRL or Allegrex ROTR (rs == 1)
            if (rs == 1u) {
                state_.set_reg(rd, std::rotr(state_.reg(rt), static_cast<int>(sa)));
            } else {
                state_.set_reg(rd, state_.reg(rt) >> sa);
            }
            break;
        case 0x03u:  // SRA
            state_.set_reg(rd, static_cast<uint32_t>(static_cast<int32_t>(state_.reg(rt)) >> sa));
            break;
        case 0x04u:  // SLLV
            state_.set_reg(rd, state_.reg(rt) << (state_.reg(rs) & 31u));
            break;
        case 0x06u:  // SRLV or Allegrex ROTRV (sa == 1)
            if (sa == 1u) {
                state_.set_reg(rd, std::rotr(state_.reg(rt), static_cast<int>(state_.reg(rs) & 31u)));
            } else {
                state_.set_reg(rd, state_.reg(rt) >> (state_.reg(rs) & 31u));
            }
            break;
        case 0x07u:  // SRAV
            state_.set_reg(rd, static_cast<uint32_t>(static_cast<int32_t>(state_.reg(rt)) >> (state_.reg(rs) & 31u)));
            break;
        case 0x08u:  // JR
            schedule_branch(state_.reg(rs));
            break;
        case 0x09u: {  // JALR
            const uint32_t target = state_.reg(rs);
            state_.set_reg(rd, state_.pc + 8u);
            schedule_branch(target);
            break;
        }
        case 0x0Au:  // MOVZ
            if (state_.reg(rt) == 0u) {
                state_.set_reg(rd, state_.reg(rs));
            }
            break;
        case 0x0Bu:  // MOVN
            if (state_.reg(rt) != 0u) {
                state_.set_reg(rd, state_.reg(rs));
            }
            break;
        case 0x0Cu: {  // SYSCALL
            const uint32_t code = (instr >> 6) & 0xFFFFFu;
            if (syscall_cb_) {
                syscall_cb_(state_, memory_, code, syscall_user_data_);
            } else {
                state_.halted = true;
            }
            break;
        }
        case 0x0Du:  // BREAK
            state_.last_break_code = (instr >> 6) & 0xFFFFFu;
            state_.halted = true;
            break;
        case 0x0Fu:  // SYNC
            break;
        case 0x10u:  // MFHI
            state_.set_reg(rd, state_.hi);
            break;
        case 0x11u:  // MTHI
            state_.hi = state_.reg(rs);
            break;
        case 0x12u:  // MFLO
            state_.set_reg(rd, state_.lo);
            break;
        case 0x13u:  // MTLO
            state_.lo = state_.reg(rs);
            break;
        case 0x16u:  // CLZ (Allegrex places CLZ/CLO in SPECIAL)
            state_.set_reg(rd, static_cast<uint32_t>(std::countl_zero(state_.reg(rs))));
            break;
        case 0x17u:  // CLO
            state_.set_reg(rd, static_cast<uint32_t>(std::countl_one(state_.reg(rs))));
            break;
        case 0x18u: {  // MULT
            const int64_t prod = static_cast<int64_t>(static_cast<int32_t>(state_.reg(rs))) *
                                 static_cast<int64_t>(static_cast<int32_t>(state_.reg(rt)));
            state_.lo = static_cast<uint32_t>(prod & 0xFFFFFFFFLL);
            state_.hi = static_cast<uint32_t>((prod >> 32) & 0xFFFFFFFFLL);
            break;
        }
        case 0x19u: {  // MULTU
            const uint64_t prod = static_cast<uint64_t>(state_.reg(rs)) * static_cast<uint64_t>(state_.reg(rt));
            state_.lo = static_cast<uint32_t>(prod & 0xFFFFFFFFULL);
            state_.hi = static_cast<uint32_t>((prod >> 32) & 0xFFFFFFFFULL);
            break;
        }
        case 0x1Au: {  // DIV
            const int32_t num = static_cast<int32_t>(state_.reg(rs));
            const int32_t den = static_cast<int32_t>(state_.reg(rt));
            if (den != 0 && !(num == INT32_MIN && den == -1)) {
                state_.lo = static_cast<uint32_t>(num / den);
                state_.hi = static_cast<uint32_t>(num % den);
            }
            break;
        }
        case 0x1Bu: {  // DIVU
            const uint32_t num = state_.reg(rs);
            const uint32_t den = state_.reg(rt);
            if (den != 0) {
                state_.lo = num / den;
                state_.hi = num % den;
            }
            break;
        }
        case 0x1Cu: {  // Allegrex MADD
            const int64_t acc = hi_lo_signed(state_.hi, state_.lo) +
                                static_cast<int64_t>(static_cast<int32_t>(state_.reg(rs))) *
                                    static_cast<int64_t>(static_cast<int32_t>(state_.reg(rt)));
            state_.lo = static_cast<uint32_t>(static_cast<uint64_t>(acc) & 0xFFFFFFFFULL);
            state_.hi = static_cast<uint32_t>((static_cast<uint64_t>(acc) >> 32) & 0xFFFFFFFFULL);
            break;
        }
        case 0x1Du: {  // Allegrex MADDU
            const uint64_t acc = hi_lo_unsigned(state_.hi, state_.lo) +
                                 static_cast<uint64_t>(state_.reg(rs)) * static_cast<uint64_t>(state_.reg(rt));
            state_.lo = static_cast<uint32_t>(acc & 0xFFFFFFFFULL);
            state_.hi = static_cast<uint32_t>((acc >> 32) & 0xFFFFFFFFULL);
            break;
        }
        case 0x20u:  // ADD
        case 0x21u:  // ADDU
            state_.set_reg(rd, state_.reg(rs) + state_.reg(rt));
            break;
        case 0x22u:  // SUB
        case 0x23u:  // SUBU
            state_.set_reg(rd, state_.reg(rs) - state_.reg(rt));
            break;
        case 0x24u:  // AND
            state_.set_reg(rd, state_.reg(rs) & state_.reg(rt));
            break;
        case 0x25u:  // OR
            state_.set_reg(rd, state_.reg(rs) | state_.reg(rt));
            break;
        case 0x26u:  // XOR
            state_.set_reg(rd, state_.reg(rs) ^ state_.reg(rt));
            break;
        case 0x27u:  // NOR
            state_.set_reg(rd, ~(state_.reg(rs) | state_.reg(rt)));
            break;
        case 0x2Au:  // SLT
            state_.set_reg(rd, static_cast<int32_t>(state_.reg(rs)) < static_cast<int32_t>(state_.reg(rt)) ? 1u : 0u);
            break;
        case 0x2Bu:  // SLTU
            state_.set_reg(rd, state_.reg(rs) < state_.reg(rt) ? 1u : 0u);
            break;
        case 0x2Cu:  // Allegrex MAX (signed)
            state_.set_reg(rd, static_cast<uint32_t>(std::max(static_cast<int32_t>(state_.reg(rs)),
                                                              static_cast<int32_t>(state_.reg(rt)))));
            break;
        case 0x2Du:  // Allegrex MIN (signed)
            state_.set_reg(rd, static_cast<uint32_t>(std::min(static_cast<int32_t>(state_.reg(rs)),
                                                              static_cast<int32_t>(state_.reg(rt)))));
            break;
        case 0x2Eu: {  // Allegrex MSUB
            const int64_t acc = hi_lo_signed(state_.hi, state_.lo) -
                                static_cast<int64_t>(static_cast<int32_t>(state_.reg(rs))) *
                                    static_cast<int64_t>(static_cast<int32_t>(state_.reg(rt)));
            state_.lo = static_cast<uint32_t>(static_cast<uint64_t>(acc) & 0xFFFFFFFFULL);
            state_.hi = static_cast<uint32_t>((static_cast<uint64_t>(acc) >> 32) & 0xFFFFFFFFULL);
            break;
        }
        case 0x2Fu: {  // Allegrex MSUBU
            const uint64_t acc = hi_lo_unsigned(state_.hi, state_.lo) -
                                 static_cast<uint64_t>(state_.reg(rs)) * static_cast<uint64_t>(state_.reg(rt));
            state_.lo = static_cast<uint32_t>(acc & 0xFFFFFFFFULL);
            state_.hi = static_cast<uint32_t>((acc >> 32) & 0xFFFFFFFFULL);
            break;
        }
        default:
            state_.halted = true;
            break;
    }
}

void AllegrexCpu::exec_regimm(uint32_t instr, bool& skip_delay_slot) {
    const int32_t s = static_cast<int32_t>(state_.reg(rs_field(instr)));
    const uint32_t target = state_.pc + 4u + static_cast<uint32_t>(simm16(instr) << 2);

    switch (rt_field(instr)) {
        case 0x00u:  // BLTZ
            if (s < 0) schedule_branch(target);
            break;
        case 0x01u:  // BGEZ
            if (s >= 0) schedule_branch(target);
            break;
        case 0x02u:  // BLTZL
            if (s < 0) schedule_branch(target);
            else skip_delay_slot = true;
            break;
        case 0x03u:  // BGEZL
            if (s >= 0) schedule_branch(target);
            else skip_delay_slot = true;
            break;
        case 0x10u:  // BLTZAL
            state_.set_reg(31u, state_.pc + 8u);
            if (s < 0) schedule_branch(target);
            break;
        case 0x11u:  // BGEZAL
            state_.set_reg(31u, state_.pc + 8u);
            if (s >= 0) schedule_branch(target);
            break;
        case 0x12u:  // BLTZALL
            state_.set_reg(31u, state_.pc + 8u);
            if (s < 0) schedule_branch(target);
            else skip_delay_slot = true;
            break;
        case 0x13u:  // BGEZALL
            state_.set_reg(31u, state_.pc + 8u);
            if (s >= 0) schedule_branch(target);
            else skip_delay_slot = true;
            break;
        default:
            state_.halted = true;
            break;
    }
}

void AllegrexCpu::exec_special3(uint32_t instr) {
    const uint32_t rs = rs_field(instr);
    const uint32_t rt = rt_field(instr);
    const uint32_t rd = rd_field(instr);
    const uint32_t sa = sa_field(instr);

    switch (funct_field(instr)) {
        case 0x00u: {  // EXT rt, rs, pos, size (pos = sa, size_m1 = rd)
            const uint32_t pos = sa;
            const uint32_t width = rd + 1u;
            const uint32_t mask = (width == 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u);
            state_.set_reg(rt, (state_.reg(rs) >> pos) & mask);
            break;
        }
        case 0x04u: {  // INS rt, rs, pos, size (pos = sa, msb = rd)
            const uint32_t pos = sa;
            if (rd >= pos) {
                const uint32_t width = rd - pos + 1u;
                const uint32_t mask = (width == 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u);
                const uint32_t old = state_.reg(rt);
                const uint32_t ins_val = state_.reg(rs) & mask;
                state_.set_reg(rt, (old & ~(mask << pos)) | (ins_val << pos));
            }
            break;
        }
        case 0x20u: {  // BSHFL Allegrex byte/bit manipulation
            const uint32_t val = state_.reg(rt);
            switch (sa) {
                case 0x02u:  // WSBH
                    state_.set_reg(rd, swap_bytes_halfwords(val));
                    break;
                case 0x03u:  // WSBW
                    state_.set_reg(rd, swap_bytes_word(val));
                    break;
                case 0x10u:  // SEB
                    state_.set_reg(rd, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(val & 0xFFu))));
                    break;
                case 0x14u:  // BITREV
                    state_.set_reg(rd, bit_reverse32(val));
                    break;
                case 0x18u:  // SEH
                    state_.set_reg(rd, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(val & 0xFFFFu))));
                    break;
                default:
                    state_.halted = true;
                    break;
            }
            break;
        }
        default:
            state_.halted = true;
            break;
    }
}

void AllegrexCpu::exec_cop0(uint32_t instr, bool& skip_step_advance) {
    const uint32_t rs = rs_field(instr);
    const uint32_t rt = rt_field(instr);
    const uint32_t rd = rd_field(instr);

    switch (rs) {
        case 0x00u:  // MFC0
            state_.set_reg(rt, state_.cop0[rd]);
            break;
        case 0x04u:  // MTC0
            state_.cop0[rd] = state_.reg(rt);
            break;
        case 0x10u:  // CO funct
            if (funct_field(instr) == 0x18u) {  // ERET
                state_.branch_pending = false;
                state_.in_delay_slot = false;
                state_.pc = state_.cop0[14u];  // EPC
                state_.next_pc = state_.pc + 4u;
                skip_step_advance = true;
            } else {
                state_.halted = true;
            }
            break;
        default:
            state_.halted = true;
            break;
    }
}

void AllegrexCpu::exec_cop1(uint32_t instr, bool& skip_delay_slot) {
    const uint32_t fmt = rs_field(instr);
    const uint32_t ft = rt_field(instr);
    const uint32_t fs = rd_field(instr);
    const uint32_t fd = sa_field(instr);
    const uint32_t funct = funct_field(instr);

    switch (fmt) {
        case 0x00u:  // MFC1
            state_.set_reg(ft, state_.fpr[fs]);
            break;
        case 0x02u:  // CFC1
            if (fs == 0u) {
                state_.set_reg(ft, 0x00003351u);  // Allegrex FPU implementation revision
            } else if (fs == 31u) {
                state_.set_reg(ft, state_.fcr31);
            } else {
                state_.set_reg(ft, 0u);
            }
            break;
        case 0x04u:  // MTC1
            state_.fpr[fs] = state_.reg(ft);
            break;
        case 0x06u:  // CTC1
            if (fs == 31u) {
                state_.fcr31 = state_.reg(ft) & 0x0183FFFFu;
            }
            break;
        case 0x08u: {  // BC1*
            const uint32_t target = state_.pc + 4u + static_cast<uint32_t>(simm16(instr) << 2);
            const bool cond_true = ((ft & 1u) != 0u);
            const bool likely = ((ft & 2u) != 0u);
            if (state_.cop1_cc() == cond_true) {
                schedule_branch(target);
            } else if (likely) {
                skip_delay_slot = true;
            }
            break;
        }
        case 0x10u: {  // COP1.S single-precision operations
            const float s = state_.fpr_f(fs);
            const float t = state_.fpr_f(ft);
            if ((funct & 0x30u) == 0x30u) {
                // C.cond.S comparisons (bits [3:0]: bit0=unordered, bit1=equal, bit2=less)
                bool result = false;
                if (fmath::is_nan(s) || fmath::is_nan(t)) {
                    result = (funct & 0x01u) != 0u;
                } else {
                    result = (((funct & 0x02u) != 0u) && (s == t)) ||
                             (((funct & 0x04u) != 0u) && (s < t));
                }
                state_.set_cop1_cc(result);
                break;
            }
            switch (funct) {
                case 0x00u: state_.set_fpr_f(fd, s + t); break;                        // ADD.S
                case 0x01u: state_.set_fpr_f(fd, s - t); break;                        // SUB.S
                case 0x02u: state_.set_fpr_f(fd, s * t); break;                        // MUL.S
                case 0x03u: state_.set_fpr_f(fd, s / t); break;                        // DIV.S
                case 0x04u: state_.set_fpr_f(fd, fmath::sqrt_f(s)); break;             // SQRT.S
                case 0x05u: state_.set_fpr_f(fd, fmath::fabs_f(s)); break;             // ABS.S
                case 0x06u: state_.fpr[fd] = state_.fpr[fs]; break;                    // MOV.S
                case 0x07u: state_.fpr[fd] = state_.fpr[fs] ^ 0x80000000u; break;      // NEG.S
                case 0x0Cu: state_.fpr[fd] = static_cast<uint32_t>(fmath::float_to_int32_sat(s, 0u)); break;  // ROUND.W.S
                case 0x0Du: state_.fpr[fd] = static_cast<uint32_t>(fmath::float_to_int32_sat(s, 1u)); break;  // TRUNC.W.S
                case 0x0Eu: state_.fpr[fd] = static_cast<uint32_t>(fmath::float_to_int32_sat(s, 2u)); break;  // CEIL.W.S
                case 0x0Fu: state_.fpr[fd] = static_cast<uint32_t>(fmath::float_to_int32_sat(s, 3u)); break;  // FLOOR.W.S
                case 0x24u: state_.fpr[fd] = static_cast<uint32_t>(fmath::float_to_int32_sat(s, state_.fcr31 & 3u)); break;  // CVT.W.S
                default:
                    state_.halted = true;
                    break;
            }
            break;
        }
        case 0x14u:  // COP1.W fixed-point word conversions
            if (funct == 0x20u) {  // CVT.S.W
                state_.set_fpr_f(fd, static_cast<float>(static_cast<int32_t>(state_.fpr[fs])));
            } else {
                state_.halted = true;
            }
            break;
        default:
            state_.halted = true;
            break;
    }
}

namespace {

[[nodiscard]] bool decode_linear_op(uint32_t instr, DecodedOp& out) noexcept {
    if (instr == 0u) {
        out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
        return true;
    }

    const uint32_t op = op_field(instr);
    const uint32_t rs = rs_field(instr);
    const uint32_t rt = rt_field(instr);
    const uint32_t rd = rd_field(instr);
    const uint32_t sa = sa_field(instr);
    const uint32_t imm_u = uimm16(instr);
    const uint32_t imm_s = static_cast<uint32_t>(simm16(instr));

    switch (op) {
        case 0x00u: {  // SPECIAL
            const uint32_t fn = funct_field(instr);
            switch (fn) {
                case 0x00u:  // SLL
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Sll, static_cast<uint8_t>(rd), static_cast<uint8_t>(sa), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x02u:  // SRL / ROTR
                    if (rd == 0u) {
                        out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                    } else {
                        out = DecodedOp{rs == 1u ? MicroOp::Rotr : MicroOp::Srl,
                                        static_cast<uint8_t>(rd),
                                        static_cast<uint8_t>(sa),
                                        static_cast<uint8_t>(rt),
                                        0u};
                    }
                    return true;
                case 0x03u:  // SRA
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Sra, static_cast<uint8_t>(rd), static_cast<uint8_t>(sa), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x04u:  // SLLV
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Sllv, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x06u:  // SRLV / ROTRV
                    if (rd == 0u) {
                        out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                    } else if (sa == 1u) {
                        out = DecodedOp{MicroOp::Rotrv, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    } else if (sa == 0u) {
                        out = DecodedOp{MicroOp::Srlv, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    } else {
                        return false;
                    }
                    return true;
                case 0x07u:  // SRAV
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Srav, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x0Au:  // MOVZ
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Movz, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x0Bu:  // MOVN
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Movn, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x0Fu:  // SYNC
                    out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                    return true;
                case 0x10u:  // MFHI
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Mfhi, static_cast<uint8_t>(rd), 0u, 0u, 0u};
                    return true;
                case 0x11u:  // MTHI
                    out = DecodedOp{MicroOp::Mthi, 0u, static_cast<uint8_t>(rs), 0u, 0u};
                    return true;
                case 0x12u:  // MFLO
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Mflo, static_cast<uint8_t>(rd), 0u, 0u, 0u};
                    return true;
                case 0x13u:  // MTLO
                    out = DecodedOp{MicroOp::Mtlo, 0u, static_cast<uint8_t>(rs), 0u, 0u};
                    return true;
                case 0x16u:  // CLZ
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Clz, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), 0u, 0u};
                    return true;
                case 0x17u:  // CLO
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Clo, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), 0u, 0u};
                    return true;
                case 0x18u:  // MULT
                    out = DecodedOp{MicroOp::Mult, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x19u:  // MULTU
                    out = DecodedOp{MicroOp::Multu, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x1Au:  // DIV
                    out = DecodedOp{MicroOp::Div, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x1Bu:  // DIVU
                    out = DecodedOp{MicroOp::Divu, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x20u:  // ADD
                case 0x21u:  // ADDU
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Addu, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x22u:  // SUB
                case 0x23u:  // SUBU
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Subu, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x24u:  // AND
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::And, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x25u:  // OR
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Or, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x26u:  // XOR
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Xor, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x27u:  // NOR
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Nor, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x2Au:  // SLT
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Slt, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x2Bu:  // SLTU
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Sltu, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x2Cu:  // MAX
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Max, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                case 0x2Du:  // MIN
                    out = (rd == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::Min, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), 0u};
                    return true;
                default:
                    return false;
            }
        }
        case 0x08u:  // ADDI
        case 0x09u:  // ADDIU
            out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                             : DecodedOp{MicroOp::Addiu, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x0Au:  // SLTI
            out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                             : DecodedOp{MicroOp::Slti, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x0Bu:  // SLTIU
            out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                             : DecodedOp{MicroOp::Sltiu, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x0Cu:  // ANDI
            out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                             : DecodedOp{MicroOp::Andi, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_u};
            return true;
        case 0x0Du:  // ORI
            out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                             : DecodedOp{MicroOp::Ori, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_u};
            return true;
        case 0x0Eu:  // XORI
            out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                             : DecodedOp{MicroOp::Xori, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_u};
            return true;
        case 0x0Fu:  // LUI
            out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                             : DecodedOp{MicroOp::Lui, static_cast<uint8_t>(rt), 0u, 0u, imm_u << 16};
            return true;
        case 0x1Fu: {  // SPECIAL3 (EXT, INS, BSHFL)
            const uint32_t fn = funct_field(instr);
            const uint32_t rd = rd_field(instr);
            const uint32_t sa = sa_field(instr);
            if (fn == 0x00u) {  // EXT rt, rs, pos=sa, size=rd+1
                if (rt == 0u) {
                    out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                } else {
                    const uint32_t width = rd + 1u;
                    const uint32_t mask = (width == 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u);
                    out = DecodedOp{MicroOp::Ext, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), static_cast<uint8_t>(sa), mask};
                }
                return true;
            }
            if (fn == 0x04u) {  // INS rt, rs, pos=sa, msb=rd
                if (rt == 0u || rd < sa) {
                    out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                } else {
                    const uint32_t width = rd - sa + 1u;
                    const uint32_t mask = (width == 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u);
                    out = DecodedOp{MicroOp::Ins, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), static_cast<uint8_t>(sa), mask};
                }
                return true;
            }
            if (fn == 0x20u) {  // BSHFL
                if (rd == 0u) {
                    if (sa == 0x02u || sa == 0x03u || sa == 0x10u || sa == 0x14u || sa == 0x18u) {
                        out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                        return true;
                    }
                    return false;
                }
                switch (sa) {
                    case 0x02u: out = DecodedOp{MicroOp::Wsbh, static_cast<uint8_t>(rd), 0u, static_cast<uint8_t>(rt), 0u}; return true;
                    case 0x03u: out = DecodedOp{MicroOp::Wsbw, static_cast<uint8_t>(rd), 0u, static_cast<uint8_t>(rt), 0u}; return true;
                    case 0x10u: out = DecodedOp{MicroOp::Seb, static_cast<uint8_t>(rd), 0u, static_cast<uint8_t>(rt), 0u}; return true;
                    case 0x14u: out = DecodedOp{MicroOp::Bitrev, static_cast<uint8_t>(rd), 0u, static_cast<uint8_t>(rt), 0u}; return true;
                    case 0x18u: out = DecodedOp{MicroOp::Seh, static_cast<uint8_t>(rd), 0u, static_cast<uint8_t>(rt), 0u}; return true;
                    default: return false;
                }
            }
            return false;
        }
        case 0x20u:  // LB
            if (rt == 0u) return false;
            out = DecodedOp{MicroOp::Lb, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x21u:  // LH
            if (rt == 0u) return false;
            out = DecodedOp{MicroOp::Lh, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x23u:  // LW
            if (rt == 0u) return false;
            out = DecodedOp{MicroOp::Lw, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x24u:  // LBU
            if (rt == 0u) return false;
            out = DecodedOp{MicroOp::Lbu, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x25u:  // LHU
            if (rt == 0u) return false;
            out = DecodedOp{MicroOp::Lhu, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x28u:  // SB
            out = DecodedOp{MicroOp::Sb, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), imm_s};
            return true;
        case 0x29u:  // SH
            out = DecodedOp{MicroOp::Sh, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), imm_s};
            return true;
        case 0x2Bu:  // SW
            out = DecodedOp{MicroOp::Sw, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), imm_s};
            return true;
        case 0x11u: {  // COP1 FPU linear ops (BC1* handled as branch terminators below)
            const uint32_t fn = funct_field(instr);
            switch (rs) {
                case 0x00u:  // MFC1 rt, fs(=rd)
                    out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::FpuMfc1, static_cast<uint8_t>(rt), static_cast<uint8_t>(rd), 0u, 0u};
                    return true;
                case 0x02u:  // CFC1 rt, fs(=rd)
                    out = (rt == 0u) ? DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u}
                                     : DecodedOp{MicroOp::FpuCfc1, static_cast<uint8_t>(rt), static_cast<uint8_t>(rd), 0u, 0u};
                    return true;
                case 0x04u:  // MTC1 rt, fs(=rd)
                    out = DecodedOp{MicroOp::FpuMtc1, static_cast<uint8_t>(rd), static_cast<uint8_t>(rt), 0u, 0u};
                    return true;
                case 0x06u:  // CTC1 rt, fs(=rd)
                    out = DecodedOp{MicroOp::FpuCtc1, static_cast<uint8_t>(rd), static_cast<uint8_t>(rt), 0u, 0u};
                    return true;
                case 0x10u:  // COP1.S (fd=sa, fs=rd, ft=rt)
                    if ((fn & 0x30u) == 0x30u) {
                        out = DecodedOp{MicroOp::FpuCmpS, 0u, static_cast<uint8_t>(rd), static_cast<uint8_t>(rt), fn & 0x0Fu};
                        return true;
                    }
                    switch (fn) {
                        case 0x00u: out = DecodedOp{MicroOp::FpuAddS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), static_cast<uint8_t>(rt), 0u}; return true;
                        case 0x01u: out = DecodedOp{MicroOp::FpuSubS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), static_cast<uint8_t>(rt), 0u}; return true;
                        case 0x02u: out = DecodedOp{MicroOp::FpuMulS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), static_cast<uint8_t>(rt), 0u}; return true;
                        case 0x03u: out = DecodedOp{MicroOp::FpuDivS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), static_cast<uint8_t>(rt), 0u}; return true;
                        case 0x04u: out = DecodedOp{MicroOp::FpuSqrtS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x05u: out = DecodedOp{MicroOp::FpuAbsS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x06u: out = DecodedOp{MicroOp::FpuMovS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x07u: out = DecodedOp{MicroOp::FpuNegS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x0Cu: out = DecodedOp{MicroOp::FpuRoundWS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x0Du: out = DecodedOp{MicroOp::FpuTruncWS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x0Eu: out = DecodedOp{MicroOp::FpuCeilWS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x0Fu: out = DecodedOp{MicroOp::FpuFloorWS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        case 0x24u: out = DecodedOp{MicroOp::FpuCvtWS, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u}; return true;
                        default: return false;
                    }
                case 0x14u:  // COP1.W
                    if (fn == 0x20u) {
                        out = DecodedOp{MicroOp::FpuCvtSW, static_cast<uint8_t>(sa), static_cast<uint8_t>(rd), 0u, 0u};
                        return true;
                    }
                    return false;
                default:
                    return false;
            }
        }
        case 0x12u:  // COP2 non-branching register transfers (MFV/MFVC/MTV/MTVC)
            if (rs == 0x03u || rs == 0x07u) {
                out = DecodedOp{MicroOp::VfpuOp, 0u, 0u, 0u, instr};
                return true;
            }
            return false;
        case 0x18u:  // VFPU0
        case 0x19u:  // VFPU1
        case 0x1Bu:  // VFPU3
        case 0x34u:  // VFPU4
        case 0x35u:  // LVL.Q / LVR.Q
        case 0x36u:  // LV.Q
        case 0x37u:  // VFPU5
        case 0x3Cu:  // VFPU6
        case 0x3Du:  // SVL.Q / SVR.Q
        case 0x3Eu:  // SV.Q
            out = DecodedOp{MicroOp::VfpuOp, 0u, 0u, 0u, instr};
            return true;
        case 0x2Fu:  // CACHE: D-cache ops are no-ops; I-cache ops (0x04/0x08/0x0A) stay in step()
            if (rt != 0x04u && rt != 0x08u && rt != 0x0Au) {
                out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                return true;
            }
            return false;
        case 0x32u: {  // LV.S
            const uint32_t vt = ((instr & 3u) << 5) | rt;
            const uint32_t vidx = ((vt >> 2) & 7u) * 16u + (vt & 3u) * 4u + ((vt >> 5) & 3u);
            const uint32_t off = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(instr & 0xFFFCu)));
            out = DecodedOp{MicroOp::LvS, static_cast<uint8_t>(vidx), static_cast<uint8_t>(rs), 0u, off};
            return true;
        }
        case 0x3Au: {  // SV.S
            const uint32_t vt = ((instr & 3u) << 5) | rt;
            const uint32_t vidx = ((vt >> 2) & 7u) * 16u + (vt & 3u) * 4u + ((vt >> 5) & 3u);
            const uint32_t off = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(instr & 0xFFFCu)));
            out = DecodedOp{MicroOp::SvS, static_cast<uint8_t>(vidx), static_cast<uint8_t>(rs), 0u, off};
            return true;
        }
        case 0x3Fu:  // VFPU7: VNOP / VSYNC / VFLUSH
            if ((instr >> 16) == 0xFFFFu) {
                out = DecodedOp{MicroOp::Nop, 0u, 0u, 0u, 0u};
                return true;
            }
            return false;
        case 0x31u:  // LWC1
            out = DecodedOp{MicroOp::Lwc1, static_cast<uint8_t>(rt), static_cast<uint8_t>(rs), 0u, imm_s};
            return true;
        case 0x39u:  // SWC1
            out = DecodedOp{MicroOp::Swc1, 0u, static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), imm_s};
            return true;
        default:
            return false;
    }
}

}  // namespace

AllegrexCpu::CodeBlock* AllegrexCpu::get_or_decode_block(uint32_t pc) noexcept {
    if (!code_cache_ || (pc & 3u) != 0u) {
        return nullptr;
    }

    const uint8_t* first_ptr = memory_.translate(pc, 4u);
    if (!first_ptr) {
        return nullptr;
    }
    uint32_t first_word = 0u;
    std::memcpy(&first_word, first_ptr, 4u);

    CodeBlock* const set_base = &code_cache_[block_cache_set(pc) * kBlockCacheWays];
    for (size_t w = 0u; w < kBlockCacheWays; ++w) {
        if (set_base[w].start_pc == pc && set_base[w].first_word == first_word) {
            return &set_base[w];
        }
    }

    // Commit helper: only evict/replace a slot once we have a valid non-empty compiled block.
    // This prevents uncached SYSCALL/I-cache ops from evicting neighboring blocks!
    auto commit_block = [&](const DecodedOp* src_ops, uint16_t op_cnt, uint16_t full_cyc, uint32_t end_pc) noexcept -> CodeBlock* {
        size_t victim = (cache_evict_tick_++) & (kBlockCacheWays - 1u);
        for (size_t w = 0u; w < kBlockCacheWays; ++w) {
            if (set_base[w].start_pc == kInvalidBlockPc || set_base[w].start_pc == pc) {
                victim = w;
                break;
            }
        }
        CodeBlock& blk = set_base[victim];
        uint32_t next_gen = blk.generation + 1u;
        blk.generation = (next_gen == 0u) ? 1u : next_gen;
        blk.link_taken = nullptr;
        blk.link_fallthrough = nullptr;
        blk.link_taken_gen = 0u;
        blk.link_fallthrough_gen = 0u;
        std::memcpy(blk.ops, src_ops, static_cast<size_t>(op_cnt) * sizeof(DecodedOp));
        blk.start_pc = pc;
        blk.first_word = first_word;
        blk.end_pc = end_pc;
        blk.op_count = op_cnt;
        blk.full_cycles = full_cyc;
        ++compiled_blocks_;
        return &blk;
    };

    // Fast path for PSP HLE import stub: [jr $ra; syscall code].
    if (first_word == 0x03E00008u) {
        const uint8_t* ds_ptr = memory_.translate(pc + 4u, 4u);
        if (ds_ptr) {
            uint32_t ds_word = 0u;
            std::memcpy(&ds_word, ds_ptr, 4u);
            if (op_field(ds_word) == 0u && funct_field(ds_word) == 0x0Cu) {
                const DecodedOp stub_op{MicroOp::JrSyscall, 0u, 31u, 0u, (ds_word >> 6) & 0xFFFFFu};
                return commit_block(&stub_op, 1u, 2u, pc + 8u);
            }
        }
    }

    DecodedOp tmp_ops[kMaxBlockOps]{};
    uint32_t cur_pc = pc;
    uint16_t count = 0u;
    uint16_t cycles = 0u;

    // Reserve 3 slots for [branch_op, delay_slot_op, EndDelaySlot].
    while (count + 3u < kMaxBlockOps) {
        const uint8_t* wptr = memory_.translate(cur_pc, 4u);
        if (!wptr) {
            break;
        }
        uint32_t word = 0u;
        std::memcpy(&word, wptr, 4u);

        DecodedOp linear{};
        if (decode_linear_op(word, linear)) {
            // Peephole fusion: [sw rt, 0(rs); addiu rs, rs, step] or [lw rd, 0(rs); addiu rs, rs, step]
            if (count > 0u && linear.op == MicroOp::Addiu && linear.rd == linear.rs && linear.rs != 0u) {
                DecodedOp& prev = tmp_ops[count - 1u];
                if (prev.op == MicroOp::Sw && prev.imm == 0u && prev.rs == linear.rs && prev.rt != linear.rs) {
                    prev.op = MicroOp::SwAddiu;
                    prev.imm = linear.imm;
                    ++cycles;
                    cur_pc += 4u;
                    continue;
                }
                if (prev.op == MicroOp::Lw && prev.imm == 0u && prev.rs == linear.rs && prev.rd != linear.rs) {
                    prev.op = MicroOp::LwAddiu;
                    prev.imm = linear.imm;
                    ++cycles;
                    cur_pc += 4u;
                    continue;
                }
            }
            tmp_ops[count++] = linear;
            ++cycles;
            cur_pc += 4u;
            continue;
        }

        // Check for supported branch/jump terminators.
        const uint32_t op = op_field(word);
        const uint32_t rs = rs_field(word);
        const uint32_t rt = rt_field(word);
        const uint32_t rd = rd_field(word);
        const uint32_t fn = funct_field(word);

        bool is_branch = false;
        MicroOp nop_op = MicroOp::Nop;
        MicroOp ds_op = MicroOp::Nop;
        uint32_t target = 0u;
        bool allow_nop_fuse = false;

        if (op == 0x02u) {  // J
            is_branch = true;
            nop_op = MicroOp::JumpNop;
            ds_op = MicroOp::JumpDs;
            target = (cur_pc & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2);
            allow_nop_fuse = true;
        } else if (op == 0x03u) {  // JAL
            is_branch = true;
            nop_op = MicroOp::JalNop;
            ds_op = MicroOp::JalDs;
            target = (cur_pc & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2);
            allow_nop_fuse = true;
        } else if (op == 0x00u && fn == 0x08u) {  // JR
            is_branch = true;
            nop_op = MicroOp::JrNop;
            ds_op = MicroOp::JrDs;
            allow_nop_fuse = true;
        } else if (op == 0x00u && fn == 0x09u) {  // JALR
            is_branch = true;
            ds_op = MicroOp::JalrDs;
        } else if (op == 0x04u || op == 0x05u || op == 0x06u || op == 0x07u ||
                   op == 0x14u || op == 0x15u || op == 0x16u || op == 0x17u) {
            is_branch = true;
            target = cur_pc + 4u + static_cast<uint32_t>(simm16(word) << 2);
            switch (op) {
                case 0x04u: nop_op = (target == pc) ? MicroOp::BeqSelfLoop : MicroOp::BeqNop; ds_op = MicroOp::BeqDs; allow_nop_fuse = true; break;
                case 0x05u: nop_op = (target == pc) ? MicroOp::BneSelfLoop : MicroOp::BneNop; ds_op = MicroOp::BneDs; allow_nop_fuse = true; break;
                case 0x06u: nop_op = MicroOp::BlezNop; ds_op = MicroOp::BlezDs; allow_nop_fuse = true; break;
                case 0x07u: nop_op = MicroOp::BgtzNop; ds_op = MicroOp::BgtzDs; allow_nop_fuse = true; break;
                case 0x14u: ds_op = MicroOp::BeqlDs; break;
                case 0x15u: ds_op = MicroOp::BnelDs; break;
                case 0x16u: ds_op = MicroOp::BlezlDs; break;
                case 0x17u: ds_op = MicroOp::BgtzlDs; break;
                default: break;
            }
        } else if (op == 0x01u && (rt == 0x00u || rt == 0x01u || rt == 0x02u || rt == 0x03u)) {
            is_branch = true;
            target = cur_pc + 4u + static_cast<uint32_t>(simm16(word) << 2);
            switch (rt) {
                case 0x00u: nop_op = MicroOp::BltzNop; ds_op = MicroOp::BltzDs; allow_nop_fuse = true; break;
                case 0x01u: nop_op = MicroOp::BgezNop; ds_op = MicroOp::BgezDs; allow_nop_fuse = true; break;
                case 0x02u: ds_op = MicroOp::BltzlDs; break;
                case 0x03u: ds_op = MicroOp::BgezlDs; break;
                default: break;
            }
        } else if (op == 0x11u && rs == 0x08u) {  // BC1F / BC1T / BC1FL / BC1TL
            is_branch = true;
            target = cur_pc + 4u + static_cast<uint32_t>(simm16(word) << 2);
            switch (rt & 3u) {
                case 0u: nop_op = MicroOp::Bc1fNop; ds_op = MicroOp::Bc1fDs; allow_nop_fuse = true; break;
                case 1u: nop_op = MicroOp::Bc1tNop; ds_op = MicroOp::Bc1tDs; allow_nop_fuse = true; break;
                case 2u: ds_op = MicroOp::Bc1flDs; break;
                case 3u: ds_op = MicroOp::Bc1tlDs; break;
            }
        }

        if (!is_branch) {
            break;
        }

        const uint8_t* ds_ptr = memory_.translate(cur_pc + 4u, 4u);
        if (!ds_ptr) {
            break;
        }
        uint32_t ds_word = 0u;
        std::memcpy(&ds_word, ds_ptr, 4u);

        if (ds_word == 0u && allow_nop_fuse) {
            // Recognize general 32-bit word-fill self-loop:
            //   sw rt, 0(rs); addiu rs, rs, 4; bne rs, end_reg, start_pc; nop
            if (nop_op == MicroOp::BneSelfLoop && count == 1u &&
                tmp_ops[0].op == MicroOp::SwAddiu && tmp_ops[0].imm == 4u) {
                const uint8_t ptr_reg = tmp_ops[0].rs;
                const uint8_t val_reg = tmp_ops[0].rt;
                if ((rs == ptr_reg && rt != ptr_reg && rt != val_reg) ||
                    (rt == ptr_reg && rs != ptr_reg && rs != val_reg)) {
                    const uint8_t end_reg = (rs == ptr_reg) ? static_cast<uint8_t>(rt) : static_cast<uint8_t>(rs);
                    const DecodedOp fill_op{MicroOp::WordFillLoop, end_reg, ptr_reg, val_reg, 4u};
                    return commit_block(&fill_op, 1u, 4u, cur_pc + 8u);
                }
            }
            tmp_ops[count++] = DecodedOp{nop_op, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), target};
            cycles += 2u;
            return commit_block(tmp_ops, count, cycles, cur_pc + 8u);
        }

        DecodedOp ds_decoded{};
        if (!decode_linear_op(ds_word, ds_decoded)) {
            // Delay slot is a rare instruction (e.g. FPU/VFPU/SYSCALL); end block before this branch.
            break;
        }

        MicroOp epilogue = MicroOp::EndDelaySlotBranch;
        if (ds_op == MicroOp::JrDs || ds_op == MicroOp::JalrDs) {
            epilogue = MicroOp::EndDelaySlotIndirect;
        } else if (ds_op == MicroOp::JumpDs || ds_op == MicroOp::JalDs ||
                   ds_op == MicroOp::BeqlDs || ds_op == MicroOp::BnelDs ||
                   ds_op == MicroOp::BlezlDs || ds_op == MicroOp::BgtzlDs ||
                   ds_op == MicroOp::BltzlDs || ds_op == MicroOp::BgezlDs ||
                   ds_op == MicroOp::Bc1flDs || ds_op == MicroOp::Bc1tlDs) {
            epilogue = MicroOp::EndDelaySlotTaken;
        }

        tmp_ops[count++] = DecodedOp{ds_op, static_cast<uint8_t>(rd), static_cast<uint8_t>(rs), static_cast<uint8_t>(rt), target};
        tmp_ops[count++] = ds_decoded;
        tmp_ops[count++] = DecodedOp{epilogue, 0u, 0u, 0u, 0u};
        cycles += 2u;
        return commit_block(tmp_ops, count, cycles, cur_pc + 8u);
    }

    if (count == 0u) {
        return nullptr;
    }

    tmp_ops[count++] = DecodedOp{MicroOp::EndFallthrough, 0u, 0u, 0u, cur_pc};
    return commit_block(tmp_ops, count, cycles, cur_pc);
}

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wgnu-label-as-value"
#endif

uint32_t AllegrexCpu::run_slice(uint32_t max_cycles, const bool* stop_flag) {
    if (state_.halted || max_cycles == 0u) {
        return 0u;
    }

    ensure_code_cache();
    if (!code_cache_) {
        uint32_t done = 0u;
        while (done < max_cycles && !state_.halted) {
            if (!step()) break;
            ++done;
            if (stop_flag && *stop_flag) break;
        }
        return done;
    }

    const uint64_t start_cycles = state_.cycles;
    const uint64_t cycle_limit = start_cycles + max_cycles;
    uint64_t cur_cycles = start_cycles;

    // Finish any pending branch delay slot left over from a prior single-step before entering block cache.
    if (state_.branch_pending) {
        if (!step()) {
            return static_cast<uint32_t>(state_.cycles - start_cycles);
        }
        cur_cycles = state_.cycles;
        if ((stop_flag && *stop_flag) || cur_cycles >= cycle_limit) {
            return static_cast<uint32_t>(cur_cycles - start_cycles);
        }
    }

    uint32_t* const gpr = state_.gpr.data();
    uint32_t* const fpr = state_.fpr.data();
    uint8_t* const* const pages = memory_.fast_page_table();
    uint32_t pc = state_.pc;
    uint32_t latched_pc = 0u;
    bool latched_taken = false;
    CodeBlock* block = nullptr;
    const DecodedOp* ops = nullptr;
    const DecodedOp* op = nullptr;

    static constexpr void* const kDispatch[] = {
        &&L_Nop,
        &&L_Addiu,
        &&L_Slti,
        &&L_Sltiu,
        &&L_Andi,
        &&L_Ori,
        &&L_Xori,
        &&L_Lui,
        &&L_Addu,
        &&L_Subu,
        &&L_And,
        &&L_Or,
        &&L_Xor,
        &&L_Nor,
        &&L_Slt,
        &&L_Sltu,
        &&L_Sll,
        &&L_Srl,
        &&L_Sra,
        &&L_Rotr,
        &&L_Sllv,
        &&L_Srlv,
        &&L_Rotrv,
        &&L_Srav,
        &&L_Movz,
        &&L_Movn,
        &&L_Min,
        &&L_Max,
        &&L_Clz,
        &&L_Clo,
        &&L_Ext,
        &&L_Ins,
        &&L_Seb,
        &&L_Seh,
        &&L_Wsbh,
        &&L_Wsbw,
        &&L_Bitrev,
        &&L_Mult,
        &&L_Multu,
        &&L_Div,
        &&L_Divu,
        &&L_Mfhi,
        &&L_Mthi,
        &&L_Mflo,
        &&L_Mtlo,
        &&L_Lw,
        &&L_Sw,
        &&L_Lb,
        &&L_Lbu,
        &&L_Lh,
        &&L_Lhu,
        &&L_Sb,
        &&L_Sh,
        &&L_Lwc1,
        &&L_Swc1,
        &&L_FpuMfc1,
        &&L_FpuMtc1,
        &&L_FpuCfc1,
        &&L_FpuCtc1,
        &&L_FpuAddS,
        &&L_FpuSubS,
        &&L_FpuMulS,
        &&L_FpuDivS,
        &&L_FpuSqrtS,
        &&L_FpuAbsS,
        &&L_FpuMovS,
        &&L_FpuNegS,
        &&L_FpuRoundWS,
        &&L_FpuTruncWS,
        &&L_FpuCeilWS,
        &&L_FpuFloorWS,
        &&L_FpuCvtWS,
        &&L_FpuCvtSW,
        &&L_FpuCmpS,
        &&L_LvS,
        &&L_SvS,
        &&L_VfpuOp,
        &&L_SwAddiu,
        &&L_LwAddiu,
        &&L_WordFillLoop,
        &&L_BneSelfLoop,
        &&L_BeqSelfLoop,
        &&L_BeqNop,
        &&L_BneNop,
        &&L_BlezNop,
        &&L_BgtzNop,
        &&L_BltzNop,
        &&L_BgezNop,
        &&L_Bc1fNop,
        &&L_Bc1tNop,
        &&L_JumpNop,
        &&L_JalNop,
        &&L_JrNop,
        &&L_JrSyscall,
        &&L_BeqDs,
        &&L_BneDs,
        &&L_BlezDs,
        &&L_BgtzDs,
        &&L_BltzDs,
        &&L_BgezDs,
        &&L_Bc1fDs,
        &&L_Bc1tDs,
        &&L_BeqlDs,
        &&L_BnelDs,
        &&L_BlezlDs,
        &&L_BgtzlDs,
        &&L_BltzlDs,
        &&L_BgezlDs,
        &&L_Bc1flDs,
        &&L_Bc1tlDs,
        &&L_JumpDs,
        &&L_JalDs,
        &&L_JrDs,
        &&L_JalrDs,
        &&L_EndDelaySlotBranch,
        &&L_EndDelaySlotTaken,
        &&L_EndDelaySlotIndirect,
        &&L_EndFallthrough,
    };
    static_assert(sizeof(kDispatch) / sizeof(kDispatch[0]) == static_cast<size_t>(MicroOp::EndFallthrough) + 1u,
                  "kDispatch table size mismatch");

#define P5_NEXT() do { ++op; goto *kDispatch[static_cast<uint8_t>(op->op)]; } while (0)
#define P5_CHAIN(link_field, gen_field, target_pc)                              \
    do {                                                                        \
        CodeBlock* next_b = block->link_field;                                  \
        if (next_b && next_b->generation == block->gen_field) [[likely]] {      \
            if (cur_cycles + next_b->full_cycles <= cycle_limit) [[likely]] {   \
                block = next_b;                                                 \
                pc = next_b->start_pc;                                          \
                ops = block->ops;                                               \
                op = ops;                                                       \
                goto *kDispatch[static_cast<uint8_t>(op->op)];                  \
            }                                                                   \
            pc = (target_pc);                                                   \
            goto next_block;                                                    \
        }                                                                       \
        pc = (target_pc);                                                       \
        if (cur_cycles < cycle_limit) {                                         \
            CodeBlock* resolved = get_or_decode_block(pc);                      \
            if (resolved && resolved != block) {                                \
                block->link_field = resolved;                                   \
                block->gen_field = resolved->generation;                        \
            }                                                                   \
            if (resolved && cur_cycles + resolved->full_cycles <= cycle_limit) { \
                block = resolved;                                               \
                ops = block->ops;                                               \
                op = ops;                                                       \
                goto *kDispatch[static_cast<uint8_t>(op->op)];                  \
            }                                                                   \
        }                                                                       \
        goto next_block;                                                        \
    } while (0)

next_block:
    if (cur_cycles >= cycle_limit || state_.halted) {
        goto exit_slice;
    }

    // Inline fast lookup in 4-way set-associative (8192 sets x 4 ways) cache with first-word verification.
    {
        CodeBlock* const set_base = &code_cache_[block_cache_set(pc) * kBlockCacheWays];
        if (set_base[0].start_pc == pc) {
            block = &set_base[0];
        } else if (set_base[1].start_pc == pc) {
            block = &set_base[1];
        } else if (set_base[2].start_pc == pc) {
            block = &set_base[2];
        } else if (set_base[3].start_pc == pc) {
            block = &set_base[3];
        } else {
            block = nullptr;
        }
    }
    if (!block) [[unlikely]] {
        block = get_or_decode_block(pc);
    } else {
        const uint32_t phys = pc & psp_mem::kPhysMask;
        if (phys < PspMemory::kFastMemLimit && pages) [[likely]] {
            if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
                uint32_t w = 0u;
                std::memcpy(&w, p + (phys & PspMemory::kFastPageMask), 4u);
                if (w != block->first_word) [[unlikely]] {
                    block = get_or_decode_block(pc);
                }
            } else {
                block = nullptr;
            }
        } else {
            block = nullptr;
        }
    }

    if (!block || (cycle_limit - cur_cycles) < block->full_cycles) {
        state_.pc = pc;
        state_.next_pc = pc + 4u;
        state_.cycles = cur_cycles;
        (void)step();
        cur_cycles = state_.cycles;
        pc = state_.pc;
        if (state_.halted || (stop_flag && *stop_flag)) {
            return static_cast<uint32_t>(cur_cycles - start_cycles);
        }
        // Finish delay slot immediately if step() scheduled a branch and budget remains.
        if (state_.branch_pending && cur_cycles < cycle_limit) {
            (void)step();
            cur_cycles = state_.cycles;
            pc = state_.pc;
            if (state_.halted || (stop_flag && *stop_flag)) {
                return static_cast<uint32_t>(cur_cycles - start_cycles);
            }
        }
        goto next_block;
    }

    ops = block->ops;
    op = ops;
    goto *kDispatch[static_cast<uint8_t>(op->op)];

L_Nop:
    P5_NEXT();

L_Addiu:
    gpr[op->rd] = gpr[op->rs] + op->imm;
    P5_NEXT();
L_Slti:
    gpr[op->rd] = static_cast<int32_t>(gpr[op->rs]) < static_cast<int32_t>(op->imm) ? 1u : 0u;
    P5_NEXT();
L_Sltiu:
    gpr[op->rd] = gpr[op->rs] < op->imm ? 1u : 0u;
    P5_NEXT();
L_Andi:
    gpr[op->rd] = gpr[op->rs] & op->imm;
    P5_NEXT();
L_Ori:
    gpr[op->rd] = gpr[op->rs] | op->imm;
    P5_NEXT();
L_Xori:
    gpr[op->rd] = gpr[op->rs] ^ op->imm;
    P5_NEXT();
L_Lui:
    gpr[op->rd] = op->imm;
    P5_NEXT();

L_Addu:
    gpr[op->rd] = gpr[op->rs] + gpr[op->rt];
    P5_NEXT();
L_Subu:
    gpr[op->rd] = gpr[op->rs] - gpr[op->rt];
    P5_NEXT();
L_And:
    gpr[op->rd] = gpr[op->rs] & gpr[op->rt];
    P5_NEXT();
L_Or:
    gpr[op->rd] = gpr[op->rs] | gpr[op->rt];
    P5_NEXT();
L_Xor:
    gpr[op->rd] = gpr[op->rs] ^ gpr[op->rt];
    P5_NEXT();
L_Nor:
    gpr[op->rd] = ~(gpr[op->rs] | gpr[op->rt]);
    P5_NEXT();
L_Slt:
    gpr[op->rd] = static_cast<int32_t>(gpr[op->rs]) < static_cast<int32_t>(gpr[op->rt]) ? 1u : 0u;
    P5_NEXT();
L_Sltu:
    gpr[op->rd] = gpr[op->rs] < gpr[op->rt] ? 1u : 0u;
    P5_NEXT();
L_Sll:
    gpr[op->rd] = gpr[op->rt] << op->rs;
    P5_NEXT();
L_Srl:
    gpr[op->rd] = gpr[op->rt] >> op->rs;
    P5_NEXT();
L_Sra:
    gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(gpr[op->rt]) >> op->rs);
    P5_NEXT();
L_Rotr:
    gpr[op->rd] = std::rotr(gpr[op->rt], static_cast<int>(op->rs));
    P5_NEXT();
L_Sllv:
    gpr[op->rd] = gpr[op->rt] << (gpr[op->rs] & 31u);
    P5_NEXT();
L_Srlv:
    gpr[op->rd] = gpr[op->rt] >> (gpr[op->rs] & 31u);
    P5_NEXT();
L_Rotrv:
    gpr[op->rd] = std::rotr(gpr[op->rt], static_cast<int>(gpr[op->rs] & 31u));
    P5_NEXT();
L_Srav:
    gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(gpr[op->rt]) >> (gpr[op->rs] & 31u));
    P5_NEXT();
L_Movz:
    if (gpr[op->rt] == 0u) gpr[op->rd] = gpr[op->rs];
    P5_NEXT();
L_Movn:
    if (gpr[op->rt] != 0u) gpr[op->rd] = gpr[op->rs];
    P5_NEXT();
L_Min:
    gpr[op->rd] = static_cast<uint32_t>(std::min(static_cast<int32_t>(gpr[op->rs]), static_cast<int32_t>(gpr[op->rt])));
    P5_NEXT();
L_Max:
    gpr[op->rd] = static_cast<uint32_t>(std::max(static_cast<int32_t>(gpr[op->rs]), static_cast<int32_t>(gpr[op->rt])));
    P5_NEXT();
L_Clz:
    gpr[op->rd] = static_cast<uint32_t>(std::countl_zero(gpr[op->rs]));
    P5_NEXT();
L_Clo:
    gpr[op->rd] = static_cast<uint32_t>(std::countl_one(gpr[op->rs]));
    P5_NEXT();
L_Ext:
    gpr[op->rd] = (gpr[op->rs] >> op->rt) & op->imm;
    P5_NEXT();
L_Ins:
    gpr[op->rd] = (gpr[op->rd] & ~(op->imm << op->rt)) | ((gpr[op->rs] & op->imm) << op->rt);
    P5_NEXT();
L_Seb:
    gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(gpr[op->rt] & 0xFFu)));
    P5_NEXT();
L_Seh:
    gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(gpr[op->rt] & 0xFFFFu)));
    P5_NEXT();
L_Wsbh:
    gpr[op->rd] = swap_bytes_halfwords(gpr[op->rt]);
    P5_NEXT();
L_Wsbw:
    gpr[op->rd] = swap_bytes_word(gpr[op->rt]);
    P5_NEXT();
L_Bitrev:
    gpr[op->rd] = bit_reverse32(gpr[op->rt]);
    P5_NEXT();

L_Mult: {
    const int64_t prod = static_cast<int64_t>(static_cast<int32_t>(gpr[op->rs])) *
                         static_cast<int64_t>(static_cast<int32_t>(gpr[op->rt]));
    state_.lo = static_cast<uint32_t>(prod & 0xFFFFFFFFLL);
    state_.hi = static_cast<uint32_t>((prod >> 32) & 0xFFFFFFFFLL);
    P5_NEXT();
}
L_Multu: {
    const uint64_t prod = static_cast<uint64_t>(gpr[op->rs]) * static_cast<uint64_t>(gpr[op->rt]);
    state_.lo = static_cast<uint32_t>(prod & 0xFFFFFFFFULL);
    state_.hi = static_cast<uint32_t>((prod >> 32) & 0xFFFFFFFFULL);
    P5_NEXT();
}
L_Div: {
    const int32_t num = static_cast<int32_t>(gpr[op->rs]);
    const int32_t den = static_cast<int32_t>(gpr[op->rt]);
    if (den != 0 && !(num == INT32_MIN && den == -1)) [[likely]] {
        state_.lo = static_cast<uint32_t>(num / den);
        state_.hi = static_cast<uint32_t>(num % den);
    }
    P5_NEXT();
}
L_Divu: {
    const uint32_t num = gpr[op->rs];
    const uint32_t den = gpr[op->rt];
    if (den != 0u) [[likely]] {
        state_.lo = num / den;
        state_.hi = num % den;
    }
    P5_NEXT();
}
L_Mfhi:
    gpr[op->rd] = state_.hi;
    P5_NEXT();
L_Mthi:
    state_.hi = gpr[op->rs];
    P5_NEXT();
L_Mflo:
    gpr[op->rd] = state_.lo;
    P5_NEXT();
L_Mtlo:
    state_.lo = gpr[op->rs];
    P5_NEXT();

L_Lw: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            uint32_t val = 0u;
            std::memcpy(&val, p + (phys & PspMemory::kFastPageMask), 4u);
            gpr[op->rd] = val;
            P5_NEXT();
        }
    }
    gpr[op->rd] = memory_.read32(addr);
    P5_NEXT();
}
L_Sw: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            const uint32_t val = gpr[op->rt];
            std::memcpy(p + (phys & PspMemory::kFastPageMask), &val, 4u);
            P5_NEXT();
        }
    }
    memory_.write32(addr, gpr[op->rt]);
    P5_NEXT();
}
L_Lb: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(p[phys & PspMemory::kFastPageMask])));
            P5_NEXT();
        }
    }
    gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(memory_.read8(addr))));
    P5_NEXT();
}
L_Lbu: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            gpr[op->rd] = p[phys & PspMemory::kFastPageMask];
            P5_NEXT();
        }
    }
    gpr[op->rd] = memory_.read8(addr);
    P5_NEXT();
}
L_Lh: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 1u) == 0u) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            uint16_t val = 0u;
            std::memcpy(&val, p + (phys & PspMemory::kFastPageMask), 2u);
            gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(val)));
            P5_NEXT();
        }
    }
    gpr[op->rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(memory_.read16(addr))));
    P5_NEXT();
}
L_Lhu: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 1u) == 0u) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            uint16_t val = 0u;
            std::memcpy(&val, p + (phys & PspMemory::kFastPageMask), 2u);
            gpr[op->rd] = val;
            P5_NEXT();
        }
    }
    gpr[op->rd] = memory_.read16(addr);
    P5_NEXT();
}
L_Sb: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit) [[likely]] {
        if (uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            p[phys & PspMemory::kFastPageMask] = static_cast<uint8_t>(gpr[op->rt]);
            P5_NEXT();
        }
    }
    memory_.write8(addr, static_cast<uint8_t>(gpr[op->rt]));
    P5_NEXT();
}
L_Sh: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 1u) == 0u) [[likely]] {
        if (uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            const uint16_t val = static_cast<uint16_t>(gpr[op->rt]);
            std::memcpy(p + (phys & PspMemory::kFastPageMask), &val, 2u);
            P5_NEXT();
        }
    }
    memory_.write16(addr, static_cast<uint16_t>(gpr[op->rt]));
    P5_NEXT();
}
L_Lwc1: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            uint32_t val = 0u;
            std::memcpy(&val, p + (phys & PspMemory::kFastPageMask), 4u);
            fpr[op->rd] = val;
            P5_NEXT();
        }
    }
    fpr[op->rd] = memory_.read32(addr);
    P5_NEXT();
}
L_Swc1: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            const uint32_t val = fpr[op->rt];
            std::memcpy(p + (phys & PspMemory::kFastPageMask), &val, 4u);
            P5_NEXT();
        }
    }
    memory_.write32(addr, fpr[op->rt]);
    P5_NEXT();
}

L_FpuMfc1:
    gpr[op->rd] = fpr[op->rs];
    P5_NEXT();
L_FpuMtc1:
    fpr[op->rd] = gpr[op->rs];
    P5_NEXT();
L_FpuCfc1:
    gpr[op->rd] = (op->rs == 0u) ? 0x00003351u : ((op->rs == 31u) ? state_.fcr31 : 0u);
    P5_NEXT();
L_FpuCtc1:
    if (op->rd == 31u) state_.fcr31 = gpr[op->rs] & 0x0183FFFFu;
    P5_NEXT();
L_FpuAddS:
    fpr[op->rd] = std::bit_cast<uint32_t>(std::bit_cast<float>(fpr[op->rs]) + std::bit_cast<float>(fpr[op->rt]));
    P5_NEXT();
L_FpuSubS:
    fpr[op->rd] = std::bit_cast<uint32_t>(std::bit_cast<float>(fpr[op->rs]) - std::bit_cast<float>(fpr[op->rt]));
    P5_NEXT();
L_FpuMulS:
    fpr[op->rd] = std::bit_cast<uint32_t>(std::bit_cast<float>(fpr[op->rs]) * std::bit_cast<float>(fpr[op->rt]));
    P5_NEXT();
L_FpuDivS:
    fpr[op->rd] = std::bit_cast<uint32_t>(std::bit_cast<float>(fpr[op->rs]) / std::bit_cast<float>(fpr[op->rt]));
    P5_NEXT();
L_FpuSqrtS:
    fpr[op->rd] = std::bit_cast<uint32_t>(fmath::sqrt_f(std::bit_cast<float>(fpr[op->rs])));
    P5_NEXT();
L_FpuAbsS:
    fpr[op->rd] = fpr[op->rs] & 0x7FFFFFFFu;
    P5_NEXT();
L_FpuMovS:
    fpr[op->rd] = fpr[op->rs];
    P5_NEXT();
L_FpuNegS:
    fpr[op->rd] = fpr[op->rs] ^ 0x80000000u;
    P5_NEXT();
L_FpuRoundWS:
    fpr[op->rd] = static_cast<uint32_t>(fmath::float_to_int32_sat(std::bit_cast<float>(fpr[op->rs]), 0u));
    P5_NEXT();
L_FpuTruncWS:
    fpr[op->rd] = static_cast<uint32_t>(fmath::float_to_int32_sat(std::bit_cast<float>(fpr[op->rs]), 1u));
    P5_NEXT();
L_FpuCeilWS:
    fpr[op->rd] = static_cast<uint32_t>(fmath::float_to_int32_sat(std::bit_cast<float>(fpr[op->rs]), 2u));
    P5_NEXT();
L_FpuFloorWS:
    fpr[op->rd] = static_cast<uint32_t>(fmath::float_to_int32_sat(std::bit_cast<float>(fpr[op->rs]), 3u));
    P5_NEXT();
L_FpuCvtWS:
    fpr[op->rd] = static_cast<uint32_t>(fmath::float_to_int32_sat(std::bit_cast<float>(fpr[op->rs]), state_.fcr31 & 3u));
    P5_NEXT();
L_FpuCvtSW:
    fpr[op->rd] = std::bit_cast<uint32_t>(static_cast<float>(static_cast<int32_t>(fpr[op->rs])));
    P5_NEXT();
L_FpuCmpS: {
    const float s = std::bit_cast<float>(fpr[op->rs]);
    const float t = std::bit_cast<float>(fpr[op->rt]);
    const uint32_t cc_mask = op->imm;
    bool res = false;
    if (fmath::is_nan(s) || fmath::is_nan(t)) {
        res = (cc_mask & 0x01u) != 0u;
    } else {
        res = (((cc_mask & 0x02u) != 0u) && (s == t)) ||
              (((cc_mask & 0x04u) != 0u) && (s < t));
    }
    state_.set_cop1_cc(res);
    P5_NEXT();
}
L_LvS: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    state_.clear_vfpu_prefixes();
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            uint32_t val = 0u;
            std::memcpy(&val, p + (phys & PspMemory::kFastPageMask), 4u);
            state_.vpr[op->rd] = val;
            P5_NEXT();
        }
    }
    state_.vpr[op->rd] = memory_.read32(addr);
    P5_NEXT();
}
L_SvS: {
    const uint32_t addr = gpr[op->rs] + op->imm;
    const uint32_t phys = addr & psp_mem::kPhysMask;
    state_.clear_vfpu_prefixes();
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            const uint32_t val = state_.vpr[op->rd];
            std::memcpy(p + (phys & PspMemory::kFastPageMask), &val, 4u);
            P5_NEXT();
        }
    }
    memory_.write32(addr, state_.vpr[op->rd]);
    P5_NEXT();
}
L_VfpuOp: {
    const uint32_t winstr = op->imm;
    switch (op_field(winstr)) {
        case 0x12u: {
            bool dummy_skip = false;
            exec_cop2(winstr, dummy_skip);
            break;
        }
        case 0x18u: exec_vfpu0(winstr); break;
        case 0x19u: exec_vfpu1(winstr); break;
        case 0x1Bu: exec_vfpu3(winstr); break;
        case 0x34u: exec_vfpu4(winstr); break;
        case 0x37u: exec_vfpu5(winstr); break;
        case 0x3Cu: exec_vfpu6(winstr); break;
        default: exec_vfpu_ldst(winstr); break;
    }
    if (state_.halted) [[unlikely]] {
        pc = block->start_pc;
        goto exit_slice;
    }
    P5_NEXT();
}

L_SwAddiu: {
    const uint32_t addr = gpr[op->rs];
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            const uint32_t val = gpr[op->rt];
            std::memcpy(p + (phys & PspMemory::kFastPageMask), &val, 4u);
            gpr[op->rs] = addr + op->imm;
            P5_NEXT();
        }
    }
    memory_.write32(addr, gpr[op->rt]);
    gpr[op->rs] = addr + op->imm;
    P5_NEXT();
}

L_LwAddiu: {
    const uint32_t addr = gpr[op->rs];
    const uint32_t phys = addr & psp_mem::kPhysMask;
    if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
        if (const uint8_t* p = pages[phys >> PspMemory::kFastPageShift]) [[likely]] {
            uint32_t val = 0u;
            std::memcpy(&val, p + (phys & PspMemory::kFastPageMask), 4u);
            gpr[op->rd] = val;
            gpr[op->rs] = addr + op->imm;
            P5_NEXT();
        }
    }
    gpr[op->rd] = memory_.read32(addr);
    gpr[op->rs] = addr + op->imm;
    P5_NEXT();
}

L_WordFillLoop: {
    uint32_t ptr = gpr[op->rs];
    const uint32_t end_addr = gpr[op->rd];
    const uint32_t val = gpr[op->rt];
    for (;;) {
        const uint32_t phys = ptr & psp_mem::kPhysMask;
        const uint32_t diff = end_addr - ptr;
        if (phys < PspMemory::kFastMemLimit && (phys & 3u) == 0u &&
            (diff & 3u) == 0u && diff != 0u) [[likely]] {
            uint8_t* page = pages[phys >> PspMemory::kFastPageShift];
            if (page) [[likely]] {
                const uint32_t page_off = phys & PspMemory::kFastPageMask;
                const uint32_t words_in_page = (PspMemory::kFastPageSize - page_off) >> 2;
                const uint32_t words_to_end = diff >> 2;
                const uint32_t max_budget = static_cast<uint32_t>((cycle_limit - cur_cycles) >> 2);
                const uint32_t n = std::min(words_in_page, std::min(words_to_end, max_budget));
                if (n > 0u) [[likely]] {
                    auto* dst = reinterpret_cast<uint32_t*>(page + page_off);
                    for (uint32_t i = 0u; i < n; ++i) {
                        dst[i] = val;
                    }
                    ptr += n * 4u;
                    cur_cycles += static_cast<uint64_t>(n) * 4u;
                    if (ptr == end_addr) {
                        gpr[op->rs] = ptr;
                        P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
                    }
                    if (cur_cycles + 4u > cycle_limit) {
                        gpr[op->rs] = ptr;
                        pc = block->start_pc;
                        goto exit_slice;
                    }
                    continue;
                }
            }
        }
        // Fallback for unaligned/faulting/wraparound single iteration.
        memory_.fast_write32(ptr, val);
        ptr += 4u;
        cur_cycles += 4u;
        if (ptr == end_addr) {
            gpr[op->rs] = ptr;
            P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
        }
        if (cur_cycles + 4u > cycle_limit) {
            gpr[op->rs] = ptr;
            pc = block->start_pc;
            goto exit_slice;
        }
    }
}

L_BneSelfLoop:
    cur_cycles += block->full_cycles;
    if (gpr[op->rs] != gpr[op->rt]) [[likely]] {
        if (cur_cycles + block->full_cycles <= cycle_limit) [[likely]] {
            op = ops;
            goto *kDispatch[static_cast<uint8_t>(op->op)];
        }
        pc = block->start_pc;
        goto exit_slice;
    }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);

L_BeqSelfLoop:
    cur_cycles += block->full_cycles;
    if (gpr[op->rs] == gpr[op->rt]) [[likely]] {
        if (cur_cycles + block->full_cycles <= cycle_limit) [[likely]] {
            op = ops;
            goto *kDispatch[static_cast<uint8_t>(op->op)];
        }
        pc = block->start_pc;
        goto exit_slice;
    }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);

L_BeqNop:
    cur_cycles += block->full_cycles;
    if (gpr[op->rs] == gpr[op->rt]) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BneNop:
    cur_cycles += block->full_cycles;
    if (gpr[op->rs] != gpr[op->rt]) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BlezNop:
    cur_cycles += block->full_cycles;
    if (static_cast<int32_t>(gpr[op->rs]) <= 0) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BgtzNop:
    cur_cycles += block->full_cycles;
    if (static_cast<int32_t>(gpr[op->rs]) > 0) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BltzNop:
    cur_cycles += block->full_cycles;
    if (static_cast<int32_t>(gpr[op->rs]) < 0) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BgezNop:
    cur_cycles += block->full_cycles;
    if (static_cast<int32_t>(gpr[op->rs]) >= 0) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_Bc1fNop:
    cur_cycles += block->full_cycles;
    if (!state_.cop1_cc()) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_Bc1tNop:
    cur_cycles += block->full_cycles;
    if (state_.cop1_cc()) { P5_CHAIN(link_taken, link_taken_gen, op->imm); }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_JumpNop:
    cur_cycles += block->full_cycles;
    P5_CHAIN(link_taken, link_taken_gen, op->imm);
L_JalNop:
    cur_cycles += block->full_cycles;
    gpr[31u] = block->end_pc;
    P5_CHAIN(link_taken, link_taken_gen, op->imm);
L_JrNop:
    cur_cycles += block->full_cycles;
    pc = gpr[op->rs];
    goto next_block;

L_JrSyscall: {
    const uint32_t ret_pc = gpr[31u];
    cur_cycles += 2u;
    state_.cycles = cur_cycles;
    state_.pc = block->start_pc + 4u;
    state_.in_delay_slot = true;
    state_.branch_pending = false;
    if (syscall_cb_) {
        syscall_cb_(state_, memory_, op->imm, syscall_user_data_);
    } else {
        state_.halted = true;
    }
    state_.in_delay_slot = false;
    if (state_.halted) {
        return static_cast<uint32_t>(cur_cycles - start_cycles);
    }
    pc = ret_pc;
    state_.pc = pc;
    state_.next_pc = pc + 4u;
    if (stop_flag && *stop_flag) {
        return static_cast<uint32_t>(cur_cycles - start_cycles);
    }
    goto next_block;
}

L_BeqDs:
    latched_taken = (gpr[op->rs] == gpr[op->rt]);
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();
L_BneDs:
    latched_taken = (gpr[op->rs] != gpr[op->rt]);
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();
L_BlezDs:
    latched_taken = (static_cast<int32_t>(gpr[op->rs]) <= 0);
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();
L_BgtzDs:
    latched_taken = (static_cast<int32_t>(gpr[op->rs]) > 0);
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();
L_BltzDs:
    latched_taken = (static_cast<int32_t>(gpr[op->rs]) < 0);
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();
L_BgezDs:
    latched_taken = (static_cast<int32_t>(gpr[op->rs]) >= 0);
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();
L_Bc1fDs:
    latched_taken = !state_.cop1_cc();
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();
L_Bc1tDs:
    latched_taken = state_.cop1_cc();
    latched_pc = latched_taken ? op->imm : block->end_pc;
    P5_NEXT();

L_BeqlDs:
    if (gpr[op->rs] == gpr[op->rt]) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BnelDs:
    if (gpr[op->rs] != gpr[op->rt]) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BlezlDs:
    if (static_cast<int32_t>(gpr[op->rs]) <= 0) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BgtzlDs:
    if (static_cast<int32_t>(gpr[op->rs]) > 0) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BltzlDs:
    if (static_cast<int32_t>(gpr[op->rs]) < 0) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_BgezlDs:
    if (static_cast<int32_t>(gpr[op->rs]) >= 0) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_Bc1flDs:
    if (!state_.cop1_cc()) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);
L_Bc1tlDs:
    if (state_.cop1_cc()) { latched_pc = op->imm; P5_NEXT(); }
    cur_cycles += block->full_cycles - 1u;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, block->end_pc);

L_JumpDs:
    latched_pc = op->imm;
    P5_NEXT();
L_JalDs:
    gpr[31u] = block->end_pc;
    latched_pc = op->imm;
    P5_NEXT();
L_JrDs:
    latched_pc = gpr[op->rs];
    P5_NEXT();
L_JalrDs: {
    const uint32_t target = gpr[op->rs];
    if (op->rd != 0u) gpr[op->rd] = block->end_pc;
    latched_pc = target;
    P5_NEXT();
}

L_EndDelaySlotBranch:
    cur_cycles += block->full_cycles;
    if (latched_pc == block->start_pc && cur_cycles + block->full_cycles <= cycle_limit) [[likely]] {
        op = ops;
        goto *kDispatch[static_cast<uint8_t>(op->op)];
    }
    if (latched_taken) {
        P5_CHAIN(link_taken, link_taken_gen, latched_pc);
    }
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, latched_pc);

L_EndDelaySlotTaken:
    cur_cycles += block->full_cycles;
    if (latched_pc == block->start_pc && cur_cycles + block->full_cycles <= cycle_limit) [[likely]] {
        op = ops;
        goto *kDispatch[static_cast<uint8_t>(op->op)];
    }
    P5_CHAIN(link_taken, link_taken_gen, latched_pc);

L_EndDelaySlotIndirect:
    cur_cycles += block->full_cycles;
    pc = latched_pc;
    goto next_block;

L_EndFallthrough:
    cur_cycles += block->full_cycles;
    P5_CHAIN(link_fallthrough, link_fallthrough_gen, op->imm);

#undef P5_CHAIN
#undef P5_NEXT

exit_slice:
    state_.pc = pc;
    state_.next_pc = pc + 4u;
    state_.cycles = cur_cycles;
    return static_cast<uint32_t>(cur_cycles - start_cycles);
}

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

uint64_t AllegrexCpu::run(uint64_t max_cycles) {
    uint64_t executed = 0u;
    while (executed < max_cycles && !state_.halted) {
        const uint64_t rem = max_cycles - executed;
        const uint32_t chunk = rem > 0x40000000ULL ? 0x40000000u : static_cast<uint32_t>(rem);
        const uint32_t ran = run_slice(chunk, nullptr);
        if (ran == 0u) {
            break;
        }
        executed += ran;
    }
    return executed;
}

}  // namespace p5psp::core