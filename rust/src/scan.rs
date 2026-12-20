use std::path::Path;

#[cfg(unix)]
use dir_metadata::{LocalBackend, scan_stream_with_listings};
use dir_metadata::{
    Backend, DEFAULT_MAX_CONCURRENT_LISTS, DirMetadata, Listing, ListingCache,
    ObjectStorageBackend, scan_stream,
};

use crate::storage::{StorageConfig, Target, build_s3_operator, parse_target};
use crate::util::object_uri;

pub struct ScanSummary {
    pub normalized_root: String,
    pub dirs_scanned: u64,
    pub files_scanned: u64,
    pub total_bytes: u64,
}

struct NoListings;

impl ListingCache for NoListings {
    fn get(&self, _key: &str) -> Option<Listing> {
        None
    }
}

fn join_local(root: &str, rel: &str) -> String {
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

fn join_object(scheme: &str, bucket: &str, prefix: &str, rel: &str) -> String {
    if rel.is_empty() {
        object_uri(scheme, bucket, prefix)
    } else if prefix.is_empty() {
        object_uri(scheme, bucket, rel)
    } else {
        object_uri(scheme, bucket, &format!("{prefix}/{rel}"))
    }
}

pub async fn scan_dir<F>(
    raw_path: &str,
    concurrency: usize,
    cfg: &StorageConfig,
    mut on_dir: F,
) -> Result<ScanSummary, String>
where
    F: FnMut(String, &DirMetadata, Option<&Listing>) -> Result<(), String> + Send,
{
    let workers = if concurrency == 0 {
        DEFAULT_MAX_CONCURRENT_LISTS
    } else {
        concurrency
    };

    match parse_target(raw_path)? {
        #[cfg(unix)]
        Target::Local(root) => {
            if !Path::new(&root).is_dir() {
                return Err(format!("'{root}' is not a directory"));
            }
            let mut dirs_scanned = 0u64;
            let root_ref = root.as_str();
            let root_meta = scan_stream_with_listings(
                &LocalBackend::new(),
                &root,
                workers,
                &NoListings,
                |rel, meta, listing: Option<Listing>| {
                    dirs_scanned += 1;
                    let res = on_dir(join_local(root_ref, &rel), &meta, listing.as_ref())
                        .map_err(dir_metadata::Error::callback);
                    std::future::ready(res)
                },
                |_, listing| Some(listing.clone()),
            )
            .await
            .map_err(|e| format!("failed to scan '{root}': {e}"))?;

            Ok(ScanSummary {
                normalized_root: root,
                dirs_scanned,
                files_scanned: root_meta.file_count,
                total_bytes: root_meta.total_size,
            })
        }
        #[cfg(not(unix))]
        Target::Local(root) => Err(format!("local directory scan is only supported on Unix ('{root}')")),
        Target::Object {
            scheme, bucket, key, ..
        } => {
            let op = build_s3_operator(&bucket, cfg)?;
            let backend = ObjectStorageBackend::new(op);
            let backend_root = object_uri("s3", &bucket, &key);
            let normalized_root = object_uri(&scheme, &bucket, &key);
            let mut dirs_scanned = 0u64;

            let root_meta = scan_stream(&backend, &backend_root, workers, None, |rel, meta| {
                dirs_scanned += 1;
                let path = join_object(&scheme, &bucket, &key, &rel);
                let res = on_dir(path, &meta, None).map_err(dir_metadata::Error::callback);
                std::future::ready(res)
            })
            .await
            .map_err(|e| format!("failed to scan '{normalized_root}': {e}"))?;

            Ok(ScanSummary {
                normalized_root,
                dirs_scanned,
                files_scanned: root_meta.file_count,
                total_bytes: root_meta.total_size,
            })
        }
    }
}

pub async fn direct_listing(raw_path: &str, cfg: &StorageConfig) -> Result<Listing, String> {
    match parse_target(raw_path)? {
        #[cfg(unix)]
        Target::Local(dir) => LocalBackend::new()
            .list_dir(&dir)
            .await
            .map_err(|e| format!("failed to list direct entries of '{dir}': {e}")),
        #[cfg(not(unix))]
        Target::Local(dir) => Err(format!("local directory listing is only supported on Unix ('{dir}')")),
        Target::Object {
            scheme, bucket, key, ..
        } => {
            let op = build_s3_operator(&bucket, cfg)?;
            let backend = ObjectStorageBackend::new(op);
            let backend_dir = object_uri("s3", &bucket, &key);
            backend
                .list_dir(&backend_dir)
                .await
                .map_err(|e| format!("failed to list direct entries of '{}': {e}", object_uri(&scheme, &bucket, &key)))
        }
    }
}
