#include "test_harness.hpp"
#include "core/cpu/allegrex.hpp"
#include "core/cpu/float_math.hpp"
#include "core/memory/psp_memory.hpp"

#include <bit>
#include <cmath>

using p5psp::core::AllegrexCpu;
using p5psp::core::PspMemory;

namespace {

constexpr uint32_t kCodeBase = 0x08800000u;

constexpr uint32_t vfpu_vreg_s(uint32_t mtx, uint32_t col, uint32_t row) noexcept {
    return ((row & 3u) << 5) | ((mtx & 7u) << 2) | (col & 3u);
}

constexpr uint32_t vfpu_vreg_vec(bool transpose, uint32_t mtx, uint32_t idx, uint32_t offset_bit) noexcept {
    return ((offset_bit & 1u) << 6) | ((transpose ? 1u : 0u) << 5) | ((mtx & 7u) << 2) | (idx & 3u);
}

constexpr uint32_t vfpu_size_bits(uint32_t vsize) noexcept {
    return ((vsize & 1u) << 7) | ((vsize & 2u) << 14);
}

constexpr uint32_t op_viim(uint32_t vt, int16_t imm) noexcept {
    return (0x37u << 26) | (6u << 23) | ((vt & 0x7Fu) << 16) | static_cast<uint16_t>(imm);
}

constexpr uint32_t op_vfim(uint32_t vt, uint16_t half_imm) noexcept {
    return (0x37u << 26) | (7u << 23) | ((vt & 0x7Fu) << 16) | half_imm;
}

constexpr uint32_t op_vpfxs(uint32_t imm20) noexcept {
    return (0x37u << 26) | (0u << 23) | (imm20 & 0xFFFFFu);
}

constexpr uint32_t op_vpfxd(uint32_t imm16) noexcept {
    return (0x37u << 26) | (4u << 23) | (imm16 & 0xFFFFu);
}

constexpr uint32_t op_vfpu0(uint32_t funct, uint32_t vsize, uint32_t vd, uint32_t vs, uint32_t vt) noexcept {
    return (0x18u << 26) | ((funct & 7u) << 23) | vfpu_size_bits(vsize) | ((vt & 0x7Fu) << 16) | ((vs & 0x7Fu) << 8) | (vd & 0x7Fu);
}

constexpr uint32_t op_vfpu1(uint32_t funct, uint32_t vsize, uint32_t vd, uint32_t vs, uint32_t vt) noexcept {
    return (0x19u << 26) | ((funct & 7u) << 23) | vfpu_size_bits(vsize) | ((vt & 0x7Fu) << 16) | ((vs & 0x7Fu) << 8) | (vd & 0x7Fu);
}

constexpr uint32_t op_vcmp(uint32_t vsize, uint32_t cond, uint32_t vs, uint32_t vt) noexcept {
    return (0x1Bu << 26) | vfpu_size_bits(vsize) | ((vt & 0x7Fu) << 16) | ((vs & 0x7Fu) << 8) | (cond & 0xFu);
}

constexpr uint32_t op_vcmovt(uint32_t vsize, uint32_t vd, uint32_t vs, uint32_t imm5) noexcept {
    return (0x34u << 26) | (0x15u << 21) | ((imm5 & 0x1Fu) << 16) | vfpu_size_bits(vsize) | ((vs & 0x7Fu) << 8) | (vd & 0x7Fu);
}

constexpr uint32_t op_vfpu4_11(uint32_t rt, uint32_t vsize, uint32_t vd, uint32_t vs) noexcept {
    return (0x34u << 26) | ((rt & 0x1Fu) << 16) | vfpu_size_bits(vsize) | ((vs & 0x7Fu) << 8) | (vd & 0x7Fu);
}

constexpr uint32_t op_vcst(uint32_t vsize, uint32_t vd, uint32_t cst_id) noexcept {
    return (0x34u << 26) | (3u << 21) | ((cst_id & 0x1Fu) << 16) | vfpu_size_bits(vsize) | (vd & 0x7Fu);
}

constexpr uint32_t op_vmmul(uint32_t vsize, uint32_t md, uint32_t ms, uint32_t mt) noexcept {
    return (0x3Cu << 26) | (0u << 23) | vfpu_size_bits(vsize) | ((mt & 0x7Fu) << 16) | (((ms ^ 0x20u) & 0x7Fu) << 8) | (md & 0x7Fu);
}

constexpr uint32_t op_vmidt(uint32_t vsize, uint32_t md) noexcept {
    return (0x3Cu << 26) | (7u << 23) | (3u << 16) | vfpu_size_bits(vsize) | (md & 0x7Fu);
}

constexpr uint32_t op_lv_q(uint32_t vt, uint32_t rs, int16_t imm) noexcept {
    return (0x36u << 26) | ((rs & 0x1Fu) << 21) | ((vt & 0x1Fu) << 16) | (static_cast<uint16_t>(imm) & 0xFFFCu) | ((vt >> 5) & 1u);
}

constexpr uint32_t op_sv_q(uint32_t vt, uint32_t rs, int16_t imm) noexcept {
    return (0x3Eu << 26) | ((rs & 0x1Fu) << 21) | ((vt & 0x1Fu) << 16) | (static_cast<uint16_t>(imm) & 0xFFFCu) | ((vt >> 5) & 1u);
}

constexpr uint32_t op_mfv(uint32_t rt, uint32_t vd) noexcept {
    return (0x12u << 26) | (3u << 21) | ((rt & 0x1Fu) << 16) | (vd & 0x7Fu);
}

constexpr uint32_t op_bvt(uint32_t cc_idx, int16_t disp) noexcept {
    return (0x12u << 26) | (8u << 21) | (((cc_idx & 7u) << 2 | 1u) << 16) | static_cast<uint16_t>(disp);
}

}  // namespace

P5_TEST(vfpu_vector_ops_prefixes_and_dot) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    // M0 col 0 = {2, 3, 4, 1}, test VDOT.Q + VPFXS/VPFXD clamping + VCST.S (pi) + VFIM.S (1.5)
    const uint32_t mem_vec = 0x08900000u;
    mem.write32(mem_vec + 0u, std::bit_cast<uint32_t>(2.0f));
    mem.write32(mem_vec + 4u, std::bit_cast<uint32_t>(3.0f));
    mem.write32(mem_vec + 8u, std::bit_cast<uint32_t>(4.0f));
    mem.write32(mem_vec + 12u, std::bit_cast<uint32_t>(1.0f));

    const uint32_t c000 = vfpu_vreg_vec(false, 0, 0, 0);
    const uint32_t c010 = vfpu_vreg_vec(false, 0, 1, 0);
    const uint32_t c020 = vfpu_vreg_vec(false, 0, 2, 0);
    const uint32_t c100 = vfpu_vreg_vec(false, 1, 0, 0);
    const uint32_t s030 = vfpu_vreg_s(0, 3, 0);
    const uint32_t s031 = vfpu_vreg_s(0, 3, 1);
    const uint32_t s032 = vfpu_vreg_s(0, 3, 2);

    const uint32_t clean_prog[] = {
        0x3C080890u,                                   // lui $t0, 0x0890
        op_lv_q(c000, 8u, 0),                          // lv.q C000, 0($t0) -> {2,3,4,1}
        op_vfpu4_11(0x07u, 3u, c010, c000),            // vone.q C010 -> {1,1,1,1}
        op_vfpu0(0u, 3u, c100, c000, c010),            // vadd.q C100, C000, C010 -> {3,4,5,2}
        op_vfpu1(1u, 3u, s030, c100, c010),            // vdot.q S030, C100, C010 -> 14.0f
        op_vpfxs(0x000F00E4u),                         // vpfxs -x,-y,-z,-w
        op_vpfxd(0x00FFu),                             // vpfxd [-1:1]x4
        op_vfpu4_11(0x00u, 3u, c020, c000),            // vmov.q C020, C000 -> {-1,-1,-1,-1}
        op_vfim(s031, 0x3E00u),                        // vfim.s S031, 1.5f
        op_vcst(0u, s032, 9u),                         // vcst.s S032, pi
        op_sv_q(c020, 8u, 16),                         // sv.q C020, 16($t0)
        op_mfv(2u, s030),                              // mfv $v0, S030
        0x0000000Du,                                   // break
    };
    for (size_t i = 0; i < sizeof(clean_prog) / sizeof(clean_prog[0]); ++i) {
        mem.write32(kCodeBase + static_cast<uint32_t>(i * 4u), clean_prog[i]);
    }

    cpu.reset(kCodeBase);
    cpu.run(64);

    P5_EXPECT_EQ(cpu.state().reg(2u), std::bit_cast<uint32_t>(14.0f));
    P5_EXPECT_EQ(mem.read32(mem_vec + 16u), std::bit_cast<uint32_t>(-1.0f));
    P5_EXPECT_EQ(mem.read32(mem_vec + 28u), std::bit_cast<uint32_t>(-1.0f));
    P5_EXPECT_EQ(cpu.state().vpr[vfpu_vreg_s(0, 3, 1) == 0u ? 0u : (0u * 16u + 3u * 4u + 1u)],
                 std::bit_cast<uint32_t>(1.5f));
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(0u * 16u + 3u * 4u + 2u) - 3.1415927f) < 1e-6f);
}

P5_TEST(vfpu_matrix_mul_compare_and_trig) {
    PspMemory mem;
    AllegrexCpu cpu(mem);

    const uint32_t m0 = vfpu_vreg_vec(false, 0, 0, 0);
    const uint32_t m1 = vfpu_vreg_vec(false, 1, 0, 0);
    const uint32_t m2 = vfpu_vreg_vec(false, 2, 0, 0);
    const uint32_t s100 = vfpu_vreg_s(1, 0, 0);
    const uint32_t s300 = vfpu_vreg_s(3, 0, 0);
    const uint32_t s301 = vfpu_vreg_s(3, 0, 1);

    // M0 = Identity(4x4); M1 col 0 element 0 = 2.0f -> VMMUL M2, M0, M1 keeps M2 == M1.
    // Also test VIIM + VSIN (sin(1.0) == 1.0 in VFPU quadrant units) + VCMP EQ + BVT.
    const uint32_t prog[] = {
        op_vmidt(3u, m0),                   // vmidt.q M000
        op_vmidt(3u, m1),                   // vmidt.q M100
        op_viim(s100, 2),                   // viim.s  S100, 2 -> M100[0,0]=2
        op_vmmul(3u, m2, m0, m1),           // vmmul.q M200, M000, M100
        op_mfv(4u, vfpu_vreg_s(2, 0, 0)),   // mfv $a0, S200 (must equal 2.0f)
        op_viim(s300, 1),                   // viim.s  S300, 1 (1 quadrant = pi/2)
        op_vfpu4_11(0x12u, 0u, s301, s300), // vsin.s  S301, S300 -> 1.0f
        op_vfpu4_11(0x07u, 0u, s300, s300), // vone.s  S300 -> 1.0f
        op_vcmp(0u, 1u, s301, s300),        // vcmp.s  EQ, S301, S300 -> CC[0]=1
        op_bvt(0u, 2),                      // bvt     0, +2 (skip next fail instr)
        0x00000000u,                        // nop
        0x24020000u,                        // addiu $v0, $zero, 0 (skipped!)
        0x24020001u,                        // addiu $v0, $zero, 1
        op_vcmovt(0u, s300, vfpu_vreg_s(2, 0, 0), 0u),  // vcmovt.s S300, S200, 0 -> 2.0f
        0x0000000Du,                        // break
    };
    for (size_t i = 0; i < sizeof(prog) / sizeof(prog[0]); ++i) {
        mem.write32(kCodeBase + static_cast<uint32_t>(i * 4u), prog[i]);
    }

    cpu.reset(kCodeBase);
    cpu.run(64);

    P5_EXPECT_EQ(cpu.state().reg(4u), std::bit_cast<uint32_t>(2.0f));
    P5_EXPECT_EQ(cpu.state().reg(2u), 1u);
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(3u * 16u + 0u * 4u + 1u) - 1.0f) < 1e-6f);
    P5_EXPECT_EQ(cpu.state().vpr[3u * 16u + 0u * 4u + 0u], std::bit_cast<uint32_t>(2.0f));
}

P5_TEST(vfpu_prng_butterfly_and_vflush) {
    PspMemory mem;
    AllegrexCpu cpu(mem);
    constexpr uint32_t kCodeBase = 0x08800200u;

    const uint32_t s000 = vfpu_vreg_s(0, 0, 0);
    const uint32_t s001 = vfpu_vreg_s(0, 0, 1);
    const uint32_t s002 = vfpu_vreg_s(0, 0, 2);
    const uint32_t s003 = vfpu_vreg_s(0, 0, 3);
    const uint32_t s010 = vfpu_vreg_s(0, 1, 0);
    const uint32_t s011 = vfpu_vreg_s(0, 1, 1);

    // Exact Naruto opcodes:
    //   0xD0200000 = vrnds.s S000
    //   0xD0210000 = vrndi.s S000
    //   0xD0220001 = vrndf1.s S010 (vd = 0x01 -> col 1 row 0)
    //   0xD0230021 = vrndf2.s S011 (vd = 0x21 -> col 1 row 1)
    //   0xD0428080 = vbfy1.q C000, C000
    //   0xFFFF040D = vflush
    const uint32_t prog[] = {
        0x24041234u,        // addiu $a0, $zero, 0x1234
        0x48E40000u,        // mtv   $a0, S000
        0xD0200000u,        // vrnds.s S000
        0xD0210000u,        // vrndi.s S000 -> first random u32
        op_mfv(5u, s000),   // mfv   $a1, S000
        0xD0210000u,        // vrndi.s S000 -> second random u32 (must differ!)
        op_mfv(6u, s000),   // mfv   $a2, S000
        0xD0220001u,        // vrndf1.s S010 -> float in [1.0, 2.0)
        0xD0230021u,        // vrndf2.s S011 -> float in [2.0, 4.0)
        op_viim(s000, 10),  // C000 = (10, 4, 7, 2)
        op_viim(s001, 4),
        op_viim(s002, 7),
        op_viim(s003, 2),
        0xD0428080u,        // vbfy1.q C000, C000 -> (14, 6, 9, 5)
        0xFFFF040Du,        // vflush
        0xFFFF0000u,        // vnop
        0x0000000Du,        // break
    };
    for (size_t i = 0; i < sizeof(prog) / sizeof(prog[0]); ++i) {
        mem.write32(kCodeBase + static_cast<uint32_t>(i * 4u), prog[i]);
    }

    cpu.reset(kCodeBase);
    cpu.run(64);

    // PRNG generated two distinct non-zero values and floats in exact [1,2) / [2,4) ranges.
    P5_EXPECT_TRUE(cpu.state().reg(5u) != 0u);
    P5_EXPECT_TRUE(cpu.state().reg(5u) != cpu.state().reg(6u));
    const float f1 = cpu.state().vpr_f(1u * 4u + 0u);
    const float f2 = cpu.state().vpr_f(1u * 4u + 1u);
    P5_EXPECT_TRUE(f1 >= 1.0f && f1 < 2.0f);
    P5_EXPECT_TRUE(f2 >= 2.0f && f2 < 4.0f);

    // VBFY1.Q: (10+4, 10-4, 7+2, 7-2) == (14, 6, 9, 5)
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(0u) - 14.0f) < 1e-6f);
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(1u) - 6.0f) < 1e-6f);
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(2u) - 9.0f) < 1e-6f);
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(3u) - 5.0f) < 1e-6f);
    (void)s010;
    (void)s011;
}

P5_TEST(vfpu_sqrt_sub_unit_vtfm_and_unaligned_quad_ldst) {
    // 1. Regression test for fmath::sqrt_f sub-unit values (0 < v < 1.0f must be positive, never -sqrt!).
    const float test_vals[] = {1e-10f, 0.01f, 0.25f, 0.5f, 0.996f, 1.0f, 2.25f, 100.0f};
    for (float v : test_vals) {
        const float s = p5psp::core::fmath::sqrt_f(v);
        const float expected = std::sqrt(v);
        P5_EXPECT_TRUE(s > 0.0f);
        P5_EXPECT_TRUE(std::fabs(s - expected) < expected * 1e-5f + 1e-6f);
    }

    // 2. Verify VRSQ.S (< 1.0f), VTFM4.Q (non-transposed), and LVL.Q/LVR.Q/SVL.Q/SVR.Q unaligned quadwords.
    PspMemory mem;
    AllegrexCpu cpu(mem);
    constexpr uint32_t kDataBase = 0x08900000u;

    // Seed unaligned input quadword at kDataBase + 4, 8, 12, 16 (four distinct bit patterns).
    for (uint32_t phase = 0u; phase < 4u; ++phase) {
        const uint32_t src_addr = kDataBase + 0x100u * phase + phase * 4u;
        mem.write32(src_addr + 0u,  0x11110000u + phase);
        mem.write32(src_addr + 4u,  0x22220000u + phase);
        mem.write32(src_addr + 8u,  0x33330000u + phase);
        mem.write32(src_addr + 12u, 0x44440000u + phase);
    }

    auto op_lvl = [](uint32_t vt, uint32_t rs, int16_t off) noexcept -> uint32_t {
        return (0x35u << 26) | ((rs & 31u) << 21) | ((vt & 31u) << 16) |
               (static_cast<uint16_t>(off) & 0xFFFCu) | ((vt >> 5) & 1u);
    };
    auto op_lvr = [](uint32_t vt, uint32_t rs, int16_t off) noexcept -> uint32_t {
        return (0x35u << 26) | ((rs & 31u) << 21) | ((vt & 31u) << 16) |
               (static_cast<uint16_t>(off) & 0xFFFCu) | 2u | ((vt >> 5) & 1u);
    };
    auto op_svl = [](uint32_t vt, uint32_t rs, int16_t off) noexcept -> uint32_t {
        return (0x3Du << 26) | ((rs & 31u) << 21) | ((vt & 31u) << 16) |
               (static_cast<uint16_t>(off) & 0xFFFCu) | ((vt >> 5) & 1u);
    };
    auto op_svr = [](uint32_t vt, uint32_t rs, int16_t off) noexcept -> uint32_t {
        return (0x3Du << 26) | ((rs & 31u) << 21) | ((vt & 31u) << 16) |
               (static_cast<uint16_t>(off) & 0xFFFCu) | 2u | ((vt >> 5) & 1u);
    };
    auto op_vtfm4 = [](uint32_t vd, uint32_t ms, uint32_t vt) noexcept -> uint32_t {
        return (0x3Cu << 26) | (3u << 23) | vfpu_size_bits(3u) | ((vt & 0x7Fu) << 16) |
               ((ms & 0x7Fu) << 8) | (vd & 0x7Fu);
    };

    const uint32_t c000 = vfpu_vreg_vec(false, 0u, 0u, 0u);  // C000
    const uint32_t c100 = vfpu_vreg_vec(false, 1u, 0u, 0u);  // C100
    const uint32_t c200 = vfpu_vreg_vec(false, 2u, 0u, 0u);  // C200
    const uint32_t m000 = vfpu_vreg_vec(false, 0u, 0u, 0u);  // M000 (cols C000..C030)
    const uint32_t s300 = vfpu_vreg_s(3u, 0u, 0u);
    const uint32_t s301 = vfpu_vreg_s(3u, 0u, 1u);

    for (uint32_t phase = 0u; phase < 4u; ++phase) {
        const uint32_t src_addr = kDataBase + 0x100u * phase + phase * 4u;
        const uint32_t dst_addr = kDataBase + 0x100u * phase + 0x40u + phase * 4u;
        const uint32_t prog[] = {
            op_lvl(c000, 4u, 12),   // lvl.q C000, 12($a0)
            op_lvr(c000, 4u, 0),    // lvr.q C000, 0($a0)
            op_svl(c000, 5u, 12),   // svl.q C000, 12($a1)
            op_svr(c000, 5u, 0),    // svr.q C000, 0($a1)
            0x0000000Du,            // break
        };
        for (size_t i = 0; i < sizeof(prog) / sizeof(prog[0]); ++i) {
            mem.write32(kCodeBase + static_cast<uint32_t>(i * 4u), prog[i]);
        }
        cpu.reset(kCodeBase);
        cpu.state().set_reg(4u, src_addr);
        cpu.state().set_reg(5u, dst_addr);
        cpu.run(32);

        P5_EXPECT_EQ(cpu.state().vpr[0u], 0x11110000u + phase);
        P5_EXPECT_EQ(cpu.state().vpr[1u], 0x22220000u + phase);
        P5_EXPECT_EQ(cpu.state().vpr[2u], 0x33330000u + phase);
        P5_EXPECT_EQ(cpu.state().vpr[3u], 0x44440000u + phase);
        P5_EXPECT_EQ(mem.read32(dst_addr + 0u),  0x11110000u + phase);
        P5_EXPECT_EQ(mem.read32(dst_addr + 4u),  0x22220000u + phase);
        P5_EXPECT_EQ(mem.read32(dst_addr + 8u),  0x33330000u + phase);
        P5_EXPECT_EQ(mem.read32(dst_addr + 12u), 0x44440000u + phase);
    }

    // Verify VRSQ.S on 0.25f gives +2.0f and VTFM4.Q computes dot(C0r0, C100) without transposing M000.
    const uint32_t prog2[] = {
        op_vfpu4_11(0x11u, 0u, s301, s300),  // vrsq.s S301, S300
        op_vtfm4(c200, m000, c100),          // vtfm4.q C200, M000, C100
        0x0000000Du,                         // break
    };
    for (size_t i = 0; i < sizeof(prog2) / sizeof(prog2[0]); ++i) {
        mem.write32(kCodeBase + static_cast<uint32_t>(i * 4u), prog2[i]);
    }
    cpu.reset(kCodeBase);
    // S300 = 0.25f (matrix 3, col 0, row 0 -> vpr index 3*16 + 0 = 48)
    cpu.state().set_vpr_f(3u * 16u + 0u, 0.25f);
    // M000: C000 = (1, 2, 0, 0), C010 = (0, 3, 4, 0), C020 = (0, 0, 5, 6), C030 = (7, 0, 0, 8)
    cpu.state().set_vpr_f(0u, 1.0f);  cpu.state().set_vpr_f(1u, 2.0f);
    cpu.state().set_vpr_f(5u, 3.0f);  cpu.state().set_vpr_f(6u, 4.0f);
    cpu.state().set_vpr_f(10u, 5.0f); cpu.state().set_vpr_f(11u, 6.0f);
    cpu.state().set_vpr_f(12u, 7.0f); cpu.state().set_vpr_f(15u, 8.0f);
    // C100 = (10, 20, 30, 40)
    cpu.state().set_vpr_f(16u, 10.0f); cpu.state().set_vpr_f(17u, 20.0f);
    cpu.state().set_vpr_f(18u, 30.0f); cpu.state().set_vpr_f(19u, 40.0f);
    cpu.run(32);

    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(3u * 16u + 1u) - 2.0f) < 1e-4f);
    // C200[0] = dot(C000, C100) = 1*10 + 2*20 = 50
    // C200[1] = dot(C010, C100) = 3*20 + 4*30 = 180
    // C200[2] = dot(C020, C100) = 5*30 + 6*40 = 390
    // C200[3] = dot(C030, C100) = 7*10 + 8*40 = 390
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(2u * 16u + 0u) - 50.0f) < 1e-4f);
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(2u * 16u + 1u) - 180.0f) < 1e-4f);
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(2u * 16u + 2u) - 390.0f) < 1e-4f);
    P5_EXPECT_TRUE(std::fabs(cpu.state().vpr_f(2u * 16u + 3u) - 390.0f) < 1e-4f);
}
