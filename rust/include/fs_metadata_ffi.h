#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FsMetaPathKind {
	FS_META_KIND_NOT_FOUND = 0,
	FS_META_KIND_FILE = 1,
	FS_META_KIND_DIRECTORY = 2,
} FsMetaPathKind;

typedef struct FsMetaStorageConfig {
	const char *endpoint;
	const char *region;
	const char *access_key_id;
	const char *secret_access_key;
	const char *session_token;
	bool enable_virtual_host_style;
} FsMetaStorageConfig;

typedef struct FsMetaEntry {
	char *name;
	char *path;
	int32_t kind;
	uint64_t size_bytes;
	bool has_size;
	int64_t created_at_sec;
	bool has_created_at;
	int64_t modified_at_sec;
	int64_t modified_at_nsec;
	bool has_modified_at;
} FsMetaEntry;

typedef struct FsMetaDirStats {
	uint64_t size_bytes;
	uint64_t file_count;
	int64_t mtime_sec;
	int64_t mtime_nsec;
	bool has_mtime;
	int64_t created_at_sec;
	bool has_created_at;
	int64_t oldest_file_mtime_sec;
	bool has_oldest_file_mtime;
	int64_t latest_file_mtime_sec;
	bool has_latest_file_mtime;
	bool has_percentiles;
	uint64_t size_p50;
	uint64_t size_p75;
	uint64_t size_p90;
	uint64_t size_p99;
	uint64_t size_p100;
} FsMetaDirStats;

typedef struct FsMetaStatResult {
	FsMetaEntry entry;
	char *error_message;
} FsMetaStatResult;

typedef struct FsMetaListResult {
	FsMetaEntry *entries;
	size_t count;
	bool truncated;
	char *error_message;
} FsMetaListResult;

typedef struct FsMetaScannedListing {
	const char *subdir_names;
	int64_t created_at_ns;
	bool has_created_at_ns;
	int64_t modified_at_ns;
	bool has_modified_at_ns;
	uint64_t file_size_bytes;
	uint64_t file_count;
	int64_t file_created_at_ns;
	bool has_file_created_at_ns;
	int64_t file_modified_at_ns;
	bool has_file_modified_at_ns;
	int64_t oldest_file_modified_at_ns;
	bool has_oldest_file_modified_at_ns;
	int64_t latest_file_modified_at_ns;
	bool has_latest_file_modified_at_ns;
	const uint8_t *size_sketch;
	size_t size_sketch_len;
} FsMetaScannedListing;

typedef struct FsMetaScannedDir {
	const char *path;
	FsMetaDirStats stats;
	const uint8_t *recursive_size_sketch;
	size_t recursive_size_sketch_len;
	bool has_listing;
	FsMetaScannedListing listing;
} FsMetaScannedDir;

typedef struct FsMetaScanResult {
	char *normalized_root;
	uint64_t dirs_scanned;
	uint64_t files_scanned;
	uint64_t total_bytes;
	char *error_message;
} FsMetaScanResult;

typedef struct FsMetaMergeInput {
	FsMetaDirStats stats;
	const uint8_t *size_sketch;
	size_t size_sketch_len;
} FsMetaMergeInput;

typedef struct FsMetaMergedStats {
	FsMetaDirStats stats;
	uint8_t *recursive_size_sketch;
	size_t recursive_size_sketch_len;
	char *error_message;
} FsMetaMergedStats;

typedef struct FsMetaDirectListingResult {
	FsMetaDirStats direct_files;
	uint8_t *size_sketch;
	size_t size_sketch_len;
	bool has_dir_created_at;
	int64_t dir_created_at_sec;
	bool has_dir_mtime;
	int64_t dir_mtime_sec;
	int64_t dir_mtime_nsec;
	char *error_message;
} FsMetaDirectListingResult;

typedef bool (*FsMetaScanRowCallback)(const FsMetaScannedDir *dir, void *user_data);
typedef char *(*FsMetaUiQueryCallback)(const char *sql, void *user_data, char **out_error);
typedef void (*FsMetaUiFreeStringCallback)(char *ptr);

typedef struct FsMetaUiStatus {
	bool running;
	char *host;
	uint16_t port;
	char *url;
	char *error_message;
} FsMetaUiStatus;

FsMetaStatResult fs_meta_stat(const char *path, const FsMetaStorageConfig *config);
void fs_meta_free_stat_result(FsMetaStatResult *result);

FsMetaListResult fs_meta_list(const char *dir_path, size_t limit, const FsMetaStorageConfig *config);
void fs_meta_free_list_result(FsMetaListResult *result);

FsMetaScanResult fs_meta_scan_dir(const char *root_path, size_t concurrency, const FsMetaStorageConfig *config,
                                  FsMetaScanRowCallback callback, void *user_data);
void fs_meta_free_scan_result(FsMetaScanResult *result);

FsMetaMergedStats fs_meta_merge_dir_stats(const FsMetaMergeInput *inputs, size_t count, bool has_dir_created_at,
                                          int64_t dir_created_at_sec, bool has_dir_mtime, int64_t dir_mtime_sec,
                                          int64_t dir_mtime_nsec);
void fs_meta_free_merged_stats(FsMetaMergedStats *result);

FsMetaDirectListingResult fs_meta_direct_listing(const char *dir_path, const FsMetaStorageConfig *config);
void fs_meta_free_direct_listing(FsMetaDirectListingResult *result);

FsMetaUiStatus fs_meta_ui_start(const char *host, uint16_t port, FsMetaUiQueryCallback query_cb,
                                FsMetaUiFreeStringCallback free_cb, void *user_data);
FsMetaUiStatus fs_meta_ui_stop(void);
FsMetaUiStatus fs_meta_ui_status(void);
void fs_meta_free_ui_status(FsMetaUiStatus *status);

#ifdef __cplusplus
}
#endif
