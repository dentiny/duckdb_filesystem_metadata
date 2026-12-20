mod storage;
mod util;

use std::ffi::{CStr, CString, c_char};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::sync::OnceLock;

use storage::{EntryInfo, PathKind, StorageConfig};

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

fn to_c_string(s: String) -> *mut c_char {
    CString::new(s)
        .unwrap_or_else(|_| CString::new("string contained interior NUL").unwrap())
        .into_raw()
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
