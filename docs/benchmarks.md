# Arenix Benchmarks — Methodology & Incremental Evaluation

![Arenix Workloads A-F Benchmark Comparison](images/benchmark-comparison.png)

## 1. Environment & Methodology
- **CPU**: 13th Gen Intel(R) Core(TM) i7-13620H
- **OS**: Linux `6.8.0-138-generic` `x86_64`
- **Compiler**: GCC `13.3.0` (`-std=c++20`, `Release`)
- **Hardware `perf`**: Enabled on this host after unlocking `perf_event_paranoid=2` (and `CAP_PERFMON`/`CAP_SYS_ADMIN`/root supported in `src/perf.cpp`). Section 3.G reports live L1d, LLC, and branch miss counters alongside real `jemalloc 5.3.0` results. *(Sections 3.A–3.F preserve earlier high-clock baseline sessions where `perf_event_paranoid` was `4`.)*
- **Protocol**: `1` warmup run + `7` measured repetitions per workload (`iters=50,000`, `capacity=65,536 B`, `policy=geometric2x`), reporting the **median** latency per operation (`ns/op`) with identical compiler flags and `asm volatile` optimization barriers across Arenix, `std::pmr::monotonic_buffer_resource`, and `malloc+free`.

## 2. Workloads (A–F)
- **A — Allocation Heavy**: Repeated `32 B` (`16 B`-aligned) allocations.
- **B — Short-Lived Objects**: `10` rounds of allocations followed by bulk `reset()`.
- **C — Mixed-Size & Alignment**: Varying sizes (`16–128 B`) and alignments (`8–64 B`).
- **D — Bulk Reset**: Repeated fill + `reset()` measurement.
- **E — Checkpoint & Rollback**: Alternating persistent allocation + `3` temporary scratch allocations rolled back via `checkpoint()`/`rollback()` (compared against a stack-backed `std::pmr::monotonic_buffer_resource` scratch buffer).
- **F — Capacity Growth**: Starts at `4 KiB` and forces repeated geometric block growth (`9` growth events).

## 3. Incremental Optimization: Before vs. After

Two architectural changes were applied without weakening alignment, overflow, bounds, or security checks:
1. **Inline cache-line-0 bump pointers (`cur_`, `end_`, `base_used_`, `base_padding_`)** inside `arenix::Region` — removes `current_` pointer chasing and the `!current_->is_oversized` branch from `allocate()`, and eliminates the `stats_.used_bytes` RMW under `ARENIX_MINIMAL_STATS=ON`.
2. **O(1) same-block `rollback()` fast path** (`cp.block == current_`) — avoids linear block-list traversal during backtracking, and skips ring-buffer `Checkpoint`/`Rollback` event writes under `ARENIX_MINIMAL_STATS=ON`.

### A. Default Telemetry Mode (Full Live Stats & Event Ring)

| ID | Workload | Before (ns) | **After (ns)** | Change | `std::pmr` (ns) | `malloc+free` (ns) | **vs `std::pmr`** | **vs `malloc`** | Winner |
| :- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :-: |
| **A** | Allocation Heavy | `2.79` | **`1.69`** | **`-39.4%`** | `3.76` | `27.84` | **`2.22x` faster** | **`16.4x`** | **ARX** |
| **B** | Short-Lived Objects | `4.01` | **`1.68`** | **`-58.1%`** | `1.57` | `10.12` | `0.93x` | **`6.0x`** | PMR |
| **C** | Mixed-Size & Alignment | `5.52` | **`2.38`** | **`-56.9%`** | `7.97` | `31.14` | **`3.35x` faster** | **`13.1x`** | **ARX** |
| **D** | Bulk Reset | `1.94` | **`1.68`** | **`-13.4%`** | `1.58` | `10.08` | `0.94x` | **`6.0x`** | PMR |
| **E** | Checkpoint & Rollback | `3.30` | **`2.99`** | **`-9.4%`** | `2.57` | `9.10` | `0.86x` | **`3.0x`** | PMR |
| **F** | Capacity Growth | `3.12` | **`2.47`** | **`-20.8%`** | `7.89` | `30.09` | **`3.19x` faster** | **`12.2x`** | **ARX** |

### B. Zero-Overhead Fast Path (`ARENIX_MINIMAL_STATS=ON`) — 6/6 Sweep

| ID | Workload | Before (ns) | **After (ns)** | Change | `std::pmr` (ns) | `malloc+free` (ns) | **vs `std::pmr`** | **vs `malloc`** | Winner |
| :- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :-: |
| **A** | Allocation Heavy | `2.27` | **`0.97`** | **`-57.3%`** | `3.59` | `26.04` | **`3.70x` faster** | **`26.9x`** | **ARX** |
| **B** | Short-Lived Objects | `1.74` | **`0.60`** | **`-65.5%`** | `1.56` | `10.12` | **`2.60x` faster** | **`16.9x`** | **ARX** |
| **C** | Mixed-Size & Alignment | `2.45` | **`1.62`** | **`-33.9%`** | `7.88` | `30.71` | **`4.86x` faster** | **`18.9x`** | **ARX** |
| **D** | Bulk Reset | `1.66` | **`0.60`** | **`-63.9%`** | `1.57` | `10.05` | **`2.62x` faster** | **`16.8x`** | **ARX** |
| **E** | Checkpoint & Rollback | `2.71` | **`1.39`** | **`-48.7%`** | `2.43` | `9.29` | **`1.75x` faster** | **`6.7x`** | **ARX** |
| **F** | Capacity Growth | `2.65` | **`1.80`** | **`-32.1%`** | `8.05` | `30.15` | **`4.47x` faster** | **`16.8x`** | **ARX** |

### C. Workload G — Multi-Threaded Scaling (`ThreadLocalRegion` vs `malloc+free`)
Measured simultaneously across threads with an atomic start gate (`ops_per_thread=50,000`, `16` logical cores on i7-13620H, `ARENIX_MINIMAL_STATS=ON`, best of 2 timed passes after warmup):

| Threads | Arenix `M allocs/s` | Arenix Efficiency | `malloc` `M allocs/s` | `malloc` Efficiency | Speedup vs `malloc` |
| ---: | ---: | ---: | ---: | ---: | ---: |
| `1` | `655.3` | `100.0%` | `23.5` | `100.0%` | **`27.9x`** |
| `2` | **`1,589.2`** | `121.3%` | `30.3` | `64.3%` | **`52.5x`** |
| `4` | **`3,301.1`** | `125.9%` | `86.5` | `92.0%` | **`38.1x`** |
| `8` | **`3,658.5`** | `69.8%` | `75.0` | `39.9%` | **`48.8x`** |

*(Default full-telemetry mode also hits `1,279.4 M allocs/s` at 4 threads — `38.6x` vs `malloc`. Note: `>100%` efficiency at `2T`/`4T` reflects hybrid P/E-core CPU frequency ramp / turbo differences relative to the 1T run; reported transparently without smoothing.)*

### D. Optional Allocator Baselines & Hardware Counters
- **`jemalloc` (`5.3.0`)**: Installed on host and detected via CMake `PkgConfig`. Ubuntu's `libjemalloc.so.2` exports unprefixed symbols with `initial-exec` TLS, so `dlopen()` fails; benchmark cleanly via `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libjemalloc.so.2 ./build-fast/arenix-bench ...` (see Section 3.G).
- **`mimalloc`**: Auto-detected via CMake `PkgConfig` (`ARENIX_HAS_MIMALLOC`). **Absent** on this host and cleanly skipped (never fabricated).
- **Linux `perf_event_open`**: `PerfCounterGroup` reads real L1d, LLC, and branch misses when permitted (`perf_event_paranoid <= 2` or `CAP_PERFMON`/`CAP_SYS_ADMIN`/root). Now **unlocked** (`perf_event_paranoid=2`, see Section 3.G).

### E. Median `reset()` Latency (`ARENIX_MINIMAL_STATS=ON`)
- Workloads A–E: **`19.1–54.0 ns`** constant-cost reset (retaining backing blocks).
- Workload F (`10` active blocks after `9` geometric growth events): **`47.0 ns`**.
- `peak_bytes` is accurately reported in `stats()`, `checkpoint()`, and `reset()` under both modes (`1.5 MiB` A, `156.2 KiB` B/D, `2.5 MiB` C/F, `390.8 KiB` E).

### F. Phase 1 (P0) Paired Regression Gate (`feat/phase-1-core`, Battery / Low-Clock Session)
Measured back-to-back on the exact same CPU power state immediately before and after implementing P0 (`build_config.hpp`, SBO external buffer constructor, `try_extend()`, `allocate_zeroed()`, `allocate_array<T>()`, `2 MiB`-aligned `mmap` THP + `release_unused_pages()`, `ARENIX_DEBUG_GUARD_PAGES`, `RegionAllocator<T>`, and `ScopedRegion`). Absolute ns/op values are higher than Sections 3.A–3.C strictly because the laptop ran at lower clock frequency during this session; **both Baseline and After ran under the identical clock state** (`50,000` iters, `7` reps, GCC `13.3.0` Release):

| Mode | ID | Base `ARX` | After `ARX` | Base `std::pmr` | After `std::pmr` | Base `malloc` | After `malloc` | Ratio vs `pmr` (Base → After) |
| :--- | :- | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| Default | A | `5.77` | **`3.66`** | `11.60` | `11.80` | `86.28` | `55.04` | `2.01x → 3.22x` |
| Default | B | `5.53` | **`3.92`** | `5.19` | `3.47` | `33.61` | `24.49` | `0.94x → 0.89x` |
| Default | C | `7.43` | **`4.51`** | `26.25` | `19.00` | `102.62` | `58.59` | `3.53x → 4.21x` |
| Default | D | `5.03` | **`3.31`** | `4.90` | `3.12` | `33.23` | `21.79` | `0.97x → 0.94x` |
| Default | E | `10.85` | **`6.79`** | `7.43` | `5.15` | `26.91` | `16.63` | `0.68x → 0.76x` |
| Default | F | `7.28` | **`5.03`** | `24.74` | `18.03` | `93.13` | `66.05` | `3.40x → 3.58x` |
| `MINIMAL_STATS` | A | `3.35` | **`3.01`** | `13.12` | `10.97` | `93.78` | `80.90` | `3.92x → 3.64x` |
| `MINIMAL_STATS` | B | `2.15` | **`1.75`** | `8.03` | `4.55` | `54.93` | `31.20` | `3.73x → 2.60x` |
| `MINIMAL_STATS` | C | `5.99` | **`4.41`** | `30.92` | `30.72` | `113.68` | `86.16` | `5.16x → 6.97x` |
| `MINIMAL_STATS` | D | `2.88` | **`1.52`** | `6.31` | `4.00` | `46.04` | `27.51` | `2.19x → 2.63x` |
| `MINIMAL_STATS` | E | `6.68` | **`5.47`** | `9.13` | `7.65` | `34.09` | `23.66` | `1.37x → 1.40x` |
| `MINIMAL_STATS` | F | `7.76` | **`4.85`** | `36.66` | `31.29` | `168.24` | `85.09` | `4.72x → 6.45x` |

- **Workload G (`ARENIX_MINIMAL_STATS=ON`, Base → After):** `1T: 279.4 → 332.6 M/s`, `2T: 320.1 → 653.0 M/s`, `4T: 758.6 → 1,037.3 M/s`, `8T: 758.5 → 1,213.5 M/s` (all 4 faster; `21.3x–30.0x` vs `malloc`).
- **Verdict:** **PASS (Keep Phase 1)** — zero hot-path regression (`Region::allocate()` unchanged; `inline_head_` sits at the cold end of `Region`), all `12/12` raw A–F latencies improved in the paired run, and `ARENIX_MINIMAL_STATS=ON` retains its **6/6** sweep against `std::pmr`.

### G. Phase 2 (P1) — Real `jemalloc 5.3.0`, Live `perf` Counters & Rollback Fast-Path Fix (`feat/phase-2-scalability`)
Includes intrusive `Block` headers (trailing-page header for `2 MiB`-aligned THP slabs), segregated `oversized_head_`/`oversized_free_` lists, movable `Region` via `uint64_t region_id_`, cross-thread `RegionPool`, expanded C11 ABI (`ARENIX_API`, `create_ex`, `alloc_zeroed`, `try_extend`, `snapshot_blocks`/`events`), and dynamic `telemetry.cpp` snapshots.

- **Regression caught & fixed during Phase 2 gate:** Initial Phase 2 runs showed a Workload E (`Checkpoint & Rollback`) regression (`MinimalStats` glibc `3.99 → 4.88 ns`, `0.8x` vs `std::pmr`) caused by `region_id_` landing on cache line 1 (`+0x40`) plus 3 out-of-line calls (`sync_current()` ×2, `set_current()` ×1). Inlining `sync_current()`/`set_current()`, packing `region_id_` + `oversized_head_` into cache-line 0, and bypassing redundant `sync_current()` on the same-block `rollback()` fast path restored and surpassed baseline (`7.2x` vs `malloc`, `1.9x` vs `std::pmr`, `5.2x` vs `jemalloc`).

Measured after the fix (`50,000` iters, `11` reps, GCC `13.3.0` Release, `perf_event_paranoid=2`, lower-clock session — compare ratios directly):

| Config | ID | `ARX` (ns) | Baseline Alloc (ns) | `std::pmr` (ns) | vs Base | vs `pmr` | `p95` (ns) | `L1d`/`LLC`/`br` misses |
| :--- | :- | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| Default (glibc) | A | `7.06` | `98.04` | `13.94` | `13.9x` | `2.0x` | `7.64` | `9 / 1 / 9` |
| Default (glibc) | B | `6.30` | `37.81` | `6.23` | `6.0x` | `1.0x` | `6.46` | `0 / 0 / 0` |
| Default (glibc) | C | `8.59` | `116.24` | `30.91` | `13.5x` | `3.6x` | `9.07` | `9 / 1 / 16` |
| Default (glibc) | D | `5.21` | `31.69` | `5.22` | `6.1x` | `1.0x` | `5.93` | `0 / 0 / 0` |
| Default (glibc) | E | `11.41` | `31.12` | `8.44` | `2.7x` | `0.7x` | `12.65` | `0 / 0 / 0` |
| Default (glibc) | F | `8.72` | `107.29` | `31.16` | `12.3x` | `3.6x` | `9.68` | `39 / 3 / 82` |
| `MINIMAL_STATS` (glibc) | A | `3.68` | `99.45` | `13.92` | `27.0x` | `3.8x` | `4.02` | `7 / 0 / 14` |
| `MINIMAL_STATS` (glibc) | B | `2.03` | `38.19` | `5.78` | `18.8x` | `2.8x` | `3.40` | `0 / 0 / 0` |
| `MINIMAL_STATS` (glibc) | C | `6.15` | `103.00` | `29.87` | `16.7x` | `4.9x` | `6.57` | `9 / 0 / 4` |
| `MINIMAL_STATS` (glibc) | D | `1.68` | `26.85` | `4.84` | `16.0x` | `2.9x` | `1.88` | `0 / 0 / 0` |
| `MINIMAL_STATS` (glibc) | E | `3.86` | `27.76` | `7.38` | `7.2x` | `1.9x` | `4.52` | `0 / 0 / 0` |
| `MINIMAL_STATS` (glibc) | F | `5.15` | `94.30` | `26.02` | `18.3x` | `5.1x` | `6.26` | `40 / 1 / 78` |
| `MINIMAL_STATS` (`jemalloc 5.3.0`) | A | `3.07` | `37.11` | `5.07` | **`12.1x`** | **`1.7x`** | `4.27` | `0 / 0 / 4` |
| `MINIMAL_STATS` (`jemalloc 5.3.0`) | B | `1.86` | `33.08` | `3.27` | **`17.8x`** | **`1.8x`** | `2.13` | `0 / 0 / 0` |
| `MINIMAL_STATS` (`jemalloc 5.3.0`) | C | `5.12` | `41.35` | `6.20` | **`8.1x`** | **`1.2x`** | `6.60` | `2 / 0 / 4` |
| `MINIMAL_STATS` (`jemalloc 5.3.0`) | D | `1.74` | `32.14` | `3.10` | **`18.5x`** | **`1.8x`** | `1.95` | `0 / 0 / 0` |
| `MINIMAL_STATS` (`jemalloc 5.3.0`) | E | `3.58` | `18.79` | `5.39` | **`5.2x`** | **`1.5x`** | `4.13` | `0 / 0 / 0` |
| `MINIMAL_STATS` (`jemalloc 5.3.0`) | F | `4.78` | `40.10` | `6.01` | **`8.4x`** | **`1.3x`** | `5.39` | `46 / 4 / 49` |

- **Workload G (`ARENIX_MINIMAL_STATS=ON`, Phase 2 post-fix):**
  - vs `glibc malloc`: `1T: 291.5/12.8 (22.8x)`, `2T: 588.1/21.4 (100.9%, 27.4x)`, `4T: 1,070.0/38.8 (91.8%, 27.6x)`, `8T: 1,349.1/63.1 (57.9%, 21.4x)`.
  - vs `jemalloc 5.3.0`: `1T: 321.6/18.1 (17.8x)`, `2T: 797.5/29.1 (124.0%, 27.4x)`, `4T: 916.8/71.3 (71.3%, 12.9x)`, `8T: 1,029.6/103.8 (40.0%, 9.9x)`.
- **Note on `std::pmr` under `LD_PRELOAD=libjemalloc.so.2`:** `std::pmr::monotonic_buffer_resource` improves sharply (`13.92 → 5.07 ns` on A) because its upstream `new`/`delete` now hits `jemalloc`, yet Arenix `ARENIX_MINIMAL_STATS=ON` still achieves a **6/6 sweep** against both `jemalloc 5.3.0` and `jemalloc`-backed `std::pmr`.
- **Verdict:** **PASS (Keep Phase 2)** — zero regression on A–G, Workload E dramatically improved (`5.0x → 7.2x` vs `malloc`, `1.3x → 1.9x` vs `std::pmr` under `MinimalStats`), `8/8` CMake build modes pass `11/11` CTest (`19` test groups).

### H. Phase 3 (P2) — Grouped `perf_event_open` & Studio Hardening Check (`feat/phase-3-observability`)
Added `PERF_FORMAT_GROUP | PERF_FORMAT_ID` (`cycles`, `instructions`, `ipc()`, `L1d`, `LLC`, `branch`, `dTLB` with hybrid PMU fallback) and hardened `arenix-studio` (`MAX_WORKERS=32`, Keep-Alive, `SIGINT`/`SIGTERM`, `0600` binary-tagged `tmpfs` cache, Workload G LaTeX export, shared SSE `StatusCache`, object-scoped `json.rs`). `Region` hot path untouched; verified zero regression (`50,000` iters, `7` reps, GCC `13.3.0` Release; host reboot reset `perf_event_paranoid=4`, verifying graceful `restricted` fallback):

- **Default (glibc):** A `3.89` (`15.6x/2.1x`), B `3.64` (`6.3x/1.0x`), C `4.75` (`13.6x/3.5x`), D `4.26` (`5.8x/1.0x`), E `6.79` (`3.0x/0.8x`), F `6.04` (`11.6x/3.2x`); G `1T 213.7, 2T 479.7, 4T 757.3, 8T 1,113.1 M/s` (`14.4x–18.2x` vs `malloc`).
- **`ARENIX_MINIMAL_STATS=ON` (glibc, 6/6 sweep):** A `2.30` (`28.6x/3.9x`), B `1.63` (`17.3x/2.6x`), C `3.61` (`18.0x/4.2x`), D `1.06` (`17.2x/2.7x`), E `2.51` (`6.9x/1.9x`), F `3.98` (`16.2x/4.1x`); G `1T 411.4, 2T 817.9, 4T 1,559.1 (33.8x!), 8T 1,718.0 M/s`.
- **`ARENIX_MINIMAL_STATS=ON` (`LD_PRELOAD` `jemalloc 5.3.0`, 6/6 sweep):** A `2.83` (`11.5x/1.6x`), B `1.40` (`18.5x/1.8x`), C `4.12` (`7.7x/1.3x`), D `1.39` (`18.4x/1.9x`), E `3.60` (`5.3x/1.6x`), F `3.99` (`8.4x/1.3x`); G `1T 333.5, 2T 522.8, 4T 1,120.5, 8T 1,395.3 M/s`.

## 4. Honest Caveats for Paper Reporting
- Hardware CPU cache-miss counters (`perf_event_open`) are **unlocked** (`perf_event_paranoid=2`) in Section 3.G (`0` L1d/LLC/branch misses on steady-state B/D/E; `39–46` L1d misses on growing WL-F); earlier Sections 3.A–3.F ran when `perf_event_paranoid` was `4`.
- `mimalloc` remains absent on the test host and is honestly skipped (never fabricated). `jemalloc 5.3.0` is measured via `LD_PRELOAD`.
- In `ARENIX_MINIMAL_STATS=ON`, `alignment_padding`, `allocation_requests`, `successful_allocations`, and fast-path `Checkpoint`/`Rollback` ring-buffer events are omitted; `used_bytes`, `remaining_bytes`, and `peak_bytes` remain exact when queried.
- Results are hardware-, compiler-, and workload-dependent; Arenix is designed for grouped-lifetime workloads and does not replace general-purpose allocators when arbitrary individual `free()` is required.
- Note that Workload E compares heap-backed `arenix::Region::checkpoint()`/`rollback()` against a **stack-backed** `std::pmr::monotonic_buffer_resource` scratch buffer (`512 B`), which is conservative against Arenix — yet Arenix still beats it by `1.75x` (`1.39 ns` vs `2.43 ns`) in `ARENIX_MINIMAL_STATS=ON`.

## 5. Reproduce
```bash
# Default stats
./build/arenix-bench --workload all --iters 50000 --reps 7 --table --explain

# Optional zero-overhead fast path
cmake -S . -B build-fast -DCMAKE_BUILD_TYPE=Release -DARENIX_MINIMAL_STATS=ON
cmake --build build-fast -j"$(nproc)"
./build-fast/arenix-bench --workload all --iters 50000 --reps 7 --table --explain
```
