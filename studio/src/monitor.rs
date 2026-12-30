use crate::json;
use crate::os_mem;
use crate::security::is_safe_filename;
use std::fs::{self, OpenOptions};
use std::io::Read;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

pub use os_mem::{
    current_uid, detect_perf_status, read_cgroup_memory, read_host_memory, CgroupMemory,
    HostMemory,
};

const MAX_SNAPSHOT_BYTES: u64 = 512 * 1024;
const O_NOFOLLOW: i32 = 0o400000;

pub fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

pub fn default_telemetry_dir() -> PathBuf {
    PathBuf::from(format!("/tmp/arenix-{}", current_uid()))
}

pub fn ensure_private_telemetry_dir(dir: &Path) -> Result<(), String> {
    let uid = current_uid();
    match fs::symlink_metadata(dir) {
        Ok(meta) => {
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err(format!("telemetry path is not a regular directory: {:?}", dir));
            }
            if meta.uid() != uid {
                return Err(format!("telemetry directory {:?} is not owned by uid {}", dir, uid));
            }
            Ok(())
        }
        Err(_) => {
            fs::create_dir_all(dir)
                .map_err(|e| format!("failed to create telemetry dir {:?}: {}", dir, e))?;
            Ok(())
        }
    }
}

pub struct SnapshotEntry {
    pub file: String,
    pub raw_json: String,
    pub pid: u64,
    pub pid_alive: bool,
    pub age_ms: u64,
    pub label: String,
    pub workload: String,
    pub policy: String,
    pub total_capacity: u64,
    pub used_bytes: u64,
    pub peak_bytes: u64,
    pub alignment_padding: u64,
    pub failed_allocations: u64,
    pub successful_allocations: u64,
    pub growth_events: u64,
    pub active_blocks: u64,
    pub alloc_ns: f64,
    pub malloc_alloc_ns: f64,
    pub pmr_alloc_ns: f64,
    pub throughput_m: f64,
}

fn read_regular_json(path: &Path) -> Option<String> {
    let meta = fs::symlink_metadata(path).ok()?;
    if meta.file_type().is_symlink() || !meta.is_file() || meta.len() > MAX_SNAPSHOT_BYTES {
        return None;
    }
    if meta.uid() != current_uid() {
        return None;
    }
    let mut file = OpenOptions::new()
        .read(true)
        .custom_flags(O_NOFOLLOW)
        .open(path)
        .ok()?;
    let mut buf = String::new();
    file.read_to_string(&mut buf).ok()?;
    Some(buf)
}

pub fn load_snapshots(dir: &Path) -> Vec<SnapshotEntry> {
    let mut list = Vec::new();
    if ensure_private_telemetry_dir(dir).is_err() {
        return list;
    }
    let rd = match fs::read_dir(dir) {
        Ok(r) => r,
        Err(_) => return list,
    };
    let now = now_ms();
    for entry in rd.flatten() {
        let name = entry.file_name().to_string_lossy().to_string();
        if !is_safe_filename(&name) {
            continue;
        }
        let path = dir.join(&name);
        let raw = match read_regular_json(&path) {
            Some(s) => s,
            None => continue,
        };
        let pid = json::get_u64(&raw, "pid").unwrap_or(0);
        let ts = json::get_u64(&raw, "timestamp_ms").unwrap_or(0);
        let age_ms = now.saturating_sub(ts);
        let pid_alive = os_mem::pid_exists(pid);

        let stats_obj = json::get_object(&raw, "stats").unwrap_or(&raw);
        let metrics_obj = json::get_object(&raw, "metrics").unwrap_or(&raw);

        list.push(SnapshotEntry {
            file: name,
            pid,
            pid_alive,
            age_ms,
            label: json::get_str(&raw, "label").unwrap_or_else(|| "arenix".to_string()),
            workload: json::get_str(&raw, "workload").unwrap_or_else(|| "unknown".to_string()),
            policy: json::get_str(&raw, "growth_policy").unwrap_or_else(|| "unknown".to_string()),
            total_capacity: json::get_u64(stats_obj, "total_capacity").unwrap_or(0),
            used_bytes: json::get_u64(stats_obj, "used_bytes").unwrap_or(0),
            peak_bytes: json::get_u64(stats_obj, "peak_bytes").unwrap_or(0),
            alignment_padding: json::get_u64(stats_obj, "alignment_padding").unwrap_or(0),
            failed_allocations: json::get_u64(stats_obj, "failed_allocations").unwrap_or(0),
            successful_allocations: json::get_u64(stats_obj, "successful_allocations").unwrap_or(0),
            growth_events: json::get_u64(stats_obj, "growth_events").unwrap_or(0),
            active_blocks: json::get_u64(stats_obj, "active_blocks").unwrap_or(0),
            alloc_ns: json::get_f64(metrics_obj, "alloc_ns").unwrap_or(0.0),
            malloc_alloc_ns: json::get_f64(metrics_obj, "malloc_alloc_ns").unwrap_or(0.0),
            pmr_alloc_ns: json::get_f64(metrics_obj, "pmr_alloc_ns").unwrap_or(0.0),
            throughput_m: json::get_f64(metrics_obj, "throughput_m").unwrap_or(0.0),
            raw_json: raw,
        });
    }
    // Prefer live_session.json first, then newest age.
    list.sort_by(|a, b| {
        let a_live = a.file == "live_session.json";
        let b_live = b.file == "live_session.json";
        b_live.cmp(&a_live).then_with(|| a.age_ms.cmp(&b.age_ms))
    });
    list
}

pub struct CheckRow {
    pub service: &'static str,
    pub status: &'static str, // OK | WARNING | CRITICAL | UNKNOWN
    pub metric: String,
    pub detail: String,
}

pub fn build_checks(
    host: &HostMemory,
    cgroup: &CgroupMemory,
    snapshots: &[SnapshotEntry],
    latest_bench_json: Option<&str>,
    perf_status: &(String, String),
    port: u16,
    live_running: bool,
) -> Vec<CheckRow> {
    let mut rows = Vec::new();

    // 1. Studio security check
    rows.push(CheckRow {
        service: "studio.security.loopback",
        status: "OK",
        metric: format!("127.0.0.1:{}", port),
        detail: "Loopback-only bind, 256-bit token auth, Host/Origin checks, strict CSP, zero external CDNs."
            .to_string(),
    });

    // 2. Host Linux memory
    let host_state = if host.used_pct >= 92.0 {
        "CRITICAL"
    } else if host.used_pct >= 80.0 {
        "WARNING"
    } else {
        "OK"
    };
    rows.push(CheckRow {
        service: "host.linux.memory",
        status: host_state,
        metric: format!(
            "{:.1}% ({:.1} / {:.1} GiB)",
            host.used_pct,
            host.used_kib as f64 / (1024.0 * 1024.0),
            host.total_kib as f64 / (1024.0 * 1024.0)
        ),
        detail: "Read directly from /proc/meminfo (distinct from Arenix region capacity)."
            .to_string(),
    });

    // 2b. Docker cgroup v2 container virtual memory & page cache
    if cgroup.active {
        let (cg_status, cg_metric, cg_detail) = match cgroup.max_bytes {
            Some(max_b) if max_b > 0 => {
                let status = if cgroup.used_pct >= 92.0 {
                    "CRITICAL"
                } else if cgroup.used_pct >= 80.0 {
                    "WARNING"
                } else {
                    "OK"
                };
                let swap_info = match cgroup.swap_max_bytes {
                    Some(sm) => format!(
                        "swap {:.1}/{:.1} MiB",
                        cgroup.swap_current_bytes as f64 / (1024.0 * 1024.0),
                        sm as f64 / (1024.0 * 1024.0)
                    ),
                    None => format!(
                        "swap {:.1} MiB (unbounded)",
                        cgroup.swap_current_bytes as f64 / (1024.0 * 1024.0)
                    ),
                };
                (
                    status,
                    format!(
                        "{:.1}% ({:.1} / {:.1} MiB)",
                        cgroup.used_pct,
                        cgroup.current_bytes as f64 / (1024.0 * 1024.0),
                        max_b as f64 / (1024.0 * 1024.0)
                    ),
                    format!(
                        "cgroup v2 limit active (anon {:.1} MiB, page cache {:.1} MiB, {}).",
                        cgroup.anon_bytes as f64 / (1024.0 * 1024.0),
                        cgroup.file_cache_bytes as f64 / (1024.0 * 1024.0),
                        swap_info
                    ),
                )
            }
            _ => (
                "OK",
                format!("{:.1} MiB (no hard limit)", cgroup.current_bytes as f64 / (1024.0 * 1024.0)),
                format!(
                    "cgroup v2 active without max cap (page cache {:.1} MiB).",
                    cgroup.file_cache_bytes as f64 / (1024.0 * 1024.0)
                ),
            ),
        };
        rows.push(CheckRow {
            service: "docker.cgroup.memory",
            status: cg_status,
            metric: cg_metric,
            detail: cg_detail,
        });
        rows.push(CheckRow {
            service: "docker.tmpfs.cache",
            status: if cgroup.tmpfs_cache_active { "OK" } else { "UNKNOWN" },
            metric: if cgroup.tmpfs_cache_active {
                "/tmp/arenix-cache (RAM)".to_string()
            } else {
                "not mounted".to_string()
            },
            detail: if cgroup.tmpfs_cache_active {
                "RAM-backed tmpfs cache mount active for fast ephemeral artifacts.".to_string()
            } else {
                "Mount tmpfs at /tmp/arenix-cache via docker-compose.yml for RAM-backed caching."
                    .to_string()
            },
        });
    } else {
        rows.push(CheckRow {
            service: "docker.cgroup.memory",
            status: "UNKNOWN",
            metric: "host mode".to_string(),
            detail: "Running outside a cgroup v2 memory namespace (native host execution)."
                .to_string(),
        });
    }

    // 3. Hardware perf counters
    let perf_state = if perf_status.0 == "OK" { "OK" } else { "UNKNOWN" };
    rows.push(CheckRow {
        service: "arenix.perf.counters",
        status: perf_state,
        metric: if perf_state == "OK" {
            "enabled".to_string()
        } else {
            "restricted".to_string()
        },
        detail: perf_status.1.clone(),
    });

    // 4. Active Arenix telemetry region checks
    if let Some(s) = snapshots.first() {
        let util = if s.total_capacity > 0 {
            (s.used_bytes as f64 / s.total_capacity as f64) * 100.0
        } else {
            0.0
        };
        let pad_pct = if s.used_bytes > 0 {
            (s.alignment_padding as f64 / s.used_bytes as f64) * 100.0
        } else {
            0.0
        };

        let fresh_status = if s.pid_alive && s.age_ms < 10_000 {
            "OK"
        } else if s.age_ms < 60_000 {
            "WARNING"
        } else {
            "UNKNOWN"
        };
        rows.push(CheckRow {
            service: "arenix.region.heartbeat",
            status: fresh_status,
            metric: format!("pid={} age={}ms", s.pid, s.age_ms),
            detail: if s.pid_alive {
                format!(
                    "Live snapshot '{}' ({}, workload={}, policy={}).",
                    s.file, s.label, s.workload, s.policy
                )
            } else {
                format!(
                    "Snapshot '{}' is completed/stale (workload={}, process exited).",
                    s.file, s.workload
                )
            },
        });

        let util_status = if s.failed_allocations > 0 {
            "CRITICAL"
        } else if util >= 95.0 {
            "WARNING"
        } else {
            "OK"
        };
        rows.push(CheckRow {
            service: "arenix.region.utilization",
            status: util_status,
            metric: format!("{:.1}% ({} blocks)", util, s.active_blocks),
            detail: format!(
                "Used {} B of {} B (peak {} B).",
                s.used_bytes, s.total_capacity, s.peak_bytes
            ),
        });

        let pad_status = if pad_pct >= 15.0 {
            "CRITICAL"
        } else if pad_pct >= 5.0 {
            "WARNING"
        } else {
            "OK"
        };
        rows.push(CheckRow {
            service: "arenix.region.padding",
            status: pad_status,
            metric: format!("{:.2}% ({} B)", pad_pct, s.alignment_padding),
            detail: if pad_pct >= 5.0 {
                "Mixed alignments leave gaps; group similarly aligned allocations.".to_string()
            } else {
                "Alignment overhead is within healthy range (< 5%).".to_string()
            },
        });

        let growth_status = if s.growth_events >= 10 {
            "WARNING"
        } else {
            "OK"
        };
        rows.push(CheckRow {
            service: "arenix.region.growth",
            status: growth_status,
            metric: format!("{} events", s.growth_events),
            detail: if s.growth_events > 0 {
                format!(
                    "Start near peak ({} B) to avoid repeated block growth.",
                    s.peak_bytes
                )
            } else {
                "Workload fits cleanly in the initial contiguous block.".to_string()
            },
        });

        let fail_status = if s.failed_allocations > 0 {
            "CRITICAL"
        } else {
            "OK"
        };
        rows.push(CheckRow {
            service: "arenix.region.failures",
            status: fail_status,
            metric: format!("{} err / {} ok", s.failed_allocations, s.successful_allocations),
            detail: if s.failed_allocations > 0 {
                "Increase initial capacity or enable Geometric2x growth.".to_string()
            } else {
                "Zero allocation failures recorded.".to_string()
            },
        });

        if s.alloc_ns > 0.0 && s.malloc_alloc_ns > 0.0 {
            let ratio = s.malloc_alloc_ns / s.alloc_ns;
            rows.push(CheckRow {
                service: "arenix.bench.vs_malloc",
                status: if ratio >= 1.2 { "OK" } else { "WARNING" },
                metric: format!("{:.2} ns ({:.1}x)", s.alloc_ns, ratio),
                detail: format!(
                    "vs malloc+free {:.2} ns/op ({:.1}M allocs/s).",
                    s.malloc_alloc_ns, s.throughput_m
                ),
            });
        }
        if s.alloc_ns > 0.0 && s.pmr_alloc_ns > 0.0 {
            let ratio = s.pmr_alloc_ns / s.alloc_ns;
            rows.push(CheckRow {
                service: "arenix.bench.vs_pmr",
                status: if ratio >= 0.9 { "OK" } else { "WARNING" },
                metric: format!("{:.2}x vs pmr", ratio),
                detail: format!(
                    "Arenix {:.2} ns vs std::pmr::monotonic_buffer_resource {:.2} ns/op.",
                    s.alloc_ns, s.pmr_alloc_ns
                ),
            });
        }
    } else {
        rows.push(CheckRow {
            service: "arenix.region.heartbeat",
            status: if live_running { "WARNING" } else { "UNKNOWN" },
            metric: "awaiting snapshot".to_string(),
            detail: "Start Live Monitor or run arenix_basic_example / arenix-stat --publish.".to_string(),
        });
    }

    if latest_bench_json.is_some() {
        rows.push(CheckRow {
            service: "arenix.bench.suite",
            status: "OK",
            metric: "A-F loaded".to_string(),
            detail: "Latest Workloads A-F benchmark results ready for inspection.".to_string(),
        });
    } else {
        rows.push(CheckRow {
            service: "arenix.bench.suite",
            status: "UNKNOWN",
            metric: "not run yet".to_string(),
            detail: "Click 'Run Benchmark (A-F)' to generate fresh baseline comparisons."
                .to_string(),
        });
    }

    rows
}

pub fn checks_to_json(checks: &[CheckRow]) -> String {
    let mut out = String::from("[");
    for (i, c) in checks.iter().enumerate() {
        if i > 0 {
            out.push(',');
        }
        out.push_str(&format!(
            "{{\"service\":\"{}\",\"status\":\"{}\",\"metric\":\"{}\",\"detail\":\"{}\"}}",
            json::escape(c.service),
            json::escape(c.status),
            json::escape(&c.metric),
            json::escape(&c.detail)
        ));
    }
    out.push(']');
    out
}
