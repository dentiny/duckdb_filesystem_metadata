SELECT
    stats.size_bytes,
    stats.file_count,
    stats.mtime_sec,
    stats.mtime_nsec,
    stats.created_at_sec,
    stats.oldest_file_mtime_sec,
    stats.latest_file_mtime_sec,
    recursive_size_sketch
FROM %s
WHERE %s;
