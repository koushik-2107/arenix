#pragma once

#include "arenix/region.hpp"

#include <cstddef>

namespace arenix {

/// Cache-line-isolated per-thread Region wrapper for lock-free multi-core scaling.
/// Each thread owns an independent Region with zero mutex or atomic contention on
/// the allocation hot path.
struct alignas(Region::kCacheLine) AlignedRegionSlot {
    Region region;

    explicit AlignedRegionSlot(std::size_t initial_capacity,
                               GrowthPolicy policy,
                               std::size_t max_block_size,
                               ResetPolicy reset_policy) noexcept
        : region(initial_capacity, policy, max_block_size, reset_policy) {}
};

/// Returns the calling thread's dedicated cache-line-aligned Region.
/// The parameters are used only on the first call on a given thread.
[[nodiscard]] inline Region& thread_local_region(
    std::size_t initial_capacity = 64ULL * 1024,
    GrowthPolicy policy = GrowthPolicy::Geometric2x,
    std::size_t max_block_size = Region::kDefaultMaxBlock,
    ResetPolicy reset_policy = ResetPolicy::RetainBlocks) noexcept {
    thread_local AlignedRegionSlot slot(
        initial_capacity, policy, max_block_size, reset_policy);
    return slot.region;
}

/// Convenience class mirroring a thread-local arena handle.
class ThreadLocalRegion {
public:
    static constexpr std::size_t kDefaultCapacity = 64ULL * 1024;

    [[nodiscard]] static Region& current(
        std::size_t initial_capacity = kDefaultCapacity,
        GrowthPolicy policy = GrowthPolicy::Geometric2x,
        std::size_t max_block_size = Region::kDefaultMaxBlock,
        ResetPolicy reset_policy = ResetPolicy::RetainBlocks) noexcept {
        return thread_local_region(initial_capacity, policy, max_block_size, reset_policy);
    }

    [[nodiscard]] static void* allocate(
        std::size_t size,
        std::size_t alignment = alignof(std::max_align_t)) noexcept {
        return current().allocate(size, alignment);
    }

    static void reset() noexcept { current().reset(); }
};

}  // namespace arenix
