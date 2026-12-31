# Arenix Studio — Threat Model & Security Controls

## 1. Security Objective
Ensure **Arenix Studio** and its telemetry snapshots are strictly **local-only**, **single-user isolated**, and **unreachable by third-party networks or other OS users**, while keeping zero external runtime dependencies.

## 2. Assets & Trust Boundaries
- **Assets**: Local memory telemetry snapshots (`/tmp/arenix-<uid>/*.json`), host `/proc/meminfo` summary, local benchmark execution (`arenix-bench`, `arenix-stat`), and the browser dashboard session.
- **Trust boundaries**:
  1. Network interface → `arenix-studio` TCP listener.
  2. Browser JS / cross-origin tabs → `arenix-studio` HTTP endpoints.
  3. Local multi-user filesystem → `/tmp/arenix-<uid>/`.
  4. HTTP JSON parameters → subprocess arguments (`Command::new`).

## 3. Abuse Cases & Mitigations

| Abuse Case | Mitigation | Verification |
| :--- | :--- | :--- |
| External LAN / WAN access | `validate_loopback_ip()` rejects any non-loopback IP (`0.0.0.0`, `::`, LAN IPs). Default bind is `127.0.0.1`. | Rust test `rejects_non_loopback_bind` |
| Unauthorized local HTTP caller | 256-bit random token from `/dev/urandom` checked with constant-time `ct_eq`; default-deny on all `/api/*` (including `/api/stream`, `/api/bench/export`, `/api/cache/clear`) and `/assets/app.js`. | Rust test `http_security_negative_and_positive_flow` |
| Token leaked in URL / browser history | `GET /?token=<hex>` exchanges token for `HttpOnly; SameSite=Strict; Path=/` cookie and `302` redirects to `/`. | Rust test `http_security_negative_and_positive_flow` |
| DNS rebinding | Strict `Host` allowlist (`127.0.0.1:<port>`, `localhost:<port>`, `[::1]:<port>`). | Rust tests `host_and_origin_guards` & HTTP `403` |
| Cross-site request forgery (CSRF) | `Origin` + `Sec-Fetch-Site` checks on `POST` + `SameSite=Strict` cookie. | Rust tests `host_and_origin_guards` & HTTP `403` |
| XSS / third-party CDN exfiltration | Zero external scripts/fonts/CDNs; DOM built with `textContent` / `createElementNS` (no `innerHTML`); strict `CSP: default-src 'none'; script-src 'self'; style-src 'self'`. | Header assertion + browser console check |
| Shell / argument injection | Zero shell execution; `Command::new(...).args(...)` with strict allowlists (`all\|a..g`, `none\|fixed\|geometric2x`, `mixed\|a`) and clamped numeric ranges. Export format allowlisted (`csv\|markdown\|latex`). | Rust test `allowlists_and_filename_checks` |
| Path traversal / symlink attacks | C++ telemetry checks `lstat`, rejects `..`, uses `O_NOFOLLOW`, `0700` dir, `0600` file, atomic rename, dynamic block array (`blocks_total`, `blocks_truncated`, `perf_status`). Rust verifies owner UID, non-symlink, regular file, max `512 KiB`, and safe `bench_*.json` names on `POST /api/cache/clear`. | C++ test `test_telemetry_and_security` (`19` groups, `>64` blocks) + Rust `is_safe_filename` |
| Orphaned child processes | `arenix-stat` supports `--exit-with-parent` and exits when parent `arenix-studio` terminates; `POST /api/session/stop` kills and reaps immediately. | Live runtime check |
| Container escape / host memory exposure | Non-root user (`1000:1000`), `read_only: true`, `cap_drop: [ALL]`, `no-new-privileges:true`, NO `--privileged`, NO `/dev/mem`; `arenix-bench` and `arenix-stat` run with `network_mode: "none"`. | `docker inspect` + Compose config |
| Slowloris / oversized body / SSE flood | 5s socket read/write timeouts, max 64 headers, max `8 KiB` header line, max `64 KiB` body, mutex guarding one benchmark at a time, `MAX_WORKERS = 32` worker cap, bounded HTTP/1.1 Keep-Alive (`MAX_KEEPALIVE_REQS = 32`), `MAX_SSE_CLIENTS = 8` (returns `503` beyond cap), shared `250 ms` `StatusCache` in SSE, and `0600` binary-tagged `tmpfs` cache files. | `studio/src/{http,main,json}.rs` + `cargo test --locked` (`8/8`) |
| Unclean shutdown / orphaned children | Async-signal-safe `SIGINT`/`SIGTERM` flag triggers graceful loop exit and `stop_live_child()` teardown (`SIGTERM_RC=0`). | Live `kill -TERM` runtime check |
| Slab buffer overflow / use-after-reset | Opt-in `ARENIX_DEBUG_POISON=ON` (`0xAA`/`0xDD`), `ARENIX_DEBUG_GUARD_PAGES=ON` (trailing `PROT_NONE` page causing `SIGSEGV`), and generated `arenix/build_config.hpp` preventing flag mismatch. | C++ `test_debug_poison_and_perf` & `test_mmap_hugepages_and_guard_pages` |
| Foreign / moved checkpoint forgery | Monotonic atomic `uint64_t region_id_` (`owner_id`) and `oversized_head` LIFO pointer checked against live region state on `rollback()`, preventing stale or cross-region rewinds even after `std::move`. | C++ `test_movable_region_and_pool` & `test_c_abi` |
| Hardware `perf` privilege escalation | `src/perf.cpp` and `studio/src/os_mem.rs` never request elevated caps; they inspect `perf_event_paranoid` and `CapEff` (`CAP_PERFMON`/`CAP_SYS_ADMIN`/root) and degrade cleanly to `restricted` when unpermitted. | Verified at `perf_event_paranoid=2` (host resets to `4` on reboot) |

## 4. Residual Risks
- Local `root` or the same OS user running privileged inspection can always read local user memory/processes (by OS design).
- Plain HTTP on loopback does not use TLS (acceptable for `127.0.0.1`-only single-user tools; never tunnel this port to untrusted networks).
