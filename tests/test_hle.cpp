#include "test_harness.hpp"
#include "core/audio/psp_atrac3plus.hpp"
#include "core/audio/psp_sas.hpp"
#include "core/config/game_config.hpp"
#include "core/cpu/allegrex.hpp"
#include "core/crypto/kirk_engine.hpp"
#include "core/gpu/psp_ge.hpp"
#include "core/hle/psp_hle.hpp"
#include "core/loader/elf_loader.hpp"
#include "core/loader/iso_loader.hpp"
#include "core/loader/pbp_loader.hpp"
#include "core/memory/psp_memory.hpp"
#include "platform/pal.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using p5psp::core::AllegrexCpu;
using p5psp::core::ElfLoadStatus;
using p5psp::core::PspMemory;
using p5psp::gpu::PspGe;
using p5psp::hle::CtrlSnapshot;
using p5psp::hle::PspHleKernel;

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

void write_le16_at(std::vector<uint8_t>& buf, size_t off, uint16_t v) {
    buf[off + 0u] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1u] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void write_le32_at(std::vector<uint8_t>& buf, size_t off, uint32_t v) {
    buf[off + 0u] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1u] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2u] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3u] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

// Build a clean-room MIPS ELF32 targeting fixed VA 0x08804000 that exercises:
// - sceDisplaySetMode(0, 480, 272)
// - sceDisplaySetFrameBuf(0x04000000, 512, 3, 1)
// - sceCtrlSetSamplingMode(1)
// - Frame loop: reads controller, paints pixel (10, 10) RED if Cross pressed else GREEN,
//   calls sceDisplayWaitVblankStart, exits cleanly if Start pressed!
std::vector<uint8_t> build_hle_interactive_elf() {
    constexpr uint32_t kBase = 0x08804000u;
    // Layout inside single PT_LOAD segment at 0x08804000 (size 0x300):
    // 0x000..0x0FF: code
    // 0x100..0x15F: SceModuleInfo (52 bytes)
    // 0x160..0x1AF: PspLibStub[4] (sceDisplay, sceCtrl, LoadExecForUser, SysMemUserForUser) = 80 bytes
    // 0x1B0..0x1FF: library names
    // 0x200..0x23F: NID arrays
    // 0x240..0x2CF: stub trampolines (8 bytes per func)
    constexpr uint32_t kModOff = 0x100u;
    constexpr uint32_t kStubHdrOff = 0x160u;
    constexpr uint32_t kNamesOff = 0x1B0u;
    constexpr uint32_t kNidsOff = 0x200u;
    constexpr uint32_t kTrampOff = 0x240u;

    std::vector<uint8_t> seg(0x300u, 0u);
    auto w32 = [&](uint32_t off, uint32_t val) {
        seg[off + 0] = static_cast<uint8_t>(val & 0xFFu);
        seg[off + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
        seg[off + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
        seg[off + 3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
    };
    auto jal_to = [&](uint32_t va) -> uint32_t {
        return 0x0C000000u | ((va >> 2) & 0x03FFFFFFu);
    };

    // Function stubs at kBase + kTrampOff:
    // 0: sceDisplaySetMode        (0x0E20F177) @ +0x00
    // 1: sceDisplaySetFrameBuf    (0x289D82FE) @ +0x08
    // 2: sceDisplayWaitVblankStart(0x984C27E7) @ +0x10
    // 3: sceCtrlSetSamplingMode   (0x1F4011E6) @ +0x18
    // 4: sceCtrlReadBufferPositive(0x1F803938) @ +0x20
    // 5: sceKernelExitGame        (0x05572A5F) @ +0x28
    const uint32_t stub_display_mode = kBase + kTrampOff + 0x00u;
    const uint32_t stub_display_fb = kBase + kTrampOff + 0x08u;
    const uint32_t stub_display_vb = kBase + kTrampOff + 0x10u;
    const uint32_t stub_ctrl_mode = kBase + kTrampOff + 0x18u;
    const uint32_t stub_ctrl_read = kBase + kTrampOff + 0x20u;
    const uint32_t stub_exit = kBase + kTrampOff + 0x28u;

    std::memcpy(&seg[kNamesOff + 0x00u], "sceDisplay", 11u);
    std::memcpy(&seg[kNamesOff + 0x10u], "sceCtrl", 8u);
    std::memcpy(&seg[kNamesOff + 0x20u], "LoadExecForUser", 16u);

    w32(kNidsOff + 0x00u, 0x0E20F177u);
    w32(kNidsOff + 0x04u, 0x289D82FEu);
    w32(kNidsOff + 0x08u, 0x984C27E7u);
    w32(kNidsOff + 0x0Cu, 0x1F4011E6u);
    w32(kNidsOff + 0x10u, 0x1F803938u);
    w32(kNidsOff + 0x14u, 0x05572A5Fu);

    // ModuleInfo at kModOff
    std::memcpy(&seg[kModOff + 4u], "HleSelfCheck", 13u);
    w32(kModOff + 0x2Cu, kBase + kStubHdrOff);
    w32(kModOff + 0x30u, kBase + kStubHdrOff + 3u * 20u);

    // Stub headers
    w32(kStubHdrOff + 0u, kBase + kNamesOff + 0x00u);
    w32(kStubHdrOff + 8u, (3u << 16) | 5u);
    w32(kStubHdrOff + 12u, kBase + kNidsOff + 0x00u);
    w32(kStubHdrOff + 16u, stub_display_mode);

    w32(kStubHdrOff + 20u, kBase + kNamesOff + 0x10u);
    w32(kStubHdrOff + 28u, (2u << 16) | 5u);
    w32(kStubHdrOff + 32u, kBase + kNidsOff + 0x0Cu);
    w32(kStubHdrOff + 36u, stub_ctrl_mode);

    w32(kStubHdrOff + 40u, kBase + kNamesOff + 0x20u);
    w32(kStubHdrOff + 48u, (1u << 16) | 5u);
    w32(kStubHdrOff + 52u, kBase + kNidsOff + 0x14u);
    w32(kStubHdrOff + 56u, stub_exit);

    // Emit MIPS main() starting at 0x00:
    uint32_t pc = 0u;
    auto emit = [&](uint32_t insn) {
        w32(pc, insn);
        pc += 4u;
    };

    emit(0x27BDFFE0u);                   // addiu $sp, $sp, -32  (pad struct at 0($sp))
    emit(0x24040000u);                   // addiu $a0, $zero, 0
    emit(0x240501E0u);                   // addiu $a1, $zero, 480
    emit(jal_to(stub_display_mode));     // jal sceDisplaySetMode
    emit(0x24060110u);                   // addiu $a2, $zero, 272 (delay slot)

    emit(0x3C040400u);                   // lui   $a0, 0x0400 (VRAM)
    emit(0x24050200u);                   // addiu $a1, $zero, 512
    emit(0x24060003u);                   // addiu $a2, $zero, 3 (RGBA8888)
    emit(jal_to(stub_display_fb));       // jal sceDisplaySetFrameBuf
    emit(0x24070001u);                   // addiu $a3, $zero, 1 (delay slot)

    emit(jal_to(stub_ctrl_mode));        // jal sceCtrlSetSamplingMode
    emit(0x24040001u);                   // addiu $a0, $zero, 1 (delay slot)

    const uint32_t loop_off = pc;
    emit(0x27A40000u);                   // addiu $a0, $sp, 0
    emit(jal_to(stub_ctrl_read));        // jal sceCtrlReadBufferPositive
    emit(0x24050001u);                   // addiu $a1, $zero, 1 (delay slot)

    emit(0x8FA80004u);                   // lw    $t0, 4($sp) (buttons)
    emit(0x31090008u);                   // andi  $t1, $t0, 0x0008 (START)
    emit(0x11200003u);                   // beqz  $t1, +3 (skip jal exit + nop)
    emit(0x00000000u);                   // nop
    emit(jal_to(stub_exit));             // jal   sceKernelExitGame
    emit(0x00000000u);                   // nop

    // Check CROSS (0x4000): paint pixel at VRAM (10, 10) = 0x04000000 + (10*512+10)*4 = 0x04005028
    emit(0x310A4000u);                   // andi  $t2, $t0, 0x4000
    emit(0x15400004u);                   // bnez  $t2, +4 (cross held -> red)
    emit(0x3C0B0400u);                   // lui   $t3, 0x0400 (delay slot)
    emit(0x3C0CFF00u);                   // lui   $t4, 0xFF00 (green alpha=FF)
    emit(0x358CFF00u);                   // ori   $t4, $t4, 0xFF00 -> 0xFF00FF00 (green)
    emit(0x10000003u);                   // beq   $zero, $zero, +3 (skip red lui + ori)
    emit(0x00000000u);                   // nop
    emit(0x3C0CFF00u);                   // lui   $t4, 0xFF00 (red: ABGR = 0xFF0000FF)
    emit(0x358C00FFu);                   // ori   $t4, $t4, 0x00FF -> 0xFF0000FF (red)
    emit(0xAD6C5028u);                   // sw    $t4, 0x5028($t3)
    emit(jal_to(stub_display_vb));       // jal   sceDisplayWaitVblankStart
    emit(0x00000000u);                   // nop
    emit(0x08000000u | (((kBase + loop_off) >> 2) & 0x03FFFFFFu));  // j loop
    emit(0x00000000u);                   // nop

    const uint32_t seg_file_off = 52u + 32u;
    std::vector<uint8_t> elf;
    push_le32(elf, 0x464C457Fu);
    elf.push_back(1u);
    elf.push_back(1u);
    elf.push_back(1u);
    for (int i = 0; i < 9; ++i) elf.push_back(0u);
    push_le16(elf, 2u);            // ET_EXEC
    push_le16(elf, 8u);            // EM_MIPS
    push_le32(elf, 1u);
    push_le32(elf, kBase);         // entry
    push_le32(elf, 52u);           // phoff
    push_le32(elf, 0u);
    push_le32(elf, 0x10A23001u);
    push_le16(elf, 52u);
    push_le16(elf, 32u);
    push_le16(elf, 1u);
    push_le16(elf, 40u);
    push_le16(elf, 0u);
    push_le16(elf, 0u);

    // Phdr 0: PT_LOAD
    push_le32(elf, 1u);
    push_le32(elf, seg_file_off);
    push_le32(elf, kBase);
    push_le32(elf, kBase + kModOff);
    push_le32(elf, static_cast<uint32_t>(seg.size()));
    push_le32(elf, static_cast<uint32_t>(seg.size()));
    push_le32(elf, 7u);
    push_le32(elf, 16u);

    elf.insert(elf.end(), seg.begin(), seg.end());
    return elf;
}

}  // namespace

P5_TEST(hle_display_ctrl_vblank_and_exit) {
    const auto elf = build_hle_interactive_elf();
    PspMemory mem;
    const auto info = p5psp::core::load_psp_elf(elf.data(), elf.size(), mem);
    P5_EXPECT_TRUE(info.status == ElfLoadStatus::Ok);
    P5_EXPECT_EQ(info.library_count, 3u);

    AllegrexCpu cpu(mem);
    PspHleKernel hle;
    P5_EXPECT_TRUE(hle.start_program(mem, cpu, info));
    P5_EXPECT_EQ(hle.bound_import_count(), 6u);

    // Frame 1: no buttons pressed -> pixel (10,10) must be GREEN (0xFF00FF00)
    hle.set_ctrl_input(CtrlSnapshot{0u, 128u, 128u});
    P5_EXPECT_TRUE(hle.run_frame(mem, cpu));
    P5_EXPECT_EQ(hle.display().framebuf_addr, 0x04000000u);
    P5_EXPECT_EQ(PspGe::read_psp_pixel_rgba(mem, 0x04000000u, 512u, 3u, 10u, 10u), 0xFF00FF00u);

    // Frame 2: hold CROSS (0x4000) -> pixel (10,10) turns RED (0xFF0000FF)
    hle.set_ctrl_input(CtrlSnapshot{0x4000u, 128u, 128u});
    P5_EXPECT_TRUE(hle.run_frame(mem, cpu));
    P5_EXPECT_EQ(PspGe::read_psp_pixel_rgba(mem, 0x04000000u, 512u, 3u, 10u, 10u), 0xFF0000FFu);

    // Frame 3: press START (0x0008) -> calls sceKernelExitGame cleanly
    hle.set_ctrl_input(CtrlSnapshot{0x0008u, 128u, 128u});
    P5_EXPECT_TRUE(!hle.run_frame(mem, cpu));
    P5_EXPECT_TRUE(hle.exit_requested());
    P5_EXPECT_EQ(hle.unresolved_nid_count(), 0u);
}

P5_TEST(ge_2d_sprite_list_execution) {
    PspMemory mem;
    PspGe ge;
    ge.reset();

    // Place two 2D vertices at 0x08900000 (color 32-bit ABGR + 16-bit XYZ + padding -> format (3<<7)|(7<<2)|(1<<23)):
    // stride: 4 (col) + 4*2? Wait: col=7 (4B) + pos=2 (2B*3 = 6B) -> total 10 -> aligned to 4 = 12 bytes!
    constexpr uint32_t kVertAddr = 0x08900000u;
    constexpr uint32_t kListAddr = 0x08901000u;
    constexpr uint32_t kVtype = (1u << 23) | (2u << 7) | (7u << 2);  // TRANSFORM_2D | POS_16BIT | COL_8888

    // Vertex 0: (20, 30)
    mem.write32(kVertAddr + 0u, 0xFF112233u);
    mem.write16(kVertAddr + 4u, 20u);
    mem.write16(kVertAddr + 6u, 30u);
    mem.write16(kVertAddr + 8u, 0u);
    mem.write16(kVertAddr + 10u, 0u);

    // Vertex 1: (40, 50), color = blue 0xFFFF0000 (ABGR)
    mem.write32(kVertAddr + 12u, 0xFFFF0000u);
    mem.write16(kVertAddr + 16u, 40u);
    mem.write16(kVertAddr + 18u, 50u);
    mem.write16(kVertAddr + 20u, 0u);
    mem.write16(kVertAddr + 22u, 0u);

    const uint32_t cmds[] = {
        (0x9Cu << 24) | 0x000000u,              // FRAMEBUF_PTR = 0x04000000
        (0x9Du << 24) | (0x04u << 16) | 512u,   // FRAMEBUF_WIDTH = 512, top=0x04
        (0xD2u << 24) | 3u,                     // PIXEL_MODE = RGBA8888
        (0x10u << 24) | ((kVertAddr >> 24) << 16),  // BASE
        (0x12u << 24) | kVtype,                 // VTYPE
        (0x01u << 24) | (kVertAddr & 0xFFFFFFu),    // VADDR
        (0x04u << 24) | (6u << 16) | 2u,        // PRIM SPRITES, count=2
        (0x0Fu << 24),                          // FINISH
        (0x0Cu << 24),                          // END
    };
    for (size_t i = 0u; i < sizeof(cmds) / sizeof(cmds[0]); ++i) {
        mem.write32(kListAddr + static_cast<uint32_t>(i * 4u), cmds[i]);
    }

    ge.execute_list(mem, kListAddr);
    std::array<uint32_t, 480u * 272u> fb{};
    PspGe::render_to_rgba480x272(mem, 0x04000000u, 512u, 3u, fb.data());

    P5_EXPECT_EQ(fb[35u * 480u + 25u], 0xFFFF0000u);
    P5_EXPECT_EQ(fb[10u * 480u + 10u], 0xFF000000u);
}

P5_TEST(hle_pad_mapping_dualsense_to_psp) {
    p5psp::platform::PadState pad{};
    pad.connected = true;
    pad.buttons = p5psp::platform::kPadTouchPad |
                  p5psp::platform::kPadOptions |
                  p5psp::platform::kPadL1 |
                  p5psp::platform::kPadR1 |
                  p5psp::platform::kPadCross |
                  p5psp::platform::kPadUp;
    pad.lx = 42u;
    pad.ly = 210u;

    const auto ctrl = p5psp::hle::map_pad_to_psp_ctrl(pad);
    P5_EXPECT_EQ(ctrl.buttons,
                 p5psp::hle::kPspCtrlSelect |
                 p5psp::hle::kPspCtrlStart |
                 p5psp::hle::kPspCtrlLTrigger |
                 p5psp::hle::kPspCtrlRTrigger |
                 p5psp::hle::kPspCtrlCross |
                 p5psp::hle::kPspCtrlUp);
    P5_EXPECT_EQ(ctrl.lx, 42u);
    P5_EXPECT_EQ(ctrl.ly, 210u);

    // Analog L2/R2 trigger threshold maps to L/R triggers even without digital bit.
    p5psp::platform::PadState analog_pad{};
    analog_pad.l2 = 180u;
    analog_pad.r2 = 200u;
    const auto ctrl2 = p5psp::hle::map_pad_to_psp_ctrl(analog_pad);
    P5_EXPECT_EQ(ctrl2.buttons, p5psp::hle::kPspCtrlLTrigger | p5psp::hle::kPspCtrlRTrigger);
}

P5_TEST(hle_p5brew_eboot_end_to_end) {
    const std::string pbp_path = std::string(P5PSP_SOURCE_DIR) + "/ps5/memstick/PSP/GAME/P5BREW/EBOOT.PBP";
    std::vector<uint8_t> raw(256u * 1024u, 0u);
    size_t total_size = 0u;
    const size_t got = p5psp::platform::read_file_bytes(pbp_path.c_str(), raw.data(), raw.size(), &total_size);
    P5_EXPECT_TRUE(got > 40u);
    P5_EXPECT_EQ(got, total_size);

    p5psp::core::PbpInfo pbp{};
    P5_EXPECT_TRUE(p5psp::core::parse_pbp(raw.data(), got, pbp));
    P5_EXPECT_TRUE(pbp.sfo.valid);
    P5_EXPECT_TRUE(std::strcmp(pbp.sfo.title, "P5PSP Neon Pong") == 0);
    P5_EXPECT_TRUE(pbp.data_psp.offset + pbp.data_psp.size <= got);

    PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    const auto elf_info = p5psp::core::load_psp_elf(
        raw.data() + pbp.data_psp.offset, pbp.data_psp.size, mem);
    P5_EXPECT_TRUE(elf_info.status == ElfLoadStatus::Ok);
    P5_EXPECT_TRUE(std::strcmp(elf_info.mod_name, "P5BrewNeonPong") == 0);
    P5_EXPECT_EQ(elf_info.library_count, 4u);
    P5_EXPECT_EQ(elf_info.total_imported_funcs, 11u);

    p5psp::platform::clear_audio_queue();
    AllegrexCpu cpu(mem);
    PspHleKernel hle;
    P5_EXPECT_TRUE(hle.start_program(mem, cpu, elf_info, "ms0:/PSP/GAME/P5BREW/EBOOT.PBP"));
    P5_EXPECT_EQ(hle.bound_import_count(), 11u);

    // Frame 1: no input -> completes in one frame budget, renders Neon Pong theme 0, and emits startup chime PCM!
    hle.set_ctrl_input(CtrlSnapshot{0u, 128u, 128u});
    P5_EXPECT_TRUE(hle.run_frame(mem, cpu));
    P5_EXPECT_TRUE(!hle.cpu_halted());
    P5_EXPECT_TRUE(hle.last_frame_cycles() < 2000000u);
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);
    P5_EXPECT_EQ(hle.unresolved_nid_count(), 0u);
    P5_EXPECT_TRUE(hle.audio_frames_emitted() >= 830u && hle.audio_frames_emitted() <= 842u);

    std::vector<int16_t> pcm(2048u * 2u, 0);
    const size_t popped = p5psp::platform::pop_audio_frames(pcm.data(), 2048u);
    P5_EXPECT_EQ(popped, static_cast<size_t>(hle.audio_frames_emitted()));
    int32_t peak_l = 0;
    int32_t peak_r = 0;
    for (size_t i = 0u; i < popped; ++i) {
        const int32_t al = pcm[i * 2u + 0u] < 0 ? -pcm[i * 2u + 0u] : pcm[i * 2u + 0u];
        const int32_t ar = pcm[i * 2u + 1u] < 0 ? -pcm[i * 2u + 1u] : pcm[i * 2u + 1u];
        if (al > peak_l) peak_l = al;
        if (ar > peak_r) peak_r = ar;
    }
    // Startup chime note 1 is panned left (220, 120): both channels audible and L > R.
    P5_EXPECT_TRUE(peak_l > 1500);
    P5_EXPECT_TRUE(peak_r > 700);
    P5_EXPECT_TRUE(peak_l > peak_r);

    std::printf("  [P5BREW] frame1 cycles=%u fb=0x%08x audio=%llu peakL=%d peakR=%d\n",
                hle.last_frame_cycles(),
                hle.display().framebuf_addr,
                static_cast<unsigned long long>(hle.audio_frames_emitted()),
                peak_l,
                peak_r);

    std::array<uint32_t, 480u * 272u> fb{};
    PspGe::render_to_rgba480x272(
        mem, hle.display().framebuf_addr, hle.display().buffer_width, hle.display().pixel_format, fb.data());

    // Theme 0 bg = abgr(10, 18, 36) = 0xFF24120A; top bar at y=10 = abgr(58, 185, 255) = 0xFFFFB93A;
    // green left paddle at (20, 130) = abgr(66, 224, 140) = 0xFF8CE042.
    P5_EXPECT_EQ(fb[2u * 480u + 2u], 0xFF24120Au);
    P5_EXPECT_EQ(fb[10u * 480u + 100u], 0xFFFFB93Au);
    P5_EXPECT_EQ(fb[130u * 480u + 20u], 0xFF8CE042u);

    // Frame 2: press SQUARE to switch theme to theme 1 (purple bg = abgr(28, 10, 34) = 0xFF220A1C)
    // and UP to move left paddle upward. Note P5BREW double-buffers (presents page drawn in frame 2 at start of frame 3).
    hle.set_ctrl_input(CtrlSnapshot{p5psp::hle::kPspCtrlSquare | p5psp::hle::kPspCtrlUp, 128u, 128u});
    P5_EXPECT_TRUE(hle.run_frame(mem, cpu));
    P5_EXPECT_TRUE(hle.last_frame_cycles() < 2000000u);

    // Frame 3: wakes from VBlank, flips display().framebuf_addr to buffers[1] (theme 1), draws frame 3.
    hle.set_ctrl_input(CtrlSnapshot{0u, 128u, 128u});
    P5_EXPECT_TRUE(hle.run_frame(mem, cpu));
    P5_EXPECT_EQ(hle.display().framebuf_addr, 0x04088000u);
    PspGe::render_to_rgba480x272(
        mem, hle.display().framebuf_addr, hle.display().buffer_width, hle.display().pixel_format, fb.data());
    P5_EXPECT_EQ(fb[2u * 480u + 2u], 0xFF220A1Cu);
    // Left paddle moved up by 5px (from y=112..159 to y=107..154), so (20, 108) is now green!
    P5_EXPECT_EQ(fb[108u * 480u + 20u], 0xFF8CE042u);

    // Frame 4: press START -> clean sceKernelExitGame().
    hle.set_ctrl_input(CtrlSnapshot{p5psp::hle::kPspCtrlStart, 128u, 128u});
    P5_EXPECT_TRUE(!hle.run_frame(mem, cpu));
    P5_EXPECT_TRUE(hle.exit_requested());
    P5_EXPECT_TRUE(!hle.cpu_halted());
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);
}

P5_TEST(ps5_tiled_4x4_cacheline_contiguity) {
    constexpr uint32_t kW = 1920u;
    constexpr uint32_t kH = 1080u;
    auto tiled_ref = [](uint32_t x, uint32_t y) noexcept -> size_t {
        const uint32_t offset = ((y << 4) & 0x70u) ^ ((y << 5) & 0xf00u) ^ ((y << 9) & 0x1000u) ^
                                ((y << 8) & 0x4000u) ^ ((x << 2) & 0xcu) ^ ((x << 5) & 0x380u) ^
                                ((x << 4) & 0x400u) ^ ((x << 6) & 0x800u) ^ ((x << 9) & 0xa000u);
        const uint32_t blocks_per_row = (kW + 127u) >> 7;
        const uint32_t block_index = (y >> 7) * blocks_per_row + (x >> 7);
        return (static_cast<size_t>(block_index) << 16) + offset;
    };

    // Every 4x4 aligned pixel block in 1920x1080 must occupy one contiguous 64-byte cache line.
    size_t max_full_off = 0u;
    for (uint32_t sy = 0u; sy < 270u; ++sy) {
        for (uint32_t sx = 0u; sx < 480u; ++sx) {
            const size_t base = tiled_ref(sx * 4u, sy * 4u);
            P5_EXPECT_EQ(base & 63u, 0u);
            for (uint32_t dy = 0u; dy < 4u; ++dy) {
                for (uint32_t dx = 0u; dx < 4u; ++dx) {
                    const size_t got = tiled_ref(sx * 4u + dx, sy * 4u + dy);
                    if (got != base + dy * 16u + dx * 4u) {
                        P5_EXPECT_EQ(got, base + dy * 16u + dx * 4u);
                        return;
                    }
                    if (got + 4u > max_full_off) {
                        max_full_off = got + 4u;
                    }
                }
            }
        }
    }
    P5_EXPECT_TRUE(max_full_off <= 0x870000u);

    // Verify 3x centered viewport (y = 132..947) stays inside macro-tile bands 1..7 ([0x0F0000, 0x780000)).
    size_t min_3x = ~size_t{0};
    size_t max_3x = 0u;
    for (uint32_t y = 132u; y < 132u + 272u * 3u; ++y) {
        for (uint32_t x = 240u; x < 240u + 480u * 3u; x += 17u) {
            const size_t off = tiled_ref(x, y);
            if (off < min_3x) min_3x = off;
            if (off + 4u > max_3x) max_3x = off + 4u;
        }
    }
    P5_EXPECT_TRUE(min_3x >= 0x0F0000u);
    P5_EXPECT_TRUE(max_3x <= 0x780000u);
    (void)kH;
}

P5_TEST(pal_audio_ring_and_hle_src_resample) {
    P5_EXPECT_TRUE(p5psp::platform::init_audio());
    p5psp::platform::clear_audio_queue();
    P5_EXPECT_EQ(p5psp::platform::queued_audio_frames(), 0u);

    std::array<int16_t, 8u> in_pcm{{100, -100, 200, -200, 300, -300, 400, -400}};
    P5_EXPECT_EQ(p5psp::platform::push_audio_frames(in_pcm.data(), 4u), 4u);
    P5_EXPECT_EQ(p5psp::platform::queued_audio_frames(), 4u);

    std::array<int16_t, 8u> out_pcm{};
    P5_EXPECT_EQ(p5psp::platform::pop_audio_frames(out_pcm.data(), 4u), 4u);
    P5_EXPECT_EQ(out_pcm[0], 100);
    P5_EXPECT_EQ(out_pcm[1], -100);
    P5_EXPECT_EQ(out_pcm[6], 400);
    P5_EXPECT_EQ(out_pcm[7], -400);
    P5_EXPECT_EQ(p5psp::platform::queued_audio_frames(), 0u);

    // Build a minimal MIPS ELF calling sceAudioSRCChReserve(64, 24000, 1 [mono]) -> sceAudioSRCOutputBlocking(0x8000, buf) -> exit.
    constexpr uint32_t kBase = 0x08804000u;
    constexpr uint32_t kModOff = 0x100u;
    constexpr uint32_t kStubHdrOff = 0x160u;
    constexpr uint32_t kNamesOff = 0x1B0u;
    constexpr uint32_t kNidsOff = 0x200u;
    constexpr uint32_t kTrampOff = 0x240u;

    std::vector<uint8_t> seg(0x300u, 0u);
    auto w32 = [&](uint32_t off, uint32_t val) {
        seg[off + 0] = static_cast<uint8_t>(val & 0xFFu);
        seg[off + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
        seg[off + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
        seg[off + 3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
    };
    auto jal_to = [&](uint32_t va) -> uint32_t {
        return 0x0C000000u | ((va >> 2) & 0x03FFFFFFu);
    };

    const uint32_t stub_src_res = kBase + kTrampOff + 0x00u;
    const uint32_t stub_src_out = kBase + kTrampOff + 0x08u;
    const uint32_t stub_exit = kBase + kTrampOff + 0x10u;

    std::memcpy(&seg[kNamesOff + 0x00u], "sceAudio", 9u);
    std::memcpy(&seg[kNamesOff + 0x10u], "LoadExecForUser", 16u);
    w32(kNidsOff + 0x00u, 0x38553111u);  // sceAudioSRCChReserve
    w32(kNidsOff + 0x04u, 0xE07270EDu);  // sceAudioSRCOutputBlocking
    w32(kNidsOff + 0x08u, 0x05572A5Fu);  // sceKernelExitGame

    std::memcpy(&seg[kModOff + 4u], "AudioSrcTest", 13u);
    w32(kModOff + 0x2Cu, kBase + kStubHdrOff);
    w32(kModOff + 0x30u, kBase + kStubHdrOff + 2u * 20u);

    w32(kStubHdrOff + 0u, kBase + kNamesOff + 0x00u);
    w32(kStubHdrOff + 8u, (2u << 16) | 5u);
    w32(kStubHdrOff + 12u, kBase + kNidsOff + 0x00u);
    w32(kStubHdrOff + 16u, stub_src_res);

    w32(kStubHdrOff + 20u, kBase + kNamesOff + 0x10u);
    w32(kStubHdrOff + 28u, (1u << 16) | 5u);
    w32(kStubHdrOff + 32u, kBase + kNidsOff + 0x08u);
    w32(kStubHdrOff + 36u, stub_exit);

    uint32_t pc = 0u;
    auto emit = [&](uint32_t insn) {
        w32(pc, insn);
        pc += 4u;
    };
    emit(0x24040040u);               // addiu $a0, $zero, 64 (samplecount)
    emit(0x24055DC0u);               // addiu $a1, $zero, 24000 (freq = 24 kHz -> 2x upsample to 48 kHz!)
    emit(jal_to(stub_src_res));      // jal sceAudioSRCChReserve
    emit(0x24060001u);               // addiu $a2, $zero, 1 (mono)
    emit(0x34048000u);               // ori   $a0, $zero, 0x8000 (vol = 0dB)
    emit(0x3C050890u);               // lui   $a1, 0x0890 (pcm buf at 0x08900000)
    emit(jal_to(stub_src_out));      // jal sceAudioSRCOutputBlocking
    emit(0x00000000u);               // nop
    emit(jal_to(stub_exit));         // jal sceKernelExitGame
    emit(0x00000000u);               // nop

    const uint32_t seg_file_off = 52u + 32u;
    std::vector<uint8_t> elf;
    push_le32(elf, 0x464C457Fu);
    elf.push_back(1u);
    elf.push_back(1u);
    elf.push_back(1u);
    for (int i = 0; i < 9; ++i) elf.push_back(0u);
    push_le16(elf, 2u);
    push_le16(elf, 8u);
    push_le32(elf, 1u);
    push_le32(elf, kBase);
    push_le32(elf, 52u);
    push_le32(elf, 0u);
    push_le32(elf, 0x10A23001u);
    push_le16(elf, 52u);
    push_le16(elf, 32u);
    push_le16(elf, 1u);
    push_le16(elf, 40u);
    push_le16(elf, 0u);
    push_le16(elf, 0u);

    push_le32(elf, 1u);
    push_le32(elf, seg_file_off);
    push_le32(elf, kBase);
    push_le32(elf, kBase + kModOff);
    push_le32(elf, static_cast<uint32_t>(seg.size()));
    push_le32(elf, static_cast<uint32_t>(seg.size()));
    push_le32(elf, 7u);
    push_le32(elf, 16u);
    elf.insert(elf.end(), seg.begin(), seg.end());

    PspMemory mem;
    for (uint32_t i = 0u; i < 64u; ++i) {
        mem.write16(0x08900000u + i * 2u, static_cast<uint16_t>(static_cast<int16_t>(12000)));
    }
    const auto info = p5psp::core::load_psp_elf(elf.data(), elf.size(), mem);
    P5_EXPECT_TRUE(info.status == ElfLoadStatus::Ok);

    AllegrexCpu cpu(mem);
    PspHleKernel hle;
    p5psp::platform::clear_audio_queue();
    P5_EXPECT_TRUE(hle.start_program(mem, cpu, info));
    P5_EXPECT_TRUE(!hle.run_frame(mem, cpu));  // Exits cleanly after submitting audio
    P5_EXPECT_TRUE(hle.exit_requested() && !hle.cpu_halted());
    // 64 samples @ 24 kHz -> exactly 128 stereo frames @ 48 kHz!
    P5_EXPECT_EQ(hle.audio_frames_emitted(), 128u);

    std::array<int16_t, 256u> resampled{};
    P5_EXPECT_EQ(p5psp::platform::pop_audio_frames(resampled.data(), 128u), 128u);
    // Steady-state mono duplicated into both L and R at unity volume 12000.
    P5_EXPECT_EQ(resampled[20u * 2u + 0u], 12000);
    P5_EXPECT_EQ(resampled[20u * 2u + 1u], 12000);
}

P5_TEST(hle_retail_ge_callback_sema_pgd_and_umd0_sectors) {
    using p5psp::core::IsoImage;
    using p5psp::core::KirkEngine;

    // 1. Build a 24-sector synthetic ISO with:
    //    - Sector 21: synthetic encrypted `\0PGD` file (`PSP_GAME/INSDIR/TEST.PGD`) containing 256 bytes of known plaintext
    //    - Sector 22: raw marker sector (`0xCAFEBABE`) read via `umd0:` block device!
    constexpr uint32_t kTotalSectors = 24u;
    std::vector<uint8_t> iso_raw(kTotalSectors * 2048u, 0u);
    auto write_rec = [&](size_t& pos, const char* name, uint32_t lba, uint32_t len, bool is_dir) {
        const uint8_t nlen = static_cast<uint8_t>(std::strlen(name));
        uint8_t rlen = static_cast<uint8_t>(33u + nlen + ((33u + nlen) & 1u));
        iso_raw[pos] = rlen;
        iso_raw[pos + 2u] = static_cast<uint8_t>(lba & 0xFFu);
        iso_raw[pos + 3u] = static_cast<uint8_t>((lba >> 8) & 0xFFu);
        iso_raw[pos + 10u] = static_cast<uint8_t>(len & 0xFFu);
        iso_raw[pos + 11u] = static_cast<uint8_t>((len >> 8) & 0xFFu);
        iso_raw[pos + 25u] = is_dir ? 0x02u : 0x00u;
        iso_raw[pos + 32u] = nlen;
        std::memcpy(&iso_raw[pos + 33u], name, nlen);
        pos += rlen;
    };

    const size_t pvd = 16u * 2048u;
    iso_raw[pvd] = 1u;
    std::memcpy(&iso_raw[pvd + 1u], "CD001", 5u);
    std::memcpy(&iso_raw[pvd + 40u], "P5PSP_RETAIL_TEST               ", 32u);
    iso_raw[pvd + 80u] = static_cast<uint8_t>(kTotalSectors);
    iso_raw[pvd + 156u] = 34u;
    iso_raw[pvd + 158u] = 18u;
    iso_raw[pvd + 167u] = 0x08u;
    iso_raw[pvd + 181u] = 0x02u;

    size_t pos18 = 18u * 2048u;
    write_rec(pos18, "PSP_GAME", 19u, 2048u, true);
    size_t pos19 = 19u * 2048u;
    write_rec(pos19, "INSDIR", 20u, 2048u, true);

    // Build synthetic 0x90 + 256 = 0x190 byte PGD file at sector 21
    KirkEngine kirk;
    const uint8_t vkey[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const uint8_t hkey[16] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0, 0x0F};
    const uint8_t dkey[16] = {0xAA, 0xBB, 0xCC, 0xDD, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00, 0xFE, 0xED};
    const uint8_t dnas2[16] = {0xED, 0xE2, 0x5D, 0x2D, 0xBB, 0xF8, 0x12, 0xE5, 0x3C, 0x5C, 0x59, 0x32, 0xFA, 0xE3, 0xE2, 0x43};
    uint8_t pgd_file[0x90u + 256u]{};
    pgd_file[0] = 0u; pgd_file[1] = 'P'; pgd_file[2] = 'G'; pgd_file[3] = 'D';
    pgd_file[4] = 1u; pgd_file[8] = 1u;
    std::memcpy(pgd_file + 0x10u, hkey, 16u);
    uint8_t desc[0x30]{};
    std::memcpy(desc, dkey, 16u);
    const uint32_t dsz = 256u, bsz = 128u, doff = 0x90u;
    std::memcpy(desc + 0x14u, &dsz, 4u);
    std::memcpy(desc + 0x18u, &bsz, 4u);
    std::memcpy(desc + 0x1Cu, &doff, 4u);
    kirk.amctrl_bbcipher_crypt(hkey, vkey, 0u, desc, pgd_file + 0x30u, sizeof(desc));
    kirk.amctrl_bbmac_compute(pgd_file, 0x70u, vkey, pgd_file + 0x70u);
    kirk.amctrl_bbmac_compute(pgd_file, 0x80u, dnas2, pgd_file + 0x80u);
    uint8_t pgd_plain[256]{};
    const uint32_t kPgdMagicWord = 0x13572468u;
    std::memcpy(pgd_plain, &kPgdMagicWord, 4u);
    kirk.amctrl_bbcipher_crypt(dkey, vkey, 0u, pgd_plain, pgd_file + 0x90u, sizeof(pgd_plain));

    size_t pos20 = 20u * 2048u;
    write_rec(pos20, "TEST.PGD;1", 21u, static_cast<uint32_t>(sizeof(pgd_file)), false);
    std::memcpy(&iso_raw[21u * 2048u], pgd_file, sizeof(pgd_file));

    const uint32_t kSector22Word = 0xCAFEBABEu;
    std::memcpy(&iso_raw[22u * 2048u], &kSector22Word, 4u);

    IsoImage iso;
    P5_EXPECT_TRUE(iso.open(p5psp::core::make_memory_disc_stream(iso_raw.data(), iso_raw.size())));

    // 2. Build a minimal PSP ELF that imports ThreadManForUser, sceGe_user, IoFileMgrForUser, LoadExecForUser:
    //    - Verifies $k0 != 0 by storing/loading 0($k0) -> result[0]
    //    - Creates sema (init=0, max=4), polls it -> result[1] (must be 0x800201AD SEMA_ZERO)
    //    - Registers GE finish callback that calls sceKernelSignalSema(sema_uid, 1) and writes finish_id -> result[2]
    //    - Enqueues GE list with FRAMEBUF_PTR=0x000000 (VRAM-relative!) + FINISH(0x42) + END
    //    - Polls sema again -> result[3] (must be 0 because finish_func fired!)
    //    - Opens `umd0:`, seeks to sector 22, reads 1 sector -> result[4] (must be 0xCAFEBABE!)
    //    - Opens `disc0:/PSP_GAME/INSDIR/TEST.PGD` with flags=0x40000001 (PSP_O_ENCRYPT|RDONLY), reads -> result[5] (0x13572468!)
    constexpr uint32_t kBase = 0x08900000u;
    constexpr uint32_t kResAddr = 0x08910000u;
    constexpr uint32_t kGeListAddr = 0x08910200u;
    constexpr uint32_t kModOff = 0x0200u;
    constexpr uint32_t kStubHdrOff = 0x0240u;
    constexpr uint32_t kNamesOff = 0x02E0u;
    constexpr uint32_t kNidOff = 0x0360u;
    constexpr uint32_t kStubsOff = 0x0400u;
    constexpr uint32_t kFinishCbOff = 0x0180u;

    std::vector<uint8_t> seg(0x0500u, 0u);
    std::memcpy(&seg[kModOff + 4u], "RetailHleTest", 14u);
    write_le32_at(seg, kModOff + 0x2Cu, kBase + kStubHdrOff);
    write_le32_at(seg, kModOff + 0x30u, kBase + kStubHdrOff + 80u);  // 4 libs * 20 bytes

    // Lib names
    std::memcpy(&seg[kNamesOff + 0x00u], "ThreadManForUser", 17u);
    std::memcpy(&seg[kNamesOff + 0x18u], "sceGe_user", 11u);
    std::memcpy(&seg[kNamesOff + 0x28u], "IoFileMgrForUser", 17u);
    std::memcpy(&seg[kNamesOff + 0x40u], "LoadExecForUser", 16u);

    auto write_lib = [&](uint32_t idx, uint32_t name_off, uint32_t nid_off, uint32_t stub_off, uint16_t cnt) {
        const uint32_t h = kStubHdrOff + idx * 20u;
        write_le32_at(seg, h + 0u, kBase + name_off);
        seg[h + 8u] = 5u;
        write_le16_at(seg, h + 10u, cnt);
        write_le32_at(seg, h + 12u, kBase + nid_off);
        write_le32_at(seg, h + 16u, kBase + stub_off);
    };
    // ThreadMan (3): CreateSema(0xD6DA4BA1), SignalSema(0x3F53E640), PollSema(0x58B1F937)
    write_lib(0u, kNamesOff + 0x00u, kNidOff + 0x00u, kStubsOff + 0x00u, 3u);
    write_le32_at(seg, kNidOff + 0x00u, 0xD6DA4BA1u);
    write_le32_at(seg, kNidOff + 0x04u, 0x3F53E640u);
    write_le32_at(seg, kNidOff + 0x08u, 0x58B1F937u);
    // sceGe_user (2): SetCallback(0xA4FC06A4), ListEnQueue(0xAB49E76A)
    write_lib(1u, kNamesOff + 0x18u, kNidOff + 0x10u, kStubsOff + 0x18u, 2u);
    write_le32_at(seg, kNidOff + 0x10u, 0xA4FC06A4u);
    write_le32_at(seg, kNidOff + 0x14u, 0xAB49E76Au);
    // IoFileMgr (3): Open(0x109F50BC), Lseek32(0x68963324), Read(0x6A638D83)
    write_lib(2u, kNamesOff + 0x28u, kNidOff + 0x20u, kStubsOff + 0x28u, 3u);
    write_le32_at(seg, kNidOff + 0x20u, 0x109F50BCu);
    write_le32_at(seg, kNidOff + 0x24u, 0x68963324u);
    write_le32_at(seg, kNidOff + 0x28u, 0x6A638D83u);
    // LoadExec (1): ExitGame(0x05572A5F)
    write_lib(3u, kNamesOff + 0x40u, kNidOff + 0x30u, kStubsOff + 0x40u, 1u);
    write_le32_at(seg, kNidOff + 0x30u, 0x05572A5Fu);

    const uint32_t st_create_sema = kBase + kStubsOff + 0x00u;
    const uint32_t st_signal_sema = kBase + kStubsOff + 0x08u;
    const uint32_t st_poll_sema = kBase + kStubsOff + 0x10u;
    const uint32_t st_ge_setcb = kBase + kStubsOff + 0x18u;
    const uint32_t st_ge_enq = kBase + kStubsOff + 0x20u;
    const uint32_t st_io_open = kBase + kStubsOff + 0x28u;
    const uint32_t st_io_lseek32 = kBase + kStubsOff + 0x30u;
    const uint32_t st_io_read = kBase + kStubsOff + 0x38u;
    const uint32_t st_exit = kBase + kStubsOff + 0x40u;

    auto jal_to = [](uint32_t va) -> uint32_t { return 0x0C000000u | ((va >> 2) & 0x03FFFFFFu); };

    // Guest GE finish_func at kBase + kFinishCbOff: (a0=finish_id, a1=sema_uid)
    //   stores finish_id to kResAddr+8, calls SignalSema(a1, 1), returns!
    uint32_t fpc = kFinishCbOff;
    auto femit = [&](uint32_t w) { write_le32_at(seg, fpc, w); fpc += 4u; };
    femit(0x27BDFFF0u);             // addiu $sp, $sp, -16
    femit(0xAFBF0000u);             // sw    $ra, 0($sp)
    femit(0x3C080891u);             // lui   $t0, 0x0891
    femit(0xAD040008u);             // sw    $a0, 8($t0)       -> result[2] = finish_id
    femit(0x00A02025u);             // move  $a0, $a1          -> sema_uid
    femit(jal_to(st_signal_sema));  // jal   sceKernelSignalSema(sema_uid, 1)
    femit(0x24050001u);             // addiu $a1, $zero, 1
    femit(0x8FBF0000u);             // lw    $ra, 0($sp)
    femit(0x03E00008u);             // jr    $ra
    femit(0x27BD0010u);             // addiu $sp, $sp, 16

    // Main program at kBase + 0:
    uint32_t pc = 0u;
    auto emit = [&](uint32_t w) { write_le32_at(seg, pc, w); pc += 4u; };
    emit(0x3C100891u);               // lui   $s0, 0x0891       ($s0 = kResAddr)
    // Check $k0 ($26) TLS write/read -> result[0] = 0x1234
    emit(0x34081234u);               // ori   $t0, $zero, 0x1234
    emit(0xAF480000u);               // sw    $t0, 0($k0)
    emit(0x8F490000u);               // lw    $t1, 0($k0)
    emit(0xAE090000u);               // sw    $t1, 0($s0)       -> result[0]
    // CreateSema(name=0, attr=0, init=0, max=4, opt=0) -> $s1 = sema_uid
    emit(0x00002025u);               // move  $a0, $zero
    emit(0x00002825u);               // move  $a1, $zero
    emit(0x00003025u);               // move  $a2, $zero
    emit(jal_to(st_create_sema));
    emit(0x24070004u);               // addiu $a3, $zero, 4
    emit(0x00408825u);               // move  $s1, $v0
    // PollSema($s1, 1) -> result[1] = 0x800201AD
    emit(0x02202025u);               // move  $a0, $s1
    emit(jal_to(st_poll_sema));
    emit(0x24050001u);               // addiu $a1, $zero, 1
    emit(0xAE020004u);               // sw    $v0, 4($s0)       -> result[1]
    // Fill cb struct at kCbStructAddr: finish_func = kBase + kFinishCbOff, finish_arg = $s1
    emit(0x3C080890u);               // lui   $t0, 0x0890
    emit(0x35080000u | kFinishCbOff);// ori   $t0, $t0, kFinishCbOff
    emit(0xAE080108u);               // sw    $t0, 0x108($s0)   (cb.finish_func)
    emit(0xAE11010Cu);               // sw    $s1, 0x10C($s0)   (cb.finish_arg = sema_uid)
    emit(jal_to(st_ge_setcb));
    emit(0x26040100u);               // addiu $a0, $s0, 0x100   (kCbStructAddr)
    emit(0x00403025u);               // move  $a2, $v0          (cbid)
    // EnQueue GE list at kGeListAddr (a0=kGeListAddr, a1=0, a2=cbid, a3=0)
    emit(0x26040200u);               // addiu $a0, $s0, 0x200
    emit(0x00002825u);               // move  $a1, $zero
    emit(jal_to(st_ge_enq));
    emit(0x00003825u);               // move  $a3, $zero
    // PollSema($s1, 1) -> result[3] = 0 (signaled by finish_func!)
    emit(0x02202025u);               // move  $a0, $s1
    emit(jal_to(st_poll_sema));
    emit(0x24050001u);               // addiu $a1, $zero, 1
    emit(0xAE02000Cu);               // sw    $v0, 12($s0)      -> result[3]
    // Open "umd0:" at kResAddr + 0x300, seek sector 22, read 1 sector -> kReadBufAddr -> result[4]
    emit(0x26040300u);               // addiu $a0, $s0, 0x300
    emit(0x24050001u);               // addiu $a1, $zero, 1
    emit(jal_to(st_io_open));
    emit(0x00003025u);               // move  $a2, $zero
    emit(0x00409025u);               // move  $s2, $v0          (fd)
    emit(0x02402025u);               // move  $a0, $s2
    emit(0x24050016u);               // addiu $a1, $zero, 22    (sector 22!)
    emit(jal_to(st_io_lseek32));
    emit(0x00003025u);               // move  $a2, $zero        (SEEK_SET)
    emit(0x02402025u);               // move  $a0, $s2
    emit(0x26051000u);               // addiu $a1, $s0, 0x1000  (kReadBufAddr)
    emit(jal_to(st_io_read));
    emit(0x24060001u);               // addiu $a2, $zero, 1     (1 sector = 2048 bytes!)
    emit(0x8E081000u);               // lw    $t0, 0x1000($s0)
    emit(0xAE080010u);               // sw    $t0, 16($s0)      -> result[4] = 0xCAFEBABE
    // Open "disc0:/PSP_GAME/INSDIR/TEST.PGD" at kResAddr + 0x320 with flags = 0x40000001
    emit(0x26040320u);               // addiu $a0, $s0, 0x320
    emit(0x3C054000u);               // lui   $a1, 0x4000
    emit(0x34A50001u);               // ori   $a1, $a1, 1       (PSP_O_ENCRYPT | RDONLY)
    emit(jal_to(st_io_open));
    emit(0x00003025u);               // move  $a2, $zero
    emit(0x00402025u);               // move  $a0, $v0
    emit(0x26051000u);               // addiu $a1, $s0, 0x1000
    emit(jal_to(st_io_read));
    emit(0x24060010u);               // addiu $a2, $zero, 16
    emit(0x8E081000u);               // lw    $t0, 0x1000($s0)
    emit(0xAE080014u);               // sw    $t0, 20($s0)      -> result[5] = 0x13572468
    // Exit cleanly
    emit(jal_to(st_exit));
    emit(0x00000000u);

    // Build ELF wrapper
    const uint32_t seg_off = 52u + 32u;
    std::vector<uint8_t> elf;
    push_le32(elf, 0x464C457Fu);
    elf.push_back(1u); elf.push_back(1u); elf.push_back(1u);
    for (int i = 0; i < 9; ++i) elf.push_back(0u);
    push_le16(elf, 2u); push_le16(elf, 8u); push_le32(elf, 1u);
    push_le32(elf, kBase); push_le32(elf, 52u); push_le32(elf, 0u); push_le32(elf, 0x10A23001u);
    push_le16(elf, 52u); push_le16(elf, 32u); push_le16(elf, 1u);
    push_le16(elf, 40u); push_le16(elf, 0u); push_le16(elf, 0u);
    push_le32(elf, 1u); push_le32(elf, seg_off); push_le32(elf, kBase);
    push_le32(elf, kBase + kModOff); push_le32(elf, static_cast<uint32_t>(seg.size()));
    push_le32(elf, static_cast<uint32_t>(seg.size())); push_le32(elf, 7u); push_le32(elf, 16u);
    elf.insert(elf.end(), seg.begin(), seg.end());

    PspMemory mem;
    const auto info = p5psp::core::load_psp_elf(elf.data(), elf.size(), mem);
    P5_EXPECT_TRUE(info.status == ElfLoadStatus::Ok);

    // Pre-populate strings and GE display list (FRAMEBUF_PTR=0x000000, WIDTH=512, FINISH(0x42), END)
    const char* s_umd = "umd0:";
    const char* s_pgd = "disc0:/PSP_GAME/INSDIR/TEST.PGD";
    for (size_t i = 0u; i <= std::strlen(s_umd); ++i) mem.write8(kResAddr + 0x300u + static_cast<uint32_t>(i), static_cast<uint8_t>(s_umd[i]));
    for (size_t i = 0u; i <= std::strlen(s_pgd); ++i) mem.write8(kResAddr + 0x320u + static_cast<uint32_t>(i), static_cast<uint8_t>(s_pgd[i]));
    mem.write32(kGeListAddr + 0x00u, 0x9C000000u);  // FRAMEBUF_PTR = 0x000000 (VRAM-relative!)
    mem.write32(kGeListAddr + 0x04u, 0x9D000200u);  // FRAMEBUF_WIDTH = 512, high byte = 0x00 (must stay in 0x04000000!)
    mem.write32(kGeListAddr + 0x08u, 0x0F000042u);  // FINISH id=0x42
    mem.write32(kGeListAddr + 0x0Cu, 0x0C000000u);  // END

    AllegrexCpu cpu(mem);
    PspHleKernel hle;
    hle.set_disc_image(&iso);
    P5_EXPECT_TRUE(hle.start_program(mem, cpu, info, "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN"));
    P5_EXPECT_TRUE(!hle.run_frame(mem, cpu));
    P5_EXPECT_TRUE(hle.exit_requested() && !hle.cpu_halted());
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);
    P5_EXPECT_EQ(hle.unresolved_nid_count(), 0u);
    P5_EXPECT_EQ(hle.ge().framebuf_ptr(), 0x04000000u);

    P5_EXPECT_EQ(mem.read32(kResAddr + 0x00u), 0x1234u);       // $k0 TLS verified
    P5_EXPECT_EQ(mem.read32(kResAddr + 0x04u), 0x800201ADu);   // PollSema -> SEMA_ZERO before GE finish
    P5_EXPECT_EQ(mem.read32(kResAddr + 0x08u), 0x42u);         // GE finish_func received exact finish_id 0x42
    P5_EXPECT_EQ(mem.read32(kResAddr + 0x0Cu), 0u);            // PollSema -> 0 after finish_func signaled!
    P5_EXPECT_EQ(mem.read32(kResAddr + 0x10u), kSector22Word); // umd0: sector 22 read
    P5_EXPECT_EQ(mem.read32(kResAddr + 0x14u), kPgdMagicWord); // PGD transparent decryption verified!
}

P5_TEST(ge_textured_clut_blend_trx_and_3d_zbuffer) {
    PspMemory mem;
    PspGe ge;

    auto ge_cmd = [](uint8_t cmd, uint32_t arg) -> uint32_t {
        return (static_cast<uint32_t>(cmd) << 24) | (arg & 0x00FFFFFFu);
    };
    auto ge_f24 = [](float f) -> uint32_t {
        return std::bit_cast<uint32_t>(f) >> 8;
    };

    // 1. Build a 32x8 swizzled T4 (4-bit CLUT) texture at 0x08900000 (1 tile = 16x8 bytes = 128 bytes):
    //    Left half (tx 0..15) = index 1 (opaque red 0xFF0000FF),
    //    Right half (tx 16..31) = index 2 (50% green 0x8000FF00),
    //    Row 0 col 0 (tx=0,ty=0) = index 0 (transparent 0x00000000 -> rejected by ALPHA_TEST GREATER 0).
    constexpr uint32_t kTexAddr = 0x08900000u;
    constexpr uint32_t kClutAddr = 0x08901000u;
    constexpr uint32_t kVert2dAddr = 0x08902000u;
    constexpr uint32_t kVert3dAddr = 0x08903000u;
    constexpr uint32_t kListAddr = 0x08904000u;

    mem.write32(kClutAddr + 0u, 0x00000000u);  // idx 0: transparent
    mem.write32(kClutAddr + 4u, 0xFF0000FFu);  // idx 1: opaque red (ABGR)
    mem.write32(kClutAddr + 8u, 0x8000FF00u);  // idx 2: ~50% alpha green (ABGR)

    // Swizzled 32x8 T4: row_bytes = 32*4/8 = 16 bytes -> 1 tile (16 bytes x 8 rows = 128 bytes).
    for (uint32_t y = 0u; y < 8u; ++y) {
        for (uint32_t bx = 0u; bx < 16u; ++bx) {
            const uint8_t val = (bx < 8u) ? 0x11u : 0x22u;
            mem.write8(kTexAddr + y * 16u + bx, val);
        }
    }
    // Set pixel (0,0) low nibble to 0 (transparent), pixel (1,0) high nibble stays 1 (red).
    mem.write8(kTexAddr + 0u, 0x10u);

    // 2D textured TRIANGLE_FAN quad [0..32) x [0..8) with VTYPE = 0x800102 (2D, u16 UV, s16 XYZ, no col).
    struct V2D { uint16_t u, v; int16_t x, y, z, pad; };
    const V2D quad[4] = {
        {0u,  0u,  0,  0, 0, 0},
        {32u, 0u,  32, 0, 0, 0},
        {32u, 8u,  32, 8, 0, 0},
        {0u,  8u,  0,  8, 0, 0},
    };
    for (uint32_t i = 0u; i < 4u; ++i) {
        const uint32_t a = kVert2dAddr + i * 10u;  // 2*u16 + 3*s16 = 10 bytes (2-byte aligned)
        mem.write16(a + 0u, quad[i].u);
        mem.write16(a + 2u, quad[i].v);
        mem.write16(a + 4u, static_cast<uint16_t>(quad[i].x));
        mem.write16(a + 6u, static_cast<uint16_t>(quad[i].y));
        mem.write16(a + 8u, static_cast<uint16_t>(quad[i].z));
    }

    // Clear framebuffer 0x04000000 (RGBA8888, 512 stride) to solid blue 0xFFFF0000 and full Z-buffer 0x04088000 to 0xFFFF.
    for (uint32_t y = 0u; y < 272u; ++y) {
        for (uint32_t x = 0u; x < 480u; ++x) {
            if (x < 128u && y < 64u) {
                mem.write32(0x04000000u + (y * 512u + x) * 4u, 0xFFFF0000u);
            }
            mem.write16(0x04088000u + (y * 512u + x) * 2u, 0xFFFFu);
        }
    }

    // 2. Build two overlapping 3D triangles (VTYPE = 0x00019C: 3D, col=RGBA8888, pos=f32)
    //    Triangle A (drawn FIRST, closer: z = -0.5 -> NDC z=-0.5, bright cyan 0xFFFFFF00)
    //    Triangle B (drawn SECOND, farther: z = +0.5 -> NDC z=+0.5, bright yellow 0xFF00FFFF)
    //    With ZTEST = LESS (func=4), Triangle A must stay visible in front of Triangle B!
    auto write_v3d = [&](uint32_t idx, uint32_t abgr, float x, float y, float z) {
        const uint32_t a = kVert3dAddr + idx * 16u;
        mem.write32(a + 0u, abgr);
        mem.write32(a + 4u, std::bit_cast<uint32_t>(x));
        mem.write32(a + 8u, std::bit_cast<uint32_t>(y));
        mem.write32(a + 12u, std::bit_cast<uint32_t>(z));
    };
    // CW in NDC Y-up (which projects to CW in screen Y-down with vp_yscale = -136):
    // Center of screen is (240, 136). Place both triangles covering (240, 136).
    write_v3d(0u, 0xFFFFFF00u, -0.2f, -0.2f, -0.5f);
    write_v3d(1u, 0xFFFFFF00u, -0.2f,  0.2f, -0.5f);
    write_v3d(2u, 0xFFFFFF00u,  0.2f,  0.2f, -0.5f);

    write_v3d(3u, 0xFF00FFFFu, -0.2f, -0.2f,  0.5f);
    write_v3d(4u, 0xFF00FFFFu, -0.2f,  0.2f,  0.5f);
    write_v3d(5u, 0xFF00FFFFu,  0.2f,  0.2f,  0.5f);

    std::vector<uint32_t> cmds;
    cmds.push_back(ge_cmd(0xD2u, 3u));                // PIXEL_MODE = RGBA8888
    cmds.push_back(ge_cmd(0x9Cu, 0x000000u));         // FB = 0x04000000
    cmds.push_back(ge_cmd(0x9Du, 512u));
    cmds.push_back(ge_cmd(0x9Eu, 0x088000u));         // ZB = 0x04088000
    cmds.push_back(ge_cmd(0x9Fu, 512u));
    // Setup swizzled T4 CLUT + MODULATE RGBA + ALPHA_TEST (GREATER 0) + ALPHA_BLEND (SRC_ALPHA, 1-SRC_ALPHA)
    cmds.push_back(ge_cmd(0x1Eu, 1u));                // TEXTURE_ENABLE = 1
    cmds.push_back(ge_cmd(0x21u, 1u));                // ALPHA_BLEND_ENABLE = 1
    cmds.push_back(ge_cmd(0x22u, 1u));                // ALPHA_TEST_ENABLE = 1
    cmds.push_back(ge_cmd(0xDBu, 0xFF0006u));         // ALPHATEST: func=6 GREATER, ref=0, mask=0xFF
    cmds.push_back(ge_cmd(0xDFu, 0x000032u));         // ALPHABLEND: ADD, src=SRC_ALPHA, dst=INV_SRC_ALPHA
    cmds.push_back(ge_cmd(0xC9u, 0x000100u));         // TEXFUNC: MODULATE + RGBA
    cmds.push_back(ge_cmd(0xC7u, 0x000101u));         // TEXWRAP: CLAMP U/V
    cmds.push_back(ge_cmd(0xC5u, 0x000F03u));         // CLUTFORMAT: RGBA8888, mask=0x0F
    cmds.push_back(ge_cmd(0xB1u, (kClutAddr >> 8) & 0xFF0000u));
    cmds.push_back(ge_cmd(0xB0u, kClutAddr & 0xFFFFFFu));
    cmds.push_back(ge_cmd(0xC4u, 2u));                // LOADCLUT: 2 blocks (64 bytes = 16 colors)
    cmds.push_back(ge_cmd(0xC2u, 1u));                // TEXMODE: swizzled=1
    cmds.push_back(ge_cmd(0xC3u, 4u));                // TEXFORMAT: T4
    cmds.push_back(ge_cmd(0xA8u, ((kTexAddr >> 8) & 0xFF0000u) | 32u));
    cmds.push_back(ge_cmd(0xA0u, kTexAddr & 0xFFFFFFu));
    cmds.push_back(ge_cmd(0xB8u, 0x000305u));         // TEXSIZE0: w=32 (1<<5), h=8 (1<<3)
    cmds.push_back(ge_cmd(0x55u, 0xFFFFFFu));         // MATERIAL_AMBIENT RGB = white
    cmds.push_back(ge_cmd(0x58u, 0x0000FFu));         // MATERIAL_AMBIENT A = 0xFF
    cmds.push_back(ge_cmd(0x12u, 0x800102u));         // VTYPE: 2D, u16 UV, s16 pos
    cmds.push_back(ge_cmd(0x10u, (kVert2dAddr >> 8) & 0xFF0000u));
    cmds.push_back(ge_cmd(0x01u, kVert2dAddr & 0xFFFFFFu));
    cmds.push_back(ge_cmd(0x04u, (5u << 16) | 4u));   // PRIM: TRIANGLE_FAN (4 verts)

    // TRXKICK copy [0..32)x[0..8) from (0,0) to (64,0) inside 0x04000000 (32-bit pixels)
    cmds.push_back(ge_cmd(0xB3u, 0x040000u | 512u));
    cmds.push_back(ge_cmd(0xB2u, 0x000000u));
    cmds.push_back(ge_cmd(0xB5u, 0x040000u | 512u));
    cmds.push_back(ge_cmd(0xB4u, 0x000000u));
    cmds.push_back(ge_cmd(0xEBu, 0u));                // src (0, 0)
    cmds.push_back(ge_cmd(0xECu, 64u));               // dst (64, 0)
    cmds.push_back(ge_cmd(0xEEu, (7u << 10) | 31u));  // size 32x8
    cmds.push_back(ge_cmd(0xEAu, 1u));                // TRXKICK bpp=4

    // 3D Z-buffered triangles with identity World/View/Proj, ZTEST = LESS (4), CULL = CCW (0x9B=1 keeps CW front face)
    cmds.push_back(ge_cmd(0x1Eu, 0u));                // TEXTURE_ENABLE = 0
    cmds.push_back(ge_cmd(0x21u, 0u));                // ALPHA_BLEND_ENABLE = 0
    cmds.push_back(ge_cmd(0x22u, 0u));                // ALPHA_TEST_ENABLE = 0
    cmds.push_back(ge_cmd(0x23u, 1u));                // ZTEST_ENABLE = 1
    cmds.push_back(ge_cmd(0xDEu, 4u));                // ZTEST = LESS
    cmds.push_back(ge_cmd(0x1Du, 1u));                // CULL_FACE_ENABLE = 1
    cmds.push_back(ge_cmd(0x9Bu, 1u));                // GE_CMD_CULL = 1 (cull CCW, keep CW in screen space)
    cmds.push_back(ge_cmd(0x42u, ge_f24(240.0f)));    // VP XSCALE
    cmds.push_back(ge_cmd(0x43u, ge_f24(-136.0f)));   // VP YSCALE
    cmds.push_back(ge_cmd(0x44u, ge_f24(32767.5f)));  // VP ZSCALE
    cmds.push_back(ge_cmd(0x45u, ge_f24(2048.0f)));   // VP XCENTER
    cmds.push_back(ge_cmd(0x46u, ge_f24(2048.0f)));   // VP YCENTER
    cmds.push_back(ge_cmd(0x47u, ge_f24(32767.5f)));  // VP ZCENTER
    cmds.push_back(ge_cmd(0x4Cu, 1808u << 4));        // OFFSET_X = 1808
    cmds.push_back(ge_cmd(0x4Du, 1912u << 4));        // OFFSET_Y = 1912
    cmds.push_back(ge_cmd(0x12u, 0x00019Cu));         // VTYPE: 3D, col=8888, pos=f32
    cmds.push_back(ge_cmd(0x10u, (kVert3dAddr >> 8) & 0xFF0000u));
    cmds.push_back(ge_cmd(0x01u, kVert3dAddr & 0xFFFFFFu));
    cmds.push_back(ge_cmd(0x04u, (3u << 16) | 6u));   // PRIM: TRIANGLES (2 triangles)
    cmds.push_back(ge_cmd(0x0Fu, 0u));                // FINISH
    cmds.push_back(ge_cmd(0x0Cu, 0u));                // END

    for (size_t i = 0u; i < cmds.size(); ++i) {
        mem.write32(kListAddr + static_cast<uint32_t>(i) * 4u, cmds[i]);
    }
    (void)ge.execute_list(mem, kListAddr);
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);

    // Pixel (0,0) had alpha=0 -> rejected by ALPHA_TEST, background blue 0xFFFF0000 preserved!
    P5_EXPECT_EQ(mem.read32(0x04000000u + 0u), 0xFFFF0000u);
    // Pixel (1,0) and (5,4) sampled swizzled T4 index 1 -> opaque red 0xFF0000FF!
    P5_EXPECT_EQ(mem.read32(0x04000000u + 1u * 4u), 0xFF0000FFu);
    P5_EXPECT_EQ(mem.read32(0x04000000u + (4u * 512u + 5u) * 4u), 0xFF0000FFu);
    // Pixel (20,4) sampled swizzled T4 index 2 (50% green 0x8000FF00) blended over blue (0xFFFF0000) ->
    // R=0, G≈128, B≈127! Also check diagonal pixel (20,5) isn't double-blended!
    const uint32_t blend_px = mem.read32(0x04000000u + (4u * 512u + 20u) * 4u);
    P5_EXPECT_EQ(blend_px & 0xFFu, 0u);
    P5_EXPECT_TRUE(((blend_px >> 8) & 0xFFu) >= 125u && ((blend_px >> 8) & 0xFFu) <= 131u);
    P5_EXPECT_TRUE(((blend_px >> 16) & 0xFFu) >= 124u && ((blend_px >> 16) & 0xFFu) <= 130u);

    // TRXKICK copied (1,0) red to (65,0) and (0,0) blue to (64,0)!
    P5_EXPECT_EQ(mem.read32(0x04000000u + 64u * 4u), 0xFFFF0000u);
    P5_EXPECT_EQ(mem.read32(0x04000000u + 65u * 4u), 0xFF0000FFu);

    // 3D Z-buffer test at (220, 126) inside the upper-left triangle [(-0.2,-0.2), (-0.2,0.2), (0.2,0.2)]:
    // Closer cyan triangle (z=-0.5 -> z16≈16384) must win over farther yellow triangle (z=+0.5 -> z16≈49151)!
    P5_EXPECT_EQ(mem.read32(0x04000000u + (126u * 512u + 220u) * 4u), 0xFFFFFF00u);
    const uint16_t z_val = mem.read16(0x04088000u + (126u * 512u + 220u) * 2u);
    P5_EXPECT_TRUE(z_val > 16000u && z_val < 17000u);
}

P5_TEST(sas_core_vag_pcm_adsr_and_bilinear_swar) {
    using p5psp::audio::PspSasEngine;
    PspMemory mem;
    PspSasEngine sas;
    sas.reset();
    sas.init(256u, 32u, 0u, 44100u);

    // 1. Place two 16-byte Sony VAG ADPCM blocks at 0x08900000:
    //    Block 0 (flags=0x00, filter=0, shift=2 -> scale << 10): nibbles +4 -> +4096.
    //    Block 1 (flags=0x01, end-of-sample, filter=0, shift=2): nibbles -3 -> -3072.
    constexpr uint32_t kVagAddr = 0x08900000u;
    constexpr uint32_t kOutAddr = 0x08902000u;
    mem.write8(kVagAddr + 0u, 0x02u);  // filter=0, shift=2
    mem.write8(kVagAddr + 1u, 0x00u);  // flags=0
    for (uint32_t i = 2u; i < 16u; ++i) {
        mem.write8(kVagAddr + i, 0x44u);  // low=+4, high=+4
    }
    mem.write8(kVagAddr + 16u, 0x02u);  // filter=0, shift=2
    mem.write8(kVagAddr + 17u, 0x01u);  // flags=END
    for (uint32_t i = 2u; i < 16u; ++i) {
        mem.write8(kVagAddr + 16u + i, 0xDDu);  // low=-3, high=-3
    }

    // Regression check: even when loop_mode=1 (as Naruto passes for all VAG voices),
    // a one-shot VAG stream ending with flags=0x01 (no LOOP_REPEAT bit 0x02) must NOT loop!
    sas.set_voice_vag(0u, kVagAddr, 32u, 1u);
    sas.set_pitch(0u, 0x1000u);
    // Regression check: sl_code=15 (adsr1=0x00FF) must not overflow 32-bit envelope math to 0!
    sas.set_simple_adsr(0u, 0x00FFu, 0x0000u);
    sas.set_volume(0u, 0x1000, 0x0400, 0, 0);
    sas.key_on(0u);

    sas.render(mem, kOutAddr, false, 0, 0);
    P5_EXPECT_EQ(sas.samples_rendered(), 256u);

    // Sample 4 (inside Block 0, +4096): L≈4096, R≈1024 -> L > R > 0.
    const int16_t s4_l = static_cast<int16_t>(mem.read16(kOutAddr + 4u * 4u + 0u));
    const int16_t s4_r = static_cast<int16_t>(mem.read16(kOutAddr + 4u * 4u + 2u));
    P5_EXPECT_TRUE(s4_l > 3500 && s4_l <= 4200);
    P5_EXPECT_TRUE(s4_r > 850 && s4_r < s4_l);

    // Sample 32 (inside Block 1, -3072): negative PCM!
    const int16_t s32_l = static_cast<int16_t>(mem.read16(kOutAddr + 32u * 4u + 0u));
    P5_EXPECT_TRUE(s32_l < -2500);

    // Sample 80 (past the 56-sample one-shot VAG): must be silent (0) and voice 0 ended!
    const int16_t s80_l = static_cast<int16_t>(mem.read16(kOutAddr + 80u * 4u + 0u));
    P5_EXPECT_EQ(s80_l, 0);
    P5_EXPECT_EQ(sas.end_flags() & 1u, 1u);

    // True looping VAG (block 0 flags=0x06 LOOP_START|LOOP_REPEAT, block 1 flags=0x03 LOOP_END|LOOP_REPEAT)
    // with loop_mode=1 must continue looping past 56 samples (end_flags bit 2 stays 0)!
    constexpr uint32_t kLoopVagAddr = 0x08901000u;
    mem.write8(kLoopVagAddr + 0u, 0x02u);
    mem.write8(kLoopVagAddr + 1u, 0x06u);  // LOOP_START | LOOP_REPEAT
    for (uint32_t i = 2u; i < 16u; ++i) mem.write8(kLoopVagAddr + i, 0x22u);
    mem.write8(kLoopVagAddr + 16u, 0x02u);
    mem.write8(kLoopVagAddr + 17u, 0x03u);  // LOOP_END | LOOP_REPEAT
    for (uint32_t i = 2u; i < 16u; ++i) mem.write8(kLoopVagAddr + 16u + i, 0x22u);
    sas.set_voice_vag(2u, kLoopVagAddr, 32u, 1u);
    sas.set_pitch(2u, 0x1000u);
    sas.set_simple_adsr(2u, 0x00FFu, 0x0000u);
    sas.set_volume(2u, 0x1000, 0x1000, 0, 0);
    sas.key_on(2u);
    sas.render(mem, kOutAddr, false, 0, 0);
    P5_EXPECT_EQ(sas.end_flags() & 4u, 0u);
    P5_EXPECT_TRUE(static_cast<int16_t>(mem.read16(kOutAddr + 120u * 4u)) > 1000);
    sas.key_off(2u);
    sas.render(mem, kOutAddr, false, 0, 0);
    P5_EXPECT_EQ(sas.end_flags() & 4u, 4u);

    // 2. Verify PCM voice + __sceSasCoreWithMix mixes onto pre-existing PCM cleanly.
    constexpr uint32_t kPcmAddr = 0x08904000u;
    for (uint32_t i = 0u; i < 64u; ++i) {
        mem.write16(kPcmAddr + i * 2u, static_cast<uint16_t>(static_cast<int16_t>(2000)));
    }
    for (uint32_t i = 0u; i < 256u; ++i) {
        mem.write16(kOutAddr + i * 4u + 0u, static_cast<uint16_t>(static_cast<int16_t>(1000)));
        mem.write16(kOutAddr + i * 4u + 2u, static_cast<uint16_t>(static_cast<int16_t>(1000)));
    }
    sas.set_voice_pcm(1u, kPcmAddr, 64u, 0);
    sas.set_pitch(1u, 0x1000u);
    sas.set_simple_adsr(1u, 0x00FFu, 0x0000u);
    sas.set_volume(1u, 0x1000, 0x1000, 0, 0);
    sas.key_on(1u);
    sas.render(mem, kOutAddr, true, 0x1000, 0x1000);
    const int16_t mix_l = static_cast<int16_t>(mem.read16(kOutAddr + 10u * 4u + 0u));
    P5_EXPECT_TRUE(mix_l >= 2950 && mix_l <= 3050);

    // 3. Verify branchless SWAR bilinear mix50 has zero cross-channel borrow across extreme byte boundaries.
    auto mix50 = [](uint32_t a, uint32_t b) noexcept -> uint32_t {
        return ((a | b) - (((a ^ b) & 0xFEFEFEFEu) >> 1)) | 0xFF000000u;
    };
    const uint32_t vals[] = {0xFF000000u, 0xFF010203u, 0xFF7F80FFu, 0xFFFE01FEu, 0xFFFFFFFFu};
    for (uint32_t a : vals) {
        for (uint32_t b : vals) {
            const uint32_t got = mix50(a, b);
            for (unsigned sh = 0u; sh < 24u; sh += 8u) {
                const uint32_t ca = (a >> sh) & 0xFFu;
                const uint32_t cb = (b >> sh) & 0xFFu;
                const uint32_t expected = (ca + cb + 1u) >> 1;
                P5_EXPECT_EQ((got >> sh) & 0xFFu, expected);
            }
            P5_EXPECT_EQ(got >> 24, 0xFFu);
        }
    }
}

P5_TEST(atrac3plus_engine_riff_multi_slot_stream_and_loop) {
    using p5psp::audio::Atrac3pDecoder;
    using p5psp::audio::PspAtracEngine;

    // Build a clean-room RIFF/WAVE ATRAC3+ buffer (WAVEFORMATEXTENSIBLE + fact + smpl + 4 valid frames).
    // A packet starting with bits `0` (start bit=0) + `11` (CH_UNIT_TERMINATOR=3) = 0x60 is a valid
    // silent ATRAC3+ frame per the Sony ATRAC3+ bitstream specification.
    auto make_at3 = [](uint16_t channels, uint16_t block_align, uint32_t num_frames,
                       uint32_t delay_samples, int32_t loop_start, int32_t loop_end) {
        std::vector<uint8_t> buf;
        const uint32_t data_bytes = num_frames * block_align;
        const bool has_loop = (loop_start >= 0 && loop_end > loop_start);
        const uint32_t fmt_sz = 52u;
        const uint32_t fact_sz = 12u;
        const uint32_t smpl_sz = has_loop ? 60u : 0u;
        const uint32_t total_after_riff = 4u + (8u + fmt_sz) + (8u + fact_sz) +
                                          (has_loop ? (8u + smpl_sz) : 0u) + (8u + data_bytes);
        buf.insert(buf.end(), {'R', 'I', 'F', 'F'});
        push_le32(buf, total_after_riff);
        buf.insert(buf.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
        push_le32(buf, fmt_sz);
        push_le16(buf, 0xFFFEu);                  // WAVE_FORMAT_EXTENSIBLE
        push_le16(buf, channels);
        push_le32(buf, 44100u);
        push_le32(buf, 44100u * block_align / 2048u);
        push_le16(buf, block_align);
        push_le16(buf, 0u);
        push_le16(buf, 34u);                      // cbSize
        push_le16(buf, 2048u);                    // validBitsPerSample = samples/frame
        push_le32(buf, channels == 1u ? 4u : 3u); // dwChannelMask
        static constexpr uint8_t kAtrac3pGuid[16] = {
            0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44,
            0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62
        };
        buf.insert(buf.end(), kAtrac3pGuid, kAtrac3pGuid + 16u);
        for (int i = 0; i < 12; ++i) buf.push_back(0u);  // codec config bytes

        buf.insert(buf.end(), {'f', 'a', 'c', 't'});
        push_le32(buf, fact_sz);
        push_le32(buf, num_frames * 2048u - delay_samples);
        push_le32(buf, delay_samples);
        push_le32(buf, delay_samples);

        if (has_loop) {
            buf.insert(buf.end(), {'s', 'm', 'p', 'l'});
            push_le32(buf, smpl_sz);
            for (int i = 0; i < 7; ++i) push_le32(buf, 0u);
            push_le32(buf, 1u);  // numLoops = 1
            push_le32(buf, 0u);
            push_le32(buf, 0u);  // cuePointID
            push_le32(buf, 0u);  // type
            push_le32(buf, static_cast<uint32_t>(loop_start));
            push_le32(buf, static_cast<uint32_t>(loop_end));
            push_le32(buf, 0u);
            push_le32(buf, 0u);
        }

        buf.insert(buf.end(), {'d', 'a', 't', 'a'});
        push_le32(buf, data_bytes);
        for (uint32_t f = 0u; f < num_frames; ++f) {
            buf.push_back(0x60u);  // bit0=0 (valid), bits1..2=3 (CH_UNIT_TERMINATOR)
            for (uint32_t b = 1u; b < block_align; ++b) buf.push_back(0u);
        }
        return buf;
    };

    PspMemory mem;
    PspAtracEngine eng;
    eng.reset();

    // 1. Multi-slot resident stereo + mono allocation & metadata verification.
    const auto bgm = make_at3(2u, 376u, 4u, 2048u, 2048, 6143);
    const auto vox = make_at3(1u, 376u, 2u, 0u, -1, -1);
    constexpr uint32_t kBgmVA = 0x08910000u;
    constexpr uint32_t kVoxVA = 0x08920000u;
    constexpr uint32_t kOutVA = 0x08930000u;
    std::memcpy(mem.translate(kBgmVA, bgm.size()), bgm.data(), bgm.size());
    std::memcpy(mem.translate(kVoxVA, vox.size()), vox.data(), vox.size());

    const int32_t id0 = eng.set_data_and_get_id(mem, kBgmVA, static_cast<uint32_t>(bgm.size()), static_cast<uint32_t>(bgm.size()));
    const int32_t id1 = eng.set_data_and_get_id(mem, kVoxVA, static_cast<uint32_t>(vox.size()), static_cast<uint32_t>(vox.size()));
    P5_EXPECT_EQ(id0, 0);
    P5_EXPECT_EQ(id1, 1);

    uint32_t ch = 0u, out_ch = 0u, max_s = 0u, end_s = 0u, loop_stat = 0u;
    int32_t loop_s = 0, loop_e = 0, loop_n = 0;
    P5_EXPECT_EQ(eng.get_channel(id1, &ch), 0u);
    P5_EXPECT_EQ(ch, 1u);
    P5_EXPECT_EQ(eng.get_output_channel(id1, &out_ch), 0u);
    P5_EXPECT_EQ(out_ch, 2u);  // PSP default stereo expansion even for mono voices
    P5_EXPECT_EQ(eng.get_max_sample(id0, &max_s), 0u);
    P5_EXPECT_EQ(max_s, Atrac3pDecoder::kFrameSamples);
    P5_EXPECT_EQ(eng.get_sound_sample(id0, &end_s, &loop_s, &loop_e), 0u);
    P5_EXPECT_EQ(end_s, 6144u);
    P5_EXPECT_EQ(loop_s, 0);
    P5_EXPECT_EQ(loop_e, 4095);

    // Decode mono voice slot to completion and verify SCE_ATRAC_ERROR_ALL_DATA_DECODED on post-finish call.
    uint32_t samples = 0u, finish = 0u;
    int32_t remain = 0;
    P5_EXPECT_EQ(eng.decode_data(mem, id1, kOutVA, &samples, &finish, &remain), 0u);
    P5_EXPECT_EQ(samples, 2048u);
    P5_EXPECT_EQ(finish, 0u);
    P5_EXPECT_EQ(remain, -1);
    P5_EXPECT_EQ(eng.decode_data(mem, id1, kOutVA, &samples, &finish, &remain), 0u);
    P5_EXPECT_EQ(samples, 2048u);
    P5_EXPECT_EQ(finish, 1u);
    P5_EXPECT_EQ(eng.decode_data(mem, id1, kOutVA, &samples, &finish, &remain), PspAtracEngine::kErrAllDataDecoded);
    P5_EXPECT_EQ(eng.release_id(id1), 0);

    // 2. Streaming circular buffer refill + loop count decrement on stereo BGM.
    const uint32_t half_sz = static_cast<uint32_t>(bgm.size()) - 752u;
    const int32_t id2 = eng.set_data_and_get_id(mem, kBgmVA, half_sz, half_sz);
    P5_EXPECT_EQ(id2, 1);  // Reused released slot 1!
    P5_EXPECT_EQ(eng.set_loop_num(id2, 1), 0u);
    P5_EXPECT_EQ(eng.get_loop_status(id2, &loop_n, &loop_stat), 0u);
    P5_EXPECT_EQ(loop_n, 1);
    P5_EXPECT_EQ(loop_stat, 1u);

    uint32_t wptr = 0u, wbytes = 0u, rpos = 0u;
    P5_EXPECT_EQ(eng.decode_data(mem, id2, kOutVA, &samples, &finish, &remain), 0u);
    P5_EXPECT_TRUE(remain >= 0);
    P5_EXPECT_EQ(eng.get_stream_data_info(id2, &wptr, &wbytes, &rpos), 0u);
    P5_EXPECT_TRUE(wbytes > 0u);
    P5_EXPECT_EQ(rpos, half_sz);
    const uint32_t copy_len = std::min<uint32_t>(wbytes, static_cast<uint32_t>(bgm.size()) - rpos);
    std::memcpy(mem.translate(wptr, copy_len), bgm.data() + rpos, copy_len);
    P5_EXPECT_EQ(eng.add_stream_data(id2, copy_len), 0u);
    P5_EXPECT_EQ(eng.release_id(id2), 0);
    P5_EXPECT_EQ(eng.release_id(id0), 0);
}

P5_TEST(pal_worker_pool_parallel_for_stress) {
    const uint32_t lanes = p5psp::platform::init_worker_pool(4u);
    P5_EXPECT_EQ(lanes, 5u);
    P5_EXPECT_EQ(p5psp::platform::worker_pool_size(), 5u);

    struct WaveCtx {
        uint32_t values[64]{};
        uint32_t wave = 0u;
    } ctx{};

    auto job = [](uint32_t idx, void* ud) noexcept {
        auto* c = static_cast<WaveCtx*>(ud);
        c->values[idx] = (idx + 1u) * (c->wave + 1u);
    };

    for (uint32_t w = 0u; w < 100u; ++w) {
        ctx.wave = w;
        std::memset(ctx.values, 0, sizeof(ctx.values));
        p5psp::platform::parallel_for(64u, job, &ctx);
        uint32_t sum = 0u;
        for (uint32_t i = 0u; i < 64u; ++i) {
            P5_EXPECT_EQ(ctx.values[i], (i + 1u) * (w + 1u));
            sum += ctx.values[i];
        }
        P5_EXPECT_EQ(sum, 2080u * (w + 1u));
    }

    p5psp::platform::shutdown_worker_pool();
    P5_EXPECT_EQ(p5psp::platform::worker_pool_size(), 1u);
}

P5_TEST(pal_worker_pool_async_dispatch_and_wait_stress) {
    const uint32_t lanes = p5psp::platform::init_worker_pool(4u);
    P5_EXPECT_TRUE(lanes >= 2u);

    struct AsyncCtx {
        uint32_t wave = 0u;
        uint32_t values[64]{};
    };
    AsyncCtx ctx{};
    auto job = [](uint32_t idx, void* p) noexcept {
        auto* c = static_cast<AsyncCtx*>(p);
        c->values[idx] = (idx + 3u) * (c->wave + 1u);
    };

    for (uint32_t w = 0u; w < 64u; ++w) {
        ctx.wave = w;
        std::memset(ctx.values, 0, sizeof(ctx.values));
        p5psp::platform::parallel_for_async(64u, job, &ctx);
        // Simulate main-thread work overlapping with workers, then join.
        uint32_t main_work = 0u;
        for (uint32_t k = 0u; k < 256u; ++k) {
            main_work += k ^ w;
        }
        P5_EXPECT_TRUE(main_work != 0xFFFFFFFFu);
        p5psp::platform::parallel_wait();
        P5_EXPECT_TRUE(!p5psp::platform::parallel_is_busy());
        for (uint32_t i = 0u; i < 64u; ++i) {
            P5_EXPECT_EQ(ctx.values[i], (i + 3u) * (w + 1u));
        }
    }

    p5psp::platform::shutdown_worker_pool();
    P5_EXPECT_EQ(p5psp::platform::worker_pool_size(), 1u);
}

P5_TEST(ge_hd_2x_bilinear_triangle_sprite_and_trx_save_restore) {
    (void)p5psp::platform::init_worker_pool(4u);
    PspMemory mem;
    PspGe ge;
    auto hd_ctx = std::make_unique<PspGe::HdRenderContext>();
    ge.attach_hd_context(hd_ctx.get());
    ge.set_hd_enabled(true);

    auto ge_cmd = [](uint8_t cmd, uint32_t arg) -> uint32_t {
        return (static_cast<uint32_t>(cmd) << 24) | (arg & 0x00FFFFFFu);
    };

    // 2x2 linear T8 texture: left=red (0xFF0000FF), right=blue (0xFFFF0000) -> bilinear midpoint = purple!
    constexpr uint32_t kClutAddr = 0x08920000u;
    constexpr uint32_t kTexAddr  = 0x08921000u;
    constexpr uint32_t kVertAddr = 0x08922000u;
    constexpr uint32_t kSaveAddr = 0x08923000u;
    constexpr uint32_t kListAddr = 0x08924000u;

    mem.write32(kClutAddr + 0u, 0xFF0000FFu);  // idx 0: Red
    mem.write32(kClutAddr + 4u, 0xFFFF0000u);  // idx 1: Blue
    for (uint32_t y = 0u; y < 8u; ++y) {
        for (uint32_t x = 0u; x < 16u; ++x) {
            mem.write8(kTexAddr + y * 16u + x, (x < 8u) ? 0u : 1u);
        }
    }

    // 2D Clear sprite (0,0)-(480,272) green + 2D bilinear textured quad (0,0)-(32,32) spanning u=[0..16], v=[0..8]
    // Vertex format: through_2d (1<<23) | pos_s16 (2<<7) | col_8888 (7<<2) | tex_s16 (2<<0) -> stride 16B:
    //   +0: u16 u, +2: u16 v, +4: u32 col, +8: i16 x, +10: i16 y, +12: i16 z, +14: pad
    constexpr uint32_t kVtype = (1u << 23) | (2u << 7) | (7u << 2) | 2u;
    auto write_v = [&](uint32_t idx, uint16_t u, uint16_t v, uint32_t col, int16_t x, int16_t y) {
        const uint32_t a = kVertAddr + idx * 16u;
        mem.write16(a + 0u, u);
        mem.write16(a + 2u, v);
        mem.write32(a + 4u, col);
        mem.write16(a + 8u, static_cast<uint16_t>(x));
        mem.write16(a + 10u, static_cast<uint16_t>(y));
        mem.write16(a + 12u, 0u);
        mem.write16(a + 14u, 0u);
    };
    // Clear sprite verts 0,1
    write_v(0u, 0u, 0u, 0xFF00FF00u, 0, 0);
    write_v(1u, 0u, 0u, 0xFF00FF00u, 480, 272);
    // Textured bilinear sprite verts 2,3 at (0,0)-(32,32)
    write_v(2u, 0u, 0u, 0xFFFFFFFFu, 0, 0);
    write_v(3u, 16u, 8u, 0xFFFFFFFFu, 32, 32);
    // Black overwrite sprite verts 4,5 at (0,0)-(32,32)
    write_v(4u, 0u, 0u, 0xFF000000u, 0, 0);
    write_v(5u, 0u, 0u, 0xFF000000u, 32, 32);

    std::vector<uint32_t> dl;
    dl.push_back(ge_cmd(0x9Cu, 0x000000u));
    dl.push_back(ge_cmd(0x9Du, (0x04u << 16) | 512u));
    dl.push_back(ge_cmd(0xD2u, 3u));                   // RGBA8888
    dl.push_back(ge_cmd(0x15u, 0u));                   // REGION1 (0,0)
    dl.push_back(ge_cmd(0x16u, (271u << 10) | 479u));  // REGION2 (479,271)
    dl.push_back(ge_cmd(0xD4u, 0u));                   // SCISSOR1 (0,0)
    dl.push_back(ge_cmd(0xD5u, (271u << 10) | 479u));  // SCISSOR2 (479,271)
    dl.push_back(ge_cmd(0x10u, (kVertAddr >> 24) << 16));
    dl.push_back(ge_cmd(0x12u, kVtype));
    // Clear FB to green
    dl.push_back(ge_cmd(0xD3u, 0x000701u));
    dl.push_back(ge_cmd(0x01u, kVertAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0x04u, (6u << 16) | 2u));
    dl.push_back(ge_cmd(0xD3u, 0u));
    // Load CLUT & bind T8 linear texture with bilinear TFLT=0x101
    dl.push_back(ge_cmd(0xB0u, kClutAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xB1u, (kClutAddr >> 24) << 16));
    dl.push_back(ge_cmd(0xC5u, 3u | (0xFFu << 8)));
    dl.push_back(ge_cmd(0xC4u, 1u));
    dl.push_back(ge_cmd(0x1Eu, 1u));    // TEXTURE_ENABLE
    dl.push_back(ge_cmd(0xC2u, 0u));    // Linear (not swizzled)
    dl.push_back(ge_cmd(0xC3u, 5u));    // T8
    dl.push_back(ge_cmd(0xC6u, 0x101u));// Bilinear!
    dl.push_back(ge_cmd(0xC7u, 0x101u));// Clamp U/V
    dl.push_back(ge_cmd(0xC9u, 0x103u));// REPLACE + alpha
    dl.push_back(ge_cmd(0xA0u, kTexAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xA8u, ((kTexAddr >> 24) << 16) | 16u));
    dl.push_back(ge_cmd(0xB8u, (3u << 8) | 4u));  // 16x8
    dl.push_back(ge_cmd(0x01u, (kVertAddr + 32u) & 0xFFFFFFu));
    dl.push_back(ge_cmd(0x04u, (6u << 16) | 2u));
    // TRXKICK 1: Save (0,0) 32x32 of FB 0x04000000 -> kSaveAddr (bufw=32)
    dl.push_back(ge_cmd(0xB2u, 0x000000u));
    dl.push_back(ge_cmd(0xB3u, (0x04u << 16) | 512u));
    dl.push_back(ge_cmd(0xB4u, kSaveAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xB5u, ((kSaveAddr >> 24) << 16) | 32u));
    dl.push_back(ge_cmd(0xEBu, 0u));
    dl.push_back(ge_cmd(0xECu, 0u));
    dl.push_back(ge_cmd(0xEEu, (31u << 10) | 31u));
    dl.push_back(ge_cmd(0xEAu, 1u));  // 32-bit copy
    // Overwrite (0,0)-(32,32) with solid black
    dl.push_back(ge_cmd(0x1Eu, 0u));
    dl.push_back(ge_cmd(0x01u, (kVertAddr + 64u) & 0xFFFFFFu));
    dl.push_back(ge_cmd(0x04u, (6u << 16) | 2u));
    // TRXKICK 2: Restore (0,0) 32x32 from kSaveAddr -> FB 0x04000000 (must restore crisp HD pixels!)
    dl.push_back(ge_cmd(0xB2u, kSaveAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xB3u, ((kSaveAddr >> 24) << 16) | 32u));
    dl.push_back(ge_cmd(0xB4u, 0x000000u));
    dl.push_back(ge_cmd(0xB5u, (0x04u << 16) | 512u));
    dl.push_back(ge_cmd(0xEBu, 0u));
    dl.push_back(ge_cmd(0xECu, 0u));
    dl.push_back(ge_cmd(0xEEu, (31u << 10) | 31u));
    dl.push_back(ge_cmd(0xEAu, 1u));
    dl.push_back(ge_cmd(0x0Fu, 0u));
    dl.push_back(ge_cmd(0x0Cu, 0u));

    for (size_t i = 0u; i < dl.size(); ++i) {
        mem.write32(kListAddr + static_cast<uint32_t>(i * 4u), dl[i]);
    }
    (void)ge.execute_list(mem, kListAddr);

    const uint32_t* hd = ge.hd_frame_for(0x04000000u);
    P5_EXPECT_TRUE(hd != nullptr);
    if (hd) {
        // Background outside (0..63,0..63) is green
        P5_EXPECT_EQ(hd[200u * PspGe::kHdWidth + 200u], 0xFF00FF00u);
        // Restored corner: left side is red, right side is blue, seam at x=31/32 is bilinear-blended purple!
        P5_EXPECT_EQ(hd[10u * PspGe::kHdWidth + 4u], 0xFF0000FFu);
        P5_EXPECT_EQ(hd[10u * PspGe::kHdWidth + 56u], 0xFFFF0000u);
        const uint32_t seam = hd[10u * PspGe::kHdWidth + 31u];
        P5_EXPECT_TRUE((seam & 0xFFu) > 32u && ((seam >> 16) & 0xFFu) > 32u);
    }
    // Also verify the downsampled RAM buffer received real red/blue pixels (not black!)
    P5_EXPECT_EQ(mem.read32(kSaveAddr + (4u * 32u + 2u) * 4u), 0xFF0000FFu);
    P5_EXPECT_EQ(mem.read32(kSaveAddr + (4u * 32u + 28u) * 4u), 0xFFFF0000u);

    p5psp::platform::shutdown_worker_pool();
}

P5_TEST(ge_hd_15x_and_1x_parallel_scales_and_trx_save_restore) {
    (void)p5psp::platform::init_worker_pool(4u);
    PspMemory mem;
    PspGe ge;
    auto hd_ctx = std::make_unique<PspGe::HdRenderContext>();
    ge.attach_hd_context(hd_ctx.get());
    ge.set_hd_enabled(true);

    // 4x (1920x1088 RDNA2 1080p) is supported; unsupported ratio 5/1 is rejected without changing scale.
    P5_EXPECT_TRUE(ge.set_hd_scale(4u, 1u));
    P5_EXPECT_EQ(ge.hd_width(), 1920u);
    P5_EXPECT_EQ(ge.hd_height(), 1088u);
    P5_EXPECT_TRUE(!ge.set_hd_scale(5u, 1u));
    P5_EXPECT_EQ(ge.hd_width(), 1920u);
    P5_EXPECT_TRUE(ge.set_hd_scale(2u, 1u));
    P5_EXPECT_EQ(ge.hd_width(), 960u);
    P5_EXPECT_EQ(ge.hd_height(), 544u);

    auto ge_cmd = [](uint8_t cmd, uint32_t arg) -> uint32_t {
        return (static_cast<uint32_t>(cmd) << 24) | (arg & 0x00FFFFFFu);
    };

    constexpr uint32_t kClutAddr = 0x08930000u;
    constexpr uint32_t kTexAddr  = 0x08931000u;
    constexpr uint32_t kVertAddr = 0x08932000u;
    constexpr uint32_t kSaveAddr = 0x08933000u;
    constexpr uint32_t kListAddr = 0x08934000u;

    mem.write32(kClutAddr + 0u, 0xFF0000FFu);  // idx 0: Red
    mem.write32(kClutAddr + 4u, 0xFFFF0000u);  // idx 1: Blue
    for (uint32_t y = 0u; y < 8u; ++y) {
        for (uint32_t x = 0u; x < 16u; ++x) {
            mem.write8(kTexAddr + y * 16u + x, (x < 8u) ? 0u : 1u);
        }
    }

    constexpr uint32_t kVtype = (1u << 23) | (2u << 7) | (7u << 2) | 2u;
    auto write_v = [&](uint32_t idx, uint16_t u, uint16_t v, uint32_t col, int16_t x, int16_t y) {
        const uint32_t a = kVertAddr + idx * 16u;
        mem.write16(a + 0u, u);
        mem.write16(a + 2u, v);
        mem.write32(a + 4u, col);
        mem.write16(a + 8u, static_cast<uint16_t>(x));
        mem.write16(a + 10u, static_cast<uint16_t>(y));
        mem.write16(a + 12u, 0u);
        mem.write16(a + 14u, 0u);
    };
    write_v(0u, 0u, 0u, 0xFF00FF00u, 0, 0);
    write_v(1u, 0u, 0u, 0xFF00FF00u, 480, 272);
    write_v(2u, 0u, 0u, 0xFFFFFFFFu, 0, 0);
    write_v(3u, 16u, 8u, 0xFFFFFFFFu, 32, 32);
    write_v(4u, 0u, 0u, 0xFF000000u, 0, 0);
    write_v(5u, 0u, 0u, 0xFF000000u, 32, 32);
    // 2D Triangle covering (100,100)-(200,100)-(100,200) solid yellow
    write_v(6u, 0u, 0u, 0xFF00FFFFu, 100, 100);
    write_v(7u, 0u, 0u, 0xFF00FFFFu, 200, 100);
    write_v(8u, 0u, 0u, 0xFF00FFFFu, 100, 200);

    std::vector<uint32_t> dl;
    dl.push_back(ge_cmd(0x9Cu, 0x000000u));
    dl.push_back(ge_cmd(0x9Du, (0x04u << 16) | 512u));
    dl.push_back(ge_cmd(0xD2u, 3u));
    dl.push_back(ge_cmd(0x15u, 0u));
    dl.push_back(ge_cmd(0x16u, (271u << 10) | 479u));
    dl.push_back(ge_cmd(0xD4u, 0u));
    dl.push_back(ge_cmd(0xD5u, (271u << 10) | 479u));
    dl.push_back(ge_cmd(0x10u, (kVertAddr >> 24) << 16));
    dl.push_back(ge_cmd(0x12u, kVtype));
    // Clear FB green
    dl.push_back(ge_cmd(0xD3u, 0x000701u));
    dl.push_back(ge_cmd(0x01u, kVertAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0x04u, (6u << 16) | 2u));
    dl.push_back(ge_cmd(0xD3u, 0u));
    // Draw solid yellow triangle
    dl.push_back(ge_cmd(0x1Eu, 0u));
    dl.push_back(ge_cmd(0x01u, (kVertAddr + 6u * 16u) & 0xFFFFFFu));
    dl.push_back(ge_cmd(0x04u, (3u << 16) | 3u));
    // Draw bilinear textured sprite at (0,0)-(32,32)
    dl.push_back(ge_cmd(0xB0u, kClutAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xB1u, (kClutAddr >> 24) << 16));
    dl.push_back(ge_cmd(0xC5u, 3u | (0xFFu << 8)));
    dl.push_back(ge_cmd(0xC4u, 1u));
    dl.push_back(ge_cmd(0x1Eu, 1u));
    dl.push_back(ge_cmd(0xC2u, 0u));
    dl.push_back(ge_cmd(0xC3u, 5u));
    dl.push_back(ge_cmd(0xC6u, 0x101u));
    dl.push_back(ge_cmd(0xC7u, 0x101u));
    dl.push_back(ge_cmd(0xC9u, 0x103u));
    dl.push_back(ge_cmd(0xA0u, kTexAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xA8u, ((kTexAddr >> 24) << 16) | 16u));
    dl.push_back(ge_cmd(0xB8u, (3u << 8) | 4u));
    dl.push_back(ge_cmd(0x01u, (kVertAddr + 32u) & 0xFFFFFFu));
    dl.push_back(ge_cmd(0x04u, (6u << 16) | 2u));
    // TRXKICK save -> black overwrite -> restore
    dl.push_back(ge_cmd(0xB2u, 0x000000u));
    dl.push_back(ge_cmd(0xB3u, (0x04u << 16) | 512u));
    dl.push_back(ge_cmd(0xB4u, kSaveAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xB5u, ((kSaveAddr >> 24) << 16) | 32u));
    dl.push_back(ge_cmd(0xEBu, 0u));
    dl.push_back(ge_cmd(0xECu, 0u));
    dl.push_back(ge_cmd(0xEEu, (31u << 10) | 31u));
    dl.push_back(ge_cmd(0xEAu, 1u));
    dl.push_back(ge_cmd(0x1Eu, 0u));
    dl.push_back(ge_cmd(0x01u, (kVertAddr + 64u) & 0xFFFFFFu));
    dl.push_back(ge_cmd(0x04u, (6u << 16) | 2u));
    dl.push_back(ge_cmd(0xB2u, kSaveAddr & 0xFFFFFFu));
    dl.push_back(ge_cmd(0xB3u, ((kSaveAddr >> 24) << 16) | 32u));
    dl.push_back(ge_cmd(0xB4u, 0x000000u));
    dl.push_back(ge_cmd(0xB5u, (0x04u << 16) | 512u));
    dl.push_back(ge_cmd(0xEBu, 0u));
    dl.push_back(ge_cmd(0xECu, 0u));
    dl.push_back(ge_cmd(0xEEu, (31u << 10) | 31u));
    dl.push_back(ge_cmd(0xEAu, 1u));
    dl.push_back(ge_cmd(0x0Fu, 0u));
    dl.push_back(ge_cmd(0x0Cu, 0u));

    for (size_t i = 0u; i < dl.size(); ++i) {
        mem.write32(kListAddr + static_cast<uint32_t>(i * 4u), dl[i]);
    }

    // 1) Test 1.5x (720x408) parallel deferred mode
    P5_EXPECT_TRUE(ge.set_hd_scale(3u, 2u));
    P5_EXPECT_EQ(ge.hd_width(), 720u);
    P5_EXPECT_EQ(ge.hd_height(), 408u);
    (void)ge.execute_list(mem, kListAddr);
    const uint32_t* hd15 = ge.hd_frame_for(0x04000000u);
    P5_EXPECT_TRUE(hd15 != nullptr);
    if (hd15) {
        // Every strip boundary and bottom-right corner inside 720x408 is cleared green; outside is untouched (0).
        P5_EXPECT_EQ(hd15[0u * PspGe::kHdWidth + 719u], 0xFF00FF00u);
        P5_EXPECT_EQ(hd15[24u * PspGe::kHdWidth + 700u], 0xFF00FF00u);
        P5_EXPECT_EQ(hd15[25u * PspGe::kHdWidth + 700u], 0xFF00FF00u);
        P5_EXPECT_EQ(hd15[407u * PspGe::kHdWidth + 719u], 0xFF00FF00u);
        P5_EXPECT_EQ(hd15[0u * PspGe::kHdWidth + 720u], 0u);
        P5_EXPECT_EQ(hd15[408u * PspGe::kHdWidth + 0u], 0u);
        // Yellow triangle interior: PSP (120,120) -> 1.5x (180,180)
        P5_EXPECT_EQ(hd15[180u * PspGe::kHdWidth + 180u], 0xFF00FFFFu);
        // Restored 32x32 PSP sprite = 48x48 at 1.5x: left=red, right=blue, midpoint x=23/24 bilinear purple
        P5_EXPECT_EQ(hd15[8u * PspGe::kHdWidth + 4u], 0xFF0000FFu);
        P5_EXPECT_EQ(hd15[8u * PspGe::kHdWidth + 42u], 0xFFFF0000u);
        const uint32_t seam = hd15[8u * PspGe::kHdWidth + 23u];
        P5_EXPECT_TRUE((seam & 0xFFu) > 32u && ((seam >> 16) & 0xFFu) > 32u);
    }
    P5_EXPECT_EQ(mem.read32(kSaveAddr + (4u * 32u + 2u) * 4u), 0xFF0000FFu);
    P5_EXPECT_EQ(mem.read32(kSaveAddr + (4u * 32u + 28u) * 4u), 0xFFFF0000u);

    // 2) Test 1x (480x272) parallel deferred mode
    P5_EXPECT_TRUE(ge.set_hd_scale(1u, 1u));
    P5_EXPECT_EQ(ge.hd_width(), 480u);
    P5_EXPECT_EQ(ge.hd_height(), 272u);
    (void)ge.execute_list(mem, kListAddr);
    const uint32_t* hd1 = ge.hd_frame_for(0x04000000u);
    P5_EXPECT_TRUE(hd1 != nullptr);
    if (hd1) {
        P5_EXPECT_EQ(hd1[0u * PspGe::kHdWidth + 479u], 0xFF00FF00u);
        P5_EXPECT_EQ(hd1[271u * PspGe::kHdWidth + 479u], 0xFF00FF00u);
        P5_EXPECT_EQ(hd1[0u * PspGe::kHdWidth + 480u], 0u);
        P5_EXPECT_EQ(hd1[272u * PspGe::kHdWidth + 0u], 0u);
        P5_EXPECT_EQ(hd1[120u * PspGe::kHdWidth + 120u], 0xFF00FFFFu);
        P5_EXPECT_EQ(hd1[4u * PspGe::kHdWidth + 2u], 0xFF0000FFu);
        P5_EXPECT_EQ(hd1[4u * PspGe::kHdWidth + 28u], 0xFFFF0000u);
    }

    p5psp::platform::shutdown_worker_pool();
}

P5_TEST(pal_persistent_fs_atomic_write_and_game_config_backup) {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / "p5psp_m2_cfg_test";
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path root_a = base / "root_a";
    const fs::path backup_dir = base / "backup";
    const fs::path root_b = base / "root_b";

    const std::string prev_root = p5psp::platform::persistent_root_dir();
    p5psp::platform::set_persistent_root_dir(root_a.c_str());

    // 1. Atomic write + stat + read + overwrite
    const std::string test_file = (root_a / "memstick" / "PSP" / "SAVEDATA" / "TEST0001" / "DATA.BIN").string();
    const uint8_t payload1[12] = {'P', '5', 'P', 'S', 'P', '_', 'S', 'A', 'V', 'E', '0', '1'};
    P5_EXPECT_TRUE(p5psp::platform::write_file_atomic(test_file.c_str(), payload1, sizeof(payload1)));
    uint64_t fsz = 0u;
    bool is_dir = true;
    P5_EXPECT_TRUE(p5psp::platform::file_stat(test_file.c_str(), &fsz, &is_dir));
    P5_EXPECT_EQ(fsz, 12u);
    P5_EXPECT_TRUE(!is_dir);

    // 2. GameConfig save + load + CRC validation
    p5psp::core::GameConfig cfg{};
    cfg.render_mode = 1u;
    cfg.fullscreen_zoom = 1u;
    cfg.right_stick_mode = 2u;
    cfg.rumble_strength = 85u;
    P5_EXPECT_TRUE(p5psp::core::save_game_config("ULUS10582", cfg));

    p5psp::core::GameConfig loaded{};
    P5_EXPECT_TRUE(p5psp::core::load_game_config("ulus10582", loaded));
    P5_EXPECT_EQ(loaded.render_mode, 1u);
    P5_EXPECT_EQ(loaded.fullscreen_zoom, 1u);
    P5_EXPECT_EQ(loaded.right_stick_mode, 2u);
    P5_EXPECT_EQ(loaded.rumble_strength, 85u);

    // 3. Export from root_a -> backup_dir, then import into fresh root_b!
    char dest_used[256]{};
    const size_t exported = p5psp::core::export_persistent_backup(backup_dir.c_str(), dest_used, sizeof(dest_used));
    P5_EXPECT_EQ(exported, 2u);  // DATA.BIN + ULUS10582.cfg

    p5psp::platform::set_persistent_root_dir(root_b.c_str());
    p5psp::core::GameConfig missing{};
    P5_EXPECT_TRUE(!p5psp::core::load_game_config("ULUS10582", missing));

    const size_t imported = p5psp::core::import_persistent_backup(backup_dir.c_str());
    P5_EXPECT_EQ(imported, 2u);
    p5psp::core::GameConfig restored{};
    P5_EXPECT_TRUE(p5psp::core::load_game_config("ULUS10582", restored));
    P5_EXPECT_EQ(restored.render_mode, 1u);
    P5_EXPECT_EQ(restored.rumble_strength, 85u);

    // 4. Corrupt one byte of the saved config -> CRC check must reject!
    const std::string cfg_path = (root_b / "config" / "ULUS10582.cfg").string();
    uint8_t raw_cfg[sizeof(p5psp::core::GameConfig)]{};
    P5_EXPECT_EQ(p5psp::platform::read_file_bytes(cfg_path.c_str(), raw_cfg, sizeof(raw_cfg)), sizeof(raw_cfg));
    raw_cfg[10] ^= 0xFFu;
    P5_EXPECT_TRUE(p5psp::platform::write_file_atomic(cfg_path.c_str(), raw_cfg, sizeof(raw_cfg)));
    p5psp::core::GameConfig corrupt{};
    P5_EXPECT_TRUE(!p5psp::core::load_game_config("ULUS10582", corrupt));

    p5psp::platform::set_persistent_root_dir(prev_root.c_str());
    fs::remove_all(base, ec);
}

P5_TEST(hle_ms0_file_io_and_utility_savedata_roundtrip) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "p5psp_m2_hle_test";
    std::error_code ec;
    fs::remove_all(root, ec);

    const std::string prev_root = p5psp::platform::persistent_root_dir();
    p5psp::platform::set_persistent_root_dir(root.c_str());

    PspMemory mem;
    AllegrexCpu cpu(mem);
    auto hle = std::make_unique<PspHleKernel>();

    // Build a synthetic ELF importing IoFileMgrForUser + sceUtility NIDs so we can invoke syscalls directly.
    constexpr uint32_t kIoNids[] = {
        0x109F50BCu,  // [0] sceIoOpen
        0x42EC03ACu,  // [1] sceIoWrite
        0x6A638D83u,  // [2] sceIoRead
        0x68963324u,  // [3] sceIoLseek32
        0x810C4BC3u,  // [4] sceIoClose
        0xACE946E8u,  // [5] sceIoGetstat
        0x06A70004u,  // [6] sceIoMkdir
        0xF27A9C51u,  // [7] sceIoRemove
        0xB29DDF9Cu,  // [8] sceIoDopen
        0xE3EB004Cu,  // [9] sceIoDread
        0xEB092469u,  // [10] sceIoDclose
    };
    constexpr uint32_t kUtilNids[] = {
        0x50C4CD57u,  // [11] sceUtilitySavedataInitStart
        0xD4B95FFBu,  // [12] sceUtilitySavedataUpdate
        0x9790B33Cu,  // [13] sceUtilitySavedataShutdownStart
        0x8874DBE0u,  // [14] sceUtilitySavedataGetStatus
    };

    constexpr uint32_t kNidBase = 0x08810000u;
    constexpr uint32_t kStubBase = 0x08811000u;
    for (uint32_t i = 0u; i < 11u; ++i) {
        mem.write32(kNidBase + i * 4u, kIoNids[i]);
    }
    for (uint32_t i = 0u; i < 4u; ++i) {
        mem.write32(kNidBase + 0x100u + i * 4u, kUtilNids[i]);
    }

    p5psp::core::LoadedElfInfo elf{};
    elf.status = ElfLoadStatus::Ok;
    elf.entry_pc = 0x08804000u;
    elf.gp_value = 0x08808000u;
    elf.load_base = 0x08804000u;
    elf.image_end = 0x08820000u;
    elf.library_count = 2u;
    std::snprintf(elf.libraries[0].name, sizeof(elf.libraries[0].name), "IoFileMgrForUser");
    elf.libraries[0].nid_table_addr = kNidBase;
    elf.libraries[0].func_table_addr = kStubBase;
    elf.libraries[0].func_count = 11u;
    std::snprintf(elf.libraries[1].name, sizeof(elf.libraries[1].name), "sceUtility");
    elf.libraries[1].nid_table_addr = kNidBase + 0x100u;
    elf.libraries[1].func_table_addr = kStubBase + 0x100u;
    elf.libraries[1].func_count = 4u;

    P5_EXPECT_TRUE(hle->start_program(mem, cpu, elf));

    auto call_sys = [&](uint32_t idx, uint32_t a0 = 0u, uint32_t a1 = 0u, uint32_t a2 = 0u, uint32_t a3 = 0u) -> uint32_t {
        auto& st = cpu.state();
        st.set_reg(4u, a0);
        st.set_reg(5u, a1);
        st.set_reg(6u, a2);
        st.set_reg(7u, a3);
        PspHleKernel::syscall_trampoline(st, mem, PspHleKernel::kSyscallBase + idx, hle.get());
        return st.reg(2u);
    };
    auto write_str = [&](uint32_t va, const char* s) {
        for (size_t i = 0u; ; ++i) {
            mem.write8(va + static_cast<uint32_t>(i), static_cast<uint8_t>(s[i]));
            if (s[i] == '\0') break;
        }
    };

    // 1. ms0: traversal escape must be rejected!
    constexpr uint32_t kScratch = 0x08900000u;
    write_str(kScratch, "ms0:/../outside.txt");
    P5_EXPECT_EQ(call_sys(0u, kScratch, 0x0202u, 0777u), 0x80010002u);

    // 2. ms0: mkdir + open/write/close + stat + open/lseek/read/close + dopen/dread/dclose + remove
    write_str(kScratch, "ms0:/PSP/TESTDIR");
    P5_EXPECT_EQ(call_sys(6u, kScratch, 0777u), 0u);
    write_str(kScratch, "ms0:/PSP/TESTDIR/hello.bin");
    const uint32_t wfd = call_sys(0u, kScratch, 0x0602u, 0777u);  // WRONLY|CREAT|TRUNC
    P5_EXPECT_TRUE(wfd >= 3u && wfd < 32u);
    write_str(kScratch + 0x100u, "HELLO_PS5_MS0");
    P5_EXPECT_EQ(call_sys(1u, wfd, kScratch + 0x100u, 13u), 13u);
    P5_EXPECT_EQ(call_sys(4u, wfd), 0u);

    P5_EXPECT_EQ(call_sys(5u, kScratch, kScratch + 0x200u), 0u);  // sceIoGetstat
    P5_EXPECT_EQ(mem.read32(kScratch + 0x208u), 13u);

    const uint32_t rfd = call_sys(0u, kScratch, 0x0001u, 0u);  // RDONLY
    P5_EXPECT_TRUE(rfd >= 3u && rfd < 32u);
    P5_EXPECT_EQ(call_sys(3u, rfd, 6u, 0u), 6u);  // SEEK_SET 6 -> "PS5_MS0"
    P5_EXPECT_EQ(call_sys(2u, rfd, kScratch + 0x300u, 7u), 7u);
    char got_str[16]{};
    for (uint32_t i = 0u; i < 7u; ++i) got_str[i] = static_cast<char>(mem.read8(kScratch + 0x300u + i));
    P5_EXPECT_TRUE(std::strcmp(got_str, "PS5_MS0") == 0);
    P5_EXPECT_EQ(call_sys(4u, rfd), 0u);

    write_str(kScratch + 0x400u, "ms0:/PSP/TESTDIR");
    const uint32_t dfd = call_sys(8u, kScratch + 0x400u);
    P5_EXPECT_TRUE(dfd >= 3u && dfd < 32u);
    P5_EXPECT_EQ(call_sys(9u, dfd, kScratch + 0x500u), 1u);
    char ent_name[32]{};
    for (uint32_t i = 0u; i < 16u; ++i) ent_name[i] = static_cast<char>(mem.read8(kScratch + 0x558u + i));
    P5_EXPECT_TRUE(std::strcmp(ent_name, "hello.bin") == 0);
    P5_EXPECT_EQ(call_sys(10u, dfd), 0u);
    P5_EXPECT_EQ(call_sys(7u, kScratch), 0u);  // sceIoRemove

    // 3. sceUtilitySavedata full lifecycle: AUTOLOAD(miss) -> AUTOSAVE -> AUTOLOAD(hit via list) -> LIST -> FILES -> SIZES -> DELETE
    constexpr uint32_t kParam = 0x08910000u;
    constexpr uint32_t kSaveList = 0x08911000u;
    constexpr uint32_t kDataBuf = 0x08912000u;
    constexpr uint32_t kIdList = 0x08913000u;
    constexpr uint32_t kIdEntries = 0x08913100u;
    constexpr uint32_t kFileList = 0x08914000u;
    constexpr uint32_t kFileEntries = 0x08914100u;
    constexpr uint32_t kMsFree = 0x08915000u;

    auto run_savedata = [&](uint32_t mode) -> uint32_t {
        mem.write32(kParam + 0x00u, 0x600u);  // param_size
        mem.write32(kParam + 0x1Cu, 0x12345678u);  // sentinel result
        mem.write32(kParam + 0x30u, mode);
        P5_EXPECT_EQ(call_sys(11u, kParam), 0u);      // InitStart
        P5_EXPECT_EQ(call_sys(14u), 2u);              // GetStatus == VISIBLE
        P5_EXPECT_EQ(call_sys(12u, 1u), 0u);          // Update
        P5_EXPECT_EQ(call_sys(14u), 3u);              // GetStatus == FINISHED
        const uint32_t res = mem.read32(kParam + 0x1Cu);
        P5_EXPECT_EQ(call_sys(13u), 0u);              // ShutdownStart
        P5_EXPECT_EQ(call_sys(14u), 0u);              // GetStatus == NONE
        return res;
    };

    for (uint32_t off = 0u; off < 0x600u; off += 4u) mem.write32(kParam + off, 0u);
    write_str(kParam + 0x3Cu, "ULUS10582");
    write_str(kParam + 0x4Cu, "DATA00");
    write_str(kParam + 0x64u, "DATA.BIN");
    mem.write32(kParam + 0x74u, kDataBuf);
    mem.write32(kParam + 0x78u, 1024u);
    mem.write32(kParam + 0x7Cu, 16u);
    write_str(kParam + 0x80u, "Naruto Impact Save");
    write_str(kDataBuf, "SHINOBI_DATA_99!");

    // Load before save -> NO_DATA (0x80110307)
    P5_EXPECT_EQ(run_savedata(2u), 0x80110307u);

    // Save (AUTOSAVE = 3) -> OK (0)
    P5_EXPECT_EQ(run_savedata(3u), 0u);

    // Clear buffer, switch to wildcard "<>" + saveNameList, then AUTOLOAD -> restores exact bytes + title!
    for (uint32_t i = 0u; i < 32u; ++i) mem.write8(kDataBuf + i, 0u);
    write_str(kParam + 0x80u, "");
    write_str(kParam + 0x4Cu, "<>");
    write_str(kSaveList + 0u, "DATA01");
    write_str(kSaveList + 20u, "DATA00");
    write_str(kSaveList + 40u, "");
    mem.write32(kParam + 0x60u, kSaveList);
    mem.write32(kParam + 0x7Cu, 0u);
    P5_EXPECT_EQ(run_savedata(2u), 0u);
    P5_EXPECT_EQ(mem.read32(kParam + 0x7Cu), 16u);
    char loaded_save[20]{};
    for (uint32_t i = 0u; i < 16u; ++i) loaded_save[i] = static_cast<char>(mem.read8(kDataBuf + i));
    P5_EXPECT_TRUE(std::strcmp(loaded_save, "SHINOBI_DATA_99!") == 0);
    char loaded_title[32]{};
    for (uint32_t i = 0u; i < 24u; ++i) loaded_title[i] = static_cast<char>(mem.read8(kParam + 0x80u + i));
    P5_EXPECT_TRUE(std::strcmp(loaded_title, "Naruto Impact Save") == 0);

    // LIST (mode=11)
    mem.write32(kIdList + 0x00u, 8u);
    mem.write32(kIdList + 0x04u, 0u);
    mem.write32(kIdList + 0x08u, kIdEntries);
    mem.write32(kParam + 0x5F4u, kIdList);
    P5_EXPECT_EQ(run_savedata(11u), 0u);
    P5_EXPECT_EQ(mem.read32(kIdList + 0x04u), 1u);

    // FILES (mode=12)
    mem.write32(kFileList + 0x00u, 8u);
    mem.write32(kFileList + 0x18u, kFileEntries);
    mem.write32(kParam + 0x5F8u, kFileList);
    P5_EXPECT_EQ(run_savedata(12u), 0u);
    P5_EXPECT_EQ(mem.read32(kFileList + 0x0Cu), 1u);

    // SIZES (mode=8)
    mem.write32(kParam + 0x5D0u, kMsFree);
    P5_EXPECT_EQ(run_savedata(8u), 0u);
    P5_EXPECT_EQ(mem.read32(kMsFree + 0x08u), 131072u);

    // DELETE (mode=7) -> subsequent AUTOLOAD returns NO_DATA
    P5_EXPECT_EQ(run_savedata(7u), 0u);
    P5_EXPECT_EQ(run_savedata(2u), 0x80110307u);

    hle->reset(mem);
    p5psp::platform::set_persistent_root_dir(prev_root.c_str());
    fs::remove_all(root, ec);
}

P5_TEST(dualsense_right_stick_remapping_deadzones_and_overlay_select) {
    using namespace p5psp::hle;
    using namespace p5psp::platform;

    // 1. Deadzone clamping and rescaling.
    {
        PadState pad{};
        pad.lx = 136u;  // within default deadzone 14 -> snaps to 128
        pad.ly = 120u;
        CtrlRemapConfig cfg{};
        cfg.right_stick_mode = RightStickMode::Off;
        cfg.left_deadzone = 14u;
        const CtrlSnapshot out = map_pad_to_psp_ctrl(pad, cfg);
        P5_EXPECT_EQ(out.lx, 128u);
        P5_EXPECT_EQ(out.ly, 128u);

        pad.lx = 0u;
        pad.ly = 255u;
        const CtrlSnapshot ext = map_pad_to_psp_ctrl(pad, cfg);
        P5_EXPECT_EQ(ext.lx, 0u);
        P5_EXPECT_EQ(ext.ly, 255u);
    }

    // 2. RightStickMode::DPadCamera injects D-pad camera directions past threshold.
    {
        PadState pad{};
        pad.rx = 128u - 60u;
        pad.ry = 128u + 60u;
        CtrlRemapConfig cfg{};
        cfg.right_stick_mode = RightStickMode::DPadCamera;
        cfg.right_threshold = 48u;
        const CtrlSnapshot out = map_pad_to_psp_ctrl(pad, cfg);
        P5_EXPECT_TRUE((out.buttons & kPspCtrlLeft) != 0u);
        P5_EXPECT_TRUE((out.buttons & kPspCtrlDown) != 0u);
        P5_EXPECT_TRUE((out.buttons & (kPspCtrlRight | kPspCtrlUp)) == 0u);
    }

    // 3. RightStickMode::FaceCamera injects Square/Circle/Triangle/Cross.
    {
        PadState pad{};
        pad.rx = 220u;
        pad.ry = 20u;
        CtrlRemapConfig cfg{};
        cfg.right_stick_mode = RightStickMode::FaceCamera;
        cfg.right_threshold = 48u;
        const CtrlSnapshot out = map_pad_to_psp_ctrl(pad, cfg);
        P5_EXPECT_TRUE((out.buttons & kPspCtrlCircle) != 0u);
        P5_EXPECT_TRUE((out.buttons & kPspCtrlTriangle) != 0u);
        P5_EXPECT_TRUE((out.buttons & (kPspCtrlSquare | kPspCtrlCross)) == 0u);
    }

    // 4. RightStickMode::SwapSticks routes DualSense right stick to PSP analog nub.
    {
        PadState pad{};
        pad.lx = 10u;
        pad.ly = 240u;
        pad.rx = 255u;
        pad.ry = 0u;
        CtrlRemapConfig cfg{};
        cfg.right_stick_mode = RightStickMode::SwapSticks;
        cfg.left_deadzone = 12u;
        const CtrlSnapshot out = map_pad_to_psp_ctrl(pad, cfg);
        P5_EXPECT_EQ(out.lx, 255u);
        P5_EXPECT_EQ(out.ly, 0u);
    }

    // 5. reserve_touchpad_for_overlay reserves Touchpad for overlay and maps L2+Options -> Select.
    {
        CtrlRemapConfig cfg{};
        cfg.reserve_touchpad_for_overlay = true;

        PadState tp_only{};
        tp_only.buttons = kPadTouchPad;
        P5_EXPECT_EQ(map_pad_to_psp_ctrl(tp_only, cfg).buttons, 0u);

        PadState opt_only{};
        opt_only.buttons = kPadOptions;
        P5_EXPECT_EQ(map_pad_to_psp_ctrl(opt_only, cfg).buttons, kPspCtrlStart);

        PadState l2_opt{};
        l2_opt.buttons = kPadL2 | kPadOptions;
        const CtrlSnapshot sel = map_pad_to_psp_ctrl(l2_opt, cfg);
        P5_EXPECT_TRUE((sel.buttons & kPspCtrlSelect) != 0u);
        P5_EXPECT_TRUE((sel.buttons & kPspCtrlStart) == 0u);

        // Legacy 1-arg mapping keeps Touchpad -> Select.
        P5_EXPECT_TRUE((map_pad_to_psp_ctrl(tp_only).buttons & kPspCtrlSelect) != 0u);
    }
}

P5_TEST(sas_peak_amplitude_tracks_active_voices_and_silence) {
    PspMemory mem;
    p5psp::audio::PspSasEngine sas;
    sas.init(128u, 32u, 0u, 44100u);

    constexpr uint32_t kPcmAddr = 0x08900000u;
    constexpr uint32_t kOutAddr = 0x08910000u;
    for (uint32_t i = 0u; i < 256u; ++i) {
        const int16_t s = ((i & 1u) == 0u) ? 20000 : -20000;
        mem.write16(kPcmAddr + i * 2u, static_cast<uint16_t>(s));
    }

    // Silent render yields peak 0 even when mix_existing has loud BGM samples in out buffer.
    for (uint32_t i = 0u; i < 128u; ++i) {
        mem.write16(kOutAddr + i * 4u, static_cast<uint16_t>(18000));
        mem.write16(kOutAddr + i * 4u + 2u, static_cast<uint16_t>(-18000));
    }
    sas.render(mem, kOutAddr, true, 0x1000, 0x1000);
    P5_EXPECT_EQ(sas.last_peak_amplitude(), 0u);
    P5_EXPECT_EQ(sas.consume_peak_amplitude(), 0u);

    // Active PCM SFX voice produces strong peak amplitude and consume resets accumulator.
    sas.set_voice_pcm(0u, kPcmAddr, 256u, 0);
    sas.set_pitch(0u, p5psp::audio::PspSasEngine::kUnityPitch);
    sas.set_volume(0u, 0x1000, 0x1000, 0, 0);
    sas.key_on(0u);
    sas.render(mem, kOutAddr, false);
    P5_EXPECT_TRUE(sas.last_peak_amplitude() >= 15000u);
    const uint16_t consumed = sas.consume_peak_amplitude();
    P5_EXPECT_TRUE(consumed >= 15000u);
    P5_EXPECT_EQ(sas.consume_peak_amplitude(), 0u);

    // After key-off and instant release, peak drops back to 0.
    sas.key_off(0u);
    sas.render(mem, kOutAddr, false);
    sas.render(mem, kOutAddr, false);
    P5_EXPECT_EQ(sas.last_peak_amplitude(), 0u);
}

P5_TEST(audio_cubic_src_soft_clip_limiter_and_stereo_wide) {
    using namespace p5psp::hle;

    // 1. Catmull-Rom 4-tap cubic interpolation: exact on constant, linear ramp, and closer than linear on curve.
    P5_EXPECT_EQ(catmull_rom_sample(5000, 5000, 5000, 5000, 32768u), 5000);
    P5_EXPECT_EQ(catmull_rom_sample(-1000, 0, 1000, 2000, 32768u), 500);
    P5_EXPECT_EQ(catmull_rom_sample(100, 200, 300, 400, 0u), 200);
    // For a parabola y(x) = 10000 - 1000*(x-0.5)^2 at x=-1,0,1,2 -> (7750, 9750, 9750, 7750):
    // Linear midpoint is 9750, true peak at x=0.5 is 10000; Catmull-Rom recovers exact 10000!
    const int32_t peak_mid = catmull_rom_sample(7750, 9750, 9750, 7750, 32768u);
    P5_EXPECT_EQ(peak_mid, 10000);

    // 2. Soft-clip limiter: exact identity inside linear knee, strictly monotonic & bounded above knee.
    P5_EXPECT_EQ(soft_clip_s16(0), 0);
    P5_EXPECT_EQ(soft_clip_s16(26214), 26214);
    P5_EXPECT_EQ(soft_clip_s16(-26214), -26214);
    const int16_t lim_1x = soft_clip_s16(32767);
    const int16_t lim_2x = soft_clip_s16(65536);
    const int16_t lim_huge = soft_clip_s16(1000000);
    P5_EXPECT_TRUE(lim_1x > 26214 && lim_1x < lim_2x);
    P5_EXPECT_TRUE(lim_2x < lim_huge && lim_huge <= 32767);
    P5_EXPECT_EQ(soft_clip_s16(-65536), static_cast<int16_t>(-lim_2x));

    // 3. End-to-end stereo widening vs standard cubic via sceAudioChReserve + sceAudioOutputBlocking.
    auto run_stereo_submit = [](AudioFilterMode mode, int16_t sample_l, int16_t sample_r, int16_t& out_l, int16_t& out_r) {
        PspMemory mem;
        AllegrexCpu cpu(mem);
        auto hle = std::make_unique<PspHleKernel>();
        hle->set_audio_filter_mode(mode);

        constexpr uint32_t kNidBase = 0x08810000u;
        constexpr uint32_t kStubBase = 0x08811000u;
        mem.write32(kNidBase + 0u, 0x5EC81C55u);  // sceAudioChReserve
        mem.write32(kNidBase + 4u, 0x136CAF51u);  // sceAudioOutputBlocking

        p5psp::core::LoadedElfInfo elf{};
        elf.status = ElfLoadStatus::Ok;
        elf.entry_pc = 0x08804000u;
        elf.gp_value = 0x08808000u;
        elf.load_base = 0x08804000u;
        elf.image_end = 0x08820000u;
        elf.library_count = 1u;
        std::snprintf(elf.libraries[0].name, sizeof(elf.libraries[0].name), "sceAudio");
        elf.libraries[0].nid_table_addr = kNidBase;
        elf.libraries[0].func_table_addr = kStubBase;
        elf.libraries[0].func_count = 2u;

        P5_EXPECT_TRUE(hle->start_program(mem, cpu, elf));
        const uint32_t sc_res = (mem.read32(kStubBase + 4u) >> 6) & 0xFFFFFu;
        const uint32_t sc_out = (mem.read32(kStubBase + 12u) >> 6) & 0xFFFFFu;

        constexpr uint32_t kPcm = 0x08920000u;
        for (uint32_t i = 0u; i < 64u; ++i) {
            mem.write16(kPcm + i * 4u + 0u, static_cast<uint16_t>(sample_l));
            mem.write16(kPcm + i * 4u + 2u, static_cast<uint16_t>(sample_r));
        }

        auto& st = cpu.state();
        st.set_reg(4u, 0xFFFFFFFFu);  // auto ch
        st.set_reg(5u, 64u);
        st.set_reg(6u, 0x00u);        // stereo
        PspHleKernel::syscall_trampoline(st, mem, sc_res, hle.get());
        const uint32_t ch = st.reg(2u);

        p5psp::platform::clear_audio_queue();
        st.set_reg(4u, ch);
        st.set_reg(5u, 0x8000u);
        st.set_reg(6u, kPcm);
        PspHleKernel::syscall_trampoline(st, mem, sc_out, hle.get());
        // Flush via a single 1-cycle frame tick
        mem.write32(0x08804000u, 0x00000000u);
        (void)hle->run_frame(mem, cpu, 1u);

        std::array<int16_t, 256u> out{};
        const size_t got = p5psp::platform::pop_audio_frames(out.data(), 128u);
        P5_EXPECT_TRUE(got >= 40u);
        out_l = out[30u * 2u + 0u];
        out_r = out[30u * 2u + 1u];
        hle->reset(mem);
    };

    int16_t cubic_l = 0, cubic_r = 0;
    int16_t wide_l = 0, wide_r = 0;
    run_stereo_submit(AudioFilterMode::Cubic, 12000, -12000, cubic_l, cubic_r);
    run_stereo_submit(AudioFilterMode::CubicWide, 12000, -12000, wide_l, wide_r);
    P5_EXPECT_EQ(cubic_l, 12000);
    P5_EXPECT_EQ(cubic_r, -12000);
    // CubicWide increases side width by ~1.3125x (15750 vs 12000) while preserving polarity.
    P5_EXPECT_TRUE(wide_l > cubic_l + 3000);
    P5_EXPECT_TRUE(wide_r < cubic_r - 3000);
}

P5_TEST(hle_retail_compat_nids_and_rtc_safety) {
    PspMemory mem(p5psp::core::RamModel::Psp2000_64MB);
    AllegrexCpu cpu(mem);
    auto hle = std::make_unique<PspHleKernel>();

    constexpr uint32_t kNidBase = 0x08810000u;
    constexpr uint32_t kStubBase = 0x08812000u;

    // 1) sceRtc: ConvertUtcToLocalTime (0x42842C77) must copy 8 bytes ONLY (never smash adjacent stack!)
    mem.write32(kNidBase + 0u, 0x42842C77u);   // sceRtcConvertUtcToLocalTime
    mem.write32(kNidBase + 4u, 0x4CFA57B0u);   // sceRtcGetCurrentClock
    // 2) sceMpeg: QueryAtracEsSize + AvcQueryYCbCrSize
    mem.write32(kNidBase + 8u, 0xF8DCB679u);   // sceMpegQueryAtracEsSize
    mem.write32(kNidBase + 12u, 0x211A057Cu);  // sceMpegAvcQueryYCbCrSize
    // 3) SysMemUserForUser: AllocMemoryBlock / GetMemoryBlockAddr / FreeMemoryBlock
    mem.write32(kNidBase + 16u, 0xFE707FDFu);  // sceKernelAllocMemoryBlock
    mem.write32(kNidBase + 20u, 0xDB83A952u);  // sceKernelGetMemoryBlockAddr
    mem.write32(kNidBase + 24u, 0x50F61D8Au);  // sceKernelFreeMemoryBlock
    // 4) sceUmdUser / sceMp3 / sceHprm
    mem.write32(kNidBase + 28u, 0x340B7686u);  // sceUmdGetDiscInfo
    mem.write32(kNidBase + 32u, 0x87533940u);  // sceUmdReplaceProhibit
    mem.write32(kNidBase + 36u, 0x8F450998u);  // sceMp3GetSamplingRate
    mem.write32(kNidBase + 40u, 0x7E69EDA4u);  // sceHprmIsHeadphoneExist

    p5psp::core::LoadedElfInfo elf{};
    elf.status = ElfLoadStatus::Ok;
    elf.entry_pc = 0x08804000u;
    elf.gp_value = 0x08808000u;
    elf.load_base = 0x08804000u;
    elf.image_end = 0x08820000u;
    elf.library_count = 6u;

    std::snprintf(elf.libraries[0].name, sizeof(elf.libraries[0].name), "sceRtc");
    elf.libraries[0].nid_table_addr = kNidBase + 0u;
    elf.libraries[0].func_table_addr = kStubBase + 0u;
    elf.libraries[0].func_count = 2u;

    std::snprintf(elf.libraries[1].name, sizeof(elf.libraries[1].name), "sceMpeg");
    elf.libraries[1].nid_table_addr = kNidBase + 8u;
    elf.libraries[1].func_table_addr = kStubBase + 16u;
    elf.libraries[1].func_count = 2u;

    std::snprintf(elf.libraries[2].name, sizeof(elf.libraries[2].name), "SysMemUserForUser");
    elf.libraries[2].nid_table_addr = kNidBase + 16u;
    elf.libraries[2].func_table_addr = kStubBase + 32u;
    elf.libraries[2].func_count = 3u;

    std::snprintf(elf.libraries[3].name, sizeof(elf.libraries[3].name), "sceUmdUser");
    elf.libraries[3].nid_table_addr = kNidBase + 28u;
    elf.libraries[3].func_table_addr = kStubBase + 56u;
    elf.libraries[3].func_count = 2u;

    std::snprintf(elf.libraries[4].name, sizeof(elf.libraries[4].name), "sceMp3");
    elf.libraries[4].nid_table_addr = kNidBase + 36u;
    elf.libraries[4].func_table_addr = kStubBase + 72u;
    elf.libraries[4].func_count = 1u;

    std::snprintf(elf.libraries[5].name, sizeof(elf.libraries[5].name), "sceHprm");
    elf.libraries[5].nid_table_addr = kNidBase + 40u;
    elf.libraries[5].func_table_addr = kStubBase + 80u;
    elf.libraries[5].func_count = 1u;

    P5_EXPECT_TRUE(hle->start_program(mem, cpu, elf));
    auto sc_at = [&](uint32_t idx) noexcept -> uint32_t {
        return (mem.read32(kStubBase + idx * 8u + 4u) >> 6) & 0xFFFFFu;
    };

    auto& st = cpu.state();

    // Verify sceRtcConvertUtcToLocalTime(tickUTC, tickLocal) copies 8 bytes and preserves canary at +8
    constexpr uint32_t kUtcTick = 0x08900000u;
    constexpr uint32_t kLocalTick = 0x08900010u;
    mem.write32(kUtcTick + 0u, 0x12345678u);
    mem.write32(kUtcTick + 4u, 0x0000ABCDu);
    mem.write32(kLocalTick + 8u, 0xDEADBEEFu);
    st.set_reg(4u, kUtcTick);
    st.set_reg(5u, kLocalTick);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(0u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_EQ(mem.read32(kLocalTick + 0u), 0x12345678u);
    P5_EXPECT_EQ(mem.read32(kLocalTick + 4u), 0x0000ABCDu);
    P5_EXPECT_EQ(mem.read32(kLocalTick + 8u), 0xDEADBEEFu);

    // Verify sceMpegQueryAtracEsSize + sceMpegAvcQueryYCbCrSize
    constexpr uint32_t kOutA = 0x08900100u;
    constexpr uint32_t kOutB = 0x08900104u;
    st.set_reg(4u, 0x100u);
    st.set_reg(5u, kOutA);
    st.set_reg(6u, kOutB);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(2u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_TRUE(mem.read32(kOutA) > 0u);
    P5_EXPECT_TRUE(mem.read32(kOutB) > 0u);

    constexpr uint32_t kYuvOut = 0x08900108u;
    st.set_reg(4u, 0x100u);
    st.set_reg(5u, 1u);
    st.set_reg(6u, 480u);
    st.set_reg(7u, 272u);
    st.set_reg(8u, kYuvOut);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(3u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_TRUE(mem.read32(kYuvOut) >= 480u * 272u);

    // Verify sceKernelAllocMemoryBlock + GetMemoryBlockAddr + FreeMemoryBlock
    constexpr uint32_t kName = 0x08900200u;
    constexpr uint32_t kAddrOut = 0x08900220u;
    mem.write32(kName, 0x424D454Du);  // "MEMB"
    mem.write8(kName + 4u, 0u);
    st.set_reg(4u, kName);
    st.set_reg(5u, 0u);
    st.set_reg(6u, 0x10000u);
    st.set_reg(7u, 0u);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(4u), hle.get());
    const uint32_t blk_uid = st.reg(2u);
    P5_EXPECT_TRUE(static_cast<int32_t>(blk_uid) > 0);
    st.set_reg(4u, blk_uid);
    st.set_reg(5u, kAddrOut);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(5u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_TRUE(mem.read32(kAddrOut) >= 0x08A00000u);
    st.set_reg(4u, blk_uid);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(6u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);

    // Verify sceUmdGetDiscInfo, sceUmdReplaceProhibit, sceMp3GetSamplingRate, sceHprmIsHeadphoneExist
    constexpr uint32_t kUmdInfo = 0x08900240u;
    st.set_reg(4u, kUmdInfo);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(7u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_EQ(mem.read32(kUmdInfo + 4u), 0x10u);

    PspHleKernel::syscall_trampoline(st, mem, sc_at(8u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(9u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 44100u);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(10u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);

    P5_EXPECT_EQ(hle->unresolved_nid_count(), 0u);
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);
}

P5_TEST(hle_libfont_metrics_and_style_layout) {
    using p5psp::core::LoadedElfInfo;
    PspMemory mem;
    AllegrexCpu cpu(mem);
    auto hle = std::make_unique<PspHleKernel>();

    constexpr uint32_t kEntry = 0x08804000u;
    constexpr uint32_t kNidBase = 0x08808000u;
    constexpr uint32_t kStubBase = 0x08808400u;
    mem.write32(kEntry, 0x03E00008u);  // jr $ra
    mem.write32(kEntry + 4u, 0u);

    const uint32_t nids[] = {
        0x67F17ED7u,  // 0: sceFontNewLib
        0x27F6E642u,  // 1: sceFontGetNumFontList
        0xBC75D85Bu,  // 2: sceFontGetFontList
        0xA834319Du,  // 3: sceFontOpen
        0x0DA7535Eu,  // 4: sceFontGetFontInfo
        0xDCC80C2Fu,  // 5: sceFontGetCharInfo
        0x472694CDu,  // 6: sceFontPointToPixelH
    };
    for (uint32_t i = 0u; i < 7u; ++i) {
        mem.write32(kNidBase + i * 4u, nids[i]);
    }

    LoadedElfInfo elf{};
    elf.status = ElfLoadStatus::Ok;
    elf.entry_pc = kEntry;
    elf.load_base = kEntry;
    elf.image_end = 0x08809000u;
    elf.library_count = 1u;
    std::snprintf(elf.libraries[0].name, sizeof(elf.libraries[0].name), "sceLibFont");
    elf.libraries[0].nid_table_addr = kNidBase;
    elf.libraries[0].func_table_addr = kStubBase;
    elf.libraries[0].func_count = 7u;

    P5_EXPECT_TRUE(hle->start_program(mem, cpu, elf));
    auto sc_at = [&](uint32_t idx) noexcept -> uint32_t {
        return (mem.read32(kStubBase + idx * 8u + 4u) >> 6) & 0xFFFFFu;
    };
    auto& st = cpu.state();

    constexpr uint32_t kErrOut = 0x08900000u;
    constexpr uint32_t kStyleBuf = 0x08900100u;
    constexpr uint32_t kFontInfo = 0x08900300u;
    constexpr uint32_t kCharInfo = 0x08900500u;

    // sceFontNewLib -> valid positive handle, err=0
    st.set_reg(4u, 0x08900040u);
    st.set_reg(5u, kErrOut);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(0u), hle.get());
    const uint32_t lib_h = st.reg(2u);
    P5_EXPECT_TRUE(static_cast<int32_t>(lib_h) > 0);
    P5_EXPECT_EQ(mem.read32(kErrOut), 0u);

    // sceFontGetNumFontList -> 1
    st.set_reg(4u, lib_h);
    st.set_reg(5u, kErrOut);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(1u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 1u);

    // sceFontGetFontList -> 0, fontName at +0x20, fontFileName at +0x60
    st.set_reg(4u, lib_h);
    st.set_reg(5u, kStyleBuf);
    st.set_reg(6u, 1u);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(2u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_EQ(mem.read8(kStyleBuf + 0x20u), static_cast<uint8_t>('N'));  // "NewRodin"
    P5_EXPECT_EQ(mem.read8(kStyleBuf + 0x60u), static_cast<uint8_t>('l'));  // "ltn0.pgf"

    // sceFontOpen -> valid handle
    st.set_reg(4u, lib_h);
    st.set_reg(5u, 0u);
    st.set_reg(6u, 0u);
    st.set_reg(7u, kErrOut);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(3u), hle.get());
    const uint32_t font_h = st.reg(2u);
    P5_EXPECT_TRUE(static_cast<int32_t>(font_h) > 0);

    // sceFontGetFontInfo -> returns 0 (not a UID!) and populates metrics + numChars
    st.set_reg(4u, font_h);
    st.set_reg(5u, kFontInfo);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(4u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_EQ(mem.read16(kFontInfo + 0x50u), 16u);
    P5_EXPECT_EQ(mem.read32(kFontInfo + 0x54u), 256u);
    P5_EXPECT_EQ(mem.read8(kFontInfo + 0x104u), 4u);

    // sceFontGetCharInfo -> returns 0 and populates bitmapWidth/Height/Advance
    st.set_reg(4u, font_h);
    st.set_reg(5u, static_cast<uint32_t>('A'));
    st.set_reg(6u, kCharInfo);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(5u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_EQ(mem.read32(kCharInfo + 0x00u), 10u);
    P5_EXPECT_EQ(mem.read32(kCharInfo + 0x30u), 12u << 6);

    // sceFontPointToPixelH -> passes $f12 through to $f0
    st.fpr[12] = std::bit_cast<uint32_t>(14.5f);
    PspHleKernel::syscall_trampoline(st, mem, sc_at(6u), hle.get());
    P5_EXPECT_EQ(st.reg(2u), 0u);
    P5_EXPECT_EQ(st.fpr[0], std::bit_cast<uint32_t>(14.5f));
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);
}

P5_TEST(hle_scheduler_anti_starvation_preempts_spinning_high_prio) {
    using p5psp::core::LoadedElfInfo;
    PspMemory mem;
    AllegrexCpu cpu(mem);
    auto hle = std::make_unique<PspHleKernel>();

    constexpr uint32_t kEntry = 0x08804000u;
    constexpr uint32_t kSpinEntry = 0x08804200u;
    constexpr uint32_t kNameAddr = 0x08804300u;
    constexpr uint32_t kFlagAddr = 0x08900000u;
    constexpr uint32_t kNidBase = 0x08808000u;
    constexpr uint32_t kStubBase = 0x08808400u;

    // Import sceKernelCreateThread (0x446D8DE6) and sceKernelStartThread (0xF475845D)
    mem.write32(kNidBase + 0u, 0x446D8DE6u);
    mem.write32(kNidBase + 4u, 0xF475845Du);
    mem.write32(kNameAddr, 0x4E495053u);  // "SPIN"
    mem.write8(kNameAddr + 4u, 0u);

    auto jal_to = [](uint32_t va) -> uint32_t { return 0x0C000000u | ((va >> 2) & 0x03FFFFFFu); };

    // High-priority spinner thread at kSpinEntry: infinite tight loop (never yields!)
    mem.write32(kSpinEntry + 0u, 0x1000FFFFu);  // beq $zero, $zero, -1
    mem.write32(kSpinEntry + 4u, 0x00000000u);  // nop

    // Main thread (prio 32): creates & starts high-prio (16) spinner thread,
    // then writes 0xCAFE1234 to kFlagAddr and loops forever.
    // Without anti-starvation, main thread would never reach the store after StartThread!
    uint32_t pc = kEntry;
    auto emit = [&](uint32_t w) { mem.write32(pc, w); pc += 4u; };
    emit(0x3C040880u);                  // lui   $a0, 0x0880
    emit(0x34844300u);                  // ori   $a0, $a0, 0x4300 (kNameAddr)
    emit(0x3C050880u);                  // lui   $a1, 0x0880
    emit(0x34A54200u);                  // ori   $a1, $a1, 0x4200 (kSpinEntry)
    emit(0x24060010u);                  // addiu $a2, $zero, 16   (prio=16, higher than main=32!)
    emit(0x24071000u);                  // addiu $a3, $zero, 4096 (stackSize)
    emit(0x00004025u);                  // move  $t0, $zero       (attr)
    emit(jal_to(kStubBase + 0u));       // jal   sceKernelCreateThread
    emit(0x00004825u);                  // move  $t1, $zero       (opt)
    emit(0x00402025u);                  // move  $a0, $v0         (tid)
    emit(0x00002825u);                  // move  $a1, $zero
    emit(jal_to(kStubBase + 8u));       // jal   sceKernelStartThread
    emit(0x00003025u);                  // move  $a2, $zero
    // After StartThread preempts into spinner, anti-starvation must resume main thread here!
    emit(0x3C080890u);                  // lui   $t0, 0x0890 (kFlagAddr)
    emit(0x3C09CAFEu);                  // lui   $t1, 0xCAFE
    emit(0x35291234u);                  // ori   $t1, $t1, 0x1234
    emit(0xAD090000u);                  // sw    $t1, 0($t0)
    emit(0x1000FFFFu);                  // beq   $zero, $zero, -1
    emit(0x00000000u);                  // nop

    LoadedElfInfo elf{};
    elf.status = ElfLoadStatus::Ok;
    elf.entry_pc = kEntry;
    elf.load_base = kEntry;
    elf.image_end = 0x08809000u;
    elf.library_count = 1u;
    std::snprintf(elf.libraries[0].name, sizeof(elf.libraries[0].name), "ThreadManForUser");
    elf.libraries[0].nid_table_addr = kNidBase;
    elf.libraries[0].func_table_addr = kStubBase;
    elf.libraries[0].func_count = 2u;

    P5_EXPECT_TRUE(hle->start_program(mem, cpu, elf));
    P5_EXPECT_TRUE(hle->run_frame(mem, cpu));
    P5_EXPECT_EQ(mem.read32(kFlagAddr), 0xCAFE1234u);
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);
}
