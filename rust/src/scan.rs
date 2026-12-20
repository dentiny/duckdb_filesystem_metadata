use std::path::Path;

#[cfg(unix)]
use dir_metadata::{LocalBackend, scan_stream_with_listings};
use dir_metadata::{
    DEFAULT_MAX_CONCURRENT_LISTS, DirMetadata, Listing, ListingCache, ObjectStorageBackend,
    SizePercentiles, scan_stream,
};

use crate::storage::{StorageConfig, Target, build_s3_operator, parse_target};
use crate::util::{object_uri, to_epoch, to_epoch_ns};

pub struct ScannedListing {
    pub subdir_names: String,
    pub created_at_ns: Option<i64>,
    pub modified_at_ns: Option<i64>,
    pub file_size_bytes: u64,
    pub file_count: u64,
    pub file_created_at_ns: Option<i64>,
    pub file_modified_at_ns: Option<i64>,
    pub oldest_file_modified_at_ns: Option<i64>,
    pub latest_file_modified_at_ns: Option<i64>,
    pub size_sketch: Option<Vec<u8>>,
}

impl From<&Listing> for ScannedListing {
    fn from(listing: &Listing) -> Self {
        let mut names: Vec<&str> = listing
            .subdirs
            .iter()
            .filter_map(|p| p.rsplit('/').next())
            .filter(|n| !n.is_empty())
            .collect();
        names.sort_unstable();
        Self {
            subdir_names: names.join("\n"),
            created_at_ns: listing.created_at.map(to_epoch_ns),
            modified_at_ns: listing.modified_at.map(to_epoch_ns),
            file_size_bytes: listing.files.total_size,
            file_count: listing.files.file_count,
            file_created_at_ns: listing.files.created_at.map(to_epoch_ns),
            file_modified_at_ns: listing.files.modified_at.map(to_epoch_ns),
            oldest_file_modified_at_ns: listing.files.oldest_file_modified_at.map(to_epoch_ns),
            latest_file_modified_at_ns: listing.files.latest_file_modified_at.map(to_epoch_ns),
            size_sketch: listing.files.size_sketch_bytes(),
        }
    }
}

pub struct ScannedDir {
    pub path: String,
    pub size_bytes: u64,
    pub file_count: u64,
    pub mtime: Option<(i64, i64)>,
    pub created_at_sec: Option<i64>,
    pub oldest_file_mtime_sec: Option<i64>,
    pub latest_file_mtime_sec: Option<i64>,
    pub percentiles: Option<SizePercentiles>,
    pub recursive_size_sketch: Option<Vec<u8>>,
    pub listing: Option<ScannedListing>,
}

impl ScannedDir {
    fn from_meta(path: String, meta: &DirMetadata, listing: Option<ScannedListing>) -> Self {
        Self {
            path,
            size_bytes: meta.total_size,
            file_count: meta.file_count,
            mtime: meta.modified_at.map(to_epoch),
            created_at_sec: meta.created_at.map(|t| to_epoch(t).0),
            oldest_file_mtime_sec: meta.oldest_file_modified_at.map(|t| to_epoch(t).0),
            latest_file_mtime_sec: meta.latest_file_modified_at.map(|t| to_epoch(t).0),
            percentiles: meta.size_percentiles(),
            recursive_size_sketch: meta.size_sketch_bytes(),
            listing,
        }
    }
}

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
    F: FnMut(ScannedDir) -> Result<(), String> + Send,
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
                |rel, meta, listing| {
                    dirs_scanned += 1;
                    let row = ScannedDir::from_meta(join_local(root_ref, &rel), &meta, listing);
                    let res = on_dir(row).map_err(dir_metadata::Error::callback);
                    std::future::ready(res)
                },
                |_, listing| Some(ScannedListing::from(listing)),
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
                let row = ScannedDir::from_meta(path, &meta, None);
                let res = on_dir(row).map_err(dir_metadata::Error::callback);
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
