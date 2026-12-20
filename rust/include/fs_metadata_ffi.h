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
} FsMetaStorageConfig;

typedef struct FsMetaStatResult {
	int32_t kind;
	char *normalized_path;
	uint64_t size_bytes;
	bool has_size;
	int64_t created_at_sec;
	bool has_created_at;
	int64_t modified_at_sec;
	int64_t modified_at_nsec;
	bool has_modified_at;
	char *error_message;
} FsMetaStatResult;

typedef struct FsMetaListEntry {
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
} FsMetaListEntry;

typedef struct FsMetaListResult {
	FsMetaListEntry *entries;
	size_t count;
	bool truncated;
	char *error_message;
} FsMetaListResult;

FsMetaStatResult fs_meta_stat(const char *path, const FsMetaStorageConfig *config);
void fs_meta_free_stat_result(FsMetaStatResult *result);

FsMetaListResult fs_meta_list(const char *dir_path, size_t limit, const FsMetaStorageConfig *config);
void fs_meta_free_list_result(FsMetaListResult *result);

#ifdef __cplusplus
}
#endif
