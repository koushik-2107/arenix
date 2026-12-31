# Arenix User Manual

A step-by-step guide to installing, using, benchmarking, monitoring, and troubleshooting the **Arenix** cache-aware region allocator toolkit (`v1.0.0`).

---

## Table of Contents

1. [What Is Arenix (and When to Use It)](#1-what-is-arenix-and-when-to-use-it)
2. [Prerequisites & Quick Start](#2-prerequisites--quick-start)
3. [Building From Source (All Modes)](#3-building-from-source-all-modes)
4. [Integrating Arenix Into Your Project](#4-integrating-arenix-into-your-project)
5. [C++20 API Walkthrough](#5-c20-api-walkthrough)
6. [C11 ABI / FFI Walkthrough](#6-c11-abi--ffi-walkthrough)
7. [CLI Reference: `arenix-stat`](#7-cli-reference-arenix-stat)
8. [CLI Reference: `arenix-bench`](#8-cli-reference-arenix-bench)
9. [Running Arenix Studio (Local & Docker)](#9-running-arenix-studio-local--docker)
10. [Understanding Metrics & Reproducing Paper Results](#10-understanding-metrics--reproducing-paper-results)
11. [Troubleshooting & Common Errors](#11-troubleshooting--common-errors)

---

## 1. What Is Arenix (and When to Use It)

Arenix is a **single-threaded, cache-line-aligned (`64 B`) region (arena) allocator** written in C++20 with:

- An **inline bump-pointer hot path** (`cur_`, `end_`) for sub-nanosecond to low-nanosecond allocations (`ARENIX_MINIMAL_STATS=ON` reaches `0.60–1.80 ns/op` on a 13th Gen Intel i7-13620H).
- **Bulk reclamation** via `reset()` and **LIFO backtracking** via `checkpoint()` / `rollback()` and RAII `CheckpointGuard`.
- **Drop-in `std::pmr` integration** (`arenix::RegionResource`) for standard containers (`std::pmr::vector`, `std::pmr::string`, `std::pmr::unordered_map`).
- **Lock-free multi-core scaling** via `arenix::ThreadLocalRegion` (`alignas(64)` per-thread arenas).
- **Universal C11 ABI** (`include/arenix/arenix_c.h`) for C, Rust, Python (`ctypes`/`cffi`), and Go (`cgo`).
- **Live telemetry & monitoring** via `arenix-stat`, `arenix-bench`, and the loopback-only **Arenix Studio** web dashboard.

### Good Fits vs. Poor Fits

| Use Arenix when… | Do **not** use Arenix when… |
| :--- | :--- |
| Many objects share a lifetime (per-frame, per-request, parser AST, compiler pass, simulation tick). | Objects have completely independent lifetimes and must be `free()`d individually. |
| You want deterministic allocation latency and zero per-object metadata overhead. | Objects hold non-trivial destructors that **must** run automatically on `reset()` (call destructors explicitly first). |
| You need backtracking / scratchpad rollback (`checkpoint()` / `rollback()`). | Multiple threads must allocate from the **same** `Region` instance without external locking (use `ThreadLocalRegion` instead). |

---

## 2. Prerequisites & Quick Start

### Requirements

| Component | Minimum | Tested With |
| :--- | :--- | :--- |
| C++ compiler | C++20 (GCC 11+ / Clang 14+) | GCC `13.3.0`, Clang `18.1.3` |
| CMake | `3.20+` | `3.28.3` |
| OS | Linux (POSIX telemetry & `/proc/meminfo`) | Ubuntu 24.04.5 LTS (`x86_64`) |
| Docker *(optional)* | Docker Engine + Compose v2 | Docker `29.10.2` |
| Node / Rust *(optional, native Studio)* | Node 20+, Rust stable | Node `v25.9.0`, Cargo |

### 5-Minute Quick Start

```bash
# 1. Configure & build Release binaries + tests
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

# 2. Verify all 11 CTest checks (including 19 unit/security test groups)
ctest --test-dir build --output-on-failure

# 3. Run the interactive allocator readout with plain-English explanations
./build/arenix-stat --explain

# 4. Run Workloads A–F against std::pmr and malloc+free
./build/arenix-bench --workload all --table --explain
```

Or run the one-command demo wrapper:

```bash
bash scripts/run_demo.sh
```

---

## 3. Building From Source (All Modes)

### A. Default Telemetry Mode (Recommended for Development & Monitoring)

Tracks live `allocation_requests`, `successful_allocations`, `alignment_padding`, `peak_bytes`, and ring-buffer lifecycle events:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
```

### B. Minimal-Stats Fast Path (Recommended for Maximum Speed / Production Hot Loops)

Strips per-allocation counter updates and fast-path checkpoint/rollback event writes while preserving exact `used_bytes`, `remaining_bytes`, and `peak_bytes` when queried via `stats()`, `checkpoint()`, or `reset()`:

```bash
cmake -S . -B build-fast -DCMAKE_BUILD_TYPE=Release -DARENIX_MINIMAL_STATS=ON
cmake --build build-fast -j"$(nproc)"
./build-fast/arenix-bench --workload all --iters 50000 --reps 7 --table --explain
```

> **Note:** Under `ARENIX_MINIMAL_STATS=ON`, `alignment_padding`, `allocation_requests`, and `successful_allocations` stay `0` on the fast path, and `EventKind::Checkpoint` / `EventKind::Rollback` entries are skipped in the event ring. All safety checks (power-of-two alignment, overflow checks, bounds checks) remain **enabled**.

### C. Debug + AddressSanitizer + UndefinedBehaviorSanitizer

```bash
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug -DARENIX_ENABLE_SANITIZERS=ON
cmake --build build-san -j"$(nproc)"
ctest --test-dir build-san --output-on-failure
```

### D. Cross-Compiler Check (Clang)

```bash
cmake -S . -B build-clang -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang -j"$(nproc)"
ctest --test-dir build-clang --output-on-failure
```

### E. Library-Only Build (Skip CLI, Benchmarks, and Tests)

```bash
cmake -S . -B build-lib -DCMAKE_BUILD_TYPE=Release -DARENIX_BUILD_TOOLS=OFF -DARENIX_BUILD_TESTS=OFF
cmake --build build-lib -j"$(nproc)"
```

### F. Optional Safety, Scaling & Shared-Library CMake Flags

| Option | Default | Effect |
| :--- | :-: | :--- |
| `ARENIX_MINIMAL_STATS` | `OFF` | Strips hot-path counter & checkpoint event writes for maximum speed. |
| `ARENIX_ENABLE_HUGEPAGES` | `OFF` | Allocates slabs `>= 2 MiB` via `2 MiB`-aligned `mmap` on Linux with `madvise(..., MADV_HUGEPAGE)` and supports `release_unused_pages()` (`MADV_DONTNEED`). |
| `ARENIX_DEBUG_POISON` | `OFF` | Fills fresh slabs with `0xAA` and reclaimed bytes on `reset()`/`rollback()` with `0xDD` to catch use-after-reset bugs. |
| `ARENIX_DEBUG_GUARD_PAGES` | `OFF` | Backs slabs with `mmap` + trailing `PROT_NONE` guard page on Linux so 1-byte overflows trap immediately via `SIGSEGV`. |
| `ARENIX_BUILD_SHARED` | `OFF` | Builds `libarenix_core.so` for Python `ctypes` and dynamic FFI bindings. |
| `ARENIX_ENABLE_SANITIZERS` | `OFF` | Enables ASan + UBSan across static/shared libraries, tools, and tests. |

*(All build flags are written once into generated `arenix/build_config.hpp`, installed alongside public headers so downstream callers always match the compiled library.)*

**Phase 1 (P0) Core API additions** (`include/arenix/region.hpp`, `include/arenix/allocator.hpp`):
- **External/stack buffer (SBO) constructor:** `Region(void* buf, std::size_t bytes, ...)` — zero heap allocations until growth is needed.
- **Helpers:** `try_extend(ptr, old_sz, new_sz)`, `allocate_zeroed(sz, align)`, `allocate_array<T>(count, align)`, and `release_unused_pages()`.
- **Non-virtual STL allocator & safe unwinding:** `arenix::RegionAllocator<T>` and opt-in LIFO destructor-tracking `arenix::ScopedRegion`.

**Phase 2 (P1) Scalability & ABI additions** (`include/arenix/{region.hpp,thread_local.hpp,arenix_c.h}`):
- **Movable `Region`:** `std::move` works safely across factory returns and `std::vector<Region>` (including external SBO buffers) via atomic `uint64_t region_id_` (`r.id()`).
- **Intrusive slabs & segregated oversized lists:** Single-allocation `[Block | payload]` slabs (trailing page on `2 MiB` THP slabs) and separate `oversized_head_`/`oversized_free_` lists that recycle without pinning the regular chain.
- **Cross-thread `RegionPool`:** `pool.acquire_scoped()` returns an RAII `Lease` that resets and returns the arena to a bounded pool on scope exit.
- **Expanded C11 ABI (`ARENIX_API`):** Adds `arenix_region_create_ex`, `arenix_region_alloc_zeroed`, `arenix_region_try_extend`, `arenix_region_snapshot_blocks`, and `arenix_region_snapshot_events` (mirrored in `bindings/python/arenix.py` and `bindings/rust/`).
- **Benchmarking `jemalloc` cleanly on Ubuntu:** Use `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libjemalloc.so.2 ./build-fast/arenix-bench --workload all --iters 50000 --reps 11 --table --explain` (avoids `initial-exec` TLS `dlopen` failures and keeps glibc runs uncontaminated).

```bash
# Launch Arenix Studio (frontend + backend + live telemetry) in one command
./start-arenix.sh

# Catch use-after-reset bugs with debug poisoning + ASan
cmake -S . -B build-poison -DCMAKE_BUILD_TYPE=Debug -DARENIX_DEBUG_POISON=ON -DARENIX_ENABLE_SANITIZERS=ON
cmake --build build-poison -j"$(nproc)" && ctest --test-dir build-poison --output-on-failure

# Build shared library & run Python ctypes smoke test
cmake -S . -B build-shared -DCMAKE_BUILD_TYPE=Release -DARENIX_BUILD_SHARED=ON
cmake --build build-shared -j"$(nproc)"
ARENIX_LIB=./build-shared/libarenix_core.so python3 bindings/python/arenix.py
```

---

## 4. Integrating Arenix Into Your Project

### Option 1: Install + `find_package(arenix CONFIG REQUIRED)`

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build -j"$(nproc)"
cmake --install build
```

Then in your project's `CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_app LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(arenix CONFIG REQUIRED)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE arenix::arenix_core)
```

Build your app with `-DCMAKE_PREFIX_PATH="$HOME/.local"`. You can run the built-in packaging smoke test anytime:

```bash
bash scripts/verify_package.sh
```

### Option 2: `add_subdirectory`

```cmake
add_subdirectory(path/to/arenix)
target_link_libraries(my_app PRIVATE arenix::arenix_core)
```

---

## 5. C++20 API Walkthrough

### 5.1 Basic Region Allocation & `construct<T>`

```cpp
#include <arenix/region.hpp>
#include <iostream>

struct Particle {
    float x, y, vx, vy;
};

int main() {
    // 64 KiB initial block, doubles on growth (capped at 64 MiB), retains blocks on reset().
    arenix::Region region(64 * 1024, arenix::GrowthPolicy::Geometric2x);
    if (!region.is_valid()) {
        std::cerr << "Failed to allocate initial region block\n";
        return 1;
    }

    // Raw aligned allocation
    void* buf = region.allocate(256, 64); // 64-byte cache-line aligned
    if (!buf) {
        std::cerr << "Out of memory or invalid alignment\n";
        return 1;
    }

    // Typed placement-new construction (pointers remain valid across region growth!)
    auto* p = region.construct<Particle>(Particle{1.0f, 2.0f, 0.5f, -0.5f});
    if (!p) return 1;

    // Inspect exact live stats
    arenix::Stats st = region.stats();
    std::cout << "used=" << st.used_bytes << " B, blocks=" << st.active_blocks << "\n";

    // Bulk reclaim all objects in O(blocks) (retains backing memory for reuse)
    region.reset();
    return 0;
}
```

### 5.2 Growth & Reset Policies

| Enum | Option | Behavior |
| :--- | :--- | :--- |
| `GrowthPolicy` | `None` | Fixed capacity; returns `nullptr` when exhausted. |
| `GrowthPolicy` | `Fixed` | Allocates new blocks equal to `initial_capacity`. |
| `GrowthPolicy` | `Geometric2x` *(default)* | Doubles regular block size on each growth, capped at `max_block_size` (`64 MiB` default). |
| `ResetPolicy` | `RetainBlocks` *(default)* | Keeps backing blocks across `reset()` for steady-state loop speed. |
| `ResetPolicy` | `ReleaseExtraBlocks` | Frees all blocks after `head_` on `reset()`, returning RAM to the OS. |

> **Oversized allocations:** Requests larger than the next regular block size are placed in a dedicated oversized block marked `is_oversized = true`. Regular geometric growth continues from the last regular block size (not the oversized block size), and small future allocations skip retained oversized slabs.

### 5.3 Checkpoints & RAII `CheckpointGuard`

```cpp
#include <arenix/region.hpp>

void parse_expression(arenix::Region& r) {
    // Automatically rolls back when leaving scope unless .commit() / .dismiss() is called.
    arenix::CheckpointGuard scratch(r);

    auto* temp = static_cast<char*>(r.allocate(4096, 16));
    if (!temp) return; // automatic rollback happens here

    const bool keep_result = false;
    if (keep_result) {
        scratch.commit(); // keep allocations permanently in `r`
    }
    // Otherwise destructor rolls back `temp` in O(1) when in the active block!
}
```

> **LIFO contract:** Checkpoints are invalidated by `reset()` or by rolling back to an earlier checkpoint. Invalid, foreign, or stale checkpoints return `false` safely without modifying state.

### 5.4 `std::pmr` Container Integration

```cpp
#include <arenix/pmr.hpp>
#include <string>
#include <unordered_map>
#include <vector>

void use_pmr() {
    arenix::Region region(64 * 1024);
    arenix::RegionResource res(region);

    std::pmr::vector<int> nums(&res);
    std::pmr::string name("arenix-pmr-example", &res);
    std::pmr::unordered_map<int, int> index(&res);

    for (int i = 0; i < 100; ++i) {
        nums.push_back(i);
        index[i] = i * 2;
    }

    // Reclaim all containers' backing storage at once AFTER containers go out of scope:
    // (or before resetting, clear/destroy containers first so they don't hold dangling pointers.)
}
```

> **Safety reminder:** Never use a `std::pmr` container after calling `region.reset()` or rolling back past its allocations.

### 5.5 Multi-Threaded Usage (`ThreadLocalRegion`)

Each thread gets its own `alignas(64)` isolated `Region` — zero mutexes, zero atomic contention, zero false sharing:

```cpp
#include <arenix/thread_local.hpp>
#include <thread>
#include <vector>

int main() {
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([] {
            arenix::Region& r = arenix::ThreadLocalRegion::current(64 * 1024);
            void* p = r.allocate(128, 64);
            (void)p;
            r.reset();
        });
    }
    for (auto& w : workers) w.join();
    return 0;
}
```

> **Important:** The `initial_capacity` and policy passed to `ThreadLocalRegion::current(...)` are only applied on the **first** call on that thread.

### 5.6 Publishing Live Telemetry Snapshots

```cpp
#include <arenix/region.hpp>
#include <arenix/telemetry.hpp>

void publish(arenix::Region& region) {
    const std::string path = arenix::default_telemetry_dir() + "/my_app.json";
    arenix::TelemetryMeta meta;
    meta.label = "my-service";
    meta.workload = "mixed";
    (void)arenix::write_telemetry_snapshot(region, path, meta);
}
```

`write_telemetry_snapshot()` enforces:
- Private directory `/tmp/arenix-<uid>` with mode `0700`.
- Atomic write via temporary file (`O_NOFOLLOW`, `0600`) + `rename()`.
- Refuses path traversal (`..`), symlinks, and directory targets.

---

## 6. C11 ABI / FFI Walkthrough

```c
#include <arenix/arenix_c.h>
#include <stdio.h>

int main(void) {
    arenix_region_t* r = arenix_region_create(65536, ARENIX_GROWTH_GEOMETRIC_2X, 0);
    if (!r) return 1;

    /* alignment = 0 defaults to alignof(max_align_t) */
    int* data = (int*)arenix_region_alloc(r, 10 * sizeof(int), 0);
    if (!data) {
        arenix_region_destroy(r);
        return 1;
    }
    data[0] = 42;

    arenix_checkpoint_t cp;
    if (arenix_region_checkpoint(r, &cp)) {
        (void)arenix_region_alloc(r, 4096, 64);
        arenix_region_rollback(r, &cp); /* data[0] is still 42 */
    }

    arenix_stats_t st;
    if (arenix_region_stats(r, &st)) {
        printf("used=%zu B, cap=%zu B, blocks=%zu\n",
               st.used_bytes, st.total_capacity, st.active_blocks);
    }

    arenix_region_reset(r);
    arenix_region_destroy(r); /* safe to pass NULL */
    return 0;
}
```

Compile with GCC/Clang against an installed Arenix prefix:

```bash
cc -std=c11 -O2 app.c -I"$HOME/.local/include" "$HOME/.local/lib/libarenix_core.a" -lstdc++ -o app
```

---

## 7. CLI Reference: `arenix-stat`

```text
arenix-stat [--demo] [--workload mixed|a] [--policy none|fixed|geometric2x]
            [--allocs N] [--capacity B] [--explain] [--json]
            [--watch [--interval MS] [--frames N]] [--quiet]
            [--from SNAPSHOT.json] [--publish SNAPSHOT.json]
```

### Flags & Validation Rules

| Flag | Valid Values | Default | Notes |
| :--- | :--- | :--- | :--- |
| `--workload` | `mixed`, `a` | `mixed` | Invalid values exit with code `2`. |
| `--policy` | `none`, `fixed`, `geometric2x` | `geometric2x` | Invalid values exit with code `2`. |
| `--allocs N` | Integer `100..2000000` | `100000` | Non-numeric or negative values exit `2`. |
| `--capacity B` | Integer `256..268435456` | `65536` | Bytes; non-numeric or negative exit `2`. |
| `--interval MS` | Integer `100..10000` | `500` | Refresh delay in `--watch` mode. |
| `--frames N` | Integer `>= 0` | `0` *(infinite)* | Stops after `N` frames (works with `--from` too). |
| `--explain` | Flag | Off | Prints plain-English health tips & comparisons. |
| `--json` | Flag | Off | Outputs machine-readable JSON. |
| `--watch` | Flag | Off | Continuous terminal refresh loop (`Ctrl+C` exits cleanly). |
| `--quiet` | Flag | Off | Suppresses stdout (useful with `--publish`). |
| `--from PATH` | Regular JSON file | — | Reads a saved snapshot; rejects directories and `..`. |
| `--publish PATH` | File path | — | Atomically publishes `0600` telemetry JSON. |

### Common Recipes

```bash
# Single diagnostic readout with advice
./build/arenix-stat --explain

# Live terminal monitor (5 frames, 1s apart)
./build/arenix-stat --watch --interval 1000 --frames 5 --explain

# Publish telemetry from a background producer & inspect from another terminal
./build/arenix-stat --watch --quiet --publish "/tmp/arenix-$(id -u)/live_session.json" &
./build/arenix-stat --from "/tmp/arenix-$(id -u)/live_session.json" --watch --frames 3
```

---

## 8. CLI Reference: `arenix-bench`

```text
arenix-bench [--workload all|a|b|c|d|e|f|g] [--policy none|fixed|geometric2x]
             [--iters N] [--reps R] [--capacity B] [--table|--json]
             [--explain] [--output PATH]
```

Use `--workload g` for multi-threaded `ThreadLocalRegion` scaling across `1, 2, 4, min(8, cores)` threads. In Arenix Studio, press **`Ctrl+K`** (or `Cmd+K`) to open the Command Palette, toggle **Paper Mode** in Benchmarks, inspect **Workload G** throughput, and export **CSV / Markdown / LaTeX** tables directly via `POST /api/bench/export`. Live updates stream over authenticated **SSE** (`GET /api/stream`) with automatic polling fallback.

| Flag | Valid Values | Default | Notes |
| :--- | :--- | :--- | :--- |
| `--workload` | `all`, `a`, `b`, `c`, `d`, `e`, `f`, `g` | `all` | Invalid values exit with code `2`. |
| `--policy` | `none`, `fixed`, `geometric2x` | `geometric2x` | Invalid values exit with code `2`. |
| `--iters N` | Integer `100..2000000` | `50000` | Non-numeric or negative exit `2`. |
| `--reps R` | Integer `1..25` | `5` | Measured reps (after 1 warmup run). |
| `--capacity B` | Integer `256..268435456` | `65536` | Bytes (`f` caps initial block at `4096 B`). |
| `--table` / `--json` | Flag | `--table` | ASCII table or structured JSON output. |
| `--explain` | Flag | Off | Prints per-workload speedup, utilization, and winner. |
| `--output PATH` | File path | — | Saves JSON output (refuses `..` traversal). |

### Exit Codes (`arenix-stat` & `arenix-bench`)

| Code | Meaning |
| :-: | :--- |
| `0` | Success. |
| `1` | Runtime I/O error (missing snapshot or unreadable/unwritable file). |
| `2` | Invalid or incomplete CLI argument (message printed to `stderr`). |

---

## 9. Running Arenix Studio (Local & Docker)

### Option A: Hardened Docker Container (Recommended)

```bash
# Start Arenix Studio in detached mode (loopback-only 127.0.0.1:7878, 512 MiB cgroup v2 limit)
ARENIX_UID=$(id -u) ARENIX_GID=$(id -g) ARENIX_TELEMETRY_DIR=/tmp/arenix-$(id -u) \
  docker compose up -d --build

# Print the active one-time tokenized URL
docker logs arenix-studio 2>&1 | grep "Open locally:"

# Check health & resource usage
bash scripts/run_docker.sh status

# Run CLI tools inside the sandbox
bash scripts/run_docker.sh bench
bash scripts/run_docker.sh stat

# Stop container
bash scripts/run_docker.sh down
```

### Option B: Native Local Launch

```bash
bash scripts/run_studio.sh
```

> **Security note:** Arenix Studio binds strictly to `127.0.0.1:7878`, requires a 256-bit random session token (rotated on every restart), enforces `Host`/`Origin` validation and strict CSP (zero external CDNs, zero inline scripts/styles), and sets `Cache-Control: no-cache` with `ETag` `304` revalidation on static assets.

### Tabs in Arenix Studio

- **Overview:** 4 live KPI cards, smooth utilization/latency spline charts with hover crosshair, live Service Health table, Region Slab Allocation map, CLI readout, and Lifecycle Events ring.
- **Memory Map:** Interactive `64 B`-aligned slab inspector — click any block (`B0..Bn`) to view exact base address, capacity, offset, padding, and free tail.
- **Benchmarks:** Interactive Workloads `A–G` runner with `tmpfs` RAM caching (`/tmp/arenix-cache`), hover comparison pill, `p50/p95/p99` & `stddev` table, Workload G scaling chart, Paper Mode, CSV/Markdown/LaTeX exports, and winner badges.
- **Health Checks:** Searchable/filterable (`All`, `Healthy`, `Attention`) Nagios-style checks.
- **Cache & Runtime:** Live telemetry for all 5 cache layers (`64 B` locality, Rust `250 ms` TTL cache, HTTP `ETag`/`304`, Docker RAM `tmpfs`, hardware `perf`), Host RAM, Docker cgroup v2 usage, and **Clear caches** button.

---

## 10. Understanding Metrics & Reproducing Paper Results

| Metric | Meaning | Healthy Target |
| :--- | :--- | :--- |
| `arenix_median_ns` | Median ns per allocation operation (1 warmup + `R` reps). | Lower is faster. |
| `speedup_vs_pmr` | `pmr_median_ns / arenix_median_ns` (`> 1.0x` means Arenix wins). | Depends on workload. |
| `speedup_vs_malloc` | `malloc_median_ns / arenix_median_ns`. | Typically `6x–27x`. |
| `utilization_pct` | `used_bytes / total_capacity * 100`. | `>= 50%` (geometric growth leaves headroom). |
| `padding_pct` | `alignment_padding / used_bytes * 100`. | `< 5%` (group similarly aligned types to lower it). |
| `growth_events` | Number of extra blocks allocated after `head_`. | `0` in steady state when sized near `peak_bytes`. |
| `perf` status | Grouped `PERF_FORMAT_GROUP` counters (`cycles`, `instructions`/IPC, `L1d`, `LLC`, `branch`, `dTLB`). | `available` (`perf_event_paranoid <= 2` or `CAP_PERFMON`/`CAP_SYS_ADMIN`/root); `restricted` otherwise. *(Note: Linux sysctl resets to `4` on reboot unless persisted via `/etc/sysctl.d/`.)* |

### Exact Reproduction Commands (Used in `docs/benchmarks.md`)

```bash
# Default full-telemetry build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/arenix-bench --workload all --iters 50000 --reps 7 --table --explain

# Zero-overhead fast-path build
cmake -S . -B build-fast -DCMAKE_BUILD_TYPE=Release -DARENIX_MINIMAL_STATS=ON
cmake --build build-fast -j"$(nproc)"
./build-fast/arenix-bench --workload all --iters 50000 --reps 7 --table --explain
```

---

## 11. Troubleshooting & Common Errors

| Error / Symptom | Cause | Fix |
| :--- | :--- | :--- |
| `Invalid --allocs / --iters / --reps / --capacity` (exit `2`) | Non-numeric, negative, or out-of-range integer passed. | Pass a positive integer inside the documented range (run `--help`). |
| `Invalid workload` / `Invalid policy` (exit `2`) | Unsupported flag value. | Use `arenix-stat --help` or `arenix-bench --help` for exact allowed names. |
| `Failed to load snapshot: ...` (exit `1`) | File does not exist, contains `..`, or points to a directory. | Pass a regular `.json` file path inside `/tmp/arenix-<uid>/`. |
| Browser shows lock screen (`401 Unauthorized`) | Container restarted and rotated its 256-bit random token. | Run `docker logs arenix-studio \| grep "Open locally:"` and open the new URL. |
| Stale dashboard UI after rebuilding | Old browser tab cached assets prior to `no-cache` fix. | Press `Ctrl+Shift+R` (hard reload) once. |
| `arenix.perf.counters` shows `Restricted` | Host Linux kernel sets `perf_event_paranoid=4` (resets on reboot). | Expected for unprivileged containers/users; hardware counters require `CAP_PERFMON`, root, or `sudo sysctl kernel.perf_event_paranoid=2`. |
| `docker compose up` permission error on `/tmp/arenix-<uid>` | Directory owned by a different UID or missing. | Run `mkdir -p /tmp/arenix-$(id -u) && chmod 0700 /tmp/arenix-$(id -u)` and pass `ARENIX_UID=$(id -u) ARENIX_GID=$(id -g)`. |
| `Region::allocate()` returns `nullptr` | `size == 0`, non-power-of-two `alignment`, `size_t` overflow, or `GrowthPolicy::None` exhausted. | Verify `size > 0`, `alignment` is `1, 2, 4, 8, 16, 32, 64...`, and check `region.stats().failed_allocations`. |
| `Region::rollback()` returns `false` | Checkpoint belongs to a different `Region`, was invalidated by `reset()`, or was superseded by an earlier rollback. | Keep checkpoints strictly LIFO and never reuse them across `reset()`. |
