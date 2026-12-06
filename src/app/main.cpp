#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/cpu/allegrex.hpp"
#include "core/gpu/psp_ge.hpp"
#include "core/hle/psp_hle.hpp"
#include "core/loader/disc_cache.hpp"
#include "core/loader/elf_loader.hpp"
#include "core/loader/iso_loader.hpp"
#include "core/loader/pbp_loader.hpp"
#include "core/memory/psp_memory.hpp"
#include "platform/pal.hpp"

namespace {

// Self-check MIPS32 program: compute 19 + 23 = 42 in $v0 ($2) and halt via BREAK.
constexpr uint32_t kSmokeProgram[] = {
    0x24020013u,  // addiu $v0, $zero, 19
    0x24030017u,  // addiu $v1, $zero, 23
    0x00431021u,  // addu  $v0, $v0, $v1
    0x0000000Du,  // break
};

void cli_hle_log(const char* line, void*) noexcept {
    p5psp::platform::log_info(line);
}

bool ends_with_ci(const char* str, const char* suffix) noexcept {
    const size_t sl = std::strlen(str);
    const size_t tl = std::strlen(suffix);
    if (sl < tl) return false;
    for (size_t i = 0u; i < tl; ++i) {
        char a = str[sl - tl + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
        if (a != b) return false;
    }
    return true;
}

int run_file_headless(const char* path, int frames, const char* dump_ppm) {
    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    p5psp::core::AllegrexCpu cpu(mem);
    p5psp::hle::PspHleKernel hle;
    hle.set_log_callback(&cli_hle_log, nullptr);

    p5psp::platform::FileStream iso_fs{};
    p5psp::core::DiscCache disc_cache;
    struct CliDiscGuard {
        p5psp::core::DiscCache* cache = nullptr;
        ~CliDiscGuard() noexcept {
            if (cache) cache->close();
        }
    } disc_guard{&disc_cache};
    p5psp::core::IsoImage iso;
    std::vector<uint8_t> buf;
    const uint8_t* elf_ptr = nullptr;
    size_t elf_size = 0u;
    const char* guest_arg = "ms0:/PSP/GAME/EBOOT/EBOOT.PBP";

    if (ends_with_ci(path, ".iso") || ends_with_ci(path, ".cso")) {
        iso_fs = p5psp::platform::open_file_stream(path);
        if (iso_fs.handle < 0) {
            std::fprintf(stderr, "Failed to open disc image: %s\n", path);
            return 1;
        }
        const p5psp::core::DiscStream raw_ds{&p5psp::platform::read_file_stream_at, &iso_fs, iso_fs.size};
        (void)disc_cache.open(raw_ds);
        if (!iso.open(disc_cache.stream())) {
            disc_cache.close();
            p5psp::platform::close_file_stream(iso_fs);
            std::fprintf(stderr, "Invalid ISO/CSO: %s\n", path);
            return 1;
        }
        const auto sfo_loc = iso.find_file("PSP_GAME/PARAM.SFO");
        if (sfo_loc.found && sfo_loc.size >= 20u && sfo_loc.size <= 65536u) {
            std::vector<uint8_t> sfo_buf(sfo_loc.size);
            if (iso.read_file(sfo_loc, sfo_buf.data(), sfo_buf.size()) == sfo_loc.size) {
                p5psp::core::SfoMetadata sfo{};
                if (p5psp::core::parse_param_sfo(sfo_buf.data(), sfo_buf.size(), sfo) && sfo.valid) {
                    std::printf("ISO Title: %s (%s)\n", sfo.title, sfo.disc_id);
                }
            }
        }

        auto loc = iso.find_file("PSP_GAME/SYSDIR/BOOT.BIN");
        bool use_boot = false;
        if (loc.found && loc.size >= 52u) {
            uint8_t probe[4]{};
            if (iso.read_file(loc, probe, sizeof(probe)) == sizeof(probe) &&
                p5psp::core::is_runnable_psp_binary(probe, sizeof(probe))) {
                use_boot = true;
            }
        }
        if (!use_boot) {
            loc = iso.find_file("PSP_GAME/SYSDIR/EBOOT.BIN");
        }
        if (!loc.found || loc.size == 0u) {
            p5psp::platform::close_file_stream(iso_fs);
            std::fprintf(stderr, "No runnable BOOT.BIN or EBOOT.BIN in ISO: %s\n", path);
            return 1;
        }
        buf.resize(loc.size);
        if (iso.read_file(loc, buf.data(), buf.size()) != loc.size) {
            p5psp::platform::close_file_stream(iso_fs);
            std::fprintf(stderr, "Failed to read boot binary from ISO\n");
            return 1;
        }
        elf_ptr = buf.data();
        elf_size = buf.size();
        hle.set_disc_image(&iso);
        guest_arg = use_boot ? "disc0:/PSP_GAME/SYSDIR/BOOT.BIN" : "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";
    } else {
        size_t total = 0u;
        buf.resize(16u * 1024u * 1024u);
        const size_t got = p5psp::platform::read_file_bytes(path, buf.data(), buf.size(), &total);
        if (got == 0u) {
            std::fprintf(stderr, "Failed to read file: %s\n", path);
            return 1;
        }
        buf.resize(got);
        p5psp::core::PbpInfo pbp{};
        if (p5psp::core::parse_pbp(buf.data(), buf.size(), pbp) &&
            pbp.data_psp.offset + pbp.data_psp.size <= buf.size()) {
            elf_ptr = buf.data() + pbp.data_psp.offset;
            elf_size = pbp.data_psp.size;
            if (pbp.sfo.valid) {
                std::printf("PBP Title: %s (%s)\n", pbp.sfo.title, pbp.sfo.disc_id);
            }
        } else {
            elf_ptr = buf.data();
            elf_size = buf.size();
        }
    }

    const auto loaded = p5psp::core::load_psp_elf(elf_ptr, elf_size, mem, 0x08804000u);
    if (loaded.status != p5psp::core::ElfLoadStatus::Ok) {
        std::fprintf(stderr,
                     "ELF load failed (status=%d tag=0x%08x)\n",
                     static_cast<int>(loaded.status),
                     loaded.prx_tag);
        if (iso_fs.handle >= 0) p5psp::platform::close_file_stream(iso_fs);
        return 1;
    }

    std::printf("Loaded %s: prx=%d enc=%d tag=0x%08x entry=0x%08x gp=0x%08x base=0x%08x..0x%08x relocs=%u libs=%u funcs=%u\n",
                loaded.mod_name,
                loaded.is_prx ? 1 : 0,
                loaded.was_encrypted_prx ? 1 : 0,
                loaded.prx_tag,
                loaded.entry_pc,
                loaded.gp_value,
                loaded.load_base,
                loaded.image_end,
                loaded.reloc_count,
                loaded.library_count,
                loaded.total_imported_funcs);

    if (dump_ppm && std::strcmp(dump_ppm, "--dump-imports") == 0) {
        for (uint32_t li = 0u; li < loaded.library_count; ++li) {
            const auto& lib = loaded.libraries[li];
            std::printf("  LIB[%02u] %-24s funcs=%u nid=0x%08X fn=0x%08X:",
                        li,
                        lib.name,
                        lib.func_count,
                        lib.nid_table_addr,
                        lib.func_table_addr);
            for (uint16_t f = 0u; f < lib.func_count; ++f) {
                const uint32_t nid = mem.read32(lib.nid_table_addr + f * 4u);
                std::printf(" 0x%08X", nid);
            }
            std::printf("\n");
        }
        dump_ppm = nullptr;
    }

    if (!hle.start_program(mem, cpu, loaded, guest_arg)) {
        std::fprintf(stderr, "HLE start_program failed\n");
        if (iso_fs.handle >= 0) p5psp::platform::close_file_stream(iso_fs);
        return 1;
    }

    int ran = 0;
    for (; ran < frames; ++ran) {
        if (!hle.run_frame(mem, cpu)) {
            ++ran;
            break;
        }
    }

    std::printf("Ran %s (%s): frames=%d total_cycles=%llu last_cycles=%u pc=0x%08x fb=0x%08x unresolved=%u faults=%llu halted=%d\n",
                path,
                loaded.mod_name,
                ran,
                static_cast<unsigned long long>(hle.total_cycles()),
                hle.last_frame_cycles(),
                cpu.state().pc,
                hle.display().framebuf_addr,
                hle.unresolved_nid_count(),
                static_cast<unsigned long long>(mem.bus_fault_count()),
                hle.cpu_halted() ? 1 : 0);

    if (dump_ppm && std::strcmp(dump_ppm, "--diag") == 0) {
        const auto& st = cpu.state();
        std::printf("  DIAG pc=0x%08X ra=0x%08X sp=0x%08X gp=0x%08X v0=0x%08X v1=0x%08X a0=0x%08X a1=0x%08X a2=0x%08X a3=0x%08X last_fault=0x%08X\n",
                    st.pc, st.reg(31u), st.reg(29u), st.reg(28u),
                    st.reg(2u), st.reg(3u), st.reg(4u), st.reg(5u), st.reg(6u), st.reg(7u), mem.last_fault_addr());
        const uint32_t base = (st.pc >= 64u) ? (st.pc - 64u) : 0u;
        for (uint32_t off = 0u; off < 96u; off += 4u) {
            const uint32_t va = base + off;
            const uint32_t w = mem.is_valid_range(va, 4u) ? mem.read32(va) : 0xDEADBEEFu;
            std::printf("  %s 0x%08X: 0x%08X\n", (va == st.pc) ? "=>" : "  ", va, w);
        }
        if (st.reg(31u) >= 48u && mem.is_valid_range(st.reg(31u) - 48u, 64u)) {
            std::printf("  --- CALLER around ra=0x%08X ---\n", st.reg(31u));
            for (uint32_t off = 0u; off < 64u; off += 4u) {
                const uint32_t va = st.reg(31u) - 48u + off;
                std::printf("     0x%08X: 0x%08X\n", va, mem.read32(va));
            }
        }
        hle.dump_diagnostics();
        dump_ppm = nullptr;
    }

    if (dump_ppm && dump_ppm[0] != '\0') {
        std::vector<uint32_t> rgba(480u * 272u, 0u);
        p5psp::gpu::PspGe::render_to_rgba480x272(
            mem, hle.display().framebuf_addr, hle.display().buffer_width, hle.display().pixel_format, rgba.data());
        std::FILE* fh = std::fopen(dump_ppm, "wb");
        if (fh) {
            std::fprintf(fh, "P6\n480 272\n255\n");
            for (const uint32_t px : rgba) {
                const uint8_t rgb[3] = {
                    static_cast<uint8_t>(px & 0xFFu),
                    static_cast<uint8_t>((px >> 8) & 0xFFu),
                    static_cast<uint8_t>((px >> 16) & 0xFFu),
                };
                (void)std::fwrite(rgb, 1u, 3u, fh);
            }
            (void)std::fclose(fh);
            std::printf("Wrote screenshot: %s\n", dump_ppm);
        }
    }

    if (iso_fs.handle >= 0) {
        p5psp::platform::close_file_stream(iso_fs);
    }
    return (!hle.cpu_halted() && mem.bus_fault_count() == 0u) ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    const auto caps = p5psp::platform::query_capabilities();
    p5psp::platform::log_info(caps.name);

    if (argc >= 2) {
        const int frames = (argc >= 3) ? std::atoi(argv[2]) : 5;
        const char* dump_ppm = (argc >= 4) ? argv[3] : nullptr;
        return run_file_headless(argv[1], frames > 0 ? frames : 5, dump_ppm);
    }

    p5psp::core::PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    p5psp::core::AllegrexCpu cpu(mem);

    constexpr uint32_t kEntry = 0x08800000u;
    for (uint32_t i = 0; i < 4u; ++i) {
        mem.write32(kEntry + i * 4u, kSmokeProgram[i]);
    }

    cpu.reset(kEntry);
    cpu.run(64);

    std::printf("Allegrex smoke test: v0=%u cycles=%llu\n",
                cpu.state().reg(2),
                static_cast<unsigned long long>(cpu.state().cycles));

    return cpu.state().reg(2) == 42u ? 0 : 1;
}
