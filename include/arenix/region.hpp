#pragma once

#include "arenix/build_config.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>

namespace arenix {

enum class GrowthPolicy {
    None,        // Fail (return nullptr) when initial capacity is exhausted
    Fixed,       // Allocate additional blocks of the same initial capacity
    Geometric2x  // Double block capacity on each growth, capped at max_block_size
};

enum class ResetPolicy {
    RetainBlocks,       // Keep backing blocks for O(1) steady-state loop reuse
    ReleaseExtraBlocks  // Free all blocks after head on reset to return RAM to OS
};

struct Stats {
    std::size_t initial_capacity = 0;
    std::size_t total_capacity = 0;
    std::size_t used_bytes = 0;
    std::size_t remaining_bytes = 0;
    std::size_t peak_bytes = 0;
    std::size_t alignment_padding = 0;
    std::size_t allocation_requests = 0;
    std::size_t successful_allocations = 0;
    std::size_t failed_allocations = 0;
    std::size_t growth_events = 0;
    std::size_t active_blocks = 0;
    std::size_t oversized_blocks = 0;
    std::size_t released_blocks = 0;
    std::size_t checkpoints_created = 0;
    std::size_t rollbacks = 0;
    std::size_t reset_count = 0;
};

struct BlockSnapshot {
    std::size_t index = 0;
    std::uintptr_t base_addr = 0;
    std::size_t capacity = 0;
    std::size_t offset = 0;
    std::size_t alignment_padding = 0;
    bool is_current = false;
    bool is_oversized = false;
};

struct Block {
    std::uint8_t* data = nullptr;
    std::size_t capacity = 0;
    std::size_t offset = 0;
    std::size_t padding_bytes = 0;
    bool is_oversized = false;
    bool is_external = false;
    bool is_mmap = false;
    bool is_intrusive = false;
    void* mmap_base = nullptr;
    std::size_t mmap_len = 0;
    Block* next = nullptr;
};

struct Checkpoint {
    std::uint64_t owner_id = 0;
    Block* block = nullptr;
    Block* oversized_head = nullptr;
    std::size_t offset = 0;
    std::size_t used_bytes = 0;
    std::size_t alignment_padding = 0;
    std::size_t reset_epoch = 0;
};

enum class EventKind : std::uint8_t {
    Init = 0,
    Growth,
    Oversized,
    Checkpoint,
    Rollback,
    Reset,
    Oom
};

struct RegionEvent {
    std::uint64_t seq = 0;
    EventKind kind = EventKind::Init;
    std::size_t bytes = 0;
    std::size_t blocks = 0;
};

/// Single-threaded, cache-line-aligned region (arena) allocator.
/// - allocate() is O(1) on the common bump-pointer path (no locks, no syscalls).
/// - Existing pointers remain valid across region growth.
/// - Destructors are NOT invoked on reset() or rollback().
/// - Checkpoints follow a LIFO nested contract and are invalidated by reset()
///   or rolling back to an earlier checkpoint.
class Region {
public:
    static constexpr std::size_t kCacheLine = 64;
    static constexpr std::size_t kDefaultMaxBlock = 64ULL * 1024 * 1024;
    static constexpr std::size_t kMaxEvents = 32;

    explicit Region(std::size_t initial_capacity,
                    GrowthPolicy policy = GrowthPolicy::Geometric2x,
                    std::size_t max_block_size = kDefaultMaxBlock,
                    ResetPolicy reset_policy = ResetPolicy::RetainBlocks) noexcept;

    /// Initializes a region backed by a caller-owned buffer (e.g., stack array)
    /// so small scratch workloads incur zero heap allocations until growth is needed.
    /// The external buffer must outlive this Region and is never freed by Arenix.
    explicit Region(void* external_buffer,
                    std::size_t buffer_bytes,
                    GrowthPolicy policy = GrowthPolicy::Geometric2x,
                    std::size_t max_block_size = kDefaultMaxBlock,
                    ResetPolicy reset_policy = ResetPolicy::RetainBlocks) noexcept;

    ~Region() noexcept;

    Region(const Region&) = delete;
    Region& operator=(const Region&) = delete;
    Region(Region&& other) noexcept;
    Region& operator=(Region&& other) noexcept;

    /// Returns true if the initial block was allocated successfully.
    [[nodiscard]] bool is_valid() const noexcept { return head_ != nullptr; }

    /// Allocates `size` bytes aligned to `alignment` (must be a power of 2).
    /// Fast bump-pointer path is inline; growth/error paths delegate to allocate_slow().
    /// Returns nullptr on invalid inputs, integer overflow, or memory exhaustion
    /// without corrupting allocator state.
    [[nodiscard]] inline void* allocate(
        std::size_t size,
        std::size_t alignment = alignof(std::max_align_t)) noexcept {
#ifndef ARENIX_MINIMAL_STATS
        ++stats_.allocation_requests;
#endif
        const std::uintptr_t cur = reinterpret_cast<std::uintptr_t>(cur_);
        const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(end_);
        if (size != 0 && is_power_of_two(alignment)) [[likely]] {
            const std::size_t mask = alignment - 1;
            if (cur <= std::numeric_limits<std::uintptr_t>::max() - mask) [[likely]] {
                const std::uintptr_t aligned = (cur + mask) & ~mask;
                if (aligned <= end && size <= end - aligned) [[likely]] {
#ifndef ARENIX_MINIMAL_STATS
                    const std::size_t padding = static_cast<std::size_t>(aligned - cur);
                    const std::size_t needed = padding + size;
                    stats_.used_bytes += needed;
                    stats_.alignment_padding += padding;
                    if (stats_.used_bytes > stats_.peak_bytes) {
                        stats_.peak_bytes = stats_.used_bytes;
                    }
                    ++stats_.successful_allocations;
#endif
                    cur_ = reinterpret_cast<std::uint8_t*>(aligned + size);
                    return reinterpret_cast<void*>(aligned);
                }
            }
        }
        return allocate_slow(size, alignment);
    }

    /// Allocates `size` zero-initialized bytes aligned to `alignment`.
    [[nodiscard]] void* allocate_zeroed(
        std::size_t size,
        std::size_t alignment = alignof(std::max_align_t)) noexcept;

    /// Overflow-checked array allocation inside the region.
    template <typename T>
    [[nodiscard]] T* allocate_array(std::size_t count,
                                      std::size_t alignment = alignof(T)) noexcept {
        if (count == 0 || count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            return nullptr;
        }
        return static_cast<T*>(allocate(count * sizeof(T), alignment));
    }

    /// Attempts O(1) in-place growth of the most recent allocation at the tail
    /// of the current block without copying. Returns false if `ptr` is not at the
    /// live bump cursor, `new_size < old_size`, or the current slab lacks room.
    [[nodiscard]] bool try_extend(void* ptr,
                                  std::size_t old_size,
                                  std::size_t new_size) noexcept;

    /// Releases unused page-aligned trailing pages of mmap-backed slabs back to
    /// the OS via MADV_DONTNEED without freeing block metadata. Returns bytes advised.
    std::size_t release_unused_pages() noexcept;

    /// Constructs a T inside the region via placement new.
    /// Returns nullptr if allocation fails. Destructors are NOT called automatically.
    template <typename T, typename... Args>
    [[nodiscard]] T* construct(Args&&... args) {
        void* mem = allocate(sizeof(T), alignof(T));
        if (!mem) {
            return nullptr;
        }
        return ::new (mem) T(std::forward<Args>(args)...);
    }

    /// Reclaims all allocations in the region according to ResetPolicy.
    void reset() noexcept;

    /// Captures the current allocation cursor. Invalidated by reset() or an earlier rollback().
    [[nodiscard]] Checkpoint checkpoint() noexcept;

    /// Rolls back to a valid checkpoint, reclaiming allocations made after it.
    bool rollback(const Checkpoint& cp) noexcept;

    /// Copies up to `max_count` active block snapshots into caller-provided storage.
    /// Returns the total number of blocks copied.
    std::size_t snapshot_blocks(BlockSnapshot* out, std::size_t max_count) const noexcept;

    /// Copies up to `max_count` most recent lifecycle events (oldest-to-newest).
    std::size_t snapshot_events(RegionEvent* out, std::size_t max_count) const noexcept;

    [[nodiscard]] Stats stats() const noexcept;
    [[nodiscard]] GrowthPolicy policy() const noexcept { return policy_; }
    [[nodiscard]] ResetPolicy reset_policy() const noexcept { return reset_policy_; }
    [[nodiscard]] std::size_t reset_epoch() const noexcept { return reset_epoch_; }
    [[nodiscard]] std::uint64_t id() const noexcept { return region_id_; }

private:
    void* allocate_slow(std::size_t size, std::size_t alignment) noexcept;
    Block* allocate_block(std::size_t min_capacity, bool is_oversized) noexcept;
    void record_event(EventKind kind, std::size_t bytes) noexcept;
    void sync_current() noexcept {
        if (!current_) {
            return;
        }
        const std::size_t off = static_cast<std::size_t>(cur_ - current_->data);
        current_->offset = off;
        const std::size_t used = base_used_ + off;
        stats_.used_bytes = used;
#ifndef ARENIX_MINIMAL_STATS
        current_->padding_bytes = stats_.alignment_padding >= base_padding_
                                      ? (stats_.alignment_padding - base_padding_)
                                      : 0;
#endif
        if (used > stats_.peak_bytes) {
            stats_.peak_bytes = used;
        }
        stats_.remaining_bytes =
            stats_.total_capacity >= used ? (stats_.total_capacity - used) : 0;
    }
    void set_current(Block* blk) noexcept {
        current_ = blk;
        if (blk) {
            cur_ = blk->data + blk->offset;
            end_ = blk->data + blk->capacity;
        } else {
            cur_ = nullptr;
            end_ = nullptr;
        }
    }
    static constexpr bool is_power_of_two(std::size_t v) noexcept {
        return v != 0 && (v & (v - 1)) == 0;
    }

    // Hot bump-pointer fields kept together at the start of Region (cache-line 0).
    std::uint8_t* cur_ = nullptr;
    std::uint8_t* end_ = nullptr;
    Block* head_ = nullptr;
    Block* current_ = nullptr;
    std::size_t base_used_ = 0;
    std::size_t base_padding_ = 0;
    // Cold metadata & segregated oversized lists (never touched on inline fast path).
    std::uint64_t region_id_ = 0;
    Block* oversized_head_ = nullptr;
    Block* oversized_free_ = nullptr;
    GrowthPolicy policy_;
    ResetPolicy reset_policy_;
    std::size_t initial_capacity_;
    std::size_t max_block_size_;
    std::size_t last_regular_capacity_ = 0;
    std::size_t reset_epoch_ = 0;
    Stats stats_{};

    RegionEvent events_[kMaxEvents]{};
    std::size_t event_head_ = 0;
    std::size_t event_count_ = 0;
    std::uint64_t event_seq_ = 0;
    // Cold inline header for caller-owned/stack initial backing buffer (zero heap allocs).
    Block inline_head_{};
};

[[nodiscard]] const char* to_string(GrowthPolicy policy) noexcept;
[[nodiscard]] const char* to_string(ResetPolicy policy) noexcept;
[[nodiscard]] const char* to_string(EventKind kind) noexcept;

/// Scoped RAII guard for automatic checkpoint rollback.
/// Rolls back on scope exit unless dismiss() or commit() is called.
class CheckpointGuard {
public:
    explicit CheckpointGuard(Region& region) noexcept
        : region_(&region), checkpoint_(region.checkpoint()), active_(true) {}

    ~CheckpointGuard() noexcept {
        if (active_ && region_) {
            (void)region_->rollback(checkpoint_);
        }
    }

    CheckpointGuard(const CheckpointGuard&) = delete;
    CheckpointGuard& operator=(const CheckpointGuard&) = delete;

    CheckpointGuard(CheckpointGuard&& other) noexcept
        : region_(other.region_), checkpoint_(other.checkpoint_), active_(other.active_) {
        other.region_ = nullptr;
        other.active_ = false;
    }

    CheckpointGuard& operator=(CheckpointGuard&& other) noexcept {
        if (this != &other) {
            if (active_ && region_) {
                (void)region_->rollback(checkpoint_);
            }
            region_ = other.region_;
            checkpoint_ = other.checkpoint_;
            active_ = other.active_;
            other.region_ = nullptr;
            other.active_ = false;
        }
        return *this;
    }

    /// Prevents automatic rollback when this guard leaves scope.
    void dismiss() noexcept { active_ = false; }
    /// Alias for dismiss() — keeps allocations made since guard creation.
    void commit() noexcept { dismiss(); }
    [[nodiscard]] bool is_active() const noexcept { return active_; }
    [[nodiscard]] const Checkpoint& checkpoint() const noexcept { return checkpoint_; }

private:
    Region* region_ = nullptr;
    Checkpoint checkpoint_{};
    bool active_ = false;
};

}  // namespace arenix
