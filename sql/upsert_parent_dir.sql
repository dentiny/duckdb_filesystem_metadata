INSERT INTO %s (path, stats, listing, recursive_size_sketch, scan_id)
VALUES (
    $1,
    {
        'size_bytes': $2,
        'file_count': $3,
        'mtime_sec': $4,
        'mtime_nsec': $5,
        'created_at_sec': $6,
        'oldest_file_mtime_sec': $7,
        'latest_file_mtime_sec': $8,
        'size_p50': $9,
        'size_p75': $10,
        'size_p90': $11,
        'size_p99': $12,
        'size_p100': $13
    },
    NULL,
    $14,
    $15
)
ON CONFLICT (path) DO UPDATE SET
    stats = excluded.stats,
    recursive_size_sketch = excluded.recursive_size_sketch,
    scan_id = excluded.scan_id;
