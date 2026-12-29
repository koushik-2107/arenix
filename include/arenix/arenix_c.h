#ifndef ARENIX_C_H
#define ARENIX_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arenix_region arenix_region_t;

typedef enum arenix_growth_policy {
    ARENIX_GROWTH_NONE = 0,
    ARENIX_GROWTH_FIXED = 1,
    ARENIX_GROWTH_GEOMETRIC_2X = 2
} arenix_growth_policy_t;

typedef struct arenix_checkpoint {
    const void* owner;
    void* block;
    size_t offset;
    size_t used_bytes;
    size_t alignment_padding;
    size_t reset_epoch;
} arenix_checkpoint_t;

typedef struct arenix_stats {
    size_t initial_capacity;
    size_t total_capacity;
    size_t used_bytes;
    size_t remaining_bytes;
    size_t peak_bytes;
    size_t alignment_padding;
    size_t allocation_requests;
    size_t successful_allocations;
    size_t failed_allocations;
    size_t growth_events;
    size_t active_blocks;
    size_t oversized_blocks;
    size_t released_blocks;
    size_t checkpoints_created;
    size_t rollbacks;
    size_t reset_count;
} arenix_stats_t;

/* Creates a new Region allocator. Returns NULL on failure. */
arenix_region_t* arenix_region_create(size_t initial_capacity,
                                      arenix_growth_policy_t policy,
                                      size_t max_block_size);

/* Allocates `size` bytes aligned to `alignment` (power of 2; 0 defaults to max_align_t).
 * Returns NULL on invalid alignment, zero size, overflow, or exhaustion. */
void* arenix_region_alloc(arenix_region_t* region, size_t size, size_t alignment);

/* Reclaims all allocations in the region (retaining backing blocks). */
void arenix_region_reset(arenix_region_t* region);

/* Saves a checkpoint into `out_cp`. Returns 1 on success, 0 on invalid arguments. */
int arenix_region_checkpoint(arenix_region_t* region, arenix_checkpoint_t* out_cp);

/* Rolls back to `cp`. Returns 1 on success, 0 on invalid or stale checkpoint. */
int arenix_region_rollback(arenix_region_t* region, const arenix_checkpoint_t* cp);

/* Copies current region stats into `out_stats`. Returns 1 on success, 0 on invalid args. */
int arenix_region_stats(const arenix_region_t* region, arenix_stats_t* out_stats);

/* Destroys a region created by arenix_region_create(). Safe to call with NULL. */
void arenix_region_destroy(arenix_region_t* region);

#ifdef __cplusplus
}
#endif

#endif /* ARENIX_C_H */
