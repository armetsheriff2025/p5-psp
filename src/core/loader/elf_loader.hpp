#pragma once

#include <cstddef>
#include <cstdint>

#include "core/memory/psp_memory.hpp"

namespace p5psp::core {

enum class ElfLoadStatus {
    Ok = 0,
    InvalidHeader,
    UnsupportedArchitecture,
    EncryptedPspPrx,
    OutOfBoundsSegment,
    RelocationError,
};

struct ImportLibraryInfo {
    char name[32]{};
    uint32_t nid_table_addr = 0u;
    uint32_t func_table_addr = 0u;
    uint16_t func_count = 0u;
    uint8_t var_count = 0u;
};

struct LoadedElfInfo {
    static constexpr size_t kMaxImportLibraries = 64u;

    ElfLoadStatus status = ElfLoadStatus::InvalidHeader;
    bool is_prx = false;
    bool was_encrypted_prx = false;
    uint32_t prx_tag = 0u;
    uint32_t entry_pc = 0u;
    uint32_t gp_value = 0u;
    uint32_t load_base = 0u;
    uint32_t image_end = 0u;
    uint32_t segment_count = 0u;
    uint32_t reloc_count = 0u;
    uint32_t total_imported_funcs = 0u;
    uint16_t mod_attribute = 0u;
    char mod_name[32]{};
    ImportLibraryInfo libraries[kMaxImportLibraries]{};
    uint32_t library_count = 0u;
};

/// Inspect whether a buffer begins with an encrypted "~PSP" or "~SCE"-wrapped PRX header.
[[nodiscard]] bool is_encrypted_psp_prx(const uint8_t* data, size_t size) noexcept;

/// Return true if data begins with "\x7FELF", "~PSP", or "~SCE" (i.e. not a zeroed retail BOOT.BIN).
[[nodiscard]] bool is_runnable_psp_binary(const uint8_t* data, size_t size) noexcept;

/// Load a plaintext 32-bit little-endian MIPS ELF or relocatable PSP PRX (e_type == 0xFFA0)
/// into PspMemory, apply PRX relocations relative to load_base, read SceModuleInfo, and
/// scan PSP NID import stub tables without heap allocation.
[[nodiscard]] LoadedElfInfo load_psp_elf(const uint8_t* data,
                                           size_t size,
                                           PspMemory& mem,
                                           uint32_t prx_load_base = 0x08804000u) noexcept;

/// Patch every discovered PSP NID import stub slot in PspMemory to `[jr $ra; syscall (base + idx)]`
/// and return the total number of stub slots patched.
[[nodiscard]] uint32_t patch_import_stubs_with_syscalls(const LoadedElfInfo& info,
                                                        PspMemory& mem,
                                                        uint32_t syscall_base = 0x00010000u) noexcept;

}  // namespace p5psp::core