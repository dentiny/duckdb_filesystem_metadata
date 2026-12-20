use std::env;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

pub fn to_epoch(t: SystemTime) -> (i64, i64) {
    match t.duration_since(UNIX_EPOCH) {
        Ok(d) => (d.as_secs() as i64, d.subsec_nanos() as i64),
        Err(e) => (-(e.duration().as_secs() as i64), 0),
    }
}

pub fn from_epoch(sec: i64, nsec: i64) -> Option<SystemTime> {
    let nanos = u32::try_from(nsec).unwrap_or(0);
    if sec >= 0 {
        UNIX_EPOCH.checked_add(Duration::new(sec as u64, nanos))
    } else {
        UNIX_EPOCH.checked_sub(Duration::new(sec.unsigned_abs(), 0))
    }
}

pub fn to_epoch_ns(t: SystemTime) -> i64 {
    let (sec, nsec) = to_epoch(t);
    sec.saturating_mul(1_000_000_000).saturating_add(nsec)
}

pub fn normalize_local(raw: &str) -> String {
    let is_abs = raw.starts_with('/');
    let parts: Vec<&str> = raw.split('/').filter(|p| !p.is_empty() && *p != ".").collect();
    match (is_abs, parts.is_empty()) {
        (true, true) => "/".to_owned(),
        (false, true) => ".".to_owned(),
        (true, false) => format!("/{}", parts.join("/")),
        (false, false) => parts.join("/"),
    }
}

pub fn join_local(root: &str, rel: &str) -> String {
    if rel.is_empty() {
        root.to_owned()
    } else if root == "/" {
        format!("/{rel}")
    } else if root == "." {
        rel.to_owned()
    } else {
        format!("{root}/{rel}")
    }
}

pub fn object_uri(scheme: &str, bucket: &str, key: &str) -> String {
    let k = key.trim_matches('/');
    if k.is_empty() {
        format!("{scheme}://{bucket}")
    } else {
        format!("{scheme}://{bucket}/{k}")
    }
}

pub fn config_or_env(opt: &Option<String>, key: &str) -> Option<String> {
    opt.clone()
        .or_else(|| env::var(key).ok())
        .filter(|s| !s.is_empty())
}
