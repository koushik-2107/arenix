use std::fs::File;
use std::io::Read;
use std::net::IpAddr;

/// Generates a 256-bit (64 hex chars) cryptographic random token from /dev/urandom.
pub fn generate_token() -> Result<String, String> {
    let mut buf = [0u8; 32];
    let mut f = File::open("/dev/urandom")
        .map_err(|e| format!("failed to open /dev/urandom: {}", e))?;
    f.read_exact(&mut buf)
        .map_err(|e| format!("failed to read random bytes: {}", e))?;
    let mut hex = String::with_capacity(64);
    for b in buf {
        hex.push_str(&format!("{:02x}", b));
    }
    Ok(hex)
}

/// Constant-time string comparison to avoid timing leaks on token checks.
pub fn ct_eq(a: &str, b: &str) -> bool {
    let ab = a.as_bytes();
    let bb = b.as_bytes();
    if ab.len() != bb.len() {
        return false;
    }
    let mut diff: u8 = 0;
    for (&x, &y) in ab.iter().zip(bb.iter()) {
        diff |= x ^ y;
    }
    diff == 0
}

/// Enforces strictly loopback-only bind addresses so no external host can reach the UI.
pub fn validate_loopback_ip(ip_str: &str) -> Result<IpAddr, String> {
    let ip: IpAddr = ip_str
        .parse()
        .map_err(|_| format!("invalid IP address: {}", ip_str))?;
    if !ip.is_loopback() {
        return Err(format!(
            "refusing non-loopback bind address '{}' — Arenix Studio is strictly local-only (use 127.0.0.1 or ::1)",
            ip_str
        ));
    }
    Ok(ip)
}

/// Validates HTTP Host header against expected loopback origins to prevent DNS rebinding.
pub fn is_valid_host(host: &str, port: u16) -> bool {
    let h = host.trim().to_ascii_lowercase();
    h == format!("127.0.0.1:{}", port)
        || h == format!("localhost:{}", port)
        || h == format!("[::1]:{}", port)
}

/// Validates Origin header on state-changing requests (CSRF defense).
pub fn is_valid_origin(origin: Option<&str>, port: u16) -> bool {
    match origin {
        None => true, // Non-browser local CLI callers with X-Arenix-Token
        Some(orig) => {
            let o = orig.trim().to_ascii_lowercase();
            o == format!("http://127.0.0.1:{}", port)
                || o == format!("http://localhost:{}", port)
                || o == format!("http://[::1]:{}", port)
        }
    }
}

/// Validates Sec-Fetch-Site when sent by modern browsers.
pub fn is_valid_fetch_site(val: Option<&str>) -> bool {
    match val {
        None => true,
        Some(s) => {
            let v = s.trim().to_ascii_lowercase();
            v == "same-origin" || v == "none"
        }
    }
}

/// Extracts session token from `arenix_session=...` Cookie header.
pub fn extract_cookie_token(cookie_header: Option<&str>) -> Option<String> {
    let raw = cookie_header?;
    for part in raw.split(';') {
        let trimmed = part.trim();
        if let Some(val) = trimmed.strip_prefix("arenix_session=") {
            if !val.is_empty() && val.len() <= 128 && val.bytes().all(|b| b.is_ascii_hexdigit()) {
                return Some(val.to_string());
            }
        }
    }
    None
}

/// Strict allowlists for subprocess parameters (no shell, no arbitrary strings).
pub fn sanitize_workload(val: &str) -> Result<&'static str, &'static str> {
    match val {
        "all" => Ok("all"),
        "a" => Ok("a"),
        "b" => Ok("b"),
        "c" => Ok("c"),
        "d" => Ok("d"),
        "e" => Ok("e"),
        "f" => Ok("f"),
        "g" => Ok("g"),
        _ => Err("invalid workload (expected all|a|b|c|d|e|f|g)"),
    }
}

pub fn sanitize_policy(val: &str) -> Result<&'static str, &'static str> {
    match val {
        "none" => Ok("none"),
        "fixed" => Ok("fixed"),
        "geometric2x" => Ok("geometric2x"),
        _ => Err("invalid policy (expected none|fixed|geometric2x)"),
    }
}

pub fn sanitize_stat_workload(val: &str) -> Result<&'static str, &'static str> {
    match val {
        "mixed" => Ok("mixed"),
        "a" => Ok("a"),
        _ => Err("invalid simulation workload (expected mixed|a)"),
    }
}

pub fn is_safe_filename(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= 96
        && !name.contains("..")
        && !name.contains('/')
        && !name.contains('\\')
        && name.ends_with(".json")
        && name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-' | b'.'))
}

pub const CSP_HEADER: &str =
    "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; font-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'";
