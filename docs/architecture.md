# Arenix Architecture, Public API & Design Decisions

![Arenix Studio Live System Monitor](images/studio-full.png)

## 1. Layered System Overview

Arenix enforces strict separation (`requirements.md` NFR-06): `arenix_core` has zero terminal, HTTP, benchmark, or UI dependencies.

| Layer | Components | Responsibility |
| :--- | :--- | :--- |
| **Core Library (`arenix_core`)** | `region.hpp`, `region.cpp`, `allocator.hpp`, `pmr.hpp`, `thread_local.hpp`, `perf.hpp`, `perf.cpp` | `O(1)` inline bump-pointer allocation, intrusive `64 B`-aligned slabs (trailing-page header for `2 MiB` THP), segregated `oversized_head_`/`oversized_free_` lists, movable `Region` (`uint64_t region_id_`), SBO external-buffer ctor, `try_extend()`, `allocate_zeroed()`, `allocate_array<T>()`, `release_unused_pages()`, `CheckpointGuard`, `RegionPool`, `RegionAllocator<T>`, `ScopedRegion`, `std::pmr` adapter, lock-free `thread_local` arenas, optional `ARENIX_MINIMAL_STATS`, `ARENIX_ENABLE_HUGEPAGES`, `ARENIX_DEBUG_POISON`, and `ARENIX_DEBUG_GUARD_PAGES`. |
| **C11 FFI Boundary** | `arenix_c.h`, `arenix_c.cpp`, `bindings/python/`, `bindings/rust/` | `ARENIX_API`-exported, exception-safe, null-safe opaque-handle ABI (`arenix_region_*` including `create_ex`, `alloc_zeroed`, `try_extend`, `snapshot_blocks`, `snapshot_events`) for C11, Python `ctypes`, Rust (`arenix-sys`), Go, and Zig consumers. |
| **Telemetry Exporter** | `telemetry.hpp`, `telemetry.cpp` | Atomic `O_NOFOLLOW` JSON snapshot writes inside `/tmp/arenix-<uid>/` (`0700` dir, `0600` files) with dynamic block lists (`blocks_total`, `blocks_truncated`, `perf_status`). |
| **CLI & Benchmark Tools** | `cli/arenix_stat.cpp`, `benchmarks/arenix_bench.cpp` | `nvidia-smi`-style terminal monitor, Workloads A–G comparison harness (`p50`/`p95`/`p99`, optional `mimalloc`/`jemalloc`), strict CLI validation (exit code `2`). |
| **Local Monitoring Console** | `studio/` (Rust `std` + React 19 / Tailwind CSS v4) | Loopback-only (`127.0.0.1`) HTTP + multi-line SSE (`/api/stream`) server with 256-bit token auth, strict CSP, `250 ms` TTL cache, `ETag`/`304`, CSV/MD/LaTeX export, embedded SVG `/favicon.ico`, Nagios health checks, `/proc/meminfo`, Docker cgroup v2 virtual memory, and `tmpfs` RAM cache status. |
| **Packaging & CI** | `CMakeLists.txt`, `cmake/{arenixConfig.cmake.in,arenix.pc.in,build_config.hpp.in}`, `.github/workflows/ci.yml` | `arenix::arenix_core` alias, generated `arenix/build_config.hpp` single-source-of-truth flags, `pkg-config`, `install(EXPORT)`, `verify_package.sh` (C++20 + C11 + Python `ctypes`), multi-stage hardened Docker build. |

## 2. Core Data Structures & Invariants
- **`Block` (intrusive header)**: `64 B` cache-line-aligned slab holding `[Block header (64 B) | aligned payload]` in a single allocation (`is_intrusive = true`), eliminating the extra `new Block` heap call. Under `ARENIX_ENABLE_HUGEPAGES`, the header sits in the trailing page so payload pointers remain strictly `2 MiB`-aligned (and safe from `MADV_DONTNEED`/poisoning). Under `ARENIX_DEBUG_GUARD_PAGES`, metadata stays separate from the `PROT_NONE`-guarded `mmap` span.
- **Pointer stability & move semantics**: Growth appends a new `Block` to the linked list; existing addresses never move. `Region` is movable (`Region(Region&&)` / `operator=(Region&&)`) with `inline_head_` self-pointer fixup for external SBO buffers because checkpoints validate an atomic monotonic `uint64_t region_id_` instead of raw `this`.
- **Segregated oversized lists**: Requests larger than the next regular block capacity go onto a dedicated LIFO `oversized_head_` list (recycled via `oversized_free_` on `reset()`/`rollback()`), never splicing into the regular `head_` chain or altering `current_`.
- **Overflow safety**: Checked alignment math (`checked_align_up`) and subtraction-based capacity checks reject `size == 0`, non-power-of-two alignments, and `size_t` overflows without mutating allocator state.
- **Checkpoints & RAII (`CheckpointGuard`)**: LIFO nested contract storing `(owner_id, block, oversized_head, offset, used_bytes, alignment_padding, reset_epoch)`. `region_id_` and `oversized_head_` sit inside cache-line 0, and `sync_current()`/`set_current()` are inlined so same-block `rollback()` executes with zero out-of-line helper calls. `CheckpointGuard` rolls back automatically on scope exit unless `.dismiss()` / `.commit()` is called (non-copyable, cleanly movable).
- **Thread-Local Arenas & `RegionPool`**: `ThreadLocalRegion` wraps each thread's `Region` inside `struct alignas(64) AlignedRegionSlot` to eliminate false sharing and lock contention. `RegionPool` enables cross-thread borrow/return with RAII `Lease` (`acquire_scoped()`) and a bounded `max_pooled` cap.

## 3. Public Headers & Targets

| Header | Key Symbols | Purpose |
| :--- | :--- | :--- |
| `include/arenix/region.hpp` | `Region` (heap + SBO external-buffer ctors, `try_extend()`, `allocate_zeroed()`, `allocate_array<T>()`, `release_unused_pages()`), `CheckpointGuard`, `GrowthPolicy`, `ResetPolicy`, `Stats`, `BlockSnapshot`, `Checkpoint`, `RegionEvent` | Core region allocator, inline cache-line-0 bump-pointer fast path, RAII guard, introspection |
| `include/arenix/allocator.hpp` | `RegionAllocator<T>`, `ScopedRegion`, `ScopedCheckpoint` | Non-virtual C++20 STL allocator and opt-in LIFO destructor-tracking wrapper |
| `arenix/build_config.hpp` *(generated)* | `ARENIX_MINIMAL_STATS`, `ARENIX_ENABLE_HUGEPAGES`, `ARENIX_DEBUG_POISON`, `ARENIX_DEBUG_GUARD_PAGES` | Single-source-of-truth CMake build flag header installed alongside public headers |
| `include/arenix/thread_local.hpp` | `AlignedRegionSlot`, `thread_local_region()`, `ThreadLocalRegion`, `RegionPool` (`Lease`, `acquire_scoped()`) | `alignas(64)` lock-free per-thread arenas & bounded cross-thread pool |
| `include/arenix/pmr.hpp` | `RegionResource` | Drop-in `std::pmr::memory_resource` adapter for STL containers |
| `include/arenix/arenix_c.h` | `ARENIX_API`, `arenix_region_create`, `create_ex`, `alloc`, `alloc_zeroed`, `try_extend`, `reset`, `checkpoint`, `rollback`, `stats`, `snapshot_blocks`, `snapshot_events`, `destroy` | Portable C11 opaque-handle FFI ABI with explicit visibility |
| `include/arenix/perf.hpp` | `PerfMetrics` (`cycles`, `instructions`, `ipc()`, `l1d`/`llc`/`branch`/`dtlb_load_misses`), `PerfCounterGroup`, `detect_perf_status()` | Grouped `PERF_FORMAT_GROUP` Linux `perf_event_open` reader (with hybrid PMU standalone fallback) |
| `include/arenix/telemetry.hpp` | `TelemetryMeta`, `default_telemetry_dir()`, `write_telemetry_snapshot()` | Private (`0700`/`0600`) atomic snapshot export |

## 4. Architecture Decision Records (ADRs)
1. **ADR-01: Chained Blocks vs. `realloc` Buffer** — Guarantees pointer stability on growth (`FR-07`) with a single branch on block exhaustion.
2. **ADR-02: Inline Cache-Line-0 Fast Path + `O(1)` Rollback + `ARENIX_MINIMAL_STATS`** — Placing `cur_`, `end_`, `head_`, `current_`, `base_used_`, and `base_padding_` inline cut Default latency by `9.4%–58.1%` and `ARENIX_MINIMAL_STATS=ON` latency to `0.60–1.80 ns/op` (`6/6` sweep vs `std::pmr`, `1.75x–4.86x`).
3. **ADR-03: Zero-Dependency Rust Backend + Embedded React 19/Tailwind v4 UI** — Builds offline in seconds with zero transitive crates, enforces loopback-only binding, streams multi-line SSE (`/api/stream`), serves embedded assets (including SVG `/favicon.ico`), and eliminates browser console errors.
4. **ADR-04: Atomic JSON Telemetry vs. Raw Shared Memory** — Avoids C++/Rust ABI layout hazards while enforcing OS-level per-user isolation (`0700`/`0600` + `O_NOFOLLOW`).
5. **ADR-05: Offline Built-In Test & Benchmark Harness** — Avoids external downloads so Release, ASan/UBSan, Poison, Hugepages, Guard Pages, Clang, and Docker builds are fast and deterministic offline.
6. **ADR-06: Docker Virtual Memory & RAM Cache Layer** — Uses cgroup v2 (`mem_limit: 512m`, `memswap_limit: 1g`), RAM-backed `tmpfs` (`/tmp/arenix-cache`, `128 MiB`), non-root UID, `read_only: true`, `cap_drop: [ALL]`, and `network_mode: "host"` for strict loopback-only access. Never uses `--privileged` or `/dev/mem`.
7. **ADR-07: Standard CMake Package Export, `build_config.hpp` & C11 ABI** — Exposes `arenix::arenix_core`, generated `arenix/build_config.hpp`, `arenixConfig.cmake`, `arenix.pc`, and opaque `extern "C"` handles so downstream C++20, C11, Python `ctypes`, and Rust FFI projects stay flag-consistent.
8. **ADR-08: Cold `inline_head_` for Zero-Heap SBO & Opt-In `ScopedRegion` / `mmap` Modes** — Keeping the external-buffer `Block` header at the cold end of `Region`, destructor tracking in opt-in `ScopedRegion`, and `mmap` THP/guard pages behind compile-time flags preserves zero overhead on `Region::allocate()` while enabling zero-heap scratch buffers, safe non-trivial unwinding, `2 MiB`-aligned THP, and hardware `SIGSEGV` overflow traps.
9. **ADR-09: Intrusive Slabs, Segregated Oversized Lists & Cache-Line-0 `region_id_`** — Packing `Block` headers inline (trailing page on THP slabs), keeping oversized slabs off the regular `head_` chain (`oversized_head_`/`oversized_free_`), switching `Checkpoint::owner` to `uint64_t region_id_` inside cache-line 0, and inlining `sync_current()`/`set_current()` halves slab heap calls, makes `Region` movable, and boosts `MinimalStats` Workload E to `7.2x` vs `malloc` (`1.9x` vs `std::pmr`, `5.2x` vs `jemalloc`).
10. **ADR-10: Grouped `perf_event_open` & Hardened Keep-Alive Studio** — `PERF_FORMAT_GROUP | PERF_FORMAT_ID` adds atomic `cycles`, `instructions`/IPC, and `dTLB-load-misses` (with hybrid P/E-core fallback). `arenix-studio` enforces `MAX_WORKERS=32`, HTTP/1.1 Keep-Alive (`32` reqs), async-signal-safe `SIGINT`/`SIGTERM` teardown, `0600` binary-tagged `tmpfs` caches, shared `StatusCache` for SSE tabs, Workload G LaTeX export, and depth-aware `json::get_object` parsing.

## 5. Known Limitations
- `Region` itself is single-threaded; use `ThreadLocalRegion` for multi-threaded apps.
- Destructors are not invoked on `reset()` or `rollback()`.
- `arenix-studio` reads Linux `/proc` and `/sys/fs/cgroup`.
