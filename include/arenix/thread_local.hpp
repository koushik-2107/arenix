#pragma once

#include "arenix/region.hpp"

#include <cstddef>
#include <mutex>
#include <vector>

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

/// Cross-thread pool of movable Region instances for async / work-stealing task
/// pipelines where tasks acquire an arena, run across threads, and recycle it.
class RegionPool {
public:
    /// RAII lease that automatically resets and returns a Region to its pool.
    class Lease {
    public:
        Lease(RegionPool& pool, Region&& region) noexcept
            : pool_(&pool), region_(std::move(region)), active_(true) {}

        ~Lease() noexcept { release(); }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        Lease(Lease&& other) noexcept
            : pool_(other.pool_), region_(std::move(other.region_)), active_(other.active_) {
            other.pool_ = nullptr;
            other.active_ = false;
        }

        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                pool_ = other.pool_;
                region_ = std::move(other.region_);
                active_ = other.active_;
                other.pool_ = nullptr;
                other.active_ = false;
            }
            return *this;
        }

        [[nodiscard]] Region& get() noexcept { return region_; }
        [[nodiscard]] Region& operator*() noexcept { return region_; }
        [[nodiscard]] Region* operator->() noexcept { return &region_; }

        void release() noexcept {
            if (active_ && pool_) {
                active_ = false;
                pool_->release(std::move(region_));
            }
        }

    private:
        RegionPool* pool_ = nullptr;
        Region region_{0};
        bool active_ = false;
    };

    explicit RegionPool(std::size_t default_capacity = 64ULL * 1024,
                        GrowthPolicy policy = GrowthPolicy::Geometric2x,
                        std::size_t max_block_size = Region::kDefaultMaxBlock,
                        ResetPolicy reset_policy = ResetPolicy::RetainBlocks,
                        std::size_t max_pooled = 64) noexcept
        : default_capacity_(default_capacity),
          policy_(policy),
          max_block_size_(max_block_size),
          reset_policy_(reset_policy),
          max_pooled_(max_pooled) {}

    RegionPool(const RegionPool&) = delete;
    RegionPool& operator=(const RegionPool&) = delete;

    [[nodiscard]] Region acquire() noexcept {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!pool_.empty()) {
                Region reg = std::move(pool_.back());
                pool_.pop_back();
                return reg;
            }
        }
        return Region(default_capacity_, policy_, max_block_size_, reset_policy_);
    }

    [[nodiscard]] Lease acquire_scoped() noexcept { return Lease(*this, acquire()); }

    void release(Region&& region) noexcept {
        if (!region.is_valid()) {
            return;
        }
        region.reset();
        std::lock_guard<std::mutex> lock(mu_);
        if (pool_.size() < max_pooled_) {
            try {
                pool_.push_back(std::move(region));
            } catch (...) {
                // On vector growth OOM, drop region cleanly.
            }
        }
    }

    [[nodiscard]] std::size_t pooled_count() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return pool_.size();
    }

private:
    mutable std::mutex mu_;
    std::vector<Region> pool_;
    std::size_t default_capacity_;
    GrowthPolicy policy_;
    std::size_t max_block_size_;
    ResetPolicy reset_policy_;
    std::size_t max_pooled_;
};

}  // namespace arenix
