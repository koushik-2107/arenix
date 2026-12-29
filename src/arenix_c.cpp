#include "arenix/arenix_c.h"
#include "arenix/region.hpp"

#include <new>

struct arenix_region {
    arenix::Region inner;

    arenix_region(std::size_t initial_capacity,
                  arenix::GrowthPolicy policy,
                  std::size_t max_block_size) noexcept
        : inner(initial_capacity, policy, max_block_size) {}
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

}  // namespace

extern "C" {

arenix_region_t* arenix_region_create(size_t initial_capacity,
                                      arenix_growth_policy_t policy,
                                      size_t max_block_size) {
    const std::size_t effective_max =
        max_block_size == 0 ? arenix::Region::kDefaultMaxBlock : max_block_size;
    auto* handle =
        new (std::nothrow) arenix_region(initial_capacity, from_c_policy(policy), effective_max);
    if (!handle || !handle->inner.is_valid()) {
        delete handle;
        return nullptr;
    }
    return handle;
}

void* arenix_region_alloc(arenix_region_t* region, size_t size, size_t alignment) {
    if (!region) {
        return nullptr;
    }
    const std::size_t eff_align =
        alignment == 0 ? alignof(std::max_align_t) : alignment;
    return region->inner.allocate(size, eff_align);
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
    out_cp->owner = cp.owner;
    out_cp->block = cp.block;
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
        cp->owner,
        static_cast<arenix::Block*>(cp->block),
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

void arenix_region_destroy(arenix_region_t* region) {
    delete region;
}

}  // extern "C"
