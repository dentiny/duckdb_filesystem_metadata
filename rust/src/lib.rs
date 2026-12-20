mod scan;
mod storage;
mod util;

use std::ffi::{CStr, CString, c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::sync::OnceLock;

use dir_metadata::{DirMetadata, Listing};
use storage::{EntryInfo, PathKind, StorageConfig};
use util::{to_epoch, to_epoch_ns};

#[repr(C)]
pub struct FsMetaStorageConfig {
    pub endpoint: *const c_char,
    pub region: *const c_char,
    pub access_key_id: *const c_char,
    pub secret_access_key: *const c_char,
}

#[repr(C)]
pub struct FsMetaEntry {
    pub name: *mut c_char,
    pub path: *mut c_char,
    pub kind: i32,
    pub size_bytes: u64,
    pub has_size: bool,
    pub created_at_sec: i64,
    pub has_created_at: bool,
    pub modified_at_sec: i64,
    pub modified_at_nsec: i64,
    pub has_modified_at: bool,
}

impl Default for FsMetaEntry {
    fn default() -> Self {
        Self {
            name: ptr::null_mut(),
            path: ptr::null_mut(),
            kind: PathKind::NotFound as i32,
            size_bytes: 0,
            has_size: false,
            created_at_sec: 0,
            has_created_at: false,
            modified_at_sec: 0,
            modified_at_nsec: 0,
            has_modified_at: false,
        }
    }
}

#[repr(C)]
pub struct FsMetaDirStats {
    pub size_bytes: u64,
    pub file_count: u64,
    pub mtime_sec: i64,
    pub mtime_nsec: i64,
    pub has_mtime: bool,
    pub created_at_sec: i64,
    pub has_created_at: bool,
    pub oldest_file_mtime_sec: i64,
    pub has_oldest_file_mtime: bool,
    pub latest_file_mtime_sec: i64,
    pub has_latest_file_mtime: bool,
    pub has_percentiles: bool,
    pub size_p50: u64,
    pub size_p75: u64,
    pub size_p90: u64,
    pub size_p99: u64,
    pub size_p100: u64,
}

#[repr(C)]
pub struct FsMetaStatResult {
    pub entry: FsMetaEntry,
    pub error_message: *mut c_char,
}

#[repr(C)]
pub struct FsMetaListResult {
    pub entries: *mut FsMetaEntry,
    pub count: usize,
    pub truncated: bool,
    pub error_message: *mut c_char,
}

#[repr(C)]
pub struct FsMetaScannedListing {
    pub subdir_names: *const c_char,
    pub created_at_ns: i64,
    pub has_created_at_ns: bool,
    pub modified_at_ns: i64,
    pub has_modified_at_ns: bool,
    pub file_size_bytes: u64,
    pub file_count: u64,
    pub file_created_at_ns: i64,
    pub has_file_created_at_ns: bool,
    pub file_modified_at_ns: i64,
    pub has_file_modified_at_ns: bool,
    pub oldest_file_modified_at_ns: i64,
    pub has_oldest_file_modified_at_ns: bool,
    pub latest_file_modified_at_ns: i64,
    pub has_latest_file_modified_at_ns: bool,
    pub size_sketch: *const u8,
    pub size_sketch_len: usize,
}

impl Default for FsMetaScannedListing {
    fn default() -> Self {
        Self {
            subdir_names: ptr::null(),
            created_at_ns: 0,
            has_created_at_ns: false,
            modified_at_ns: 0,
            has_modified_at_ns: false,
            file_size_bytes: 0,
            file_count: 0,
            file_created_at_ns: 0,
            has_file_created_at_ns: false,
            file_modified_at_ns: 0,
            has_file_modified_at_ns: false,
            oldest_file_modified_at_ns: 0,
            has_oldest_file_modified_at_ns: false,
            latest_file_modified_at_ns: 0,
            has_latest_file_modified_at_ns: false,
            size_sketch: ptr::null(),
            size_sketch_len: 0,
        }
    }
}

#[repr(C)]
pub struct FsMetaScannedDir {
    pub path: *const c_char,
    pub stats: FsMetaDirStats,
    pub recursive_size_sketch: *const u8,
    pub recursive_size_sketch_len: usize,
    pub has_listing: bool,
    pub listing: FsMetaScannedListing,
}

#[repr(C)]
pub struct FsMetaScanResult {
    pub normalized_root: *mut c_char,
    pub dirs_scanned: u64,
    pub files_scanned: u64,
    pub total_bytes: u64,
    pub error_message: *mut c_char,
}

pub type FsMetaScanRowCallback = Option<unsafe extern "C" fn(*const FsMetaScannedDir, *mut c_void) -> bool>;

fn runtime() -> Result<&'static tokio::runtime::Runtime, String> {
    static RT: OnceLock<Result<tokio::runtime::Runtime, String>> = OnceLock::new();
    RT.get_or_init(|| {
        tokio::runtime::Builder::new_multi_thread()
            .enable_all()
            .build()
            .map_err(|e| format!("failed to init tokio runtime: {e}"))
    })
    .as_ref()
    .map_err(Clone::clone)
}

fn c_string(s: String) -> CString {
    CString::new(s).unwrap_or_else(|_| CString::new("string contained interior NUL").unwrap())
}

fn to_c_string(s: String) -> *mut c_char {
    c_string(s).into_raw()
}

unsafe fn free_c_string(ptr: &mut *mut c_char) {
    if !ptr.is_null() {
        drop(unsafe { CString::from_raw(*ptr) });
        *ptr = ptr::null_mut();
    }
}

unsafe fn opt_c_str(ptr: *const c_char) -> Option<String> {
    (!ptr.is_null())
        .then(|| unsafe { CStr::from_ptr(ptr) }.to_string_lossy().into_owned())
        .filter(|s| !s.is_empty())
}

unsafe fn parse_config(config: *const FsMetaStorageConfig) -> StorageConfig {
    if config.is_null() {
        return StorageConfig::default();
    }
    let cfg = unsafe { &*config };
    StorageConfig {
        endpoint: unsafe { opt_c_str(cfg.endpoint) },
        region: unsafe { opt_c_str(cfg.region) },
        access_key_id: unsafe { opt_c_str(cfg.access_key_id) },
        secret_access_key: unsafe { opt_c_str(cfg.secret_access_key) },
    }
}

fn slice_parts(bytes: Option<&[u8]>) -> (*const u8, usize) {
    match bytes {
        Some(b) if !b.is_empty() => (b.as_ptr(), b.len()),
        _ => (ptr::null(), 0),
    }
}

fn to_ffi_entry(info: EntryInfo) -> FsMetaEntry {
    let (modified_at_sec, modified_at_nsec, has_modified_at) = match info.modified_at {
        Some((s, ns)) => (s, ns, true),
        None => (0, 0, false),
    };
    FsMetaEntry {
        name: info.name.map(to_c_string).unwrap_or(ptr::null_mut()),
        path: to_c_string(info.path),
        kind: info.kind as i32,
        size_bytes: info.size_bytes.unwrap_or(0),
        has_size: info.size_bytes.is_some(),
        created_at_sec: info.created_at_sec.unwrap_or(0),
        has_created_at: info.created_at_sec.is_some(),
        modified_at_sec,
        modified_at_nsec,
        has_modified_at,
    }
}

fn to_ffi_dir_stats(meta: &DirMetadata) -> FsMetaDirStats {
    let (mtime_sec, mtime_nsec, has_mtime) = match meta.modified_at.map(to_epoch) {
        Some((s, ns)) => (s, ns, true),
        None => (0, 0, false),
    };
    let created = meta.created_at.map(|t| to_epoch(t).0);
    let oldest = meta.oldest_file_modified_at.map(|t| to_epoch(t).0);
    let latest = meta.latest_file_modified_at.map(|t| to_epoch(t).0);
    let p = meta.size_percentiles();
    FsMetaDirStats {
        size_bytes: meta.total_size,
        file_count: meta.file_count,
        mtime_sec,
        mtime_nsec,
        has_mtime,
        created_at_sec: created.unwrap_or(0),
        has_created_at: created.is_some(),
        oldest_file_mtime_sec: oldest.unwrap_or(0),
        has_oldest_file_mtime: oldest.is_some(),
        latest_file_mtime_sec: latest.unwrap_or(0),
        has_latest_file_mtime: latest.is_some(),
        has_percentiles: p.is_some(),
        size_p50: p.map_or(0, |v| v.p50),
        size_p75: p.map_or(0, |v| v.p75),
        size_p90: p.map_or(0, |v| v.p90),
        size_p99: p.map_or(0, |v| v.p99),
        size_p100: p.map_or(0, |v| v.p100),
    }
}

unsafe fn free_entry(entry: &mut FsMetaEntry) {
    unsafe {
        free_c_string(&mut entry.name);
        free_c_string(&mut entry.path);
    }
}

fn run_ffi<T>(f: impl FnOnce() -> Result<T, String>, on_err: impl FnOnce(String) -> T) -> T {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(Ok(val)) => val,
        Ok(Err(err)) => on_err(err),
        Err(_) => on_err("unexpected panic in fs_metadata_core".to_owned()),
    }
}

fn invoke_scan_callback(
    path: String,
    meta: &DirMetadata,
    listing: Option<&Listing>,
    cb: unsafe extern "C" fn(*const FsMetaScannedDir, *mut c_void) -> bool,
    user_data: *mut c_void,
) -> Result<(), String> {
    let path_c = c_string(path);
    let rec_sketch = meta.size_sketch_bytes();
    let (rec_sketch_ptr, rec_sketch_len) = slice_parts(rec_sketch.as_deref());

    let mut subdir_names_c = None;
    let mut listing_sketch = None;
    let (has_listing, listing_ffi) = if let Some(l) = listing {
        let mut names: Vec<&str> = l
            .subdirs
            .iter()
            .filter_map(|p| p.rsplit('/').next())
            .filter(|n| !n.is_empty())
            .collect();
        names.sort_unstable();
        let names_c = subdir_names_c.insert(c_string(names.join("\n")));
        listing_sketch = l.files.size_sketch_bytes();
        let (sketch_ptr, sketch_len) = slice_parts(listing_sketch.as_deref());

        let created = l.created_at.map(to_epoch_ns);
        let modified = l.modified_at.map(to_epoch_ns);
        let f_created = l.files.created_at.map(to_epoch_ns);
        let f_modified = l.files.modified_at.map(to_epoch_ns);
        let f_oldest = l.files.oldest_file_modified_at.map(to_epoch_ns);
        let f_latest = l.files.latest_file_modified_at.map(to_epoch_ns);

        (
            true,
            FsMetaScannedListing {
                subdir_names: names_c.as_ptr(),
                created_at_ns: created.unwrap_or(0),
                has_created_at_ns: created.is_some(),
                modified_at_ns: modified.unwrap_or(0),
                has_modified_at_ns: modified.is_some(),
                file_size_bytes: l.files.total_size,
                file_count: l.files.file_count,
                file_created_at_ns: f_created.unwrap_or(0),
                has_file_created_at_ns: f_created.is_some(),
                file_modified_at_ns: f_modified.unwrap_or(0),
                has_file_modified_at_ns: f_modified.is_some(),
                oldest_file_modified_at_ns: f_oldest.unwrap_or(0),
                has_oldest_file_modified_at_ns: f_oldest.is_some(),
                latest_file_modified_at_ns: f_latest.unwrap_or(0),
                has_latest_file_modified_at_ns: f_latest.is_some(),
                size_sketch: sketch_ptr,
                size_sketch_len: sketch_len,
            },
        )
    } else {
        (false, FsMetaScannedListing::default())
    };

    let ffi_dir = FsMetaScannedDir {
        path: path_c.as_ptr(),
        stats: to_ffi_dir_stats(meta),
        recursive_size_sketch: rec_sketch_ptr,
        recursive_size_sketch_len: rec_sketch_len,
        has_listing,
        listing: listing_ffi,
    };

    if unsafe { cb(&ffi_dir, user_data) } {
        Ok(())
    } else {
        Err("scan aborted by callback".to_owned())
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_stat(
    path: *const c_char,
    config: *const FsMetaStorageConfig,
) -> FsMetaStatResult {
    run_ffi(
        || {
            let raw_path = unsafe { opt_c_str(path) }.ok_or("path cannot be null or empty")?;
            let cfg = unsafe { parse_config(config) };
            let info = runtime()?.block_on(storage::stat_path(&raw_path, &cfg))?;
            Ok(FsMetaStatResult {
                entry: to_ffi_entry(info),
                error_message: ptr::null_mut(),
            })
        },
        |err| FsMetaStatResult {
            entry: FsMetaEntry::default(),
            error_message: to_c_string(err),
        },
    )
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_free_stat_result(result: *mut FsMetaStatResult) {
    if let Some(res) = unsafe { result.as_mut() } {
        unsafe {
            free_entry(&mut res.entry);
            free_c_string(&mut res.error_message);
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_list(
    dir_path: *const c_char,
    limit: usize,
    config: *const FsMetaStorageConfig,
) -> FsMetaListResult {
    run_ffi(
        || {
            let raw_path = unsafe { opt_c_str(dir_path) }.ok_or("dir_path cannot be null or empty")?;
            let cfg = unsafe { parse_config(config) };
            let (items, truncated) = runtime()?.block_on(storage::list_dir(&raw_path, limit, &cfg))?;
            let mut entries: Vec<FsMetaEntry> = items.into_iter().map(to_ffi_entry).collect();
            let count = entries.len();
            let ptr = if count == 0 {
                ptr::null_mut()
            } else {
                entries.shrink_to_fit();
                let p = entries.as_mut_ptr();
                std::mem::forget(entries);
                p
            };
            Ok(FsMetaListResult {
                entries: ptr,
                count,
                truncated,
                error_message: ptr::null_mut(),
            })
        },
        |err| FsMetaListResult {
            entries: ptr::null_mut(),
            count: 0,
            truncated: false,
            error_message: to_c_string(err),
        },
    )
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_free_list_result(result: *mut FsMetaListResult) {
    if let Some(res) = unsafe { result.as_mut() } {
        if !res.entries.is_null() && res.count > 0 {
            let mut entries = unsafe { Vec::from_raw_parts(res.entries, res.count, res.count) };
            for entry in &mut entries {
                unsafe { free_entry(entry) };
            }
            res.entries = ptr::null_mut();
            res.count = 0;
        }
        unsafe { free_c_string(&mut res.error_message) };
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_scan_dir(
    root_path: *const c_char,
    concurrency: usize,
    config: *const FsMetaStorageConfig,
    callback: FsMetaScanRowCallback,
    user_data: *mut c_void,
) -> FsMetaScanResult {
    run_ffi(
        || {
            let raw_path = unsafe { opt_c_str(root_path) }.ok_or("root_path cannot be null or empty")?;
            let cb = callback.ok_or("callback cannot be null")?;
            let cfg = unsafe { parse_config(config) };
            let user_data_addr = user_data as usize;
            let summary = runtime()?.block_on(scan::scan_dir(
                &raw_path,
                concurrency,
                &cfg,
                |path, meta, listing| invoke_scan_callback(path, meta, listing, cb, user_data_addr as *mut c_void),
            ))?;
            Ok(FsMetaScanResult {
                normalized_root: to_c_string(summary.normalized_root),
                dirs_scanned: summary.dirs_scanned,
                files_scanned: summary.files_scanned,
                total_bytes: summary.total_bytes,
                error_message: ptr::null_mut(),
            })
        },
        |err| FsMetaScanResult {
            normalized_root: ptr::null_mut(),
            dirs_scanned: 0,
            files_scanned: 0,
            total_bytes: 0,
            error_message: to_c_string(err),
        },
    )
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_free_scan_result(result: *mut FsMetaScanResult) {
    if let Some(res) = unsafe { result.as_mut() } {
        unsafe {
            free_c_string(&mut res.normalized_root);
            free_c_string(&mut res.error_message);
        }
    }
}
