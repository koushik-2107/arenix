#pragma once

#include "arenix/region.hpp"

#include <cstddef>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

namespace arenix {

/// Non-virtual C++20 STL allocator backed directly by an arenix::Region.
/// Unlike RegionResource (std::pmr::memory_resource), allocate() avoids virtual
/// dispatch overhead. Individual deallocations are no-ops; reclaim memory in bulk
/// via Region::reset() or Region::rollback().
template <typename T>
class RegionAllocator {
public:
    using value_type = T;
    using is_always_equal = std::false_type;

    explicit RegionAllocator(Region& region) noexcept : region_(&region) {}

    template <typename U>
    RegionAllocator(const RegionAllocator<U>& other) noexcept : region_(other.region()) {}

    [[nodiscard]] T* allocate(std::size_t count) {
        if (count == 0) {
            return nullptr;
        }
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            throw std::bad_alloc();
        }
        void* ptr = region_->allocate(count * sizeof(T), alignof(T));
        if (!ptr) {
            throw std::bad_alloc();
        }
        return static_cast<T*>(ptr);
    }

    void deallocate(T* /*ptr*/, std::size_t /*count*/) noexcept {
        // Bulk reclamation happens via Region::reset() / Region::rollback().
    }

    [[nodiscard]] Region* region() const noexcept { return region_; }

    template <typename U>
    [[nodiscard]] bool operator==(const RegionAllocator<U>& other) const noexcept {
        return region_ == other.region();
    }

    template <typename U>
    [[nodiscard]] bool operator!=(const RegionAllocator<U>& other) const noexcept {
        return !(*this == other);
    }

private:
    Region* region_;
};

/// Opt-in wrapper around arenix::Region that tracks non-trivial destructors in an
/// intrusive LIFO list allocated inside the same region. Guarantees safe unwinding
/// on rollback(), reset(), and scope exit with zero overhead on plain Region.
class ScopedRegion {
public:
    struct DestroyNode {
        void (*destroy)(void*) noexcept = nullptr;
        void* object = nullptr;
        DestroyNode* next = nullptr;
    };

    struct ScopedCheckpoint {
        Checkpoint cp{};
        DestroyNode* destroy_head = nullptr;
    };

    explicit ScopedRegion(Region& region) noexcept : region_(&region) {}

    ~ScopedRegion() noexcept { reset(); }

    ScopedRegion(const ScopedRegion&) = delete;
    ScopedRegion& operator=(const ScopedRegion&) = delete;
    ScopedRegion(ScopedRegion&&) = delete;
    ScopedRegion& operator=(ScopedRegion&&) = delete;

    [[nodiscard]] Region& region() noexcept { return *region_; }
    [[nodiscard]] const Region& region() const noexcept { return *region_; }
    [[nodiscard]] std::size_t managed_count() const noexcept { return managed_count_; }

    /// Constructs T inside the region and registers its destructor if non-trivial.
    /// Rolls back cleanly if T's constructor throws or allocation fails.
    template <typename T, typename... Args>
    [[nodiscard]] T* construct_managed(Args&&... args) {
        if constexpr (std::is_trivially_destructible_v<T>) {
            return region_->construct<T>(std::forward<Args>(args)...);
        } else {
            const Checkpoint cp = region_->checkpoint();
            auto* node = static_cast<DestroyNode*>(
                region_->allocate(sizeof(DestroyNode), alignof(DestroyNode)));
            if (!node) {
                return nullptr;
            }
            void* mem = region_->allocate(sizeof(T), alignof(T));
            if (!mem) {
                (void)region_->rollback(cp);
                return nullptr;
            }
            T* obj = nullptr;
            try {
                obj = ::new (mem) T(std::forward<Args>(args)...);
            } catch (...) {
                (void)region_->rollback(cp);
                throw;
            }
            node->destroy = [](void* p) noexcept { static_cast<T*>(p)->~T(); };
            node->object = obj;
            node->next = destroy_head_;
            destroy_head_ = node;
            ++managed_count_;
            return obj;
        }
    }

    [[nodiscard]] ScopedCheckpoint checkpoint() noexcept {
        return ScopedCheckpoint{region_->checkpoint(), destroy_head_};
    }

    bool rollback(const ScopedCheckpoint& scp) noexcept {
        if (scp.cp.owner_id != region_->id() || scp.cp.reset_epoch != region_->reset_epoch() ||
            !scp.cp.block) {
            return false;
        }
        const Stats st = region_->stats();
        if (scp.cp.used_bytes > st.used_bytes || scp.cp.alignment_padding > st.alignment_padding) {
            return false;
        }
        // Verify target node lies in the active managed destructor chain before unwinding.
        if (scp.destroy_head != destroy_head_) {
            bool reachable = (scp.destroy_head == nullptr);
            if (!reachable) {
                for (DestroyNode* cur = destroy_head_; cur != nullptr; cur = cur->next) {
                    if (cur == scp.destroy_head) {
                        reachable = true;
                        break;
                    }
                }
            }
            if (!reachable) {
                return false;
            }
        }
        // Unlink and run LIFO destructors BEFORE releasing backing memory so objects are
        // never double-destroyed even if the underlying region rollback unexpectedly fails.
        std::size_t popped = 0;
        DestroyNode* cur = destroy_head_;
        destroy_head_ = scp.destroy_head;
        while (cur && cur != scp.destroy_head) {
            DestroyNode* next = cur->next;
            cur->destroy(cur->object);
            cur = next;
            ++popped;
        }
        managed_count_ = managed_count_ >= popped ? (managed_count_ - popped) : 0;
        return region_->rollback(scp.cp);
    }

    /// Runs all registered destructors in LIFO order before resetting the region.
    void reset() noexcept {
        unwind_to(nullptr);
        region_->reset();
    }

private:
    void unwind_to(DestroyNode* target) noexcept {
        while (destroy_head_ && destroy_head_ != target) {
            DestroyNode* node = destroy_head_;
            destroy_head_ = node->next;
            if (managed_count_ > 0) {
                --managed_count_;
            }
            node->destroy(node->object);
        }
    }

    Region* region_;
    DestroyNode* destroy_head_ = nullptr;
    std::size_t managed_count_ = 0;
};

}  // namespace arenix
