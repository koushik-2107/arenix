#pragma once

#include "arenix/region.hpp"

#include <memory_resource>
#include <new>

namespace arenix {

/// Drop-in std::pmr::memory_resource adapter backed by an arenix::Region.
/// Allows standard containers (std::pmr::vector, std::pmr::string, etc.)
/// to allocate directly from an Arenix region without rewriting container code.
/// Note: Individual deallocations are no-ops; reclaim memory via Region::reset()
/// or Region::rollback().
class RegionResource final : public std::pmr::memory_resource {
public:
    explicit RegionResource(Region& region) noexcept : region_(&region) {}

    [[nodiscard]] Region& region() noexcept { return *region_; }
    [[nodiscard]] const Region& region() const noexcept { return *region_; }

private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        void* ptr = region_->allocate(bytes, alignment);
        if (!ptr) {
            throw std::bad_alloc();
        }
        return ptr;
    }

    void do_deallocate(void* /*p*/, std::size_t /*bytes*/, std::size_t /*alignment*/) override {
        // Region allocators reclaim memory in bulk via reset() or rollback().
    }

    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }

    Region* region_;
};

}  // namespace arenix
