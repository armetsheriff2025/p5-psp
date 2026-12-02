#include "core/loader/disc_cache.hpp"

#include <algorithm>
#include <cstring>

namespace p5psp::core {

bool DiscCache::open(DiscStream backing,
                     size_t max_full_ram_bytes,
                     size_t lru_budget_bytes) noexcept {
    close();
    if (!backing.read || backing.size == 0u) {
        return false;
    }

    backing_ = backing;
    const uint64_t chunks64 = (backing.size + kChunkSize - 1u) >> kChunkShift;
    total_chunks_ = (chunks64 <= 0xFFFFFFFFu) ? static_cast<uint32_t>(chunks64) : 0xFFFFFFFFu;

    // Tier 1: Demand-paged full-ISO RAM residency (zero launch stall, zero evictions).
    if (max_full_ram_bytes > 0u &&
        backing.size <= static_cast<uint64_t>(max_full_ram_bytes) &&
        chunks64 <= static_cast<uint64_t>(kMaxFullChunks)) {
        const size_t alloc_bytes = static_cast<size_t>(chunks64) * kChunkSize;
        mem_ = platform::allocate_guest_memory(alloc_bytes);
        if (mem_.data != nullptr) {
            mode_ = DiscCacheMode::DemandFullRam;
            full_loaded_bits_.fill(0u);
            return true;
        }
    }

    // Tier 2: 4-way set-associative LRU block cache.
    const size_t min_lru_bytes = static_cast<size_t>(kLruWays) * kChunkSize;
    if (lru_budget_bytes >= min_lru_bytes) {
        const size_t max_sets_by_budget = lru_budget_bytes / min_lru_bytes;
        uint32_t sets = 1u;
        while ((sets << 1) <= kMaxLruSets && static_cast<size_t>(sets << 1) <= max_sets_by_budget) {
            sets <<= 1;
        }
        const size_t alloc_bytes = static_cast<size_t>(sets) * min_lru_bytes;
        mem_ = platform::allocate_guest_memory(alloc_bytes);
        if (mem_.data != nullptr) {
            mode_ = DiscCacheMode::LruBlockCache;
            lru_sets_ = sets;
            lru_clock_ = 0u;
            lru_meta_.fill(LruEntry{});
            return true;
        }
    }

    // Tier 3: Transparent passthrough fallback.
    mode_ = DiscCacheMode::Passthrough;
    return true;
}

void DiscCache::close() noexcept {
    if (mem_.data != nullptr) {
        platform::free_guest_memory(mem_);
    }
    backing_ = DiscStream{};
    mode_ = DiscCacheMode::Passthrough;
    total_chunks_ = 0u;
    lru_sets_ = 0u;
    lru_clock_ = 0u;
    hits_ = 0u;
    misses_ = 0u;
    full_loaded_bits_.fill(0u);
    lru_meta_.fill(LruEntry{});
}

DiscStream DiscCache::stream() noexcept {
    return DiscStream{
        .read = &DiscCache::read_callback,
        .user_data = this,
        .size = backing_.size,
    };
}

const char* DiscCache::mode_name() const noexcept {
    switch (mode_) {
        case DiscCacheMode::DemandFullRam: return "FULL_RAM";
        case DiscCacheMode::LruBlockCache: return "LRU_CACHE";
        case DiscCacheMode::Passthrough:   return "PASSTHROUGH";
    }
    return "PASSTHROUGH";
}

bool DiscCache::read_callback(void* ctx, uint64_t offset, uint8_t* dst, size_t len) noexcept {
    if (!ctx) {
        return false;
    }
    return static_cast<DiscCache*>(ctx)->read_at(offset, dst, len);
}

const uint8_t* DiscCache::fetch_chunk(uint32_t chunk_idx) noexcept {
    const uint64_t chunk_off = static_cast<uint64_t>(chunk_idx) << kChunkShift;
    if (chunk_off >= backing_.size) {
        return nullptr;
    }
    const size_t valid_len = static_cast<size_t>(
        std::min<uint64_t>(kChunkSize, backing_.size - chunk_off));
    auto* const base = static_cast<uint8_t*>(mem_.data);

    if (mode_ == DiscCacheMode::DemandFullRam) {
        const uint32_t word_idx = chunk_idx >> 6;
        const uint64_t bit_mask = uint64_t{1u} << (chunk_idx & 63u);
        uint8_t* const slot_ptr = base + static_cast<size_t>(chunk_idx) * kChunkSize;
        if ((full_loaded_bits_[word_idx] & bit_mask) != 0u) {
            ++hits_;
            return slot_ptr;
        }
        if (!backing_.read(backing_.user_data, chunk_off, slot_ptr, valid_len)) {
            return nullptr;
        }
        full_loaded_bits_[word_idx] |= bit_mask;
        ++misses_;
        return slot_ptr;
    }

    if (mode_ == DiscCacheMode::LruBlockCache) {
        const uint32_t set_idx = chunk_idx & (lru_sets_ - 1u);
        const uint32_t set_base = set_idx * kLruWays;
        uint32_t victim_way = 0u;
        uint32_t oldest_use = 0xFFFFFFFFu;
        bool found_empty = false;

        for (uint32_t w = 0u; w < kLruWays; ++w) {
            LruEntry& e = lru_meta_[set_base + w];
            if (e.valid && e.chunk_idx == chunk_idx) {
                e.last_use = ++lru_clock_;
                ++hits_;
                return base + static_cast<size_t>(set_base + w) * kChunkSize;
            }
            if (!e.valid && !found_empty) {
                found_empty = true;
                victim_way = w;
            } else if (!found_empty && e.last_use < oldest_use) {
                oldest_use = e.last_use;
                victim_way = w;
            }
        }

        const uint32_t slot = set_base + victim_way;
        uint8_t* const slot_ptr = base + static_cast<size_t>(slot) * kChunkSize;
        if (!backing_.read(backing_.user_data, chunk_off, slot_ptr, valid_len)) {
            return nullptr;
        }
        lru_meta_[slot].chunk_idx = chunk_idx;
        lru_meta_[slot].last_use = ++lru_clock_;
        lru_meta_[slot].valid = true;
        ++misses_;
        return slot_ptr;
    }

    return nullptr;
}

bool DiscCache::read_at(uint64_t offset, uint8_t* dst, size_t len) noexcept {
    if (!backing_.read || !dst) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    if (offset > backing_.size || static_cast<uint64_t>(len) > backing_.size - offset) {
        return false;
    }
    if (mode_ == DiscCacheMode::Passthrough) {
        ++misses_;
        return backing_.read(backing_.user_data, offset, dst, len);
    }

    size_t done = 0u;
    while (done < len) {
        const uint64_t cur = offset + done;
        const uint32_t chunk_idx = static_cast<uint32_t>(cur >> kChunkShift);
        const size_t chunk_off = static_cast<size_t>(cur & (kChunkSize - 1u));
        const size_t step = std::min(len - done, kChunkSize - chunk_off);

        const uint8_t* const chunk_ptr = fetch_chunk(chunk_idx);
        if (!chunk_ptr) {
            return false;
        }
        std::memcpy(dst + done, chunk_ptr + chunk_off, step);
        done += step;
    }
    return true;
}

}  // namespace p5psp::core
