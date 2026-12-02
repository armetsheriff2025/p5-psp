#include "test_harness.hpp"
#include "core/memory/psp_memory.hpp"

using p5psp::core::PspMemory;
using p5psp::core::RamModel;

P5_TEST(memory_mirrors_and_scratchpad) {
    PspMemory mem(RamModel::Psp2000_64MB);
    P5_EXPECT_TRUE(mem.is_ready());

    // Scratchpad read/write and KSEG0 mirror access.
    mem.write32(0x00010010u, 0xCAFEBABEu);
    P5_EXPECT_EQ(mem.read32(0x80010010u), 0xCAFEBABEu);

    // 2 MiB VRAM mirrored inside 8 MiB aperture + uncached prefix (0x44000000).
    mem.write32(0x04000100u, 0x12345678u);
    P5_EXPECT_EQ(mem.read32(0x04200100u), 0x12345678u);
    P5_EXPECT_EQ(mem.read32(0x44000100u), 0x12345678u);

    // Main RAM 64 MiB upper bank + uncached mirror (0x48000000) + KSEG0 (0x88000000).
    mem.write16(0x0BFFFFFEu, 0xBEEFu);
    P5_EXPECT_EQ(mem.read16(0x4BFFFFFEu), 0xBEEFu);
    P5_EXPECT_EQ(mem.read16(0x8BFFFFFEu), 0xBEEFu);

    // Out-of-bounds read triggers fault counter without crashing.
    P5_EXPECT_EQ(mem.bus_fault_count(), 0u);
    P5_EXPECT_EQ(mem.read32(0x0C000000u), 0u);
    P5_EXPECT_EQ(mem.bus_fault_count(), 1u);
}

P5_TEST(memory_psp1000_32mb_limit) {
    PspMemory mem(RamModel::Psp1000_32MB);
    P5_EXPECT_TRUE(mem.is_valid_range(0x09FFFFFCu, 4u));
    P5_EXPECT_TRUE(!mem.is_valid_range(0x0A000000u, 4u));
}
