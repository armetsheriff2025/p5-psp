#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

enum class PrxDecryptStatus : int32_t {
    Ok = 0,
    NotEncrypted,
    InvalidHeader,
    UnsupportedTag,
    HashMismatch,
    KirkFailed,
    DecompressFailed,
    OutputBufferTooSmall,
};

struct PrxDecryptInfo {
    PrxDecryptStatus status = PrxDecryptStatus::InvalidHeader;
    uint32_t tag = 0u;
    uint16_t comp_attribute = 0u;
    uint32_t elf_size = 0u;
    uint32_t comp_size = 0u;
    uint8_t decrypt_mode = 0u;
    uint8_t matched_type = 0xFFu;
    bool had_sce_header = false;
    bool was_gzip = false;
    char mod_name[32]{};
};

/// Return true if data begins with a "~PSP" or "~SCE"-wrapped "~PSP" header.
[[nodiscard]] bool is_psp_or_sce_encrypted(const uint8_t* data, size_t size) noexcept;

/// Compute the minimum output buffer capacity required to decrypt (and decompress if gzipped)
/// a "~PSP" or "~SCE" module into a plaintext ELF. Returns 0 if not a valid encrypted PRX.
[[nodiscard]] size_t prx_required_output_size(const uint8_t* data, size_t size) noexcept;

/// Decrypt a "~PSP" (or "~SCE"-wrapped "~PSP") executable/PRX into out_data.
/// Automatically decompresses gzip-compressed payloads (comp_attribute & 1).
/// Safe when out_data == in_data if out_cap >= prx_required_output_size(in_data, in_size).
[[nodiscard]] PrxDecryptStatus decrypt_psp_prx(const uint8_t* in_data,
                                               size_t in_size,
                                               uint8_t* out_data,
                                               size_t out_cap,
                                               size_t* out_size,
                                               PrxDecryptInfo* out_info = nullptr) noexcept;

}  // namespace p5psp::core
