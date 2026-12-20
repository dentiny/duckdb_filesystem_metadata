SELECT
    listing IS NOT NULL,
    listing.created_at_ns,
    listing.modified_at_ns,
    listing.file_size_bytes,
    listing.file_count,
    listing.file_created_at_ns,
    listing.file_modified_at_ns,
    listing.oldest_file_modified_at_ns,
    listing.latest_file_modified_at_ns,
    listing.size_sketch
FROM %s
WHERE path = %s
LIMIT 1;
