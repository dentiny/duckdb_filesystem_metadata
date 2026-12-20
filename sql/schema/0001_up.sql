CREATE SCHEMA IF NOT EXISTS _fs_metadata;

CREATE TABLE _fs_metadata.dir_metadata (
    path VARCHAR PRIMARY KEY,
    stats STRUCT(
        size_bytes UBIGINT,
        file_count UBIGINT,
        mtime_sec BIGINT,
        mtime_nsec BIGINT,
        created_at_sec BIGINT,
        oldest_file_mtime_sec BIGINT,
        latest_file_mtime_sec BIGINT,
        size_p50 UBIGINT,
        size_p75 UBIGINT,
        size_p90 UBIGINT,
        size_p99 UBIGINT,
        size_p100 UBIGINT
    ) NOT NULL,
    listing STRUCT(
        subdir_names VARCHAR,
        created_at_ns BIGINT,
        modified_at_ns BIGINT,
        file_size_bytes UBIGINT,
        file_count UBIGINT,
        file_created_at_ns BIGINT,
        file_modified_at_ns BIGINT,
        oldest_file_modified_at_ns BIGINT,
        latest_file_modified_at_ns BIGINT,
        size_sketch BLOB
    ),
    recursive_size_sketch BLOB,
    scan_id BIGINT NOT NULL
);
