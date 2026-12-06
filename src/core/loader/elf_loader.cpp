#include "core/loader/elf_loader.hpp"

#include <array>
#include <cstring>

#include "core/loader/prx_decryptor.hpp"
#include "platform/pal.hpp"

namespace p5psp::core {

namespace {

constexpr uint32_t kElfMagic = 0x464C457Fu;      // "\x7FELF"
constexpr uint32_t kPspCryptMagic = 0x5053507Eu; // "~PSP"
constexpr uint32_t kSceCryptMagic = 0x4543537Eu; // "~SCE"
constexpr uint16_t kEtExec = 2u;
constexpr uint16_t kEtPspPrx = 0xFFA0u;
constexpr uint16_t kEmMips = 8u;

constexpr uint32_t kPtLoad = 1u;
constexpr uint32_t kPtMipsReginfo = 0x70000000u;
constexpr uint32_t kPtPrxRelocA = 0x700000A0u;

constexpr uint32_t kShPrxReloc = 0x700000A0u;

[[nodiscard]] uint16_t read_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

[[nodiscard]] uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

struct Phdr {
    uint32_t type = 0u;
    uint32_t offset = 0u;
    uint32_t vaddr = 0u;
    uint32_t paddr = 0u;
    uint32_t filesz = 0u;
    uint32_t memsz = 0u;
    uint32_t flags = 0u;
    uint32_t align = 0u;
};

Phdr read_phdr(const uint8_t* p) noexcept {
    return Phdr{
        .type = read_le32(p + 0x00u),
        .offset = read_le32(p + 0x04u),
        .vaddr = read_le32(p + 0x08u),
        .paddr = read_le32(p + 0x0Cu),
        .filesz = read_le32(p + 0x10u),
        .memsz = read_le32(p + 0x14u),
        .flags = read_le32(p + 0x18u),
        .align = read_le32(p + 0x1Cu),
    };
}

void read_guest_cstr(const PspMemory& mem, uint32_t addr, char* dst, size_t cap) noexcept {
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

bool apply_prx_reloc_table(const uint8_t* table,
                           size_t table_bytes,
                           const std::array<Phdr, 16>& phdrs,
                           size_t phnum,
                           uint32_t base,
                           PspMemory& mem,
                           uint32_t& reloc_counter) noexcept {
    struct PendingHi16 {
        uint32_t site_va = 0u;
        uint32_t addr_delta = 0u;
    };
    std::array<PendingHi16, 256u> hi_queue{};
    size_t hi_count = 0u;

    const size_t entry_count = table_bytes / 8u;
    for (size_t i = 0u; i < entry_count; ++i) {
        const uint32_t r_offset = read_le32(table + i * 8u);
        const uint32_t r_info = read_le32(table + i * 8u + 4u);
        const uint32_t type = r_info & 0xFFu;
        const uint32_t ofs_seg = (r_info >> 8) & 0xFFu;
        const uint32_t addr_seg = (r_info >> 16) & 0xFFu;

        if (type == 0u) {  // R_MIPS_NONE
            continue;
        }
        if (ofs_seg >= phnum || addr_seg >= phnum) {
            return false;
        }

        const uint32_t site_va = base + phdrs[ofs_seg].vaddr + r_offset;
        const uint32_t addr_delta = base + phdrs[addr_seg].vaddr;
        if (!mem.is_valid_range(site_va, 4u)) {
            return false;
        }

        const uint32_t word = mem.read32(site_va);
        switch (type) {
            case 2u:  // R_MIPS_32
                mem.write32(site_va, word + addr_delta);
                break;
            case 4u: {  // R_MIPS_26
                const uint32_t target = ((word & 0x03FFFFFFu) << 2) + addr_delta;
                mem.write32(site_va, (word & 0xFC000000u) | ((target >> 2) & 0x03FFFFFFu));
                break;
            }
            case 5u:  // R_MIPS_HI16
                if (hi_count < hi_queue.size()) {
                    hi_queue[hi_count++] = PendingHi16{site_va, addr_delta};
                }
                break;
            case 6u: {  // R_MIPS_LO16
                const int32_t lo_s = static_cast<int16_t>(word & 0xFFFFu);
                const uint32_t lo_val = static_cast<uint32_t>(lo_s + static_cast<int32_t>(addr_delta));
                mem.write32(site_va, (word & 0xFFFF0000u) | (lo_val & 0xFFFFu));
                if (hi_count > 0u) {
                    size_t kept = 0u;
                    for (size_t h = 0u; h < hi_count; ++h) {
                        if (hi_queue[h].addr_delta == addr_delta) {
                            const uint32_t hi_w = mem.read32(hi_queue[h].site_va);
                            const int32_t full = (static_cast<int32_t>(hi_w & 0xFFFFu) << 16) + lo_s +
                                                 static_cast<int32_t>(addr_delta);
                            const uint32_t new_hi = static_cast<uint32_t>((full + 0x8000) >> 16) & 0xFFFFu;
                            mem.write32(hi_queue[h].site_va, (hi_w & 0xFFFF0000u) | new_hi);
                        } else {
                            hi_queue[kept++] = hi_queue[h];
                        }
                    }
                    hi_count = kept;
                }
                break;
            }
            case 1u: {  // R_MIPS_16
                const uint32_t val = ((word & 0xFFFFu) + addr_delta) & 0xFFFFu;
                mem.write32(site_va, (word & 0xFFFF0000u) | val);
                break;
            }
            default:
                break;
        }
        ++reloc_counter;
    }
    return true;
}

void parse_module_info(const uint8_t* mod_ptr,
                       uint32_t base_shift,
                       const PspMemory& mem,
                       LoadedElfInfo& out) noexcept {
    out.mod_attribute = read_le16(mod_ptr + 0x00u);
    for (size_t i = 0u; i < 27u; ++i) {
        out.mod_name[i] = static_cast<char>(mod_ptr[0x04u + i]);
    }
    out.mod_name[27] = '\0';

    const uint32_t raw_gp = read_le32(mod_ptr + 0x20u);
    if (raw_gp != 0u) {
        out.gp_value = (base_shift != 0u && raw_gp < base_shift) ? (raw_gp + base_shift) : raw_gp;
    } else {
        out.gp_value = 0u;
    }

    uint32_t stub_top = read_le32(mod_ptr + 0x2Cu);
    uint32_t stub_end = read_le32(mod_ptr + 0x30u);
    if (stub_top != 0u && stub_end > stub_top) {
        if (base_shift != 0u && stub_top < base_shift) {
            stub_top += base_shift;
            stub_end += base_shift;
        }
        uint32_t cursor = stub_top;
        while (cursor + 20u <= stub_end && out.library_count < LoadedElfInfo::kMaxImportLibraries) {
            if (!mem.is_valid_range(cursor, 20u)) {
                break;
            }
            const uint32_t lib_name_va = mem.read32(cursor + 0u);
            const uint32_t meta = mem.read32(cursor + 8u);
            const uint8_t size_words = static_cast<uint8_t>(meta & 0xFFu);
            const uint8_t var_count = static_cast<uint8_t>((meta >> 8) & 0xFFu);
            const uint16_t func_count = static_cast<uint16_t>((meta >> 16) & 0xFFFFu);
            const uint32_t nid_table = mem.read32(cursor + 12u);
            const uint32_t func_table = mem.read32(cursor + 16u);

            ImportLibraryInfo& lib = out.libraries[out.library_count++];
            read_guest_cstr(mem, lib_name_va, lib.name, sizeof(lib.name));
            lib.nid_table_addr = nid_table;
            lib.func_table_addr = func_table;
            lib.func_count = func_count;
            lib.var_count = var_count;
            out.total_imported_funcs += func_count;

            const uint32_t stride = size_words >= 5u ? static_cast<uint32_t>(size_words) * 4u : 20u;
            cursor += stride;
        }
    }
}

}  // namespace

bool is_encrypted_psp_prx(const uint8_t* data, size_t size) noexcept {
    if (!data || size < 4u) {
        return false;
    }
    const uint32_t m = read_le32(data);
    return m == kPspCryptMagic || m == kSceCryptMagic;
}

bool is_runnable_psp_binary(const uint8_t* data, size_t size) noexcept {
    if (!data || size < 4u) {
        return false;
    }
    const uint32_t m = read_le32(data);
    return m == kElfMagic || m == kPspCryptMagic || m == kSceCryptMagic;
}

LoadedElfInfo load_psp_elf(const uint8_t* data,
                           size_t size,
                           PspMemory& mem,
                           uint32_t prx_load_base) noexcept {
    LoadedElfInfo out{};
    if (!data || size < 52u) {
        return out;
    }
    if (is_encrypted_psp_prx(data, size)) {
        const size_t needed = prx_required_output_size(data, size);
        if (needed == 0u) {
            out.status = ElfLoadStatus::EncryptedPspPrx;
            return out;
        }
        auto dec_buf = platform::allocate_guest_memory(needed);
        if (!dec_buf.data) {
            out.status = ElfLoadStatus::EncryptedPspPrx;
            return out;
        }
        size_t dec_size = 0u;
        PrxDecryptInfo dec_info{};
        const PrxDecryptStatus dec_st = decrypt_psp_prx(
            data, size, static_cast<uint8_t*>(dec_buf.data), needed, &dec_size, &dec_info);
        if (dec_st != PrxDecryptStatus::Ok || dec_size < 52u) {
            platform::free_guest_memory(dec_buf);
            out.status = ElfLoadStatus::EncryptedPspPrx;
            out.prx_tag = dec_info.tag;
            return out;
        }
        out = load_psp_elf(static_cast<const uint8_t*>(dec_buf.data), dec_size, mem, prx_load_base);
        platform::free_guest_memory(dec_buf);
        out.was_encrypted_prx = true;
        out.prx_tag = dec_info.tag;
        return out;
    }
    if (read_le32(data) != kElfMagic || data[4] != 1u || data[5] != 1u) {
        out.status = ElfLoadStatus::InvalidHeader;
        return out;
    }

    const uint16_t e_type = read_le16(data + 0x10u);
    const uint16_t e_machine = read_le16(data + 0x12u);
    if (e_machine != kEmMips || (e_type != kEtExec && e_type != kEtPspPrx)) {
        out.status = ElfLoadStatus::UnsupportedArchitecture;
        return out;
    }

    const uint32_t e_entry = read_le32(data + 0x18u);
    const uint32_t e_phoff = read_le32(data + 0x1Cu);
    const uint32_t e_shoff = read_le32(data + 0x20u);
    const uint16_t e_phentsize = read_le16(data + 0x2Au);
    const uint16_t e_phnum = read_le16(data + 0x2Cu);
    const uint16_t e_shentsize = read_le16(data + 0x2Eu);
    const uint16_t e_shnum = read_le16(data + 0x30u);

    if (e_phnum == 0u || e_phnum > 16u || e_phentsize < 32u ||
        static_cast<size_t>(e_phoff) + static_cast<size_t>(e_phnum) * e_phentsize > size) {
        out.status = ElfLoadStatus::InvalidHeader;
        return out;
    }

    std::array<Phdr, 16u> phdrs{};
    for (uint16_t i = 0u; i < e_phnum; ++i) {
        phdrs[i] = read_phdr(data + e_phoff + static_cast<size_t>(i) * e_phentsize);
    }

    out.is_prx = (e_type == kEtPspPrx);
    const uint32_t base_shift = out.is_prx ? prx_load_base : 0u;
    out.load_base = out.is_prx ? prx_load_base : 0xFFFFFFFFu;
    out.image_end = 0u;

    for (uint16_t i = 0u; i < e_phnum; ++i) {
        const Phdr& ph = phdrs[i];
        if (ph.type != kPtLoad) {
            continue;
        }
        if (static_cast<size_t>(ph.offset) + ph.filesz > size || ph.filesz > ph.memsz) {
            out.status = ElfLoadStatus::OutOfBoundsSegment;
            return out;
        }
        const uint32_t dst_addr = base_shift + ph.vaddr;
        if (ph.memsz > 0u && !mem.is_valid_range(dst_addr, ph.memsz)) {
            out.status = ElfLoadStatus::OutOfBoundsSegment;
            return out;
        }
        if (!out.is_prx && dst_addr < out.load_base) {
            out.load_base = dst_addr;
        }
        if (dst_addr + ph.memsz > out.image_end) {
            out.image_end = dst_addr + ph.memsz;
        }
        for (uint32_t k = 0u; k < ph.filesz; ++k) {
            mem.write8(dst_addr + k, data[ph.offset + k]);
        }
        for (uint32_t k = ph.filesz; k < ph.memsz; ++k) {
            mem.write8(dst_addr + k, 0u);
        }
        ++out.segment_count;
    }

    if (out.segment_count == 0u) {
        out.status = ElfLoadStatus::InvalidHeader;
        return out;
    }

    out.entry_pc = base_shift + e_entry;

    if (out.is_prx) {
        for (uint16_t i = 0u; i < e_phnum; ++i) {
            const Phdr& ph = phdrs[i];
            if (ph.type == kPtPrxRelocA) {
                if (static_cast<size_t>(ph.offset) + ph.filesz > size) {
                    out.status = ElfLoadStatus::RelocationError;
                    return out;
                }
                if (!apply_prx_reloc_table(data + ph.offset, ph.filesz, phdrs, e_phnum, base_shift, mem, out.reloc_count)) {
                    out.status = ElfLoadStatus::RelocationError;
                    return out;
                }
            }
        }
        const bool had_phdr_relocs = (out.reloc_count > 0u);
        if (!had_phdr_relocs && e_shoff > 0u && e_shentsize >= 40u &&
            static_cast<size_t>(e_shoff) + static_cast<size_t>(e_shnum) * e_shentsize <= size) {
            for (uint16_t s = 0u; s < e_shnum; ++s) {
                const uint8_t* sh = data + e_shoff + static_cast<size_t>(s) * e_shentsize;
                const uint32_t sh_type = read_le32(sh + 4u);
                const uint32_t sh_offset = read_le32(sh + 16u);
                const uint32_t sh_size = read_le32(sh + 20u);
                if (sh_type == kShPrxReloc &&
                    static_cast<size_t>(sh_offset) + sh_size <= size) {
                    if (!apply_prx_reloc_table(data + sh_offset, sh_size, phdrs, e_phnum, base_shift, mem, out.reloc_count)) {
                        out.status = ElfLoadStatus::RelocationError;
                        return out;
                    }
                }
            }
        }
    }

    // Extract SceModuleInfo from phdr[0].p_paddr (file offset in PRX, or guest VA / file offset in ET_EXEC).
    // For PRX, prefer reading from relocated guest memory so R_MIPS_32 relocations (e.g. gp_value pointing into
    // segment 1 .sdata) are already applied.
    const uint32_t paddr = phdrs[0].paddr & 0x7FFFFFFFu;
    if (paddr != 0u) {
        if (out.is_prx) {
            bool parsed_from_mem = false;
            if (paddr >= phdrs[0].offset && paddr + 52u <= phdrs[0].offset + phdrs[0].filesz) {
                const uint32_t mod_va = base_shift + phdrs[0].vaddr + (paddr - phdrs[0].offset);
                if (mem.is_valid_range(mod_va, 52u)) {
                    uint8_t mod_buf[52]{};
                    for (uint32_t i = 0u; i < 52u; ++i) {
                        mod_buf[i] = mem.read8(mod_va + i);
                    }
                    parse_module_info(mod_buf, base_shift, mem, out);
                    parsed_from_mem = true;
                }
            }
            if (!parsed_from_mem && static_cast<size_t>(paddr) + 52u <= size) {
                parse_module_info(data + paddr, base_shift, mem, out);
            }
        } else if (mem.is_valid_range(paddr, 52u)) {
            uint8_t mod_buf[52]{};
            for (uint32_t i = 0u; i < 52u; ++i) {
                mod_buf[i] = mem.read8(paddr + i);
            }
            parse_module_info(mod_buf, 0u, mem, out);
        } else if (static_cast<size_t>(paddr) + 52u <= size) {
            parse_module_info(data + paddr, 0u, mem, out);
        }
    }

    // Fallback: if SceModuleInfo did not populate gp_value, read ri_gp_value (+0x14) from PT_MIPS_REGINFO.
    if (out.gp_value == 0u) {
        for (uint16_t i = 0u; i < e_phnum; ++i) {
            const Phdr& ph = phdrs[i];
            if (ph.type == kPtMipsReginfo && ph.filesz >= 0x18u &&
                static_cast<size_t>(ph.offset) + 0x18u <= size) {
                const uint32_t reginfo_gp = read_le32(data + ph.offset + 0x14u);
                if (reginfo_gp != 0u) {
                    out.gp_value = reginfo_gp + base_shift;
                }
                break;
            }
        }
    }

    out.status = ElfLoadStatus::Ok;
    return out;
}

uint32_t patch_import_stubs_with_syscalls(const LoadedElfInfo& info,
                                          PspMemory& mem,
                                          uint32_t syscall_base) noexcept {
    constexpr uint32_t kJrRa = 0x03E00008u;
    uint32_t patched = 0u;

    for (uint32_t i = 0u; i < info.library_count; ++i) {
        const ImportLibraryInfo& lib = info.libraries[i];
        if (lib.func_table_addr == 0u) {
            continue;
        }
        for (uint16_t f = 0u; f < lib.func_count; ++f) {
            const uint32_t stub_va = lib.func_table_addr + static_cast<uint32_t>(f) * 8u;
            if (!mem.is_valid_range(stub_va, 8u)) {
                continue;
            }
            const uint32_t code = (syscall_base + patched) & 0xFFFFFu;
            const uint32_t syscall_instr = (code << 6) | 0x0Cu;
            mem.write32(stub_va, kJrRa);
            mem.write32(stub_va + 4u, syscall_instr);
            ++patched;
        }
    }
    return patched;
}

}  // namespace p5psp::core