# Arenix — Cache-Aware Region Allocator & Local Monitoring Studio

**Arenix** is a complete, industry-style systems engineering toolkit built around a **cache-line-aligned C++20 region (arena) memory allocator**, paired with:

- **`arenix_core`** — Zero-dependency static C++20 library with inline `O(1)` bump-pointer allocation, `64 B`-aligned chained blocks, isolated oversized slabs, RAII `CheckpointGuard`, lock-free `ThreadLocalRegion` arenas, `std::pmr::memory_resource` adapter, optional `ARENIX_MINIMAL_STATS` fast path, and a universal **C11 ABI (`arenix_c.h`)**.
- **`arenix-stat`** — `nvidia-smi`-style terminal profiler with ASCII block map, live `--watch`, `--explain` rule-based diagnostics, `--from`, `--publish`, and `--json`.
- **`arenix-bench`** — Reproducible **Workloads A–G** benchmark suite comparing Arenix against `malloc+free`, `std::pmr::monotonic_buffer_resource`, optional `jemalloc`/`mimalloc`, and multi-core `ThreadLocalRegion` scaling.
- **`arenix-studio`** — Strictly local-only (`127.0.0.1`) **React 19 + Tailwind CSS v4** monitoring dashboard (Light & Dark themes, 5 views, live sparklines, latency trends, searchable service checks, slab inspector, infrastructure & security posture) embedded inside a **zero-dependency Rust `std` HTTP server** with `TCP_NODELAY`, `250 ms` TTL caching, `ETag`/`304`, and **256-bit token authentication**.
- **Hardened Multi-Stage Docker Container** — `76 MB` non-root `debian:bookworm-slim` image with `read_only: true`, `cap_drop: [ALL]`, cgroup v2 virtual memory limits (`512 MiB` RAM + `512 MiB` swap), and RAM-backed `tmpfs` cache (`/tmp/arenix-cache`).

---

## Table of Contents

1. [Dashboard Views (Real Screenshots)](#1-dashboard-views-real-screenshots)
2. [Problem Statement & Core Idea](#2-problem-statement--core-idea)
3. [What Was Built — Complete Journey](#3-what-was-built--complete-journey)
4. [Working Procedure (End-to-End Flow)](#4-working-procedure-end-to-end-flow)
5. [Requirements Traceability (`FR-01`–`FR-15` & `NFRs`)](#5-requirements-traceability-fr-01fr-15--nfrs)
6. [Benchmark Results & Backend Latency](#6-benchmark-results--backend-latency)
7. [Quick Start & Command Handbook](#7-quick-start--command-handbook)
8. [Integrating Arenix in C++20, CMake & C11/FFI](#8-integrating-arenix-in-c20-cmake--c11ffi)
9. [Security & Docker Hardening Architecture](#9-security--docker-hardening-architecture)
10. [Project Structure, Bugs Caught & Future Scale Path](#10-project-structure-bugs-caught--future-scale-path)

---

## 1. Dashboard Views (Real Screenshots)

Every screenshot below is captured directly from the live Dockerized application (**zero UML/Mermaid diagrams, zero mock data**).

### Memory Map (Interactive 64 B Block Map, Readout & Ring Buffer)
![Arenix Studio — Memory Map View](docs/images/dashboard-memory-dark.png)

### Cache & Runtime (5 Cache Layers, Host RAM, Docker cgroup v2 & Security Posture)
![Arenix Studio — Cache & Runtime View](docs/images/dashboard-infra-dark.png)

### Terminal Profiler (`arenix-stat --demo --explain`)
![Arenix-Stat CLI Real Terminal Capture](docs/images/arenix-stat-cli.png)

### Real Benchmark Suite Chart (Workloads A–F)
![Arenix Workloads A-F Benchmark Comparison](docs/images/benchmark-comparison.png)

---

## 2. Problem Statement & Core Idea

Dynamic memory allocation (`malloc`/`free`, `new`/`delete`) is flexible, but for workloads that allocate **thousands of short-lived objects sharing one lifetime**, repeated individual allocations and frees create:
- Free-list search and per-object metadata overhead.
- Heap fragmentation and scattered object addresses.
- Painful manual cleanup (easy to leak memory on error paths).
- Poor CPU cache locality when traversing related objects.

### What "Cache-Aware" Actually Means
Arenix does **not** replace physical CPU cache (L1/L2/L3) or act like Redis. Instead, it allocates related objects **contiguously inside `64 B` cache-line-aligned RAM blocks** by bumping a single pointer forward:
- When the CPU loads object #1 into L1 cache, neighboring objects #2, #3, and #4 are already in the same 64-byte cache line.
- When the shared lifetime ends (frame, HTTP request, parser pass, query execution, or backtracking branch), one `reset()` or `rollback()` reclaims **all** allocations at once.

### When to Use vs. When Not to Use Arenix

| Great Fit (Use Arenix) | Poor Fit (Use `malloc` / `std::allocator`) |
| :--- | :--- |
| Compilers, parsers, AST nodes, JSON evaluators | Objects with completely independent, unpredictable lifetimes |
| Game engine per-frame particles, physics, render lists | Workloads needing frequent random-order individual `free()` |
| Web/DB per-request or per-query scratch memory | Long-lived dynamic collections that shrink constantly |
| Backtracking / search / simulation (`checkpoint` + `rollback`) | Calling non-trivial destructors automatically on `reset()` |

---

## 3. What Was Built — Complete Journey

Arenix was built incrementally from specification audit through hardened containerized deployment:

1. **Workspace Engineering Standards**: Configured reusable `.agents/rules/core.md` and unified `.agents/skills/{engineering,git}/SKILL.md`.
2. **Specification Audit**: Reviewed all four specs ([problem_statement.md](problem_statement.md), [requirements.md](requirements.md), [PRD.md](PRD.md), [workflow.md](workflow.md)) to lock scope, single-threaded core boundaries, honest benchmarking, and non-goals.
3. **Core MVP Vertical Slice**: Built `CMakeLists.txt`, `arenix::Region` (chained `64 B`-aligned blocks, bump-pointer `allocate()`, `reset()`, `checkpoint()`, `rollback()`), unit tests, and initial `arenix-stat` CLI.
4. **Core Hardening & Inline Fast Path**:
   - Inlined the common bump-pointer branch in `region.hpp` with out-of-line `allocate_slow()`, cutting mixed-size latency from `4.22 ns` to `2.97–3.12 ns`.
   - Added checked overflow-safe alignment math, isolated oversized blocks (`is_oversized`), `ResetPolicy::{RetainBlocks, ReleaseExtraBlocks}`, `construct<T>()`, 32-entry event ring buffer, and `BlockSnapshot` introspection.
   - Added drop-in `arenix::RegionResource` (`std::pmr::memory_resource`).
5. **Reproducible Benchmark Suite (`arenix-bench`)**: Implemented Workloads **A–G** with warmup + `7` repetitions (median/`p50`/`p95`/`p99`/stddev) against `malloc+free`, `std::pmr::monotonic_buffer_resource`, and optional `jemalloc`/`mimalloc`, plus honest `perf_event_paranoid` detection.
6. **Private Atomic Telemetry**: Built `/tmp/arenix-<uid>/` (`0700` dir, `0600` files, `O_NOFOLLOW`, atomic temp-file + rename) rejecting symlinks and `..` path traversal.
7. **Arenix Studio Backend (Zero-Dep Rust)**: Built pure Rust `std` loopback-only (`127.0.0.1`) server with 256-bit `/dev/urandom` token auth, `HttpOnly; SameSite=Strict` cookie exchange, `Host`/`Origin`/`Sec-Fetch-Site` guards, strict `CSP`, embedded SVG `/favicon.ico`, and allowlisted subprocess execution.
8. **Hardened Dockerization & cgroup v2 Monitoring**: Built multi-stage `Dockerfile` + `docker-compose.yml` enforcing `512 MiB` RAM + `512 MiB` swap cgroup v2 limits, RAM-backed `tmpfs` `/tmp/arenix-cache`, `read_only: true`, `cap_drop: [ALL]`, `no-new-privileges:true`, and `network_mode: "host"` for strict host loopback isolation.
9. **Universal Packaging, Ecosystem & CI**:
   - Added `arenix::arenix_core` alias, `CMakePackageConfigHelpers` (`arenixConfig.cmake` + `arenixConfigVersion.cmake`), `install(EXPORT)`, and `scripts/verify_package.sh` (verifies both C++20 and C11 consumers via `find_package`).
   - Added `CheckpointGuard` (RAII scoped rollback), `ThreadLocalRegion` (`alignas(64)` lock-free per-thread arenas), C11 opaque-handle ABI (`arenix_c.h` / `arenix_c.cpp`), optional `ARENIX_MINIMAL_STATS` build flag, and `.github/workflows/ci.yml`.
10. **Strict CLI Validation & Bug Fixes**: Rejected unknown `--workload`/`--policy` flags with exit code `2`; fixed `/favicon.ico` `404` and 6 real bugs caught during testing (listed in [Section 10](#10-project-structure-bugs-caught--future-scale-path)).
11. **React 19 + Tailwind CSS v4 Monitoring Studio**: Apple HIG-inspired Light/Dark zero-CDN React + Tailwind v4 app embedded straight into the Rust binary with `TCP_NODELAY`, single-write packet coalescing, HTTP/1.1 Keep-Alive, `250 ms` TTL `StatusCache`, SSE (`/api/stream`), `ETag`/`304`, `Server-Timing`, `visibilityState` pause, `Ctrl+K` Command Palette, WCAG 2.2 AA contrast & targets, inline sparklines, dual trend charts, and 5 views (`Overview`, `Memory Map`, `Benchmarks`, `Health Checks`, `Cache & Runtime`).

---

## 4. Working Procedure (End-to-End Flow)

1. **Region Initialization (`Region`)**:
   - Allocates a `64 B`-aligned backing block using `::operator new(cap, std::align_val_t{64}, std::nothrow)`.
   - Initializes cursor (`offset = 0`), growth policy (`None`, `Fixed`, `Geometric2x`), `max_block_size`, and `reset_policy` (`RetainBlocks` or `ReleaseExtraBlocks`).
2. **Fast-Path Bump Allocation (`allocate(size, align)`)**:
   - Inline check verifies active non-oversized block, `size != 0`, power-of-2 alignment, and overflow-safe alignment rounding.
   - Advances `offset` by `padding + size` in **`O(1)`** with zero locks and zero OS syscalls.
3. **Slow Path & Pointer-Stable Growth (`allocate_slow`)**:
   - Reuses already-retained downstream blocks from an earlier `reset()`/`rollback()` if available.
   - Otherwise appends a new chained block (never `realloc`s existing memory, so **existing pointers never move or invalidate**).
   - Requests larger than the next regular block capacity are isolated in a dedicated `is_oversized = true` slab so they do not inflate future geometric doublings.
   - On invalid input, integer overflow, or exhaustion (`GrowthPolicy::None` / OOM), returns `nullptr` without corrupting allocator state.
4. **Checkpoints, RAII & Bulk Reclamation**:
   - `checkpoint()` captures `(owner, block, offset, used_bytes, alignment_padding, reset_epoch)`.
   - `rollback(cp)` validates ownership, epoch, block chain membership, and monotonicity before restoring state (LIFO nested contract).
   - `CheckpointGuard` automates rollback on scope exit unless `.commit()` / `.dismiss()` is called.
   - `reset()` restores `offset = 0` on `head_` (either retaining blocks for zero-syscall steady-state loops or freeing extra blocks back to the OS under `ReleaseExtraBlocks`).
5. **Telemetry & Monitoring Pipeline**:
   - `arenix-stat` or any C++ app calls `write_telemetry_snapshot(region, path, meta)` to atomically write a `0600` JSON snapshot into `/tmp/arenix-<uid>/` (bind-mounted into the Docker container without exposing `/dev/mem`).
   - Rust `arenix-studio` checks ownership/non-symlink/size limits, merges `/proc/meminfo`, `/sys/fs/cgroup/memory.*`, `/proc/mounts`, and `perf_event_paranoid`, caches the JSON for `250 ms`, attaches `ETag` + `Server-Timing`, and serves `304 Not Modified` when unchanged.
   - React 19 + Tailwind v4 polls `/api/status` (pausing when the tab is hidden), updates KPI sparklines, charts, service checks, slab inspector, and diagnostic summaries live.

---

## 5. Requirements Traceability (`FR-01`–`FR-15` & `NFRs`)

| ID | Requirement | Priority | Status | Implementation |
| :--- | :--- | :-: | :-: | :--- |
| `FR-01` | Region initialization | P0 | Done | `arenix::Region` constructor & `is_valid()` |
| `FR-02` | `O(1)` bump-pointer allocation | P0 | Done | Inline `Region::allocate()` fast path |
| `FR-03` | Alignment-aware allocation | P0 | Done | Power-of-2 check, overflow-safe align, padding tracking |
| `FR-04` | Bulk region reset | P0 | Done | `RetainBlocks` & `ReleaseExtraBlocks` policies |
| `FR-05` | Checkpoint creation | P0 | Done | `Region::checkpoint()` + `CheckpointGuard` |
| `FR-06` | Rollback (nested/sequential) | P0 | Done | Ownership/epoch/chain-validated `Region::rollback()` |
| `FR-07` | Configurable region growth | P0 | Done | `None`, `Fixed`, `Geometric2x` + oversized isolation |
| `FR-08` | Safe allocation failure handling | P0 | Done | Returns `nullptr`, records `Oom`, zero corruption |
| `FR-09` | Memory usage statistics | P1 | Done | `Stats`, `BlockSnapshot`, event ring, `ARENIX_MINIMAL_STATS` |
| `FR-10` | Benchmarking suite | P0 | Done | `arenix-bench` Workloads A–G (`--table`, `--json`) |
| `FR-11` | Baseline comparison | P0 | Done | `malloc+free` & `std::pmr::monotonic_buffer_resource` |
| `FR-12` | Automated correctness tests | P0 | Done | 19 C++ / C ABI / multi-thread test groups + CLI checks |
| `FR-13` | Memory-safety validation | P0 | Done | Debug ASan + UBSan CTest (`11/11` passing) |
| `FR-14` | Documentation | P0 | Done | `README.md`, `docs/{architecture,benchmarks,security}.md` |
| `FR-15` | Visualization (`Arenix Studio`) | P2 | Done | React 19 + Tailwind v4 + Rust `std` + Docker |

All core NFRs (`O(1)` fast path/reset, pointer stability, ASan/UBSan safety, portability across GCC 13 & Clang 18, modularity, reproducibility metadata, strict security) are verified; hardware `perf` counters activate at `perf_event_paranoid <= 2` or `CAP_PERFMON` (reboot resets host to `4`).

---

## 6. Benchmark Results & Backend Latency

### C++20 Allocator Benchmarks (Workloads A–F)
Environment: **13th Gen Intel Core i7-13620H**, Linux `6.8.0-138-generic x86_64`, GCC `13.3.0`, C++20 `Release`, `1` warmup + `7` repetitions (`iters=50,000`, `capacity=65,536 B`, `policy=geometric2x`, median `ns/op`). After moving bump pointers (`cur_`, `end_`) inline into `arenix::Region` cache-line 0 and adding an `O(1)` same-block `rollback()` fast path, `ARENIX_MINIMAL_STATS=ON` wins **6/6 workloads**:

| ID | Workload | Default Arenix (ns) | `ARENIX_MINIMAL_STATS=ON` (ns) | `std::pmr` (ns) | `malloc+free` (ns) | Minimal vs `malloc` | Minimal vs `std::pmr` |
| :- | :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| **A** | Allocation Heavy (`32 B`) | `1.69` | **`0.97`** | `3.59` | `26.04` | **`26.9x`** | **`3.70x` faster** |
| **B** | Short-Lived Objects | `1.68` | **`0.60`** | `1.56` | `10.12` | **`16.9x`** | **`2.60x` faster** |
| **C** | Mixed-Size & Alignment | `2.38` | **`1.62`** | `7.88` | `30.71` | **`18.9x`** | **`4.86x` faster** |
| **D** | Bulk Reset | `1.68` | **`0.60`** | `1.57` | `10.05` | **`16.8x`** | **`2.62x` faster** |
| **E** | Checkpoint & Rollback | `2.99` | **`1.39`** | `2.43` | `9.29` | **`6.7x`** | **`1.75x` faster** |
| **F** | Capacity Growth (`4 KiB` init) | `2.47` | **`1.80`** | `8.05` | `30.15` | **`16.8x`** | **`4.47x` faster** |

> Median `region.reset()` latency in `ARENIX_MINIMAL_STATS=ON` is **`18.0–20.0 ns`** on single-block workloads (`A–E`) and **`55.0 ns`** across `10` active blocks (`F`). Full before/after incremental-paper comparison: [docs/benchmarks.md](docs/benchmarks.md).

### Rust Backend HTTP Latency & Caching (`/api/status`)

| Request Type | HTTP Status | Body Size | `X-Arenix-Cache` | `Server-Timing` |
| :--- | :-: | ---: | :-: | ---: |
| Cold poll | `200 OK` | `5,759 B` | `MISS` | `0.59 ms` |
| Warm poll (`< 250 ms` TTL) | `200 OK` | `5,759 B` | `HIT` | **`0.00 ms`** (`< 5 µs`) |
| Conditional (`If-None-Match`) | `304 Not Modified` | **`0 B`** | `HIT` | **`0.00 ms`** |

---

## 7. Quick Start & Command Handbook

### Prerequisites
- Linux (primary target for `/proc`, `cgroups v2`, and `O_NOFOLLOW` telemetry)
- CMake `>= 3.20`, GCC `13+` or Clang `18+` (`C++20` + `C11`)
- Node.js `22+` / `npm` (only to rebuild the React + Tailwind frontend natively)
- Rust `rustc` / `cargo` (only to build `arenix-studio` natively; zero external crates)
- Docker Engine + Compose v2 (for containerized execution)

### A. Build, Test & Benchmark Locally (C++20)
```bash
# Release build + all 11 CTest entries
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure

# Zero-overhead fast-path build
cmake -S . -B build-fast -DCMAKE_BUILD_TYPE=Release -DARENIX_MINIMAL_STATS=ON
cmake --build build-fast -j"$(nproc)"
./build-fast/arenix-bench --workload all --table --explain

# Memory-safety sanitizer build (ASan + UBSan)
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug -DARENIX_ENABLE_SANITIZERS=ON
cmake --build build-san -j"$(nproc)"
ctest --test-dir build-san --output-on-failure

# CLI tactical monitor & live watch mode
./scripts/run_demo.sh
./build/arenix-stat --watch --interval 500 --explain
./build/arenix-stat --json

# Full Workloads A-G benchmark suite
./build/arenix-bench --workload all --table --explain
./build/arenix-bench --workload all --policy geometric2x --iters 50000 --reps 5 --json --output bench.json

# Verify CMake install + find_package(arenix) for C++20 and C11 consumers
bash scripts/verify_package.sh
```

### B. Run Dockerized Monitoring Studio (Recommended)
```bash
# Build 4-stage hardened image (Node 22 + C++20 GCC + Rust -> 76 MB runtime)
./scripts/run_docker.sh build

# Start container (prints private one-time http://127.0.0.1:7878/?token=... URL)
./scripts/run_docker.sh up

# Run Workloads A-G inside container limits (network_mode: none)
./scripts/run_docker.sh bench

# Publish arenix-stat snapshot from Docker to shared /tmp/arenix-$UID/
./scripts/run_docker.sh stat

# Check live container CPU/RAM/cgroup status & inspect hardening
./scripts/run_docker.sh status
docker inspect arenix-studio --format 'User={{.Config.User}} Mem={{.HostConfig.Memory}} Swap={{.HostConfig.MemorySwap}} RO={{.HostConfig.ReadonlyRootfs}} Net={{.HostConfig.NetworkMode}} Caps={{.HostConfig.CapDrop}}'

# Stop and remove container cleanly
./scripts/run_docker.sh down
```

### C. Run React + Tailwind + Rust Studio Natively
```bash
cargo test --locked --manifest-path studio/Cargo.toml
./scripts/run_studio.sh --auto-demo
```

---

## 8. Integrating Arenix in C++20, CMake & C11/FFI

### CMake `find_package`
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build build -j"$(nproc)"
cmake --install build
```
```cmake
find_package(arenix CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE arenix::arenix_core)
```

### CMake `FetchContent` / `add_subdirectory`
```cmake
include(FetchContent)
FetchContent_Declare(arenix SOURCE_DIR /path/to/arenix)
FetchContent_MakeAvailable(arenix)
target_link_libraries(my_app PRIVATE arenix::arenix_core)
```

### C++20 API (`ThreadLocalRegion`, `CheckpointGuard`, `std::pmr`)
```cpp
#include <arenix/pmr.hpp>
#include <arenix/region.hpp>
#include <arenix/thread_local.hpp>
#include <vector>

auto& arena = arenix::ThreadLocalRegion::current(64 * 1024);
auto* root = arena.construct<int>(42);

{
    arenix::CheckpointGuard scratch(arena);
    void* tmp = arena.allocate(4096, 64);
    (void)tmp;
    // Automatically rolled back on scope exit (call scratch.commit() to keep).
}

arenix::RegionResource pmr(arena);
std::pmr::vector<int> values(&pmr);
values.push_back(*root);

arena.reset(); // Destructors are NOT invoked automatically.
```

### Universal C11 ABI (`arenix_c.h`)
```c
#include <arenix/arenix_c.h>

arenix_region_t* reg = arenix_region_create(65536, ARENIX_GROWTH_GEOMETRIC_2X, 0);
void* buf = arenix_region_alloc(reg, 256, 16);

arenix_checkpoint_t cp;
if (arenix_region_checkpoint(reg, &cp)) {
    void* tmp = arenix_region_alloc(reg, 1024, 64);
    (void)tmp;
    arenix_region_rollback(reg, &cp);
}

arenix_stats_t st;
arenix_region_stats(reg, &st);
arenix_region_destroy(reg);
```

---

## 9. Security & Docker Hardening Architecture

| Threat | Control | Verified By |
| :--- | :--- | :--- |
| External LAN / WAN exposure | `validate_loopback_ip()` rejects `0.0.0.0`, `::`, and LAN IPs; `network_mode: "host"` keeps port `7878` strictly on host `127.0.0.1` | `cargo test`, `arenix-studio --bind 0.0.0.0`, `ss -tlnp` |
| Unauthorized local callers | 256-bit `/dev/urandom` token, constant-time `ct_eq`, default-deny `/api/*` & `/assets/app.js` | `401` check + Rust tests |
| Token leakage in URL bar | `GET /?token=...` sets `HttpOnly; SameSite=Strict; Path=/` cookie and `302` redirects to `/` | `curl` + Playwright |
| DNS rebinding & CSRF | Strict `Host` allowlist + `Origin` + `Sec-Fetch-Site` guards on `POST` | `403` check + Rust tests |
| XSS / CDN data exfiltration | Zero external CDNs/fonts/inline scripts; `CSP: default-src 'none'; script-src 'self'; style-src 'self'` | Playwright (`0` console errors) |
| Symlink / traversal attacks | `0700` dir, `0600` file, `O_NOFOLLOW`, atomic rename, rejects `..` | C++ `test_telemetry_and_security` |
| Container escape / host RAM leak | Non-root UID `1000`, `read_only: true`, `cap_drop: [ALL]`, `no-new-privileges`, NO `--privileged`, NO `/dev/mem`; `bench`/`stat` run with `network_mode: "none"` | `docker inspect` + rootfs write check |

---

## 10. Project Structure, Bugs Caught & Future Scale Path

### Repository Layout
```text
arenix/
├── CMakeLists.txt              # C++20 build, ARENIX_MINIMAL_STATS, install/export rules
├── cmake/arenixConfig.cmake.in # CMake find_package config template
├── include/arenix/             # region.hpp, allocator.hpp, pmr.hpp, thread_local.hpp, telemetry.hpp, perf.hpp, arenix_c.h
├── cmake/                      # arenixConfig.cmake.in, arenix.pc.in, build_config.hpp.in
├── src/                        # region.cpp, telemetry.cpp, arenix_c.cpp, perf.cpp
├── cli/arenix_stat.cpp         # nvidia-smi-style CLI monitor
├── benchmarks/arenix_bench.cpp # Workloads A-G reproducible suite
├── bindings/                   # python/arenix.py (ctypes), rust/ (arenix-sys)
├── examples/basic_usage.cpp    # Runnable C++20 + telemetry example
├── tests/region_test.cpp       # 19 unit / SBO / allocator / guard-page / move / pool / C ABI / security groups
├── research/                   # 6-page IEEEtran paper (paper.tex, paper.pdf, paper.md, figures/)
├── SOLUTION.md                 # Complete architecture, file-by-file reference & extension roadmap
├── studio/
│   ├── Cargo.toml / src/       # Zero-dep Rust HTTP server (TCP_NODELAY, TTL cache, ETag/304)
│   └── frontend/               # React 19 + Vite + Tailwind CSS v4 (Light & Dark, 5 views)
├── Dockerfile                  # 4-stage build (Node 22 + C++20 + Rust -> 76 MB non-root runtime)
├── docker-compose.yml          # cgroup v2 (512m RAM / 1g swap) + RAM tmpfs cache
├── .github/workflows/ci.yml    # GCC, Clang, ASan/UBSan, MinimalStats, Package, Studio, Docker CI
├── scripts/                    # run_demo.sh, run_studio.sh, run_docker.sh, verify_package.sh
└── docs/                       # architecture.md, benchmarks.md, security.md, images/*.png
```

### Real Bugs Caught & Fixed During Verification
1. **`assert()` stripped in Release builds** — replaced with `ARENIX_CHECK(...)` so tests execute identically in Debug, ASan/UBSan, and Release.
2. **Clang 18 `-Wsign-conversion`** in `telemetry.cpp` and `arenix_bench.cpp` — fixed char→`unsigned char` cast (`0` warnings across GCC & Clang).
3. **`arenix-stat` reset timer included file I/O** — moved `write_telemetry_snapshot()` outside `r0..r1` (`384,138 ns` → `153.0 ns`).
4. **Silent fallback on unknown `--workload` / `--policy`** — now fails fast with stderr + exit code `2` (4 CTest regression entries).
5. **Browser `/favicon.ico` `404`** — added embedded SVG icon (`200 OK`, `0` console errors).
6. **`ARENIX_MINIMAL_STATS=ON` test assertion** — guarded `alignment_padding > 0` check under `#ifndef ARENIX_MINIMAL_STATS`.
7. **UI clipping & viewport width** — widened layout, replaced cramped ASCII `<pre>` with zero-clipping two-column instrument grid + Copy button + Automated Diagnostic Summary.

### Future Scale Path (When Outgrowing Single-Node Local Mode)
- **Rust Backend**: `tokio` + `axum` + `tower-http` (compression/ETag) + `moka` (bounded concurrent TinyLFU cache) + `mimalloc`.
- **C++ Core**: Additional OS/allocator baselines (`mimalloc` when installed) and fuzzing harness (`libFuzzer`).
- **Cross-Platform Ports**: OS abstractions for macOS (`sysctl`/`mach`) and Windows (`GlobalMemoryStatusEx`) telemetry/monitoring.
- **Git & Release**: Initialize Git repository (`git init`) and enable `.github/workflows/ci.yml` when ready.

### Ecosystem, Safety & Streaming Features (v1.1 + Phase 1 P0)
- **Phase 3 (P2) Grouped `perf`, Studio Hardening & CI Hygiene (`feat/phase-3-observability`, `main`)**: `PERF_FORMAT_GROUP | PERF_FORMAT_ID` counters (`cycles`, `instructions`/IPC, `L1d`, `LLC`, `branch`, `dTLB` with hybrid PMU fallback), binary-tagged `0600` symlink-safe (`create_new`) atomic `tmpfs` benchmark cache, shared `StatusCache` across SSE clients, Workload G LaTeX scaling export, `MAX_WORKERS=32`, HTTP/1.1 Keep-Alive (`32` reqs), strict `Content-Length` rejection, async-signal-safe `SIGINT`/`SIGTERM` shutdown (`SIGTERM_RC=0`), depth-aware object-scoped `json::{get_object,get_bool}` parsing, `SIZE_MAX`-safe C-ABI snapshots (zero-heap events), default `reps: '7'` in Studio UI, consolidated 5-job `ubuntu-latest` CI, and recaptured live `● SSE` Benchmarks screenshot (`0` console errors). Verified warning-free across GCC/Clang/ASan (`11/11` CTest, `19` groups), `verify_package.sh`, Python `ctypes`, Rust FFI, `8/8` Rust Studio tests, and Docker image `arenix:1.0.0`.
- **Phase 2 (P1) Scalability & ABI Parity (`feat/phase-2-scalability`)**: Intrusive `Block` headers (trailing page on `2 MiB`-aligned THP slabs), segregated `oversized_head_`/`oversized_free_` lists, movable `Region` via atomic `uint64_t region_id_`, cross-thread `RegionPool` (`Lease`), `ARENIX_API` + expanded C11 ABI (`create_ex`, `alloc_zeroed`, `try_extend`, `snapshot_blocks`, `snapshot_events`) mirrored in Python `ctypes` and Rust `arenix-sys`, dynamic telemetry block snapshots (`blocks_total`, `blocks_truncated`, `perf_status`), and cache-line-0 `rollback()` fast-path tuning (`7.2x` vs `malloc`, `1.9x` vs `std::pmr`, `5.2x` vs `jemalloc 5.3.0` on Workload E under `ARENIX_MINIMAL_STATS=ON`). Verified across **19 test groups / 8 CMake build modes**, **real `perf_event_open` counters (`perf_event_paranoid=2`)**, and **real `jemalloc 5.3.0` (`LD_PRELOAD`)** — **6/6 sweep** vs both `jemalloc` and `std::pmr`! See [docs/benchmarks.md §3.G](docs/benchmarks.md).
- **One-Command Launcher**: `./start-arenix.sh` (forwards to [scripts/run_studio.sh](scripts/run_studio.sh)) builds C++/React/Rust and starts Arenix Studio with live telemetry.
- **Phase 1 (P0) Core Upgrades (`feat/phase-1-core`)**: Generated single-source-of-truth `arenix/build_config.hpp` (+ sanitizer parity on `arenix_core_shared`), stack/external buffer SBO constructor (`Region(void*, size_t, ...)` using cold `inline_head_`), `O(1)` tail `try_extend()`, `allocate_zeroed()`, overflow-checked `allocate_array<T>()`, true `2 MiB`-aligned `mmap` THP + `release_unused_pages()` (`MADV_DONTNEED`), `ARENIX_DEBUG_GUARD_PAGES` (`PROT_NONE` trailing page trapping 1-byte overflows with `SIGSEGV`), non-virtual `arenix::RegionAllocator<T>`, and opt-in LIFO destructor-tracking `arenix::ScopedRegion`. Verified across **18 test groups / 7 build modes** with zero hot-path regression (see [docs/benchmarks.md §3.F](docs/benchmarks.md)).
- **Optional CMake Modes**: `ARENIX_ENABLE_HUGEPAGES`, `ARENIX_DEBUG_POISON` (`0xAA`/`0xDD` use-after-reset detector — verified to catch `std::pmr::unordered_map` use-after-reset!), `ARENIX_DEBUG_GUARD_PAGES`, `ARENIX_BUILD_SHARED` (`libarenix_core.so`).
- **Multi-Core Scaling (`Workload G`)**: `ThreadLocalRegion` reaches **`3,658.5 M allocs/s`** (`3.66B/s`, **`48.8x` vs `malloc`**) across 8 threads under `ARENIX_MINIMAL_STATS=ON`.
- **Auto-Detected Baselines & Hardware Counters**: `jemalloc 5.3.0` is installed and benchmarked cleanly via `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libjemalloc.so.2` (`mimalloc` absent, honestly skipped). Linux `perf_event_open` counters activate at `perf_event_paranoid <= 2` or `CAP_PERFMON` (host sysctl resets to `4` on reboot; re-enable with `sudo sysctl kernel.perf_event_paranoid=2`).
- **FFI & Packaging**: `pkg-config` (`cmake/arenix.pc.in`), Python `ctypes` wrapper ([bindings/python/arenix.py](bindings/python/arenix.py)), safe Rust FFI wrapper ([bindings/rust/](bindings/rust/)), and OS telemetry seam ([studio/src/os_mem.rs](studio/src/os_mem.rs)).
- **Real-Time Studio**: Authenticated multi-line SSE (`GET /api/stream`, auto-fallback to polling), paper table export (`POST /api/bench/export` for CSV / Markdown / LaTeX), `Ctrl+K` Command Palette, Paper Mode comparison toggle, Workload G scaling chart, `p50/p95/p99` readout, loading skeletons, slab flashes, and `prefers-reduced-motion` support.

### Related Docs
- **[Arenix User Manual (Start Here)](docs/USER_MANUAL.md)** — Complete learning guide, C++20/C11 tutorials, CLI reference, Studio usage & troubleshooting
- [Architecture, Public API & ADRs](docs/architecture.md)
- [Benchmark Methodology & Incremental Results](docs/benchmarks.md)
- [Arenix Studio Threat Model & Security Controls](docs/security.md)
- Original Specifications: [problem_statement.md](problem_statement.md) · [requirements.md](requirements.md) · [PRD.md](PRD.md) · [workflow.md](workflow.md)
