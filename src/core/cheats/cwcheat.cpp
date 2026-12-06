#include "core/cheats/cwcheat.hpp"

#include <cstdio>
#include <cstring>

#include "platform/pal.hpp"

namespace p5psp::core {

namespace {

constexpr uint32_t kPspUserRamBase = 0x08800000u;

void copy_str(char* dst, size_t cap, const char* src) noexcept {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0u;
    while (i + 1u < cap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

bool parse_hex_u32(const char* s, uint32_t& out) noexcept {
    if (!s) return false;
    while (*s == ' ' || *s == '\t') ++s;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    uint32_t v = 0u;
    bool any = false;
    while (*s != '\0') {
        char c = *s;
        uint32_t d = 0u;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
        else break;
        v = (v << 4u) | d;
        any = true;
        ++s;
    }
    out = v;
    return any;
}

void build_cheat_path(const char* disc_id, char* out, size_t cap) noexcept {
    char clean[24]{};
    size_t j = 0u;
    if (disc_id) {
        for (size_t i = 0u; disc_id[i] != '\0' && j + 1u < sizeof(clean); ++i) {
            const char c = disc_id[i];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
                clean[j++] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
            }
        }
    }
    if (j == 0u) copy_str(clean, sizeof(clean), "DEFAULT");
    std::snprintf(out, cap, "%s/cheats/%s.ini", platform::persistent_root_dir(), clean);
}

}  // namespace

void CwCheatEngine::clear() noexcept {
    disc_id_[0] = '\0';
    game_title_[0] = '\0';
    cheat_count_ = 0u;
}

size_t CwCheatEngine::enabled_count() const noexcept {
    size_t n = 0u;
    for (size_t i = 0u; i < cheat_count_; ++i) {
        if (cheats_[i].enabled) ++n;
    }
    return n;
}

bool CwCheatEngine::parse_buffer(const char* text, size_t len, const char* disc_id, const char* game_title) noexcept {
    clear();
    copy_str(disc_id_, sizeof(disc_id_), disc_id);
    copy_str(game_title_, sizeof(game_title_), game_title);
    if (!text || len == 0u) return false;

    size_t pos = 0u;
    int32_t cur_idx = -1;
    while (pos < len) {
        size_t eol = pos;
        while (eol < len && text[eol] != '\n' && text[eol] != '\r') ++eol;

        char line[160]{};
        const size_t llen = (eol - pos < sizeof(line) - 1u) ? (eol - pos) : (sizeof(line) - 1u);
        std::memcpy(line, text + pos, llen);
        line[llen] = '\0';

        // Advance past CRLF
        pos = eol;
        while (pos < len && (text[pos] == '\n' || text[pos] == '\r')) ++pos;

        // Trim leading spaces
        const char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0' || *p == '#' || *p == ';') continue;

        if (std::strncmp(p, "_S ", 3u) == 0) {
            if (disc_id_[0] == '\0') copy_str(disc_id_, sizeof(disc_id_), p + 3);
        } else if (std::strncmp(p, "_G ", 3u) == 0) {
            if (game_title_[0] == '\0') copy_str(game_title_, sizeof(game_title_), p + 3);
        } else if (std::strncmp(p, "_C0 ", 4u) == 0 || std::strncmp(p, "_C1 ", 4u) == 0) {
            if (cheat_count_ < kMaxCheats) {
                cur_idx = static_cast<int32_t>(cheat_count_++);
                cheats_[cur_idx] = CheatEntry{};
                cheats_[cur_idx].enabled = (p[2] == '1');
                copy_str(cheats_[cur_idx].name, sizeof(cheats_[cur_idx].name), p + 4);
            } else {
                cur_idx = -1;
            }
        } else if (std::strncmp(p, "_L ", 3u) == 0 && cur_idx >= 0) {
            auto& entry = cheats_[cur_idx];
            if (entry.line_count < kMaxLinesPerCheat) {
                const char* q = p + 3;
                while (*q == ' ' || *q == '\t') ++q;
                uint32_t a = 0u;
                uint32_t v = 0u;
                if (parse_hex_u32(q, a)) {
                    while (*q != '\0' && *q != ' ' && *q != '\t') ++q;
                    while (*q == ' ' || *q == '\t') ++q;
                    if (parse_hex_u32(q, v)) {
                        entry.lines[entry.line_count++] = CodeLine{a, v};
                    }
                }
            }
        }
    }
    return cheat_count_ > 0u;
}

bool CwCheatEngine::load_for_disc(const char* disc_id, const char* game_title) noexcept {
    clear();
    copy_str(disc_id_, sizeof(disc_id_), disc_id);
    copy_str(game_title_, sizeof(game_title_), game_title);
    if (!disc_id || disc_id[0] == '\0') return false;

    char path[256];
    build_cheat_path(disc_id, path, sizeof(path));
    static uint8_t s_buf[32768]{};
    const size_t n = platform::read_file_bytes(path, s_buf, sizeof(s_buf) - 1u, nullptr);
    if (n == 0u) return false;
    s_buf[n] = 0u;
    return parse_buffer(reinterpret_cast<const char*>(s_buf), n, disc_id, game_title);
}

bool CwCheatEngine::save_for_disc() const noexcept {
    if (disc_id_[0] == '\0') return false;
    char dir[256];
    std::snprintf(dir, sizeof(dir), "%s/cheats", platform::persistent_root_dir());
    (void)platform::make_directory_recursive(dir);

    char path[256];
    build_cheat_path(disc_id_, path, sizeof(path));

    static char s_out[32768]{};
    size_t pos = 0u;
    auto append = [&](const char* s) noexcept {
        if (!s) return;
        while (*s != '\0' && pos + 1u < sizeof(s_out)) {
            s_out[pos++] = *s++;
        }
    };
    char line[128];
    std::snprintf(line, sizeof(line), "_S %s\n", disc_id_);
    append(line);
    if (game_title_[0] != '\0') {
        std::snprintf(line, sizeof(line), "_G %s\n", game_title_);
        append(line);
    }
    for (size_t i = 0u; i < cheat_count_; ++i) {
        const auto& c = cheats_[i];
        std::snprintf(line, sizeof(line), "_C%u %s\n", c.enabled ? 1u : 0u, c.name);
        append(line);
        for (uint16_t j = 0u; j < c.line_count; ++j) {
            std::snprintf(line, sizeof(line), "_L 0x%08X 0x%08X\n", c.lines[j].addr, c.lines[j].val);
            append(line);
        }
    }
    s_out[pos] = '\0';
    return platform::write_file_atomic(path, reinterpret_cast<const uint8_t*>(s_out), pos);
}

bool CwCheatEngine::toggle_cheat(size_t index, bool persist) noexcept {
    if (index >= cheat_count_) return false;
    cheats_[index].enabled = !cheats_[index].enabled;
    if (persist) {
        (void)save_for_disc();
    }
    return true;
}

void CwCheatEngine::apply_frame(PspMemory& mem, uint32_t psp_buttons) const noexcept {
    for (size_t ci = 0u; ci < cheat_count_; ++ci) {
        const auto& c = cheats_[ci];
        if (!c.enabled) continue;

        uint16_t skip = 0u;
        for (uint16_t i = 0u; i < c.line_count; ++i) {
            if (skip > 0u) {
                --skip;
                continue;
            }
            const uint32_t raw_a = c.lines[i].addr;
            const uint32_t val = c.lines[i].val;
            const uint32_t op = (raw_a >> 28u) & 0xFu;
            const uint32_t off = raw_a & 0x0FFFFFFFu;
            const uint32_t va = kPspUserRamBase + off;

            switch (op) {
                case 0x0u:  // 8-bit constant write
                    if (mem.is_valid_range(va, 1u)) mem.write8(va, static_cast<uint8_t>(val & 0xFFu));
                    break;
                case 0x1u:  // 16-bit constant write
                    if (mem.is_valid_range(va, 2u)) mem.write16(va, static_cast<uint16_t>(val & 0xFFFFu));
                    break;
                case 0x2u:  // 32-bit constant write
                    if (mem.is_valid_range(va, 4u)) mem.write32(va, val);
                    break;
                case 0x3u: {  // Increment / decrement
                    const uint32_t sub = (raw_a >> 20u) & 0xFu;
                    const uint32_t target_va = kPspUserRamBase + (val & 0x0FFFFFFFu);
                    const uint32_t delta = raw_a & 0xFFFFFu;
                    if (sub == 0x1u && mem.is_valid_range(target_va, 1u)) {
                        mem.write8(target_va, static_cast<uint8_t>(mem.read8(target_va) + delta));
                    } else if (sub == 0x2u && mem.is_valid_range(target_va, 1u)) {
                        mem.write8(target_va, static_cast<uint8_t>(mem.read8(target_va) - delta));
                    } else if (sub == 0x3u && mem.is_valid_range(target_va, 2u)) {
                        mem.write16(target_va, static_cast<uint16_t>(mem.read16(target_va) + delta));
                    } else if (sub == 0x4u && mem.is_valid_range(target_va, 2u)) {
                        mem.write16(target_va, static_cast<uint16_t>(mem.read16(target_va) - delta));
                    } else if (sub == 0x5u && i + 1u < c.line_count && mem.is_valid_range(target_va, 4u)) {
                        mem.write32(target_va, mem.read32(target_va) + c.lines[i + 1u].addr);
                        ++i;
                    } else if (sub == 0x6u && i + 1u < c.line_count && mem.is_valid_range(target_va, 4u)) {
                        mem.write32(target_va, mem.read32(target_va) - c.lines[i + 1u].addr);
                        ++i;
                    }
                    break;
                }
                case 0x4u: {  // 32-bit multi-write / slide code
                    if (i + 1u < c.line_count) {
                        const uint32_t count = (val >> 16u) & 0xFFFFu;
                        const uint32_t step = (val & 0xFFFFu) * 4u;
                        const uint32_t start_v = c.lines[i + 1u].addr;
                        const uint32_t inc_v = c.lines[i + 1u].val;
                        for (uint32_t k = 0u; k < count && k < 256u; ++k) {
                            const uint32_t dst = va + k * step;
                            if (mem.is_valid_range(dst, 4u)) {
                                mem.write32(dst, start_v + k * inc_v);
                            }
                        }
                        ++i;
                    }
                    break;
                }
                case 0x6u: {  // Pointer write
                    if (i + 1u < c.line_count && mem.is_valid_range(va, 4u)) {
                        const uint32_t base_ptr = mem.read32(va);
                        const uint32_t type = (c.lines[i + 1u].addr >> 16u) & 0xFu;
                        const uint32_t ptr_off = c.lines[i + 1u].val;
                        const uint32_t dst = base_ptr + ptr_off;
                        if (type == 0u && mem.is_valid_range(dst, 1u)) {
                            mem.write8(dst, static_cast<uint8_t>(val & 0xFFu));
                        } else if (type == 1u && mem.is_valid_range(dst, 2u)) {
                            mem.write16(dst, static_cast<uint16_t>(val & 0xFFFFu));
                        } else if (type == 2u && mem.is_valid_range(dst, 4u)) {
                            mem.write32(dst, val);
                        }
                        ++i;
                    }
                    break;
                }
                case 0xDu: {  // Conditional (memory or Joker button mask)
                    const uint32_t sub = (val >> 28u) & 0xFu;
                    if (sub == 0x1u || sub == 0x3u) {
                        // Joker button check: 0xD000000N 0x1000MMMM (equal) / 0x3000MMMM (not equal)
                        const uint32_t lines_to_skip = (off & 0xFFu) + 1u;
                        const uint32_t mask = val & 0x00FFFFFFu;
                        const bool ok = (sub == 0x1u) ? ((psp_buttons & mask) == mask) : ((psp_buttons & mask) != mask);
                        if (!ok) skip = static_cast<uint16_t>(lines_to_skip);
                    } else if (mem.is_valid_range(va, 2u)) {
                        const uint32_t cmp = val & 0xFFFFu;
                        const uint32_t cur = mem.read16(va);
                        bool ok = true;
                        if (sub == 0x0u) ok = (cur == cmp);
                        else if (sub == 0x2u) ok = (cur != cmp);
                        else if (sub == 0x4u) ok = (cur < cmp);
                        else if (sub == 0x6u) ok = (cur > cmp);
                        if (!ok) skip = 1u;
                    }
                    break;
                }
                case 0xEu: {  // Multi-line 16-bit conditional
                    const uint32_t cond_lines = (raw_a >> 16u) & 0xFFu;
                    const uint32_t cmp = raw_a & 0xFFFFu;
                    const uint32_t t_op = (val >> 28u) & 0xFu;
                    const uint32_t target_va = kPspUserRamBase + (val & 0x0FFFFFFFu);
                    if (mem.is_valid_range(target_va, 2u)) {
                        const uint32_t cur = mem.read16(target_va);
                        bool ok = true;
                        if (t_op == 0u) ok = (cur == cmp);
                        else if (t_op == 1u) ok = (cur != cmp);
                        else if (t_op == 2u) ok = (cur < cmp);
                        else if (t_op == 3u) ok = (cur > cmp);
                        if (!ok) skip = static_cast<uint16_t>(cond_lines);
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }
}

}  // namespace p5psp::core
