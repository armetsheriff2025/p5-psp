#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

/// Low-level byte reader callback for zero-allocation streaming ISO/CSO access.
using DiscReadCallback = bool (*)(void* user_data, uint64_t offset, uint8_t* dst, size_t len) noexcept;

struct DiscStream {
    DiscReadCallback read = nullptr;
    void* user_data = nullptr;
    uint64_t size = 0u;
};

struct IsoFileLocation {
    bool found = false;
    bool is_dir = false;
    uint32_t extent_lba = 0u;
    uint32_t size = 0u;
};

struct IsoDirEntry {
    char name[128]{};
    bool is_dir = false;
    uint32_t extent_lba = 0u;
    uint32_t size = 0u;
};

/// Clean-room UMD ISO9660 + CISO (.cso) reader.
class IsoImage {
public:
    static constexpr uint32_t kSectorSize = 2048u;

    IsoImage() = default;

    /// Open a raw .iso or compressed .cso stream and parse its ISO9660 Primary Volume Descriptor.
    [[nodiscard]] bool open(DiscStream stream) noexcept;

    /// Read one uncompressed 2048-byte UMD sector by logical block address.
    [[nodiscard]] bool read_sector(uint32_t lba, uint8_t* dst_2048) noexcept;

    /// Traverse ISO9660 directories for a path such as "PSP_GAME/SYSDIR/BOOT.BIN".
    [[nodiscard]] IsoFileLocation find_file(const char* path) noexcept;

    /// Read file contents described by loc into dst (up to cap bytes).
    [[nodiscard]] size_t read_file(const IsoFileLocation& loc, uint8_t* dst, size_t cap) noexcept;

    /// Enumerate directory entry at index inside an ISO9660 directory extent (0-based, includes '.'/'..').
    [[nodiscard]] bool read_dir_entry(const IsoFileLocation& dir_loc,
                                      uint32_t entry_index,
                                      IsoDirEntry& out) noexcept;

    [[nodiscard]] bool is_open() const noexcept { return valid_; }
    [[nodiscard]] bool is_cso() const noexcept { return cso_.enabled; }
    [[nodiscard]] const char* volume_id() const noexcept { return volume_id_; }
    [[nodiscard]] uint32_t volume_sector_count() const noexcept { return volume_space_size_; }

private:
    struct CsoHeader {
        bool enabled = false;
        uint64_t total_bytes = 0u;
        uint32_t block_size = kSectorSize;
        uint32_t block_count = 0u;
        uint8_t version = 0u;
        uint8_t align = 0u;
    };

    DiscStream stream_{};
    bool valid_ = false;
    char volume_id_[33]{};
    uint32_t volume_space_size_ = 0u;
    uint32_t root_lba_ = 0u;
    uint32_t root_size_ = 0u;
    CsoHeader cso_{};
};

/// Helper constructing a DiscStream over a contiguous in-memory buffer.
[[nodiscard]] DiscStream make_memory_disc_stream(const uint8_t* data, size_t size) noexcept;

}  // namespace p5psp::core