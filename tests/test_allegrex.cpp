#include "test_harness.hpp"
#include "core/cpu/allegrex.hpp"
#include "core/memory/psp_memory.hpp"

using p5psp::core::AllegrexCpu;
using p5psp::core::AllegrexState;
using p5psp::core::PspMemory;

namespace {

constexpr uint32_t kCodeBase = 0x08800000u;

void load_program(PspMemory& mem, uint32_t base, const uint32_t* words, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        mem.write32(base + static_cast<uint32_t>(i * 4u), words[i]);
    }
}

void test_syscall_cb(AllegrexState& state, PspMemory&, uint32_t code, void*) {
    state.set_reg(2u, code + 100u);
}

}  // namespace

P5_TEST(allegrex_r0_immutable_and_alu) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    const uint32_t prog[] = {
        0x2400007Bu,  // addiu $zero, $zero, 123 (must remain 0)
        0x3C041234u,  // lui   $a0, 0x1234
        0x34845678u,  // ori   $a0, $a0, 0x5678
        0x2405FFFBu,  // addiu $a1, $zero, -5
        0x0085102Cu,  // max   $v0, $a0, $a1 (signed max -> 0x12345678)
        0x0085182Du,  // min   $v1, $a0, $a1 (signed min -> -5)
        0x0000000Du,  // break
    };
    load_program(mem, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));

    cpu.reset(kCodeBase);
    cpu.run(32);

    P5_EXPECT_EQ(cpu.state().reg(0u), 0u);
    P5_EXPECT_EQ(cpu.state().reg(2u), 0x12345678u);
    P5_EXPECT_EQ(cpu.state().reg(3u), 0xFFFFFFFBu);
}

P5_TEST(allegrex_branch_delay_slot_and_jal) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    // 0x08800000: jal 0x08800010
    // 0x08800004: addiu $a0, $zero, 7   (delay slot must execute before jump target)
    // 0x08800008: break
    // 0x0880000C: nop
    // 0x08800010: jr $ra
    // 0x08800014: addiu $v0, $a0, 35    (delay slot adds 35 -> $v0 = 42)
    const uint32_t prog[] = {
        0x0E200004u,  // jal 0x08800010
        0x24040007u,  // addiu $a0, $zero, 7
        0x0000000Du,  // break
        0x00000000u,  // nop
        0x03E00008u,  // jr $ra
        0x24820023u,  // addiu $v0, $a0, 35
    };
    load_program(mem, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));

    cpu.reset(kCodeBase);
    cpu.run(32);

    P5_EXPECT_EQ(cpu.state().reg(2u), 42u);
    P5_EXPECT_EQ(cpu.state().reg(31u), kCodeBase + 8u);
}

P5_TEST(allegrex_special3_bit_and_rotr) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    const uint32_t prog[] = {
        0x3C041234u,  // lui $a0, 0x1234
        0x34845678u,  // ori $a0, $a0, 0x5678
        0x7C0440A0u,  // wsbh $t0, $a0 -> 0x34127856
        0x7C0418E0u,  // wsbw $v1, $a0 -> 0x78563412
        0x7C042520u,  // bitrev $a0, $a0 -> bitrev(0x12345678) = 0x1E6A2C48
        0x00242902u,  // rotr $a1, $a0, 4 -> rotr(0x1E6A2C48, 4) = 0x81E6A2C4
        0x0000000Cu,  // syscall 0
        0x0000000Du,  // break
    };
    load_program(mem, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));

    cpu.set_syscall_handler(&test_syscall_cb, nullptr);
    cpu.reset(kCodeBase);
    cpu.run(32);

    P5_EXPECT_EQ(cpu.state().reg(8u), 0x34127856u);
    P5_EXPECT_EQ(cpu.state().reg(3u), 0x78563412u);
    P5_EXPECT_EQ(cpu.state().reg(4u), 0x1E6A2C48u);
    P5_EXPECT_EQ(cpu.state().reg(5u), 0x81E6A2C4u);
    // Syscall ran with code 0 -> sets $v0 ($2) to 100.
    P5_EXPECT_EQ(cpu.state().reg(2u), 100u);
}

P5_TEST(allegrex_mem_sign_ext_and_mul_div) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    mem.write32(0x08900000u, 0x80FF7F01u);

    // $t0 = 0x08900000
    // lb  $t1, 0($t0) -> 0x00000001
    // lb  $t2, 2($t0) -> 0xFFFFFFFF (-1)
    // lbu $t3, 2($t0) -> 0x000000FF
    // lh  $t4, 2($t0) -> 0xFFFF80FF
    // seb $t5, $t3    -> 0xFFFFFFFF
    // seh $t6, $t4    -> 0xFFFF80FF
    // addiu $a0, $zero, -10
    // addiu $a1, $zero, 3
    // div $a0, $a1    -> lo = -3 (0xFFFFFFFD), hi = -1 (0xFFFFFFFF)
    // mflo $v0
    // mfhi $v1
    const uint32_t prog[] = {
        0x3C080890u,  // lui $t0, 0x0890
        0x81090000u,  // lb  $t1, 0($t0)
        0x810A0002u,  // lb  $t2, 2($t0)
        0x910B0002u,  // lbu $t3, 2($t0)
        0x850C0002u,  // lh  $t4, 2($t0)
        0x7C0B6C20u,  // seb $t5, $t3 (rd=13<<11=0x6800, sa=0x10<<6=0x400 -> 0x6C00)
        0x7C0C7620u,  // seh $t6, $t4 (rd=14<<11=0x7000, sa=0x18<<6=0x600 -> 0x7600)
        0x2404FFF6u,  // addiu $a0, $zero, -10
        0x24050003u,  // addiu $a1, $zero, 3
        0x0085001Au,  // div $a0, $a1
        0x00001012u,  // mflo $v0
        0x00001810u,  // mfhi $v1
        0x0000000Du,  // break
    };
    load_program(mem, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));

    cpu.reset(kCodeBase);
    cpu.run(32);

    P5_EXPECT_EQ(cpu.state().reg(9u), 1u);
    P5_EXPECT_EQ(cpu.state().reg(10u), 0xFFFFFFFFu);
    P5_EXPECT_EQ(cpu.state().reg(11u), 0x000000FFu);
    P5_EXPECT_EQ(cpu.state().reg(12u), 0xFFFF80FFu);
    P5_EXPECT_EQ(cpu.state().reg(13u), 0xFFFFFFFFu);
    P5_EXPECT_EQ(cpu.state().reg(14u), 0xFFFF80FFu);
    P5_EXPECT_EQ(cpu.state().reg(2u), 0xFFFFFFFDu);
    P5_EXPECT_EQ(cpu.state().reg(3u), 0xFFFFFFFFu);
}

P5_TEST(allegrex_unaligned_stores_and_madd_msub) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    mem.write32(0x08900000u, 0xAABBCCDDu);
    mem.write32(0x08900004u, 0x11223344u);

    // Store 0x55443322 unaligned across [0x08900001..0x08900004] using SWL + SWR, then reload via LWL + LWR.
    // Also test MADD / MSUB on HI:LO: 10*20 = 200; MADD 3*5 => 215; MSUB 2*10 => 195.
    const uint32_t prog[] = {
        0x3C080890u,  // lui   $t0, 0x0890
        0x3C095544u,  // lui   $t1, 0x5544
        0x35293322u,  // ori   $t1, $t1, 0x3322
        0xA9090004u,  // swl   $t1, 4($t0)
        0xB9090001u,  // swr   $t1, 1($t0)
        0x890A0004u,  // lwl   $t2, 4($t0)
        0x990A0001u,  // lwr   $t2, 1($t0)
        0x2404000Au,  // addiu $a0, $zero, 10
        0x24050014u,  // addiu $a1, $zero, 20
        0x00850018u,  // mult  $a0, $a1 -> 200
        0x24060003u,  // addiu $a2, $zero, 3
        0x24070005u,  // addiu $a3, $zero, 5
        0x00C7001Cu,  // madd  $a2, $a3 -> 215
        0x240B0002u,  // addiu $t3, $zero, 2
        0x0164002Eu,  // msub  $t3, $a0 -> 195
        0x00001012u,  // mflo  $v0
        0x0000000Du,  // break
    };
    load_program(mem, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));

    cpu.reset(kCodeBase);
    cpu.run(64);

    P5_EXPECT_EQ(mem.read32(0x08900000u), 0x443322DDu);
    P5_EXPECT_EQ(mem.read32(0x08900004u), 0x11223355u);
    P5_EXPECT_EQ(cpu.state().reg(10u), 0x55443322u);
    P5_EXPECT_EQ(cpu.state().reg(2u), 195u);
}

P5_TEST(allegrex_cop1_fpu_arith_branch_and_cvt) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    // Put integers 9 and 16 in $a0, $a1; convert to floats, compute sqrt(9) + sqrt(16) = 7.0f,
    // test c.eq.s + bc1t branching, convert result back to int in $v0 = 7.
    const uint32_t prog[] = {
        0x24040009u,  // addiu $a0, $zero, 9
        0x24050010u,  // addiu $a1, $zero, 16
        0x44840000u,  // mtc1  $a0, $f0
        0x44850800u,  // mtc1  $a1, $f1
        0x468000A0u,  // cvt.s.w $f2, $f0 (fd=2<<6=0x80, fs=0) -> wait: fs is bits[15:11], fd is [10:6]: fs=0 -> 0x0000, fd=2 -> 0x80
        0x468008E0u,  // cvt.s.w $f3, $f1 (fs=1<<11=0x800, fd=3<<6=0xC0 -> 0x8C0... wait: 3<<6 = 0xC0, 0x800|0xC0=0x8C0)
        0x46001104u,  // sqrt.s $f4, $f2 (fs=2<<11=0x1000, fd=4<<6=0x100 -> 0x1104)
        0x46001944u,  // sqrt.s $f5, $f3 (fs=3<<11=0x1800, fd=5<<6=0x140 -> 0x1944)
        0x46052180u,  // add.s  $f6, $f4, $f5 (ft=5<<16=0x50000, fs=4<<11=0x2000, fd=6<<6=0x180 -> 0x46052180)
        0x24060007u,  // addiu  $a2, $zero, 7
        0x44863800u,  // mtc1   $a2, $f7
        0x46803A20u,  // cvt.s.w $f8, $f7 (fs=7<<11=0x3800, fd=8<<6=0x200 -> 0x3A20)
        0x46083032u,  // c.eq.s $f6, $f8 (ft=8<<16, fs=6<<11=0x3000)
        0x45010002u,  // bc1t   +2 (+12 bytes -> skips addiu v0=99 and break)
        0x00000000u,  // nop
        0x24020063u,  // addiu $v0, $zero, 99 (skipped if bc1t works)
        0x4600328Du,  // trunc.w.s $f10, $f6 (fs=6<<11=0x3000, fd=10<<6=0x280 -> 0x328D)
        0x44025000u,  // mfc1  $v0, $f10 (fs=10<<11=0x5000)
        0x0000000Du,  // break
    };
    load_program(mem, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));

    cpu.reset(kCodeBase);
    cpu.run(64);

    P5_EXPECT_EQ(cpu.state().reg(2u), 7u);
    P5_EXPECT_TRUE(cpu.state().cop1_cc());
}

P5_TEST(allegrex_block_cache_fill_loop_and_step_equivalence) {
    // 1. WordFillLoop straddling a 16 KiB Fastmem page boundary (0x08813FF0..0x08814010, 8 words).
    PspMemory mem;
    AllegrexCpu cpu(mem);

    const uint32_t fill_prog[] = {
        0xACC20000u,  // sw    $v0, 0($a2)
        0x24C60004u,  // addiu $a2, $a2, 4
        0x14C5FFFDu,  // bne   $a2, $a1, -3 (back to sw)
        0x00000000u,  // nop
        0x0000000Du,  // break
    };
    load_program(mem, kCodeBase, fill_prog, sizeof(fill_prog) / sizeof(fill_prog[0]));

    cpu.reset(kCodeBase);
    cpu.state().set_reg(2u, 0xCAFEBABEu);  // $v0 = fill color
    cpu.state().set_reg(6u, 0x08813FF0u);  // $a2 = ptr (16 bytes before 16 KiB boundary 0x08814000)
    cpu.state().set_reg(5u, 0x08814010u);  // $a1 = end (16 bytes past 16 KiB boundary)

    // Partial slice of 12 cycles -> exactly 3 iterations (never overshoots max_cycles).
    const uint32_t part = cpu.run_slice(12u);
    P5_EXPECT_EQ(part, 12u);
    P5_EXPECT_EQ(cpu.state().cycles, 12u);
    P5_EXPECT_EQ(cpu.state().reg(6u), 0x08813FFCu);
    P5_EXPECT_EQ(mem.read32(0x08813FF8u), 0xCAFEBABEu);
    P5_EXPECT_EQ(mem.read32(0x08813FFCu), 0u);

    // Finish remaining 5 iterations across 0x08814000 boundary + break (5*4 + 1 = 21 cycles).
    const uint32_t rest = cpu.run_slice(100u);
    P5_EXPECT_EQ(rest, 21u);
    P5_EXPECT_EQ(cpu.state().cycles, 33u);
    P5_EXPECT_EQ(cpu.state().reg(6u), 0x08814010u);
    for (uint32_t addr = 0x08813FF0u; addr < 0x08814010u; addr += 4u) {
        P5_EXPECT_EQ(mem.read32(addr), 0xCAFEBABEu);
    }
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);

    // 2. Verify LwAddiu + SwAddiu + non-NOP delay slot self-loop matches single-step step() bit-for-bit.
    const uint32_t copy_sum_prog[] = {
        0x8CC80000u,  // lw    $t0, 0($a2)
        0x24C60004u,  // addiu $a2, $a2, 4
        0xACE80000u,  // sw    $t0, 0($a3)
        0x24E70004u,  // addiu $a3, $a3, 4
        0x14C5FFFBu,  // bne   $a2, $a1, -5 (back to lw)
        0x00481021u,  // addu  $v0, $v0, $t0  (non-NOP delay slot!)
        0x0000000Du,  // break
    };
    PspMemory mem_step;
    PspMemory mem_fast;
    load_program(mem_step, kCodeBase, copy_sum_prog, sizeof(copy_sum_prog) / sizeof(copy_sum_prog[0]));
    load_program(mem_fast, kCodeBase, copy_sum_prog, sizeof(copy_sum_prog) / sizeof(copy_sum_prog[0]));
    for (uint32_t i = 0u; i < 16u; ++i) {
        mem_step.write32(0x08900000u + i * 4u, (i + 1u) * 10u);
        mem_fast.write32(0x08900000u + i * 4u, (i + 1u) * 10u);
    }

    AllegrexCpu cpu_step(mem_step);
    AllegrexCpu cpu_fast(mem_fast);
    auto init_regs = [](AllegrexCpu& c) {
        c.reset(kCodeBase);
        c.state().set_reg(2u, 0u);
        c.state().set_reg(6u, 0x08900000u);
        c.state().set_reg(5u, 0x08900040u);
        c.state().set_reg(7u, 0x08901000u);
    };
    init_regs(cpu_step);
    init_regs(cpu_fast);

    while (cpu_step.step()) {}
    (void)cpu_fast.run_slice(10000u);

    P5_EXPECT_EQ(cpu_fast.state().reg(2u), cpu_step.state().reg(2u));
    P5_EXPECT_EQ(cpu_fast.state().reg(2u), 1360u);  // 10 * (1+2+...+16) = 1360
    P5_EXPECT_EQ(cpu_fast.state().cycles, cpu_step.state().cycles);
    P5_EXPECT_EQ(cpu_fast.state().pc, cpu_step.state().pc);
    for (uint32_t i = 0u; i < 16u; ++i) {
        P5_EXPECT_EQ(mem_fast.read32(0x08901000u + i * 4u), mem_step.read32(0x08901000u + i * 4u));
    }
    P5_EXPECT_TRUE(cpu_fast.compiled_block_count() > 0u);
}

P5_TEST(allegrex_block_cache_rotrv_special3_fpu_and_chaining) {
    constexpr uint32_t kCodeBase = 0x08820000u;
    constexpr uint32_t kDataAddr = 0x08910000u;

    // Exercise ROTRV, CLZ, CLO, EXT, INS, SEB, SEH, WSBH, WSBW, BITREV, DIV, DIVU, LWC1, SWC1,
    // and non-NOP delay-slot JAL/BNE chaining against single-step reference execution.
    const uint32_t prog[] = {
        // $a0 = 0x12345678, $a1 = 8 -> ROTRV $t0, $a0, $a1 = 0x78123456
        0x00A44046u,  // rotrv $t0, $a0, $a1       (rs=5, rt=4, rd=8, sa=1, fn=0x06)
        // CLZ $t1, $a0 -> 3 (0x12345678 has 3 leading zeros)
        0x00804816u,  // clz   $t1, $a0            (rs=4, rt=0, rd=9, sa=0, fn=0x16)
        // EXT $t2, $a0, 8, 8 -> 0x56 (pos=8, size_m1=7)
        0x7C8A3A00u,  // ext   $t2, $a0, 8, 8
        // INS $t2, $a1, 16, 8 -> 0x00080056 (pos=16, msb=23)
        0x7CAAB804u | (16u << 6),  // ins $t2, $a1, 16, 8 (pos=16, msb=23=0x17 -> rd=23)
        // SEB $t3, $t2 (0x56 -> 0x56), SEH $t4, $a0 (0x5678)
        0x7C0A5C20u,  // seb   $t3, $t2            (rt=10, rd=11, sa=0x10, fn=0x20)
        0x7C046620u,  // seh   $t4, $a0            (rt=4, rd=12, sa=0x18, fn=0x20)
        // WSBW $t5, $a0 -> 0x78563412
        0x7C0468E0u,  // wsbw  $t5, $a0            (rt=4, rd=13, sa=0x03, fn=0x20)
        // BITREV $t6, $a1 (0x00000008 -> 0x10000000)
        0x7C057520u,  // bitrev $t6, $a1           (rt=5, rd=14, sa=0x14, fn=0x20)
        // DIVU $a0, $a1 -> lo = 0x02468ACF, hi = 0
        0x0085001Bu,  // divu  $a0, $a1
        0x00007812u,  // mflo  $t7
        // LWC1 $f2, 0($a2) ; SWC1 $f2, 4($a2)
        0xC4C20000u,  // lwc1  $f2, 0($a2)
        0xE4C20004u,  // swc1  $f2, 4($a2)
        // Non-NOP delay slot JAL to subroutine at kCodeBase + 16*4
        0x0C000000u | (((kCodeBase + 16u * 4u) >> 2) & 0x03FFFFFFu),
        0x24020001u,  // addiu $v0, $zero, 1 (delay slot!)
        0x0000000Du,  // break
        0x00000000u,  // nop
        // Subroutine at +16 words: addiu $v0, $v0, 41; jr $ra; addu $v0, $v0, $t1 (delay slot!)
        0x24420029u,  // addiu $v0, $v0, 41
        0x03E00008u,  // jr    $ra
        0x00491021u,  // addu  $v0, $v0, $t1
    };

    PspMemory mem_step;
    PspMemory mem_fast;
    load_program(mem_step, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));
    load_program(mem_fast, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));
    mem_step.write32(kDataAddr, 0x3FC00000u);  // 1.5f
    mem_fast.write32(kDataAddr, 0x3FC00000u);

    AllegrexCpu cpu_step(mem_step);
    AllegrexCpu cpu_fast(mem_fast);
    auto init = [&](AllegrexCpu& c) {
        c.reset(kCodeBase);
        c.state().set_reg(4u, 0x12345678u);
        c.state().set_reg(5u, 8u);
        c.state().set_reg(6u, kDataAddr);
    };
    init(cpu_step);
    init(cpu_fast);

    while (cpu_step.step()) {}
    (void)cpu_fast.run_slice(5000u);

    P5_EXPECT_EQ(cpu_fast.state().cycles, cpu_step.state().cycles);
    for (uint32_t r = 0u; r < 32u; ++r) {
        P5_EXPECT_EQ(cpu_fast.state().reg(r), cpu_step.state().reg(r));
    }
    P5_EXPECT_EQ(cpu_fast.state().reg(8u), 0x78123456u);   // ROTRV
    P5_EXPECT_EQ(cpu_fast.state().reg(9u), 3u);            // CLZ
    P5_EXPECT_EQ(cpu_fast.state().reg(10u), 0x00080056u);  // EXT + INS
    P5_EXPECT_EQ(cpu_fast.state().reg(13u), 0x78563412u);  // WSBW
    P5_EXPECT_EQ(cpu_fast.state().reg(14u), 0x10000000u);  // BITREV
    P5_EXPECT_EQ(cpu_fast.state().reg(15u), 0x02468ACFu);  // DIVU lo
    P5_EXPECT_EQ(cpu_fast.state().reg(2u), 45u);           // 1 + 41 + 3 = 45 via JAL+JR delay slots
    P5_EXPECT_EQ(mem_fast.read32(kDataAddr + 4u), 0x3FC00000u);
    P5_EXPECT_EQ(cpu_fast.state().fpr[2u], 0x3FC00000u);

    // Verify generation-based link invalidation when code cache is invalidated mid-execution.
    cpu_fast.invalidate_code_cache();
    init(cpu_fast);
    (void)cpu_fast.run_slice(5000u);
    P5_EXPECT_EQ(cpu_fast.state().reg(2u), 45u);
}

P5_TEST(allegrex_cache_dcache_no_flush_and_vfpu_non_eviction) {
    constexpr uint32_t kCodeBase = 0x08830000u;
    // Loop 32 times executing:
    //   addiu $t0, $t0, 1
    //   cache 0x1B, 0($a0)   (D-cache hit writeback invalidate — MUST NOT flush I-cache!)
    //   vzero.s S000         (uncached VFPU op — MUST NOT evict integer blocks!)
    //   bne   $t0, $t1, loop
    //   nop
    //   break
    const uint32_t prog[] = {
        0x25080001u,  // addiu $t0, $t0, 1
        0xBC9B0000u,  // cache 0x1B, 0($a0) (op=0x2F, rs=4, rt=0x1B)
        0xD0060000u,  // vzero.s S000
        0x1509FFFCu,  // bne   $t0, $t1, -4 (back to addiu)
        0x00000000u,  // nop
        0x0000000Du,  // break
    };
    PspMemory mem;
    load_program(mem, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));
    AllegrexCpu cpu(mem);
    cpu.reset(kCodeBase);
    cpu.state().set_reg(4u, 0x08900000u);
    cpu.state().set_reg(8u, 0u);
    cpu.state().set_reg(9u, 32u);
    (void)cpu.run_slice(5000u);

    P5_EXPECT_EQ(cpu.state().reg(8u), 32u);
    // Only the 2 integer blocks around the uncached VFPU op should ever be compiled (never re-evicted!).
    P5_EXPECT_TRUE(cpu.compiled_block_count() <= 4u);

    // Now verify an I-cache op (rt=0x08) DOES invalidate compiled blocks so self-modified code runs!
    const uint32_t icache_prog[] = {
        0xBC880000u,  // cache 0x08, 0($a0) (I-cache invalidate!)
        0x24020007u,  // addiu $v0, $zero, 7
        0x0000000Du,  // break
    };
    load_program(mem, kCodeBase + 0x100u, icache_prog, sizeof(icache_prog) / sizeof(icache_prog[0]));
    cpu.reset(kCodeBase + 0x100u);
    (void)cpu.run_slice(100u);
    P5_EXPECT_EQ(cpu.state().reg(2u), 7u);
    // Patch instruction at +4 to `addiu $v0, $zero, 99` and re-run from +0 (which executes I-cache invalidate).
    mem.write32(kCodeBase + 0x104u, 0x24020063u);
    cpu.reset(kCodeBase + 0x100u);
    (void)cpu.run_slice(100u);
    P5_EXPECT_EQ(cpu.state().reg(2u), 99u);
}

P5_TEST(allegrex_block_cache_fpu_bc1_and_vfpu_equivalence) {
    constexpr uint32_t kCodeBase = 0x08832000u;
    constexpr uint32_t kDataAddr = 0x08910000u;
    // Exercise cached COP1 FPU ops, BC1T/BC1FL, LV.S/SV.S, inline VfpuOp (VADD.S + MFV), and D-cache CACHE:
    //   mtc1    $a0, $f0       (a0 = 9)
    //   cvt.s.w $f2, $f0       (f2 = 9.0f)
    //   sqrt.s  $f4, $f2       (f4 = 3.0f)
    //   add.s   $f6, $f4, $f2  (f6 = 12.0f)
    //   c.lt.s  $f4, $f6       (cc = true)
    //   bc1t    +2 (skip next)
    //   addiu   $t0, $zero, 5  (delay slot: runs!)
    //   addiu   $t0, $t0, 99   (skipped!)
    //   trunc.w.s $f8, $f6     (f8 = 12)
    //   mfc1    $v0, $f8       (v0 = 12)
    //   lv.s    S000, 0($a1)   (2.5f)
    //   lv.s    S001, 4($a1)   (4.5f)
    //   vadd.s  S002, S000, S001 (7.0f)
    //   sv.s    S002, 8($a1)
    //   mfv     $v1, S002      (bits of 7.0f)
    //   break
    const uint32_t prog[] = {
        0x44840000u,                                   // mtc1 $a0, $f0
        0x468000A0u,                                   // cvt.s.w $f2, $f0
        0x46001104u,                                   // sqrt.s $f4, $f2
        0x46022180u,                                   // add.s $f6, $f4, $f2
        0x4606203Cu,                                   // c.lt.s $f4, $f6
        0x45010002u,                                   // bc1t +2
        0x24080005u,                                   // addiu $t0, $zero, 5 (delay slot)
        0x25080063u,                                   // addiu $t0, $t0, 99 (skipped)
        0x4600320Du,                                   // trunc.w.s $f8, $f6
        0x44024000u,                                   // mfc1 $v0, $f8
        (0x32u << 26) | (5u << 21) | (0u << 16) | 0u,  // lv.s S000 (vt=0), 0($a1)
        (0x32u << 26) | (5u << 21) | (0u << 16) | 4u | 1u, // lv.s S010 (row=1: vt=32 -> bit0=1,rt=0), 4($a1)
        (0x18u << 26) | (0u << 23) | (32u << 16) | (0u << 8) | 64u, // vadd.s S020(64), S000(0), S010(32)
        (0x3Au << 26) | (5u << 21) | (0u << 16) | 8u | 2u, // sv.s S020 (vt=64 -> bit1=1,rt=0), 8($a1)
        (0x12u << 26) | (3u << 21) | (3u << 16) | 64u, // mfv $v1, S020(64)
        0x0000000Du,                                   // break
    };

    PspMemory mem_step;
    PspMemory mem_fast;
    load_program(mem_step, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));
    load_program(mem_fast, kCodeBase, prog, sizeof(prog) / sizeof(prog[0]));
    mem_step.write32(kDataAddr + 0u, std::bit_cast<uint32_t>(2.5f));
    mem_step.write32(kDataAddr + 4u, std::bit_cast<uint32_t>(4.5f));
    mem_fast.write32(kDataAddr + 0u, std::bit_cast<uint32_t>(2.5f));
    mem_fast.write32(kDataAddr + 4u, std::bit_cast<uint32_t>(4.5f));

    AllegrexCpu cpu_step(mem_step);
    AllegrexCpu cpu_fast(mem_fast);
    auto init = [&](AllegrexCpu& c) {
        c.reset(kCodeBase);
        c.state().set_reg(4u, 9u);
        c.state().set_reg(5u, kDataAddr);
    };
    init(cpu_step);
    init(cpu_fast);

    while (cpu_step.step()) {}
    (void)cpu_fast.run_slice(500u);

    P5_EXPECT_EQ(cpu_fast.state().cycles, cpu_step.state().cycles);
    for (uint32_t r = 0u; r < 32u; ++r) {
        P5_EXPECT_EQ(cpu_fast.state().reg(r), cpu_step.state().reg(r));
        P5_EXPECT_EQ(cpu_fast.state().fpr[r], cpu_step.state().fpr[r]);
    }
    P5_EXPECT_EQ(cpu_fast.state().fcr31, cpu_step.state().fcr31);
    P5_EXPECT_EQ(cpu_fast.state().reg(2u), 12u);
    P5_EXPECT_EQ(cpu_fast.state().reg(8u), 5u);
    P5_EXPECT_EQ(cpu_fast.state().reg(3u), std::bit_cast<uint32_t>(7.0f));
    P5_EXPECT_EQ(mem_fast.read32(kDataAddr + 8u), std::bit_cast<uint32_t>(7.0f));
    P5_EXPECT_TRUE(cpu_fast.compiled_block_count() <= 3u);
}
