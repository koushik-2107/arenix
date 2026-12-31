/// Minimal dependency-free JSON utilities for escaping output and extracting
/// simple scalar fields from flat local JSON request bodies and telemetry snapshots.
pub fn escape(input: &str) -> String {
    let mut out = String::with_capacity(input.len() + 8);
    for ch in input.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out
}

fn find_key_value_start<'a>(json: &'a str, key: &str) -> Option<&'a str> {
    let bytes = json.as_bytes();
    let needle = key.as_bytes();
    let target_depth = if bytes.iter().find(|b| !b.is_ascii_whitespace()) == Some(&b'{') {
        1usize
    } else {
        0usize
    };
    let mut depth = 0usize;
    let mut i = 0usize;
    let mut in_str = false;
    let mut escaped = false;

    while i < bytes.len() {
        let b = bytes[i];
        if in_str {
            if escaped {
                escaped = false;
            } else if b == b'\\' {
                escaped = true;
            } else if b == b'"' {
                in_str = false;
            }
            i += 1;
            continue;
        }
        match b {
            b'"' => {
                if depth == target_depth {
                    let start = i + 1;
                    let end = start + needle.len();
                    if end < bytes.len() && &bytes[start..end] == needle && bytes[end] == b'"' {
                        let rest = json[end + 1..].trim_start();
                        if let Some(val) = rest.strip_prefix(':') {
                            return Some(val.trim_start());
                        }
                    }
                }
                in_str = true;
            }
            b'{' | b'[' => depth += 1,
            b'}' | b']' => {
                depth = depth.saturating_sub(1);
            }
            _ => {}
        }
        i += 1;
    }
    None
}

pub fn get_str(json: &str, key: &str) -> Option<String> {
    let rest = find_key_value_start(json, key)?;
    let inner = rest.strip_prefix('"')?;
    let mut out = String::new();
    let mut chars = inner.chars();
    while let Some(c) = chars.next() {
        match c {
            '"' => return Some(out),
            '\\' => {
                if let Some(esc) = chars.next() {
                    match esc {
                        '"' => out.push('"'),
                        '\\' => out.push('\\'),
                        'n' => out.push('\n'),
                        'r' => out.push('\r'),
                        't' => out.push('\t'),
                        other => out.push(other),
                    }
                }
            }
            other => out.push(other),
        }
    }
    None
}

pub fn get_u64(json: &str, key: &str) -> Option<u64> {
    let rest = find_key_value_start(json, key)?;
    let end = rest
        .find(|c: char| !c.is_ascii_digit())
        .unwrap_or(rest.len());
    if end == 0 {
        return None;
    }
    rest[..end].parse::<u64>().ok()
}

pub fn get_bool(json: &str, key: &str) -> Option<bool> {
    let rest = find_key_value_start(json, key)?;
    if rest.starts_with("true") {
        Some(true)
    } else if rest.starts_with("false") {
        Some(false)
    } else {
        None
    }
}

pub fn get_f64(json: &str, key: &str) -> Option<f64> {
    let rest = find_key_value_start(json, key)?;
    let end = rest
        .find(|c: char| !(c.is_ascii_digit() || matches!(c, '.' | '-' | '+' | 'e' | 'E')))
        .unwrap_or(rest.len());
    if end == 0 {
        return None;
    }
    rest[..end].parse::<f64>().ok()
}

/// Extracts a top-level nested JSON object slice `{ ... }` for a named field.
pub fn get_object<'a>(json: &'a str, key: &str) -> Option<&'a str> {
    let rest = find_key_value_start(json, key)?;
    let bytes = rest.as_bytes();
    if bytes.first() != Some(&b'{') {
        return None;
    }
    let mut i = 0usize;
    let mut in_str = false;
    let mut escaped = false;
    let mut depth = 0usize;
    while i < bytes.len() {
        let b = bytes[i];
        if in_str {
            if escaped {
                escaped = false;
            } else if b == b'\\' {
                escaped = true;
            } else if b == b'"' {
                in_str = false;
            }
        } else {
            match b {
                b'"' => in_str = true,
                b'{' => depth += 1,
                b'}' => {
                    depth = depth.saturating_sub(1);
                    if depth == 0 {
                        return Some(&rest[..=i]);
                    }
                }
                _ => {}
            }
        }
        i += 1;
    }
    None
}

/// Extracts top-level JSON object slices `{ ... }` inside a named JSON array field.
pub fn extract_objects<'a>(json: &'a str, array_key: &str) -> Vec<&'a str> {
    let mut out = Vec::new();
    let rest = match find_key_value_start(json, array_key) {
        Some(r) => r,
        None => return out,
    };
    let bytes = rest.as_bytes();
    if bytes.first() != Some(&b'[') {
        return out;
    }
    let mut i = 1usize;
    let mut in_str = false;
    let mut escaped = false;
    let mut obj_depth = 0usize;
    let mut obj_start = 0usize;
    while i < bytes.len() {
        let b = bytes[i];
        if in_str {
            if escaped {
                escaped = false;
            } else if b == b'\\' {
                escaped = true;
            } else if b == b'"' {
                in_str = false;
            }
        } else {
            match b {
                b'"' => in_str = true,
                b'{' => {
                    if obj_depth == 0 {
                        obj_start = i;
                    }
                    obj_depth += 1;
                }
                b'}' => {
                    if obj_depth > 0 {
                        obj_depth -= 1;
                        if obj_depth == 0 {
                            out.push(&rest[obj_start..=i]);
                        }
                    }
                }
                b']' if obj_depth == 0 => break,
                _ => {}
            }
        }
        i += 1;
    }
    out
}
