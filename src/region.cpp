#include "arenix/region.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <new>

#if defined(__linux__) && (defined(ARENIX_ENABLE_HUGEPAGES) || defined(ARENIX_DEBUG_GUARD_PAGES))
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace arenix {

namespace {

constexpr std::size_t kHeaderReserve =
    ((sizeof(Block) + Region::kCacheLine - 1) / Region::kCacheLine) * Region::kCacheLine;

std::uint64_t next_region_id() noexcept {
    static std::atomic<std::uint64_t> g_next_id{1};
    return g_next_id.fetch_add(1, std::memory_order_relaxed);
}

bool checked_align_up(std::size_t value, std::size_t alignment, std::size_t* out) noexcept {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return false;
    }
    const std::size_t add = alignment - 1;
    if (value > std::numeric_limits<std::size_t>::max() - add) {
        return false;
    }
    *out = (value + add) & ~add;
    return true;
}

void free_block(Block* b) noexcept {
    if (!b || b->is_external) {
        return;
    }
    const bool intrusive = b->is_intrusive;
#if defined(__linux__) && (defined(ARENIX_ENABLE_HUGEPAGES) || defined(ARENIX_DEBUG_GUARD_PAGES))
    if (b->is_mmap && b->mmap_base && b->mmap_len > 0) {
        void* base = b->mmap_base;
        const std::size_t len = b->mmap_len;
        if (intrusive) {
            b->~Block();
        } else {
            delete b;
        }
        (void)::munmap(base, len);
        return;
    }
#endif
    if (intrusive) {
        std::uint8_t* raw = b->data - kHeaderReserve;
        b->~Block();
        ::operator delete(raw, std::align_val_t{Region::kCacheLine});
        return;
    }
    if (b->data) {
        ::operator delete(b->data, std::align_val_t{Region::kCacheLine});
    }
    delete b;
}

void free_list(Block* head) noexcept {
    while (head) {
        Block* next = head->next;
        free_block(head);
        head = next;
    }
}

bool list_contains(const Block* head, const Block* target) noexcept {
    for (const Block* b = head; b != nullptr; b = b->next) {
        if (b == target) {
            return true;
        }
    }
    return false;
}

}  // namespace

const char* to_string(GrowthPolicy policy) noexcept {
    switch (policy) {
        case GrowthPolicy::None:
            return "none";
        case GrowthPolicy::Fixed:
            return "fixed";
        case GrowthPolicy::Geometric2x:
            return "geometric2x";
    }
    return "unknown";
}

const char* to_string(ResetPolicy policy) noexcept {
    switch (policy) {
        case ResetPolicy::RetainBlocks:
            return "retain";
        case ResetPolicy::ReleaseExtraBlocks:
            return "release_extra";
    }
    return "unknown";
}

const char* to_string(EventKind kind) noexcept {
    switch (kind) {
        case EventKind::Init:
            return "init";
        case EventKind::Growth:
            return "growth";
        case EventKind::Oversized:
            return "oversized";
        case EventKind::Checkpoint:
            return "checkpoint";
        case EventKind::Rollback:
            return "rollback";
        case EventKind::Reset:
            return "reset";
        case EventKind::Oom:
            return "oom";
    }
    return "unknown";
}

Region::Region(std::size_t initial_capacity,
               GrowthPolicy policy,
               std::size_t max_block_size,
               ResetPolicy reset_policy) noexcept
    : region_id_(next_region_id()),
      policy_(policy),
      reset_policy_(reset_policy),
      initial_capacity_(initial_capacity),
      max_block_size_(std::max(initial_capacity, max_block_size)) {
    stats_.initial_capacity = initial_capacity_;
    if (initial_capacity_ == 0) {
        return;
    }
    head_ = allocate_block(initial_capacity_, false);
    set_current(head_);
    if (head_) {
        last_regular_capacity_ = head_->capacity;
        stats_.total_capacity = head_->capacity;
        stats_.remaining_bytes = head_->capacity;
        stats_.active_blocks = 1;
        record_event(EventKind::Init, head_->capacity);
    }
}

Region::Region(void* external_buffer,
               std::size_t buffer_bytes,
               GrowthPolicy policy,
               std::size_t max_block_size,
               ResetPolicy reset_policy) noexcept
    : region_id_(next_region_id()),
      policy_(policy),
      reset_policy_(reset_policy),
      initial_capacity_(buffer_bytes),
      max_block_size_(std::max(buffer_bytes, max_block_size)) {
    stats_.initial_capacity = initial_capacity_;
    if (!external_buffer || buffer_bytes == 0) {
        return;
    }
    const std::uintptr_t raw = reinterpret_cast<std::uintptr_t>(external_buffer);
    std::size_t aligned = 0;
    if (!checked_align_up(static_cast<std::size_t>(raw), alignof(std::max_align_t), &aligned)) {
        return;
    }
    const std::size_t skip = aligned - static_cast<std::size_t>(raw);
    if (skip >= buffer_bytes) {
        return;
    }
    const std::size_t usable = buffer_bytes - skip;
    auto* data_ptr = reinterpret_cast<std::uint8_t*>(aligned);
#ifdef ARENIX_DEBUG_POISON
    std::memset(data_ptr, 0xAA, usable);
#endif
    inline_head_ = Block{data_ptr, usable, 0, 0, false, true, false, false, nullptr, 0, nullptr};
    head_ = &inline_head_;
    set_current(head_);
    last_regular_capacity_ = head_->capacity;
    stats_.total_capacity = head_->capacity;
    stats_.remaining_bytes = head_->capacity;
    stats_.active_blocks = 1;
    record_event(EventKind::Init, head_->capacity);
}

Region::Region(Region&& other) noexcept
    : cur_(other.cur_),
      end_(other.end_),
      head_(other.head_),
      current_(other.current_),
      base_used_(other.base_used_),
      base_padding_(other.base_padding_),
      region_id_(other.region_id_),
      oversized_head_(other.oversized_head_),
      oversized_free_(other.oversized_free_),
      policy_(other.policy_),
      reset_policy_(other.reset_policy_),
      initial_capacity_(other.initial_capacity_),
      max_block_size_(other.max_block_size_),
      last_regular_capacity_(other.last_regular_capacity_),
      reset_epoch_(other.reset_epoch_),
      stats_(other.stats_),
      event_head_(other.event_head_),
      event_count_(other.event_count_),
      event_seq_(other.event_seq_),
      inline_head_(other.inline_head_) {
    std::memcpy(events_, other.events_, sizeof(events_));
    if (other.head_ == &other.inline_head_) {
        head_ = &inline_head_;
    }
    if (other.current_ == &other.inline_head_) {
        current_ = &inline_head_;
    }
    other.cur_ = nullptr;
    other.end_ = nullptr;
    other.head_ = nullptr;
    other.current_ = nullptr;
    other.base_used_ = 0;
    other.base_padding_ = 0;
    other.oversized_head_ = nullptr;
    other.oversized_free_ = nullptr;
    other.region_id_ = 0;
    other.last_regular_capacity_ = 0;
    other.reset_epoch_ = 0;
    other.stats_ = {};
    other.event_head_ = 0;
    other.event_count_ = 0;
    other.event_seq_ = 0;
    other.inline_head_ = {};
}

Region& Region::operator=(Region&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    free_list(head_);
    free_list(oversized_head_);
    free_list(oversized_free_);

    cur_ = other.cur_;
    end_ = other.end_;
    head_ = other.head_;
    current_ = other.current_;
    base_used_ = other.base_used_;
    base_padding_ = other.base_padding_;
    oversized_head_ = other.oversized_head_;
    oversized_free_ = other.oversized_free_;
    region_id_ = other.region_id_;
    policy_ = other.policy_;
    reset_policy_ = other.reset_policy_;
    initial_capacity_ = other.initial_capacity_;
    max_block_size_ = other.max_block_size_;
    last_regular_capacity_ = other.last_regular_capacity_;
    reset_epoch_ = other.reset_epoch_;
    stats_ = other.stats_;
    std::memcpy(events_, other.events_, sizeof(events_));
    event_head_ = other.event_head_;
    event_count_ = other.event_count_;
    event_seq_ = other.event_seq_;
    inline_head_ = other.inline_head_;
    if (other.head_ == &other.inline_head_) {
        head_ = &inline_head_;
    }
    if (other.current_ == &other.inline_head_) {
        current_ = &inline_head_;
    }

    other.cur_ = nullptr;
    other.end_ = nullptr;
    other.head_ = nullptr;
    other.current_ = nullptr;
    other.base_used_ = 0;
    other.base_padding_ = 0;
    other.oversized_head_ = nullptr;
    other.oversized_free_ = nullptr;
    other.region_id_ = 0;
    other.last_regular_capacity_ = 0;
    other.reset_epoch_ = 0;
    other.stats_ = {};
    other.event_head_ = 0;
    other.event_count_ = 0;
    other.event_seq_ = 0;
    other.inline_head_ = {};
    return *this;
}

Region::~Region() noexcept {
    free_list(head_);
    free_list(oversized_head_);
    free_list(oversized_free_);
}

void Region::record_event(EventKind kind, std::size_t bytes) noexcept {
    events_[event_head_] = RegionEvent{
        ++event_seq_,
        kind,
        bytes,
        stats_.active_blocks,
    };
    event_head_ = (event_head_ + 1) % kMaxEvents;
    if (event_count_ < kMaxEvents) {
        ++event_count_;
    }
}

Block* Region::allocate_block(std::size_t min_capacity, bool is_oversized) noexcept {
    if (min_capacity == 0) {
        return nullptr;
    }
    std::size_t aligned_cap = 0;
    if (!checked_align_up(min_capacity, kCacheLine, &aligned_cap)) {
        return nullptr;
    }

#if defined(__linux__) && defined(ARENIX_DEBUG_GUARD_PAGES)
    {
        const long ps = ::sysconf(_SC_PAGESIZE);
        if (ps > 0) {
            const auto page_size = static_cast<std::size_t>(ps);
            std::size_t data_pages = 0;
            if (checked_align_up(aligned_cap, page_size, &data_pages) &&
                data_pages <= std::numeric_limits<std::size_t>::max() - page_size) {
                const std::size_t total_map = data_pages + page_size;
                void* mapped = ::mmap(nullptr, total_map, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (mapped != MAP_FAILED) {
                    auto* base = static_cast<std::uint8_t*>(mapped);
                    if (::mprotect(base + data_pages, page_size, PROT_NONE) == 0) {
                        // Right-align slab to the guard page so a 1-byte overflow triggers SIGSEGV.
                        std::uint8_t* mem = base + (data_pages - aligned_cap);
#ifdef ARENIX_DEBUG_POISON
                        std::memset(mem, 0xAA, aligned_cap);
#endif
                        auto* b = new (std::nothrow)
                            Block{mem, aligned_cap, 0, 0, is_oversized, false, true, false, mapped,
                                  total_map, nullptr};
                        if (!b) {
                            (void)::munmap(mapped, total_map);
                            return nullptr;
                        }
                        return b;
                    }
                    (void)::munmap(mapped, total_map);
                }
            }
        }
    }
#elif defined(__linux__) && defined(ARENIX_ENABLE_HUGEPAGES)
    constexpr std::size_t kHugepageSize = 2ULL * 1024ULL * 1024ULL;
    if (aligned_cap >= kHugepageSize &&
        aligned_cap <= std::numeric_limits<std::size_t>::max() - kHeaderReserve) {
        const long ps = ::sysconf(_SC_PAGESIZE);
        if (ps > 0) {
            const auto page_size = static_cast<std::size_t>(ps);
            std::size_t map_cap = 0;
            if (checked_align_up(aligned_cap + kHeaderReserve, page_size, &map_cap) &&
                map_cap <= std::numeric_limits<std::size_t>::max() - kHugepageSize) {
                const std::size_t over_len = map_cap + kHugepageSize;
                void* raw_map = ::mmap(nullptr, over_len, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (raw_map != MAP_FAILED) {
                    const std::uintptr_t raw = reinterpret_cast<std::uintptr_t>(raw_map);
                    std::size_t aligned_addr = 0;
                    if (checked_align_up(static_cast<std::size_t>(raw), kHugepageSize, &aligned_addr)) {
                        const std::size_t lead = aligned_addr - static_cast<std::size_t>(raw);
                        if (lead > 0) {
                            (void)::munmap(raw_map, lead);
                        }
                        const std::size_t trail = over_len - lead - map_cap;
                        if (trail > 0) {
                            (void)::munmap(reinterpret_cast<void*>(aligned_addr + map_cap), trail);
                        }
                        auto* base = reinterpret_cast<std::uint8_t*>(aligned_addr);
                        // Guaranteed 2 MiB-aligned payload span for Linux transparent hugepage promotion.
                        // Keep the intrusive Block header in the trailing page so payload stays 2 MiB-aligned.
                        (void)::madvise(base, aligned_cap, MADV_HUGEPAGE);
                        std::uint8_t* mem = base;
                        std::uint8_t* hdr = base + (map_cap - kHeaderReserve);
#ifdef ARENIX_DEBUG_POISON
                        std::memset(mem, 0xAA, aligned_cap);
#endif
                        return ::new (hdr) Block{mem, aligned_cap, 0, 0, is_oversized, false, true,
                                                 true, base, map_cap, nullptr};
                    }
                    (void)::munmap(raw_map, over_len);
                }
            }
        }
    }
#endif

    // Default intrusive slab: single allocation holding [Block header (64 B) | aligned payload].
    if (aligned_cap > std::numeric_limits<std::size_t>::max() - kHeaderReserve) {
        return nullptr;
    }
    const std::size_t total_bytes = kHeaderReserve + aligned_cap;
    auto* raw = static_cast<std::uint8_t*>(
        ::operator new(total_bytes, std::align_val_t{kCacheLine}, std::nothrow));
    if (!raw) {
        return nullptr;
    }
    std::uint8_t* mem = raw + kHeaderReserve;
#ifdef ARENIX_DEBUG_POISON
    std::memset(mem, 0xAA, aligned_cap);
#endif
    return ::new (raw) Block{mem, aligned_cap, 0, 0, is_oversized, false, false, true, nullptr, 0,
                             nullptr};
}

void* Region::allocate_slow(std::size_t size, std::size_t alignment) noexcept {
    sync_current();
    if (!current_ || size == 0 || !is_power_of_two(alignment)) {
        ++stats_.failed_allocations;
        return nullptr;
    }

    auto place_in_block = [&](Block* blk) -> void* {
        const auto base_addr = reinterpret_cast<std::uintptr_t>(blk->data);
        const std::size_t avail = blk->capacity - blk->offset;
        if (size > avail) {
            return nullptr;
        }
        const std::uintptr_t cur_addr = base_addr + blk->offset;
        std::uintptr_t aligned_addr = 0;
        if (!checked_align_up(cur_addr, alignment, &aligned_addr)) {
            return nullptr;
        }
        const std::size_t padding = static_cast<std::size_t>(aligned_addr - cur_addr);
        if (padding > avail || size > avail - padding) {
            return nullptr;
        }
        const std::size_t needed = padding + size;
        blk->offset += needed;
        blk->padding_bytes += padding;
        stats_.used_bytes += needed;
        stats_.alignment_padding += padding;
        if (stats_.used_bytes > stats_.peak_bytes) {
            stats_.peak_bytes = stats_.used_bytes;
        }
        stats_.remaining_bytes =
            stats_.total_capacity >= stats_.used_bytes
                ? (stats_.total_capacity - stats_.used_bytes)
                : 0;
        ++stats_.successful_allocations;
        return reinterpret_cast<void*>(aligned_addr);
    };

    if (void* ptr = place_in_block(current_)) {
        set_current(current_);
        return ptr;
    }

    // Overflow-safe minimum capacity computation when alignment > cache-line size.
    const std::size_t extra_align = alignment > kCacheLine ? (alignment - 1) : 0;
    if (size > std::numeric_limits<std::size_t>::max() - extra_align) {
        ++stats_.failed_allocations;
        record_event(EventKind::Oom, size);
        return nullptr;
    }
    const std::size_t min_needed = size + extra_align;

    // Determine next regular block size without overflowing size_t.
    const std::size_t base_regular =
        last_regular_capacity_ > 0 ? last_regular_capacity_ : initial_capacity_;
    std::size_t next_regular = base_regular;
    if (policy_ == GrowthPolicy::Geometric2x) {
        if (base_regular > max_block_size_ / 2) {
            next_regular = max_block_size_;
        } else {
            next_regular = std::min(base_regular * 2, max_block_size_);
        }
    }

    // Segregated oversized path: never splice oversized slabs into the regular chain.
    const bool is_oversized = (policy_ != GrowthPolicy::None) && (min_needed > next_regular);
    if (is_oversized) {
        // First try to reuse a retained free oversized block of sufficient capacity.
        Block** prev = &oversized_free_;
        for (Block* cand = oversized_free_; cand != nullptr; prev = &cand->next, cand = cand->next) {
            if (cand->capacity >= min_needed) {
                *prev = cand->next;
                cand->next = oversized_head_;
                oversized_head_ = cand;
                if (void* ptr = place_in_block(cand)) {
                    // Add offset to base_used_ because stats_.used_bytes includes oversized slabs,
                    // keeping sync_current() / stats() exact while current_ remains regular.
                    base_used_ += cand->offset;
                    base_padding_ += cand->padding_bytes;
                    set_current(current_);
                    return ptr;
                }
                // Roll back link if alignment unexpectedly rejected it.
                oversized_head_ = cand->next;
                cand->next = *prev;
                *prev = cand;
            }
        }

        Block* fresh = allocate_block(min_needed, true);
        if (!fresh) {
            ++stats_.failed_allocations;
            record_event(EventKind::Oom, size);
            return nullptr;
        }
        fresh->next = oversized_head_;
        oversized_head_ = fresh;
        ++stats_.growth_events;
        ++stats_.active_blocks;
        ++stats_.oversized_blocks;
        stats_.total_capacity += fresh->capacity;
        stats_.remaining_bytes = stats_.total_capacity - stats_.used_bytes;
        record_event(EventKind::Oversized, fresh->capacity);

        void* ptr = place_in_block(fresh);
        if (!ptr) {
            ++stats_.failed_allocations;
            record_event(EventKind::Oom, size);
            set_current(current_);
            return nullptr;
        }
        base_used_ += fresh->offset;
        base_padding_ += fresh->padding_bytes;
        set_current(current_);
        return ptr;
    }

    // Regular path: check already-retained regular blocks downstream of current_.
    Block* saved_cur = current_;
    const std::size_t saved_base_used = base_used_;
    const std::size_t saved_base_pad = base_padding_;
    for (Block* candidate = current_->next; candidate != nullptr; candidate = candidate->next) {
        base_used_ += current_->offset;
        base_padding_ += current_->padding_bytes;
        current_ = candidate;
        if (void* ptr = place_in_block(candidate)) {
            set_current(candidate);
            return ptr;
        }
    }
    set_current(current_);

    if (policy_ == GrowthPolicy::None) {
        // Restore current_ cleanly so state stays consistent on failed growth.
        base_used_ = saved_base_used;
        base_padding_ = saved_base_pad;
        set_current(saved_cur);
        ++stats_.failed_allocations;
        record_event(EventKind::Oom, size);
        return nullptr;
    }

    Block* fresh = allocate_block(next_regular, false);
    if (!fresh) {
        base_used_ = saved_base_used;
        base_padding_ = saved_base_pad;
        set_current(saved_cur);
        ++stats_.failed_allocations;
        record_event(EventKind::Oom, size);
        return nullptr;
    }

    base_used_ += current_->offset;
    base_padding_ += current_->padding_bytes;
    current_->next = fresh;
    current_ = fresh;
    ++stats_.growth_events;
    ++stats_.active_blocks;
    last_regular_capacity_ = fresh->capacity;
    stats_.total_capacity += fresh->capacity;
    stats_.remaining_bytes = stats_.total_capacity - stats_.used_bytes;
    record_event(EventKind::Growth, fresh->capacity);

    void* ptr = place_in_block(current_);
    set_current(current_);
    if (!ptr) {
        ++stats_.failed_allocations;
        record_event(EventKind::Oom, size);
    }
    return ptr;
}

void* Region::allocate_zeroed(std::size_t size, std::size_t alignment) noexcept {
    void* ptr = allocate(size, alignment);
    if (ptr) {
        std::memset(ptr, 0, size);
    }
    return ptr;
}

bool Region::try_extend(void* ptr, std::size_t old_size, std::size_t new_size) noexcept {
    if (!ptr || !current_ || new_size < old_size) {
        return false;
    }
    if (new_size == old_size) {
        return true;
    }
    if (old_size == 0) {
        return false;
    }
    const auto p_addr = reinterpret_cast<std::uintptr_t>(ptr);
    const auto data_addr = reinterpret_cast<std::uintptr_t>(current_->data);
    const auto cur_addr = reinterpret_cast<std::uintptr_t>(cur_);
    const auto end_addr = reinterpret_cast<std::uintptr_t>(end_);
    if (p_addr < data_addr || p_addr > cur_addr) {
        return false;
    }
    if (old_size != static_cast<std::size_t>(cur_addr - p_addr)) {
        return false;
    }
    const std::size_t delta = new_size - old_size;
    if (delta > static_cast<std::size_t>(end_addr - cur_addr)) {
        return false;
    }
    cur_ += delta;
#ifndef ARENIX_MINIMAL_STATS
    stats_.used_bytes += delta;
    if (stats_.used_bytes > stats_.peak_bytes) {
        stats_.peak_bytes = stats_.used_bytes;
    }
    stats_.remaining_bytes =
        stats_.total_capacity >= stats_.used_bytes ? (stats_.total_capacity - stats_.used_bytes) : 0;
#endif
    return true;
}

std::size_t Region::release_unused_pages() noexcept {
    sync_current();
    std::size_t advised = 0;
#if defined(__linux__) && (defined(ARENIX_ENABLE_HUGEPAGES) || defined(ARENIX_DEBUG_GUARD_PAGES))
    const long ps = ::sysconf(_SC_PAGESIZE);
    if (ps <= 0) {
        return 0;
    }
    const auto page_size = static_cast<std::size_t>(ps);
    auto advise_list = [&](Block* list) {
        for (Block* b = list; b != nullptr; b = b->next) {
            if (!b->is_mmap || !b->data || b->offset >= b->capacity) {
                continue;
            }
            const std::uintptr_t start_raw = reinterpret_cast<std::uintptr_t>(b->data) + b->offset;
            const std::uintptr_t end_raw = reinterpret_cast<std::uintptr_t>(b->data) + b->capacity;
            std::size_t page_start = 0;
            if (!checked_align_up(static_cast<std::size_t>(start_raw), page_size, &page_start)) {
                continue;
            }
            const std::size_t page_end = (static_cast<std::size_t>(end_raw) / page_size) * page_size;
            if (page_end > page_start) {
                const std::size_t len = page_end - page_start;
                if (::madvise(reinterpret_cast<void*>(page_start), len, MADV_DONTNEED) == 0) {
                    advised += len;
                }
            }
        }
    };
    advise_list(head_);
    advise_list(oversized_head_);
    advise_list(oversized_free_);
#endif
    return advised;
}

void Region::reset() noexcept {
    sync_current();
    ++reset_epoch_;
    ++stats_.reset_count;

    if (!head_) {
        return;
    }

#ifdef ARENIX_DEBUG_POISON
    if (head_->offset > 0) {
        std::memset(head_->data, 0xDD, head_->offset);
    }
#endif
    head_->offset = 0;
    head_->padding_bytes = 0;

    if (reset_policy_ == ResetPolicy::ReleaseExtraBlocks) {
        Block* b = head_->next;
        while (b) {
            Block* next = b->next;
            stats_.total_capacity -= b->capacity;
            --stats_.active_blocks;
            ++stats_.released_blocks;
            free_block(b);
            b = next;
        }
        head_->next = nullptr;
        last_regular_capacity_ = head_->capacity;

        auto release_oversized = [&](Block*& list) {
            Block* ob = list;
            while (ob) {
                Block* next = ob->next;
                stats_.total_capacity -= ob->capacity;
                --stats_.active_blocks;
                if (stats_.oversized_blocks > 0) {
                    --stats_.oversized_blocks;
                }
                ++stats_.released_blocks;
                free_block(ob);
                ob = next;
            }
            list = nullptr;
        };
        release_oversized(oversized_head_);
        release_oversized(oversized_free_);
    } else {
        for (Block* b = head_->next; b != nullptr; b = b->next) {
#ifdef ARENIX_DEBUG_POISON
            if (b->offset > 0) {
                std::memset(b->data, 0xDD, b->offset);
            }
#endif
            b->offset = 0;
            b->padding_bytes = 0;
        }
        // Move active oversized slabs onto oversized_free_ for reuse without pinning regular chain.
        while (oversized_head_) {
            Block* ob = oversized_head_;
            oversized_head_ = ob->next;
#ifdef ARENIX_DEBUG_POISON
            if (ob->offset > 0) {
                std::memset(ob->data, 0xDD, ob->offset);
            }
#endif
            ob->offset = 0;
            ob->padding_bytes = 0;
            ob->next = oversized_free_;
            oversized_free_ = ob;
        }
    }

    base_used_ = 0;
    base_padding_ = 0;
    set_current(head_);
    stats_.used_bytes = 0;
    stats_.alignment_padding = 0;
    stats_.remaining_bytes = stats_.total_capacity;
    record_event(EventKind::Reset, stats_.total_capacity);
}

Checkpoint Region::checkpoint() noexcept {
    sync_current();
#ifndef ARENIX_MINIMAL_STATS
    ++stats_.checkpoints_created;
    record_event(EventKind::Checkpoint, stats_.used_bytes);
#endif
    return Checkpoint{
        region_id_,
        current_,
        oversized_head_,
        current_ ? current_->offset : 0,
        stats_.used_bytes,
        stats_.alignment_padding,
        reset_epoch_,
    };
}

bool Region::rollback(const Checkpoint& cp) noexcept {
    if (region_id_ == 0 || cp.owner_id != region_id_ || cp.reset_epoch != reset_epoch_ ||
        !cp.block) [[unlikely]] {
        return false;
    }

    // O(1) fast path: rollback within the active block with no new oversized slabs.
    if (cp.block == current_ && cp.oversized_head == oversized_head_) [[likely]] {
        const std::size_t live_off = static_cast<std::size_t>(cur_ - current_->data);
        const std::size_t live_used = base_used_ + live_off;
        if (cp.offset > live_off || cp.used_bytes > live_used ||
            cp.alignment_padding > stats_.alignment_padding) [[unlikely]] {
            return false;
        }
        if (live_used > stats_.peak_bytes) {
            stats_.peak_bytes = live_used;
        }
#ifdef ARENIX_DEBUG_POISON
        if (live_off > cp.offset) {
            std::memset(current_->data + cp.offset, 0xDD, live_off - cp.offset);
        }
#endif
#ifndef ARENIX_MINIMAL_STATS
        current_->padding_bytes =
            cp.alignment_padding >= base_padding_ ? (cp.alignment_padding - base_padding_) : 0;
        stats_.alignment_padding = cp.alignment_padding;
        stats_.remaining_bytes = stats_.total_capacity - cp.used_bytes;
        ++stats_.rollbacks;
        record_event(EventKind::Rollback, live_used - cp.used_bytes);
#endif
        current_->offset = cp.offset;
        cur_ = current_->data + cp.offset;
        stats_.used_bytes = cp.used_bytes;
        return true;
    }

    sync_current();
    if (cp.used_bytes > stats_.used_bytes || cp.alignment_padding > stats_.alignment_padding)
        [[unlikely]] {
        return false;
    }

    // Validate oversized LIFO target before mutating any list.
    if (cp.oversized_head != oversized_head_ && cp.oversized_head != nullptr &&
        !list_contains(oversized_head_, cp.oversized_head)) {
        return false;
    }

    // Verify cp.block lies in [head_, current_] and accumulate regular base_used_/base_padding_.
    bool found = false;
    std::size_t new_base_used = 0;
    std::size_t new_base_padding = 0;
    for (Block* b = head_; b != nullptr; b = b->next) {
        if (b == cp.block) {
            if (cp.offset > b->capacity) {
                return false;
            }
            if (b == current_ && cp.offset > b->offset) {
                return false;
            }
            found = true;
            break;
        }
        if (b == current_) {
            return false;
        }
        new_base_used += b->offset;
        new_base_padding += b->padding_bytes;
    }
    if (!found) {
        return false;
    }

    const std::size_t prev_used = stats_.used_bytes;

    // Pop oversized slabs allocated after cp back onto oversized_free_.
    while (oversized_head_ != cp.oversized_head) {
        Block* ob = oversized_head_;
        oversized_head_ = ob->next;
#ifdef ARENIX_DEBUG_POISON
        if (ob->offset > 0) {
            std::memset(ob->data, 0xDD, ob->offset);
        }
#endif
        ob->offset = 0;
        ob->padding_bytes = 0;
        ob->next = oversized_free_;
        oversized_free_ = ob;
    }
    // Include still-live oversized slabs in base_used_ / base_padding_.
    for (Block* ob = oversized_head_; ob != nullptr; ob = ob->next) {
        new_base_used += ob->offset;
        new_base_padding += ob->padding_bytes;
    }

#ifdef ARENIX_DEBUG_POISON
    if (cp.block->offset > cp.offset) {
        std::memset(cp.block->data + cp.offset, 0xDD, cp.block->offset - cp.offset);
    }
#endif
    cp.block->offset = cp.offset;
    for (Block* b = cp.block->next; b != nullptr; b = b->next) {
#ifdef ARENIX_DEBUG_POISON
        if (b->offset > 0) {
            std::memset(b->data, 0xDD, b->offset);
        }
#endif
        b->offset = 0;
        b->padding_bytes = 0;
    }

    base_used_ = new_base_used;
    base_padding_ = new_base_padding;
#ifndef ARENIX_MINIMAL_STATS
    cp.block->padding_bytes =
        cp.alignment_padding >= new_base_padding ? (cp.alignment_padding - new_base_padding) : 0;
    stats_.alignment_padding = cp.alignment_padding;
#endif
    set_current(cp.block);
    stats_.used_bytes = cp.used_bytes;
    stats_.remaining_bytes = stats_.total_capacity - stats_.used_bytes;
#ifndef ARENIX_MINIMAL_STATS
    ++stats_.rollbacks;
    record_event(EventKind::Rollback, prev_used - cp.used_bytes);
#else
    (void)prev_used;
#endif
    return true;
}

std::size_t Region::snapshot_blocks(BlockSnapshot* out, std::size_t max_count) const noexcept {
    if (!out || max_count == 0) {
        return 0;
    }
    const std::size_t live_off =
        current_ ? static_cast<std::size_t>(cur_ - current_->data) : 0;
#ifndef ARENIX_MINIMAL_STATS
    const std::size_t live_pad =
        stats_.alignment_padding >= base_padding_ ? (stats_.alignment_padding - base_padding_) : 0;
#endif
    std::size_t count = 0;
    auto emit_list = [&](Block* list) {
        for (Block* b = list; b != nullptr && count < max_count; b = b->next, ++count) {
            const bool is_cur = (b == current_);
            out[count] = BlockSnapshot{
                count,
                reinterpret_cast<std::uintptr_t>(b->data),
                b->capacity,
                is_cur ? live_off : b->offset,
#ifndef ARENIX_MINIMAL_STATS
                is_cur ? live_pad : b->padding_bytes,
#else
                b->padding_bytes,
#endif
                is_cur,
                b->is_oversized,
            };
        }
    };
    emit_list(head_);
    emit_list(oversized_head_);
    emit_list(oversized_free_);
    return count;
}

std::size_t Region::snapshot_events(RegionEvent* out, std::size_t max_count) const noexcept {
    if (!out || max_count == 0 || event_count_ == 0) {
        return 0;
    }
    const std::size_t n = std::min(max_count, event_count_);
    const std::size_t start = (event_head_ + kMaxEvents - n) % kMaxEvents;
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = events_[(start + i) % kMaxEvents];
    }
    return n;
}

Stats Region::stats() const noexcept {
    Stats out = stats_;
    const std::size_t live_used =
        current_ ? (base_used_ + static_cast<std::size_t>(cur_ - current_->data)) : 0;
    out.used_bytes = live_used;
    if (live_used > out.peak_bytes) {
        out.peak_bytes = live_used;
    }
    out.remaining_bytes =
        out.total_capacity >= live_used ? (out.total_capacity - live_used) : 0;
    return out;
}

}  // namespace arenix
