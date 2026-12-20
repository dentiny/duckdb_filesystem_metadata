INSERT INTO %s (path, stats, listing, recursive_size_sketch, scan_id)
SELECT
    path,
    {
        'size_bytes': size_bytes,
        'file_count': file_count,
        'mtime_sec': mtime_sec,
        'mtime_nsec': mtime_nsec,
        'created_at_sec': created_at_sec,
        'oldest_file_mtime_sec': oldest_file_mtime_sec,
        'latest_file_mtime_sec': latest_file_mtime_sec,
        'size_p50': size_p50,
        'size_p75': size_p75,
        'size_p90': size_p90,
        'size_p99': size_p99,
        'size_p100': size_p100
    },
    CASE WHEN has_listing THEN
        {
            'subdir_names': subdir_names,
            'created_at_ns': l_created_at_ns,
            'modified_at_ns': l_modified_at_ns,
            'file_size_bytes': l_file_size_bytes,
            'file_count': l_file_count,
            'file_created_at_ns': l_file_created_at_ns,
            'file_modified_at_ns': l_file_modified_at_ns,
            'oldest_file_modified_at_ns': l_oldest_file_modified_at_ns,
            'latest_file_modified_at_ns': l_latest_file_modified_at_ns,
            'size_sketch': l_size_sketch
        }
    ELSE NULL END,
    recursive_size_sketch,
    %lld
FROM temp.main._fs_meta_staging
ORDER BY path;
