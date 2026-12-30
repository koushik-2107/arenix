//! Platform-isolated host memory, cgroup, UID, and perf detection helpers.
//! Linux is fully implemented; macOS and Windows stubs provide a clean porting seam.

pub struct HostMemory {
    pub total_kib: u64,
    pub available_kib: u64,
    pub used_kib: u64,
    pub swap_total_kib: u64,
    pub swap_free_kib: u64,
    pub used_pct: f64,
}

pub struct CgroupMemory {
    pub active: bool,
    pub current_bytes: u64,
    pub max_bytes: Option<u64>, // None = "max" (unlimited)
    pub swap_current_bytes: u64,
    pub swap_max_bytes: Option<u64>,
    pub file_cache_bytes: u64,
    pub anon_bytes: u64,
    pub used_pct: f64,
    pub tmpfs_cache_active: bool,
}

#[cfg(target_os = "linux")]
mod platform {
    use super::{CgroupMemory, HostMemory};
    use std::fs;
    use std::path::Path;

    pub fn current_uid() -> u32 {
        // Parse real UID from /proc/self/status (zero unsafe / zero libc crate!)
        if let Ok(content) = fs::read_to_string("/proc/self/status") {
            for line in content.lines() {
                if let Some(rest) = line.strip_prefix("Uid:") {
                    if let Some(uid_str) = rest.split_whitespace().next() {
                        if let Ok(uid) = uid_str.parse::<u32>() {
                            return uid;
                        }
                    }
                }
            }
        }
        0
    }

    pub fn pid_exists(pid: u64) -> bool {
        pid > 0 && Path::new(&format!("/proc/{}", pid)).exists()
    }

    pub fn read_host_memory() -> HostMemory {
        let mut mem = HostMemory {
            total_kib: 0,
            available_kib: 0,
            used_kib: 0,
            swap_total_kib: 0,
            swap_free_kib: 0,
            used_pct: 0.0,
        };
        if let Ok(content) = fs::read_to_string("/proc/meminfo") {
            for line in content.lines() {
                let mut it = line.split_whitespace();
                let key = it.next().unwrap_or("");
                let val = it.next().and_then(|v| v.parse::<u64>().ok()).unwrap_or(0);
                match key {
                    "MemTotal:" => mem.total_kib = val,
                    "MemAvailable:" => mem.available_kib = val,
                    "SwapTotal:" => mem.swap_total_kib = val,
                    "SwapFree:" => mem.swap_free_kib = val,
                    _ => {}
                }
            }
        }
        mem.used_kib = mem.total_kib.saturating_sub(mem.available_kib);
        if mem.total_kib > 0 {
            mem.used_pct = (mem.used_kib as f64 / mem.total_kib as f64) * 100.0;
        }
        mem
    }

    fn read_u64_file(path: &str) -> Option<u64> {
        let raw = fs::read_to_string(path).ok()?;
        let t = raw.trim();
        if t == "max" || t.is_empty() {
            return None;
        }
        t.parse::<u64>().ok()
    }

    pub fn read_cgroup_memory() -> CgroupMemory {
        let current = read_u64_file("/sys/fs/cgroup/memory.current");
        let max_raw = fs::read_to_string("/sys/fs/cgroup/memory.max").ok();
        let max_bytes = max_raw
            .as_deref()
            .map(|s| s.trim())
            .filter(|s| !s.is_empty() && *s != "max")
            .and_then(|s| s.parse::<u64>().ok());

        let swap_current_bytes = read_u64_file("/sys/fs/cgroup/memory.swap.current").unwrap_or(0);
        let swap_max_bytes = read_u64_file("/sys/fs/cgroup/memory.swap.max");

        let mut file_cache_bytes = 0u64;
        let mut anon_bytes = 0u64;
        if let Ok(stat_raw) = fs::read_to_string("/sys/fs/cgroup/memory.stat") {
            for line in stat_raw.lines() {
                let mut it = line.split_whitespace();
                let k = it.next().unwrap_or("");
                let v = it.next().and_then(|s| s.parse::<u64>().ok()).unwrap_or(0);
                match k {
                    "file" => file_cache_bytes = v,
                    "anon" => anon_bytes = v,
                    _ => {}
                }
            }
        }

        let tmpfs_cache_active = fs::read_to_string("/proc/mounts")
            .map(|m| m.lines().any(|l| l.contains(" /tmp/arenix-cache tmpfs ")))
            .unwrap_or(false);

        let current_bytes = current.unwrap_or(0);
        let used_pct = match max_bytes {
            Some(m) if m > 0 => (current_bytes as f64 / m as f64) * 100.0,
            _ => 0.0,
        };

        CgroupMemory {
            active: current.is_some(),
            current_bytes,
            max_bytes,
            swap_current_bytes,
            swap_max_bytes,
            file_cache_bytes,
            anon_bytes,
            used_pct,
            tmpfs_cache_active,
        }
    }

    fn has_perf_capability() -> bool {
        if current_uid() == 0 {
            return true;
        }
        if let Ok(content) = fs::read_to_string("/proc/self/status") {
            for line in content.lines() {
                if let Some(rest) = line.strip_prefix("CapEff:") {
                    if let Ok(cap_eff) = u64::from_str_radix(rest.trim(), 16) {
                        const CAP_SYS_ADMIN: u64 = 1u64 << 21;
                        const CAP_PERFMON: u64 = 1u64 << 38;
                        return (cap_eff & (CAP_SYS_ADMIN | CAP_PERFMON)) != 0;
                    }
                }
            }
        }
        false
    }

    pub fn detect_perf_status() -> (String, String) {
        match fs::read_to_string("/proc/sys/kernel/perf_event_paranoid") {
            Ok(raw) => {
                let lvl = raw.trim().parse::<i32>().unwrap_or(99);
                if lvl >= 3 && !has_perf_capability() {
                    (
                        "UNKNOWN".to_string(),
                        format!(
                            "restricted (perf_event_paranoid={}; CAP_PERFMON/root or <=2 needed)",
                            lvl
                        ),
                    )
                } else {
                    ("OK".to_string(), format!("available (perf_event_paranoid={})", lvl))
                }
            }
            Err(_) => ("UNKNOWN".to_string(), "perf_event_paranoid unreadable".to_string()),
        }
    }
}

#[cfg(target_os = "macos")]
mod platform {
    use super::{CgroupMemory, HostMemory};

    pub fn current_uid() -> u32 {
        0 // Stub: implement via sysctl / getuid when targeting macOS.
    }

    pub fn pid_exists(_pid: u64) -> bool {
        false
    }

    pub fn read_host_memory() -> HostMemory {
        // Stub: implement via host_statistics64(mach_host_self(), HOST_VM_INFO64, ...).
        HostMemory {
            total_kib: 0,
            available_kib: 0,
            used_kib: 0,
            swap_total_kib: 0,
            swap_free_kib: 0,
            used_pct: 0.0,
        }
    }

    pub fn read_cgroup_memory() -> CgroupMemory {
        CgroupMemory {
            active: false,
            current_bytes: 0,
            max_bytes: None,
            swap_current_bytes: 0,
            swap_max_bytes: None,
            file_cache_bytes: 0,
            anon_bytes: 0,
            used_pct: 0.0,
            tmpfs_cache_active: false,
        }
    }

    pub fn detect_perf_status() -> (String, String) {
        ("UNKNOWN".to_string(), "macOS perf stub (not implemented)".to_string())
    }
}

#[cfg(not(any(target_os = "linux", target_os = "macos")))]
mod platform {
    use super::{CgroupMemory, HostMemory};

    pub fn current_uid() -> u32 {
        0
    }

    pub fn pid_exists(_pid: u64) -> bool {
        false
    }

    pub fn read_host_memory() -> HostMemory {
        // Windows stub: implement via GlobalMemoryStatusEx.
        HostMemory {
            total_kib: 0,
            available_kib: 0,
            used_kib: 0,
            swap_total_kib: 0,
            swap_free_kib: 0,
            used_pct: 0.0,
        }
    }

    pub fn read_cgroup_memory() -> CgroupMemory {
        CgroupMemory {
            active: false,
            current_bytes: 0,
            max_bytes: None,
            swap_current_bytes: 0,
            swap_max_bytes: None,
            file_cache_bytes: 0,
            anon_bytes: 0,
            used_pct: 0.0,
            tmpfs_cache_active: false,
        }
    }

    pub fn detect_perf_status() -> (String, String) {
        ("UNKNOWN".to_string(), "non-Linux perf stub (not implemented)".to_string())
    }
}

pub use platform::{
    current_uid, detect_perf_status, pid_exists, read_cgroup_memory, read_host_memory,
};
