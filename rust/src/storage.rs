use std::env;
use std::fs;
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

use futures::TryStreamExt;
use opendal::{EntryMode, ErrorKind, Operator, services::S3};

#[derive(Default)]
pub struct StorageConfig {
    pub endpoint: Option<String>,
    pub region: Option<String>,
    pub access_key_id: Option<String>,
    pub secret_access_key: Option<String>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum PathKind {
    NotFound = 0,
    File = 1,
    Directory = 2,
}

pub struct EntryInfo {
    pub name: Option<String>,
    pub path: String,
    pub kind: PathKind,
    pub size_bytes: Option<u64>,
    pub created_at_sec: Option<i64>,
    pub modified_at: Option<(i64, i64)>,
}

impl EntryInfo {
    fn dir(path: String) -> Self {
        Self {
            name: None,
            path,
            kind: PathKind::Directory,
            size_bytes: None,
            created_at_sec: None,
            modified_at: None,
        }
    }
}

enum Target {
    Local(String),
    Object {
        scheme: String,
        bucket: String,
        key: String,
        explicit_dir: bool,
    },
}

fn to_epoch(t: SystemTime) -> (i64, i64) {
    match t.duration_since(UNIX_EPOCH) {
        Ok(d) => (d.as_secs() as i64, d.subsec_nanos() as i64),
        Err(e) => (-(e.duration().as_secs() as i64), 0),
    }
}

fn normalize_local(raw: &str) -> String {
    let is_abs = raw.starts_with('/');
    let parts: Vec<&str> = raw.split('/').filter(|p| !p.is_empty() && *p != ".").collect();
    match (is_abs, parts.is_empty()) {
        (true, true) => "/".to_owned(),
        (false, true) => ".".to_owned(),
        (true, false) => format!("/{}", parts.join("/")),
        (false, false) => parts.join("/"),
    }
}

fn object_uri(scheme: &str, bucket: &str, key: &str) -> String {
    let k = key.trim_matches('/');
    if k.is_empty() {
        format!("{scheme}://{bucket}")
    } else {
        format!("{scheme}://{bucket}/{k}")
    }
}

fn parse_target(raw: &str) -> Result<Target, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err("path cannot be empty".to_owned());
    }
    for scheme in ["s3", "oci"] {
        if let Some(rest) = trimmed.strip_prefix(&format!("{scheme}://")) {
            let explicit_dir = rest.ends_with('/');
            let rest = rest.trim_matches('/');
            if rest.is_empty() {
                return Err(format!("missing bucket name in '{trimmed}'"));
            }
            let (bucket, key) = rest
                .split_once('/')
                .map(|(b, k)| {
                    let norm_k = k.split('/').filter(|p| !p.is_empty()).collect::<Vec<_>>().join("/");
                    (b.to_owned(), norm_k)
                })
                .unwrap_or_else(|| (rest.to_owned(), String::new()));
            return Ok(Target::Object {
                scheme: scheme.to_owned(),
                bucket,
                key,
                explicit_dir,
            });
        }
    }
    Ok(Target::Local(normalize_local(trimmed)))
}

fn config_or_env(opt: &Option<String>, key: &str) -> Option<String> {
    opt.clone()
        .or_else(|| env::var(key).ok())
        .filter(|s| !s.is_empty())
}

fn build_s3_operator(bucket: &str, cfg: &StorageConfig) -> Result<Operator, String> {
    let mut b = S3::default().bucket(bucket);
    if let Some(ep) = config_or_env(&cfg.endpoint, "AWS_ENDPOINT_URL") {
        b = b.endpoint(&ep);
    }
    let region = config_or_env(&cfg.region, "AWS_REGION")
        .or_else(|| env::var("AWS_DEFAULT_REGION").ok().filter(|s| !s.is_empty()))
        .unwrap_or_else(|| "us-east-1".to_owned());
    b = b.region(&region);
    if let Some(ak) = config_or_env(&cfg.access_key_id, "AWS_ACCESS_KEY_ID") {
        b = b.access_key_id(&ak);
    }
    if let Some(sk) = config_or_env(&cfg.secret_access_key, "AWS_SECRET_ACCESS_KEY") {
        b = b.secret_access_key(&sk);
    }
    Operator::new(b)
        .map(opendal::OperatorBuilder::finish)
        .map_err(|e| format!("failed to init S3 operator for '{bucket}': {e}"))
}

fn entry_from_fs_meta(name: Option<String>, path: String, meta: &fs::Metadata) -> EntryInfo {
    let is_dir = meta.is_dir();
    EntryInfo {
        name,
        path,
        kind: if is_dir { PathKind::Directory } else { PathKind::File },
        size_bytes: (!is_dir).then_some(meta.len()),
        created_at_sec: meta.created().ok().map(|t| to_epoch(t).0),
        modified_at: meta.modified().ok().map(to_epoch),
    }
}

fn entry_from_opendal_meta(name: Option<String>, path: String, meta: &opendal::Metadata) -> EntryInfo {
    let is_dir = meta.mode() == EntryMode::DIR;
    EntryInfo {
        name,
        path,
        kind: if is_dir { PathKind::Directory } else { PathKind::File },
        size_bytes: (!is_dir).then_some(meta.content_length()),
        created_at_sec: None,
        modified_at: meta
            .last_modified()
            .map(|t| (t.into_inner().as_second(), i64::from(t.into_inner().subsec_nanosecond()))),
    }
}

pub async fn stat_path(raw_path: &str, cfg: &StorageConfig) -> Result<EntryInfo, String> {
    match parse_target(raw_path)? {
        Target::Local(path) => match fs::metadata(&path) {
            Ok(meta) => Ok(entry_from_fs_meta(None, path, &meta)),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(EntryInfo {
                kind: PathKind::NotFound,
                ..EntryInfo::dir(path)
            }),
            Err(e) => Err(format!("failed to stat '{path}': {e}")),
        },
        Target::Object {
            scheme,
            bucket,
            key,
            explicit_dir,
        } => {
            let uri = object_uri(&scheme, &bucket, &key);
            if key.is_empty() || explicit_dir {
                return Ok(EntryInfo::dir(uri));
            }
            let op = build_s3_operator(&bucket, cfg)?;
            match op.stat(&key).await {
                Ok(meta) => Ok(entry_from_opendal_meta(None, uri, &meta)),
                // Object storage prefixes have no marker object; treat as directory for cache lookup.
                Err(e) if e.kind() == ErrorKind::NotFound => Ok(EntryInfo::dir(uri)),
                Err(e) => Err(format!("failed to stat '{uri}': {e}")),
            }
        }
    }
}

pub async fn list_dir(
    raw_path: &str,
    limit: usize,
    cfg: &StorageConfig,
) -> Result<(Vec<EntryInfo>, bool), String> {
    match parse_target(raw_path)? {
        Target::Local(dir) => {
            if !Path::new(&dir).is_dir() {
                return Err(format!("'{dir}' is not a directory"));
            }
            let mut entries = Vec::new();
            for item in fs::read_dir(&dir).map_err(|e| format!("failed to list '{dir}': {e}"))? {
                let item = item.map_err(|e| format!("failed reading '{dir}': {e}"))?;
                let Ok(meta) = item.metadata() else { continue };
                let name = item.file_name().to_string_lossy().into_owned();
                let path = match dir.as_str() {
                    "/" => format!("/{name}"),
                    "." => name.clone(),
                    _ => format!("{dir}/{name}"),
                };
                entries.push(entry_from_fs_meta(Some(name), path, &meta));
            }
            entries.sort_by(|a, b| a.name.cmp(&b.name));
            let truncated = limit > 0 && entries.len() > limit;
            if truncated {
                entries.truncate(limit);
            }
            Ok((entries, truncated))
        }
        Target::Object {
            scheme, bucket, key, ..
        } => {
            let op = build_s3_operator(&bucket, cfg)?;
            let prefix = if key.is_empty() { String::new() } else { format!("{key}/") };
            let mut lister = op
                .lister_with(&prefix)
                .recursive(false)
                .await
                .map_err(|e| format!("failed to list '{}': {e}", object_uri(&scheme, &bucket, &key)))?;

            let mut entries = Vec::new();
            let mut truncated = false;
            while let Some(item) = lister
                .try_next()
                .await
                .map_err(|e| format!("failed while listing '{}': {e}", object_uri(&scheme, &bucket, &key)))?
            {
                let item_key = item.path().trim_matches('/');
                if item_key.is_empty() || item_key == key {
                    continue;
                }
                let name = item_key.strip_prefix(&prefix).unwrap_or(item_key).trim_matches('/').to_owned();
                if name.is_empty() {
                    continue;
                }
                entries.push(entry_from_opendal_meta(
                    Some(name),
                    object_uri(&scheme, &bucket, item_key),
                    item.metadata(),
                ));
                if limit > 0 && entries.len() > limit {
                    entries.pop();
                    truncated = true;
                    break;
                }
            }
            entries.sort_by(|a, b| a.name.cmp(&b.name));
            Ok((entries, truncated))
        }
    }
}
