use crate::security::CSP_HEADER;
use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpStream;
use std::time::Duration;

pub const MAX_HEADERS: usize = 64;
pub const MAX_HEADER_LINE: usize = 8192;
pub const MAX_BODY_BYTES: usize = 64 * 1024;

pub struct Request {
    pub method: String,
    pub path: String,
    pub query: HashMap<String, String>,
    pub headers: HashMap<String, String>,
    pub body: Vec<u8>,
    pub keep_alive: bool,
}

impl Request {
    pub fn header(&self, name_lower: &str) -> Option<&str> {
        self.headers.get(name_lower).map(|s| s.as_str())
    }
}

pub struct Response {
    pub status: u16,
    pub reason: &'static str,
    pub content_type: &'static str,
    pub extra_headers: Vec<(String, String)>,
    pub body: Vec<u8>,
}

impl Response {
    pub fn json(status: u16, reason: &'static str, body: String) -> Self {
        Self {
            status,
            reason,
            content_type: "application/json; charset=utf-8",
            extra_headers: vec![],
            body: body.into_bytes(),
        }
    }

    pub fn text(status: u16, reason: &'static str, content_type: &'static str, body: &str) -> Self {
        Self {
            status,
            reason,
            content_type,
            extra_headers: vec![],
            body: body.as_bytes().to_vec(),
        }
    }

    pub fn not_modified(extra_headers: Vec<(String, String)>) -> Self {
        Self {
            status: 304,
            reason: "Not Modified",
            content_type: "text/plain; charset=utf-8",
            extra_headers,
            body: Vec::new(),
        }
    }

    pub fn redirect(location: &str, cookie: Option<&str>) -> Self {
        let mut extra = vec![("Location".to_string(), location.to_string())];
        if let Some(c) = cookie {
            extra.push(("Set-Cookie".to_string(), c.to_string()));
        }
        Self {
            status: 302,
            reason: "Found",
            content_type: "text/plain; charset=utf-8",
            extra_headers: extra,
            body: b"Redirecting...".to_vec(),
        }
    }
}

pub fn percent_decode(input: &str) -> String {
    let bytes = input.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' && i + 2 < bytes.len() {
            if let Ok(hex) = std::str::from_utf8(&bytes[i + 1..i + 3]) {
                if let Ok(v) = u8::from_str_radix(hex, 16) {
                    out.push(v);
                    i += 3;
                    continue;
                }
            }
        } else if bytes[i] == b'+' {
            out.push(b' ');
            i += 1;
            continue;
        }
        out.push(bytes[i]);
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

pub fn parse_kv(raw: &str) -> HashMap<String, String> {
    let mut map = HashMap::new();
    for pair in raw.split('&') {
        if pair.is_empty() {
            continue;
        }
        if let Some((k, v)) = pair.split_once('=') {
            map.insert(percent_decode(k), percent_decode(v));
        } else {
            map.insert(percent_decode(pair), String::new());
        }
    }
    map
}

#[cfg(test)]
pub fn read_request(stream: &mut TcpStream) -> Result<Option<Request>, String> {
    let mut reader = BufReader::new(stream);
    read_request_buffered(&mut reader)
}

pub fn read_request_buffered(reader: &mut BufReader<&mut TcpStream>) -> Result<Option<Request>, String> {
    let _ = reader.get_ref().set_read_timeout(Some(Duration::from_secs(5)));
    let _ = reader.get_ref().set_write_timeout(Some(Duration::from_secs(5)));

    let mut request_line = String::new();
    let n = match reader
        .by_ref()
        .take(MAX_HEADER_LINE as u64)
        .read_line(&mut request_line)
    {
        Ok(n) => n,
        // Ignore idle speculative preconnect timeouts or client-closed sockets cleanly
        // instead of emitting spurious HTTP 400 errors down a pooled browser socket.
        Err(e)
            if matches!(
                e.kind(),
                std::io::ErrorKind::TimedOut
                    | std::io::ErrorKind::WouldBlock
                    | std::io::ErrorKind::ConnectionReset
                    | std::io::ErrorKind::BrokenPipe
                    | std::io::ErrorKind::UnexpectedEof
            ) =>
        {
            return Ok(None);
        }
        Err(e) => return Err(format!("read error: {}", e)),
    };
    if n == 0 {
        return Ok(None);
    }
    if n == MAX_HEADER_LINE && !request_line.ends_with('\n') {
        return Err("request line too long".to_string());
    }

    let parts: Vec<&str> = request_line.trim_end().split_whitespace().collect();
    if parts.len() != 3 {
        return Err("malformed request line".to_string());
    }
    let method = parts[0].to_string();
    let target = parts[1];
    let (path, query) = if let Some((p, q)) = target.split_once('?') {
        (p.to_string(), parse_kv(q))
    } else {
        (target.to_string(), HashMap::new())
    };

    let mut headers = HashMap::new();
    for _ in 0..MAX_HEADERS {
        let mut line = String::new();
        let hn = reader
            .by_ref()
            .take(MAX_HEADER_LINE as u64)
            .read_line(&mut line)
            .map_err(|e| format!("header read error: {}", e))?;
        if hn == 0 {
            break;
        }
        if hn == MAX_HEADER_LINE && !line.ends_with('\n') {
            return Err("header line too long".to_string());
        }
        let trimmed = line.trim_end_matches(&['\r', '\n'][..]);
        if trimmed.is_empty() {
            break;
        }
        if let Some((k, v)) = trimmed.split_once(':') {
            headers.insert(k.trim().to_ascii_lowercase(), v.trim().to_string());
        }
    }

    let content_len: usize = match headers.get("content-length") {
        None => 0,
        Some(v) => v
            .parse::<usize>()
            .map_err(|_| "invalid content-length".to_string())?,
    };
    if content_len > MAX_BODY_BYTES {
        return Err("request body too large".to_string());
    }

    let mut body = vec![0u8; content_len];
    if content_len > 0 {
        reader
            .read_exact(&mut body)
            .map_err(|e| format!("body read error: {}", e))?;
    }

    let version = parts[2];
    let keep_alive = match headers.get("connection").map(|s| s.to_ascii_lowercase()) {
        Some(ref c) if c.split(',').any(|t| t.trim() == "close") => false,
        Some(ref c) if c.split(',').any(|t| t.trim() == "keep-alive") => true,
        _ => version == "HTTP/1.1",
    };

    Ok(Some(Request {
        method,
        path,
        query,
        headers,
        body,
        keep_alive,
    }))
}

pub fn write_sse_headers(stream: &mut TcpStream) -> std::io::Result<()> {
    let head = format!(
        "HTTP/1.1 200 OK\r\n\
         Content-Type: text/event-stream; charset=utf-8\r\n\
         Cache-Control: no-cache\r\n\
         Connection: keep-alive\r\n\
         X-Accel-Buffering: no\r\n\
         X-Content-Type-Options: nosniff\r\n\
         X-Frame-Options: DENY\r\n\
         Referrer-Policy: no-referrer\r\n\
         Permissions-Policy: camera=(), microphone=(), geolocation=()\r\n\
         Content-Security-Policy: {}\r\n\r\n",
        CSP_HEADER
    );
    stream.write_all(head.as_bytes())?;
    stream.flush()
}

pub fn write_response(stream: &mut TcpStream, resp: &Response) {
    write_response_conn(stream, resp, false);
}

pub fn write_response_conn(stream: &mut TcpStream, resp: &Response, keep_alive: bool) {
    let has_custom_cc = resp
        .extra_headers
        .iter()
        .any(|(k, _)| k.eq_ignore_ascii_case("cache-control"));
    let cc_line = if has_custom_cc {
        ""
    } else {
        "Cache-Control: no-store\r\n"
    };
    let conn_line = if keep_alive {
        "Connection: keep-alive\r\nKeep-Alive: timeout=5, max=32\r\n"
    } else {
        "Connection: close\r\n"
    };

    let mut head = String::with_capacity(384 + resp.extra_headers.len() * 48);
    use std::fmt::Write as _;
    let _ = write!(
        head,
        "HTTP/1.1 {} {}\r\n\
         Content-Type: {}\r\n\
         Content-Length: {}\r\n\
         {}\
         {}\
         X-Content-Type-Options: nosniff\r\n\
         X-Frame-Options: DENY\r\n\
         Referrer-Policy: no-referrer\r\n\
         Permissions-Policy: camera=(), microphone=(), geolocation=()\r\n\
         Content-Security-Policy: {}\r\n",
        resp.status,
        resp.reason,
        resp.content_type,
        resp.body.len(),
        conn_line,
        cc_line,
        CSP_HEADER
    );
    for (k, v) in &resp.extra_headers {
        head.push_str(k);
        head.push_str(": ");
        head.push_str(v);
        head.push_str("\r\n");
    }
    head.push_str("\r\n");

    // Coalesce headers + body into a single write syscall to avoid split-packet latency.
    if resp.body.is_empty() {
        let _ = stream.write_all(head.as_bytes());
    } else {
        let mut packet = Vec::with_capacity(head.len() + resp.body.len());
        packet.extend_from_slice(head.as_bytes());
        packet.extend_from_slice(&resp.body);
        let _ = stream.write_all(&packet);
    }
    let _ = stream.flush();
}
