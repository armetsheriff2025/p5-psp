#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "core/loader/iso_loader.hpp"
#include "platform/pal.hpp"

namespace p5psp::core {

enum class DiscCacheMode : uint8_t {
    Passthrough = 0u,
    LruBlockCache = 1u,
    DemandFullRam = 2u,
};

/// Zero-heap, Direct-Memory-backed UMD ISO/CSO read cache wrapping any DiscStream.
///
/// Strategy (automatic fallback):
///   1. DemandFullRam: For images <= max_full_ram_bytes (up to 2 GiB), allocates one
///      backing buffer via platform::allocate_guest_memory() and demand-pages 64 KiB
///      chunks (32 UMD sectors per read) with zero startup stall and zero evictions.
///   2. LruBlockCache: 4-way set-associative LRU cache of 64 KiB blocks (up to 64 MiB)
///      when full-image residency exceeds budget or allocation fails.
///   3. Passthrough: Transparent fallback to the underlying DiscStream.
class DiscCache {
public:
    static constexpr uint32_t kChunkShift = 16u;
    static constexpr size_t kChunkSize = size_t{1u} << kChunkShift;  // 64 KiB (32 UMD sectors)
    static constexpr uint32_t kMaxFullChunks = 32768u;               // 32768 * 64 KiB = 2 GiB max
    static constexpr uint32_t kLruWays = 4u;
    static constexpr uint32_t kMaxLruSets = 256u;                    // 256 * 4 * 64 KiB = 64 MiB max
    static constexpr uint32_t kMaxLruBlocks = kMaxLruSets * kLruWays;

    static constexpr size_t kDefaultFullRamLimit = size_t{2048u} * 1024u * 1024u;  // 2.0 GiB (covers full 1.8 GB UMDs)
    static constexpr size_t kDefaultLruBudget = size_t{64u} * 1024u * 1024u;       // 64 MiB

    DiscCache() noexcept = default;
    ~DiscCache() = default;  // Trivially destructible for PS5 BSS (call close() explicitly)

    DiscCache(const DiscCache&) = delete;
    DiscCache& operator=(const DiscCache&) = delete;

    /// Attach to an underlying DiscStream and allocate cache backing memory.
    /// Always succeeds as long as backing is valid (falls back to Passthrough if DMEM is unavailable).
    bool open(DiscStream backing,
              size_t max_full_ram_bytes = kDefaultFullRamLimit,
              size_t lru_budget_bytes = kDefaultLruBudget) noexcept;

    /// Release backing Direct Memory and reset statistics.
    void close() noexcept;

    /// Return a drop-in DiscStream suitable for IsoImage::open().
    [[nodiscard]] DiscStream stream() noexcept;

    /// Read len bytes at offset through the cache.
    [[nodiscard]] bool read_at(uint64_t offset, uint8_t* dst, size_t len) noexcept;

    [[nodiscard]] DiscCacheMode mode() const noexcept { return mode_; }
    [[nodiscard]] const char* mode_name() const noexcept;
    [[nodiscard]] size_t cache_bytes() const noexcept { return mem_.size; }
    [[nodiscard]] uint64_t hit_count() const noexcept { return hits_; }
    [[nodiscard]] uint64_t miss_count() const noexcept { return misses_; }

private:
    struct LruEntry {
        uint32_t chunk_idx = 0u;
        uint32_t last_use = 0u;
        bool valid = false;
    };

    [[nodiscard]] static bool read_callback(void* ctx, uint64_t offset, uint8_t* dst, size_t len) noexcept;
    [[nodiscard]] const uint8_t* fetch_chunk(uint32_t chunk_idx) noexcept;

    DiscStream backing_{};
    platform::GuestMemoryBlock mem_{};
    DiscCacheMode mode_ = DiscCacheMode::Passthrough;
    uint32_t total_chunks_ = 0u;
    uint32_t lru_sets_ = 0u;
    uint32_t lru_clock_ = 0u;
    uint64_t hits_ = 0u;
    uint64_t misses_ = 0u;

    std::array<uint64_t, kMaxFullChunks / 64u> full_loaded_bits_{};
    std::array<LruEntry, kMaxLruBlocks> lru_meta_{};
};

}  // namespace p5psp::core
