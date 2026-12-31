#include "arenix/arenix_c.h"
#include "arenix/region.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <new>

struct arenix_region {
    arenix::Region inner;

    arenix_region(std::size_t initial_capacity,
                  arenix::GrowthPolicy policy,
                  std::size_t max_block_size,
                  arenix::ResetPolicy reset_policy) noexcept
        : inner(initial_capacity, policy, max_block_size, reset_policy) {}
};

namespace {

arenix::GrowthPolicy from_c_policy(arenix_growth_policy_t policy) noexcept {
    switch (policy) {
        case ARENIX_GROWTH_NONE:
            return arenix::GrowthPolicy::None;
        case ARENIX_GROWTH_FIXED:
            return arenix::GrowthPolicy::Fixed;
        case ARENIX_GROWTH_GEOMETRIC_2X:
        default:
            return arenix::GrowthPolicy::Geometric2x;
    }
}

arenix::ResetPolicy from_c_reset_policy(arenix_reset_policy_t policy) noexcept {
    switch (policy) {
        case ARENIX_RESET_RELEASE_EXTRA_BLOCKS:
            return arenix::ResetPolicy::ReleaseExtraBlocks;
        case ARENIX_RESET_RETAIN_BLOCKS:
        default:
            return arenix::ResetPolicy::RetainBlocks;
    }
}

}  // namespace

extern "C" {

arenix_region_t* arenix_region_create_ex(size_t initial_capacity,
                                         arenix_growth_policy_t policy,
                                         size_t max_block_size,
                                         arenix_reset_policy_t reset_policy) {
    const std::size_t effective_max =
        max_block_size == 0 ? arenix::Region::kDefaultMaxBlock : max_block_size;
    auto* handle = new (std::nothrow) arenix_region(
        initial_capacity, from_c_policy(policy), effective_max, from_c_reset_policy(reset_policy));
    if (!handle || !handle->inner.is_valid()) {
        delete handle;
        return nullptr;
    }
    return handle;
}

arenix_region_t* arenix_region_create(size_t initial_capacity,
                                      arenix_growth_policy_t policy,
                                      size_t max_block_size) {
    return arenix_region_create_ex(
        initial_capacity, policy, max_block_size, ARENIX_RESET_RETAIN_BLOCKS);
}

void* arenix_region_alloc(arenix_region_t* region, size_t size, size_t alignment) {
    if (!region) {
        return nullptr;
    }
    const std::size_t eff_align = alignment == 0 ? alignof(std::max_align_t) : alignment;
    return region->inner.allocate(size, eff_align);
}

void* arenix_region_alloc_zeroed(arenix_region_t* region, size_t size, size_t alignment) {
    if (!region) {
        return nullptr;
    }
    const std::size_t eff_align = alignment == 0 ? alignof(std::max_align_t) : alignment;
    return region->inner.allocate_zeroed(size, eff_align);
}

int arenix_region_try_extend(arenix_region_t* region,
                             void* ptr,
                             size_t old_size,
                             size_t new_size) {
    if (!region) {
        return 0;
    }
    return region->inner.try_extend(ptr, old_size, new_size) ? 1 : 0;
}

void arenix_region_reset(arenix_region_t* region) {
    if (!region) {
        return;
    }
    region->inner.reset();
}

int arenix_region_checkpoint(arenix_region_t* region, arenix_checkpoint_t* out_cp) {
    if (!region || !out_cp) {
        return 0;
    }
    const arenix::Checkpoint cp = region->inner.checkpoint();
    out_cp->owner_id = cp.owner_id;
    out_cp->block = cp.block;
    out_cp->oversized_head = cp.oversized_head;
    out_cp->offset = cp.offset;
    out_cp->used_bytes = cp.used_bytes;
    out_cp->alignment_padding = cp.alignment_padding;
    out_cp->reset_epoch = cp.reset_epoch;
    return 1;
}

int arenix_region_rollback(arenix_region_t* region, const arenix_checkpoint_t* cp) {
    if (!region || !cp) {
        return 0;
    }
    const arenix::Checkpoint cpp_cp{
        cp->owner_id,
        static_cast<arenix::Block*>(cp->block),
        static_cast<arenix::Block*>(cp->oversized_head),
        cp->offset,
        cp->used_bytes,
        cp->alignment_padding,
        cp->reset_epoch,
    };
    return region->inner.rollback(cpp_cp) ? 1 : 0;
}

int arenix_region_stats(const arenix_region_t* region, arenix_stats_t* out_stats) {
    if (!region || !out_stats) {
        return 0;
    }
    const arenix::Stats st = region->inner.stats();
    out_stats->initial_capacity = st.initial_capacity;
    out_stats->total_capacity = st.total_capacity;
    out_stats->used_bytes = st.used_bytes;
    out_stats->remaining_bytes = st.remaining_bytes;
    out_stats->peak_bytes = st.peak_bytes;
    out_stats->alignment_padding = st.alignment_padding;
    out_stats->allocation_requests = st.allocation_requests;
    out_stats->successful_allocations = st.successful_allocations;
    out_stats->failed_allocations = st.failed_allocations;
    out_stats->growth_events = st.growth_events;
    out_stats->active_blocks = st.active_blocks;
    out_stats->oversized_blocks = st.oversized_blocks;
    out_stats->released_blocks = st.released_blocks;
    out_stats->checkpoints_created = st.checkpoints_created;
    out_stats->rollbacks = st.rollbacks;
    out_stats->reset_count = st.reset_count;
    return 1;
}

size_t arenix_region_snapshot_blocks(const arenix_region_t* region,
                                     arenix_block_snapshot_t* out_blocks,
                                     size_t max_count) {
    if (!region || !out_blocks || max_count == 0) {
        return 0;
    }
    // Clamp to active_blocks and use nothrow so a huge caller max_count cannot throw across C ABI.
    const std::size_t cap = std::min(max_count, region->inner.stats().active_blocks);
    if (cap == 0) {
        return 0;
    }
    std::unique_ptr<arenix::BlockSnapshot[]> tmp(new (std::nothrow) arenix::BlockSnapshot[cap]);
    if (!tmp) {
        return 0;
    }
    const std::size_t n = region->inner.snapshot_blocks(tmp.get(), cap);
    for (std::size_t i = 0; i < n; ++i) {
        out_blocks[i] = arenix_block_snapshot_t{
            tmp[i].index,
            tmp[i].base_addr,
            tmp[i].capacity,
            tmp[i].offset,
            tmp[i].alignment_padding,
            tmp[i].is_current ? 1 : 0,
            tmp[i].is_oversized ? 1 : 0,
        };
    }
    return n;
}

size_t arenix_region_snapshot_events(const arenix_region_t* region,
                                     arenix_event_t* out_events,
                                     size_t max_count) {
    if (!region || !out_events || max_count == 0) {
        return 0;
    }
    std::array<arenix::RegionEvent, arenix::Region::kMaxEvents> tmp{};
    const std::size_t cap = std::min(max_count, tmp.size());
    const std::size_t n = region->inner.snapshot_events(tmp.data(), cap);
    for (std::size_t i = 0; i < n; ++i) {
        out_events[i] = arenix_event_t{
            tmp[i].seq,
            static_cast<std::uint8_t>(tmp[i].kind),
            tmp[i].bytes,
            tmp[i].blocks,
        };
    }
    return n;
}

void arenix_region_destroy(arenix_region_t* region) {
    delete region;
}

}  // extern "C"
