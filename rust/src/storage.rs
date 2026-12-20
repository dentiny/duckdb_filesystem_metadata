use std::env;
use std::fs;
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

use futures::TryStreamExt;
use opendal::{EntryMode, ErrorKind, Operator, services::S3};

#[derive(Debug, Clone, Default)]
pub struct StorageConfig {
    pub endpoint: Option<String>,
    pub region: Option<String>,
    pub access_key_id: Option<String>,
    pub secret_access_key: Option<String>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PathKind {
    NotFound = 0,
    File = 1,
    Directory = 2,
}

#[derive(Debug, Clone)]
pub struct StatInfo {
    pub kind: PathKind,
    pub normalized_path: String,
    pub size_bytes: Option<u64>,
    pub created_at_sec: Option<i64>,
    pub modified_at: Option<(i64, i64)>,
}

#[derive(Debug, Clone)]
pub struct ListEntryInfo {
    pub name: String,
    pub path: String,
    pub kind: PathKind,
    pub size_bytes: Option<u64>,
    pub created_at_sec: Option<i64>,
    pub modified_at: Option<(i64, i64)>,
}

#[derive(Debug, Clone)]
pub struct ListResultInfo {
    pub entries: Vec<ListEntryInfo>,
    pub truncated: bool,
}

enum ParsedTarget {
    Local(String),
    Object {
        scheme: String,
        bucket: String,
        key: String,
        explicit_dir: bool,
    },
}

fn system_time_to_sec_nsec(t: SystemTime) -> (i64, i64) {
    match t.duration_since(UNIX_EPOCH) {
        Ok(dur) => (dur.as_secs() as i64, dur.subsec_nanos() as i64),
        Err(err) => {
            let dur = err.duration();
            let secs = dur.as_secs() as i64;
            let nanos = dur.subsec_nanos() as i64;
            if nanos == 0 {
                (-secs, 0)
            } else {
                (-secs - 1, 1_000_000_000 - nanos)
            }
        }
    }
}

fn normalize_local_path(raw: &str) -> String {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return String::new();
    }
    let is_abs = trimmed.starts_with('/');
    let parts: Vec<&str> = trimmed.split('/').filter(|p| !p.is_empty() && *p != ".").collect();
    if parts.is_empty() {
        return if is_abs { "/".to_owned() } else { ".".to_owned() };
    }
    if is_abs {
        format!("/{}", parts.join("/"))
    } else {
        parts.join("/")
    }
}

fn parse_target(raw: &str) -> Result<ParsedTarget, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err("path cannot be empty".to_owned());
    }
    for scheme in ["s3", "oci"] {
        let prefix = format!("{scheme}://");
        if let Some(rest) = trimmed.strip_prefix(&prefix) {
            let explicit_dir = rest.ends_with('/');
            let rest = rest.trim_matches('/');
            if rest.is_empty() {
                return Err(format!("missing bucket name in URI '{trimmed}'"));
            }
            let (bucket, key) = match rest.split_once('/') {
                Some((b, k)) => (
                    b.to_owned(),
                    k.split('/').filter(|p| !p.is_empty()).collect::<Vec<_>>().join("/"),
                ),
                None => (rest.to_owned(), String::new()),
            };
            return Ok(ParsedTarget::Object {
                scheme: scheme.to_owned(),
                bucket,
                key,
                explicit_dir,
            });
        }
    }
    Ok(ParsedTarget::Local(normalize_local_path(trimmed)))
}

fn format_object_path(scheme: &str, bucket: &str, key: &str) -> String {
    let trimmed = key.trim_matches('/');
    if trimmed.is_empty() {
        format!("{scheme}://{bucket}")
    } else {
        format!("{scheme}://{bucket}/{trimmed}")
    }
}

fn build_s3_operator(bucket: &str, config: &StorageConfig) -> Result<Operator, String> {
    let mut builder = S3::default().bucket(bucket);

    let endpoint = config
        .endpoint
        .clone()
        .or_else(|| env::var("AWS_ENDPOINT_URL").ok());
    if let Some(ep) = endpoint.filter(|s| !s.is_empty()) {
        builder = builder.endpoint(&ep);
    }

    let region = config
        .region
        .clone()
        .or_else(|| env::var("AWS_REGION").ok())
        .or_else(|| env::var("AWS_DEFAULT_REGION").ok())
        .unwrap_or_else(|| "us-east-1".to_owned());
    builder = builder.region(&region);

    let access_key = config
        .access_key_id
        .clone()
        .or_else(|| env::var("AWS_ACCESS_KEY_ID").ok());
    if let Some(ak) = access_key.filter(|s| !s.is_empty()) {
        builder = builder.access_key_id(&ak);
    }

    let secret_key = config
        .secret_access_key
        .clone()
        .or_else(|| env::var("AWS_SECRET_ACCESS_KEY").ok());
    if let Some(sk) = secret_key.filter(|s| !s.is_empty()) {
        builder = builder.secret_access_key(&sk);
    }

    Operator::new(builder)
        .map(|op| op.finish())
        .map_err(|e| format!("failed to initialize S3 operator for bucket '{bucket}': {e}"))
}

fn local_stat(normalized: String) -> Result<StatInfo, String> {
    let meta = match fs::metadata(&normalized) {
        Ok(m) => m,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            return Ok(StatInfo {
                kind: PathKind::NotFound,
                normalized_path: normalized,
                size_bytes: None,
                created_at_sec: None,
                modified_at: None,
            });
        }
        Err(e) => return Err(format!("failed to stat '{normalized}': {e}")),
    };

    let created_at_sec = meta.created().ok().map(|t| system_time_to_sec_nsec(t).0);
    let modified_at = meta.modified().ok().map(system_time_to_sec_nsec);
    if meta.is_dir() {
        Ok(StatInfo {
            kind: PathKind::Directory,
            normalized_path: normalized,
            size_bytes: None,
            created_at_sec,
            modified_at,
        })
    } else {
        Ok(StatInfo {
            kind: PathKind::File,
            normalized_path: normalized,
            size_bytes: Some(meta.len()),
            created_at_sec,
            modified_at,
        })
    }
}

fn local_list(normalized: &str, limit: usize) -> Result<ListResultInfo, String> {
    let read_dir =
        fs::read_dir(normalized).map_err(|e| format!("failed to list directory '{normalized}': {e}"))?;
    let mut entries = Vec::new();
    let mut truncated = false;

    for entry_res in read_dir {
        let entry = entry_res.map_err(|e| format!("failed reading entry in '{normalized}': {e}"))?;
        let name = entry.file_name().to_string_lossy().into_owned();
        let entry_path = if normalized == "/" {
            format!("/{name}")
        } else if normalized == "." {
            name.clone()
        } else {
            format!("{normalized}/{name}")
        };
        let Ok(meta) = entry.metadata() else {
            continue;
        };
        let created_at_sec = meta.created().ok().map(|t| system_time_to_sec_nsec(t).0);
        let modified_at = meta.modified().ok().map(system_time_to_sec_nsec);
        let (kind, size_bytes) = if meta.is_dir() {
            (PathKind::Directory, None)
        } else {
            (PathKind::File, Some(meta.len()))
        };
        entries.push(ListEntryInfo {
            name,
            path: entry_path,
            kind,
            size_bytes,
            created_at_sec,
            modified_at,
        });
    }

    entries.sort_by(|a, b| a.name.cmp(&b.name));
    if limit > 0 && entries.len() > limit {
        entries.truncate(limit);
        truncated = true;
    }
    Ok(ListResultInfo { entries, truncated })
}

pub async fn stat_path(raw_path: &str, config: &StorageConfig) -> Result<StatInfo, String> {
    match parse_target(raw_path)? {
        ParsedTarget::Local(normalized) => local_stat(normalized),
        ParsedTarget::Object {
            scheme,
            bucket,
            key,
            explicit_dir,
        } => {
            let normalized = format_object_path(&scheme, &bucket, &key);
            if key.is_empty() || explicit_dir {
                return Ok(StatInfo {
                    kind: PathKind::Directory,
                    normalized_path: normalized,
                    size_bytes: None,
                    created_at_sec: None,
                    modified_at: None,
                });
            }
            let op = build_s3_operator(&bucket, config)?;
            match op.stat(&key).await {
                Ok(meta) => {
                    let modified_at = meta
                        .last_modified()
                        .map(|ts| (ts.into_inner().as_second(), i64::from(ts.into_inner().subsec_nanosecond())));
                    if meta.mode() == EntryMode::DIR {
                        Ok(StatInfo {
                            kind: PathKind::Directory,
                            normalized_path: normalized,
                            size_bytes: None,
                            created_at_sec: None,
                            modified_at,
                        })
                    } else {
                        Ok(StatInfo {
                            kind: PathKind::File,
                            normalized_path: normalized,
                            size_bytes: Some(meta.content_length()),
                            created_at_sec: None,
                            modified_at,
                        })
                    }
                }
                Err(e) if e.kind() == ErrorKind::NotFound => {
                    // Object storage prefixes have no marker object; treat as directory so the
                    // caller can consult the DuckDB directory metadata cache without scanning.
                    Ok(StatInfo {
                        kind: PathKind::Directory,
                        normalized_path: normalized,
                        size_bytes: None,
                        created_at_sec: None,
                        modified_at: None,
                    })
                }
                Err(e) => Err(format!("failed to stat '{normalized}': {e}")),
            }
        }
    }
}

pub async fn list_dir(
    raw_path: &str,
    limit: usize,
    config: &StorageConfig,
) -> Result<ListResultInfo, String> {
    match parse_target(raw_path)? {
        ParsedTarget::Local(normalized) => {
            if !Path::new(&normalized).is_dir() {
                return Err(format!("'{normalized}' is not a directory"));
            }
            local_list(&normalized, limit)
        }
        ParsedTarget::Object {
            scheme,
            bucket,
            key,
            ..
        } => {
            let op = build_s3_operator(&bucket, config)?;
            let prefix = if key.is_empty() {
                String::new()
            } else {
                format!("{key}/")
            };
            let mut lister = op
                .lister_with(&prefix)
                .recursive(false)
                .await
                .map_err(|e| format!("failed to list '{}': {e}", format_object_path(&scheme, &bucket, &key)))?;

            let mut entries = Vec::new();
            let mut truncated = false;
            while let Some(entry) = lister
                .try_next()
                .await
                .map_err(|e| format!("failed while listing '{}': {e}", format_object_path(&scheme, &bucket, &key)))?
            {
                let entry_key = entry.path().trim_matches('/');
                if entry_key.is_empty() || entry_key == key {
                    continue;
                }
                let name = entry_key
                    .strip_prefix(&prefix)
                    .unwrap_or(entry_key)
                    .trim_matches('/')
                    .to_owned();
                if name.is_empty() {
                    continue;
                }
                let meta = entry.metadata();
                let modified_at = meta
                    .last_modified()
                    .map(|ts| (ts.into_inner().as_second(), i64::from(ts.into_inner().subsec_nanosecond())));
                let (kind, size_bytes) = if meta.mode() == EntryMode::DIR {
                    (PathKind::Directory, None)
                } else {
                    (PathKind::File, Some(meta.content_length()))
                };
                entries.push(ListEntryInfo {
                    name,
                    path: format_object_path(&scheme, &bucket, entry_key),
                    kind,
                    size_bytes,
                    created_at_sec: None,
                    modified_at,
                });
                if limit > 0 && entries.len() > limit {
                    entries.pop();
                    truncated = true;
                    break;
                }
            }
            entries.sort_by(|a, b| a.name.cmp(&b.name));
            Ok(ListResultInfo { entries, truncated })
        }
    }
}
