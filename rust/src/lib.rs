mod storage;

use std::ffi::{CStr, CString, c_char};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::sync::OnceLock;

use storage::{PathKind, StorageConfig};

#[repr(C)]
pub struct FsMetaStorageConfig {
    pub endpoint: *const c_char,
    pub region: *const c_char,
    pub access_key_id: *const c_char,
    pub secret_access_key: *const c_char,
}

#[repr(C)]
pub struct FsMetaStatResult {
    pub kind: i32,
    pub normalized_path: *mut c_char,
    pub size_bytes: u64,
    pub has_size: bool,
    pub created_at_sec: i64,
    pub has_created_at: bool,
    pub modified_at_sec: i64,
    pub modified_at_nsec: i64,
    pub has_modified_at: bool,
    pub error_message: *mut c_char,
}

#[repr(C)]
pub struct FsMetaListEntry {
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

#[repr(C)]
pub struct FsMetaListResult {
    pub entries: *mut FsMetaListEntry,
    pub count: usize,
    pub truncated: bool,
    pub error_message: *mut c_char,
}

fn runtime() -> Result<&'static tokio::runtime::Runtime, String> {
    static RT: OnceLock<Result<tokio::runtime::Runtime, String>> = OnceLock::new();
    match RT.get_or_init(|| {
        tokio::runtime::Builder::new_multi_thread()
            .enable_all()
            .build()
            .map_err(|e| format!("failed to initialize tokio runtime: {e}"))
    }) {
        Ok(rt) => Ok(rt),
        Err(e) => Err(e.clone()),
    }
}

fn to_c_string(s: String) -> *mut c_char {
    CString::new(s)
        .unwrap_or_else(|_| CString::new("string contained interior NUL").unwrap())
        .into_raw()
}

unsafe fn opt_c_str(ptr: *const c_char) -> Option<String> {
    if ptr.is_null() {
        return None;
    }
    let s = unsafe { CStr::from_ptr(ptr) }.to_string_lossy().into_owned();
    if s.is_empty() { None } else { Some(s) }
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

fn stat_error(msg: String) -> FsMetaStatResult {
    FsMetaStatResult {
        kind: PathKind::NotFound as i32,
        normalized_path: ptr::null_mut(),
        size_bytes: 0,
        has_size: false,
        created_at_sec: 0,
        has_created_at: false,
        modified_at_sec: 0,
        modified_at_nsec: 0,
        has_modified_at: false,
        error_message: to_c_string(msg),
    }
}

fn list_error(msg: String) -> FsMetaListResult {
    FsMetaListResult {
        entries: ptr::null_mut(),
        count: 0,
        truncated: false,
        error_message: to_c_string(msg),
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_stat(
    path: *const c_char,
    config: *const FsMetaStorageConfig,
) -> FsMetaStatResult {
    let res = catch_unwind(AssertUnwindSafe(|| {
        let Some(raw_path) = (unsafe { opt_c_str(path) }) else {
            return stat_error("path cannot be null or empty".to_owned());
        };
        let cfg = unsafe { parse_config(config) };
        let rt = match runtime() {
            Ok(rt) => rt,
            Err(e) => return stat_error(e),
        };
        match rt.block_on(storage::stat_path(&raw_path, &cfg)) {
            Ok(info) => {
                let (modified_at_sec, modified_at_nsec, has_modified_at) = match info.modified_at {
                    Some((s, ns)) => (s, ns, true),
                    None => (0, 0, false),
                };
                FsMetaStatResult {
                    kind: info.kind as i32,
                    normalized_path: to_c_string(info.normalized_path),
                    size_bytes: info.size_bytes.unwrap_or(0),
                    has_size: info.size_bytes.is_some(),
                    created_at_sec: info.created_at_sec.unwrap_or(0),
                    has_created_at: info.created_at_sec.is_some(),
                    modified_at_sec,
                    modified_at_nsec,
                    has_modified_at,
                    error_message: ptr::null_mut(),
                }
            }
            Err(e) => stat_error(e),
        }
    }));
    res.unwrap_or_else(|_| stat_error("panic inside fs_meta_stat".to_owned()))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_free_stat_result(result: *mut FsMetaStatResult) {
    if result.is_null() {
        return;
    }
    let res = unsafe { &mut *result };
    if !res.normalized_path.is_null() {
        drop(unsafe { CString::from_raw(res.normalized_path) });
        res.normalized_path = ptr::null_mut();
    }
    if !res.error_message.is_null() {
        drop(unsafe { CString::from_raw(res.error_message) });
        res.error_message = ptr::null_mut();
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_list(
    dir_path: *const c_char,
    limit: usize,
    config: *const FsMetaStorageConfig,
) -> FsMetaListResult {
    let res = catch_unwind(AssertUnwindSafe(|| {
        let Some(raw_path) = (unsafe { opt_c_str(dir_path) }) else {
            return list_error("dir_path cannot be null or empty".to_owned());
        };
        let cfg = unsafe { parse_config(config) };
        let rt = match runtime() {
            Ok(rt) => rt,
            Err(e) => return list_error(e),
        };
        match rt.block_on(storage::list_dir(&raw_path, limit, &cfg)) {
            Ok(list_info) => {
                let mut ffi_entries: Vec<FsMetaListEntry> = list_info
                    .entries
                    .into_iter()
                    .map(|e| {
                        let (modified_at_sec, modified_at_nsec, has_modified_at) = match e.modified_at {
                            Some((s, ns)) => (s, ns, true),
                            None => (0, 0, false),
                        };
                        FsMetaListEntry {
                            name: to_c_string(e.name),
                            path: to_c_string(e.path),
                            kind: e.kind as i32,
                            size_bytes: e.size_bytes.unwrap_or(0),
                            has_size: e.size_bytes.is_some(),
                            created_at_sec: e.created_at_sec.unwrap_or(0),
                            has_created_at: e.created_at_sec.is_some(),
                            modified_at_sec,
                            modified_at_nsec,
                            has_modified_at,
                        }
                    })
                    .collect();
                let count = ffi_entries.len();
                let entries_ptr = if count == 0 {
                    ptr::null_mut()
                } else {
                    ffi_entries.shrink_to_fit();
                    let p = ffi_entries.as_mut_ptr();
                    std::mem::forget(ffi_entries);
                    p
                };
                FsMetaListResult {
                    entries: entries_ptr,
                    count,
                    truncated: list_info.truncated,
                    error_message: ptr::null_mut(),
                }
            }
            Err(e) => list_error(e),
        }
    }));
    res.unwrap_or_else(|_| list_error("panic inside fs_meta_list".to_owned()))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn fs_meta_free_list_result(result: *mut FsMetaListResult) {
    if result.is_null() {
        return;
    }
    let res = unsafe { &mut *result };
    if !res.entries.is_null() && res.count > 0 {
        let entries = unsafe { Vec::from_raw_parts(res.entries, res.count, res.count) };
        for entry in entries {
            if !entry.name.is_null() {
                drop(unsafe { CString::from_raw(entry.name) });
            }
            if !entry.path.is_null() {
                drop(unsafe { CString::from_raw(entry.path) });
            }
        }
        res.entries = ptr::null_mut();
        res.count = 0;
    }
    if !res.error_message.is_null() {
        drop(unsafe { CString::from_raw(res.error_message) });
        res.error_message = ptr::null_mut();
    }
}
