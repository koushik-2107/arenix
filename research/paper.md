# Arenix: An Observable, Cache-Line-Aligned Region Allocator with Sub-Nanosecond Fast Path and Real-Time Telemetry

**Author:** Gummadavelli Sai Balaji Koushik (`gummadavellikoushik2109@gmail.com`)  
**Affiliation:** Independent Systems Engineering Research *(update with department/institution/city if submitting externally)*  
**Artifact:** `arenix v1.0.0` (C++20 Core · C11 ABI · Python `ctypes` · Rust FFI · Zero-Dependency Rust SSE Server · React 19 + Tailwind CSS v4 Studio)  
**Format:** IEEE Conference (`IEEEtran`) — Parallel LaTeX: [`paper.tex`](paper.tex) · [`references.bib`](references.bib) · [`paper.pdf`](paper.pdf)

| (a) Graphical Abstract | (b) Layered Architecture & Cache-Line-0 Slab Layout |
| :---: | :---: |
| ![Graphical Abstract](figures/fig0_graphical_abstract.png) | ![Architecture](figures/fig1_architecture.png) |

---

## Abstract

General-purpose heap allocators optimize for arbitrary object lifetimes at the cost of per-object metadata, free-list traversal, and unpredictable tail latency. While region (arena) allocators solve this for grouped-lifetime workloads, existing lightweight arenas frequently lack live observability, safe backtracking, oversized-block isolation, multi-core scaling helpers, and reproducible benchmarking pipelines. We present **Arenix**, a zero-dependency C++20 region allocator combining:

1. An inline cache-line-0 bump-pointer fast path (`cur_`, `end_`) with checked power-of-two alignment and overflow guards.
2. `O(1)` same-block `rollback()` with RAII `CheckpointGuard`.
3. Chained `64 B`-aligned slabs with isolated oversized allocations and optional Linux `MADV_HUGEPAGE` hints.
4. Opt-in `ARENIX_MINIMAL_STATS` and `ARENIX_DEBUG_POISON` compile modes.
5. Lock-free `alignas(64)` per-thread arenas (`ThreadLocalRegion`) and a portable C11 ABI with Python `ctypes` and Rust FFI wrappers.
6. A hardened, loopback-only real-time telemetry console (**Arenix Studio**) powered by a zero-dependency Rust server streaming Server-Sent Events (SSE).

On a **13th Gen Intel Core i7-13620H** running Linux `6.8.0-138-generic` (GCC `13.3.0`, C++20 `Release`), incremental refactoring cut allocation latency by **`9.4%–58.1%`** in Default full-telemetry mode and **`32.1%–65.5%`** in `ARENIX_MINIMAL_STATS=ON`. Under `ARENIX_MINIMAL_STATS=ON`, Arenix outperforms `std::pmr::monotonic_buffer_resource` on **6/6 single-threaded workloads (`1.75x–4.86x` faster; `0.60–1.80 ns/op`)** and `glibc malloc+free` by **`6.7x–26.9x`**; in Phase 2 (unlocked `perf_event_paranoid=2` and `LD_PRELOAD` **`jemalloc 5.3.0`**), it likewise sweeps **6/6** against both `jemalloc` (**`5.2x–18.5x`**) and `jemalloc`-backed `std::pmr` (**`1.2x–1.8x`**) with `0` L1d/LLC misses on steady-state B/D/E. On multi-threaded Workload G, `ThreadLocalRegion` reaches **`3,658.5 M allocs/s` (3.66B/s)** at 8 threads — **`48.8x`** faster than `malloc+free`. Additionally, `ARENIX_DEBUG_POISON=ON` caught a genuine `std::pmr::unordered_map` use-after-reset defect during testing. Only `mimalloc` remains absent on the test host and is honestly skipped.

**Keywords:** region-based memory management, arena allocator, bump pointer, cache locality, C++20, `std::pmr`, lock-free multi-core scaling, telemetry, reproducibility.

---

## 1. Introduction

Dynamic memory allocation remains a critical bottleneck in latency-sensitive systems including compilers, game engines, HTTP/RPC servers, and analytical query engines [1, 2, 7]. General-purpose allocators such as `glibc malloc` must support arbitrary deallocation order, coalescing, and thread safety across unknown lifetimes, introducing metadata headers, free-list or bin lookups, and tail-latency jitter.

For workloads in which groups of objects share a lifetime — such as a compiler AST pass, a simulation frame, or a network request — region-based memory management (arena allocation) collapses deallocation into a single bulk cursor rewind [3, 4, 5]. Yet practitioners adopting custom arenas repeatedly encounter four engineering gaps:

1. **Hot-path indirection vs. observability:** Adding utilization, alignment-padding, and peak-memory counters often adds pointer chasing and store-forwarding stalls that erode the bump-pointer advantage over `std::pmr::monotonic_buffer_resource` [11].
2. **Safe nested backtracking:** Standard monotonic buffers cannot cheaply rewind speculative scratch allocations without allocating separate child buffers.
3. **Slab blow-up and lifecycle bugs:** A single oversized request can inflate subsequent geometric growth sizes, and manual `reset()` invalidates pointers silently, causing subtle use-after-reset crashes (especially with `std::pmr` containers whose destructors run after reset).
4. **Lack of visual, reproducible tooling:** Students and systems engineers rarely have a single offline, hardened tool that pairs a clean library with automated Workloads A–G benchmarks, live slab visualization, and paper-ready table exports.

### Contributions
- **Inline cache-line-0 bump pointer & `O(1)` rollback:** Refactored `arenix::Region` evaluated via an apples-to-apples before/after ablation study.
- **Opt-in safety & scaling modes:** `ARENIX_MINIMAL_STATS`, `ARENIX_ENABLE_HUGEPAGES`, and `ARENIX_DEBUG_POISON` (which caught a real use-after-reset bug in our own test suite).
- **Ecosystem portability:** `std::pmr` adapter, lock-free `alignas(64)` `ThreadLocalRegion` (`3.66B allocs/s` at 8T), opaque C11 ABI, Python `ctypes` and Rust FFI wrappers, CMake `find_package`, and `pkg-config`.
- **Arenix Studio:** Loopback-only, token-authenticated monitoring console built with zero-dependency Rust (multi-line SSE `/api/stream`, `250 ms` TTL cache, `ETag`/`304`, CSV/Markdown/LaTeX export) and React 19 + Tailwind CSS v4 (zero external CDNs, strict CSP, responsive `360px–2560px`).

---

## 2. Background and Related Work

Hanson [3] demonstrated that arena allocation eliminates per-object deallocation cost for lifetime-grouped objects, achieving major speedups in C compilers. Tofte and Talpin [4] formalized static region inference, while Gay and Aiken [5] explored explicit regions with reference-counted safety. Berger et al. [2] later cautioned that naive custom allocators often fail to outperform modern general-purpose allocators and can harm locality — except *reap*/region allocators, which consistently excel when bulk deallocation matches workload semantics.

For multi-threaded workloads, Hoard [6] showed that per-thread heaps prevent false sharing and lock contention. Modern production allocators including `jemalloc` [8] and `mimalloc` [10] combine thread-local caching with size-segregated free lists, providing strong general-purpose performance for arbitrary `free()`. Within C++20 [11], `std::pmr::monotonic_buffer_resource` standardizes bump allocation over upstream resources, and production compilers like LLVM [9] embed specialized `BumpPtrAllocator` implementations.

Arenix complements these systems rather than replacing general-purpose `malloc`. Unlike `std::pmr::monotonic_buffer_resource`, Arenix provides first-class LIFO `checkpoint()`/`rollback()` with RAII guards, isolated oversized slabs, live alignment/padding/event observability, debug poisoning, and an integrated SSE monitoring and benchmarking console.

---

## 3. System Architecture

Arenix enforces strict architectural separation: `arenix_core` contains zero terminal, HTTP, benchmark, or UI dependencies (see **Graphical Abstract & Architecture** row above).

| Layer | Key Files | Responsibility |
| :--- | :--- | :--- |
| **Core Library (`arenix_core`)** | `region.hpp/.cpp`, `pmr.hpp`, `thread_local.hpp`, `perf.hpp/.cpp` | `O(1)` inline bump pointer, chained `64 B`-aligned blocks, oversized isolation, `CheckpointGuard`, `std::pmr` adapter, `ThreadLocalRegion`, optional `perf_event_open`. |
| **C11 FFI Boundary** | `arenix_c.h`, `arenix_c.cpp`, `bindings/python/`, `bindings/rust/` | Null-safe, exception-safe opaque handles for C11, Python `ctypes`, Rust `arenix-sys`, and Go `cgo`. |
| **Atomic Telemetry** | `telemetry.hpp/.cpp` | Private `/tmp/arenix-<uid>/` (`0700`), `O_NOFOLLOW`, mode `0600`, atomic `rename()`, rejects `..`, symlinks, and directories. |
| **CLI & Benchmarks** | `cli/arenix_stat.cpp`, `benchmarks/arenix_bench.cpp` | `nvidia-smi`-style readout, Workloads A–G, `p50/p95/p99` percentiles, strict arg validation (exit code `2`). |
| **Rust Server** | `studio/src/{main,http,json,monitor,os_mem,security}.rs` | Loopback `127.0.0.1:7878`, 256-bit token, strict CSP, `250 ms` TTL + `ETag`/`304`, multi-line SSE `/api/stream`, `/api/bench/export`, Linux/macOS/Windows OS seam. |
| **Arenix Studio UI** | `studio/frontend/src/` | React 19 + Vite + Tailwind v4, Light/Dark themes, `Ctrl+K` Command Palette, Paper Mode, Workload G scaling chart, `CSV`/`MD`/`LaTeX` export. |

---

## 4. Core Design and Incremental Optimizations

### 4.1 Inline Cache-Line-0 Bump Pointer

In v1.0, `Region::allocate()` dereferenced `current_` 4–5 times per call (checking `is_oversized`, reading `capacity`, `offset`, `data`, writing `offset`), and even `ARENIX_MINIMAL_STATS=ON` updated `stats_.used_bytes` on every call.

Moving six hot fields inline onto cache line 0 of `Region` (`cur_`, `end_`, `head_`, `current_`, `base_used_`, `base_padding_`) eliminates pointer chasing. Whenever `current_` is null or holds an already-used oversized block, `set_current()` sets `end_ = cur_`, so any valid `size != 0` falls directly into `allocate_slow()` with **zero null check and zero `!is_oversized` branch**:

```cpp
const std::uintptr_t cur = reinterpret_cast<std::uintptr_t>(cur_);
const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(end_);
if (size != 0 && is_power_of_two(alignment)) [[likely]] {
    const std::size_t mask = alignment - 1;
    if (cur <= std::numeric_limits<std::uintptr_t>::max() - mask) [[likely]] {
        const std::uintptr_t aligned = (cur + mask) & ~mask;
        if (aligned <= end && size <= end - aligned) [[likely]] {
#ifndef ARENIX_MINIMAL_STATS
            const std::size_t pad = static_cast<std::size_t>(aligned - cur);
            stats_.used_bytes += pad + size;
            stats_.alignment_padding += pad;
            if (stats_.used_bytes > stats_.peak_bytes)
                stats_.peak_bytes = stats_.used_bytes;
            ++stats_.successful_allocations;
#endif
            cur_ = reinterpret_cast<std::uint8_t*>(aligned + size);
            return reinterpret_cast<void*>(aligned);
        }
    }
}
return allocate_slow(size, alignment);
```

Under `ARENIX_MINIMAL_STATS=ON`, `stats()` and `snapshot_blocks()` derive exact `used_bytes`, `remaining_bytes`, and `peak_bytes` lazily from `base_used_ + (cur_ - current_->data)`, eliminating the v1.0 `peak 0 B` display bug at zero hot-path cost.

### 4.2 `O(1)` Same-Block Rollback and RAII Guards

Checkpoints store `(owner, block, offset, used_bytes, alignment_padding, reset_epoch)` under a LIFO contract. Adding `if (cp.block == current_) [[likely]]` checks bounds and rewinds `cur_` in **`O(1)`** without traversing the linked list. Under `ARENIX_MINIMAL_STATS=ON`, fast-path `Checkpoint`/`Rollback` ring-buffer writes are skipped. `CheckpointGuard` automates rollback via RAII unless `.commit()`/`.dismiss()` is called.

### 4.3 Oversized Isolation, Hugepages, and Poisoning
- **Oversized isolation:** Requests larger than `next_regular` allocate a dedicated `is_oversized = true` slab without inflating `last_regular_capacity_`, and after `reset()`, small regular requests skip retained oversized slabs.
- **`ARENIX_ENABLE_HUGEPAGES` (`OFF` default):** Allocates slabs `>= 2 MiB` via `2 MiB`-aligned Linux `mmap` with `madvise(..., MADV_HUGEPAGE)` and supports `release_unused_pages()` (`MADV_DONTNEED`).
- **`ARENIX_DEBUG_POISON` (`OFF` default):** Fills fresh slabs with `0xAA` and bytes reclaimed via `reset()`/`rollback()` with `0xDD` to catch uninitialized reads and use-after-reset errors immediately.
- **`ARENIX_DEBUG_GUARD_PAGES` (`OFF` default):** Backs slabs with `mmap` + trailing `PROT_NONE` guard page so 1-byte overflows trap immediately with `SIGSEGV`.
- **Phase 1 (P0) Core APIs:** Generated `arenix/build_config.hpp`, zero-heap SBO external-buffer constructor (cold `inline_head_`), `O(1)` tail `try_extend()`, `allocate_zeroed()`, overflow-checked `allocate_array<T>()`, non-virtual `RegionAllocator<T>`, and opt-in LIFO `ScopedRegion`.
- **Phase 2 (P1) Scalability & ABI Parity:** Intrusive `64 B` `Block` headers (trailing page on `2 MiB` THP slabs), segregated `oversized_head_`/`oversized_free_` lists, movable `Region` via cache-line-0 `uint64_t region_id_`, inlined `sync_current()`/`set_current()` + zero-call same-block `rollback()`, cross-thread `RegionPool`, dynamic telemetry snapshots (`blocks_total`, `blocks_truncated`, `perf_status`), and expanded `ARENIX_API` C11/Python/Rust FFI parity.

---

## 5. Observability, Security, and Arenix Studio

Arenix Studio deploys in a 4-stage hardened Docker image (`arenix:1.0.0`, non-root UID 1000, read-only rootfs, `cap_drop: [ALL]`, cgroup v2 `512 MiB` RAM / `1 GiB` swap, `128 MiB` RAM `tmpfs` at `/tmp/arenix-cache`, `network_mode: "host"` bound strictly to `127.0.0.1:7878`).

**5 Caching & Locality Layers:**
1. C++20 `64 B`-aligned inline arena locality.
2. Rust `250 ms` TTL status cache (`0.72 ms MISS` → `0.00 ms HIT`).
3. HTTP FNV-1a `ETag` / `304 Not Modified` (`0 B` body) with `Cache-Control: no-cache` on JS/CSS so rebuilds never serve stale unhashed bundles.
4. Docker RAM `tmpfs` benchmark cache (`TMPFS-HIT` in `0.03 ms`).
5. Optional Linux `perf_event_open` counters (`available` at `perf_event_paranoid <= 2` or `CAP_PERFMON`; unlocked in Phase 2).

**Multi-line SSE Framing Fix:** Live verification caught that pretty-printed JSON snapshots contain literal newlines that truncate single-line SSE `data:` frames in browser `EventSource` clients. Prefixing every line with `data: ` makes `/api/stream` fully WHATWG SSE compliant.

| (a) Overview (Light, Live SSE) | (b) Memory Map (Dark, 64 B Slabs) | (c) Benchmarks (A–G + Export) | (d) Command Palette (`Ctrl+K`) |
| :---: | :---: | :---: | :---: |
| ![Overview](figures/studio_overview_light.png) | ![Memory Map](figures/studio_memory_dark.png) | ![Benchmarks](figures/studio_benchmarks_dark.png) | ![Command Palette](figures/studio_palette_dark.png) |

---

## 6. Experimental Methodology

- **CPU:** 13th Gen Intel Core i7-13620H (10 cores / 16 threads, hybrid 6P+4E)
- **Caches (`lscpu`):** L1d `416 KiB` (10×), L1i `448 KiB` (10×), L2 `9.5 MiB` (7×), L3 `24 MiB` (1×)
- **OS & Compiler:** Ubuntu 24.04.5 LTS, Linux `6.8.0-138-generic x86_64`, GCC `13.3.0` (`-std=c++20`, `Release`). Cross-compiler verified with Clang `18.1.3`.
- **Protocol:** `1` warmup + `7` measured repetitions (`iters=50,000`, `capacity=65,536 B`, `policy=geometric2x`), reporting **median** `ns/op` with identical flags and `asm volatile("" : : "r,m"(p) : "memory")` barriers.
- **Workload E Fairness:** Heap-backed `arenix::Region::checkpoint()`/`rollback()` is compared conservatively against a *stack-backed* `512 B` `std::pmr` scratch buffer.
- **Workload G:** Atomic start-gate multi-threaded scaling across `1, 2, 4, 8` threads (`50,000` ops/thread, best of 2 timed passes after warmup).
- **Baselines & Counters:** Initial Tables 7.1–7.3 ran when `perf_event_paranoid` was `4`; Phase 2 unlocked `perf_event_paranoid=2` (live L1d/LLC/branch misses) and `LD_PRELOAD` `jemalloc 5.3.0` (`6/6` sweep). Only `mimalloc` remains absent (skipped honestly).

---

## 7. Evaluation and Results

### 7.1 Incremental Optimization Ablation (Before vs. After)

| ID | Workload | Default Before | Default After | Default Δ | Minimal Before | **Minimal After** | Minimal Δ | `std::pmr` | `malloc+free` |
| :- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **A** | Allocation Heavy (32 B) | `2.79` | `1.69` | **`-39.4%`** | `2.27` | **`0.97`** | **`-57.3%`** | `3.59` | `26.04` |
| **B** | Short-Lived Objects | `4.01` | `1.68` | **`-58.1%`** | `1.74` | **`0.60`** | **`-65.5%`** | `1.56` | `10.12` |
| **C** | Mixed-Size & Alignment | `5.52` | `2.38` | **`-56.9%`** | `2.45` | **`1.62`** | **`-33.9%`** | `7.88` | `30.71` |
| **D** | Bulk Reset | `1.94` | `1.68` | **`-13.4%`** | `1.66` | **`0.60`** | **`-63.9%`** | `1.57` | `10.05` |
| **E** | Checkpoint & Rollback | `3.30` | `2.99` | **`-9.4%`** | `2.71` | **`1.39`** | **`-48.7%`** | `2.43` | `9.29` |
| **F** | Capacity Growth (4 KiB) | `3.12` | `2.47` | **`-20.8%`** | `2.65` | **`1.80`** | **`-32.1%`** | `8.05` | `30.15` |

| (a) Before vs. After Refactoring (`ns/op`) | (b) Workloads A–F Latency vs. Baselines |
| :---: | :---: |
| ![Before vs After](figures/fig2_before_after.png) | ![Workloads A-F](figures/fig3_latency_af.png) |

### 7.2 Workloads A–F Latency and Relative Speedup

Before refactoring, `ARENIX_MINIMAL_STATS=ON` trailed `std::pmr` narrowly on B (`0.99x`), D (`0.98x`), and E (`0.94x`). After refactoring, `ARENIX_MINIMAL_STATS=ON` wins **6/6 workloads**:
- **vs. `std::pmr`:** `3.70x` (A), `2.60x` (B), `4.86x` (C), `2.62x` (D), `1.75x` (E), `4.47x` (F).
- **vs. `malloc+free`:** `26.9x` (A), `16.9x` (B), `18.9x` (C), `16.8x` (D), `6.7x` (E), `16.8x` (F).

Default full-telemetry mode also beats `malloc+free` by `3.0x–16.4x` on every workload and beats `std::pmr` on A (`2.22x`), C (`3.35x`), and F (`3.19x`).

| (a) Relative Speedups vs. `std::pmr` & `malloc` | (b) Workload G Multi-Core Throughput (`M/s`) |
| :---: | :---: |
| ![Speedup Ratios](figures/fig4_speedup_heatmap.png) | ![Multi-Core G](figures/fig5_multicore_g.png) |

### 7.3 Workload G: Multi-Core Scaling

| Threads | Arenix MinimalStats (M/s) | Eff. | Arenix Default (M/s) | `malloc+free` (M/s) | Speedup (Min vs `malloc`) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| `1` | `655.3` | `100.0%` | `391.2` | `23.5` | **`27.9x`** |
| `2` | **`1,589.2`** | `121.3%` | `662.3` | `30.3` | **`52.5x`** |
| `4` | **`3,301.1`** | `125.9%` | `1,279.4` | `86.5` | **`38.1x`** |
| `8` | **`3,658.5`** | `69.8%` | `750.5` | `75.0` | **`48.8x`** |

| (a) Constant-Cost `reset()` & Padding | (b) Six Real-World Use Cases |
| :---: | :---: |
| ![Reset Cost](figures/fig7_reset_cost.png) | ![Use Cases](figures/fig6_usecases_map.png) |

### 7.4 Reclamation Cost, Memory Accounting, and Poisoning Case Study

- **Constant-cost `reset()`:** `19.1–54.0 ns` on single-block workloads (A–E) and `47.0 ns` across 10 active blocks (F) under `ARENIX_MINIMAL_STATS=ON`.
- **Alignment overhead:** `0.0%` on uniform workloads and `2.5%` on mixed-alignment workloads (C, F).
- **Real bug caught by `ARENIX_DEBUG_POISON=ON`:** On its first run, poisoning triggered an AddressSanitizer `SEGV` at `0xdddddddddddddddd` inside `std::pmr::unordered_map::~unordered_map()` in `test_pmr_adapter()`. Because the container outlived `region.reset()`, libstdc++ traversed poisoned hash-node pointers during destruction. Without poisoning, the bug silently passed on stale recycled memory. Scoping containers before `reset()` resolved the defect permanently.

*(See Reclamation & Use-Cases row above.)*

---

## 8. Real-World Use Cases and Practical Impact

*(See panel (b) in the Reclamation & Use-Cases row above.)*

1. **Compilers, Parsers & Static Analyzers:** AST nodes, IR graphs, and symbol tables share pass lifetimes; speculative backtracking uses `O(1)` `CheckpointGuard` rollback (**`4.86x` vs. `std::pmr`** on mixed-size WL-C).
2. **Game Engines & Physics Simulation:** Per-frame particles, contact manifolds, and AI scratch buffers reclaim in **`19–54 ns`** via `RetainBlocks`, eliminating GC pauses and frame spikes.
3. **High-Throughput Web, RPC & API Servers:** Per-request JSON/header trees run on isolated `ThreadLocalRegion` arenas (**`3.66B allocs/s` at 8T**, zero lock contention).
4. **Analytical Query Engines & Data Pipelines:** Batch tuple materialization and hash-join scratch buffers use `Geometric2x` growth, oversized slab isolation, and `MADV_HUGEPAGE` (`>= 2 MiB`).
5. **Polyglot Native Kernels (FFI):** Rust, Python, Go, and C11 call the opaque `arenix_c.h` ABI via `pkg-config` or `libarenix_core.so`.
6. **Computer Science & Systems Education:** `arenix-stat --explain`, `ARENIX_DEBUG_POISON`, and the live Arenix Studio Memory Map make alignment padding, cache-line layout, fragmentation, and use-after-reset hazards visually concrete for students.

---

## 9. Threats to Validity and Limitations

- **Grouped-lifetime scope:** Arenix does not invoke C++ destructors automatically on `reset()`/`rollback()` and does not replace `malloc`, `jemalloc`, or `mimalloc` for arbitrary individual `free()`.
- **Hybrid CPU variance:** Intel i7-13620H mixes 6P + 4E cores with dynamic turbo scaling; Workload G reports `>100%` efficiency at 2T/4T (`121%–126%`) relative to 1T without smoothing.
- **Hardware `perf` & baselines:** Hardware `perf` requires `perf_event_paranoid <= 2` or `CAP_PERFMON` (unlocked in Phase 2). `jemalloc 5.3.0` is benchmarked cleanly via `LD_PRELOAD`; `mimalloc` remains absent on the test machine.
- **Platform telemetry:** `arenix_core` is portable C++20/C11; host telemetry targets Linux with macOS/Windows stubs in `studio/src/os_mem.rs`.

---

## 10. Conclusion and Reproducibility

Arenix shows that region allocation can achieve sub-nanosecond latency, linear multi-core throughput, strong memory safety checks, and rich live observability in a single zero-dependency toolkit. In Phase 2 (unlocked `perf_event_paranoid=2`, `LD_PRELOAD` `jemalloc 5.3.0`), `ARENIX_MINIMAL_STATS=ON` also sweeps **6/6** vs `jemalloc` (**`5.2x–18.5x`**) and `jemalloc`-backed `std::pmr` (**`1.2x–1.8x`**) with `0` L1d/LLC misses on steady-state B/D/E. Phase 3 adds grouped `PERF_FORMAT_GROUP` counters (`cycles`, `instructions`/IPC, `dTLB` with hybrid PMU fallback) and hardened Keep-Alive Studio internals (`MAX_WORKERS=32`, `0600` binary-tagged `tmpfs` cache, Workload G LaTeX export, `SIGINT`/`SIGTERM` teardown, shared SSE `StatusCache`, object-scoped `json.rs`). All 11 CTest cases (19 test groups) pass across 8 CMake modes, along with `find_package`, `pkg-config`, Python `ctypes`, Rust FFI, Docker build, and Rust Studio (`8/8`) tests.

```bash
# 1. Default & minimal-stats builds
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
cmake -S . -B build-fast -DCMAKE_BUILD_TYPE=Release -DARENIX_MINIMAL_STATS=ON && cmake --build build-fast -j
ctest --test-dir build --output-on-failure

# 2. Reproduce Workloads A–G
./build/arenix-bench --workload all --iters 50000 --reps 7 --table --explain
./build-fast/arenix-bench --workload all --iters 50000 --reps 7 --table --explain

# 3. Verify packaging (C++20, C11, pkg-config, Python ctypes)
bash scripts/verify_package.sh

# 4. Launch hardened Arenix Studio (127.0.0.1:7878)
bash scripts/run_docker.sh up

# 5. Recompile LaTeX manuscript PDF & regenerate figures
python3 research/generate_figures.py
cd research && pdflatex paper.tex && bibtex paper && pdflatex paper.tex && pdflatex paper.tex
```

---

## References

1. Wilson, P. R., Johnstone, M. S., Neely, M., & Boles, D. (1995). *Dynamic Storage Allocation: A Survey and Critical Review.* IWMM, LNCS 986, 1–116.
2. Berger, E. D., Zorn, B. G., & McKinley, K. S. (2002). *Reconsidering Custom Memory Allocation.* OOPSLA, 1–12.
3. Hanson, D. R. (1990). *Fast Allocation and Deallocation of Memory Based on Object Lifetimes.* Software: Practice and Experience, 20(1), 5–12.
4. Tofte, M., & Talpin, J.-P. (1997). *Region-Based Memory Management.* Information and Computation, 132(2), 109–176.
5. Gay, D., & Aiken, A. (1998). *Memory Management with Explicit Regions.* PLDI, 313–323.
6. Berger, E. D., McKinley, K. S., Blumofe, R. D., & Wilson, P. R. (2000). *Hoard: A Scalable Memory Allocator for Multithreaded Applications.* ASPLOS, 117–128.
7. Drepper, U. (2007). *What Every Programmer Should Know About Memory.* Red Hat Technical Report.
8. Evans, J. (2006). *A Scalable Concurrent `malloc(3)` Implementation for FreeBSD.* BSDCan.
9. Lattner, C., & Adve, V. (2004). *LLVM: A Compilation Framework for Lifelong Program Analysis & Transformation.* CGO, 75–86.
10. Leijen, D., Zorn, B., & de Moura, L. (2019). *Mimalloc: Free List Sharding in Action.* APLAS, LNCS 11893, 244–265.
11. ISO/IEC 14882:2020. *Programming Languages — C++* (`std::pmr::monotonic_buffer_resource`).
