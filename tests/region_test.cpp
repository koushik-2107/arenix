#include "arenix/allocator.hpp"
#include "arenix/arenix_c.h"
#include "arenix/perf.hpp"
#include "arenix/pmr.hpp"
#include "arenix/region.hpp"
#include "arenix/telemetry.hpp"
#include "arenix/thread_local.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#if defined(__linux__) && defined(ARENIX_DEBUG_GUARD_PAGES)
#include <csignal>
#include <sys/wait.h>
#endif

#define ARENIX_CHECK(cond)                                                     \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::cerr << "CHECK FAILED: " << #cond << " at " << __FILE__ << ":" \
                      << __LINE__ << "\n";                                     \
            std::abort();                                                      \
        }                                                                      \
    } while (0)

namespace {

bool is_aligned(const void* ptr, std::size_t align) {
    return (reinterpret_cast<std::uintptr_t>(ptr) % align) == 0;
}

void test_init_and_zero_capacity() {
    arenix::Region zero(0, arenix::GrowthPolicy::Geometric2x);
    ARENIX_CHECK(!zero.is_valid());
    ARENIX_CHECK(zero.allocate(16, 8) == nullptr);
    ARENIX_CHECK(zero.stats().failed_allocations == 1);

    arenix::Region ok(1024, arenix::GrowthPolicy::None);
    ARENIX_CHECK(ok.is_valid());
    ARENIX_CHECK(ok.stats().active_blocks == 1);
    ARENIX_CHECK(ok.stats().total_capacity >= 1024);
}

void test_alignment_matrix_and_non_overlap() {
    arenix::Region r(16384, arenix::GrowthPolicy::None);
    const std::array<std::size_t, 9> aligns = {1, 2, 4, 8, 16, 32, 64, 128, 256};

    std::uintptr_t prev_end = 0;
    for (std::size_t a : aligns) {
        auto* p = static_cast<std::uint8_t*>(r.allocate(13, a));
        ARENIX_CHECK(p != nullptr);
        ARENIX_CHECK(is_aligned(p, a));
        const auto start = reinterpret_cast<std::uintptr_t>(p);
        ARENIX_CHECK(start >= prev_end);
        prev_end = start + 13;
    }

    // 4096-byte page alignment
    void* pg = r.allocate(64, 4096);
    ARENIX_CHECK(pg != nullptr && is_aligned(pg, 4096));
#ifndef ARENIX_MINIMAL_STATS
    ARENIX_CHECK(r.stats().alignment_padding > 0);
#endif
}

void test_invalid_inputs_overflow_and_oom() {
    arenix::Region r(128, arenix::GrowthPolicy::None);
    ARENIX_CHECK(r.allocate(0, 8) == nullptr);
    ARENIX_CHECK(r.allocate(16, 0) == nullptr);
    ARENIX_CHECK(r.allocate(16, 3) == nullptr);
    ARENIX_CHECK(r.allocate(16, 5) == nullptr);
    ARENIX_CHECK(r.allocate(std::numeric_limits<std::size_t>::max(), 16) == nullptr);
    ARENIX_CHECK(r.allocate(std::numeric_limits<std::size_t>::max() - 8, 64) == nullptr);

    ARENIX_CHECK(r.allocate(100, 16) != nullptr);
    ARENIX_CHECK(r.allocate(64, 16) == nullptr);

    const auto st = r.stats();
    ARENIX_CHECK(st.failed_allocations == 7);
    ARENIX_CHECK(st.used_bytes <= st.total_capacity);
    ARENIX_CHECK(st.used_bytes + st.remaining_bytes == st.total_capacity);
}

void test_growth_policies_and_oversized() {
    // Fixed growth keeps block sizes equal to initial (aligned to 64 B).
    arenix::Region fixed(256, arenix::GrowthPolicy::Fixed);
    auto* anchor = fixed.construct<std::uint64_t>(0x1122334455667788ULL);
    ARENIX_CHECK(anchor != nullptr);
    for (int i = 0; i < 10; ++i) {
        ARENIX_CHECK(fixed.allocate(128, 16) != nullptr);
    }
    ARENIX_CHECK(*anchor == 0x1122334455667788ULL);
    ARENIX_CHECK(fixed.stats().active_blocks >= 5);

    // Geometric2x respects max_block_size and isolates oversized blocks.
    arenix::Region geo(128, arenix::GrowthPolicy::Geometric2x, 512);
    auto* first = geo.construct<std::uint32_t>(0xDEADBEEF);
    ARENIX_CHECK(first != nullptr);
    void* big = geo.allocate(4096, 64);
    ARENIX_CHECK(big != nullptr && is_aligned(big, 64));
    ARENIX_CHECK(geo.stats().oversized_blocks == 1);

    // Next regular allocation still obeys max_block_size (512), not 4096 * 2,
    // and segregated oversized slabs are emitted after regular blocks.
    ARENIX_CHECK(geo.allocate(64, 16) != nullptr);
    std::array<arenix::BlockSnapshot, 16> blocks{};
    const std::size_t n = geo.snapshot_blocks(blocks.data(), blocks.size());
    ARENIX_CHECK(n >= 2);
    ARENIX_CHECK(!blocks[0].is_oversized);
    ARENIX_CHECK(blocks[0].capacity <= 512);
    bool found_oversized = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (blocks[i].is_oversized) {
            found_oversized = true;
        } else {
            ARENIX_CHECK(blocks[i].capacity <= 512);
        }
    }
    ARENIX_CHECK(found_oversized);
    ARENIX_CHECK(*first == 0xDEADBEEF);
}

void test_reset_policies() {
    arenix::Region retain(128, arenix::GrowthPolicy::Geometric2x, 4096, arenix::ResetPolicy::RetainBlocks);
    for (int i = 0; i < 16; ++i) {
        ARENIX_CHECK(retain.allocate(64, 16) != nullptr);
    }
    const std::size_t blocks_before = retain.stats().active_blocks;
    const std::size_t growth_before = retain.stats().growth_events;
    retain.reset();
    ARENIX_CHECK(retain.stats().active_blocks == blocks_before);
    ARENIX_CHECK(retain.stats().used_bytes == 0);
    ARENIX_CHECK(retain.stats().alignment_padding == 0);
    for (int i = 0; i < 16; ++i) {
        ARENIX_CHECK(retain.allocate(64, 16) != nullptr);
    }
    ARENIX_CHECK(retain.stats().growth_events == growth_before);

    arenix::Region release(128, arenix::GrowthPolicy::Geometric2x, 4096, arenix::ResetPolicy::ReleaseExtraBlocks);
    for (int i = 0; i < 16; ++i) {
        ARENIX_CHECK(release.allocate(64, 16) != nullptr);
    }
    ARENIX_CHECK(release.stats().active_blocks > 1);
    release.reset();
    ARENIX_CHECK(release.stats().active_blocks == 1);
    ARENIX_CHECK(release.stats().released_blocks >= 1);
    ARENIX_CHECK(release.stats().used_bytes == 0);
    ARENIX_CHECK(release.stats().total_capacity == release.stats().remaining_bytes);
}

void test_checkpoints_nested_and_invalid() {
    arenix::Region r(128, arenix::GrowthPolicy::Geometric2x);
    arenix::Region other(128, arenix::GrowthPolicy::None);

    auto* keep = r.construct<int>(42);
    ARENIX_CHECK(keep != nullptr);
    const auto cp1 = r.checkpoint();
    ARENIX_CHECK(r.allocate(64, 16) != nullptr);
    const auto cp2 = r.checkpoint();
    // Push into a new block
    for (int i = 0; i < 8; ++i) {
        ARENIX_CHECK(r.allocate(64, 16) != nullptr);
    }

    // Wrong owner rejected
    ARENIX_CHECK(!other.rollback(cp1));

    // Roll back to cp2 first, then cp1
    ARENIX_CHECK(r.rollback(cp2));
    // Re-rolling back to cp2 after cp1 invalidates cp2
    ARENIX_CHECK(r.rollback(cp1));
    ARENIX_CHECK(!r.rollback(cp2));
    ARENIX_CHECK(*keep == 42);

    // Post-reset rejects old checkpoint
    r.reset();
    ARENIX_CHECK(!r.rollback(cp1));
}

void test_pmr_adapter() {
    arenix::Region r(1024, arenix::GrowthPolicy::Geometric2x);
    arenix::RegionResource res(r);

    // Scope PMR containers so their destructors finish before r.reset() reclaims backing memory.
    {
        std::pmr::vector<int> vec(&res);
        for (int i = 0; i < 100; ++i) {
            vec.push_back(i * 3);
        }
        std::pmr::string str("arenix-pmr-integration-test-string-long-enough-to-heap-alloc", &res);
        std::pmr::unordered_map<int, int> map(&res);
        for (int i = 0; i < 20; ++i) {
            map[i] = i + 100;
        }

        ARENIX_CHECK(vec[99] == 297);
        ARENIX_CHECK(str.find("arenix-pmr") == 0);
        ARENIX_CHECK(map.at(19) == 119);
        ARENIX_CHECK(r.stats().used_bytes > 0);
    }
    r.reset();
    ARENIX_CHECK(r.stats().used_bytes == 0);
}

void test_telemetry_and_security() {
    arenix::Region r(512, arenix::GrowthPolicy::Geometric2x);
    ARENIX_CHECK(r.allocate(128, 32) != nullptr);
    const auto cp = r.checkpoint();
    ARENIX_CHECK(r.allocate(1024, 64) != nullptr);
    ARENIX_CHECK(r.rollback(cp));

    const std::string dir = arenix::default_telemetry_dir();
    const std::string snap = dir + "/arenix_test_" + std::to_string(::getpid()) + ".json";
    const std::string link = dir + "/arenix_symlink_" + std::to_string(::getpid()) + ".json";

    arenix::TelemetryMeta meta;
    meta.label = "test\"label";
    meta.workload = "unit";
    ARENIX_CHECK(arenix::write_telemetry_snapshot(r, snap, meta));

    // Verify 0600 permissions
    struct stat st{};
    ARENIX_CHECK(::stat(snap.c_str(), &st) == 0);
    ARENIX_CHECK((st.st_mode & 0777) == 0600);

    // Verify escaped JSON and expected fields
    std::ifstream in(snap);
    std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ARENIX_CHECK(body.find("\"schema_version\": 1") != std::string::npos);
    ARENIX_CHECK(body.find("test\\\"label") != std::string::npos);
    ARENIX_CHECK(body.find("\"blocks\": [") != std::string::npos);
    ARENIX_CHECK(body.find("\"events\": [") != std::string::npos);

    // Reject path traversal
    ARENIX_CHECK(!arenix::write_telemetry_snapshot(r, dir + "/../evil.json", meta));

    // Reject directory target
    ARENIX_CHECK(!arenix::write_telemetry_snapshot(r, dir, meta));

    // Reject writing over symlink
    ::unlink(link.c_str());
    ARENIX_CHECK(::symlink(snap.c_str(), link.c_str()) == 0);
    ARENIX_CHECK(!arenix::write_telemetry_snapshot(r, link, meta));

    ::unlink(link.c_str());
    ::unlink(snap.c_str());

    // Dynamic telemetry: >64 blocks must NOT truncate silently.
    arenix::Region many(64, arenix::GrowthPolicy::Fixed);
    for (int i = 0; i < 70; ++i) {
        ARENIX_CHECK(many.allocate(64, 64) != nullptr);
    }
    ARENIX_CHECK(many.stats().active_blocks >= 70);
    const std::string many_snap = dir + "/arenix_many_" + std::to_string(::getpid()) + ".json";
    ARENIX_CHECK(arenix::write_telemetry_snapshot(many, many_snap, meta));
    std::ifstream min(many_snap);
    std::string mbody((std::istreambuf_iterator<char>(min)), std::istreambuf_iterator<char>());
    ARENIX_CHECK(mbody.find("\"blocks_truncated\": false") != std::string::npos);
    ARENIX_CHECK(mbody.find("\"index\": 69") != std::string::npos);
    ::unlink(many_snap.c_str());
}

void test_stress_invariants() {
    arenix::Region r(256, arenix::GrowthPolicy::Geometric2x, 8192);
    std::mt19937 rng(42);
    std::uniform_int_distribution<std::size_t> size_dist(1, 512);
    std::array<std::size_t, 5> aligns = {1, 4, 8, 16, 64};

    for (int iter = 0; iter < 500; ++iter) {
        const std::size_t sz = size_dist(rng);
        const std::size_t al = aligns[iter % aligns.size()];
        auto* p = static_cast<std::uint8_t*>(r.allocate(sz, al));
        ARENIX_CHECK(p != nullptr && is_aligned(p, al));
        // Write into full range to let ASan detect any overrun/overlap.
        p[0] = static_cast<std::uint8_t>(iter & 0xFF);
        p[sz - 1] = static_cast<std::uint8_t>((iter >> 1) & 0xFF);

        const auto st = r.stats();
        ARENIX_CHECK(st.used_bytes + st.remaining_bytes == st.total_capacity);
#ifndef ARENIX_MINIMAL_STATS
        ARENIX_CHECK(st.used_bytes <= st.peak_bytes);
#endif
        ARENIX_CHECK(st.alignment_padding <= st.used_bytes);

        if (iter % 120 == 119) {
            r.reset();
        }
    }
}

void test_checkpoint_guard() {
    arenix::Region r(1024, arenix::GrowthPolicy::Geometric2x);
    auto* keep = r.construct<int>(7);
    ARENIX_CHECK(keep != nullptr);
    const std::size_t base_used = r.stats().used_bytes;

    // Default behavior: auto-rollback on scope exit.
    {
        arenix::CheckpointGuard guard(r);
        ARENIX_CHECK(guard.is_active());
        ARENIX_CHECK(r.allocate(128, 16) != nullptr);
        ARENIX_CHECK(r.stats().used_bytes > base_used);
    }
    ARENIX_CHECK(r.stats().used_bytes == base_used);
    ARENIX_CHECK(*keep == 7);

    // Commit/dismiss keeps allocations.
    {
        arenix::CheckpointGuard guard(r);
        ARENIX_CHECK(r.allocate(64, 16) != nullptr);
        guard.commit();
        ARENIX_CHECK(!guard.is_active());
    }
    ARENIX_CHECK(r.stats().used_bytes > base_used);

    // Move semantics: moved-from guard does not double-rollback.
    const std::size_t before_move = r.stats().used_bytes;
    {
        arenix::CheckpointGuard g1(r);
        ARENIX_CHECK(r.allocate(128, 16) != nullptr);
        arenix::CheckpointGuard g2(std::move(g1));
        ARENIX_CHECK(!g1.is_active());
        ARENIX_CHECK(g2.is_active());
    }
    ARENIX_CHECK(r.stats().used_bytes == before_move);
}

void test_thread_local_region() {
    constexpr int kThreads = 4;
    constexpr int kIters = 1000;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([t, &failures]() {
            auto& reg = arenix::ThreadLocalRegion::current(4096);
            reg.reset();
            auto* anchor = reg.construct<int>(t + 100);
            if (!anchor) {
                failures.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            for (int i = 0; i < kIters; ++i) {
                auto* p = static_cast<std::uint64_t*>(
                    arenix::ThreadLocalRegion::allocate(sizeof(std::uint64_t), alignof(std::uint64_t)));
                if (!p || !is_aligned(p, alignof(std::uint64_t))) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                *p = static_cast<std::uint64_t>(t * 10000 + i);
            }
            if (*anchor != t + 100) {
                failures.fetch_add(1, std::memory_order_relaxed);
            }
            reg.reset();
        });
    }
    for (auto& w : workers) {
        w.join();
    }
    ARENIX_CHECK(failures.load() == 0);
}

void test_c_abi() {
    ARENIX_CHECK(arenix_region_create(0, ARENIX_GROWTH_NONE, 0) == nullptr);
    ARENIX_CHECK(arenix_region_alloc(nullptr, 16, 8) == nullptr);
    arenix_region_reset(nullptr);
    arenix_region_destroy(nullptr);

    arenix_region_t* reg = arenix_region_create_ex(
        256, ARENIX_GROWTH_GEOMETRIC_2X, 4096, ARENIX_RESET_RELEASE_EXTRA_BLOCKS);
    ARENIX_CHECK(reg != nullptr);

    auto* x = static_cast<std::uint32_t*>(arenix_region_alloc_zeroed(reg, sizeof(std::uint32_t), 0));
    ARENIX_CHECK(x != nullptr && *x == 0U);
    *x = 0xCAFEBABEU;
    ARENIX_CHECK(arenix_region_try_extend(reg, x, sizeof(std::uint32_t), 16) == 1);

    arenix_checkpoint_t cp{};
    ARENIX_CHECK(arenix_region_checkpoint(reg, &cp) == 1);
    ARENIX_CHECK(arenix_region_checkpoint(nullptr, &cp) == 0);
    ARENIX_CHECK(arenix_region_alloc(reg, 512, 64) != nullptr);
    ARENIX_CHECK(arenix_region_rollback(reg, &cp) == 1);
    ARENIX_CHECK(*x == 0xCAFEBABEU);

    arenix_block_snapshot_t blks[8]{};
    ARENIX_CHECK(arenix_region_snapshot_blocks(reg, blks, std::numeric_limits<std::size_t>::max()) >= 1);
    arenix_event_t evs[arenix::Region::kMaxEvents]{};
    ARENIX_CHECK(arenix_region_snapshot_events(reg, evs, std::numeric_limits<std::size_t>::max()) >= 1);

    arenix_stats_t st{};
    ARENIX_CHECK(arenix_region_stats(reg, &st) == 1);
    ARENIX_CHECK(arenix_region_stats(nullptr, &st) == 0);
    ARENIX_CHECK(st.active_blocks >= 1);
    ARENIX_CHECK(st.used_bytes + st.remaining_bytes == st.total_capacity);

    arenix_region_reset(reg);
    ARENIX_CHECK(arenix_region_stats(reg, &st) == 1 && st.active_blocks == 1);
    ARENIX_CHECK(arenix_region_rollback(reg, &cp) == 0);
    arenix_region_destroy(reg);
}

void test_hot_path_and_oversized_reuse_invariants() {
    arenix::Region r(128, arenix::GrowthPolicy::Geometric2x, 512);
    ARENIX_CHECK(r.allocate(64, 16) != nullptr);
    // Live offset in snapshot_blocks must match stats().used_bytes even before reset/checkpoint.
    std::array<arenix::BlockSnapshot, 8> snaps{};
    ARENIX_CHECK(r.snapshot_blocks(snaps.data(), snaps.size()) == 1);
    ARENIX_CHECK(snaps[0].offset == r.stats().used_bytes);
    ARENIX_CHECK(r.stats().peak_bytes >= r.stats().used_bytes);

    // Force an oversized block, reset (retain), then verify a small allocation stays in regular
    // blocks while the retained oversized slab remains unused on oversized_free_.
    const auto cp_before_big = r.checkpoint();
    ARENIX_CHECK(r.allocate(4096, 64) != nullptr);
    ARENIX_CHECK(r.stats().oversized_blocks == 1);
    // Rollback across oversized block recycles it onto oversized_free_.
    ARENIX_CHECK(r.rollback(cp_before_big));
    ARENIX_CHECK(r.allocate(4096, 64) != nullptr); // must reuse free oversized slab (still 1)
    ARENIX_CHECK(r.stats().oversized_blocks == 1);
    r.reset();
    ARENIX_CHECK(r.allocate(120, 16) != nullptr); // fills head_
    ARENIX_CHECK(r.allocate(32, 16) != nullptr);  // goes to new regular slab, NOT oversized
    const std::size_t n = r.snapshot_blocks(snaps.data(), snaps.size());
    ARENIX_CHECK(n >= 3);
    bool saw_empty_oversized = false;
    bool saw_second_regular = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (snaps[i].is_oversized) {
            ARENIX_CHECK(snaps[i].offset == 0);
            saw_empty_oversized = true;
        } else if (i > 0) {
            ARENIX_CHECK(snaps[i].offset >= 32);
            saw_second_regular = true;
        }
    }
    ARENIX_CHECK(saw_empty_oversized && saw_second_regular);

    // Same-block O(1) rollback accuracy.
    const auto cp = r.checkpoint();
    const std::size_t saved = r.stats().used_bytes;
    ARENIX_CHECK(r.allocate(48, 16) != nullptr);
    ARENIX_CHECK(r.stats().used_bytes > saved);
    ARENIX_CHECK(r.rollback(cp));
    ARENIX_CHECK(r.stats().used_bytes == saved);
}

void test_debug_poison_and_perf() {
    // PerfCounterGroup must always initialize cleanly (either available or honestly restricted).
    arenix::PerfCounterGroup perf;
    perf.start();
    perf.stop();
    const auto pm = perf.read();
    ARENIX_CHECK(!pm.status.empty());

#ifdef ARENIX_DEBUG_POISON
    arenix::Region p(512, arenix::GrowthPolicy::None);
    auto* a = static_cast<std::uint8_t*>(p.allocate(64, 64));
    ARENIX_CHECK(a != nullptr);
    // Fresh slab bytes must be poisoned with 0xAA before caller writes.
    ARENIX_CHECK(a[0] == 0xAA && a[63] == 0xAA);
    a[0] = 0x42;
    const auto cp = p.checkpoint();
    auto* b = static_cast<std::uint8_t*>(p.allocate(64, 64));
    ARENIX_CHECK(b != nullptr);
    b[0] = 0x11;
    b[63] = 0x22;
    ARENIX_CHECK(p.rollback(cp));
    // Reclaimed bytes on rollback must be poisoned with 0xDD.
    ARENIX_CHECK(b[0] == 0xDD && b[63] == 0xDD);
    ARENIX_CHECK(a[0] == 0x42);
    p.reset();
    // Reclaimed bytes on reset must be poisoned with 0xDD.
    ARENIX_CHECK(a[0] == 0xDD && a[63] == 0xDD);
#endif
}

void test_external_sbo_buffer() {
    alignas(64) std::byte stack_buf[512];
    arenix::Region r(stack_buf, sizeof(stack_buf), arenix::GrowthPolicy::Geometric2x,
                     2048, arenix::ResetPolicy::ReleaseExtraBlocks);
    ARENIX_CHECK(r.is_valid());
    auto* p = static_cast<std::uint8_t*>(r.allocate(128, 64));
    ARENIX_CHECK(p != nullptr && is_aligned(p, 64));
    const auto base = reinterpret_cast<std::uintptr_t>(stack_buf);
    const auto p_addr = reinterpret_cast<std::uintptr_t>(p);
    ARENIX_CHECK(p_addr >= base && p_addr + 128 <= base + sizeof(stack_buf));
    p[0] = 0x55;
    // Spill beyond stack buffer onto heap block.
    void* spilled = r.allocate(512, 64);
    ARENIX_CHECK(spilled != nullptr);
    ARENIX_CHECK(r.stats().active_blocks == 2);
    // Reset frees heap block while keeping caller-owned external head intact.
    r.reset();
    ARENIX_CHECK(r.stats().active_blocks == 1);
    ARENIX_CHECK(r.stats().used_bytes == 0);
    // Invalid external buffer constructor produces invalid Region cleanly.
    arenix::Region bad(nullptr, 512);
    ARENIX_CHECK(!bad.is_valid());
    arenix::Region tiny(stack_buf, 0);
    ARENIX_CHECK(!tiny.is_valid());
}

void test_try_extend_zeroed_and_array() {
    arenix::Region r(256, arenix::GrowthPolicy::None);
    auto* buf = static_cast<std::uint8_t*>(r.allocate_zeroed(32, 16));
    ARENIX_CHECK(buf != nullptr);
    for (int i = 0; i < 32; ++i) {
        ARENIX_CHECK(buf[i] == 0);
    }
    // Grow tail in place without copy.
    buf[0] = 0xAB;
    buf[31] = 0xCD;
    ARENIX_CHECK(r.try_extend(buf, 32, 64));
    ARENIX_CHECK(buf[0] == 0xAB && buf[31] == 0xCD);
    ARENIX_CHECK(r.try_extend(buf, 64, 64));
    ARENIX_CHECK(!r.try_extend(buf, 64, 32));
    // Allocate a second chunk so `buf` is no longer at the tail.
    auto* second = r.allocate(16, 16);
    ARENIX_CHECK(second != nullptr);
    ARENIX_CHECK(!r.try_extend(buf, 64, 96));
    // Trying to extend past end of slab fails cleanly.
    ARENIX_CHECK(!r.try_extend(second, 16, 4096));

    // Checked typed array allocation (overflow + normal).
    ARENIX_CHECK(r.allocate_array<std::uint64_t>(0) == nullptr);
    ARENIX_CHECK(r.allocate_array<std::uint64_t>(
                     std::numeric_limits<std::size_t>::max() / 4) == nullptr);
    auto* arr = r.allocate_array<std::uint32_t>(4);
    ARENIX_CHECK(arr != nullptr && is_aligned(arr, alignof(std::uint32_t)));
    arr[0] = 10;
    arr[3] = 40;
    ARENIX_CHECK(arr[0] == 10 && arr[3] == 40);
}

struct TrackedObj {
    std::vector<int>* log;
    int id;
    TrackedObj(std::vector<int>* l, int i, bool fail = false) : log(l), id(i) {
        if (fail) {
            throw std::runtime_error("boom");
        }
        log->push_back(id);
    }
    ~TrackedObj() noexcept { log->push_back(-id); }
};

void test_region_allocator_and_scoped_region() {
    arenix::Region r(4096, arenix::GrowthPolicy::Geometric2x);
    {
        arenix::RegionAllocator<int> alloc(r);
        std::vector<int, arenix::RegionAllocator<int>> vec(alloc);
        for (int i = 0; i < 64; ++i) {
            vec.push_back(i * 2);
        }
        ARENIX_CHECK(vec[63] == 126);
        ARENIX_CHECK(alloc == arenix::RegionAllocator<int>(r));
    }
    r.reset();

    std::vector<int> log;
    {
        arenix::ScopedRegion scoped(r);
        ARENIX_CHECK(scoped.construct_managed<TrackedObj>(&log, 1) != nullptr);
        const auto scp = scoped.checkpoint();
        ARENIX_CHECK(scoped.construct_managed<TrackedObj>(&log, 2) != nullptr);
        ARENIX_CHECK(scoped.construct_managed<TrackedObj>(&log, 3) != nullptr);
        ARENIX_CHECK(scoped.managed_count() == 3);
        bool threw = false;
        try {
            (void)scoped.construct_managed<TrackedObj>(&log, 99, true);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        ARENIX_CHECK(threw && scoped.managed_count() == 3);

        // Partial LIFO rollback destroys 3 then 2, leaving 1 alive.
        ARENIX_CHECK(scoped.rollback(scp));
        ARENIX_CHECK(scoped.managed_count() == 1);
        ARENIX_CHECK((log == std::vector<int>{1, 2, 3, -3, -2}));

        // Reset invalidates previous checkpoint; stale rollback must NOT fire destructors.
        scoped.reset();
        ARENIX_CHECK(scoped.managed_count() == 0);
        ARENIX_CHECK(!scoped.rollback(scp));
        ARENIX_CHECK((log == std::vector<int>{1, 2, 3, -3, -2, -1}));
    }
}

void test_mmap_hugepages_and_guard_pages() {
#if defined(__linux__) && defined(ARENIX_ENABLE_HUGEPAGES) && !defined(ARENIX_DEBUG_GUARD_PAGES)
    constexpr std::size_t k2MiB = 2ULL * 1024ULL * 1024ULL;
    arenix::Region hp(k2MiB, arenix::GrowthPolicy::None);
    ARENIX_CHECK(hp.is_valid());
    std::array<arenix::BlockSnapshot, 2> snaps{};
    ARENIX_CHECK(hp.snapshot_blocks(snaps.data(), snaps.size()) == 1);
    ARENIX_CHECK((snaps[0].base_addr % k2MiB) == 0);
    ARENIX_CHECK(hp.allocate(64, 64) != nullptr);
    const std::size_t released = hp.release_unused_pages();
    ARENIX_CHECK(released > 0);
#endif
#if defined(__linux__) && defined(ARENIX_DEBUG_GUARD_PAGES)
    const pid_t pid = ::fork();
    ARENIX_CHECK(pid >= 0);
    if (pid == 0) {
        arenix::Region gp(4096, arenix::GrowthPolicy::None);
        auto* p = static_cast<volatile std::uint8_t*>(gp.allocate(4096, 64));
        if (!p) {
            ::_exit(2);
        }
        // 1-byte overflow past slab end must hit PROT_NONE guard page (SIGSEGV).
        p[4096] = 0xFF;
        ::_exit(0);
    }
    int status = 0;
    ARENIX_CHECK(::waitpid(pid, &status, 0) == pid);
    ARENIX_CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
#endif
}

void test_movable_region_and_pool() {
    auto make_region = []() -> arenix::Region {
        arenix::Region r(256, arenix::GrowthPolicy::Geometric2x);
        (void)r.construct<int>(12345);
        return r;
    };
    arenix::Region moved = make_region();
    ARENIX_CHECK(moved.is_valid() && moved.id() > 0);
    const std::uint64_t orig_id = moved.id();
    const auto cp = moved.checkpoint();
    ARENIX_CHECK(moved.allocate(128, 16) != nullptr);

    arenix::Region moved2(std::move(moved));
    ARENIX_CHECK(!moved.is_valid() && moved2.is_valid() && moved2.id() == orig_id);
    // Checkpoint taken before move still rolls back cleanly after move!
    ARENIX_CHECK(moved2.rollback(cp));

    // Move an external SBO region preserving inline_head_ fixup.
    alignas(64) std::byte sbo_buf[256];
    arenix::Region sbo1(sbo_buf, sizeof(sbo_buf), arenix::GrowthPolicy::None);
    auto* sp = sbo1.construct<int>(77);
    ARENIX_CHECK(sp != nullptr);
    arenix::Region sbo2(std::move(sbo1));
    ARENIX_CHECK(!sbo1.is_valid() && sbo2.is_valid());
    sbo2.reset();
    ARENIX_CHECK(sbo2.stats().used_bytes == 0);

    // Cross-thread RegionPool with RAII Lease and max_pooled cap.
    arenix::RegionPool pool(1024, arenix::GrowthPolicy::Geometric2x, 4096,
                            arenix::ResetPolicy::ReleaseExtraBlocks, 2);
    std::atomic<int> ok{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&pool, &ok]() {
            auto lease = pool.acquire_scoped();
            void* p = lease->allocate(128, 16);
            if (p != nullptr) {
                ok.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    ARENIX_CHECK(ok.load() == 4);
    ARENIX_CHECK(pool.pooled_count() <= 2);
}

}  // namespace

int main() {
    test_init_and_zero_capacity();
    test_alignment_matrix_and_non_overlap();
    test_invalid_inputs_overflow_and_oom();
    test_growth_policies_and_oversized();
    test_reset_policies();
    test_checkpoints_nested_and_invalid();
    test_pmr_adapter();
    test_telemetry_and_security();
    test_stress_invariants();
    test_checkpoint_guard();
    test_thread_local_region();
    test_c_abi();
    test_hot_path_and_oversized_reuse_invariants();
    test_debug_poison_and_perf();
    test_external_sbo_buffer();
    test_try_extend_zeroed_and_array();
    test_region_allocator_and_scoped_region();
    test_mmap_hugepages_and_guard_pages();
    test_movable_region_and_pool();
    std::cout << "All 19 Arenix test groups passed.\n";
    return 0;
}
