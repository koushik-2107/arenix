# Arenix — Complete Solution Architecture, File Reference & Extension Roadmap

> **Document scope:** End-to-end engineering reference verified directly against the Arenix workspace on disk (`arenix v1.0.0`, `/home/koushik_2109/Applications/arenix`). Covers how the toolkit is built, every technology used, what happens inside the browser console (`arenix-studio`), security and operational constraints, verified metrics, the complete folder/file inventory with contents, and concrete advanced improvements discovered by auditing the source code.

---

## Table of Contents

1. [What Arenix Solves & How the Toolkit Is Built](#1-what-arenix-solves--how-the-toolkit-is-built)
2. [Technologies, Languages, Compilers & Dependencies](#2-technologies-languages-compilers--dependencies)
3. [How the Web Browser Console (`arenix-studio`) Works](#3-how-the-web-browser-console-arenix-studio-works)
4. [Constraints, Security Controls, Non-Goals & Observed Drift](#4-constraints-security-controls-non-goals--observed-drift)
5. [Verified Metrics & Artifact Footprint](#5-verified-metrics--artifact-footprint)
6. [Complete Folder Structure & File-by-File Inventory](#6-complete-folder-structure--file-by-file-inventory)
7. [Advanced Extending Features (Source-Grounded Audit)](#7-advanced-extending-features-source-grounded-audit)
8. [Verification & Reproduction Commands](#8-verification--reproduction-commands)

---

## 1. What Arenix Solves & How the Toolkit Is Built

General-purpose allocators (`glibc malloc`/`free`) optimize for arbitrary object lifetimes at the cost of per-object metadata headers, free-list/bin lookups, fragmentation, and cross-thread contention. **Arenix** solves the **grouped-lifetime** allocation case (compiler AST passes, parser scratch pads, game frames, HTTP/RPC request arenas, query batches, backtracking search) by placing related objects contiguously inside `64 B` cache-line-aligned backing slabs behind an inline bump pointer and reclaiming everything in one `reset()` or `rollback()`.

### Architectural Layers (Strict Separation)

```text
  ┌─────────────────────────────────────────────────────────────────────┐
  │ Browser UI: React 19 + Vite 6 + Tailwind CSS v4 (studio/frontend/)  │
  │   Embedded into Rust binary via include_str! (0 external CDNs)      │
  └───────────────────────────────▲─────────────────────────────────────┘
                                  │ HTTP / SSE (127.0.0.1:7878, 256-bit token)
  ┌───────────────────────────────┴─────────────────────────────────────┐
  │ Monitor Server: Zero-Dep Rust std (studio/src/)                     │
  │   Loopback bind, Host/Origin/CSP guards, 250 ms TTL + ETag/304,     │
  │   multi-line SSE /api/stream, tmpfs bench cache, CSV/MD/LaTeX export│
  └──────▲──────────────────────────────────────────────────▲───────────┘
         │ private 0600 atomic JSON                         │ allowlisted subprocess
         │ (/tmp/arenix-<uid>/*.json)                       │ (Command::new, no shell)
  ┌──────┴──────────────┐  ┌──────────────────────────┐  ┌──┴──────────┐
  │ telemetry.hpp/.cpp  │  │ CLI: arenix-stat         │  │ arenix-bench│
  │ (0700 dir, O_NOFOLLOW│  │ (nvidia-smi-style view, │  │ (Workloads  │
  │  + temp rename)     │  │  --watch, --explain)     │  │  A–G, JSON) │
  └──────▲──────────────┘  └─────────────▲────────────┘  └──▲──────────┘
         └───────────────────────────────┴──────────────────┘
                                         │
  ┌──────────────────────────────────────┴──────────────────────────────┐
  │ Core Library: arenix_core (C++20, zero runtime deps)                │
  │   Region (cache-line-0 cur_/end_, O(1) rollback, CheckpointGuard)   │
  │   ThreadLocalRegion (alignas(64)) · RegionResource (std::pmr)       │
  │   PerfCounterGroup (Linux perf_event_open) · Optional THP / Poison  │
  └──────────────────────────────────────▲──────────────────────────────┘
                                         │ extern "C" opaque handles
  ┌──────────────────────────────────────┴──────────────────────────────┐
  │ C11 ABI (arenix_c.h / arenix_c.cpp)                                 │
  │   Consumers: C11 · Python ctypes · Rust arenix-sys (!Send, !Sync)   │
  └─────────────────────────────────────────────────────────────────────┘
```

### How It Is Built (4-Stage Pipeline)

1. **Frontend build (`studio/frontend/` → `studio/dist/`):** `npm run build` runs Vite 6 + `@vitejs/plugin-react` + `@tailwindcss/vite` to emit deterministic unhashed files (`index.html`, `assets/app.css`, `assets/app.js`, `assetsInlineLimit: 0`) so Rust `include_str!` embeds them directly.
2. **C++20 build (`CMakeLists.txt` → `build/`):** Builds static `libarenix_core.a` (and optional `libarenix_core.so` when `-DARENIX_BUILD_SHARED=ON`), `arenix-stat`, `arenix-bench`, `arenix_basic_example`, and `arenix_tests`. Auto-detects optional `mimalloc` / `jemalloc` baselines via `PkgConfig`, exports `arenix::arenix_core`, `arenixConfig.cmake`, `arenixConfigVersion.cmake`, and `arenix.pc`.
3. **Rust build (`studio/` → `studio/target/release/arenix-studio`):** Compiles a zero-dependency Rust `std` binary (`opt-level = 3`, `lto = true`, `strip = true`) with the frontend baked in.
4. **Hardened Docker image (`Dockerfile` + `docker-compose.yml`):** 4 stages (`node:22-bookworm-slim` → `debian:bookworm-slim` C++ builder + `ctest` → `rust:1-bookworm` + `cargo test --locked` → non-root UID `1000` `debian:bookworm-slim` runtime containing only compiled binaries, no compilers or source).

### Core Allocator Mechanics (`include/arenix/region.hpp`, `src/region.cpp`)

- **Cache-line-0 inline fields:** `cur_`, `end_`, `head_`, `current_`, `base_used_`, and `base_padding_` sit at the start of `Region`. When `current_` is null or holds a used oversized block, `set_current()` sets `end_ = cur_`, so any valid `size != 0` request falls straight into `allocate_slow()` with **no null check and no `!is_oversized` branch** on the fast path.
- **Overflow-safe inline alignment:** `cur <= SIZE_MAX - (alignment - 1)`, bitwise power-of-two mask `(cur + mask) & ~mask`, and subtraction bounds check `aligned <= end && size <= end - aligned`.
- **Pointer-stable growth:** `GrowthPolicy::{None, Fixed, Geometric2x}` chains new `64 B`-aligned `Block` slabs via `::operator new(aligned_cap, std::align_val_t{64}, std::nothrow)` — never `realloc`s existing memory.
- **Oversized isolation:** Requests larger than `next_regular` get dedicated `is_oversized = true` slabs without inflating `last_regular_capacity_`. On reuse after `reset()`, small regular requests skip retained oversized slabs.
- **LIFO checkpoints & RAII:** `Checkpoint` stores `(owner, block, offset, used_bytes, alignment_padding, reset_epoch)`. `rollback()` uses an **`O(1)` fast path** when `cp.block == current_`. `CheckpointGuard` automatically rolls back on scope exit unless `.dismiss()`/`.commit()` is called.
- **Opt-in CMake flags:**
  - `ARENIX_MINIMAL_STATS=ON`: Strips per-allocation request/padding/event-ring updates from the hot path; derives `used_bytes`, `remaining_bytes`, and `peak_bytes` lazily in `stats()`, `checkpoint()`, and `reset()`.
  - `ARENIX_ENABLE_HUGEPAGES=ON`: Allocates slabs `>= 2 MiB` via `2 MiB`-aligned Linux `mmap()` with `madvise(..., MADV_HUGEPAGE)` and supports `release_unused_pages()` (`MADV_DONTNEED`).
  - `ARENIX_DEBUG_POISON=ON`: Fills fresh slabs with `0xAA` and reclaimed bytes (`reset()`/`rollback()`) with `0xDD`.
  - `ARENIX_DEBUG_GUARD_PAGES=ON`: Backs slabs with `mmap()` + trailing `PROT_NONE` guard page on Linux so 1-byte overflows trap immediately with `SIGSEGV`.
  - `ARENIX_ENABLE_SANITIZERS=ON`: Adds `-fsanitize=address,undefined -fno-omit-frame-pointer` to both static and shared libraries, tools, and tests.
  - `ARENIX_BUILD_SHARED=ON`: Builds `libarenix_core.so.1` for Python `ctypes` and dynamic FFI consumers.
  - Generated `arenix/build_config.hpp` (`cmake/build_config.hpp.in`) records the active flags as the single source of truth for downstream consumers.

---

## 2. Technologies, Languages, Compilers & Dependencies

| Layer | Technology / Tool | Verified Version / Config | External Runtime Dependencies |
| :--- | :--- | :--- | :--- |
| **Core Library & Tools** | C++20 (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion`) | GCC `13.3.0`, Clang `18.1.3`, CMake `>= 3.20` (`3.28.3` host) | **Zero** (POSIX headers on Linux for telemetry/perf; `Threads` for bench/tests) |
| **FFI Boundary** | C11 (`extern "C"` opaque handles) | `include/arenix/arenix_c.h` | **Zero** |
| **Python Binding** | Python 3 `ctypes` | `bindings/python/arenix.py` | **Zero** (stdlib `ctypes`, `os`, `pathlib`) |
| **Rust FFI Binding** | Rust Edition 2021 (`arenix-sys`) | `bindings/rust/Cargo.toml` | **Zero** crates (`[dependencies]` empty) |
| **Monitor Server** | Rust Edition 2021 (`arenix-studio`) | `studio/Cargo.toml` (`lto = true`, `strip = true`) | **Zero** crates (`[dependencies]` empty; pure `std`) |
| **Web Frontend** | React `19.0.0`, React DOM `19.0.0`, Vite `6.0.7`, Tailwind CSS `4.0.0`, `@tailwindcss/vite` `4.0.0`, `lucide-react` `0.469.0` | `studio/frontend/package.json` | Bundled offline into `app.js` / `app.css`; **zero CDNs, zero external fonts** |
| **Container Runtime** | Multi-stage Docker + Compose (`cgroup v2` + `tmpfs`) | `node:22-bookworm-slim`, `debian:bookworm-slim`, `rust:1-bookworm` | Non-root UID/GID `1000`, `read_only: true`, `cap_drop: [ALL]` |
| **CI/CD** | GitHub Actions (`.github/workflows/ci.yml`) | `5` `ubuntu-latest` jobs (`workflow_dispatch`, concurrency cancel-in-progress) | Standard GitHub Actions runners |
| **Research Paper** | TeX Live `IEEEtran` (`conference`) + `IEEEtran.bst` 1.14 + Python `Pillow` / `numpy` | `research/paper.tex`, `research/generate_figures.py` | Compile-time only |

---

## 3. How the Web Browser Console (`arenix-studio`) Works

### 3.1 Startup & Authentication Flow

1. `arenix-studio` parses `--bind` (validated strictly via `validate_loopback_ip()`), `--port` (default `7878`), `--auto-demo`, `--bench-bin`, and `--stat-bin`.
2. Generates a **256-bit random session token** (64 hex chars) from `/dev/urandom` and prints `http://127.0.0.1:7878/?token=<hex>`.
3. Ensures `/tmp/arenix-<uid>` is a regular directory owned by the current UID (not a symlink). Picks `/tmp/arenix-cache` (`tmpfs`) if present, otherwise falls back to `/tmp/arenix-<uid>/cache`, and pre-warms `latest_bench` from the newest valid `bench_*.json`.
4. If `--auto-demo` is set, spawns `arenix-stat --watch --quiet --exit-with-parent ... --publish /tmp/arenix-<uid>/live_session.json`.
5. Opens `TcpListener` on loopback, sets `TCP_NODELAY` on every accepted socket, and spawns a worker thread per connection.
6. **Lock screen & token exchange:** Unauthenticated `GET /` returns `401` with `LOCK_HTML` (styled by embedded `app.css`). Opening `GET /?token=<hex>` (or submitting `POST /auth`) verifies with constant-time `ct_eq()`, sets `Set-Cookie: arenix_session=<hex>; HttpOnly; SameSite=Strict; Path=/`, and `302`-redirects to `/` so the token is removed from the address bar.

### 3.2 HTTP Routes & What Each Endpoint Does

| Method & Path | Auth | Behavior |
| :--- | :---: | :--- |
| `GET /assets/app.css`, `/styles.css` | Public (no secrets) | Serves embedded Tailwind CSS with FNV-1a `ETag` + `Cache-Control: public, no-cache` + `304`. |
| `GET /favicon.ico` | Public | Serves embedded `AX` SVG (`image/svg+xml`, `ETag`, `max-age=3600`). |
| `GET /?token=<hex>`, `POST /auth` | Token exchange | Sets `HttpOnly; SameSite=Strict` cookie and redirects `302 -> /`. |
| `GET /` | Session | Serves `studio/dist/index.html` (which loads `/assets/app.css` and `/assets/app.js`). |
| `GET /assets/app.js`, `/app.js` | Session | Serves embedded React bundle with `ETag` + `private, no-cache` + `304` (prevents stale JS on rebuilds). |
| `GET /api/health` | Session | Minimal `{status, bind, live_session}` JSON. |
| `GET /api/status` | Session | Aggregates `/proc/meminfo`, cgroup v2 (`memory.*`), `/proc/mounts` (`tmpfs`), `perf_event_paranoid`, private JSON snapshots, Nagios-style health checks, cache stats, and latest benchmark JSON. Uses **`250 ms` TTL `StatusCache`**, FNV-1a `ETag`, `304 Not Modified`, `X-Arenix-Cache: HIT|MISS`, and `Server-Timing`. |
| `GET /api/stream` | Session | Authenticated **Server-Sent Events** (`text/event-stream`, max `8` clients, `503` beyond limit). Pushes `event: status` every `1 s` using **multi-line `data: ` framing** (so pretty-printed JSON never truncates in `EventSource`), with `: keepalive` comments every `10 s`. |
| `GET /api/telemetry` | Session | Returns all valid private JSON snapshots in `/tmp/arenix-<uid>`. |
| `POST /api/bench/run` | Session + CSRF | Allowlists `workload` (`all\|a..g`), `policy` (`none\|fixed\|geometric2x`), clamps `iters` (`1k–500k`), `reps` (`1–10`), `capacity` (`1 KiB–64 MiB`). Checks RAM `tmpfs` cache (`bench_v2_*.json`); on miss runs `arenix-bench --json` with a mutex (returns `409` if already running) and atomically caches the JSON. |
| `POST /api/bench/export` | Session + CSRF | Converts `latest_bench` into downloadable `csv`, `markdown`, or `latex` (`booktabs`) tables (`Content-Disposition: attachment`). |
| `POST /api/session/start` | Session + CSRF | Allowlists `workload` (`mixed\|a`), `policy`, clamps `allocs` (`1k–500k`), `capacity` (`1 KiB–16 MiB`), `interval_ms` (`250–5000`); kills any old child and spawns `arenix-stat --watch --quiet --exit-with-parent`. |
| `POST /api/session/stop` | Session + CSRF | Kills and reaps the supervised `arenix-stat` child and invalidates `status_cache`. |
| `POST /api/cache/clear` | Session + CSRF | Invalidates `status_cache` and removes safe `bench_*.json` files from `/tmp/arenix-cache`. |
| `GET /api/report` | Session | Downloads full current status JSON as `arenix-report.json`. |
| `POST /logout` | Session + CSRF | Clears cookie (`Max-Age=0`) and redirects `302 -> /`. |

### 3.3 Five Caching & Locality Layers

1. **C++20 `64 B`-aligned arena locality:** Keeps related objects in adjacent L1/L2 cache lines.
2. **Rust `250 ms` TTL `StatusCache`:** Serves repeated `/api/status` calls from RAM (`X-Arenix-Cache: HIT`).
3. **HTTP FNV-1a `ETag` + `304 Not Modified`:** Empty-body validation for `/api/status`, `/assets/app.js`, `/assets/app.css`, and `/favicon.ico`.
4. **Docker RAM `tmpfs` benchmark cache:** `/tmp/arenix-cache` (`128 MiB`, `noexec,nosuid`) stores `bench_v2_*.json` across runs (`TMPFS-HIT` vs `TMPFS-MISS`).
5. **Hardware `perf_event_open` layer:** Optional L1d/LLC/branch miss counter read (honestly reports `restricted` when `perf_event_paranoid >= 3` without `CAP_PERFMON`).

### 3.4 What Happens Inside the React Frontend (`studio/frontend/src/`)

- **Initial boot & stream lifecycle (`App.jsx`):** Calls `poll(true)` immediately (cold-load skeletons show until first data arrives), then opens `new EventSource('/api/stream')` for live `1 s` pushes (`● SSE` pill). On `onerror`, closes SSE and automatically falls back to `setInterval` polling (`● Poll`) paused whenever `document.visibilityState !== 'visible'`.
- **Theme & styling (`index.css`):** CSS custom properties define Apple HIG-inspired neutral elevation Light (`#f5f5f7`/`#ffffff`, `#0071e3` accent) and Dark (`#0a0a0c`/`#141416`, `#0a84ff` accent) palettes via Tailwind v4 `@custom-variant dark`, with frosted translucent toolbar glass (`backdrop-filter: saturate(180%) blur(20px)`), optical bevel rims, and WCAG 2.2 AA contrast (`>= 4.72:1` light, `>= 5.80:1` dark across all ink tokens) and target sizes (`>= 28px`). Respects `prefers-reduced-motion`, `:focus-visible` outlines, skip link (`.skip-link`), `prefers-color-scheme` default, slab growth/rollback flash animation (`.tw-flash`), and `.no-scrollbar` mobile tab strips.
- **5 Views:**
  1. **Overview:** KPI cards with `MiniSpark` sparklines, `SmoothAreaChart` live utilization/latency trends, compact Health summary, and tactical console preview (`buildConsoleText()`).
  2. **Memory Map:** Interactive `64 B` slab visualizer (`B0..Bn`, oversized badge, padding amber slice, free tail), click-to-inspect slab details, monospace `arenix-stat` readout, and 32-entry lifecycle event ring.
  3. **Benchmarks:** Live Workloads A–G runner (`ModernBarChart` + `ScalingChart`), `p50/p95/p99` readout strip, **Paper Mode** toggle comparing `PAPER_REFERENCE` verified values (`Default` vs `MinimalStats` vs `std::pmr` vs `malloc`), and one-click CSV / Markdown / LaTeX copy & download.
  4. **Health Checks:** Nagios-style table (`OK`, `WARNING`, `CRITICAL`, `UNKNOWN`) with search box and status filter pills (`studio.security.loopback`, `host.linux.memory`, `docker.cgroup.memory`, `docker.tmpfs.cache`, `arenix.perf.counters`, `arenix.region.*`, `arenix.bench.*`).
  5. **Cache & Runtime:** TTL cache hit rate, `304` count, `tmpfs` file/byte usage, **Clear Cache** button, Docker cgroup v2 anon vs page-cache vs swap breakdown, host RAM/swap, `perf` status, and security posture summary.
- **Global Command Palette (`CommandPalette.jsx`):** `Ctrl+K` / `Cmd+K` Spotlight-style frosted dialog with keyboard navigation (`↑`/`↓`/`Enter`/`Esc`), `Tab` wrap, focus restoration on close, and all 12 actions (view jumps, run benchmark, pause/resume live capture, theme toggle, CSV/MD/LaTeX exports, clear caches) visible at once inside `max-h-[540px] no-scrollbar`.

---

## 4. Constraints, Security Controls, Non-Goals & Observed Drift

### 4.1 Security Controls (Defense-in-Depth)

| Threat | Mitigation in Code | Verified By |
| :--- | :--- | :--- |
| External LAN/WAN exposure | `validate_loopback_ip()` rejects non-loopback IPs; Compose uses `network_mode: "host"` bound to `127.0.0.1:7878` | `rejects_non_loopback_bind` |
| Unauthorized local callers | 256-bit `/dev/urandom` token, constant-time `ct_eq()`, default-deny on `/api/*`, `/api/stream`, `/assets/app.js` | `http_security_negative_and_positive_flow` |
| Token in browser history | `GET /?token=` exchanges for `HttpOnly; SameSite=Strict; Path=/` cookie and `302`-redirects to `/` | `http_security_negative_and_positive_flow` |
| DNS rebinding / CSRF | Strict `Host` allowlist + `Origin` + `Sec-Fetch-Site` checks on all `POST` endpoints | `host_and_origin_guards` |
| XSS / CDN data leak | Zero external assets/CDNs/inline scripts; strict `CSP: default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; font-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'` | Response header test |
| Shell / arg injection | Zero shell execution; `Command::new().args(...)` with strict allowlists (`all\|a..g`, `none\|fixed\|geometric2x`, `mixed\|a`) and clamped integers | `allowlists_and_filename_checks` |
| Symlink / traversal / multi-user | C++ `telemetry.cpp`: `0700` dir, `0600` files, `lstat`, rejects `..`/symlinks/dirs, `O_NOFOLLOW` + atomic temp `rename()`. Rust `monitor.rs`: owner UID check, non-symlink, `O_NOFOLLOW`, `<= 512 KiB` | `test_telemetry_and_security` |
| Container escape / `/dev/mem` | Non-root `1000:1000`, `read_only: true`, `cap_drop: [ALL]`, `no-new-privileges:true`, no `--privileged`, no `/dev/mem`; tool profiles use `network_mode: "none"` | `Dockerfile`, `docker-compose.yml` |
| Slowloris / large payloads / SSE flood | 5 s socket timeouts, max `64` headers, `8 KiB` header line, `64 KiB` body, benchmark mutex, `MAX_SSE_CLIENTS = 8` | `studio/src/http.rs`, `main.rs` |

### 4.2 Functional Constraints & Non-Goals

- **Grouped lifetimes only:** `Region` does **not** track or invoke C++ destructors on `reset()` or `rollback()`, and is **not** a drop-in replacement for `malloc`/`jemalloc`/`mimalloc` when arbitrary individual `free()` is required.
- **Single-threaded `Region`:** `Region` has zero locks/atomics; multi-threaded callers must use `ThreadLocalRegion` (or separate `Region` instances per thread). Rust wrapper enforces `!Send`, `!Sync`.
- **LIFO checkpoints:** Checkpoints are invalidated by `reset()` or rolling back to an earlier checkpoint.
- **Plain HTTP on loopback:** No TLS on `127.0.0.1` (single-user local tool; never port-forward or tunnel to untrusted networks).
- **Linux-focused host telemetry:** `arenix_core` is portable C++20/C11, while `perf.cpp`, `telemetry.cpp` (POSIX), and `os_mem.rs` implement Linux (`/proc`, `/sys/fs/cgroup`) with macOS/Windows stubs in `os_mem.rs`.
- **Build-flag consistency (resolved in Phase 1):** Generated `arenix/build_config.hpp` now guarantees downstream consumers match `ARENIX_MINIMAL_STATS`, `ARENIX_ENABLE_HUGEPAGES`, `ARENIX_DEBUG_POISON`, and `ARENIX_DEBUG_GUARD_PAGES`.
- **Residual host restrictions:** Linux resets `perf_event_paranoid` to `4` on reboot (`sudo sysctl kernel.perf_event_paranoid=2` or `CAP_PERFMON` unlocks grouped `IPC`/`dTLB` counters). `jemalloc 5.3.0` is installed (benchmarked via `LD_PRELOAD`); `mimalloc` remains absent (auto-skipped).

### 4.3 Minor Documentation / Repo Drift Status

1. ~~`docs/architecture.md`~~ — **Fixed in Phase 1** (synced to React 19 + Tailwind CSS v4, `allocator.hpp`, `build_config.hpp`, ADR-08, and v1.1/Phase 1 numbers).
2. ~~`docs/security.md`~~ — **Fixed in Phase 1** (synced `all|a..g`, `/api/stream`, `/api/bench/export`, `/api/cache/clear`, `ARENIX_DEBUG_GUARD_PAGES`, and `build_config.hpp`).
3. ~~`studio/frontend/src/App.jsx`~~ — **Fixed in Phase 3** (default `reps` updated to `'7'` matching `docs/benchmarks.md` and `research/paper.tex`).
4. ~~`docs/images/dashboard-benchmarks-dark.png`~~ — **Fixed** (recaptured live at `1425×1920` showing green `● SSE` pill, `7 reps`, WL A–F + Workload G charts, `0` console errors, copied into `research/figures/studio_benchmarks_dark.png`, `.playwright-mcp/` cleaned).
5. ~~`studio/src/main.rs` LaTeX export~~ — **Fixed in Phase 3** (`export_benchmark()` now emits the Workload G `booktabs` scaling table when present).

---

## 5. Verified Metrics & Artifact Footprint

### 5.1 Host & Test Protocol

- **CPU:** 13th Gen Intel Core i7-13620H (10 cores / 16 threads, hybrid 6P + 4E)
- **Cache Hierarchy (`lscpu`):** L1d `416 KiB` (10×), L1i `448 KiB` (10×), L2 `9.5 MiB` (7×), L3 `24 MiB` (1×)
- **OS & Compiler:** Ubuntu 24.04.5 LTS, Linux `6.8.0-138-generic x86_64`, GCC `13.3.0` (`-std=c++20`, `Release`); cross-compiler verified on Clang `18.1.3`
- **Protocol:** `1` warmup + `7` measured reps (`iters=50,000`, `capacity=65,536 B`, `policy=geometric2x`), median `ns/op` with `asm volatile("" : : "r,m"(p) : "memory")` barriers.
- **Conservative Workload E:** Heap-backed `arenix::Region::checkpoint()`/`rollback()` is measured against a *stack-backed* `512 B` `std::pmr::monotonic_buffer_resource`.

### 5.2 Incremental Ablation — Workloads A–F (`docs/benchmarks.md`)

**Default Telemetry Mode (Full Live Stats & Event Ring):**

| ID | Workload | Before (ns) | After (ns) | Delta | `std::pmr` | `malloc+free` | vs `pmr` | vs `malloc` | Peak / Pad |
| :- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| A | Allocation Heavy (32 B) | `2.79` | `1.69` | `-39.4%` | `3.76` | `27.84` | `2.22x` | `16.4x` | `1.5 MiB / 0.0%` |
| B | Short-Lived Objects | `4.01` | `1.68` | `-58.1%` | `1.57` | `10.12` | `0.93x` | `6.0x` | `156.2 KiB / 0.0%` |
| C | Mixed-Size & Alignment | `5.52` | `2.38` | `-56.9%` | `7.97` | `31.14` | `3.35x` | `13.1x` | `2.5 MiB / 2.5%` |
| D | Bulk Reset | `1.94` | `1.68` | `-13.4%` | `1.58` | `10.08` | `0.94x` | `6.0x` | `156.2 KiB / 0.0%` |
| E | Checkpoint & Rollback | `3.30` | `2.99` | `-9.4%` | `2.57` | `9.10` | `0.86x` | `3.0x` | `390.8 KiB / 0.0%` |
| F | Capacity Growth (4 KiB) | `3.12` | `2.47` | `-20.8%` | `7.89` | `30.09` | `3.19x` | `12.2x` | `2.5 MiB / 2.5%` (`9x` growth) |

**Zero-Overhead Fast Path (`ARENIX_MINIMAL_STATS=ON` — 6/6 Sweep vs `std::pmr`):**

| ID | Workload | Before (ns) | After (ns) | Delta | `std::pmr` | `malloc+free` | vs `pmr` | vs `malloc` | `reset()` (ns) |
| :- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A | Allocation Heavy | `2.27` | **`0.97`** | `-57.3%` | `3.59` | `26.04` | **`3.70x`** | **`26.9x`** | `54.0` (1 blk) |
| B | Short-Lived Objects | `1.74` | **`0.60`** | `-65.5%` | `1.56` | `10.12` | **`2.60x`** | **`16.9x`** | `19.1` (1 blk) |
| C | Mixed-Size & Alignment | `2.45` | **`1.62`** | `-33.9%` | `7.88` | `30.71` | **`4.86x`** | **`18.9x`** | `20.0` (1 blk) |
| D | Bulk Reset | `1.66` | **`0.60`** | `-63.9%` | `1.57` | `10.05` | **`2.62x`** | **`16.8x`** | `19.1` (1 blk) |
| E | Checkpoint & Rollback | `2.71` | **`1.39`** | `-48.7%` | `2.43` | `9.29` | **`1.75x`** | **`6.7x`** | `30.0` (1 blk) |
| F | Capacity Growth | `2.65` | **`1.80`** | `-32.1%` | `8.05` | `30.15` | **`4.47x`** | **`16.8x`** | `47.0` (10 blks) |

### 5.3 Workload G — Multi-Core Scaling (`ThreadLocalRegion`, `50,000` ops/thread)

| Threads | Arenix Minimal (`M/s`) | Eff. | Arenix Default (`M/s`) | `malloc` (`M/s`) | Speedup (Min vs `malloc`) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| `1` | `655.3` | `100.0%` | `391.2` | `23.5` | `27.9x` |
| `2` | **`1,589.2`** | `121.3%` | `662.3` | `30.3` | **`52.5x`** |
| `4` | **`3,301.1`** | `125.9%` | `1,279.4` | `86.5` | `38.1x` |
| `8` | **`3,658.5`** | `69.8%` | `750.5` | `75.0` | **`48.8x`** |

*(Efficiency `>100%` at `2T`/`4T` reflects hybrid Intel P/E-core turbo frequency ramping vs `1T`; reported raw.)*

### 5.4 Verified Artifact Sizes & Runtime Limits

| Artifact / Limit | Verified Value |
| :--- | :--- |
| `build/libarenix_core.a` | `77,236 B` (~75 KiB) |
| `build/arenix-stat` / `arenix-bench` / `arenix_basic_example` / `arenix_tests` | `129,504 B` / `111,816 B` / `55,648 B` / `117,312 B` |
| `studio/target/release/arenix-studio` | `905,608 B` (~884 KiB, includes embedded UI) |
| `studio/dist/index.html` / `app.css` / `app.js` | `464 B` / `33,360 B` / `304,879 B` |
| Docker cgroup v2 limits | `512 MiB` RAM (`mem_limit: 512m`), `1 GiB` RAM+swap (`memswap_limit: 1g`), `2.0` CPUs |
| Docker RAM `tmpfs` cache | `/tmp/arenix-cache`, `128 MiB`, `noexec,nosuid`, mode `0700` |
| Directory disk usage | `build/` `1.8M`, `build-san/` `18M`, `studio/target/` `24M`, `studio/frontend/node_modules/` `105M`, `docs/` `2.4M`, `research/` `6.2M` |
| Automated checks | `11` CTest checks (`19` test groups in `region_test.cpp`) across `8` build modes (`build`, `build-fast`, `build-san`, `build-clang` re-verified warning-free with `SIZE_MAX` C-ABI check) · `8` Rust tests (`cargo test --locked`) · Python `ctypes` & Rust `arenix-sys` FFI smoke · Docker multi-stage build |
| `research/paper.pdf` | `6` balanced IEEE conference pages (`IEEEtran`), `3.2 MB`, `0` warnings / `0` errors |

---

## 6. Complete Folder Structure & File-by-File Inventory

### 6.1 Root Directory Tree

```text
arenix/
├── .agents/
│   ├── rules/core.md
│   └── skills/{engineering,git}/SKILL.md
├── .github/workflows/ci.yml
├── benchmarks/arenix_bench.cpp
├── bindings/
│   ├── python/arenix.py
│   └── rust/{Cargo.toml,src/lib.rs,examples/smoke.rs}
├── cli/arenix_stat.cpp
├── cmake/{arenix.pc.in,arenixConfig.cmake.in,build_config.hpp.in}
├── docs/{architecture.md,benchmarks.md,security.md,USER_MANUAL.md,images/*.png}
├── examples/basic_usage.cpp
├── include/arenix/{allocator.hpp,arenix_c.h,perf.hpp,pmr.hpp,region.hpp,telemetry.hpp,thread_local.hpp}
├── research/{paper.tex,paper.pdf,paper.md,references.bib,generate_figures.py,figures/*.png}
├── scripts/{run_demo.sh,run_docker.sh,run_studio.sh,verify_package.sh}
├── src/{arenix_c.cpp,perf.cpp,region.cpp,telemetry.cpp}
├── studio/
│   ├── Cargo.{toml,lock}
│   ├── src/{http.rs,json.rs,main.rs,monitor.rs,os_mem.rs,security.rs}
│   ├── dist/{index.html,assets/{app.css,app.js}}
│   └── frontend/{index.html,package.json,package-lock.json,vite.config.js,src/...}
├── tests/region_test.cpp
├── CMakeLists.txt, Dockerfile, docker-compose.yml, .dockerignore, .gitignore
└── PRD.md, problem_statement.md, requirements.md, workflow.md, README.md, SOLUTION.md, start-arenix.sh
```

### 6.2 Every File & What Is Inside It

#### Root Configuration, Specs & Documentation
| File | Lines | Contents |
| :--- | ---: | :--- |
| `CMakeLists.txt` | 224 | C++20 build defining `arenix_core` (+ optional `arenix_core_shared`), `arenix::arenix_core` alias, generated `arenix/build_config.hpp`, compile flags (`ARENIX_ENABLE_SANITIZERS` on static & shared, `ARENIX_MINIMAL_STATS`, `ARENIX_ENABLE_HUGEPAGES`, `ARENIX_DEBUG_POISON`, `ARENIX_DEBUG_GUARD_PAGES`, `ARENIX_BUILD_SHARED`, `ARENIX_BUILD_TESTS`, `ARENIX_BUILD_TOOLS`), optional `mimalloc`/`jemalloc` `PkgConfig` detection (notes clean `LD_PRELOAD` invocation for Ubuntu `libjemalloc.so.2`), `11` CTest checks, install/export rules, `arenixConfig*.cmake`, and `arenix.pc`. |
| `Dockerfile` | 69 | 4-stage hardened build (`node:22-bookworm-slim` frontend → `debian:bookworm-slim` C++ + `ctest` → `rust:1-bookworm` + `cargo test --locked` → non-root UID `1000` runtime with `HEALTHCHECK` and `STOPSIGNAL SIGTERM`). |
| `docker-compose.yml` | 69 | Defines `arenix-studio` (`network_mode: "host"`, `512m` RAM, `1g` swap, `2.0` CPUs, `read_only: true`, `cap_drop: [ALL]`, `no-new-privileges`, `128m` `tmpfs`, telemetry bind mount) plus `tools` profile services `arenix-bench` and `arenix-stat` (`network_mode: "none"`). |
| `.gitignore` | 20 | Ignores `build/`, `build-*/`, `studio/target/`, `bindings/rust/target/`, `studio/frontend/node_modules/`, `studio/dist/`, `.playwright-mcp/`, `research/*.{aux,bbl,blg,log,out}`, `*.tmp.*`, editor files. |
| `.dockerignore` | 13 | Excludes build artifacts, `.git/`, `.agents/`, `docs/`, `scripts/`, `*.md`, temp files from Docker build context. |
| `problem_statement.md` | 81 | Original project problem statement defining cache-aware region allocation scope. |
| `requirements.md` | 302 | Functional (`FR-01`–`FR-15`) and non-functional (`NFR-*`) software requirements specification (SRS). |
| `PRD.md` | 431 | Product Requirements Document covering goals, personas, deliverables, and non-goals. |
| `workflow.md` | 553 | Development, testing, benchmarking, and release workflow specification. |
| `README.md` | 371 | Primary user-facing overview, real screenshots, journey, benchmarks, quick start, C++/CMake/C11 integration, security & Docker summary. |
| `SOLUTION.md` | — | This document: complete verified solution reference, file inventory, and advanced extension audit. |
| `start-arenix.sh` | 5 | Portable root-level thin wrapper forwarding directly to `scripts/run_studio.sh "$@"`. |

#### Agent Rules & CI
| File | Lines | Contents |
| :--- | ---: | :--- |
| `.agents/rules/core.md` | 33 | Persistent engineering rules covering architecture, YAGNI, unified full-stack discipline, security, verification, and lightweight session context. |
| `.agents/skills/engineering/SKILL.md` | 69 | Unified engineering workflow skill across architecture, full-stack, DB, AI/ML, testing, debugging, security, performance, DevOps. |
| `.agents/skills/git/SKILL.md` | 73 | Safe Git/GitHub workflow skill (branching, Conventional Commits, atomic commits, PRs, safety gates). |
| `.github/workflows/ci.yml` | 98 | 5 jobs on `ubuntu-latest` (`workflow_dispatch`, `cancel-in-progress`): GCC/Clang matrix (all 9 C++ modes + optional `libjemalloc-dev` smoke), packaging/FFI (`verify_package.sh` + Rust FFI smoke), Rust Studio (`npm run build`, `cargo test --locked`, release build), and Docker multi-stage build. |

#### Public C++20 & C11 Headers (`include/arenix/`)
| File | Lines | Contents |
| :--- | ---: | :--- |
| `include/arenix/region.hpp` | 341 | `#include "arenix/build_config.hpp"`, `GrowthPolicy`, `ResetPolicy`, `Stats`, `BlockSnapshot`, `Block` (`is_external`, `is_mmap`, `is_intrusive`, `mmap_base`, `mmap_len`), `Checkpoint` (`owner_id`, `oversized_head`), `EventKind`, `RegionEvent`, movable `Region` (`Region(Region&&)`, `id()`, heap + SBO external-buffer ctors, cold `inline_head_`, cache-line-0 `region_id_` + `oversized_head_`, inline `allocate()`, `sync_current()`, `set_current()`, `allocate_zeroed()`, `allocate_array<T>()`, `try_extend()`, `release_unused_pages()`, `construct<T>()`, `reset()`, `reset_epoch()`, `checkpoint()`, `rollback()`, `snapshot_blocks()`, `snapshot_events()`, `stats()`), `to_string()`, and RAII `CheckpointGuard`. |
| `include/arenix/allocator.hpp` | 191 | Non-virtual C++20 STL allocator `RegionAllocator<T>` (overflow-checked `allocate()`, no-op `deallocate()`) and opt-in `ScopedRegion` (LIFO intrusive `DestroyNode` unwinding on `rollback()`, `reset()`, and destructor, plus exception-safe `construct_managed<T>()`). |
| `include/arenix/thread_local.hpp` | 166 | `alignas(64)` `AlignedRegionSlot`, `thread_local_region()`, `ThreadLocalRegion`, and cross-thread `RegionPool` (`acquire()`, `release()`, RAII `Lease` via `acquire_scoped()`, `max_pooled` cap, `pooled_count()`). |
| `include/arenix/pmr.hpp` | 42 | `RegionResource final : public std::pmr::memory_resource` adapter (no-op `do_deallocate`, throws `std::bad_alloc` on failure). |
| `include/arenix/arenix_c.h` | 130 | `ARENIX_API`-exported `extern "C"` ABI: opaque `arenix_region_t`, `arenix_growth_policy_t`, `arenix_reset_policy_t`, `arenix_checkpoint_t` (`owner_id`, `oversized_head`), `arenix_stats_t`, `arenix_block_snapshot_t`, `arenix_event_t`, and `create`/`create_ex`/`alloc`/`alloc_zeroed`/`try_extend`/`reset`/`checkpoint`/`rollback`/`stats`/`snapshot_blocks`/`snapshot_events`/`destroy`. |
| `include/arenix/perf.hpp` | 54 | `PerfMetrics` (`cycles`, `instructions`, `ipc()`, `l1d_misses`, `llc_misses`, `branch_misses`, `dtlb_load_misses`), grouped `PerfCounterGroup` (`kCounterCount = 6`, `start`/`stop`/`read`), and `detect_perf_status()`. |
| `include/arenix/telemetry.hpp` | 32 | `TelemetryMeta`, `default_telemetry_dir()`, and `write_telemetry_snapshot()`. |

#### Core Implementation (`src/`), CLI, Benchmarks, Examples & Tests
| File | Lines | Contents |
| :--- | ---: | :--- |
| `src/region.cpp` | 956 | `checked_align_up()`, `next_region_id()`, `free_block()` (handles intrusive headers, skips external, `munmap`s mmap, else `operator delete`), `to_string()`, heap/SBO/move `Region` ctors, `allocate_block()` (`PROT_NONE` guard pages, `2 MiB`-aligned `mmap` THP with trailing-page intrusive header, `0xAA` poison), segregated `oversized_head_`/`oversized_free_` lists, `allocate_zeroed()`, `try_extend()`, `release_unused_pages()` (`MADV_DONTNEED`), `allocate_slow()`, `reset()` (`0xDD` poison + `ReleaseExtraBlocks`), `checkpoint()`, `rollback()` (zero-call cache-line-0 `O(1)` fast path), `snapshot_blocks()`, `snapshot_events()`, lazy `stats()`. |
| `src/arenix_c.cpp` | 201 | Null-safe, exception-safe (`nothrow`) `ARENIX_API` C11 wrapper struct `arenix_region` delegating to `arenix::Region` (including `create_ex`, `alloc_zeroed`, `try_extend`, `snapshot_blocks`, `snapshot_events`). |
| `src/perf.cpp` | 269 | Reads `/proc/sys/kernel/perf_event_paranoid` + `/proc/self/status` `CapEff` (`CAP_PERFMON`/`CAP_SYS_ADMIN`/root); uses `PERF_FORMAT_GROUP | PERF_FORMAT_ID` leader fd for atomic single-`ioctl`/`read()` snapshots across `cycles`, `instructions`, `L1d`, `LLC`, `branch`, and `dTLB` misses, with standalone-fd fallback on hybrid P/E-core PMUs. |
| `src/telemetry.cpp` | 214 | `json_escape()`, `ensure_private_dir()` (`0700`, UID + non-symlink check), `write_all()`, `default_telemetry_dir()` (`/tmp/arenix-<uid>`), `write_telemetry_snapshot()` (`schema_version: 1`, `stats`, `metrics`, `perf_status`, dynamic `std::vector<BlockSnapshot>`, `blocks_total`, `blocks_truncated`, up to `32` `events`, `O_NOFOLLOW` mode `0600` temp + `rename()`). |
| `cli/arenix_stat.cpp` | 600 | `nvidia-smi`-style terminal profiler reusing `arenix::detect_perf_status()`, supporting `--demo`, `--workload mixed\|a`, `--policy none\|fixed\|geometric2x`, `--allocs`, `--capacity`, `--explain`, `--json`, `--watch`, `--interval`, `--frames`, `--quiet`, `--exit-with-parent`, `--from SNAPSHOT.json` (`lstat` non-symlink + `<= 512 KiB` guard), `--publish SNAPSHOT.json`, with strict numeric validation and exit code `2` on invalid input. |
| `benchmarks/arenix_bench.cpp` | 912 | Reproducible Workloads **A–F** + multi-threaded **G** (`ThreadLocalRegion` vs `malloc`), optional `mimalloc`/`jemalloc` baselines (`LD_PRELOAD` for Ubuntu `libjemalloc.so.2`), grouped `PerfCounterGroup` (`IPC`, `cyc`, `L1d`, `LLC`, `br`, `dTLB`), median/`p50`/`p95`/`p99`/stddev summaries, `--table`, `--json` (`schema_version: 2`), `--explain`, `--output PATH`. |
| `examples/basic_usage.cpp` | 57 | Minimal C++20 example: `Region`, `construct<Node>`, `checkpoint()`/`rollback()`, `RegionResource` + `std::pmr::vector`, snapshot publish, and `reset()`. |
| `tests/region_test.cpp` | 708 | `19` self-contained test groups: original `14` + `external_sbo_buffer`, `try_extend_zeroed_and_array`, `region_allocator_and_scoped_region`, `mmap_hugepages_and_guard_pages`, and `movable_region_and_pool` (plus `>64`-block dynamic telemetry & expanded C11 ABI checks). |

#### Packaging, Bindings & Scripts
| File | Lines | Contents |
| :--- | ---: | :--- |
| `cmake/arenixConfig.cmake.in` | 5 | Includes `arenixTargets.cmake` for `find_package(arenix CONFIG REQUIRED)`. |
| `cmake/build_config.hpp.in` | 21 | Template generating `arenix/build_config.hpp` (`#cmakedefine` for `ARENIX_MINIMAL_STATS`, `ARENIX_ENABLE_HUGEPAGES`, `ARENIX_DEBUG_POISON`, `ARENIX_DEBUG_GUARD_PAGES`). |
| `cmake/arenix.pc.in` | 10 | `pkg-config` template emitting `-L${libdir} -larenix_core -lstdc++` and `-I${includedir}`. |
| `bindings/python/arenix.py` | 256 | Zero-dependency `ctypes` wrapper (`ArenixCheckpoint` with `owner_id`/`oversized_head`, `ArenixStats`, `ArenixBlockSnapshot`, `ArenixEvent`, `_load_library()`, context-managed `ArenixRegion` with `create_ex`/`alloc_zeroed`/`try_extend`/`snapshot_blocks`/`snapshot_events`) plus built-in smoke test. |
| `bindings/rust/Cargo.toml` | 8 | Zero-dependency `arenix-sys` v1.0.0 crate manifest. |
| `bindings/rust/build.rs` | 18 | Optional `ARENIX_LIB_DIR` link script (picks `static=arenix_core` + `stdc++` when `.a` exists, else `dylib=arenix_core`; no-op when unset for `RUSTFLAGS` compatibility). |
| `bindings/rust/src/lib.rs` | 223 | Safe Rust wrapper (`GrowthPolicy`, `ResetPolicy`, `Checkpoint`, `Stats`, `BlockSnapshot`, `RegionEvent`, `!Send`/`!Sync` `Region` with `Drop`, `new_ex`, `alloc_zeroed`, `try_extend`, `snapshot_blocks`, `snapshot_events`). |
| `bindings/rust/examples/smoke.rs` | 31 | Minimal Rust FFI smoke test (`new_ex`, `alloc`, `alloc_zeroed`, `try_extend`, `checkpoint`, `rollback`, `snapshot_blocks`, `stats`, `reset`). |
| `scripts/run_demo.sh` | 10 | Configures/builds Release and runs `arenix-stat --explain`. |
| `scripts/run_docker.sh` | 37 | Exports `ARENIX_UID`/`ARENIX_GID`/`ARENIX_TELEMETRY_DIR` (`0700`) and wraps Compose (`build`, `up`, `bench`, `stat`, `status`, `down`). |
| `scripts/run_studio.sh` | 107 | One-command launcher for frontend + backend + live telemetry: checks `cmake`/`npm`/`cargo`, builds C++ Release (if missing or `--rebuild-cpp`), builds React/Tailwind into `studio/dist/`, compiles Rust release (`--locked`), and launches `arenix-studio --auto-demo` (supports `--no-demo`, `--skip-build`, `--docker`, `--port`/`--bind` passthrough). |
| `scripts/verify_package.sh` | 77 | Temp-prefix end-to-end test: `ARENIX_BUILD_SHARED=ON` install, `pkg-config`, Python `ctypes`, and downstream CMake `find_package(arenix)` C++20 + C11 consumers. |

#### Arenix Studio Backend & Frontend (`studio/`)
| File | Lines | Contents |
| :--- | ---: | :--- |
| `studio/Cargo.toml` / `Cargo.lock` | 12 / 7 | Zero-dependency Rust manifest (`opt-level = 3`, `lto = true`, `strip = true`). |
| `studio/src/main.rs` | 1,633 | Entrypoint, embedded `dist/` assets + `FAVICON_SVG` + `LOCK_HTML`, `SIGINT`/`SIGTERM` async-signal-safe shutdown handler, `MAX_WORKERS=32` thread cap, HTTP/1.1 Keep-Alive connection loop (`MAX_KEEPALIVE_REQS=32`), binary-tagged `bench_v2_<size>_<mtime>_...` `0600` `create_new` atomic `tmpfs` cache, `StatusCache` (`250 ms`) shared across `/api/status` and `/api/stream` SSE, Workload G LaTeX export, all HTTP routes, and `8` unit/integration tests. |
| `studio/src/http.rs` | 306 | Minimal HTTP/1.1 parser & writer: `read_request_buffered()`, `keep_alive` negotiation, strict numeric `Content-Length`, 5 s timeouts, `MAX_HEADERS=64`, `MAX_HEADER_LINE=8192`, `MAX_BODY_BYTES=65536`, graceful ignore of idle speculative sockets, `write_sse_headers()`, single-write coalesced response (`write_response_conn`) + security headers (`CSP`, `nosniff`, `DENY`, `no-referrer`, `Permissions-Policy`). |
| `studio/src/json.rs` | 218 | Dependency-free depth-aware JSON escaper and object-scoped extractors (`get_str`, `get_bool`, `get_u64`, `get_f64`, `get_object`, `extract_objects`). |
| `studio/src/security.rs` | 138 | `/dev/urandom` 256-bit token generator, constant-time `ct_eq`, loopback bind check, `Host`/`Origin`/`Sec-Fetch-Site` validators, cookie extractor, workload/policy/filename allowlists, `CSP_HEADER`. |
| `studio/src/os_mem.rs` | 267 | Platform seam: Linux implementation reads `/proc/self/status` UID + `CapEff` (`CAP_PERFMON`/`CAP_SYS_ADMIN`), `/proc/<pid>`, `/proc/meminfo`, `/sys/fs/cgroup/memory.*`, `/proc/mounts`, and `perf_event_paranoid`; macOS and Windows compile cleanly as stubs. |
| `studio/src/monitor.rs` | 465 | Private telemetry dir validation, `O_NOFOLLOW` snapshot loader (`<= 512 KiB`, owner UID match, `live_session.json` prioritized, scoped `json::get_object` reads on `stats`/`metrics`), Nagios-style `build_checks()` (`OK`/`WARNING`/`CRITICAL`/`UNKNOWN`), JSON serializer. |
| `studio/dist/{index.html,assets/app.css,assets/app.js}` | 14 / 1 / 196 | Built static frontend output embedded by Rust `include_str!`. |
| `studio/frontend/package.json` / `package-lock.json` | 21 / 2,540 | React 19 + Vite 6 + Tailwind v4 + `lucide-react` dependencies. |
| `studio/frontend/vite.config.js` | 24 | Emits deterministic `../dist/assets/app.js` and `app.css` with `assetsInlineLimit: 0`. |
| `studio/frontend/index.html` | 13 | Minimal HTML shell loading `/favicon.ico` and `/src/main.jsx`. |
| `studio/frontend/src/main.jsx` | 10 | Mounts `<App />` in `StrictMode` and imports `./index.css`. |
| `studio/frontend/src/index.css` | 382 | Tailwind v4 import, Apple HIG Light/Dark CSS tokens (WCAG 2.2 AA), frosted `.tw-header`, `.tw-card`/`.tw-card-interactive`/`.tw-btn-*`/`.tw-flash`/`.no-scrollbar`/`.skip-link`, focus rings, `prefers-reduced-motion`, matching lock screen. |
| `studio/frontend/src/utils.js` | 85 | `fmtBytes()`, `buildConsoleText()` (`arenix-stat` ASCII box formatter parsing live `perf_event_paranoid`), and `api()` fetch wrapper (`If-None-Match`, `401` reload, `Server-Timing` parse). |
| `studio/frontend/src/components/Charts.jsx` | 514 | Memoized SVG visualizations: `MiniSpark` (undistorted CSS circular endpoint dot), `SmoothAreaChart` (nice axis max + monotone spline clamp), `ModernBarChart`, interactive `ScalingChart`. |
| `studio/frontend/src/components/CommandPalette.jsx` | 161 | Accessible `Ctrl+K` / `Cmd+K` Spotlight frosted dialog with search filter, keyboard navigation, `Tab` trap, focus restoration on close, and `max-h-[540px] no-scrollbar` list. |
| `studio/frontend/src/App.jsx` | 1,545 | Main SPA: `useTheme()` (`prefers-color-scheme`), SSE-with-polling-fallback hook, `visibilityState` pause, timer cleanup, `useCallback` action wiring (zero stale closures), `PAPER_REFERENCE` constants, clickable KPI drill-down cards, dynamic `Alignment Overhead` & loopback bind labels, `5` views (`Overview`, `Memory Map`, `Benchmarks`, `Health Checks`, `Cache & Runtime`), toast notifications, export actions, and `CommandPalette` wiring. |

#### Docs (`docs/`), Research Manuscript (`research/`) & Generated Directories
| Path | Contents |
| :--- | :--- |
| `docs/architecture.md` (48 L) | Layered overview, core invariants, public header summary, ADRs `01–07`. *(Contains minor v1.0 drift noted in Section 4.3.)* |
| `docs/benchmarks.md` (84 L) | Canonical verified benchmark tables (Before/After Default & `MinimalStats`, Workload G, `reset()`, caveats, reproduce commands). |
| `docs/security.md` (36 L) | Threat model, trust boundaries, abuse-case mitigations, residual risks (`8/8` Rust tests, `perf_event_paranoid=4` reboot note synced). |
| `docs/USER_MANUAL.md` (538 L) | Step-by-step end-user handbook for library, CLI, benchmarks, Docker, and Studio. |
| `docs/images/*.png` (13 files) | Captured screenshots (`arenix-stat-cli`, `benchmark-comparison`, `dashboard-{benchmarks,infra,memory,palette,paper}-dark`, `studio-{dark,full-dark,full,hero-dark,hero-light,light}`). |
| `research/paper.tex` (349 L) / `paper.pdf` (6 pp) | Authentic `IEEEtran` conference manuscript authored by Gummadavelli Sai Balaji Koushik (`gummadavellikoushik2109@gmail.com`) with 5 single-row figure strips, `TABLE I`/`II`, and 11 IEEE citations (`0` errors, `0` warnings, `0` overfull boxes). |
| `research/paper.md` (265 L) | Parallel Markdown manuscript mirroring `paper.tex` author header, single-row image strips, tables, and references. |
| `research/references.bib` (94 L) | 11 canonical BibTeX entries (`hanson1990`, `wilson1995`, `tofte1997`, `gay1998`, `berger2000`, `berger2002`, `lattner2004`, `evans2006`, `drepper2007`, `leijen2019`, `cpp20`). |
| `research/generate_figures.py` (497 L) | Generates IEEE-calibrated `1200×680` (`2×` LANCZOS) charts (`fig2`, `fig3`, `fig4`, `fig5`, `fig7`), trims outer white margins on `fig0`/`fig1`/`fig6`, and copies 4 live Studio screenshots. |
| `research/figures/*.png` (12 files) | `fig0_graphical_abstract`, `fig1_architecture`, `fig2_before_after`, `fig3_latency_af`, `fig4_speedup_heatmap`, `fig5_multicore_g`, `fig6_usecases_map`, `fig7_reset_cost`, `studio_{benchmarks_dark,memory_dark,overview_light,palette_dark}`. |
| `build/`, `build-san/` *(generated)* | Release and ASan/UBSan CMake build outputs (libraries, binaries, CTest, `arenixConfig.cmake`, `arenix.pc`). |
| `studio/target/`, `studio/frontend/node_modules/` *(generated)* | Compiled Rust release/debug outputs and npm dependencies. |
| `.playwright-mcp/` *(generated)* | Saved Playwright console/page logs from prior live verification runs (safe to clean up). |

---

## 7. Advanced Extending Features (Source-Grounded Audit)

Below are concrete, prioritized extensions discovered directly by inspecting `include/`, `src/`, `studio/src/`, `CMakeLists.txt`, and `.github/workflows/ci.yml`.

### P0 — Core Library & Safety Upgrades (**COMPLETED in Phase 1, `feat/phase-1-core`**)

> **Verified:** All 6 P0 items shipped and passed `11/11` CTest (`18` test groups) across Default Release, `ARENIX_MINIMAL_STATS=ON`, ASan+UBSan+Shared, `ARENIX_DEBUG_POISON=ON`+ASan, `ARENIX_ENABLE_HUGEPAGES=ON` (`2 MiB`-aligned `mmap` + `MADV_DONTNEED`), `ARENIX_DEBUG_GUARD_PAGES=ON` (forked 1-byte overflow → `SIGSEGV`), Clang 18 Release, and `scripts/verify_package.sh` (installs `build_config.hpp` + `allocator.hpp`). Paired same-session benchmarks improved on `12/12` A–F cells and `4/4` Workload G thread counts (see [docs/benchmarks.md §3.F](docs/benchmarks.md)).

1. **[DONE] Generate and install `arenix/build_config.hpp`** (`cmake/build_config.hpp.in`, `CMakeLists.txt`, `region.hpp`) + `ARENIX_ENABLE_SANITIZERS` on `arenix_core_shared`.
2. **[DONE] Caller-supplied / stack backing buffer (SBO) constructor** (`Region(void*, size_t, ...)` using cold `inline_head_`; zero heap allocs until growth).
3. **[DONE] True `2 MiB`-aligned THP via `mmap` + `release_unused_pages()` (`MADV_DONTNEED`)** (`src/region.cpp`).
4. **[DONE] In-place tail `try_extend()`, `allocate_zeroed()`, and overflow-checked `allocate_array<T>(n)`** (`region.hpp`, `src/region.cpp`).
5. **[DONE] Non-virtual `RegionAllocator<T>` STL allocator & opt-in LIFO `ScopedRegion`** (`include/arenix/allocator.hpp`).
6. **[DONE] Hardware guard-page debug mode (`ARENIX_DEBUG_GUARD_PAGES`)** (`PROT_NONE` trailing page trapping 1-byte overflows via `SIGSEGV`).

### P1 — Scalability, Data Structures & ABI Parity (**COMPLETED in Phase 2, `feat/phase-2-scalability`**)

> **Verified:** All 5 P1 items shipped and passed `11/11` CTest (`19` test groups) across **`8` CMake build modes** (Default Release, `ARENIX_MINIMAL_STATS=ON`, ASan+UBSan+Shared, `ARENIX_DEBUG_POISON=ON`+ASan, `ARENIX_ENABLE_HUGEPAGES=ON`, `ARENIX_DEBUG_GUARD_PAGES=ON`, Hugepages+Poison, Clang 18 Release), `scripts/verify_package.sh` (`pkg-config`, Python `ctypes`, C++20/C11 `find_package`), Rust FFI `arenix-sys` smoke, `cargo test --locked`, and `docker build -t arenix:1.0.0 .`. An initial Workload E regression (`MinimalStats` `0.8x` vs `std::pmr`) was caught, traced to `region_id_` on cache line 1 + 3 out-of-line helper calls, and fixed (inlined `sync_current()`/`set_current()`, cache-line-0 `region_id_` + `oversized_head_`, fast-path `rollback()`), yielding **`7.2x` vs `malloc`, `1.9x` vs `std::pmr`, and `5.2x` vs `jemalloc 5.3.0`** — **6/6 sweep** vs both `jemalloc` and `std::pmr` with live `perf_event_open` counters (`perf_event_paranoid=2`)! See [docs/benchmarks.md §3.G](docs/benchmarks.md).

7. **[DONE] Intrusive `Block` headers & segregated oversized slab reuse (`src/region.cpp`):** Single-allocation `[Block (64 B) | payload]` (trailing page on `2 MiB` THP slabs; separate metadata on `ARENIX_DEBUG_GUARD_PAGES`) and LIFO `oversized_head_`/`oversized_free_` lists.
8. **[DONE] Movable `Region` with stable `uint64_t region_id_` (`include/arenix/region.hpp`, `src/region.cpp`):** Atomic monotonic `region_id_` inside cache-line 0, `Region(Region&&)` / `operator=(Region&&)` with `inline_head_` self-pointer fixup for external SBO buffers.
9. **[DONE] Cross-thread `RegionPool` (`include/arenix/thread_local.hpp`):** `acquire()`, `release()`, RAII `Lease` (`acquire_scoped()`), bounded `max_pooled` cap, and `pooled_count()`.
10. **[DONE] C11 ABI parity + symbol visibility (`include/arenix/arenix_c.h`, `src/arenix_c.cpp`, Python/Rust bindings):** Added `ARENIX_API`, `arenix_reset_policy_t`, `arenix_block_snapshot_t`, `arenix_event_t`, `create_ex`, `alloc_zeroed`, `try_extend`, `snapshot_blocks`, and `snapshot_events`.
11. **[DONE] Dynamic block snapshot export (`src/telemetry.cpp`):** Replaced fixed `std::array<BlockSnapshot, 64>` with dynamic `std::vector<BlockSnapshot>`, adding `perf_status`, `blocks_total`, and `blocks_truncated` (backward-compatible `schema_version: 1`).

### P2 — Hardware Observability, Studio Hardening & Hygiene (**COMPLETED in Phase 3, `feat/phase-3-observability`**)

> **Verified:** All 3 P2 items + follow-up `ponytail` hardening shipped with **zero compiler warnings** across GCC `build`/`build-fast`/`build-san`, Clang `build-clang`, `verify_package.sh`, Rust FFI `arenix-sys`, `cargo test --locked` (`8/8`), `cargo build --release --locked`, live Studio Playwright capture (`● SSE`, `7 reps`, `0` console errors, `0` warnings, `1425×1920`), and `docker build -t arenix:1.0.0 .`. `.playwright-mcp/` temp logs cleaned. Host-only items: reboot reset `/proc/sys/kernel/perf_event_paranoid` to `4` (run `sudo sysctl kernel.perf_event_paranoid=2` for live grouped counters), `libmimalloc-dev` is absent, and GitHub Actions runner assignment for `koushik-2107` requires account-level review.

12. **[DONE] Grouped `perf_event_open` with IPC & dTLB misses (`include/arenix/perf.hpp`, `src/perf.cpp`, `benchmarks/arenix_bench.cpp`):** `PERF_FORMAT_GROUP | PERF_FORMAT_ID` leader fd for atomic single-`ioctl`/`read()` snapshots (`cycles`, `instructions`, `ipc()`, `L1d`, `LLC`, `branch`, `dTLB`), with standalone-fd fallback on hybrid P/E-core PMUs.
13. **[DONE] Studio backend hardening & cache correctness (`studio/src/{main,http,json,monitor}.rs`):** Binary-tagged `bench_v2_<size>_<mtime>_...` `0600` atomic `tmpfs` cache, Workload G LaTeX scaling table export, shared `status_cache` inside `handle_sse_stream()`, async-signal-safe `SIGINT`/`SIGTERM` shutdown, `MAX_WORKERS=32` cap, buffered HTTP/1.1 Keep-Alive (`MAX_KEEPALIVE_REQS=32`), and depth-aware object-scoped `json.rs` (`get_object` wired into `monitor.rs` — caught and fixed nested `stats`/`metrics` lookup before final build!).
14. **[DONE] CI & doc hygiene (`.github/workflows/ci.yml`, `studio/frontend/src/App.jsx`, docs):** Consolidated CI into `5` `ubuntu-latest` jobs (`workflow_dispatch`, `concurrency`, all 9 C++ modes + optional `libjemalloc-dev` smoke), updated default `reps: '7'` in `App.jsx`, recaptured `dashboard-benchmarks-dark.png` (`● SSE`), cleaned `.playwright-mcp/`, applied `ponytail` hardening (`SIZE_MAX` C-ABI clamp + zero-heap events, symlink-safe `create_new` unique temp files, strict `Content-Length`, `json::get_bool`, dead-code cleanup), and synced all docs + 6-page IEEE paper.

---

## 8. Verification & Reproduction Commands

```bash
# 1. Build & test Default Release, MinimalStats, Debug Poison + ASan, and Hugepages
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
ctest --test-dir build --output-on-failure

cmake -S . -B build-fast -DCMAKE_BUILD_TYPE=Release -DARENIX_MINIMAL_STATS=ON && cmake --build build-fast -j
ctest --test-dir build-fast --output-on-failure

cmake -S . -B build-poison -DCMAKE_BUILD_TYPE=Debug -DARENIX_ENABLE_SANITIZERS=ON -DARENIX_DEBUG_POISON=ON && cmake --build build-poison -j
ctest --test-dir build-poison --output-on-failure

# 2. Reproduce Workloads A–G (table + JSON + explain)
./build/arenix-bench --workload all --iters 50000 --reps 7 --table --explain
./build-fast/arenix-bench --workload all --iters 50000 --reps 7 --table --explain

# 3. Verify C++20/C11 find_package, pkg-config, shared lib, Python ctypes
bash scripts/verify_package.sh

# 4. Run Rust Studio tests & frontend build
npm --prefix studio/frontend run build
cargo test --locked --manifest-path studio/Cargo.toml

# 5. Launch hardened Docker Arenix Studio (strictly 127.0.0.1:7878)
bash scripts/run_docker.sh up

# 6. Regenerate IEEE charts & recompile 6-page paper PDF
python3 research/generate_figures.py
cd research && pdflatex paper.tex && bibtex paper && pdflatex paper.tex && pdflatex paper.tex
```
