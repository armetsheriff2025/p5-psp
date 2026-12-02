#include "core/cpu/allegrex.hpp"
#include "core/cpu/float_math.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

namespace p5psp::core {

namespace {

[[nodiscard]] constexpr uint32_t vsize_from_instr(uint32_t instr) noexcept {
    return ((instr >> 7) & 1u) | (((instr >> 14) & 2u));
}

[[nodiscard]] constexpr uint32_t vfpu_single_index(uint32_t vreg) noexcept {
    const uint32_t mtx = (vreg >> 2) & 7u;
    const uint32_t col = vreg & 3u;
    const uint32_t row = (vreg >> 5) & 3u;
    return mtx * 16u + col * 4u + row;
}

void decode_vfpu_vector(uint32_t vreg, uint32_t n, std::array<uint32_t, 4>& indices) noexcept {
    if (n == 1u) {
        indices[0] = vfpu_single_index(vreg);
        return;
    }
    const uint32_t mtx = (vreg >> 2) & 7u;
    const uint32_t idx = vreg & 3u;
    const bool transpose = ((vreg >> 5) & 1u) != 0u;
    const uint32_t offset = ((vreg >> 6) & 1u) != 0u ? (n == 3u ? 1u : 2u) : 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t elem = (offset + i) & 3u;
        const uint32_t col = transpose ? elem : idx;
        const uint32_t row = transpose ? idx : elem;
        indices[i] = mtx * 16u + col * 4u + row;
    }
}

[[nodiscard]] constexpr uint32_t matrix_col_vreg(uint32_t mreg, uint32_t col_offset) noexcept {
    return (mreg & ~3u) | ((mreg + col_offset) & 3u);
}

[[nodiscard]] constexpr float vfpu_prefix_constant(uint32_t index) noexcept {
    switch (index & 7u) {
        case 0u: return 0.0f;
        case 1u: return 1.0f;
        case 2u: return 2.0f;
        case 3u: return 0.5f;
        case 4u: return 3.0f;
        case 5u: return 1.0f / 3.0f;
        case 6u: return 0.25f;
        case 7u: return 1.0f / 6.0f;
        default: return 0.0f;
    }
}

void read_vfpu_source(const AllegrexState& st,
                      uint32_t vreg,
                      uint32_t n,
                      bool pfx_active,
                      uint32_t pfx,
                      std::array<float, 4>& out) noexcept {
    std::array<uint32_t, 4> idx{};
    decode_vfpu_vector(vreg, n, idx);
    std::array<float, 4> raw{};
    for (uint32_t i = 0u; i < n; ++i) {
        raw[i] = st.vpr_f(idx[i]);
    }
    if (!pfx_active) {
        for (uint32_t i = 0u; i < n; ++i) {
            out[i] = raw[i];
        }
        return;
    }
    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t swz = (pfx >> (i * 2u)) & 3u;
        const bool abs_bit = ((pfx >> (8u + i)) & 1u) != 0u;
        const bool cst_bit = ((pfx >> (12u + i)) & 1u) != 0u;
        const bool neg_bit = ((pfx >> (16u + i)) & 1u) != 0u;
        float val = 0.0f;
        if (cst_bit) {
            val = vfpu_prefix_constant(swz | (abs_bit ? 4u : 0u));
        } else {
            val = raw[swz < n ? swz : (swz & 3u)];
            if (abs_bit) {
                val = fmath::fabs_f(val);
            }
        }
        if (neg_bit) {
            val = -val;
        }
        out[i] = val;
    }
}

void write_vfpu_dest(AllegrexState& st,
                     uint32_t vreg,
                     uint32_t n,
                     const std::array<float, 4>& values) noexcept {
    std::array<uint32_t, 4> idx{};
    decode_vfpu_vector(vreg, n, idx);
    const uint32_t dpfx = st.vfpu_ctrl[2u];
    const bool dpfx_active = st.vfpu_dpfx_active;

    for (uint32_t i = 0u; i < n; ++i) {
        float val = values[i];
        if (dpfx_active) {
            if (((dpfx >> (8u + i)) & 1u) != 0u) {
                continue;  // Write masked
            }
            const uint32_t sat = (dpfx >> (i * 2u)) & 3u;
            if (sat == 1u) {
                val = std::clamp(val, 0.0f, 1.0f);
            } else if (sat == 3u) {
                val = std::clamp(val, -1.0f, 1.0f);
            }
        }
        st.set_vpr_f(idx[i], val);
    }
}

void write_vfpu_dest_bits(AllegrexState& st,
                          uint32_t vreg,
                          uint32_t n,
                          const std::array<uint32_t, 4>& bits) noexcept {
    std::array<uint32_t, 4> idx{};
    decode_vfpu_vector(vreg, n, idx);
    const uint32_t dpfx = st.vfpu_ctrl[2u];
    const bool dpfx_active = st.vfpu_dpfx_active;

    for (uint32_t i = 0u; i < n; ++i) {
        if (dpfx_active && ((dpfx >> (8u + i)) & 1u) != 0u) {
            continue;
        }
        st.vpr[idx[i] & 127u] = bits[i];
    }
}

[[nodiscard]] constexpr float vcst_lookup(uint32_t id) noexcept {
    switch (id & 31u) {
        case 1u:  return 3.402823466e+38f;
        case 2u:  return 1.4142135381698608f;
        case 3u:  return 0.7071067690849304f;
        case 4u:  return 1.1283792257308960f;
        case 5u:  return 0.6366197466850281f;
        case 6u:  return 0.3183098733425140f;
        case 7u:  return 0.7853981852531433f;
        case 8u:  return 1.5707963705062866f;
        case 9u:  return 3.1415927410125732f;
        case 10u: return 2.7182817459106445f;
        case 11u: return 1.4426950216293335f;
        case 12u: return 0.4342944920063019f;
        case 13u: return 0.6931471824645996f;
        case 14u: return 2.3025851249694824f;
        case 15u: return 6.2831854820251465f;
        case 16u: return 0.5235987901687622f;
        case 17u: return 0.3010300099849701f;
        case 18u: return 3.3219280242919922f;
        case 19u: return 0.8660253882408142f;
        default:  return 0.0f;
    }
}

void seed_vfpu_rng(AllegrexState& st, uint32_t seed) noexcept {
    uint32_t z = (seed != 0u) ? seed : 0x3F800001u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        z += 0x9E3779B9u;
        uint32_t x = z;
        x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
        x = (x ^ (x >> 13)) * 0xC2B2AE35u;
        x ^= (x >> 16);
        st.vfpu_ctrl[8u + i] = (x != 0u) ? x : (0x3F800001u + i);
    }
}

[[nodiscard]] uint32_t next_vfpu_rng(AllegrexState& st) noexcept {
    if ((st.vfpu_ctrl[8u] | st.vfpu_ctrl[9u] | st.vfpu_ctrl[10u] | st.vfpu_ctrl[11u]) == 0u) {
        seed_vfpu_rng(st, 0x3F800001u);
    }
    uint32_t t = st.vfpu_ctrl[11u];
    const uint32_t s = st.vfpu_ctrl[8u];
    st.vfpu_ctrl[11u] = st.vfpu_ctrl[10u];
    st.vfpu_ctrl[10u] = st.vfpu_ctrl[9u];
    st.vfpu_ctrl[9u] = s;
    t ^= (t << 11);
    t ^= (t >> 8);
    st.vfpu_ctrl[8u] = t ^ s ^ (s >> 19);
    return st.vfpu_ctrl[8u];
}

}  // namespace

void AllegrexCpu::exec_cop2(uint32_t instr, bool& skip_delay_slot) {
    const uint32_t rs = (instr >> 21) & 0x1Fu;
    const uint32_t rt = (instr >> 16) & 0x1Fu;

    switch (rs) {
        case 0x03u: {  // MFV / MFVC
            const uint32_t imm = instr & 0xFFFFu;
            if ((imm & 0x80u) != 0u) {
                const uint32_t vc = imm & 0xFu;
                state_.set_reg(rt, state_.vfpu_ctrl[vc]);
            } else {
                const uint32_t vd = imm & 0x7Fu;
                state_.set_reg(rt, state_.vpr[vfpu_single_index(vd)]);
            }
            state_.clear_vfpu_prefixes();
            break;
        }
        case 0x07u: {  // MTV / MTVC
            const uint32_t imm = instr & 0xFFFFu;
            if ((imm & 0x80u) != 0u) {
                const uint32_t vc = imm & 0xFu;
                state_.vfpu_ctrl[vc] = state_.reg(rt);
                if (vc == 0u) state_.vfpu_spfx_active = true;
                else if (vc == 1u) state_.vfpu_tpfx_active = true;
                else if (vc == 2u) state_.vfpu_dpfx_active = true;
            } else {
                const uint32_t vd = imm & 0x7Fu;
                state_.vpr[vfpu_single_index(vd)] = state_.reg(rt);
                state_.clear_vfpu_prefixes();
            }
            break;
        }
        case 0x08u: {  // COP2BC (BVF/BVT/BVFL/BVTL)
            const uint32_t cc_sel = (rt >> 2) & 7u;
            const uint32_t cc = state_.vfpu_ctrl[3u];
            bool cond = false;
            if (cc_sel < 4u) {
                cond = ((cc >> cc_sel) & 1u) != 0u;
            } else if (cc_sel == 4u) {
                cond = (cc & 0x10u) != 0u;  // any
            } else if (cc_sel == 5u) {
                cond = (cc & 0x20u) != 0u;  // all
            }
            const bool want_true = (rt & 1u) != 0u;
            const bool likely = (rt & 2u) != 0u;
            const int32_t disp = static_cast<int32_t>(static_cast<int16_t>(instr & 0xFFFFu));
            const uint32_t target = state_.pc + 4u + static_cast<uint32_t>(disp << 2);
            if (cond == want_true) {
                schedule_branch(target);
            } else if (likely) {
                skip_delay_slot = true;
            }
            break;
        }
        default:
            state_.halted = true;
            break;
    }
}

void AllegrexCpu::exec_vfpu_ldst(uint32_t instr) {
    const uint32_t op = (instr >> 26) & 0x3Fu;
    const uint32_t rs = (instr >> 21) & 0x1Fu;
    const uint32_t rt_low = (instr >> 16) & 0x1Fu;
    const int32_t offset = static_cast<int32_t>(static_cast<int16_t>(instr & 0xFFFCu));
    const uint32_t base_addr = state_.reg(rs) + static_cast<uint32_t>(offset);

    switch (op) {
        case 0x32u: {  // LV.S
            const uint32_t vt = ((instr & 3u) << 5) | rt_low;
            state_.vpr[vfpu_single_index(vt)] = memory_.fast_read32(base_addr);
            break;
        }
        case 0x3Au: {  // SV.S
            const uint32_t vt = ((instr & 3u) << 5) | rt_low;
            memory_.fast_write32(base_addr, state_.vpr[vfpu_single_index(vt)]);
            break;
        }
        case 0x36u: {  // LV.Q
            const uint32_t vt = ((instr & 1u) << 5) | rt_low;
            std::array<uint32_t, 4> idx{};
            decode_vfpu_vector(vt, 4u, idx);
            for (uint32_t i = 0u; i < 4u; ++i) {
                state_.vpr[idx[i]] = memory_.fast_read32(base_addr + i * 4u);
            }
            break;
        }
        case 0x3Eu: {  // SV.Q
            const uint32_t vt = ((instr & 1u) << 5) | rt_low;
            std::array<uint32_t, 4> idx{};
            decode_vfpu_vector(vt, 4u, idx);
            for (uint32_t i = 0u; i < 4u; ++i) {
                memory_.fast_write32(base_addr + i * 4u, state_.vpr[idx[i]]);
            }
            break;
        }
        case 0x35u: {  // LVL.Q / LVR.Q
            const uint32_t vt = ((instr & 1u) << 5) | rt_low;
            std::array<uint32_t, 4> idx{};
            decode_vfpu_vector(vt, 4u, idx);
            const uint32_t phase = (base_addr >> 2) & 3u;
            const bool is_right = (instr & 2u) != 0u;
            if (!is_right) {  // LVL.Q: addr is top word (idx[3]), stepping down to idx[3 - phase]
                uint32_t a = base_addr & ~3u;
                for (int32_t i = 3; i >= static_cast<int32_t>(3u - phase); --i) {
                    state_.vpr[idx[static_cast<uint32_t>(i)]] = memory_.read32(a);
                    a -= 4u;
                }
            } else if (phase != 0u) {  // LVR.Q: addr is bottom word (idx[0]), stepping up for (4 - phase) words
                uint32_t a = base_addr & ~3u;
                for (uint32_t i = 0u; i < 4u - phase; ++i) {
                    state_.vpr[idx[i]] = memory_.read32(a);
                    a += 4u;
                }
            }
            break;
        }
        case 0x3Du: {  // SVL.Q / SVR.Q
            const uint32_t vt = ((instr & 1u) << 5) | rt_low;
            std::array<uint32_t, 4> idx{};
            decode_vfpu_vector(vt, 4u, idx);
            const uint32_t phase = (base_addr >> 2) & 3u;
            const bool is_right = (instr & 2u) != 0u;
            if (!is_right) {  // SVL.Q: addr is top word (idx[3]), stepping down to idx[3 - phase]
                uint32_t a = base_addr & ~3u;
                for (int32_t i = 3; i >= static_cast<int32_t>(3u - phase); --i) {
                    memory_.write32(a, state_.vpr[idx[static_cast<uint32_t>(i)]]);
                    a -= 4u;
                }
            } else if (phase != 0u) {  // SVR.Q: addr is bottom word (idx[0]), stepping up for (4 - phase) words
                uint32_t a = base_addr & ~3u;
                for (uint32_t i = 0u; i < 4u - phase; ++i) {
                    memory_.write32(a, state_.vpr[idx[i]]);
                    a += 4u;
                }
            }
            break;
        }
        default:
            state_.halted = true;
            break;
    }
    state_.clear_vfpu_prefixes();
}

void AllegrexCpu::exec_vfpu0(uint32_t instr) {
    const uint32_t funct = (instr >> 23) & 7u;
    const uint32_t vsize = vsize_from_instr(instr);
    const uint32_t n = vsize + 1u;
    const uint32_t vd = instr & 0x7Fu;
    const uint32_t vs = (instr >> 8) & 0x7Fu;
    const uint32_t vt = (instr >> 16) & 0x7Fu;

    std::array<float, 4> s{};
    std::array<float, 4> t{};
    read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
    read_vfpu_source(state_, vt, n, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);

    std::array<float, 4> d{};
    switch (funct) {
        case 0u:  // VADD
            for (uint32_t i = 0u; i < n; ++i) d[i] = s[i] + t[i];
            break;
        case 1u:  // VSUB
            for (uint32_t i = 0u; i < n; ++i) d[i] = s[i] - t[i];
            break;
        case 2u: {  // VSBN.S (exponent scaling by integer t bits)
            const int32_t exp_delta = static_cast<int32_t>(state_.vpr[vfpu_single_index(vt)]);
            d[0] = s[0] * fmath::exp2_f(static_cast<float>(exp_delta));
            write_vfpu_dest(state_, vd, 1u, d);
            state_.clear_vfpu_prefixes();
            return;
        }
        case 7u:  // VDIV
            for (uint32_t i = 0u; i < n; ++i) d[i] = s[i] / t[i];
            break;
        default:
            state_.halted = true;
            return;
    }
    write_vfpu_dest(state_, vd, n, d);
    state_.clear_vfpu_prefixes();
}

void AllegrexCpu::exec_vfpu1(uint32_t instr) {
    const uint32_t funct = (instr >> 23) & 7u;
    const uint32_t vsize = vsize_from_instr(instr);
    const uint32_t n = vsize + 1u;
    const uint32_t vd = instr & 0x7Fu;
    const uint32_t vs = (instr >> 8) & 0x7Fu;
    const uint32_t vt = (instr >> 16) & 0x7Fu;

    std::array<float, 4> s{};
    std::array<float, 4> t{};
    std::array<float, 4> d{};

    switch (funct) {
        case 0u:  // VMUL
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            read_vfpu_source(state_, vt, n, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);
            for (uint32_t i = 0u; i < n; ++i) d[i] = s[i] * t[i];
            write_vfpu_dest(state_, vd, n, d);
            break;
        case 1u: {  // VDOT (pair/triple/quad -> single vd)
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            read_vfpu_source(state_, vt, n, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);
            float sum = 0.0f;
            for (uint32_t i = 0u; i < n; ++i) sum += s[i] * t[i];
            d[0] = sum;
            write_vfpu_dest(state_, vd, 1u, d);
            break;
        }
        case 2u: {  // VSCL (vector * single vt -> vector vd)
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            read_vfpu_source(state_, vt, 1u, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);
            for (uint32_t i = 0u; i < n; ++i) d[i] = s[i] * t[0];
            write_vfpu_dest(state_, vd, n, d);
            break;
        }
        case 4u: {  // VHDP (homogeneous dot: sum_{0..n-2}(s[i]*t[i]) + t[n-1])
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            read_vfpu_source(state_, vt, n, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);
            float sum = 0.0f;
            for (uint32_t i = 0u; i + 1u < n; ++i) sum += s[i] * t[i];
            d[0] = sum + t[n - 1u];
            write_vfpu_dest(state_, vd, 1u, d);
            break;
        }
        case 5u:  // VCRS.T (3D cross product, prefixes cleared/unapplied per HW)
            read_vfpu_source(state_, vs, 3u, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            read_vfpu_source(state_, vt, 3u, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);
            d[0] = s[1] * t[2] - s[2] * t[1];
            d[1] = s[2] * t[0] - s[0] * t[2];
            d[2] = s[0] * t[1] - s[1] * t[0];
            write_vfpu_dest(state_, vd, 3u, d);
            break;
        case 6u:  // VDET.P (2D determinant -> single vd)
            read_vfpu_source(state_, vs, 2u, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            read_vfpu_source(state_, vt, 2u, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);
            d[0] = s[0] * t[1] - s[1] * t[0];
            write_vfpu_dest(state_, vd, 1u, d);
            break;
        default:
            state_.halted = true;
            return;
    }
    state_.clear_vfpu_prefixes();
}

void AllegrexCpu::exec_vfpu3(uint32_t instr) {
    const uint32_t funct = (instr >> 23) & 7u;
    const uint32_t vsize = vsize_from_instr(instr);
    const uint32_t n = vsize + 1u;
    const uint32_t vd = instr & 0x7Fu;
    const uint32_t vs = (instr >> 8) & 0x7Fu;
    const uint32_t vt = (instr >> 16) & 0x7Fu;

    std::array<float, 4> s{};
    std::array<float, 4> t{};
    read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
    read_vfpu_source(state_, vt, n, state_.vfpu_tpfx_active, state_.vfpu_ctrl[1u], t);

    std::array<float, 4> d{};
    switch (funct) {
        case 0u: {  // VCMP (sets vfpu_ctrl[3] bits 0..3 per lane, bit 4=any, bit 5=all)
            const uint32_t cond = instr & 0xFu;
            uint32_t lane_mask = 0u;
            for (uint32_t i = 0u; i < n; ++i) {
                bool pass = false;
                if ((cond & 8u) == 0u) {
                    const bool nan = fmath::is_nan(s[i]) || fmath::is_nan(t[i]);
                    const uint32_t cmp = cond & 7u;
                    if (!nan) {
                        switch (cmp) {
                            case 0u: pass = false; break;
                            case 1u: pass = (s[i] == t[i]); break;
                            case 2u: pass = (s[i] < t[i]); break;
                            case 3u: pass = (s[i] <= t[i]); break;
                            case 4u: pass = true; break;
                            case 5u: pass = (s[i] != t[i]); break;
                            case 6u: pass = (s[i] >= t[i]); break;
                            case 7u: pass = (s[i] > t[i]); break;
                        }
                    } else if (cmp == 4u) {
                        pass = true;  // TR
                    } else if (cmp == 5u) {
                        pass = true;  // NE
                    }
                } else {
                    const bool neg = (cond & 4u) != 0u;
                    const bool z = (s[i] == 0.0f);
                    const bool nnan = fmath::is_nan(s[i]);
                    const bool inf = fmath::is_inf(s[i]);
                    bool base = false;
                    switch (cond & 3u) {
                        case 0u: base = z; break;                   // EZ/NZ
                        case 1u: base = nnan; break;                // EN/NN
                        case 2u: base = inf; break;                 // EI/NI
                        case 3u: base = nnan || inf; break;         // ES/NS
                    }
                    pass = neg ? !base : base;
                }
                if (pass) {
                    lane_mask |= (1u << i);
                }
            }
            const uint32_t full_mask = (1u << n) - 1u;
            uint32_t cc = lane_mask;
            if (lane_mask != 0u) cc |= 0x10u;
            if (lane_mask == full_mask) cc |= 0x20u;
            state_.vfpu_ctrl[3u] = cc;
            state_.clear_vfpu_prefixes();
            return;
        }
        case 2u:  // VMIN
            for (uint32_t i = 0u; i < n; ++i) d[i] = (s[i] < t[i]) ? s[i] : t[i];
            break;
        case 3u:  // VMAX
            for (uint32_t i = 0u; i < n; ++i) d[i] = (s[i] > t[i]) ? s[i] : t[i];
            break;
        case 5u:  // VSCMP
            for (uint32_t i = 0u; i < n; ++i) d[i] = (s[i] > t[i]) ? 1.0f : (s[i] < t[i] ? -1.0f : 0.0f);
            break;
        case 6u:  // VSGE
            for (uint32_t i = 0u; i < n; ++i) d[i] = (s[i] >= t[i]) ? 1.0f : 0.0f;
            break;
        case 7u:  // VSLT
            for (uint32_t i = 0u; i < n; ++i) d[i] = (s[i] < t[i]) ? 1.0f : 0.0f;
            break;
        default:
            state_.halted = true;
            return;
    }
    write_vfpu_dest(state_, vd, n, d);
    state_.clear_vfpu_prefixes();
}

void AllegrexCpu::exec_vfpu4(uint32_t instr) {
    const uint32_t rs = (instr >> 21) & 0x1Fu;
    const uint32_t rt = (instr >> 16) & 0x1Fu;
    const uint32_t vs = (instr >> 8) & 0x7Fu;
    const uint32_t vd = instr & 0x7Fu;
    const uint32_t vsize = vsize_from_instr(instr);
    const uint32_t n = vsize + 1u;

    std::array<float, 4> d{};

    switch (rs) {
        case 0x00u: {  // VF4-1.1
            std::array<float, 4> s{};
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            switch (rt) {
                case 0x00u: d = s; break;  // VMOV
                case 0x01u: for (uint32_t i = 0u; i < n; ++i) d[i] = fmath::fabs_f(s[i]); break;  // VABS
                case 0x02u: for (uint32_t i = 0u; i < n; ++i) d[i] = -s[i]; break;                  // VNEG
                case 0x03u: {  // VIDT
                    const uint32_t lane = vd & 3u;
                    for (uint32_t i = 0u; i < n; ++i) d[i] = (i == (lane % n)) ? 1.0f : 0.0f;
                    break;
                }
                case 0x04u: for (uint32_t i = 0u; i < n; ++i) d[i] = std::clamp(s[i], 0.0f, 1.0f); break;   // VSAT0
                case 0x05u: for (uint32_t i = 0u; i < n; ++i) d[i] = std::clamp(s[i], -1.0f, 1.0f); break;  // VSAT1
                case 0x06u: d.fill(0.0f); break;  // VZERO
                case 0x07u: d.fill(1.0f); break;  // VONE
                case 0x10u: for (uint32_t i = 0u; i < n; ++i) d[i] = 1.0f / s[i]; break;                 // VRCP
                case 0x11u: for (uint32_t i = 0u; i < n; ++i) d[i] = 1.0f / fmath::sqrt_f(s[i]); break;  // VRSQ
                case 0x12u: for (uint32_t i = 0u; i < n; ++i) d[i] = fmath::vfpu_sin_f(s[i]); break;     // VSIN
                case 0x13u: for (uint32_t i = 0u; i < n; ++i) d[i] = fmath::vfpu_cos_f(s[i]); break;     // VCOS
                case 0x14u: for (uint32_t i = 0u; i < n; ++i) d[i] = fmath::exp2_f(s[i]); break;         // VEXP2
                case 0x15u: for (uint32_t i = 0u; i < n; ++i) d[i] = fmath::log2_f(s[i]); break;         // VLOG2
                case 0x16u: for (uint32_t i = 0u; i < n; ++i) d[i] = fmath::sqrt_f(s[i]); break;         // VSQRT
                case 0x17u: for (uint32_t i = 0u; i < n; ++i) d[i] = fmath::vfpu_asin_f(s[i]); break;    // VASIN
                case 0x18u: for (uint32_t i = 0u; i < n; ++i) d[i] = -1.0f / s[i]; break;                // VNRCP
                case 0x1Au: for (uint32_t i = 0u; i < n; ++i) d[i] = -fmath::vfpu_sin_f(s[i]); break;    // VNSIN
                case 0x1Cu: for (uint32_t i = 0u; i < n; ++i) d[i] = 1.0f / fmath::exp2_f(s[i]); break;  // VREXP2
                default:
                    state_.halted = true;
                    return;
            }
            write_vfpu_dest(state_, vd, n, d);
            break;
        }
        case 0x01u: {  // VF4-1.2
            std::array<uint32_t, 4> sidx{};
            decode_vfpu_vector(vs, n, sidx);
            std::array<uint32_t, 4> sbits{};
            std::array<float, 4> sfloat{};
            for (uint32_t i = 0u; i < n; ++i) {
                sbits[i] = state_.vpr[sidx[i]];
                sfloat[i] = state_.vpr_f(sidx[i]);
            }
            switch (rt) {
                case 0x00u: {  // VRNDS.S (seed VFPU PRNG from single vs)
                    seed_vfpu_rng(state_, state_.vpr[vfpu_single_index(vs)]);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x01u: {  // VRNDI (random 32-bit integers -> vd)
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < n; ++i) {
                        out[i] = next_vfpu_rng(state_);
                    }
                    write_vfpu_dest_bits(state_, vd, n, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x02u: {  // VRNDF1 (uniform floats in [1.0, 2.0) -> vd)
                    for (uint32_t i = 0u; i < n; ++i) {
                        d[i] = std::bit_cast<float>(0x3F800000u | (next_vfpu_rng(state_) & 0x007FFFFFu));
                    }
                    write_vfpu_dest(state_, vd, n, d);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x03u: {  // VRNDF2 (uniform floats in [2.0, 4.0) -> vd)
                    for (uint32_t i = 0u; i < n; ++i) {
                        d[i] = std::bit_cast<float>(0x40000000u | (next_vfpu_rng(state_) & 0x007FFFFFu));
                    }
                    write_vfpu_dest(state_, vd, n, d);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x12u: {  // VF2H (pairs of f32 -> half packed into 1/2 output lanes)
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < (n + 1u) / 2u; ++i) {
                        const uint16_t lo = fmath::float_to_half(sfloat[i * 2u]);
                        const uint16_t hi = (i * 2u + 1u < n) ? fmath::float_to_half(sfloat[i * 2u + 1u]) : 0u;
                        out[i] = static_cast<uint32_t>(lo) | (static_cast<uint32_t>(hi) << 16);
                    }
                    write_vfpu_dest_bits(state_, vd, (n == 4u) ? 2u : 1u, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x13u: {  // VH2F (half packed -> 2x or 4x floats)
                    const uint32_t in_count = (n == 2u) ? 4u : 2u;
                    for (uint32_t i = 0u; i < in_count; ++i) {
                        const uint32_t word = sbits[i >> 1];
                        const uint16_t h = static_cast<uint16_t>((i & 1u) ? (word >> 16) : (word & 0xFFFFu));
                        d[i] = fmath::half_to_float(h);
                    }
                    write_vfpu_dest(state_, vd, in_count, d);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x18u: {  // VUC2I.S (4x u8 -> 4x int32 in [0..0x7FFFFFFF])
                    const uint32_t word = state_.vpr[vfpu_single_index(vs)];
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < 4u; ++i) {
                        const uint32_t b = (word >> (i * 8u)) & 0xFFu;
                        out[i] = (b * 0x01010101u) >> 1;
                    }
                    write_vfpu_dest_bits(state_, vd, 4u, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x19u: {  // VC2I.S (4x s8 -> 4x int32 << 24)
                    const uint32_t word = state_.vpr[vfpu_single_index(vs)];
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < 4u; ++i) {
                        out[i] = ((word >> (i * 8u)) & 0xFFu) << 24;
                    }
                    write_vfpu_dest_bits(state_, vd, 4u, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x1Au: {  // VUS2I.S/.P (2 or 4x u16 -> 2 or 4x int32)
                    const uint32_t out_n = (n == 2u) ? 4u : 2u;
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < out_n; ++i) {
                        const uint32_t w = sbits[i >> 1];
                        const uint32_t u = (i & 1u) ? (w >> 16) : (w & 0xFFFFu);
                        out[i] = (u | (u << 16)) >> 1;
                    }
                    write_vfpu_dest_bits(state_, vd, out_n, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x1Bu: {  // VS2I.S/.P (2 or 4x s16 -> 2 or 4x int32 << 16)
                    const uint32_t out_n = (n == 2u) ? 4u : 2u;
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < out_n; ++i) {
                        const uint32_t w = sbits[i >> 1];
                        const uint32_t u = (i & 1u) ? (w >> 16) : (w & 0xFFFFu);
                        out[i] = u << 16;
                    }
                    write_vfpu_dest_bits(state_, vd, out_n, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x1Cu: {  // VI2UC.Q (4x int32 -> 1x 4u8)
                    uint32_t packed = 0u;
                    for (uint32_t i = 0u; i < 4u; ++i) {
                        const int32_t sv = static_cast<int32_t>(sbits[i]);
                        const uint32_t c = (sv < 0) ? 0u : ((static_cast<uint32_t>(sv) >> 23) & 0xFFu);
                        packed |= (c << (i * 8u));
                    }
                    std::array<uint32_t, 4> out{packed, 0u, 0u, 0u};
                    write_vfpu_dest_bits(state_, vd, 1u, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x1Du: {  // VI2C.Q (4x int32 -> 1x 4s8)
                    uint32_t packed = 0u;
                    for (uint32_t i = 0u; i < 4u; ++i) {
                        packed |= (((sbits[i] >> 24) & 0xFFu) << (i * 8u));
                    }
                    std::array<uint32_t, 4> out{packed, 0u, 0u, 0u};
                    write_vfpu_dest_bits(state_, vd, 1u, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x1Eu: {  // VI2US.P/.Q (2 or 4x int32 -> 1 or 2x 2u16)
                    const uint32_t out_n = (n == 4u) ? 2u : 1u;
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < out_n; ++i) {
                        const int32_t v0 = static_cast<int32_t>(sbits[i * 2u]);
                        const int32_t v1 = static_cast<int32_t>(sbits[i * 2u + 1u]);
                        const uint32_t lo = (v0 < 0) ? 0u : ((static_cast<uint32_t>(v0) >> 15) & 0xFFFFu);
                        const uint32_t hi = (v1 < 0) ? 0u : ((static_cast<uint32_t>(v1) >> 15) & 0xFFFFu);
                        out[i] = lo | (hi << 16);
                    }
                    write_vfpu_dest_bits(state_, vd, out_n, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                case 0x1Fu: {  // VI2S.P/.Q (2 or 4x int32 -> 1 or 2x 2s16)
                    const uint32_t out_n = (n == 4u) ? 2u : 1u;
                    std::array<uint32_t, 4> out{};
                    for (uint32_t i = 0u; i < out_n; ++i) {
                        const uint32_t lo = (sbits[i * 2u] >> 16) & 0xFFFFu;
                        const uint32_t hi = (sbits[i * 2u + 1u] >> 16) & 0xFFFFu;
                        out[i] = lo | (hi << 16);
                    }
                    write_vfpu_dest_bits(state_, vd, out_n, out);
                    state_.clear_vfpu_prefixes();
                    return;
                }
                default:
                    state_.halted = true;
                    return;
            }
        }
        case 0x02u: {  // VF4-1.3
            std::array<float, 4> s{};
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            switch (rt) {
                case 0x00u:  // VSRT1.Q
                    d[0] = (s[0] < s[1]) ? s[0] : s[1];
                    d[1] = (s[0] > s[1]) ? s[0] : s[1];
                    d[2] = (s[2] < s[3]) ? s[2] : s[3];
                    d[3] = (s[2] > s[3]) ? s[2] : s[3];
                    write_vfpu_dest(state_, vd, 4u, d);
                    break;
                case 0x01u:  // VSRT2.Q
                    d[0] = (s[0] < s[3]) ? s[0] : s[3];
                    d[1] = (s[1] < s[2]) ? s[1] : s[2];
                    d[2] = (s[1] > s[2]) ? s[1] : s[2];
                    d[3] = (s[0] > s[3]) ? s[0] : s[3];
                    write_vfpu_dest(state_, vd, 4u, d);
                    break;
                case 0x02u:  // VBFY1.P / VBFY1.Q
                    d[0] = s[0] + s[1];
                    d[1] = s[0] - s[1];
                    if (n == 4u) {
                        d[2] = s[2] + s[3];
                        d[3] = s[2] - s[3];
                    }
                    write_vfpu_dest(state_, vd, n, d);
                    break;
                case 0x03u:  // VBFY2.Q
                    d[0] = s[0] + s[2];
                    d[1] = s[1] + s[3];
                    d[2] = s[0] - s[2];
                    d[3] = s[1] - s[3];
                    write_vfpu_dest(state_, vd, 4u, d);
                    break;
                case 0x04u:  // VOCP (1 - x)
                    for (uint32_t i = 0u; i < n; ++i) d[i] = 1.0f - s[i];
                    write_vfpu_dest(state_, vd, n, d);
                    break;
                case 0x05u: {  // VSOCP.S / VSOCP.P (split 1-x, x clamped to [0, 1])
                    const uint32_t out_n = (n == 2u) ? 4u : 2u;
                    for (uint32_t i = 0u; i < n && (i * 2u + 1u) < out_n; ++i) {
                        d[i * 2u + 0u] = std::clamp(1.0f - s[i], 0.0f, 1.0f);
                        d[i * 2u + 1u] = std::clamp(s[i], 0.0f, 1.0f);
                    }
                    write_vfpu_dest(state_, vd, out_n, d);
                    break;
                }
                case 0x06u: {  // VFAD (horizontal sum -> single)
                    float sum = 0.0f;
                    for (uint32_t i = 0u; i < n; ++i) sum += s[i];
                    d[0] = sum;
                    write_vfpu_dest(state_, vd, 1u, d);
                    break;
                }
                case 0x07u: {  // VAVG (horizontal average -> single)
                    float sum = 0.0f;
                    for (uint32_t i = 0u; i < n; ++i) sum += s[i];
                    d[0] = sum / static_cast<float>(n);
                    write_vfpu_dest(state_, vd, 1u, d);
                    break;
                }
                case 0x08u:  // VSRT3.Q
                    d[0] = (s[0] > s[1]) ? s[0] : s[1];
                    d[1] = (s[0] < s[1]) ? s[0] : s[1];
                    d[2] = (s[2] > s[3]) ? s[2] : s[3];
                    d[3] = (s[2] < s[3]) ? s[2] : s[3];
                    write_vfpu_dest(state_, vd, 4u, d);
                    break;
                case 0x09u:  // VSRT4.Q
                    d[0] = (s[0] > s[3]) ? s[0] : s[3];
                    d[1] = (s[1] > s[2]) ? s[1] : s[2];
                    d[2] = (s[1] < s[2]) ? s[1] : s[2];
                    d[3] = (s[0] < s[3]) ? s[0] : s[3];
                    write_vfpu_dest(state_, vd, 4u, d);
                    break;
                case 0x0Au:  // VSGN
                    for (uint32_t i = 0u; i < n; ++i) d[i] = s[i] > 0.0f ? 1.0f : (s[i] < 0.0f ? -1.0f : 0.0f);
                    write_vfpu_dest(state_, vd, n, d);
                    break;
                case 0x10u: {  // VMFVC (move VFPU control reg -> VPR single)
                    const uint32_t vc = vs & 0xFu;
                    state_.vpr[vfpu_single_index(vd)] = state_.vfpu_ctrl[vc];
                    break;
                }
                case 0x11u: {  // VMTVC (move VPR single -> VFPU control reg)
                    const uint32_t vc = vd & 0xFu;
                    state_.vfpu_ctrl[vc] = state_.vpr[vfpu_single_index(vs)];
                    if (vc == 0u) {
                        state_.vfpu_spfx_active = true;
                        return;
                    }
                    if (vc == 1u) {
                        state_.vfpu_tpfx_active = true;
                        return;
                    }
                    if (vc == 2u) {
                        state_.vfpu_dpfx_active = true;
                        return;
                    }
                    break;
                }
                default:
                    state_.halted = true;
                    return;
            }
            break;
        }
        case 0x03u: {  // VCST
            d.fill(vcst_lookup(rt));
            write_vfpu_dest(state_, vd, n, d);
            break;
        }
        case 0x10u:  // VF2IN
        case 0x11u:  // VF2IZ
        case 0x12u:  // VF2IU
        case 0x13u: {  // VF2ID
            std::array<float, 4> s{};
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            const float scale = fmath::exp2_f(static_cast<float>(rt));
            std::array<uint32_t, 4> out{};
            const uint32_t rmode = rs & 3u;
            for (uint32_t i = 0u; i < n; ++i) {
                out[i] = static_cast<uint32_t>(fmath::float_to_int32_sat(s[i] * scale, rmode));
            }
            write_vfpu_dest_bits(state_, vd, n, out);
            break;
        }
        case 0x14u: {  // VI2F
            std::array<uint32_t, 4> idx{};
            decode_vfpu_vector(vs, n, idx);
            const float inv_scale = 1.0f / fmath::exp2_f(static_cast<float>(rt));
            for (uint32_t i = 0u; i < n; ++i) {
                d[i] = static_cast<float>(static_cast<int32_t>(state_.vpr[idx[i]])) * inv_scale;
            }
            write_vfpu_dest(state_, vd, n, d);
            break;
        }
        case 0x15u: {  // VCMOVT / VCMOVF
            std::array<float, 4> s{};
            std::array<float, 4> existing{};
            read_vfpu_source(state_, vs, n, state_.vfpu_spfx_active, state_.vfpu_ctrl[0u], s);
            read_vfpu_source(state_, vd, n, false, 0u, existing);
            const uint32_t imm = rt;
            const bool want_false = (imm & 8u) != 0u;
            const uint32_t cc = state_.vfpu_ctrl[3u];
            const uint32_t sel = imm & 7u;
            for (uint32_t i = 0u; i < n; ++i) {
                bool bit = false;
                if (sel < 4u) {
                    bit = ((cc >> sel) & 1u) != 0u;
                } else if (sel == 4u) {
                    bit = (cc & 0x10u) != 0u;
                } else if (sel == 5u) {
                    bit = (cc & 0x20u) != 0u;
                } else {
                    bit = ((cc >> i) & 1u) != 0u;
                }
                const bool copy = want_false ? !bit : bit;
                d[i] = copy ? s[i] : existing[i];
            }
            write_vfpu_dest(state_, vd, n, d);
            break;
        }
        default:
            state_.halted = true;
            return;
    }
    state_.clear_vfpu_prefixes();
}

void AllegrexCpu::exec_vfpu5(uint32_t instr) {
    const uint32_t funct = (instr >> 23) & 7u;
    switch (funct) {
        case 0u:
        case 1u:  // VPFXS
            state_.vfpu_ctrl[0u] = instr & 0xFFFFFu;
            state_.vfpu_spfx_active = true;
            return;
        case 2u:
        case 3u:  // VPFXT
            state_.vfpu_ctrl[1u] = instr & 0xFFFFFu;
            state_.vfpu_tpfx_active = true;
            return;
        case 4u:
        case 5u:  // VPFXD
            state_.vfpu_ctrl[2u] = instr & 0xFFFFu;
            state_.vfpu_dpfx_active = true;
            return;
        case 6u: {  // VIIM.S
            const uint32_t vt = (instr >> 16) & 0x7Fu;
            const int16_t imm = static_cast<int16_t>(instr & 0xFFFFu);
            state_.set_vpr_f(vfpu_single_index(vt), static_cast<float>(imm));
            state_.clear_vfpu_prefixes();
            return;
        }
        case 7u: {  // VFIM.S
            const uint32_t vt = (instr >> 16) & 0x7Fu;
            const uint16_t imm = static_cast<uint16_t>(instr & 0xFFFFu);
            state_.set_vpr_f(vfpu_single_index(vt), fmath::half_to_float(imm));
            state_.clear_vfpu_prefixes();
            return;
        }
        default:
            state_.halted = true;
            return;
    }
}

void AllegrexCpu::exec_vfpu6(uint32_t instr) {
    const uint32_t funct = (instr >> 23) & 7u;
    const uint32_t vsize = vsize_from_instr(instr);
    const uint32_t n = vsize + 1u;
    const uint32_t vd = instr & 0x7Fu;
    const uint32_t vs = (instr >> 8) & 0x7Fu;
    const uint32_t vt = (instr >> 16) & 0x7Fu;

    switch (funct) {
        case 0u: {  // VMMUL (ms already encoded with ^ 0x20 transpose bit)
            if (n < 2u) {
                state_.halted = true;
                return;
            }
            float result[4][4]{};
            std::array<float, 4> row_s{};
            std::array<float, 4> col_t{};
            for (uint32_t r = 0u; r < n; ++r) {
                read_vfpu_source(state_, matrix_col_vreg(vs, r), n, false, 0u, row_s);
                for (uint32_t c = 0u; c < n; ++c) {
                    read_vfpu_source(state_, matrix_col_vreg(vt, c), n, false, 0u, col_t);
                    float dot = 0.0f;
                    for (uint32_t k = 0u; k < n; ++k) {
                        dot += row_s[k] * col_t[k];
                    }
                    result[c][r] = dot;
                }
            }
            for (uint32_t c = 0u; c < n; ++c) {
                std::array<float, 4> col{result[c][0], result[c][1], result[c][2], result[c][3]};
                write_vfpu_dest(state_, matrix_col_vreg(vd, c), n, col);
            }
            break;
        }
        case 1u:
        case 2u:
        case 3u: {  // VTFM2/3/4 (vsize == funct) and VHTFM2/3/4 (vsize == funct - 1)
            const uint32_t dim = funct + 1u;  // 2, 3, or 4
            const bool homogeneous = (vsize + 1u < dim);
            std::array<float, 4> tvec{};
            read_vfpu_source(state_, vt, homogeneous ? (dim - 1u) : dim, false, 0u, tvec);
            if (homogeneous) {
                tvec[dim - 1u] = 1.0f;
            }
            std::array<float, 4> row_s{};
            std::array<float, 4> d{};
            for (uint32_t r = 0u; r < dim; ++r) {
                read_vfpu_source(state_, matrix_col_vreg(vs, r), dim, false, 0u, row_s);
                float dot = 0.0f;
                for (uint32_t k = 0u; k < dim; ++k) {
                    dot += row_s[k] * tvec[k];
                }
                d[r] = dot;
            }
            write_vfpu_dest(state_, vd, dim, d);
            break;
        }
        case 4u: {  // VMSCL
            std::array<float, 4> t{};
            read_vfpu_source(state_, vt, 1u, false, 0u, t);
            std::array<float, 4> col_s{};
            std::array<float, 4> col_d{};
            for (uint32_t c = 0u; c < n; ++c) {
                read_vfpu_source(state_, matrix_col_vreg(vs, c), n, false, 0u, col_s);
                for (uint32_t r = 0u; r < n; ++r) col_d[r] = col_s[r] * t[0];
                write_vfpu_dest(state_, matrix_col_vreg(vd, c), n, col_d);
            }
            break;
        }
        case 5u: {  // VCRSP.T / VQMUL.Q
            std::array<float, 4> s{};
            std::array<float, 4> t{};
            std::array<float, 4> d{};
            if (n == 3u) {  // VCRSP.T
                read_vfpu_source(state_, vs, 3u, false, 0u, s);
                read_vfpu_source(state_, vt, 3u, false, 0u, t);
                d[0] = s[1] * t[2] - s[2] * t[1];
                d[1] = s[2] * t[0] - s[0] * t[2];
                d[2] = s[0] * t[1] - s[1] * t[0];
                write_vfpu_dest(state_, vd, 3u, d);
            } else if (n == 4u) {  // VQMUL.Q
                read_vfpu_source(state_, vs, 4u, false, 0u, s);
                read_vfpu_source(state_, vt, 4u, false, 0u, t);
                d[0] = s[3] * t[0] + s[0] * t[3] + s[1] * t[2] - s[2] * t[1];
                d[1] = s[3] * t[1] - s[0] * t[2] + s[1] * t[3] + s[2] * t[0];
                d[2] = s[3] * t[2] + s[0] * t[1] - s[1] * t[0] + s[2] * t[3];
                d[3] = s[3] * t[3] - s[0] * t[0] - s[1] * t[1] - s[2] * t[2];
                write_vfpu_dest(state_, vd, 4u, d);
            } else {
                state_.halted = true;
                return;
            }
            break;
        }
        case 7u: {  // VF6-1.1 / VROT / VF6-1.2
            const uint32_t sub = (instr >> 20) & 7u;
            if (sub == 2u || sub == 3u) {  // VROT
                const uint32_t rot = (instr >> 16) & 0x1Fu;
                const uint32_t cos_idx = rot & 3u;
                const uint32_t sin_idx = (rot >> 2) & 3u;
                const bool neg_sin = (rot & 0x10u) != 0u;
                const float angle = state_.vpr_f(vfpu_single_index(vs));
                const float c = fmath::vfpu_cos_f(angle);
                const float s = neg_sin ? -fmath::vfpu_sin_f(angle) : fmath::vfpu_sin_f(angle);
                std::array<float, 4> d{};
                if (sin_idx == cos_idx && sin_idx < n) {
                    d.fill(s);
                    d[cos_idx] = c;
                } else if (cos_idx == n && sin_idx == n) {
                    d.fill(s);
                } else {
                    if (cos_idx < n) d[cos_idx] = c;
                    if (sin_idx < n) d[sin_idx] = s;
                }
                write_vfpu_dest(state_, vd, n, d);
                break;
            }
            if (sub == 0u) {  // VF6-1.2
                const uint32_t op2 = (instr >> 16) & 0xFu;
                switch (op2) {
                    case 0u: {  // VMMOV
                        std::array<float, 4> col{};
                        for (uint32_t c = 0u; c < n; ++c) {
                            read_vfpu_source(state_, matrix_col_vreg(vs, c), n, false, 0u, col);
                            write_vfpu_dest(state_, matrix_col_vreg(vd, c), n, col);
                        }
                        break;
                    }
                    case 3u: {  // VMIDT
                        for (uint32_t c = 0u; c < n; ++c) {
                            std::array<float, 4> col{0.0f, 0.0f, 0.0f, 0.0f};
                            col[c] = 1.0f;
                            write_vfpu_dest(state_, matrix_col_vreg(vd, c), n, col);
                        }
                        break;
                    }
                    case 6u:  // VMZERO
                    case 7u: {  // VMONE
                        const float fill_val = (op2 == 7u) ? 1.0f : 0.0f;
                        const std::array<float, 4> col{fill_val, fill_val, fill_val, fill_val};
                        for (uint32_t c = 0u; c < n; ++c) {
                            write_vfpu_dest(state_, matrix_col_vreg(vd, c), n, col);
                        }
                        break;
                    }
                    default:
                        state_.halted = true;
                        return;
                }
                break;
            }
            state_.halted = true;
            return;
        }
        default:
            state_.halted = true;
            return;
    }
    state_.clear_vfpu_prefixes();
}

}  // namespace p5psp::core