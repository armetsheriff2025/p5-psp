#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace p5psp::core {

/// Clean-room FIPS 180-4 SHA-1 streaming hasher (zero heap allocation).
class Sha1 {
public:
    Sha1() noexcept { reset(); }

    void reset() noexcept;
    void update(const uint8_t* data, size_t len) noexcept;
    void finalize(uint8_t out_digest[20]) noexcept;

private:
    void compress_block(const uint8_t block[64]) noexcept;

    uint32_t state_[5]{};
    uint64_t bit_count_ = 0u;
    uint8_t buffer_[64]{};
    size_t buf_len_ = 0u;
};

/// Clean-room FIPS 197 AES-128 cipher context (zero heap allocation).
class Aes128 {
public:
    void set_key(const uint8_t key[16]) noexcept;

    void encrypt_block(const uint8_t in[16], uint8_t out[16]) const noexcept;
    void decrypt_block(const uint8_t in[16], uint8_t out[16]) const noexcept;

    /// AES-128-CBC encrypt with zero IV (len must be a multiple of 16). Safe for in-place.
    void cbc_encrypt_zero_iv(const uint8_t* in, uint8_t* out, size_t len) const noexcept;

    /// AES-128-CBC decrypt with zero IV. Writes up to `out_len` bytes while consuming
    /// `((out_len + 15) & ~15)` ciphertext bytes. Safe for in-place when `out_len` is 16-aligned.
    void cbc_decrypt_zero_iv(const uint8_t* in, uint8_t* out, size_t out_len) const noexcept;

    /// RFC 4493 AES-128-CMAC over arbitrary message length.
    void cmac(const uint8_t* data, size_t len, uint8_t out_mac[16]) const noexcept;

private:
    uint32_t round_keys_[44]{};
};

enum class KirkStatus : int32_t {
    Ok = 0,
    InvalidMode = 1,
    HeaderHashInvalid = 2,
    DataHashInvalid = 3,
    InvalidSize = 4,
    InvalidKeySlot = 5,
};

struct KirkCmd1Header {
    uint8_t aes_key[16];
    uint8_t cmac_key[16];
    uint8_t cmac_header_hash[16];
    uint8_t cmac_data_hash[16];
    uint8_t unused[32];
    uint32_t mode;
    uint8_t ecdsa_hash;
    uint8_t unk3[11];
    uint32_t data_size;
    uint32_t data_offset;
    uint8_t unk4[8];
    uint8_t unk5[16];
};
static_assert(sizeof(KirkCmd1Header) == 0x90u, "KirkCmd1Header must be 0x90 bytes");

/// Clean-room PSP KIRK cryptographic engine (CMD 0/1/4/7/10/11/14).
class KirkEngine {
public:
    static constexpr uint32_t kKeySlotCount = 0x80u;
    static constexpr uint32_t kModeCmd1 = 1u;
    static constexpr uint32_t kModeEncryptCbc = 4u;
    static constexpr uint32_t kModeDecryptCbc = 5u;

    KirkEngine() noexcept;

    [[nodiscard]] static const uint8_t* key_slot(uint32_t slot) noexcept;

    /// KIRK CMD 4: AES-128-CBC encrypt with zero IV using a hardware key slot.
    [[nodiscard]] KirkStatus cmd4_encrypt_cbc(uint8_t* dst,
                                              const uint8_t* src,
                                              size_t len,
                                              uint32_t keyslot) const noexcept;

    /// KIRK CMD 7: AES-128-CBC decrypt with zero IV using a hardware key slot.
    [[nodiscard]] KirkStatus cmd7_decrypt_cbc(uint8_t* dst,
                                              const uint8_t* src,
                                              size_t len,
                                              uint32_t keyslot) const noexcept;

    /// KIRK CMD 10: Verify CMAC header + data hashes on a KIRK CMD1 block.
    [[nodiscard]] KirkStatus cmd10_verify_cmac(const uint8_t* src, size_t src_len) const noexcept;

    /// KIRK CMD 1: Decrypt private KIRK1 container into dst.
    [[nodiscard]] KirkStatus cmd1_decrypt(uint8_t* dst,
                                          size_t dst_cap,
                                          const uint8_t* src,
                                          size_t src_len) const noexcept;

    /// KIRK CMD 0: Encrypt a plaintext payload into a valid CMAC-signed KIRK1 container (for tests/tools).
    [[nodiscard]] KirkStatus cmd0_encrypt(uint8_t* dst,
                                          size_t dst_cap,
                                          const uint8_t* plain,
                                          uint32_t plain_size,
                                          uint32_t data_offset,
                                          const uint8_t aes_key[16],
                                          const uint8_t cmac_key[16],
                                          const uint8_t* prefix_data = nullptr) const noexcept;

    /// KIRK CMD 11: Compute SHA-1 digest.
    static void cmd11_sha1(const uint8_t* src, size_t src_len, uint8_t out_digest[20]) noexcept;

    /// KIRK CMD 14: Fill buffer with deterministic SHA-1-based PRNG bytes.
    void cmd14_prng(uint8_t* dst, size_t len) noexcept;

    /// Parsed metadata for a Sony PSP NPDRM/DNAS PGD (`\0PGD`) encrypted stream.
    struct PgdHeaderInfo {
        bool valid = false;
        uint32_t key_index = 0u;
        uint32_t drm_type = 0u;
        uint32_t data_size = 0u;
        uint32_t block_size = 0u;
        uint32_t data_offset = 0u;
        uint8_t vkey[16]{};
        uint8_t data_key[16]{};
    };

    /// Parse & validate a 0x90-byte PSP PGD header (recovering vkey via BBMac if optional_vkey is null/unmatched).
    [[nodiscard]] bool pgd_parse_header(const uint8_t hdr_0x90[0x90],
                                        const uint8_t* optional_vkey,
                                        PgdHeaderInfo& out) const noexcept;

    /// Decrypt (or encrypt — XOR stream is symmetric) a 16-byte-aligned slice of PGD payload.
    void pgd_crypt_aligned(const PgdHeaderInfo& pgd,
                           uint32_t aligned_data_offset,
                           const uint8_t* src,
                           uint8_t* dst,
                           size_t len) const noexcept;

    /// AMCTRL BB-Cipher (type 1) symmetric XOR stream helper (exposed for PGD parsing & unit tests).
    void amctrl_bbcipher_crypt(const uint8_t hkey[16],
                               const uint8_t vkey[16],
                               uint32_t seed_in,
                               const uint8_t* src,
                               uint8_t* dst,
                               size_t len) const noexcept;

    /// AMCTRL BB-MAC (type 1) final MAC computation over a 16-byte-aligned buffer.
    void amctrl_bbmac_compute(const uint8_t* data,
                              size_t len,
                              const uint8_t vkey[16],
                              uint8_t out_mac[16]) const noexcept;

private:
    Aes128 kirk1_aes_{};
    std::array<uint8_t, 20u> prng_state_{};
    uint32_t prng_counter_ = 0u;
};

}  // namespace p5psp::core
