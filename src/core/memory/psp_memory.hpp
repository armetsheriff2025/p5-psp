#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "platform/pal.hpp"

namespace p5psp::core {

/// Physical memory layout constants of the PlayStation Portable (Tachyon/Allegrex).
namespace psp_mem {
inline constexpr uint32_t kPhysMask = 0x1FFFFFFFu;

inline constexpr uint32_t kScratchpadBase = 0x00010000u;
inline constexpr uint32_t kScratchpadSize = 16u * 1024u;  // 16 KiB on-die SRAM

inline constexpr uint32_t kVramBase = 0x04000000u;
inline constexpr uint32_t kVramSize = 2u * 1024u * 1024u;       // 2 MiB eDRAM
inline constexpr uint32_t kVramWindowSize = 8u * 1024u * 1024u; // 4x mirrored region

inline constexpr uint32_t kMainRamBase = 0x08000000u;
inline constexpr uint32_t kMainRamSize1000 = 32u * 1024u * 1024u; // PSP-1000
inline constexpr uint32_t kMainRamSize2000 = 64u * 1024u * 1024u; // PSP-2000+
inline constexpr uint32_t kUserRamStart = 0x08800000u;
}  // namespace psp_mem

enum class RamModel : uint8_t {
    Psp1000_32MB = 0,
    Psp2000_64MB = 1,
};

/// Clean-room PSP physical memory bus backed by platform direct/host memory blocks.
class PspMemory {
public:
    explicit PspMemory(RamModel model = RamModel::Psp2000_64MB);
    ~PspMemory();

    PspMemory(const PspMemory&) = delete;
    PspMemory& operator=(const PspMemory&) = delete;

    void reset() noexcept;

    static constexpr uint32_t kFastPageShift = 14u;
    static constexpr uint32_t kFastPageSize = 1u << kFastPageShift;  // 16 KiB
    static constexpr uint32_t kFastPageMask = kFastPageSize - 1u;
    static constexpr uint32_t kFastMemLimit = 0x0C000000u;           // 192 MiB physical ceiling
    static constexpr size_t kFastPageCount = kFastMemLimit >> kFastPageShift;  // 12288 pages (96 KiB)

    [[nodiscard]] bool is_ready() const noexcept {
        return scratchpad_.data != nullptr && vram_.data != nullptr &&
               main_ram_.data != nullptr && fast_pages_ != nullptr;
    }

    /// Raw 16 KiB physical page pointer table for hot CPU interpreter/block-cache loops.
    [[nodiscard]] uint8_t* const* fast_page_table() const noexcept { return fast_pages_; }

    /// Inline Fastmem accessors (zero cross-TU call for valid aligned accesses; exact bus-fault fallback).
    [[nodiscard]] inline uint8_t fast_read8(uint32_t addr) const noexcept {
        const uint32_t phys = addr & psp_mem::kPhysMask;
        if (phys < kFastMemLimit) [[likely]] {
            if (const uint8_t* page = fast_pages_[phys >> kFastPageShift]) [[likely]] {
                return page[phys & kFastPageMask];
            }
        }
        return read8(addr);
    }

    [[nodiscard]] inline uint16_t fast_read16(uint32_t addr) const noexcept {
        const uint32_t phys = addr & psp_mem::kPhysMask;
        if (phys < kFastMemLimit && (phys & 1u) == 0u) [[likely]] {
            if (const uint8_t* page = fast_pages_[phys >> kFastPageShift]) [[likely]] {
                uint16_t value = 0u;
                std::memcpy(&value, page + (phys & kFastPageMask), sizeof(value));
                return value;
            }
        }
        return read16(addr);
    }

    [[nodiscard]] inline uint32_t fast_read32(uint32_t addr) const noexcept {
        const uint32_t phys = addr & psp_mem::kPhysMask;
        if (phys < kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
            if (const uint8_t* page = fast_pages_[phys >> kFastPageShift]) [[likely]] {
                uint32_t value = 0u;
                std::memcpy(&value, page + (phys & kFastPageMask), sizeof(value));
                return value;
            }
        }
        return read32(addr);
    }

    inline void fast_write8(uint32_t addr, uint8_t value) noexcept {
        const uint32_t phys = addr & psp_mem::kPhysMask;
        if (phys < kFastMemLimit) [[likely]] {
            if (uint8_t* page = fast_pages_[phys >> kFastPageShift]) [[likely]] {
                page[phys & kFastPageMask] = value;
                return;
            }
        }
        write8(addr, value);
    }

    inline void fast_write16(uint32_t addr, uint16_t value) noexcept {
        const uint32_t phys = addr & psp_mem::kPhysMask;
        if (phys < kFastMemLimit && (phys & 1u) == 0u) [[likely]] {
            if (uint8_t* page = fast_pages_[phys >> kFastPageShift]) [[likely]] {
                std::memcpy(page + (phys & kFastPageMask), &value, sizeof(value));
                return;
            }
        }
        write16(addr, value);
    }

    inline void fast_write32(uint32_t addr, uint32_t value) noexcept {
        const uint32_t phys = addr & psp_mem::kPhysMask;
        if (phys < kFastMemLimit && (phys & 3u) == 0u) [[likely]] {
            if (uint8_t* page = fast_pages_[phys >> kFastPageShift]) [[likely]] {
                std::memcpy(page + (phys & kFastPageMask), &value, sizeof(value));
                return;
            }
        }
        write32(addr, value);
    }

    /// Strip MIPS KSEG0/KSEG1/uncached mirror bits into physical address space.
    [[nodiscard]] static constexpr uint32_t mask_address(uint32_t addr) noexcept {
        return addr & psp_mem::kPhysMask;
    }

    [[nodiscard]] bool is_valid_range(uint32_t addr, size_t size) const noexcept;

    [[nodiscard]] uint8_t read8(uint32_t addr) const noexcept;
    [[nodiscard]] uint16_t read16(uint32_t addr) const noexcept;
    [[nodiscard]] uint32_t read32(uint32_t addr) const noexcept;
    [[nodiscard]] uint64_t read64(uint32_t addr) const noexcept;

    void write8(uint32_t addr, uint8_t value) noexcept;
    void write16(uint32_t addr, uint16_t value) noexcept;
    void write32(uint32_t addr, uint32_t value) noexcept;
    void write64(uint32_t addr, uint64_t value) noexcept;

    bool read_bytes(uint32_t addr, void* dst, size_t size) const noexcept;
    bool write_bytes(uint32_t addr, const void* src, size_t size) noexcept;

    /// Return direct host pointer to translated region when contiguous within one bank.
    [[nodiscard]] uint8_t* translate(uint32_t addr, size_t size) noexcept;
    [[nodiscard]] const uint8_t* translate(uint32_t addr, size_t size) const noexcept;

    [[nodiscard]] uint32_t main_ram_size() const noexcept { return main_ram_size_; }
    [[nodiscard]] uint64_t bus_fault_count() const noexcept { return bus_faults_; }
    [[nodiscard]] uint32_t last_fault_addr() const noexcept { return last_fault_addr_; }

private:
    uint32_t main_ram_size_;
    mutable uint64_t bus_faults_ = 0;
    mutable uint32_t last_fault_addr_ = 0;

    platform::GuestMemoryBlock scratchpad_{};
    platform::GuestMemoryBlock vram_{};
    platform::GuestMemoryBlock main_ram_{};
    platform::GuestMemoryBlock fast_page_table_{};
    uint8_t** fast_pages_ = nullptr;
};

}  // namespace p5psp::core
