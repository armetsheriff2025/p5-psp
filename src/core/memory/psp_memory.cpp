#include "core/memory/psp_memory.hpp"

#include <cstring>

namespace p5psp::core {

PspMemory::PspMemory(RamModel model)
    : main_ram_size_(model == RamModel::Psp1000_32MB ? psp_mem::kMainRamSize1000
                                                    : psp_mem::kMainRamSize2000),
      scratchpad_(platform::allocate_guest_memory(psp_mem::kScratchpadSize)),
      vram_(platform::allocate_guest_memory(psp_mem::kVramSize)),
      main_ram_(platform::allocate_guest_memory(main_ram_size_)),
      fast_page_table_(platform::allocate_guest_memory(kFastPageCount * sizeof(uint8_t*))),
      fast_pages_(static_cast<uint8_t**>(fast_page_table_.data)) {
    if (fast_pages_) {
        if (scratchpad_.data) {
            fast_pages_[psp_mem::kScratchpadBase >> kFastPageShift] = static_cast<uint8_t*>(scratchpad_.data);
        }
        if (vram_.data) {
            auto* vram_base = static_cast<uint8_t*>(vram_.data);
            const uint32_t vram_first = psp_mem::kVramBase >> kFastPageShift;
            const uint32_t vram_pages = psp_mem::kVramWindowSize >> kFastPageShift;
            const uint32_t vram_phys_mask = (psp_mem::kVramSize >> kFastPageShift) - 1u;
            for (uint32_t i = 0u; i < vram_pages; ++i) {
                fast_pages_[vram_first + i] = vram_base + ((i & vram_phys_mask) << kFastPageShift);
            }
        }
        if (main_ram_.data) {
            auto* ram_base = static_cast<uint8_t*>(main_ram_.data);
            const uint32_t ram_first = psp_mem::kMainRamBase >> kFastPageShift;
            const uint32_t ram_pages = main_ram_size_ >> kFastPageShift;
            for (uint32_t i = 0u; i < ram_pages; ++i) {
                fast_pages_[ram_first + i] = ram_base + (static_cast<size_t>(i) << kFastPageShift);
            }
        }
    }
}

PspMemory::~PspMemory() {
    fast_pages_ = nullptr;
    platform::free_guest_memory(fast_page_table_);
    platform::free_guest_memory(main_ram_);
    platform::free_guest_memory(vram_);
    platform::free_guest_memory(scratchpad_);
}

void PspMemory::reset() noexcept {
    if (scratchpad_.data) {
        std::memset(scratchpad_.data, 0, psp_mem::kScratchpadSize);
    }
    if (vram_.data) {
        std::memset(vram_.data, 0, psp_mem::kVramSize);
    }
    if (main_ram_.data) {
        std::memset(main_ram_.data, 0, main_ram_size_);
    }
    bus_faults_ = 0;
    last_fault_addr_ = 0;
}

uint8_t* PspMemory::translate(uint32_t addr, size_t size) noexcept {
    return const_cast<uint8_t*>(static_cast<const PspMemory*>(this)->translate(addr, size));
}

const uint8_t* PspMemory::translate(uint32_t addr, size_t size) const noexcept {
    if (size == 0) {
        return nullptr;
    }

    const uint32_t phys = mask_address(addr);

    if (scratchpad_.data &&
        phys >= psp_mem::kScratchpadBase &&
        phys - psp_mem::kScratchpadBase <= psp_mem::kScratchpadSize &&
        size <= psp_mem::kScratchpadSize - (phys - psp_mem::kScratchpadBase)) {
        return static_cast<const uint8_t*>(scratchpad_.data) + (phys - psp_mem::kScratchpadBase);
    }

    if (vram_.data &&
        phys >= psp_mem::kVramBase &&
        phys - psp_mem::kVramBase < psp_mem::kVramWindowSize) {
        // PSP eDRAM repeats every 2 MiB inside the 8 MiB VRAM aperture.
        const uint32_t vram_offset = (phys - psp_mem::kVramBase) & (psp_mem::kVramSize - 1u);
        if (size <= psp_mem::kVramSize - vram_offset) {
            return static_cast<const uint8_t*>(vram_.data) + vram_offset;
        }
        return nullptr;
    }

    if (main_ram_.data &&
        phys >= psp_mem::kMainRamBase &&
        phys - psp_mem::kMainRamBase <= main_ram_size_ &&
        size <= main_ram_size_ - (phys - psp_mem::kMainRamBase)) {
        return static_cast<const uint8_t*>(main_ram_.data) + (phys - psp_mem::kMainRamBase);
    }

    return nullptr;
}

bool PspMemory::is_valid_range(uint32_t addr, size_t size) const noexcept {
    return translate(addr, size) != nullptr;
}

uint8_t PspMemory::read8(uint32_t addr) const noexcept {
    const uint8_t* ptr = translate(addr, sizeof(uint8_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return 0;
    }
    return *ptr;
}

uint16_t PspMemory::read16(uint32_t addr) const noexcept {
    const uint8_t* ptr = translate(addr, sizeof(uint16_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return 0;
    }
    uint16_t value = 0;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

uint32_t PspMemory::read32(uint32_t addr) const noexcept {
    const uint8_t* ptr = translate(addr, sizeof(uint32_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return 0;
    }
    uint32_t value = 0;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

uint64_t PspMemory::read64(uint32_t addr) const noexcept {
    const uint8_t* ptr = translate(addr, sizeof(uint64_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return 0;
    }
    uint64_t value = 0;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

void PspMemory::write8(uint32_t addr, uint8_t value) noexcept {
    uint8_t* ptr = translate(addr, sizeof(uint8_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return;
    }
    *ptr = value;
}

void PspMemory::write16(uint32_t addr, uint16_t value) noexcept {
    uint8_t* ptr = translate(addr, sizeof(uint16_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return;
    }
    std::memcpy(ptr, &value, sizeof(value));
}

void PspMemory::write32(uint32_t addr, uint32_t value) noexcept {
    uint8_t* ptr = translate(addr, sizeof(uint32_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return;
    }
    std::memcpy(ptr, &value, sizeof(value));
}

void PspMemory::write64(uint32_t addr, uint64_t value) noexcept {
    uint8_t* ptr = translate(addr, sizeof(uint64_t));
    if (!ptr) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return;
    }
    std::memcpy(ptr, &value, sizeof(value));
}

bool PspMemory::read_bytes(uint32_t addr, void* dst, size_t size) const noexcept {
    const uint8_t* ptr = translate(addr, size);
    if (!ptr || !dst) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return false;
    }
    std::memcpy(dst, ptr, size);
    return true;
}

bool PspMemory::write_bytes(uint32_t addr, const void* src, size_t size) noexcept {
    uint8_t* ptr = translate(addr, size);
    if (!ptr || !src) {
        ++bus_faults_;
        last_fault_addr_ = addr;
        return false;
    }
    std::memcpy(ptr, src, size);
    return true;
}

}  // namespace p5psp::core
