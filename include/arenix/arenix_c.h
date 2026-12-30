#ifndef ARENIX_C_H
#define ARENIX_C_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define ARENIX_API __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#  define ARENIX_API __attribute__((visibility("default")))
#else
#  define ARENIX_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arenix_region arenix_region_t;

typedef enum arenix_growth_policy {
    ARENIX_GROWTH_NONE = 0,
    ARENIX_GROWTH_FIXED = 1,
    ARENIX_GROWTH_GEOMETRIC_2X = 2
} arenix_growth_policy_t;

typedef enum arenix_reset_policy {
    ARENIX_RESET_RETAIN_BLOCKS = 0,
    ARENIX_RESET_RELEASE_EXTRA_BLOCKS = 1
} arenix_reset_policy_t;

typedef struct arenix_checkpoint {
    uint64_t owner_id;
    void* block;
    void* oversized_head;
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

typedef struct arenix_block_snapshot {
    size_t index;
    uintptr_t base_addr;
    size_t capacity;
    size_t offset;
    size_t alignment_padding;
    int is_current;
    int is_oversized;
} arenix_block_snapshot_t;

typedef struct arenix_event {
    uint64_t seq;
    uint8_t kind;
    size_t bytes;
    size_t blocks;
} arenix_event_t;

/* Creates a new Region allocator (RetainBlocks). Returns NULL on failure. */
ARENIX_API arenix_region_t* arenix_region_create(size_t initial_capacity,
                                                 arenix_growth_policy_t policy,
                                                 size_t max_block_size);

/* Creates a new Region allocator with explicit ResetPolicy. Returns NULL on failure. */
ARENIX_API arenix_region_t* arenix_region_create_ex(size_t initial_capacity,
                                                    arenix_growth_policy_t policy,
                                                    size_t max_block_size,
                                                    arenix_reset_policy_t reset_policy);

/* Allocates `size` bytes aligned to `alignment` (power of 2; 0 defaults to max_align_t). */
ARENIX_API void* arenix_region_alloc(arenix_region_t* region, size_t size, size_t alignment);

/* Allocates `size` zero-initialized bytes aligned to `alignment` (0 defaults to max_align_t). */
ARENIX_API void* arenix_region_alloc_zeroed(arenix_region_t* region, size_t size, size_t alignment);

/* Attempts O(1) in-place tail growth of the most recent allocation. Returns 1 on success, 0 else. */
ARENIX_API int arenix_region_try_extend(arenix_region_t* region,
                                        void* ptr,
                                        size_t old_size,
                                        size_t new_size);

/* Reclaims all allocations in the region according to its ResetPolicy. */
ARENIX_API void arenix_region_reset(arenix_region_t* region);

/* Saves a checkpoint into `out_cp`. Returns 1 on success, 0 on invalid arguments. */
ARENIX_API int arenix_region_checkpoint(arenix_region_t* region, arenix_checkpoint_t* out_cp);

/* Rolls back to `cp`. Returns 1 on success, 0 on invalid or stale checkpoint. */
ARENIX_API int arenix_region_rollback(arenix_region_t* region, const arenix_checkpoint_t* cp);

/* Copies current region stats into `out_stats`. Returns 1 on success, 0 on invalid args. */
ARENIX_API int arenix_region_stats(const arenix_region_t* region, arenix_stats_t* out_stats);

/* Copies up to `max_count` active block snapshots. Returns number copied. */
ARENIX_API size_t arenix_region_snapshot_blocks(const arenix_region_t* region,
                                                arenix_block_snapshot_t* out_blocks,
                                                size_t max_count);

/* Copies up to `max_count` recent lifecycle events. Returns number copied. */
ARENIX_API size_t arenix_region_snapshot_events(const arenix_region_t* region,
                                                arenix_event_t* out_events,
                                                size_t max_count);

/* Destroys a region created by arenix_region_create[_ex](). Safe to call with NULL. */
ARENIX_API void arenix_region_destroy(arenix_region_t* region);

#ifdef __cplusplus
}
#endif

#endif /* ARENIX_C_H */
