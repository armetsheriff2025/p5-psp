#include "test_harness.hpp"
#include "core/cpu/allegrex.hpp"
#include "core/crypto/kirk_engine.hpp"
#include "core/loader/deflate.hpp"
#include "core/loader/disc_cache.hpp"
#include "core/loader/elf_loader.hpp"
#include "core/loader/iso_loader.hpp"
#include "core/loader/pbp_loader.hpp"
#include "core/loader/png_decoder.hpp"
#include "core/loader/prx_decryptor.hpp"
#include "core/memory/psp_memory.hpp"
#include "platform/pal.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

using p5psp::core::AllegrexCpu;
using p5psp::core::AllegrexState;
using p5psp::core::ElfLoadStatus;
using p5psp::core::IsoImage;
using p5psp::core::LoadedElfInfo;
using p5psp::core::PbpInfo;
using p5psp::core::PspMemory;

namespace {

void push_le16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void push_le32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void push_le64(std::vector<uint8_t>& buf, uint64_t v) {
    push_le32(buf, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    push_le32(buf, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

void write_le32_at(std::vector<uint8_t>& buf, size_t off, uint32_t v) {
    buf[off + 0u] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1u] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2u] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3u] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

std::vector<uint8_t> build_synthetic_param_sfo(const char* title, const char* disc_id) {
    // 2 entries sorted alphabetically: DISC_ID, TITLE
    std::vector<uint8_t> sfo;
    const std::string k0 = "DISC_ID";
    const std::string k1 = "TITLE";
    const size_t key_table_off = 20u + 2u * 16u;  // 52
    std::vector<uint8_t> keys;
    keys.insert(keys.end(), k0.begin(), k0.end());
    keys.push_back(0u);
    const size_t k1_off = keys.size();
    keys.insert(keys.end(), k1.begin(), k1.end());
    keys.push_back(0u);
    while ((key_table_off + keys.size()) % 4u != 0u) {
        keys.push_back(0u);
    }
    const size_t data_table_off = key_table_off + keys.size();

    std::vector<uint8_t> vals;
    const uint32_t v0_len = static_cast<uint32_t>(std::strlen(disc_id) + 1u);
    vals.insert(vals.end(), disc_id, disc_id + v0_len);
    const uint32_t v1_off = static_cast<uint32_t>(vals.size());
    const uint32_t v1_len = static_cast<uint32_t>(std::strlen(title) + 1u);
    vals.insert(vals.end(), title, title + v1_len);

    push_le32(sfo, 0x46535000u);
    push_le32(sfo, 0x00000101u);
    push_le32(sfo, static_cast<uint32_t>(key_table_off));
    push_le32(sfo, static_cast<uint32_t>(data_table_off));
    push_le32(sfo, 2u);

    // Entry 0: DISC_ID
    push_le16(sfo, 0u);
    push_le16(sfo, 0x0204u);
    push_le32(sfo, v0_len);
    push_le32(sfo, v0_len);
    push_le32(sfo, 0u);

    // Entry 1: TITLE
    push_le16(sfo, static_cast<uint16_t>(k1_off));
    push_le16(sfo, 0x0204u);
    push_le32(sfo, v1_len);
    push_le32(sfo, v1_len);
    push_le32(sfo, v1_off);

    sfo.insert(sfo.end(), keys.begin(), keys.end());
    sfo.insert(sfo.end(), vals.begin(), vals.end());
    return sfo;
}

std::vector<uint8_t> build_synthetic_prx() {
    // Build a valid relocatable MIPS PRX (e_type = 0xFFA0) whose entry code:
    //   0x00: jal  0x30          (call imported stub via R_MIPS_26 reloc)
    //   0x04: nop
    //   0x08: addiu $v0, $v0, 22 (adds 22 to syscall return value 20 => 42)
    //   0x0C: break
    //   0x10..0x2F: helper data / padding
    //   0x30: jr $ra; nop        (import stub slot patched to syscall by loader!)
    //   0x38: "IoFileMgrForUser\0"
    //   0x4C: NID table [0x109F50BC]
    //   0x50: SceModuleInfo (52 bytes) with modname "TestHomebrew" and stub_top/end pointing to 0x84..0x98
    //   0x84: PspLibStub (20 bytes)
    std::vector<uint8_t> seg(0x98u, 0u);
    write_le32_at(seg, 0x00u, 0x0C00000Cu);  // jal 0x00000030 (relocated with R_MIPS_26!)
    write_le32_at(seg, 0x04u, 0x00000000u);  // nop
    write_le32_at(seg, 0x08u, 0x24420016u);  // addiu $v0, $v0, 22
    write_le32_at(seg, 0x0Cu, 0x0000000Du);  // break

    write_le32_at(seg, 0x30u, 0x03E00008u);  // jr $ra
    write_le32_at(seg, 0x34u, 0x00000000u);  // nop

    const char libname[] = "IoFileMgrForUser";
    std::memcpy(seg.data() + 0x38u, libname, sizeof(libname));
    write_le32_at(seg, 0x4Cu, 0x109F50BCu);  // sceIoOpen NID

    // SceModuleInfo at 0x50
    const char modname[] = "TestHomebrew";
    std::memcpy(seg.data() + 0x54u, modname, sizeof(modname));
    write_le32_at(seg, 0x50u + 0x2Cu, 0x84u);  // stub_top
    write_le32_at(seg, 0x50u + 0x30u, 0x98u);  // stub_end

    // PspLibStub at 0x84 (needs R_MIPS_32 relocs for libname, nid_table, func_table)
    write_le32_at(seg, 0x84u + 0x00u, 0x38u);  // name ptr
    write_le32_at(seg, 0x84u + 0x08u, (1u << 16) | 5u);  // num_funcs=1, size_words=5
    write_le32_at(seg, 0x84u + 0x0Cu, 0x4Cu);  // nid table
    write_le32_at(seg, 0x84u + 0x10u, 0x30u);  // func table

    const uint32_t seg_file_off = 52u + 2u * 32u;  // Elf32_Ehdr + 2 Phdrs = 116
    const uint32_t reloc_file_off = seg_file_off + static_cast<uint32_t>(seg.size());

    // 4 Type-A PRX relocations: jal @ 0x00 (R_MIPS_26), stub name/nid/func pointers @ 0x84/0x90/0x94 (R_MIPS_32)
    std::vector<uint8_t> relocs;
    auto add_reloc = [&](uint32_t r_off, uint8_t r_type) {
        push_le32(relocs, r_off);
        push_le32(relocs, static_cast<uint32_t>(r_type));  // ofs_seg=0, addr_seg=0
    };
    add_reloc(0x00u, 4u);    // R_MIPS_26
    add_reloc(0x84u, 2u);    // R_MIPS_32 lib name
    add_reloc(0x90u, 2u);    // R_MIPS_32 nid table
    add_reloc(0x94u, 2u);    // R_MIPS_32 func table

    std::vector<uint8_t> elf;
    // ELF32 header (52 bytes)
    push_le32(elf, 0x464C457Fu);  // "\x7FELF"
    elf.push_back(1u);            // ELFCLASS32
    elf.push_back(1u);            // ELFDATA2LSB
    elf.push_back(1u);            // EV_CURRENT
    for (int i = 0; i < 9; ++i) elf.push_back(0u);
    push_le16(elf, 0xFFA0u);      // e_type = ET_PSP_PRX
    push_le16(elf, 8u);           // e_machine = EM_MIPS
    push_le32(elf, 1u);           // e_version
    push_le32(elf, 0u);           // e_entry = offset 0 in PRX segment
    push_le32(elf, 52u);          // e_phoff
    push_le32(elf, 0u);           // e_shoff
    push_le32(elf, 0x10A23001u);  // e_flags (Allegrex)
    push_le16(elf, 52u);          // e_ehsize
    push_le16(elf, 32u);          // e_phentsize
    push_le16(elf, 2u);           // e_phnum
    push_le16(elf, 40u);
    push_le16(elf, 0u);
    push_le16(elf, 0u);

    // Phdr 0: PT_LOAD with p_paddr pointing to file offset of SceModuleInfo
    push_le32(elf, 1u);
    push_le32(elf, seg_file_off);
    push_le32(elf, 0u);
    push_le32(elf, seg_file_off + 0x50u);  // p_paddr = file offset of SceModuleInfo
    push_le32(elf, static_cast<uint32_t>(seg.size()));
    push_le32(elf, static_cast<uint32_t>(seg.size()));
    push_le32(elf, 5u);
    push_le32(elf, 16u);

    // Phdr 1: PT_PRX_RELOC_A (0x700000A0)
    push_le32(elf, 0x700000A0u);
    push_le32(elf, reloc_file_off);
    push_le32(elf, 0u);
    push_le32(elf, 0u);
    push_le32(elf, static_cast<uint32_t>(relocs.size()));
    push_le32(elf, 0u);
    push_le32(elf, 0u);
    push_le32(elf, 4u);

    elf.insert(elf.end(), seg.begin(), seg.end());
    elf.insert(elf.end(), relocs.begin(), relocs.end());
    return elf;
}

void write_iso_dir_record(std::vector<uint8_t>& buf,
                          size_t& pos,
                          const char* name,
                          uint32_t lba,
                          uint32_t data_len,
                          bool is_dir) {
    const uint8_t name_len = static_cast<uint8_t>(std::strlen(name));
    uint8_t rec_len = static_cast<uint8_t>(33u + name_len);
    if (rec_len & 1u) {
        ++rec_len;
    }
    buf[pos] = rec_len;
    buf[pos + 2u] = static_cast<uint8_t>(lba & 0xFFu);
    buf[pos + 3u] = static_cast<uint8_t>((lba >> 8) & 0xFFu);
    buf[pos + 10u] = static_cast<uint8_t>(data_len & 0xFFu);
    buf[pos + 11u] = static_cast<uint8_t>((data_len >> 8) & 0xFFu);
    buf[pos + 25u] = is_dir ? 0x02u : 0x00u;
    buf[pos + 32u] = name_len;
    std::memcpy(&buf[pos + 33u], name, name_len);
    pos += rec_len;
}

std::vector<uint8_t> build_synthetic_iso(const std::vector<uint8_t>& boot_bin) {
    // 24 sectors: PVD at 16, root dir at 18, PSP_GAME at 19, SYSDIR at 20, BOOT.BIN at 21
    constexpr uint32_t kTotalSectors = 24u;
    std::vector<uint8_t> iso(kTotalSectors * 2048u, 0u);

    const size_t pvd = 16u * 2048u;
    iso[pvd + 0u] = 0x01u;
    std::memcpy(&iso[pvd + 1u], "CD001", 5u);
    std::memcpy(&iso[pvd + 40u], "P5PSP_TEST_UMD                  ", 32u);
    iso[pvd + 80u] = static_cast<uint8_t>(kTotalSectors);
    // Root Dir record at PVD + 156: LBA 18, size 2048, is_dir
    iso[pvd + 156u + 0u] = 34u;
    iso[pvd + 156u + 2u] = 18u;
    iso[pvd + 156u + 11u] = 0x08u;  // 2048 bytes (0x0800)
    iso[pvd + 156u + 25u] = 0x02u;

    size_t pos18 = 18u * 2048u;
    write_iso_dir_record(iso, pos18, "PSP_GAME", 19u, 2048u, true);

    size_t pos19 = 19u * 2048u;
    write_iso_dir_record(iso, pos19, "SYSDIR", 20u, 2048u, true);

    size_t pos20 = 20u * 2048u;
    write_iso_dir_record(iso, pos20, "BOOT.BIN;1", 21u, static_cast<uint32_t>(boot_bin.size()), false);

    std::memcpy(&iso[21u * 2048u], boot_bin.data(), boot_bin.size());
    return iso;
}

void loader_syscall_cb(AllegrexState& st, PspMemory&, uint32_t code, void*) {
    if (code == 0x00010000u) {
        st.set_reg(2u, 20u);  // Return 20 from sceIoOpen stub!
    }
}

}  // namespace

P5_TEST(pbp_sfo_and_prx_execution) {
    const auto sfo = build_synthetic_param_sfo("CleanRoom PBP", "NPUH99999");
    const auto prx = build_synthetic_prx();

    std::vector<uint8_t> pbp;
    push_le32(pbp, 0x50425000u);  // "\0PBP"
    push_le32(pbp, 0x00010000u);
    const uint32_t off_sfo = 40u;
    const uint32_t off_psp = off_sfo + static_cast<uint32_t>(sfo.size());
    const uint32_t off_end = off_psp + static_cast<uint32_t>(prx.size());
    push_le32(pbp, off_sfo);
    push_le32(pbp, off_psp);  // icon0 empty
    push_le32(pbp, off_psp);
    push_le32(pbp, off_psp);
    push_le32(pbp, off_psp);
    push_le32(pbp, off_psp);
    push_le32(pbp, off_psp);  // data.psp starts here
    push_le32(pbp, off_end);  // data.psar empty
    pbp.insert(pbp.end(), sfo.begin(), sfo.end());
    pbp.insert(pbp.end(), prx.begin(), prx.end());

    PbpInfo info{};
    P5_EXPECT_TRUE(p5psp::core::parse_pbp(pbp.data(), pbp.size(), info));
    P5_EXPECT_TRUE(info.sfo.valid);
    P5_EXPECT_TRUE(std::strcmp(info.sfo.title, "CleanRoom PBP") == 0);
    P5_EXPECT_TRUE(std::strcmp(info.sfo.disc_id, "NPUH99999") == 0);

    PspMemory mem;
    const LoadedElfInfo elf = p5psp::core::load_psp_elf(
        pbp.data() + info.data_psp.offset,
        info.data_psp.size,
        mem,
        0x08804000u);

    P5_EXPECT_TRUE(elf.status == ElfLoadStatus::Ok);
    P5_EXPECT_TRUE(elf.is_prx);
    P5_EXPECT_EQ(elf.entry_pc, 0x08804000u);
    P5_EXPECT_EQ(elf.reloc_count, 4u);
    P5_EXPECT_EQ(elf.library_count, 1u);
    P5_EXPECT_TRUE(std::strcmp(elf.mod_name, "TestHomebrew") == 0);
    P5_EXPECT_TRUE(std::strcmp(elf.libraries[0].name, "IoFileMgrForUser") == 0);

    P5_EXPECT_EQ(p5psp::core::patch_import_stubs_with_syscalls(elf, mem, 0x00010000u), 1u);

    AllegrexCpu cpu(mem);
    cpu.set_syscall_handler(&loader_syscall_cb, nullptr);
    cpu.reset(elf.entry_pc);
    cpu.run(32);

    P5_EXPECT_EQ(cpu.state().reg(2u), 42u);
}

P5_TEST(iso_cso_and_deflate_reader) {
    const auto boot_bin = build_synthetic_prx();
    const auto iso = build_synthetic_iso(boot_bin);

    // 1. Test raw ISO9660 reader
    IsoImage raw_iso;
    P5_EXPECT_TRUE(raw_iso.open(p5psp::core::make_memory_disc_stream(iso.data(), iso.size())));
    P5_EXPECT_TRUE(!raw_iso.is_cso());
    P5_EXPECT_TRUE(std::strcmp(raw_iso.volume_id(), "P5PSP_TEST_UMD") == 0);

    const auto loc = raw_iso.find_file("PSP_GAME/SYSDIR/BOOT.BIN");
    P5_EXPECT_TRUE(loc.found);
    P5_EXPECT_EQ(loc.size, static_cast<uint32_t>(boot_bin.size()));
    std::vector<uint8_t> extracted(loc.size);
    P5_EXPECT_EQ(raw_iso.read_file(loc, extracted.data(), extracted.size()), boot_bin.size());
    P5_EXPECT_TRUE(std::memcmp(extracted.data(), boot_bin.data(), boot_bin.size()) == 0);

    // 2. Test RFC 1951 stored + fixed Huffman inflate directly, then wrap sectors in .CSO
    // Stored DEFLATE block for 2048-byte sector 21 wrapped inside .CSO alongside uncompressed sectors!
    const uint32_t total_sectors = 24u;
    std::vector<uint8_t> cso;
    push_le32(cso, 0x4F534943u);  // "CISO"
    push_le32(cso, 24u);
    push_le64(cso, static_cast<uint64_t>(total_sectors) * 2048u);
    push_le32(cso, 2048u);
    cso.push_back(1u);
    cso.push_back(0u);
    push_le16(cso, 0u);

    const size_t idx_start = cso.size();
    for (uint32_t i = 0u; i <= total_sectors; ++i) {
        push_le32(cso, 0u);
    }

    for (uint32_t s = 0u; s < total_sectors; ++s) {
        const uint32_t offset = static_cast<uint32_t>(cso.size());
        if (s == 21u) {
            // Write valid DEFLATE stored block (bfinal=1, btype=00, len=2048, nlen=~2048)
            write_le32_at(cso, idx_start + s * 4u, offset);  // compressed flag = bit31 clear!
            cso.push_back(0x01u);
            push_le16(cso, 2048u);
            push_le16(cso, static_cast<uint16_t>(~2048u));
            cso.insert(cso.end(), iso.begin() + s * 2048u, iso.begin() + (s + 1u) * 2048u);
        } else {
            write_le32_at(cso, idx_start + s * 4u, offset | 0x80000000u);  // uncompressed
            cso.insert(cso.end(), iso.begin() + s * 2048u, iso.begin() + (s + 1u) * 2048u);
        }
    }
    write_le32_at(cso, idx_start + total_sectors * 4u, static_cast<uint32_t>(cso.size()));

    IsoImage cso_img;
    P5_EXPECT_TRUE(cso_img.open(p5psp::core::make_memory_disc_stream(cso.data(), cso.size())));
    P5_EXPECT_TRUE(cso_img.is_cso());
    const auto cso_loc = cso_img.find_file("PSP_GAME/SYSDIR/BOOT.BIN");
    P5_EXPECT_TRUE(cso_loc.found);
    std::vector<uint8_t> cso_extracted(cso_loc.size);
    P5_EXPECT_EQ(cso_img.read_file(cso_loc, cso_extracted.data(), cso_extracted.size()), boot_bin.size());
    P5_EXPECT_TRUE(std::memcmp(cso_extracted.data(), boot_bin.data(), boot_bin.size()) == 0);
}

P5_TEST(pal_host_scanner_and_reader) {
    namespace fs = std::filesystem;
    const fs::path tmp_root = fs::temp_directory_path() / "p5psp_scan_test";
    std::error_code ec;
    fs::remove_all(tmp_root, ec);
    fs::create_directories(tmp_root / "HELLO_PBP", ec);

    {
        std::ofstream f1(tmp_root / "HELLO_PBP" / "EBOOT.PBP", std::ios::binary);
        f1.write("\0PBP", 4);
        std::ofstream f2(tmp_root / "demo.iso", std::ios::binary);
        f2.write("CD001", 5);
        std::ofstream f3(tmp_root / "ignore.txt", std::ios::binary);
        f3.write("nope", 4);
    }

    const std::string root_str = tmp_root.string();
    const char* roots[] = {root_str.c_str()};
    p5psp::platform::GameEntry games[8]{};
    const size_t n = p5psp::platform::scan_psp_games(roots, 1u, games, 8u);
    P5_EXPECT_EQ(n, 2u);

    uint8_t buf[16]{};
    size_t total = 0u;
    const size_t got = p5psp::platform::read_file_bytes((tmp_root / "demo.iso").c_str(), buf, sizeof(buf), &total);
    P5_EXPECT_EQ(got, 5u);
    P5_EXPECT_EQ(total, 5u);
    P5_EXPECT_TRUE(std::memcmp(buf, "CD001", 5u) == 0);

    auto fs_stream = p5psp::platform::open_file_stream((tmp_root / "demo.iso").c_str());
    P5_EXPECT_TRUE(fs_stream.handle >= 0);
    P5_EXPECT_EQ(fs_stream.size, 5u);
    uint8_t sbuf[5]{};
    P5_EXPECT_TRUE(p5psp::platform::read_file_stream_at(&fs_stream, 2u, sbuf, 3u));
    P5_EXPECT_TRUE(std::memcmp(sbuf, "001", 3u) == 0);
    p5psp::platform::close_file_stream(fs_stream);

    fs::remove_all(tmp_root, ec);
}

P5_TEST(kirk_crypto_known_answers_and_pgd_roundtrip) {
    using p5psp::core::Aes128;
    using p5psp::core::KirkEngine;
    using p5psp::core::KirkStatus;
    using p5psp::core::Sha1;

    // 1. FIPS 197 Appendix C.1 AES-128 known-answer vector
    {
        const uint8_t key[16] = {
            0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
            0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
        const uint8_t pt[16] = {
            0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
            0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
        const uint8_t expected_ct[16] = {
            0x69, 0xC4, 0xE0, 0xD8, 0x6A, 0x7B, 0x04, 0x30,
            0xD8, 0xCD, 0xB7, 0x80, 0x70, 0xB4, 0xC5, 0x5A};
        Aes128 aes;
        aes.set_key(key);
        uint8_t ct[16]{};
        uint8_t rt[16]{};
        aes.encrypt_block(pt, ct);
        P5_EXPECT_TRUE(std::memcmp(ct, expected_ct, 16u) == 0);
        aes.decrypt_block(ct, rt);
        P5_EXPECT_TRUE(std::memcmp(rt, pt, 16u) == 0);
    }

    // 2. FIPS 180-4 SHA-1 known-answer vector ("abc")
    {
        const uint8_t expected[20] = {
            0xA9, 0x99, 0x3E, 0x36, 0x47, 0x06, 0x81, 0x6A, 0xBA, 0x3E,
            0x25, 0x71, 0x78, 0x50, 0xC2, 0x6C, 0x9C, 0xD0, 0xD8, 0x9D};
        uint8_t digest[20]{};
        KirkEngine::cmd11_sha1(reinterpret_cast<const uint8_t*>("abc"), 3u, digest);
        P5_EXPECT_TRUE(std::memcmp(digest, expected, 20u) == 0);
    }

    // 3. RFC 4493 AES-128-CMAC known-answer vectors (len=0 and len=16)
    {
        const uint8_t key[16] = {
            0x2B, 0x7E, 0x15, 0x16, 0x28, 0xAE, 0xD2, 0xA6,
            0xAB, 0xF7, 0x15, 0x88, 0x09, 0xCF, 0x4F, 0x3C};
        const uint8_t exp0[16] = {
            0xBB, 0x1D, 0x69, 0x29, 0xE9, 0x59, 0x37, 0x28,
            0x7F, 0xA3, 0x7D, 0x12, 0x9B, 0x75, 0x67, 0x46};
        const uint8_t msg16[16] = {
            0x6B, 0xC1, 0xBE, 0xE2, 0x2E, 0x40, 0x9F, 0x96,
            0xE9, 0x3D, 0x7E, 0x11, 0x73, 0x93, 0x17, 0x2A};
        const uint8_t exp16[16] = {
            0x07, 0x0A, 0x16, 0xB4, 0x6B, 0x4D, 0x41, 0x44,
            0xF7, 0x9B, 0xDD, 0x9D, 0xD0, 0x4A, 0x28, 0x7C};
        Aes128 aes;
        aes.set_key(key);
        uint8_t mac[16]{};
        aes.cmac(nullptr, 0u, mac);
        P5_EXPECT_TRUE(std::memcmp(mac, exp0, 16u) == 0);
        aes.cmac(msg16, 16u, mac);
        P5_EXPECT_TRUE(std::memcmp(mac, exp16, 16u) == 0);
    }

    // 4. KIRK CMD 4 -> CMD 7 & CMD 0 -> CMD 10 -> CMD 1 roundtrip + tamper detection
    KirkEngine kirk;
    {
        uint8_t src[48]{};
        for (size_t i = 0u; i < sizeof(src); ++i) src[i] = static_cast<uint8_t>(i * 7u + 3u);
        uint8_t enc[48]{};
        uint8_t dec[48]{};
        P5_EXPECT_TRUE(kirk.cmd4_encrypt_cbc(enc, src, sizeof(src), 0x5Du) == KirkStatus::Ok);
        P5_EXPECT_TRUE(std::memcmp(enc, src, sizeof(src)) != 0);
        P5_EXPECT_TRUE(kirk.cmd7_decrypt_cbc(dec, enc, sizeof(enc), 0x5Du) == KirkStatus::Ok);
        P5_EXPECT_TRUE(std::memcmp(dec, src, sizeof(src)) == 0);

        const uint8_t aes_k[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const uint8_t mac_k[16] = {16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};
        const uint8_t prefix[0x80]{0x7E, 'P', 'S', 'P'};
        std::vector<uint8_t> container(0x90u + 0x80u + 64u, 0u);
        P5_EXPECT_TRUE(kirk.cmd0_encrypt(
                           container.data(), container.size(), src, sizeof(src), 0x80u, aes_k, mac_k, prefix) ==
                       KirkStatus::Ok);
        P5_EXPECT_TRUE(kirk.cmd10_verify_cmac(container.data(), container.size()) == KirkStatus::Ok);
        uint8_t plain_out[64]{};
        P5_EXPECT_TRUE(kirk.cmd1_decrypt(plain_out, sizeof(plain_out), container.data(), container.size()) ==
                       KirkStatus::Ok);
        P5_EXPECT_TRUE(std::memcmp(plain_out, src, sizeof(src)) == 0);

        // Tamper 1 byte in encrypted payload -> CMAC verification must fail!
        container[0x90u + 0x80u + 5u] ^= 0x01u;
        P5_EXPECT_TRUE(kirk.cmd10_verify_cmac(container.data(), container.size()) == KirkStatus::DataHashInvalid);
    }

    // 5. Synthetic PSP PGD (`\0PGD`) header + multi-block random-access decryption roundtrip
    {
        const uint8_t vkey[16] = {
            0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
            0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
        const uint8_t hkey[16] = {
            0xAA, 0x55, 0x11, 0x22, 0x33, 0x44, 0x66, 0x77,
            0x88, 0x99, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
        const uint8_t dkey[16] = {
            0xE7, 0x82, 0xDB, 0x65, 0x8B, 0xB1, 0x1E, 0x09,
            0xCD, 0x58, 0xE7, 0x53, 0xC0, 0x14, 0x83, 0xE1};
        const uint8_t dnas_flag2[16] = {
            0xED, 0xE2, 0x5D, 0x2D, 0xBB, 0xF8, 0x12, 0xE5,
            0x3C, 0x5C, 0x59, 0x32, 0xFA, 0xE3, 0xE2, 0x43};

        uint8_t hdr[0x90]{};
        hdr[0] = 0x00u; hdr[1] = 'P'; hdr[2] = 'G'; hdr[3] = 'D';
        hdr[4] = 1u;  // key_index = 1
        hdr[8] = 1u;  // drm_type = 1
        std::memcpy(hdr + 0x10u, hkey, 16u);

        uint8_t desc[0x30]{};
        std::memcpy(desc, dkey, 16u);
        const uint32_t data_sz = 2048u;
        const uint32_t blk_sz = 1024u;
        const uint32_t data_off = 0x90u;
        std::memcpy(desc + 0x14u, &data_sz, 4u);
        std::memcpy(desc + 0x18u, &blk_sz, 4u);
        std::memcpy(desc + 0x1Cu, &data_off, 4u);
        kirk.amctrl_bbcipher_crypt(hkey, vkey, 0u, desc, hdr + 0x30u, sizeof(desc));
        kirk.amctrl_bbmac_compute(hdr, 0x70u, vkey, hdr + 0x70u);
        kirk.amctrl_bbmac_compute(hdr, 0x80u, dnas_flag2, hdr + 0x80u);

        // Parse WITHOUT passing vkey -> must recover exact vkey via BBMac inversion!
        KirkEngine::PgdHeaderInfo pgd{};
        P5_EXPECT_TRUE(kirk.pgd_parse_header(hdr, nullptr, pgd));
        P5_EXPECT_TRUE(pgd.valid);
        P5_EXPECT_EQ(pgd.data_size, data_sz);
        P5_EXPECT_EQ(pgd.block_size, blk_sz);
        P5_EXPECT_EQ(pgd.data_offset, data_off);
        P5_EXPECT_TRUE(std::memcmp(pgd.vkey, vkey, 16u) == 0);
        P5_EXPECT_TRUE(std::memcmp(pgd.data_key, dkey, 16u) == 0);

        // Encrypt 2048 bytes continuously, then decrypt random 16-byte-aligned slice at offset 0x410!
        std::vector<uint8_t> plain(data_sz);
        for (size_t i = 0u; i < data_sz; ++i) plain[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xFFu);
        std::vector<uint8_t> enc(data_sz);
        kirk.pgd_crypt_aligned(pgd, 0u, plain.data(), enc.data(), data_sz);

        uint8_t dec_slice[64]{};
        kirk.pgd_crypt_aligned(pgd, 0x410u, enc.data() + 0x410u, dec_slice, sizeof(dec_slice));
        P5_EXPECT_TRUE(std::memcmp(dec_slice, plain.data() + 0x410u, sizeof(dec_slice)) == 0);
    }
}

P5_TEST(prx_decryptor_encrypted_psp_sce_and_sce_lbn) {
    using p5psp::core::KirkEngine;
    using p5psp::core::KirkStatus;
    using p5psp::core::PrxDecryptInfo;
    using p5psp::core::PrxDecryptStatus;
    using p5psp::core::Sha1;

    // 1. Encrypt our synthetic PRX into a genuine Type-2 ~PSP container (tag 0xD91613F0, keyslot 0x5D).
    const auto prx = build_synthetic_prx();
    const uint32_t tag = 0xD91613F0u;
    const uint32_t keyslot = 0x5Du;
    const uint8_t tag_seed[16] = {
        0xEB, 0xFF, 0x40, 0xD8, 0xB4, 0x1A, 0xE1, 0x66,
        0x91, 0x3B, 0x8F, 0x64, 0xB6, 0xFC, 0xB7, 0x12};

    KirkEngine kirk;
    uint8_t xor_buf[0x90]{};
    for (size_t off = 0u; off < 0x90u; off += 0x10u) {
        std::memcpy(xor_buf + off, tag_seed, 16u);
        xor_buf[off] = static_cast<uint8_t>(off / 0x10u);
    }
    P5_EXPECT_TRUE(kirk.cmd7_decrypt_cbc(xor_buf, xor_buf, 0x90u, keyslot) == KirkStatus::Ok);

    // Build 0x80-byte ~PSP header prefix
    uint8_t prx_hdr[0x80]{};
    prx_hdr[0] = '~'; prx_hdr[1] = 'P'; prx_hdr[2] = 'S'; prx_hdr[3] = 'P';
    const uint32_t prx_sz = static_cast<uint32_t>(prx.size());
    std::memcpy(prx_hdr + 0x28u, &prx_sz, 4u);  // elf_size
    const uint32_t aligned_sz = (prx_sz + 15u) & ~15u;
    const uint32_t psp_total = 0x150u + aligned_sz;
    std::memcpy(prx_hdr + 0x2Cu, &psp_total, 4u);

    // Build KIRK CMD1 block over prx with data_offset=0x80 (prefix=prx_hdr)
    const uint8_t aes_k[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01};
    const uint8_t mac_k[16] = {0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    std::vector<uint8_t> kirk_blk(0x90u + 0x80u + aligned_sz, 0u);
    P5_EXPECT_TRUE(kirk.cmd0_encrypt(
                       kirk_blk.data(), kirk_blk.size(), prx.data(), prx_sz, 0x80u, aes_k, mac_k, prx_hdr) ==
                   KirkStatus::Ok);

    // Reverse unscramble_kirk_header_modern to obtain buf[0x80..0xBF]
    uint8_t scrambled64[0x40]{};
    for (size_t i = 0u; i < 0x40u; ++i) {
        scrambled64[i] = static_cast<uint8_t>(kirk_blk[i] ^ xor_buf[0x50u + i]);
    }
    P5_EXPECT_TRUE(kirk.cmd4_encrypt_cbc(scrambled64, scrambled64, 0x40u, keyslot) == KirkStatus::Ok);
    for (size_t i = 0u; i < 0x40u; ++i) {
        scrambled64[i] ^= xor_buf[0x10u + i];
    }

    // Assemble rearranged modern header `buf[0x150]` and compute SHA-1
    uint8_t buf[0x150]{};
    std::memcpy(buf + 0x00u, &tag, 4u);
    std::memcpy(buf + 0x80u, scrambled64, 0x40u);
    std::memcpy(buf + 0xC0u, kirk_blk.data() + 0x70u, 0x10u);  // kirkMetadata
    std::memcpy(buf + 0xD0u, prx_hdr, 0x80u);

    Sha1 sha;
    sha.update(buf + 0x00u, 0x04u);
    sha.update(xor_buf, 0x10u);
    sha.update(buf + 0x04u, 0x58u);
    sha.update(buf + 0x5Cu, 0x10u);
    sha.update(buf + 0x80u, 0x40u);
    sha.update(buf + 0xC0u, 0x10u);
    sha.update(buf + 0xD0u, 0x80u);
    sha.finalize(buf + 0x6Cu);

    // Encrypt buf[0x5C..0xBB] (0x60 bytes) via KIRK CMD 4 (inverse of CMD 7 in decrypt_modern)
    P5_EXPECT_TRUE(kirk.cmd4_encrypt_cbc(buf + 0x5Cu, buf + 0x5Cu, 0x60u, keyslot) == KirkStatus::Ok);

    // Scatter into on-disk ~PSP header + encrypted payload
    std::vector<uint8_t> enc_psp(psp_total, 0u);
    std::memcpy(enc_psp.data() + 0x00u, buf + 0xD0u, 0x80u);
    std::memcpy(enc_psp.data() + 0x80u, buf + 0x80u, 0x30u);
    std::memcpy(enc_psp.data() + 0xB0u, buf + 0xC0u, 0x10u);
    std::memcpy(enc_psp.data() + 0xC0u, buf + 0xB0u, 0x10u);
    std::memcpy(enc_psp.data() + 0xD0u, buf + 0x00u, 0x04u);
    std::memcpy(enc_psp.data() + 0x12Cu, buf + 0x6Cu, 0x14u);
    std::memcpy(enc_psp.data() + 0x140u, buf + 0x5Cu, 0x10u);
    std::memcpy(enc_psp.data() + 0x150u, kirk_blk.data() + 0x90u + 0x80u, aligned_sz);

    // Verify detection, zeroed BOOT.BIN rejection, and direct decryption
    std::vector<uint8_t> zero_boot(512u, 0u);
    P5_EXPECT_TRUE(!p5psp::core::is_runnable_psp_binary(zero_boot.data(), zero_boot.size()));
    P5_EXPECT_TRUE(p5psp::core::is_runnable_psp_binary(enc_psp.data(), enc_psp.size()));
    P5_EXPECT_TRUE(p5psp::core::is_encrypted_psp_prx(enc_psp.data(), enc_psp.size()));

    std::vector<uint8_t> dec_out(p5psp::core::prx_required_output_size(enc_psp.data(), enc_psp.size()), 0u);
    size_t dec_sz = 0u;
    PrxDecryptInfo dec_info{};
    P5_EXPECT_TRUE(p5psp::core::decrypt_psp_prx(
                       enc_psp.data(), enc_psp.size(), dec_out.data(), dec_out.size(), &dec_sz, &dec_info) ==
                   PrxDecryptStatus::Ok);
    P5_EXPECT_EQ(dec_sz, prx.size());
    P5_EXPECT_EQ(dec_info.tag, tag);
    P5_EXPECT_TRUE(!dec_info.had_sce_header);
    P5_EXPECT_TRUE(std::memcmp(dec_out.data(), prx.data(), prx.size()) == 0);

    // Wrap inside a 0x40-byte ~SCE header and load + execute end-to-end via load_psp_elf()!
    std::vector<uint8_t> enc_sce(0x40u + enc_psp.size(), 0u);
    enc_sce[0] = '~'; enc_sce[1] = 'S'; enc_sce[2] = 'C'; enc_sce[3] = 'E';
    const uint32_t sce_hdr_sz = 0x40u;
    std::memcpy(enc_sce.data() + 4u, &sce_hdr_sz, 4u);
    std::memcpy(enc_sce.data() + 0x40u, enc_psp.data(), enc_psp.size());

    PspMemory mem;
    const LoadedElfInfo elf = p5psp::core::load_psp_elf(enc_sce.data(), enc_sce.size(), mem, 0x08804000u);
    P5_EXPECT_TRUE(elf.status == ElfLoadStatus::Ok);
    P5_EXPECT_TRUE(elf.was_encrypted_prx);
    P5_EXPECT_EQ(elf.prx_tag, tag);
    P5_EXPECT_EQ(p5psp::core::patch_import_stubs_with_syscalls(elf, mem, 0x00010000u), 1u);

    AllegrexCpu cpu(mem);
    cpu.set_syscall_handler(&loader_syscall_cb, nullptr);
    cpu.reset(elf.entry_pc);
    cpu.run(32);
    P5_EXPECT_EQ(cpu.state().reg(2u), 42u);

    // 2. Verify PSP disc0:/sce_lbn virtual sector range path resolution on synthetic ISO
    const auto iso_bytes = build_synthetic_iso(prx);
    IsoImage iso;
    P5_EXPECT_TRUE(iso.open(p5psp::core::make_memory_disc_stream(iso_bytes.data(), iso_bytes.size())));
    char lbn_path[64]{};
    std::snprintf(lbn_path, sizeof(lbn_path), "sce_lbn0x15_size0x%X", static_cast<unsigned>(prx.size()));
    const auto lbn_loc = iso.find_file(lbn_path);
    P5_EXPECT_TRUE(lbn_loc.found);
    P5_EXPECT_EQ(lbn_loc.extent_lba, 21u);
    P5_EXPECT_EQ(lbn_loc.size, static_cast<uint32_t>(prx.size()));
    std::vector<uint8_t> via_lbn(lbn_loc.size);
    P5_EXPECT_EQ(iso.read_file(lbn_loc, via_lbn.data(), via_lbn.size()), prx.size());
    P5_EXPECT_TRUE(std::memcmp(via_lbn.data(), prx.data(), prx.size()) == 0);
}

P5_TEST(disc_cache_full_ram_lru_eviction_and_iso_parity) {
    using p5psp::core::DiscCache;
    using p5psp::core::DiscCacheMode;
    using p5psp::core::DiscStream;

    // 1. Build a deterministic 512 KiB + 777 B test image (9 chunks, non-aligned tail).
    constexpr size_t kImgSize = 512u * 1024u + 777u;
    std::vector<uint8_t> raw(kImgSize);
    for (size_t i = 0u; i < kImgSize; ++i) {
        raw[i] = static_cast<uint8_t>((i * 73u + (i >> 9) * 19u + 7u) & 0xFFu);
    }

    struct CountingStream {
        const uint8_t* data = nullptr;
        size_t size = 0u;
        uint32_t backing_reads = 0u;
    };
    CountingStream backing{raw.data(), raw.size(), 0u};
    const DiscStream raw_ds{
        .read = [](void* ctx, uint64_t off, uint8_t* dst, size_t len) noexcept -> bool {
            auto* cs = static_cast<CountingStream*>(ctx);
            if (!cs || off > cs->size || len > cs->size - off) {
                return false;
            }
            ++cs->backing_reads;
            std::memcpy(dst, cs->data + off, len);
            return true;
        },
        .user_data = &backing,
        .size = raw.size(),
    };

    // 2. DemandFullRam mode: first read misses, repeated cross-chunk reads hit with zero extra backing reads.
    {
        auto cache = std::make_unique<DiscCache>();
        P5_EXPECT_TRUE(cache->open(raw_ds, 2u * 1024u * 1024u, 256u * 1024u));
        P5_EXPECT_TRUE(cache->mode() == DiscCacheMode::DemandFullRam);
        const DiscStream cds = cache->stream();

        // Cross-chunk read spanning chunks 0, 1, 2
        std::vector<uint8_t> buf(140000u);
        P5_EXPECT_TRUE(cds.read(cds.user_data, 12345u, buf.data(), buf.size()));
        P5_EXPECT_TRUE(std::memcmp(buf.data(), raw.data() + 12345u, buf.size()) == 0);
        const uint32_t reads_after_first = backing.backing_reads;
        P5_EXPECT_EQ(reads_after_first, 3u);

        // Repeat same read: 100% cache hits, zero new backing reads!
        std::vector<uint8_t> buf2(140000u);
        P5_EXPECT_TRUE(cds.read(cds.user_data, 12345u, buf2.data(), buf2.size()));
        P5_EXPECT_TRUE(std::memcmp(buf2.data(), raw.data() + 12345u, buf2.size()) == 0);
        P5_EXPECT_EQ(backing.backing_reads, reads_after_first);
        P5_EXPECT_EQ(cache->hit_count(), 3u);

        // Unaligned tail read right up to EOF + reject OOB
        std::vector<uint8_t> tail(1024u);
        P5_EXPECT_TRUE(cds.read(cds.user_data, kImgSize - 1024u, tail.data(), tail.size()));
        P5_EXPECT_TRUE(std::memcmp(tail.data(), raw.data() + kImgSize - 1024u, tail.size()) == 0);
        P5_EXPECT_TRUE(!cds.read(cds.user_data, kImgSize - 10u, tail.data(), 16u));
        cache->close();
    }

    // 3. LruBlockCache mode: force 1 set x 4 ways (256 KiB) over 9 chunks -> tests LRU eviction + byte parity.
    {
        backing.backing_reads = 0u;
        auto cache = std::make_unique<DiscCache>();
        P5_EXPECT_TRUE(cache->open(raw_ds, 0u, 256u * 1024u));
        P5_EXPECT_TRUE(cache->mode() == DiscCacheMode::LruBlockCache);
        P5_EXPECT_EQ(cache->cache_bytes(), 256u * 1024u);
        const DiscStream cds = cache->stream();

        std::vector<uint8_t> out(4096u);
        // Touch chunks 0..7 (evicts 0..3), then re-read chunk 7 (hit) and chunk 0 (evicted miss)
        for (uint32_t c = 0u; c < 8u; ++c) {
            const uint64_t off = static_cast<uint64_t>(c) * DiscCache::kChunkSize + 100u;
            P5_EXPECT_TRUE(cds.read(cds.user_data, off, out.data(), out.size()));
            P5_EXPECT_TRUE(std::memcmp(out.data(), raw.data() + off, out.size()) == 0);
        }
        P5_EXPECT_EQ(backing.backing_reads, 8u);
        const uint64_t off7 = 7u * DiscCache::kChunkSize + 500u;
        P5_EXPECT_TRUE(cds.read(cds.user_data, off7, out.data(), out.size()));
        P5_EXPECT_TRUE(std::memcmp(out.data(), raw.data() + off7, out.size()) == 0);
        P5_EXPECT_EQ(backing.backing_reads, 8u);  // chunk 7 still hot in LRU!

        const uint64_t off0 = 100u;
        P5_EXPECT_TRUE(cds.read(cds.user_data, off0, out.data(), out.size()));
        P5_EXPECT_TRUE(std::memcmp(out.data(), raw.data() + off0, out.size()) == 0);
        P5_EXPECT_EQ(backing.backing_reads, 9u);  // chunk 0 was evicted and cleanly reloaded!
        cache->close();
    }

    // 4. End-to-end IsoImage over DiscCache
    {
        const std::vector<uint8_t> dummy_boot = {0x7Fu, 'E', 'L', 'F', 1u, 2u, 3u, 4u};
        const auto iso_bytes = build_synthetic_iso(dummy_boot);
        auto cache = std::make_unique<DiscCache>();
        P5_EXPECT_TRUE(cache->open(p5psp::core::make_memory_disc_stream(iso_bytes.data(), iso_bytes.size())));
        IsoImage iso;
        P5_EXPECT_TRUE(iso.open(cache->stream()));
        const auto loc = iso.find_file("PSP_GAME/SYSDIR/BOOT.BIN");
        P5_EXPECT_TRUE(loc.found);
        std::vector<uint8_t> got(loc.size);
        P5_EXPECT_EQ(iso.read_file(loc, got.data(), got.size()), dummy_boot.size());
        P5_EXPECT_TRUE(std::memcmp(got.data(), dummy_boot.data(), dummy_boot.size()) == 0);
        cache->close();
    }
}

P5_TEST(png_decoder_filters_palettes_and_real_icon) {
    using p5psp::core::PngInfo;
    using p5psp::core::decode_png_rgba;
    using p5psp::core::parse_png_header;

    auto push_be32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        out.push_back(static_cast<uint8_t>(v & 0xFFu));
    };
    auto append_chunk = [&](std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data) {
        push_be32(out, static_cast<uint32_t>(data.size()));
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        push_be32(out, 0u);  // CRC ignored by clean-room decoder
    };
    auto wrap_zlib_stored = [](const std::vector<uint8_t>& raw) -> std::vector<uint8_t> {
        std::vector<uint8_t> z;
        z.push_back(0x78u);
        z.push_back(0x01u);  // valid RFC 1950 header (0x7801 % 31 == 0)
        z.push_back(0x01u);  // BFINAL=1, BTYPE=00 (stored)
        const uint16_t len = static_cast<uint16_t>(raw.size());
        const uint16_t nlen = static_cast<uint16_t>(~len);
        z.push_back(static_cast<uint8_t>(len & 0xFFu));
        z.push_back(static_cast<uint8_t>(len >> 8));
        z.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        z.push_back(static_cast<uint8_t>(nlen >> 8));
        z.insert(z.end(), raw.begin(), raw.end());
        z.push_back(0u); z.push_back(0u); z.push_back(0u); z.push_back(0u);  // Adler32 trailer
        return z;
    };
    auto paeth = [](uint8_t a, uint8_t b, uint8_t c) -> uint8_t {
        const int p = int(a) + int(b) - int(c);
        const int pa = p >= a ? p - a : a - p;
        const int pb = p >= b ? p - b : b - p;
        const int pc = p >= c ? p - c : c - p;
        if (pa <= pb && pa <= pc) return a;
        if (pb <= pc) return b;
        return c;
    };

    // 1. 4x5 RGBA8888 PNG exercising ALL 5 scanline filters (None, Sub, Up, Average, Paeth).
    {
        constexpr uint32_t kW = 4u, kH = 5u;
        uint8_t src[kH][kW * 4u]{};
        for (uint32_t y = 0u; y < kH; ++y) {
            for (uint32_t x = 0u; x < kW; ++x) {
                src[y][x * 4u + 0u] = static_cast<uint8_t>(10u + y * 40u + x * 13u);
                src[y][x * 4u + 1u] = static_cast<uint8_t>(200u - y * 25u + x * 7u);
                src[y][x * 4u + 2u] = static_cast<uint8_t>(33u + y * 19u + x * 29u);
                src[y][x * 4u + 3u] = static_cast<uint8_t>(255u - (x + y) * 10u);
            }
        }
        std::vector<uint8_t> raw;
        for (uint32_t y = 0u; y < kH; ++y) {
            const uint8_t f = static_cast<uint8_t>(y);  // 0, 1, 2, 3, 4
            raw.push_back(f);
            for (uint32_t i = 0u; i < kW * 4u; ++i) {
                const uint8_t cur = src[y][i];
                const uint8_t a = (i >= 4u) ? src[y][i - 4u] : 0u;
                const uint8_t b = (y > 0u) ? src[y - 1u][i] : 0u;
                const uint8_t c = (y > 0u && i >= 4u) ? src[y - 1u][i - 4u] : 0u;
                uint8_t pred = 0u;
                if (f == 1u) pred = a;
                else if (f == 2u) pred = b;
                else if (f == 3u) pred = static_cast<uint8_t>((uint32_t(a) + uint32_t(b)) >> 1);
                else if (f == 4u) pred = paeth(a, b, c);
                raw.push_back(static_cast<uint8_t>(cur - pred));
            }
        }
        std::vector<uint8_t> png = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
        std::vector<uint8_t> ihdr;
        push_be32(ihdr, kW);
        push_be32(ihdr, kH);
        ihdr.push_back(8u);  // bit depth
        ihdr.push_back(6u);  // RGBA
        ihdr.push_back(0u); ihdr.push_back(0u); ihdr.push_back(0u);
        append_chunk(png, "IHDR", ihdr);
        append_chunk(png, "IDAT", wrap_zlib_stored(raw));
        append_chunk(png, "IEND", {});

        uint32_t out[kW * kH]{};
        uint8_t scratch[4096]{};
        PngInfo info{};
        P5_EXPECT_TRUE(decode_png_rgba(png.data(), png.size(), out, kW * kH, scratch, sizeof(scratch), info));
        P5_EXPECT_EQ(info.width, kW);
        P5_EXPECT_EQ(info.height, kH);
        for (uint32_t y = 0u; y < kH; ++y) {
            for (uint32_t x = 0u; x < kW; ++x) {
                const uint32_t expect = uint32_t(src[y][x * 4u + 0u]) |
                                        (uint32_t(src[y][x * 4u + 1u]) << 8) |
                                        (uint32_t(src[y][x * 4u + 2u]) << 16) |
                                        (uint32_t(src[y][x * 4u + 3u]) << 24);
                P5_EXPECT_EQ(out[y * kW + x], expect);
            }
        }
    }

    // 2. 4-bit Indexed palette PNG with tRNS alpha override.
    {
        std::vector<uint8_t> png = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
        std::vector<uint8_t> ihdr;
        push_be32(ihdr, 4u);
        push_be32(ihdr, 1u);
        ihdr.push_back(4u);  // 4-bit indexed
        ihdr.push_back(3u);  // PLTE
        ihdr.push_back(0u); ihdr.push_back(0u); ihdr.push_back(0u);
        append_chunk(png, "IHDR", ihdr);
        append_chunk(png, "PLTE", {255u, 0u, 0u,  0u, 255u, 0u,  0u, 0u, 255u});
        append_chunk(png, "tRNS", {0x40u, 0x80u});  // idx 0 -> A=0x40, idx 1 -> A=0x80, idx 2 -> A=0xFF
        append_chunk(png, "IDAT", wrap_zlib_stored({0u, 0x01u, 0x20u}));  // pixels: 0, 1, 2, 0
        append_chunk(png, "IEND", {});

        uint32_t out[4]{};
        uint8_t scratch[1024]{};
        PngInfo info{};
        P5_EXPECT_TRUE(decode_png_rgba(png.data(), png.size(), out, 4u, scratch, sizeof(scratch), info));
        P5_EXPECT_EQ(out[0], 0x400000FFu);
        P5_EXPECT_EQ(out[1], 0x8000FF00u);
        P5_EXPECT_EQ(out[2], 0xFFFF0000u);
        P5_EXPECT_EQ(out[3], 0x400000FFu);
    }

    // 3. Real PNG file in repo: ps5/sce_sys/icon0.png (full Huffman + zlib decode check).
    {
        const std::filesystem::path icon_path = std::filesystem::path(P5PSP_SOURCE_DIR) / "ps5" / "sce_sys" / "icon0.png";
        std::ifstream f(icon_path, std::ios::binary);
        P5_EXPECT_TRUE(f.good());
        std::vector<uint8_t> file_bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        PngInfo hdr_info{};
        P5_EXPECT_TRUE(parse_png_header(file_bytes.data(), file_bytes.size(), hdr_info));
        P5_EXPECT_TRUE(hdr_info.width > 0u && hdr_info.height > 0u);
        std::vector<uint32_t> rgba(static_cast<size_t>(hdr_info.width) * hdr_info.height);
        std::vector<uint8_t> scratch(file_bytes.size() + static_cast<size_t>(hdr_info.width) * hdr_info.height * 4u + 65536u);
        PngInfo dec_info{};
        P5_EXPECT_TRUE(decode_png_rgba(
            file_bytes.data(), file_bytes.size(), rgba.data(), rgba.size(), scratch.data(), scratch.size(), dec_info));
        P5_EXPECT_EQ(dec_info.width, hdr_info.width);
        P5_EXPECT_EQ(dec_info.height, hdr_info.height);
        // Verify non-blank decoded artwork (at least one pixel has non-zero RGB).
        bool has_color = false;
        for (uint32_t px : rgba) {
            if ((px & 0x00FFFFFFu) != 0u) {
                has_color = true;
                break;
            }
        }
        P5_EXPECT_TRUE(has_color);
    }
}