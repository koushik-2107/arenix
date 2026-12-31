mod http;
mod json;
mod monitor;
mod os_mem;
mod security;

use http::{
    parse_kv, read_request_buffered, write_response, write_response_conn, write_sse_headers,
    Request, Response,
};
use std::env;
use std::io::{BufReader, Write};
use std::net::{IpAddr, SocketAddr, TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant, UNIX_EPOCH};

const STATUS_CACHE_TTL: Duration = Duration::from_millis(250);
const TMPFS_CACHE_DIR: &str = "/tmp/arenix-cache";
const MAX_SSE_CLIENTS: usize = 8;
const MAX_WORKERS: usize = 32;
const MAX_KEEPALIVE_REQS: usize = 32;

static SIGNAL_SHUTDOWN: AtomicBool = AtomicBool::new(false);

#[cfg(unix)]
extern "C" fn handle_shutdown_signal(_sig: i32) {
    SIGNAL_SHUTDOWN.store(true, Ordering::Relaxed);
}

#[cfg(unix)]
fn install_signal_handlers() {
    extern "C" {
        fn signal(sig: i32, handler: extern "C" fn(i32)) -> usize;
    }
    const SIGINT: i32 = 2;
    const SIGTERM: i32 = 15;
    // SAFETY: handle_shutdown_signal only executes a lock-free AtomicBool store.
    unsafe {
        let _ = signal(SIGINT, handle_shutdown_signal);
        let _ = signal(SIGTERM, handle_shutdown_signal);
    }
}

#[cfg(not(unix))]
fn install_signal_handlers() {}

fn bench_cache_tag(bench_bin: &Path) -> String {
    if let Ok(meta) = std::fs::metadata(bench_bin) {
        let len = meta.len();
        let mtime = meta
            .modified()
            .ok()
            .and_then(|t| t.duration_since(UNIX_EPOCH).ok())
            .map(|d| d.as_secs())
            .unwrap_or(0);
        return format!("{:x}_{:x}", len, mtime);
    }
    "nobin".to_string()
}

fn write_private_atomic(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    static TMP_SEQ: AtomicU64 = AtomicU64::new(0);
    let seq = TMP_SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp_path = path.with_extension(format!("json.tmp.{}.{}", std::process::id(), seq));
    let mut opts = std::fs::OpenOptions::new();
    // create_new (O_CREAT|O_EXCL) refuses symlinks and guarantees a unique temp file.
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
    }
    let mut f = opts.open(&tmp_path)?;
    if let Err(e) = f.write_all(bytes) {
        drop(f);
        let _ = std::fs::remove_file(&tmp_path);
        return Err(e);
    }
    drop(f);
    if let Err(e) = std::fs::rename(&tmp_path, path) {
        let _ = std::fs::remove_file(&tmp_path);
        return Err(e);
    }
    Ok(())
}

fn fnv1a_etag(bytes: &[u8]) -> String {
    let mut hash: u64 = 0xcbf29ce484222325;
    for &b in bytes {
        hash ^= b as u64;
        hash = hash.wrapping_mul(0x100000001b3);
    }
    format!("\"{:016x}\"", hash)
}

fn etag_matches(if_none_match: Option<&str>, etag: &str) -> bool {
    match if_none_match {
        Some(hdr) => hdr.split(',').any(|part| {
            let p = part.trim();
            p == etag || p == "*"
        }),
        None => false,
    }
}

struct CachedStatus {
    built_at: Instant,
    etag: String,
    body: String,
}

const INDEX_HTML: &str = include_str!("../dist/index.html");
const APP_CSS: &str = include_str!("../dist/assets/app.css");
const APP_JS: &str = include_str!("../dist/assets/app.js");

const FAVICON_SVG: &str = r##"<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32"><rect width="32" height="32" rx="6" fill="#0f766e"/><text x="16" y="21" font-family="monospace" font-size="14" font-weight="700" text-anchor="middle" fill="#ffffff">AX</text></svg>"##;

const LOCK_HTML: &str = r#"<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Arenix Studio — Local Access Locked</title>
  <link rel="icon" href="/favicon.ico" type="image/svg+xml">
  <link rel="stylesheet" href="/assets/app.css">
</head>
<body class="lock-body">
  <main class="lock-card" aria-labelledby="lock-title">
    <div class="lock-badge">Local-Only • Loopback Protected</div>
    <h1 id="lock-title">Arenix Studio</h1>
    <p>
      External and unauthenticated access is blocked. Open the one-time tokenized URL
      printed in your terminal, or paste the session token below.
    </p>
    <form method="post" action="/auth" class="lock-form">
      <label for="token-input">Session Token</label>
      <input id="token-input" name="token" type="password" autocomplete="off" required
             placeholder="64-character hex token">
      <button type="submit" class="lock-btn">Unlock Local Console</button>
    </form>
  </main>
</body>
</html>
"#;

struct AppState {
    token: String,
    port: u16,
    telemetry_dir: PathBuf,
    cache_dir: PathBuf,
    bench_bin: PathBuf,
    bench_tag: String,
    stat_bin: PathBuf,
    css_etag: String,
    js_etag: String,
    favicon_etag: String,
    bench_running: Mutex<bool>,
    latest_bench: Mutex<Option<String>>,
    live_child: Mutex<Option<Child>>,
    status_cache: Mutex<Option<CachedStatus>>,
    cache_hits: AtomicU64,
    cache_misses: AtomicU64,
    not_modified_304: AtomicU64,
    tmpfs_hits: AtomicU64,
    tmpfs_misses: AtomicU64,
    sse_clients: AtomicUsize,
    active_workers: AtomicUsize,
    shutdown: AtomicBool,
}

struct CountGuard<'a>(&'a AtomicUsize);
impl<'a> Drop for CountGuard<'a> {
    fn drop(&mut self) {
        self.0.fetch_sub(1, Ordering::Relaxed);
    }
}

impl AppState {
    fn invalidate_status_cache(&self) {
        if let Ok(mut guard) = self.status_cache.lock() {
            *guard = None;
        }
    }

    fn tmpfs_usage(&self) -> (u64, u64) {
        let mut files = 0u64;
        let mut bytes = 0u64;
        if let Ok(rd) = std::fs::read_dir(&self.cache_dir) {
            for entry in rd.flatten() {
                if let Ok(meta) = entry.metadata() {
                    if meta.is_file() {
                        files += 1;
                        bytes = bytes.saturating_add(meta.len());
                    }
                }
            }
        }
        (files, bytes)
    }
    fn stop_live_child(&self) {
        if let Ok(mut guard) = self.live_child.lock() {
            if let Some(mut child) = guard.take() {
                let _ = child.kill();
                let _ = child.wait();
            }
        }
    }

    fn is_live_running(&self) -> bool {
        if let Ok(mut guard) = self.live_child.lock() {
            if let Some(child) = guard.as_mut() {
                match child.try_wait() {
                    Ok(None) => return true,
                    _ => {
                        *guard = None;
                        return false;
                    }
                }
            }
        }
        false
    }
}

fn is_authenticated(req: &Request, expected_token: &str) -> bool {
    if let Some(hdr) = req.header("x-arenix-token") {
        if security::ct_eq(hdr.trim(), expected_token) {
            return true;
        }
    }
    if let Some(cookie_tok) = security::extract_cookie_token(req.header("cookie")) {
        if security::ct_eq(&cookie_tok, expected_token) {
            return true;
        }
    }
    false
}

fn session_cookie(token: &str) -> String {
    format!("arenix_session={}; HttpOnly; SameSite=Strict; Path=/", token)
}

fn handle_request(req: &Request, state: &AppState) -> Response {
    // 1. Strict Host allowlist prevents DNS rebinding attacks.
    let host_ok = req
        .header("host")
        .map(|h| security::is_valid_host(h, state.port))
        .unwrap_or(false);
    if !host_ok {
        return Response::json(
            403,
            "Forbidden",
            "{\"error\":\"invalid Host header (loopback only)\"}".to_string(),
        );
    }

    // 2. CSRF protection on state-changing requests.
    if req.method == "POST" {
        if !security::is_valid_origin(req.header("origin"), state.port) {
            return Response::json(
                403,
                "Forbidden",
                "{\"error\":\"cross-origin request blocked\"}".to_string(),
            );
        }
        if !security::is_valid_fetch_site(req.header("sec-fetch-site")) {
            return Response::json(
                403,
                "Forbidden",
                "{\"error\":\"cross-site fetch blocked\"}".to_string(),
            );
        }
    }

    // Static stylesheet and favicon needed by lock screen as well (zero sensitive content).
    if req.method == "GET" && (req.path == "/styles.css" || req.path == "/assets/app.css") {
        let mut headers = vec![
            ("ETag".to_string(), state.css_etag.clone()),
            ("Cache-Control".to_string(), "public, no-cache".to_string()),
        ];
        if etag_matches(req.header("if-none-match"), &state.css_etag) {
            return Response::not_modified(headers);
        }
        let mut resp = Response::text(200, "OK", "text/css; charset=utf-8", APP_CSS);
        resp.extra_headers.append(&mut headers);
        return resp;
    }
    if req.method == "GET" && req.path == "/favicon.ico" {
        let mut headers = vec![
            ("ETag".to_string(), state.favicon_etag.clone()),
            ("Cache-Control".to_string(), "public, max-age=3600".to_string()),
        ];
        if etag_matches(req.header("if-none-match"), &state.favicon_etag) {
            return Response::not_modified(headers);
        }
        let mut resp = Response::text(200, "OK", "image/svg+xml", FAVICON_SVG);
        resp.extra_headers.append(&mut headers);
        return resp;
    }

    // One-time login form POST /auth -> sets HttpOnly SameSite=Strict cookie.
    if req.method == "POST" && req.path == "/auth" {
        let form = String::from_utf8_lossy(&req.body);
        let fields = parse_kv(&form);
        if let Some(tok) = fields.get("token") {
            if security::ct_eq(tok.trim(), &state.token) {
                return Response::redirect("/", Some(&session_cookie(&state.token)));
            }
        }
        return Response::text(401, "Unauthorized", "text/html; charset=utf-8", LOCK_HTML);
    }

    // One-time tokenized URL exchange: GET /?token=<hex> -> Set-Cookie + 302 to /.
    if req.method == "GET" && req.path == "/" {
        if let Some(tok) = req.query.get("token") {
            if security::ct_eq(tok.trim(), &state.token) {
                return Response::redirect("/", Some(&session_cookie(&state.token)));
            }
            return Response::text(401, "Unauthorized", "text/html; charset=utf-8", LOCK_HTML);
        }
        if !is_authenticated(req, &state.token) {
            return Response::text(401, "Unauthorized", "text/html; charset=utf-8", LOCK_HTML);
        }
        return Response::text(200, "OK", "text/html; charset=utf-8", INDEX_HTML);
    }

    // Everything below requires valid session auth (default deny).
    if !is_authenticated(req, &state.token) {
        return Response::json(
            401,
            "Unauthorized",
            "{\"error\":\"authentication required\"}".to_string(),
        );
    }

    match (req.method.as_str(), req.path.as_str()) {
        ("GET", "/app.js") | ("GET", "/assets/app.js") => {
            let mut headers = vec![
                ("ETag".to_string(), state.js_etag.clone()),
                ("Cache-Control".to_string(), "private, no-cache".to_string()),
            ];
            if etag_matches(req.header("if-none-match"), &state.js_etag) {
                return Response::not_modified(headers);
            }
            let mut resp = Response::text(200, "OK", "application/javascript; charset=utf-8", APP_JS);
            resp.extra_headers.append(&mut headers);
            resp
        }
        ("GET", "/api/health") => Response::json(
            200,
            "OK",
            format!(
                "{{\"status\":\"ok\",\"bind\":\"127.0.0.1:{}\",\"live_session\":{}}}",
                state.port,
                state.is_live_running()
            ),
        ),
        ("GET", "/api/status") => build_status_response(req, state),
        ("GET", "/api/telemetry") => build_telemetry_response(state),
        ("POST", "/api/bench/run") => {
            let resp = run_benchmark(req, state);
            state.invalidate_status_cache();
            resp
        }
        ("POST", "/api/bench/export") => export_benchmark(req, state),
        ("POST", "/api/session/start") => {
            let resp = start_live_session(req, state);
            state.invalidate_status_cache();
            resp
        }
        ("POST", "/api/session/stop") => {
            state.stop_live_child();
            state.invalidate_status_cache();
            Response::json(200, "OK", "{\"status\":\"stopped\",\"live_session\":false}".to_string())
        }
        ("POST", "/api/cache/clear") => {
            state.invalidate_status_cache();
            let mut removed = 0u64;
            if let Ok(rd) = std::fs::read_dir(&state.cache_dir) {
                for entry in rd.flatten() {
                    let name = entry.file_name().to_string_lossy().into_owned();
                    if name.starts_with("bench_") && name.ends_with(".json") && security::is_safe_filename(&name) {
                        if std::fs::remove_file(entry.path()).is_ok() {
                            removed += 1;
                        }
                    }
                }
            }
            Response::json(
                200,
                "OK",
                format!("{{\"status\":\"cleared\",\"removed_files\":{}}}", removed),
            )
        }
        ("GET", "/api/report") => {
            let body = build_status_json(state);
            let mut resp = Response::json(200, "OK", body);
            resp.extra_headers.push((
                "Content-Disposition".to_string(),
                "attachment; filename=\"arenix-report.json\"".to_string(),
            ));
            resp
        }
        ("POST", "/logout") => {
            let mut resp = Response::redirect("/", Some("arenix_session=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0"));
            resp.status = 302;
            resp
        }
        _ => Response::json(404, "Not Found", "{\"error\":\"not found\"}".to_string()),
    }
}

fn build_status_json(state: &AppState) -> String {
    let host = monitor::read_host_memory();
    let cgroup = monitor::read_cgroup_memory();
    let snapshots = monitor::load_snapshots(&state.telemetry_dir);
    let perf = monitor::detect_perf_status();
    let live_running = state.is_live_running();
    let latest_bench = state
        .latest_bench
        .lock()
        .ok()
        .and_then(|g| g.clone());
    let bench_running = state
        .bench_running
        .lock()
        .map(|g| *g)
        .unwrap_or(false);

    let checks = monitor::build_checks(
        &host,
        &cgroup,
        &snapshots,
        latest_bench.as_deref(),
        &perf,
        state.port,
        live_running,
    );

    let mut ok_cnt = 0;
    let mut warn_cnt = 0;
    let mut crit_cnt = 0;
    let mut unk_cnt = 0;
    for c in &checks {
        match c.status {
            "OK" => ok_cnt += 1,
            "WARNING" => warn_cnt += 1,
            "CRITICAL" => crit_cnt += 1,
            _ => unk_cnt += 1,
        }
    }

    let primary_raw = snapshots
        .first()
        .map(|s| s.raw_json.as_str())
        .unwrap_or("null");
    let primary_alive = snapshots.first().map(|s| s.pid_alive).unwrap_or(false);
    let primary_age = snapshots.first().map(|s| s.age_ms).unwrap_or(0);
    let bench_raw = latest_bench.as_deref().unwrap_or("null");

    let mut snaps_meta = String::from("[");
    for (i, s) in snapshots.iter().enumerate() {
        if i > 0 {
            snaps_meta.push(',');
        }
        snaps_meta.push_str(&format!(
            "{{\"file\":\"{}\",\"label\":\"{}\",\"pid\":{},\"alive\":{},\"age_ms\":{},\"policy\":\"{}\",\"used_bytes\":{},\"total_capacity\":{},\"active_blocks\":{}}}",
            json::escape(&s.file),
            json::escape(&s.label),
            s.pid,
            s.pid_alive,
            s.age_ms,
            json::escape(&s.policy),
            s.used_bytes,
            s.total_capacity,
            s.active_blocks
        ));
    }
    snaps_meta.push(']');

    let cg_max_json = match cgroup.max_bytes {
        Some(v) => v.to_string(),
        None => "null".to_string(),
    };
    let cg_swap_max_json = match cgroup.swap_max_bytes {
        Some(v) => v.to_string(),
        None => "null".to_string(),
    };

    let hits = state.cache_hits.load(Ordering::Relaxed);
    let misses = state.cache_misses.load(Ordering::Relaxed);
    let nm304 = state.not_modified_304.load(Ordering::Relaxed);
    let thits = state.tmpfs_hits.load(Ordering::Relaxed);
    let tmisses = state.tmpfs_misses.load(Ordering::Relaxed);
    let (tmpfs_files, tmpfs_bytes) = state.tmpfs_usage();
    let total_req = hits + misses;
    let hit_rate = if total_req > 0 {
        (hits as f64 / total_req as f64) * 100.0
    } else {
        0.0
    };

    format!(
        "{{\"timestamp_ms\":{},\"security\":{{\"loopback\":true,\"bind\":\"127.0.0.1:{}\",\"auth\":\"token-256bit\",\"offline\":true}},\"summary\":{{\"ok\":{},\"warning\":{},\"critical\":{},\"unknown\":{},\"live_session\":{},\"bench_running\":{}}},\"cache\":{{\"ttl_ms\":{},\"hits\":{},\"misses\":{},\"not_modified_304\":{},\"hit_rate_pct\":{:.1},\"tmpfs_hits\":{},\"tmpfs_misses\":{},\"tmpfs_files\":{},\"tmpfs_bytes\":{},\"tmpfs_dir\":\"{}\"}},\"host_memory\":{{\"total_kib\":{},\"available_kib\":{},\"used_kib\":{},\"swap_total_kib\":{},\"swap_free_kib\":{},\"used_pct\":{:.2}}},\"cgroup_memory\":{{\"active\":{},\"current_bytes\":{},\"max_bytes\":{},\"swap_current_bytes\":{},\"swap_max_bytes\":{},\"file_cache_bytes\":{},\"anon_bytes\":{},\"used_pct\":{:.2},\"tmpfs_cache_active\":{}}},\"perf\":{{\"status\":\"{}\",\"detail\":\"{}\"}},\"checks\":{},\"snapshots\":{},\"primary\":{},\"primary_alive\":{},\"primary_age_ms\":{},\"benchmark\":{}}}",
        monitor::now_ms(),
        state.port,
        ok_cnt,
        warn_cnt,
        crit_cnt,
        unk_cnt,
        live_running,
        bench_running,
        STATUS_CACHE_TTL.as_millis(),
        hits,
        misses,
        nm304,
        hit_rate,
        thits,
        tmisses,
        tmpfs_files,
        tmpfs_bytes,
        json::escape(&state.cache_dir.to_string_lossy()),
        host.total_kib,
        host.available_kib,
        host.used_kib,
        host.swap_total_kib,
        host.swap_free_kib,
        host.used_pct,
        cgroup.active,
        cgroup.current_bytes,
        cg_max_json,
        cgroup.swap_current_bytes,
        cg_swap_max_json,
        cgroup.file_cache_bytes,
        cgroup.anon_bytes,
        cgroup.used_pct,
        cgroup.tmpfs_cache_active,
        json::escape(&perf.0),
        json::escape(&perf.1),
        monitor::checks_to_json(&checks),
        snaps_meta,
        primary_raw,
        primary_alive,
        primary_age,
        bench_raw
    )
}

fn get_or_build_status(state: &AppState) -> (String, String, &'static str) {
    let cached = state.status_cache.lock().ok().and_then(|g| {
        g.as_ref().and_then(|entry| {
            if entry.built_at.elapsed() < STATUS_CACHE_TTL {
                Some((entry.etag.clone(), entry.body.clone()))
            } else {
                None
            }
        })
    });
    match cached {
        Some((et, b)) => {
            state.cache_hits.fetch_add(1, Ordering::Relaxed);
            (et, b, "HIT")
        }
        None => {
            state.cache_misses.fetch_add(1, Ordering::Relaxed);
            let b = build_status_json(state);
            let et = fnv1a_etag(b.as_bytes());
            if let Ok(mut guard) = state.status_cache.lock() {
                *guard = Some(CachedStatus {
                    built_at: Instant::now(),
                    etag: et.clone(),
                    body: b.clone(),
                });
            }
            (et, b, "MISS")
        }
    }
}

fn build_status_response(req: &Request, state: &AppState) -> Response {
    let start = Instant::now();
    let (etag, body, cache_state) = get_or_build_status(state);

    let dur_ms = start.elapsed().as_secs_f64() * 1000.0;
    let mut extra = vec![
        ("ETag".to_string(), etag.clone()),
        ("Cache-Control".to_string(), "private, no-cache".to_string()),
        ("X-Arenix-Cache".to_string(), cache_state.to_string()),
        ("Server-Timing".to_string(), format!("arenix;dur={:.2}", dur_ms)),
    ];
    if etag_matches(req.header("if-none-match"), &etag) {
        state.not_modified_304.fetch_add(1, Ordering::Relaxed);
        return Response::not_modified(extra);
    }
    let mut resp = Response::json(200, "OK", body);
    resp.extra_headers.append(&mut extra);
    resp
}

fn latex_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for ch in s.chars() {
        match ch {
            '_' => out.push_str("\\_"),
            '&' => out.push_str("\\&"),
            '%' => out.push_str("\\%"),
            '$' => out.push_str("\\$"),
            '#' => out.push_str("\\#"),
            c => out.push(c),
        }
    }
    out
}

fn export_benchmark(req: &Request, state: &AppState) -> Response {
    let body = String::from_utf8_lossy(&req.body);
    let fmt = json::get_str(&body, "format").unwrap_or_else(|| "csv".to_string());
    if !matches!(fmt.as_str(), "csv" | "markdown" | "latex") {
        return Response::json(
            400,
            "Bad Request",
            "{\"error\":\"invalid format (expected csv|markdown|latex)\"}".to_string(),
        );
    }
    let bench_json = match state.latest_bench.lock().ok().and_then(|g| g.clone()) {
        Some(b) => b,
        None => {
            return Response::json(
                404,
                "Not Found",
                "{\"error\":\"no benchmark results loaded — run a benchmark first\"}".to_string(),
            )
        }
    };

    let workloads = json::extract_objects(&bench_json, "workloads");
    let scaling = json::extract_objects(&bench_json, "scaling");
    let (content, content_type, filename) = match fmt.as_str() {
        "csv" => {
            let mut s = String::from(
                "id,name,arenix_median_ns,arenix_p95_ns,arenix_p99_ns,arenix_stddev_ns,pmr_median_ns,malloc_median_ns,speedup_vs_pmr,speedup_vs_malloc,reset_ns,winner\n",
            );
            for w in &workloads {
                let id = json::get_str(w, "id").unwrap_or_default().to_uppercase();
                let name = json::get_str(w, "name").unwrap_or_default().replace(',', ";");
                s.push_str(&format!(
                    "{},{},{:.2},{:.2},{:.2},{:.2},{:.2},{:.2},{:.2},{:.2},{:.1},{}\n",
                    id,
                    name,
                    json::get_f64(w, "arenix_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "arenix_p95_ns").unwrap_or(0.0),
                    json::get_f64(w, "arenix_p99_ns").unwrap_or(0.0),
                    json::get_f64(w, "arenix_stddev_ns").unwrap_or(0.0),
                    json::get_f64(w, "pmr_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "malloc_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "speedup_vs_pmr").unwrap_or(0.0),
                    json::get_f64(w, "speedup_vs_malloc").unwrap_or(0.0),
                    json::get_f64(w, "arenix_reset_ns").unwrap_or(0.0),
                    json::get_str(w, "winner").unwrap_or_default(),
                ));
            }
            if !scaling.is_empty() {
                s.push_str("\nthreads,arenix_m_ops,arenix_efficiency_pct,malloc_m_ops,malloc_efficiency_pct\n");
                for p in &scaling {
                    s.push_str(&format!(
                        "{},{:.1},{:.1},{:.1},{:.1}\n",
                        json::get_u64(p, "threads").unwrap_or(1),
                        json::get_f64(p, "arenix_m_ops").unwrap_or(0.0),
                        json::get_f64(p, "arenix_efficiency_pct").unwrap_or(0.0),
                        json::get_f64(p, "malloc_m_ops").unwrap_or(0.0),
                        json::get_f64(p, "malloc_efficiency_pct").unwrap_or(0.0),
                    ));
                }
            }
            (s, "text/csv; charset=utf-8", "arenix-benchmarks.csv")
        }
        "markdown" => {
            let mut s = String::from(
                "| ID | Workload | Arenix Median (ns) | p95 (ns) | std::pmr (ns) | malloc (ns) | vs pmr | vs malloc | Winner |\n\
                 | :- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | :-: |\n",
            );
            for w in &workloads {
                s.push_str(&format!(
                    "| **{}** | {} | `{:.2}` | `{:.2}` | `{:.2}` | `{:.2}` | `{:.2}x` | `{:.1}x` | {} |\n",
                    json::get_str(w, "id").unwrap_or_default().to_uppercase(),
                    json::get_str(w, "name").unwrap_or_default(),
                    json::get_f64(w, "arenix_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "arenix_p95_ns").unwrap_or(0.0),
                    json::get_f64(w, "pmr_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "malloc_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "speedup_vs_pmr").unwrap_or(0.0),
                    json::get_f64(w, "speedup_vs_malloc").unwrap_or(0.0),
                    json::get_str(w, "winner").unwrap_or_default(),
                ));
            }
            if !scaling.is_empty() {
                s.push_str(
                    "\n| Threads | Arenix (M allocs/s) | Arenix Eff. | malloc (M allocs/s) | malloc Eff. |\n\
                     | ---: | ---: | ---: | ---: | ---: |\n",
                );
                for p in &scaling {
                    s.push_str(&format!(
                        "| {} | `{:.1}` | `{:.1}%` | `{:.1}` | `{:.1}%` |\n",
                        json::get_u64(p, "threads").unwrap_or(1),
                        json::get_f64(p, "arenix_m_ops").unwrap_or(0.0),
                        json::get_f64(p, "arenix_efficiency_pct").unwrap_or(0.0),
                        json::get_f64(p, "malloc_m_ops").unwrap_or(0.0),
                        json::get_f64(p, "malloc_efficiency_pct").unwrap_or(0.0),
                    ));
                }
            }
            (s, "text/markdown; charset=utf-8", "arenix-benchmarks.md")
        }
        _ => {
            let mut s = String::from(
                "\\begin{table}[t]\n\\centering\n\\caption{Arenix Workloads A--F Benchmark Results (median ns/op)}\n\
                 \\begin{tabular}{llrrrrr}\n\\toprule\nID & Workload & Arenix & p95 & std::pmr & malloc & vs pmr \\\\\n\\midrule\n",
            );
            for w in &workloads {
                s.push_str(&format!(
                    "{} & {} & {:.2} & {:.2} & {:.2} & {:.2} & {:.2}$\\times$ \\\\\n",
                    json::get_str(w, "id").unwrap_or_default().to_uppercase(),
                    latex_escape(&json::get_str(w, "name").unwrap_or_default()),
                    json::get_f64(w, "arenix_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "arenix_p95_ns").unwrap_or(0.0),
                    json::get_f64(w, "pmr_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "malloc_median_ns").unwrap_or(0.0),
                    json::get_f64(w, "speedup_vs_pmr").unwrap_or(0.0),
                ));
            }
            s.push_str("\\bottomrule\n\\end{tabular}\n\\end{table}\n");
            if !scaling.is_empty() {
                s.push_str(
                    "\n\\begin{table}[t]\n\\centering\n\\caption{Arenix Workload G Multi-Threaded Scaling (M allocs/s)}\n\
                     \\begin{tabular}{rrrrr}\n\\toprule\nThreads & Arenix M/s & Arenix Eff. & malloc M/s & malloc Eff. \\\\\n\\midrule\n",
                );
                for p in &scaling {
                    s.push_str(&format!(
                        "{} & {:.1} & {:.1}\\% & {:.1} & {:.1}\\% \\\\\n",
                        json::get_u64(p, "threads").unwrap_or(1),
                        json::get_f64(p, "arenix_m_ops").unwrap_or(0.0),
                        json::get_f64(p, "arenix_efficiency_pct").unwrap_or(0.0),
                        json::get_f64(p, "malloc_m_ops").unwrap_or(0.0),
                        json::get_f64(p, "malloc_efficiency_pct").unwrap_or(0.0),
                    ));
                }
                s.push_str("\\bottomrule\n\\end{tabular}\n\\end{table}\n");
            }
            (s, "application/x-tex; charset=utf-8", "arenix-benchmarks.tex")
        }
    };

    let mut resp = Response::text(200, "OK", content_type, &content);
    resp.extra_headers.push((
        "Content-Disposition".to_string(),
        format!("attachment; filename=\"{}\"", filename),
    ));
    resp
}

fn handle_sse_stream(req: &Request, stream: &mut TcpStream, state: &AppState, max_events: Option<usize>) {
    let host_ok = req
        .header("host")
        .map(|h| security::is_valid_host(h, state.port))
        .unwrap_or(false);
    if !host_ok {
        let resp = Response::json(
            403,
            "Forbidden",
            "{\"error\":\"invalid Host header (loopback only)\"}".to_string(),
        );
        write_response(stream, &resp);
        return;
    }
    if !is_authenticated(req, &state.token) {
        let resp = Response::json(
            401,
            "Unauthorized",
            "{\"error\":\"authentication required\"}".to_string(),
        );
        write_response(stream, &resp);
        return;
    }

    let prev = state.sse_clients.fetch_add(1, Ordering::Relaxed);
    let _guard = CountGuard(&state.sse_clients);
    if prev >= MAX_SSE_CLIENTS {
        let resp = Response::json(
            503,
            "Service Unavailable",
            "{\"error\":\"too many active SSE streams\"}".to_string(),
        );
        write_response(stream, &resp);
        return;
    }

    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
    if write_sse_headers(stream).is_err() {
        return;
    }

    let mut sent = 0usize;
    let mut last_push = Instant::now() - Duration::from_secs(10);
    let mut last_keepalive = Instant::now();
    loop {
        if state.shutdown.load(Ordering::Relaxed) || SIGNAL_SHUTDOWN.load(Ordering::Relaxed) {
            break;
        }
        if last_push.elapsed() >= Duration::from_millis(1000) {
            // Reuse shared 250 ms StatusCache so concurrent SSE tabs share one snapshot build.
            let (_, body, _) = get_or_build_status(state);
            // Multi-line SSE framing: prefix every line with "data: " so pretty-printed
            // snapshot/benchmark JSON parses intact in browser EventSource clients.
            let mut frame = String::with_capacity(body.len() + 64);
            frame.push_str("event: status\n");
            for line in body.split('\n') {
                frame.push_str("data: ");
                frame.push_str(line.trim_end_matches('\r'));
                frame.push('\n');
            }
            frame.push('\n');
            if stream.write_all(frame.as_bytes()).is_err() || stream.flush().is_err() {
                break;
            }
            last_push = Instant::now();
            last_keepalive = Instant::now();
            sent += 1;
            if let Some(limit) = max_events {
                if sent >= limit {
                    break;
                }
            }
        } else if last_keepalive.elapsed() >= Duration::from_secs(10) {
            if stream.write_all(b": keepalive\n\n").is_err() || stream.flush().is_err() {
                break;
            }
            last_keepalive = Instant::now();
        }
        thread::sleep(Duration::from_millis(250));
    }
}

fn build_telemetry_response(state: &AppState) -> Response {
    let snapshots = monitor::load_snapshots(&state.telemetry_dir);
    let mut out = String::from("{\"snapshots\":[");
    for (i, s) in snapshots.iter().enumerate() {
        if i > 0 {
            out.push(',');
        }
        out.push_str(&format!(
            "{{\"file\":\"{}\",\"alive\":{},\"age_ms\":{},\"data\":{}}}",
            json::escape(&s.file),
            s.pid_alive,
            s.age_ms,
            s.raw_json
        ));
    }
    out.push_str("]}");
    Response::json(200, "OK", out)
}

fn run_benchmark(req: &Request, state: &AppState) -> Response {
    let body = String::from_utf8_lossy(&req.body);
    let wl_raw = json::get_str(&body, "workload").unwrap_or_else(|| "all".to_string());
    let pol_raw = json::get_str(&body, "policy").unwrap_or_else(|| "geometric2x".to_string());
    let workload = match security::sanitize_workload(&wl_raw) {
        Ok(v) => v,
        Err(msg) => return Response::json(400, "Bad Request", format!("{{\"error\":\"{}\"}}", msg)),
    };
    let policy = match security::sanitize_policy(&pol_raw) {
        Ok(v) => v,
        Err(msg) => return Response::json(400, "Bad Request", format!("{{\"error\":\"{}\"}}", msg)),
    };
    let iters = json::get_u64(&body, "iters").unwrap_or(50_000).clamp(1_000, 500_000);
    let reps = json::get_u64(&body, "reps").unwrap_or(5).clamp(1, 10);
    let cap = json::get_u64(&body, "capacity").unwrap_or(65_536).clamp(1_024, 67_108_864);
    let use_cache = !json::get_bool(&body, "force").unwrap_or(false);

    let cache_name = format!(
        "bench_v2_{}_{}_{}_{}_{}_{}.json",
        state.bench_tag, policy, workload, iters, reps, cap
    );
    let cache_path = state.cache_dir.join(&cache_name);
    if use_cache && security::is_safe_filename(&cache_name) {
        let start = Instant::now();
        if let Ok(cached_json) = std::fs::read_to_string(&cache_path) {
            if cached_json.starts_with('{') {
                state.tmpfs_hits.fetch_add(1, Ordering::Relaxed);
                if let Ok(mut guard) = state.latest_bench.lock() {
                    *guard = Some(cached_json.clone());
                }
                let dur_ms = start.elapsed().as_secs_f64() * 1000.0;
                let mut resp = Response::json(200, "OK", cached_json);
                resp.extra_headers.push(("X-Arenix-Cache".to_string(), "TMPFS-HIT".to_string()));
                resp.extra_headers.push(("Server-Timing".to_string(), format!("arenix;dur={:.2}", dur_ms)));
                return resp;
            }
        }
    }
    state.tmpfs_misses.fetch_add(1, Ordering::Relaxed);

    if !state.bench_bin.is_file() {
        return Response::json(
            503,
            "Service Unavailable",
            "{\"error\":\"arenix-bench binary not found — build C++ Release target first\"}"
                .to_string(),
        );
    }

    {
        let mut running = state.bench_running.lock().unwrap_or_else(|e| e.into_inner());
        if *running {
            return Response::json(
                409,
                "Conflict",
                "{\"error\":\"benchmark already running\"}".to_string(),
            );
        }
        *running = true;
    }

    let output = Command::new(&state.bench_bin)
        .args([
            "--workload",
            workload,
            "--policy",
            policy,
            "--iters",
            &iters.to_string(),
            "--reps",
            &reps.to_string(),
            "--capacity",
            &cap.to_string(),
            "--json",
        ])
        .stdin(Stdio::null())
        .output();

    if let Ok(mut running) = state.bench_running.lock() {
        *running = false;
    }

    match output {
        Ok(out) if out.status.success() => {
            let stdout = String::from_utf8_lossy(&out.stdout).trim().to_string();
            if !stdout.starts_with('{') {
                return Response::json(
                    500,
                    "Internal Server Error",
                    "{\"error\":\"unexpected benchmark output\"}".to_string(),
                );
            }
            if let Ok(mut guard) = state.latest_bench.lock() {
                *guard = Some(stdout.clone());
            }
            // Persist result in RAM-backed /tmp/arenix-cache atomically (0600).
            if security::is_safe_filename(&cache_name) && std::fs::create_dir_all(&state.cache_dir).is_ok() {
                let _ = write_private_atomic(&cache_path, stdout.as_bytes());
            }
            let mut resp = Response::json(200, "OK", stdout);
            resp.extra_headers.push(("X-Arenix-Cache".to_string(), "TMPFS-MISS".to_string()));
            resp
        }
        Ok(_) => Response::json(
            500,
            "Internal Server Error",
            "{\"error\":\"arenix-bench exited with error\"}".to_string(),
        ),
        Err(_) => Response::json(
            500,
            "Internal Server Error",
            "{\"error\":\"failed to launch arenix-bench\"}".to_string(),
        ),
    }
}

fn start_live_session(req: &Request, state: &AppState) -> Response {
    let body = String::from_utf8_lossy(&req.body);
    let wl_raw = json::get_str(&body, "workload").unwrap_or_else(|| "mixed".to_string());
    let pol_raw = json::get_str(&body, "policy").unwrap_or_else(|| "geometric2x".to_string());
    let workload = match security::sanitize_stat_workload(&wl_raw) {
        Ok(v) => v,
        Err(msg) => return Response::json(400, "Bad Request", format!("{{\"error\":\"{}\"}}", msg)),
    };
    let policy = match security::sanitize_policy(&pol_raw) {
        Ok(v) => v,
        Err(msg) => return Response::json(400, "Bad Request", format!("{{\"error\":\"{}\"}}", msg)),
    };
    let allocs = json::get_u64(&body, "allocs").unwrap_or(100_000).clamp(1_000, 500_000);
    let cap = json::get_u64(&body, "capacity").unwrap_or(65_536).clamp(1_024, 16_777_216);
    let interval = json::get_u64(&body, "interval_ms").unwrap_or(1_000).clamp(250, 5_000);

    if !state.stat_bin.is_file() {
        return Response::json(
            503,
            "Service Unavailable",
            "{\"error\":\"arenix-stat binary not found — build C++ Release target first\"}"
                .to_string(),
        );
    }
    if let Err(e) = monitor::ensure_private_telemetry_dir(&state.telemetry_dir) {
        return Response::json(
            500,
            "Internal Server Error",
            format!("{{\"error\":\"{}\"}}", json::escape(&e)),
        );
    }

    state.stop_live_child();
    let snap_path = state.telemetry_dir.join("live_session.json");

    let child = Command::new(&state.stat_bin)
        .args([
            "--watch",
            "--quiet",
            "--exit-with-parent",
            "--workload",
            workload,
            "--policy",
            policy,
            "--allocs",
            &allocs.to_string(),
            "--capacity",
            &cap.to_string(),
            "--interval",
            &interval.to_string(),
            "--publish",
            snap_path.to_str().unwrap_or(""),
        ])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn();

    match child {
        Ok(c) => {
            if let Ok(mut guard) = state.live_child.lock() {
                *guard = Some(c);
            }
            // Brief wait so the very first poll already has fresh data.
            thread::sleep(Duration::from_millis(180));
            Response::json(
                200,
                "OK",
                "{\"status\":\"started\",\"live_session\":true}".to_string(),
            )
        }
        Err(_) => Response::json(
            500,
            "Internal Server Error",
            "{\"error\":\"failed to launch arenix-stat\"}".to_string(),
        ),
    }
}

fn find_default_binary(name: &str) -> PathBuf {
    let candidates = [
        PathBuf::from(format!("./build/{}", name)),
        PathBuf::from(format!("../build/{}", name)),
        PathBuf::from(format!("/usr/local/bin/{}", name)),
    ];
    for c in candidates {
        if c.is_file() {
            return c;
        }
    }
    PathBuf::from(format!("./build/{}", name))
}

fn parse_args() -> Result<(IpAddr, u16, PathBuf, PathBuf, bool), String> {
    let mut bind_str = "127.0.0.1".to_string();
    let mut port: u16 = 7878;
    let mut bench_bin = find_default_binary("arenix-bench");
    let mut stat_bin = find_default_binary("arenix-stat");
    let mut auto_demo = false;

    let args: Vec<String> = env::args().collect();
    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--bind" if i + 1 < args.len() => {
                bind_str = args[i + 1].clone();
                i += 2;
            }
            "--port" if i + 1 < args.len() => {
                port = args[i + 1]
                    .parse::<u16>()
                    .map_err(|_| "invalid port number".to_string())?;
                i += 2;
            }
            "--bench-bin" if i + 1 < args.len() => {
                bench_bin = PathBuf::from(&args[i + 1]);
                i += 2;
            }
            "--stat-bin" if i + 1 < args.len() => {
                stat_bin = PathBuf::from(&args[i + 1]);
                i += 2;
            }
            "--auto-demo" => {
                auto_demo = true;
                i += 1;
            }
            "--help" => {
                println!(
                    "Usage: arenix-studio [--bind 127.0.0.1] [--port 7878] [--auto-demo]\n\
                     \x20                    [--bench-bin PATH] [--stat-bin PATH]\n\
                     Strictly loopback-only. Non-loopback bind addresses are rejected."
                );
                std::process::exit(0);
            }
            other => return Err(format!("unknown or incomplete argument: {}", other)),
        }
    }

    let ip = security::validate_loopback_ip(&bind_str)?;
    Ok((ip, port, bench_bin, stat_bin, auto_demo))
}

fn main() {
    let (ip, port, bench_bin, stat_bin, auto_demo) = match parse_args() {
        Ok(v) => v,
        Err(e) => {
            eprintln!("arenix-studio error: {}", e);
            std::process::exit(2);
        }
    };

    let token = match security::generate_token() {
        Ok(t) => t,
        Err(e) => {
            eprintln!("arenix-studio error: {}", e);
            std::process::exit(1);
        }
    };

    let telemetry_dir = monitor::default_telemetry_dir();
    if let Err(e) = monitor::ensure_private_telemetry_dir(&telemetry_dir) {
        eprintln!("arenix-studio warning: {}", e);
    }

    let addr = SocketAddr::new(ip, port);
    let listener = match TcpListener::bind(addr) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("arenix-studio failed to bind {}: {}", addr, e);
            std::process::exit(1);
        }
    };
    let actual_port = listener.local_addr().map(|a| a.port()).unwrap_or(port);

    let cache_dir = {
        let preferred = PathBuf::from(TMPFS_CACHE_DIR);
        if preferred.is_dir() {
            preferred
        } else {
            let fallback = telemetry_dir.join("cache");
            let _ = std::fs::create_dir_all(&fallback);
            fallback
        }
    };

    let bench_tag = bench_cache_tag(&bench_bin);
    // Pre-warm latest_bench only from matching binary-tag cached benchmark artifacts in tmpfs.
    let tag_prefix = format!("bench_v2_{}_", bench_tag);
    let prewarmed_bench = std::fs::read_dir(&cache_dir).ok().and_then(|rd| {
        rd.flatten()
            .filter(|e| {
                let n = e.file_name().to_string_lossy().into_owned();
                n.starts_with(&tag_prefix) && n.ends_with(".json") && security::is_safe_filename(&n)
            })
            .max_by_key(|e| e.metadata().and_then(|m| m.modified()).ok())
            .and_then(|e| std::fs::read_to_string(e.path()).ok())
            .filter(|s| s.starts_with('{'))
    });

    install_signal_handlers();
    let _ = listener.set_nonblocking(true);

    let state = Arc::new(AppState {
        token: token.clone(),
        port: actual_port,
        telemetry_dir,
        cache_dir,
        bench_bin,
        bench_tag,
        stat_bin,
        css_etag: fnv1a_etag(APP_CSS.as_bytes()),
        js_etag: fnv1a_etag(APP_JS.as_bytes()),
        favicon_etag: fnv1a_etag(FAVICON_SVG.as_bytes()),
        bench_running: Mutex::new(false),
        latest_bench: Mutex::new(prewarmed_bench),
        live_child: Mutex::new(None),
        status_cache: Mutex::new(None),
        cache_hits: AtomicU64::new(0),
        cache_misses: AtomicU64::new(0),
        not_modified_304: AtomicU64::new(0),
        tmpfs_hits: AtomicU64::new(0),
        tmpfs_misses: AtomicU64::new(0),
        sse_clients: AtomicUsize::new(0),
        active_workers: AtomicUsize::new(0),
        shutdown: AtomicBool::new(false),
    });

    // Optional initial live session on startup.
    if auto_demo && state.stat_bin.is_file() {
        let fake_req = Request {
            method: "POST".to_string(),
            path: "/api/session/start".to_string(),
            query: Default::default(),
            headers: Default::default(),
            body: b"{}".to_vec(),
            keep_alive: false,
        };
        let _ = start_live_session(&fake_req, &state);
    }

    println!("+-----------------------------------------------------------------------------+");
    println!("| ARENIX STUDIO v1.0 — Local-Only Nagios-Style Memory Monitor                 |");
    println!("| Bind: 127.0.0.1:{:<5}  •  Loopback Only  •  Zero External CDNs / Zero Deps |", actual_port);
    println!("+-----------------------------------------------------------------------------+");
    println!("Open locally: http://127.0.0.1:{}/?token={}", actual_port, token);
    println!("Press Ctrl+C to stop (supervised live session is stopped cleanly).");

    loop {
        if state.shutdown.load(Ordering::Relaxed) || SIGNAL_SHUTDOWN.load(Ordering::Relaxed) {
            break;
        }
        match listener.accept() {
            Ok((mut stream, _)) => {
                // Disable Nagle's algorithm to eliminate delayed-ACK stalls on loopback polls.
                let _ = stream.set_nodelay(true);
                let _ = stream.set_nonblocking(false);
                let prev = state.active_workers.fetch_add(1, Ordering::Relaxed);
                if prev >= MAX_WORKERS {
                    state.active_workers.fetch_sub(1, Ordering::Relaxed);
                    let resp = Response::json(
                        503,
                        "Service Unavailable",
                        "{\"error\":\"server busy (worker cap reached)\"}".to_string(),
                    );
                    write_response(&mut stream, &resp);
                    continue;
                }
                let st = Arc::clone(&state);
                thread::spawn(move || {
                    let _wg = CountGuard(&st.active_workers);
                    handle_connection(&mut stream, &st);
                });
            }
            Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                thread::sleep(Duration::from_millis(50));
            }
            Err(_) => thread::sleep(Duration::from_millis(20)),
        }
    }

    state.shutdown.store(true, Ordering::Relaxed);
    state.stop_live_child();
}

fn handle_connection(stream: &mut TcpStream, state: &AppState) {
    let mut reader = BufReader::new(stream);
    for idx in 0..MAX_KEEPALIVE_REQS {
        match read_request_buffered(&mut reader) {
            Ok(Some(req)) => {
                if req.method == "GET" && req.path == "/api/stream" {
                    handle_sse_stream(&req, reader.get_mut(), state, None);
                    break;
                }
                let keep = req.keep_alive
                    && idx + 1 < MAX_KEEPALIVE_REQS
                    && !state.shutdown.load(Ordering::Relaxed)
                    && !SIGNAL_SHUTDOWN.load(Ordering::Relaxed);
                let resp = handle_request(&req, state);
                write_response_conn(reader.get_mut(), &resp, keep);
                if !keep {
                    break;
                }
            }
            Ok(None) => break,
            Err(_) => {
                let resp = Response::json(
                    400,
                    "Bad Request",
                    "{\"error\":\"malformed or oversized request\"}".to_string(),
                );
                write_response_conn(reader.get_mut(), &resp, false);
                break;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Read, Write};
    use std::net::TcpStream;

    #[test]
    fn rejects_non_loopback_bind() {
        assert!(security::validate_loopback_ip("0.0.0.0").is_err());
        assert!(security::validate_loopback_ip("192.168.1.10").is_err());
        assert!(security::validate_loopback_ip("::").is_err());
        assert!(security::validate_loopback_ip("127.0.0.1").is_ok());
        assert!(security::validate_loopback_ip("::1").is_ok());
    }

    #[test]
    fn host_and_origin_guards() {
        assert!(security::is_valid_host("127.0.0.1:7878", 7878));
        assert!(security::is_valid_host("localhost:7878", 7878));
        assert!(!security::is_valid_host("evil.com", 7878));
        assert!(!security::is_valid_host("127.0.0.1.evil.com:7878", 7878));
        assert!(!security::is_valid_host("127.0.0.1:9999", 7878));

        assert!(security::is_valid_origin(Some("http://127.0.0.1:7878"), 7878));
        assert!(!security::is_valid_origin(Some("http://evil.com"), 7878));
        assert!(!security::is_valid_fetch_site(Some("cross-site")));
        assert!(security::is_valid_fetch_site(Some("same-origin")));
    }

    #[test]
    fn allowlists_and_filename_checks() {
        assert!(security::sanitize_workload("a").is_ok());
        assert!(security::sanitize_workload("g").is_ok());
        assert!(security::sanitize_workload("a; rm -rf /").is_err());
        assert!(security::sanitize_policy("geometric2x").is_ok());
        assert!(security::sanitize_policy("$(whoami)").is_err());
        assert!(security::is_safe_filename("live_session.json"));
        assert!(!security::is_safe_filename("../secret.json"));
        assert!(!security::is_safe_filename("bad/path.json"));
        assert!(!security::is_safe_filename("file.txt"));
    }

    #[test]
    fn constant_time_eq_works() {
        assert!(security::ct_eq("abcd", "abcd"));
        assert!(!security::ct_eq("abcd", "abce"));
        assert!(!security::ct_eq("abcd", "abc"));
    }

    fn send_raw(addr: SocketAddr, req: &str) -> String {
        let mut stream = TcpStream::connect(addr).expect("connect");
        stream.write_all(req.as_bytes()).expect("write");
        let mut buf = String::new();
        stream.read_to_string(&mut buf).expect("read");
        buf
    }

    #[test]
    fn http_security_negative_and_positive_flow() {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind ephemeral");
        let port = listener.local_addr().unwrap().port();
        let addr = listener.local_addr().unwrap();
        let token = security::generate_token().expect("token");
        let state = Arc::new(AppState {
            token: token.clone(),
            port,
            telemetry_dir: PathBuf::from(format!("/tmp/arenix-test-{}", monitor::now_ms())),
            cache_dir: PathBuf::from(format!("/tmp/arenix-test-cache-{}", monitor::now_ms())),
            bench_bin: PathBuf::from("/nonexistent"),
            bench_tag: "testtag".to_string(),
            stat_bin: PathBuf::from("/nonexistent"),
            css_etag: fnv1a_etag(APP_CSS.as_bytes()),
            js_etag: fnv1a_etag(APP_JS.as_bytes()),
            favicon_etag: fnv1a_etag(FAVICON_SVG.as_bytes()),
            bench_running: Mutex::new(false),
            latest_bench: Mutex::new(None),
            live_child: Mutex::new(None),
            status_cache: Mutex::new(None),
            cache_hits: AtomicU64::new(0),
            cache_misses: AtomicU64::new(0),
            not_modified_304: AtomicU64::new(0),
            tmpfs_hits: AtomicU64::new(0),
            tmpfs_misses: AtomicU64::new(0),
            sse_clients: AtomicUsize::new(0),
            active_workers: AtomicUsize::new(0),
            shutdown: AtomicBool::new(false),
        });

        let st = Arc::clone(&state);
        let handle = thread::spawn(move || {
            for _ in 0..12 {
                if let Ok((mut s, _)) = listener.accept() {
                    if let Ok(Some(req)) = http::read_request(&mut s) {
                        if req.method == "GET" && req.path == "/api/stream" {
                            handle_sse_stream(&req, &mut s, &st, Some(1));
                        } else {
                            let resp = handle_request(&req, &st);
                            write_response(&mut s, &resp);
                        }
                    }
                }
            }
        });

        // 1. Unauthenticated API call -> 401
        let r1 = send_raw(addr, &format!("GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n\r\n", port));
        assert!(r1.starts_with("HTTP/1.1 401"), "expected 401, got: {}", r1);

        // 2. Bad Host header (DNS rebinding) -> 403
        let r2 = send_raw(addr, "GET /api/status HTTP/1.1\r\nHost: evil.com\r\n\r\n");
        assert!(r2.starts_with("HTTP/1.1 403"), "expected 403, got: {}", r2);

        // 3. Cross-origin POST -> 403
        let r3 = send_raw(
            addr,
            &format!(
                "POST /api/session/stop HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nOrigin: http://evil.com\r\nX-Arenix-Token: {}\r\nContent-Length: 0\r\n\r\n",
                port, token
            ),
        );
        assert!(r3.starts_with("HTTP/1.1 403"), "expected 403, got: {}", r3);

        // 4. Tokenized URL exchange -> 302 with HttpOnly SameSite=Strict cookie
        let r4 = send_raw(
            addr,
            &format!("GET /?token={} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n\r\n", token, port),
        );
        assert!(r4.starts_with("HTTP/1.1 302"), "expected 302, got: {}", r4);
        assert!(r4.contains("HttpOnly; SameSite=Strict; Path=/"));

        // 5. Authorized /api/status -> 200 + strict CSP + security headers
        let r5 = send_raw(
            addr,
            &format!(
                "GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\n\r\n",
                port, token
            ),
        );
        assert!(r5.starts_with("HTTP/1.1 200"), "expected 200, got: {}", r5);
        assert!(r5.contains("Content-Security-Policy: default-src 'none'"));
        assert!(r5.contains("X-Content-Type-Options: nosniff"));
        assert!(r5.contains("X-Frame-Options: DENY"));

        // 6. Favicon serves embedded SVG (200 OK, zero browser console 404s)
        let r6 = send_raw(addr, &format!("GET /favicon.ico HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n\r\n", port));
        assert!(r6.starts_with("HTTP/1.1 200"), "expected 200 for favicon, got: {}", r6);
        assert!(r6.contains("image/svg+xml"), "expected SVG content type, got: {}", r6);

        // 7. Second /api/status within 250ms hits in-memory TTL cache (X-Arenix-Cache: HIT)
        let r7 = send_raw(
            addr,
            &format!(
                "GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\n\r\n",
                port, token
            ),
        );
        assert!(r7.starts_with("HTTP/1.1 200"), "expected 200, got: {}", r7);
        assert!(r7.contains("X-Arenix-Cache: HIT"), "expected cache HIT, got: {}", r7);
        assert!(r7.contains("Server-Timing: arenix;dur="), "missing Server-Timing header");

        // 8. Matching If-None-Match returns 304 Not Modified with empty body
        let etag = r7
            .lines()
            .find_map(|l| l.strip_prefix("ETag: "))
            .expect("missing ETag header")
            .trim();
        let r8 = send_raw(
            addr,
            &format!(
                "GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\nIf-None-Match: {}\r\n\r\n",
                port, token, etag
            ),
        );
        assert!(r8.starts_with("HTTP/1.1 304"), "expected 304, got: {}", r8);

        // 9. SSE /api/stream unauthenticated -> 401
        let r9 = send_raw(addr, &format!("GET /api/stream HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n\r\n", port));
        assert!(r9.starts_with("HTTP/1.1 401"), "expected 401 for unauth SSE, got: {}", r9);

        // 10. SSE /api/stream authenticated -> 200 text/event-stream + status frame
        let r10 = send_raw(
            addr,
            &format!(
                "GET /api/stream HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\n\r\n",
                port, token
            ),
        );
        assert!(r10.starts_with("HTTP/1.1 200"), "expected 200 for SSE, got: {}", r10);
        assert!(r10.contains("text/event-stream"), "expected SSE content type");
        assert!(r10.contains("event: status\ndata: {"), "expected SSE status payload");

        // 11. Benchmark export (csv / latex / invalid format)
        *state.latest_bench.lock().unwrap() = Some(
            r#"{"workloads":[{"id":"a","name":"Allocation Heavy","arenix_median_ns":0.97,"arenix_p95_ns":1.05,"arenix_p99_ns":1.10,"arenix_stddev_ns":0.04,"pmr_median_ns":3.59,"malloc_median_ns":26.04,"speedup_vs_pmr":3.70,"speedup_vs_malloc":26.9,"arenix_reset_ns":19.0,"winner":"arenix"}],"scaling":[{"threads":4,"arenix_m_ops":2100.5,"arenix_efficiency_pct":96.2,"malloc_m_ops":220.0,"malloc_efficiency_pct":55.0}]}"#.to_string(),
        );
        let r11 = send_raw(
            addr,
            &format!(
                "POST /api/bench/export HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\nContent-Type: application/json\r\nContent-Length: 16\r\n\r\n{{\"format\":\"csv\"}}",
                port, token
            ),
        );
        assert!(r11.starts_with("HTTP/1.1 200"), "expected 200 csv export, got: {}", r11);
        assert!(r11.contains("Allocation Heavy,0.97"), "expected csv row");
        assert!(r11.contains("4,2100.5,96.2"), "expected scaling csv row");

        let r12 = send_raw(
            addr,
            &format!(
                "POST /api/bench/export HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\nContent-Type: application/json\r\nContent-Length: 16\r\n\r\n{{\"format\":\"xml\"}}",
                port, token
            ),
        );
        assert!(r12.starts_with("HTTP/1.1 400"), "expected 400 invalid export format, got: {}", r12);

        handle.join().unwrap();
        let _ = std::fs::remove_dir_all(&state.telemetry_dir);
    }

    #[test]
    fn json_scoped_lookup_ignores_nested_keys() {
        let sample = r#"{"nested":{"id":"wrong","name":"inner","force":true},"stats":{"used_bytes":1234,"active_blocks":3},"id":"outer","force":false,"label":"has \"id\":\"fake\""}"#;
        assert_eq!(json::get_str(sample, "id").as_deref(), Some("outer"));
        assert_eq!(json::get_str(sample, "name"), None);
        assert_eq!(json::get_bool(sample, "force"), Some(false));
        assert_eq!(json::get_u64(sample, "used_bytes"), None);
        let stats = json::get_object(sample, "stats").expect("stats object");
        assert_eq!(json::get_u64(stats, "used_bytes"), Some(1234));
        assert_eq!(json::get_u64(stats, "active_blocks"), Some(3));
    }

    #[test]
    fn rejects_invalid_content_length() {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
        let addr = listener.local_addr().unwrap();
        let port = addr.port();
        let token = security::generate_token().expect("token");
        let state = Arc::new(AppState {
            token,
            port,
            telemetry_dir: PathBuf::from(format!("/tmp/arenix-cl-{}", monitor::now_ms())),
            cache_dir: PathBuf::from(format!("/tmp/arenix-cl-cache-{}", monitor::now_ms())),
            bench_bin: PathBuf::from("/nonexistent"),
            bench_tag: "testcl".to_string(),
            stat_bin: PathBuf::from("/nonexistent"),
            css_etag: fnv1a_etag(APP_CSS.as_bytes()),
            js_etag: fnv1a_etag(APP_JS.as_bytes()),
            favicon_etag: fnv1a_etag(FAVICON_SVG.as_bytes()),
            bench_running: Mutex::new(false),
            latest_bench: Mutex::new(None),
            live_child: Mutex::new(None),
            status_cache: Mutex::new(None),
            cache_hits: AtomicU64::new(0),
            cache_misses: AtomicU64::new(0),
            not_modified_304: AtomicU64::new(0),
            tmpfs_hits: AtomicU64::new(0),
            tmpfs_misses: AtomicU64::new(0),
            sse_clients: AtomicUsize::new(0),
            active_workers: AtomicUsize::new(0),
            shutdown: AtomicBool::new(false),
        });
        let st = Arc::clone(&state);
        let h = thread::spawn(move || {
            if let Ok((mut s, _)) = listener.accept() {
                handle_connection(&mut s, &st);
            }
        });
        let resp = send_raw(
            addr,
            &format!(
                "POST /api/bench/run HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nContent-Length: abc\r\n\r\n",
                port
            ),
        );
        h.join().unwrap();
        assert!(resp.starts_with("HTTP/1.1 400"), "expected 400, got: {}", resp);
    }

    #[test]
    fn latex_export_includes_workload_g_and_keepalive_works() {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind ephemeral");
        let port = listener.local_addr().unwrap().port();
        let addr = listener.local_addr().unwrap();
        let token = security::generate_token().expect("token");
        let state = Arc::new(AppState {
            token: token.clone(),
            port,
            telemetry_dir: PathBuf::from(format!("/tmp/arenix-ka-{}", monitor::now_ms())),
            cache_dir: PathBuf::from(format!("/tmp/arenix-ka-cache-{}", monitor::now_ms())),
            bench_bin: PathBuf::from("/nonexistent"),
            bench_tag: "testka".to_string(),
            stat_bin: PathBuf::from("/nonexistent"),
            css_etag: fnv1a_etag(APP_CSS.as_bytes()),
            js_etag: fnv1a_etag(APP_JS.as_bytes()),
            favicon_etag: fnv1a_etag(FAVICON_SVG.as_bytes()),
            bench_running: Mutex::new(false),
            latest_bench: Mutex::new(Some(
                r#"{"workloads":[{"id":"a","name":"Allocation Heavy","arenix_median_ns":0.97,"arenix_p95_ns":1.05,"pmr_median_ns":3.59,"malloc_median_ns":26.04,"speedup_vs_pmr":3.70}],"scaling":[{"threads":4,"arenix_m_ops":1560.9,"arenix_efficiency_pct":89.0,"malloc_m_ops":54.8,"malloc_efficiency_pct":94.1}]}"#.to_string(),
            )),
            live_child: Mutex::new(None),
            status_cache: Mutex::new(None),
            cache_hits: AtomicU64::new(0),
            cache_misses: AtomicU64::new(0),
            not_modified_304: AtomicU64::new(0),
            tmpfs_hits: AtomicU64::new(0),
            tmpfs_misses: AtomicU64::new(0),
            sse_clients: AtomicUsize::new(0),
            active_workers: AtomicUsize::new(0),
            shutdown: AtomicBool::new(false),
        });
        let st = Arc::clone(&state);
        let handle = thread::spawn(move || {
            if let Ok((mut s, _)) = listener.accept() {
                handle_connection(&mut s, &st);
            }
        });
        let mut client = TcpStream::connect(addr).expect("connect");
        let req1 = format!(
            "GET /api/health HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\nConnection: keep-alive\r\n\r\n",
            port, token
        );
        let req2 = format!(
            "POST /api/bench/export HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX-Arenix-Token: {}\r\nContent-Type: application/json\r\nContent-Length: 18\r\nConnection: close\r\n\r\n{{\"format\":\"latex\"}}",
            port, token
        );
        client.write_all(req1.as_bytes()).unwrap();
        client.write_all(req2.as_bytes()).unwrap();
        let mut resp = String::new();
        client.read_to_string(&mut resp).unwrap();
        handle.join().unwrap();
        assert!(resp.contains("Connection: keep-alive"), "expected keep-alive on first response");
        assert!(resp.contains("Workload G Multi-Threaded Scaling"), "expected Workload G LaTeX table");
        assert!(resp.contains("1560.9 & 89.0\\%"), "expected scaling row in LaTeX export");
    }
}
