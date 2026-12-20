# filesystem_metadata

A DuckDB extension for indexing, caching, querying, and visually browsing **recursive directory metadata** across local POSIX filesystems and S3-compatible / OCI object storage.

Powered by DuckDB for analytical querying and persistent metadata storage, [`dentiny/dir-metadata`](https://github.com/dentiny/dir-metadata) + [Apache OpenDAL](https://opendal.apache.org/) in Rust for concurrent scanning and mergeable KLL size sketches, and [`duck_schema`](https://github.com/dentiny/duckdb_schema_management) for versioned metadata schema management.

---

## Motivation

### Why is directory metadata hard to get?
Reading metadata for a single file is cheap (`stat` / `HEAD`), so most tools work well at the file level. **Directory-level recursive metadata**, however, is expensive and slow to obtain on demand:

- On large local or shared POSIX filesystems (NFS, Lustre, GPFS), running `du` or `find` across millions of files takes minutes to hours and stalls shared metadata servers.
- On object storage (S3, OCI Object Storage), directories do not exist as native objects at all — computing the size or file count of a prefix requires paginated `ListObjectsV2` scans every time.

`filesystem_metadata` scans a directory tree or bucket prefix **once** with high concurrency in Rust, persists per-directory summaries into a DuckDB table (`_fs_metadata.dir_metadata` with an ART primary-key index on `path`), and serves subsequent directory lookups and listings instantly from cache while keeping individual file metadata live. When a single subdirectory changes, an **incremental subtree scan** refreshes only that subtree and cascades updated stats up its ancestor chain without re-scanning untouched siblings.

### Why these specific metadata fields?
Every cached directory stores a compact set of metrics designed for **storage attribution, I/O health, and lifecycle management**:

| Metadata | Why we collect it |
| --- | --- |
| **Recursive `size_bytes` & `file_count`** | **Size-based attribution and capacity management** — immediately identify which datasets, checkpoints, teams, or prefixes consume storage without repeated full walks. |
| **File size percentiles (`size_p50`, `size_p75`, `size_p90`, `size_p99`, `size_p100`) + mergeable KLL sketch** | **Preventing excessive RPS / small-file storms** — total bytes alone hides I/O patterns. A 36 GiB directory with 3.4M files (`P50 = 6 KiB`) generates massive `STAT`/`GET`/`LIST` RPS pressure, throttling, and request-cost amplification compared to a 13 TiB sharded Parquet directory (`P50 ≈ 1 GiB`). Storing serialized KLL sketches allows accurate percentile re-aggregation on parent directories after incremental subtree refreshes. |
| **Timestamps (`created_at`, `modified_at`, `oldest_file_modified_at`, `latest_file_modified_at`)** | **Cold-data detection and retention management** — distinguish active prefixes from stale trees eligible for tiering, compaction, or cleanup. |

---

## Workflow & Usage

Start DuckDB against a persistent `.duckdb` file so your cached directory metadata persists across sessions:

```sh
duckdb metadata_cache.duckdb
```

### 1. Load extensions and initialize the metadata schema

`filesystem_metadata` uses the [`duck_schema`](https://github.com/dentiny/duckdb_schema_management) community extension to version and migrate its `_fs_metadata.dir_metadata` table:

```sql
INSTALL duck_schema FROM community;
LOAD duck_schema;
LOAD filesystem_metadata;

-- Initialize (or migrate) _fs_metadata.dir_metadata; idempotent
SELECT * FROM fs_metadata_init();

-- Check current schema version
SELECT * FROM fs_metadata_schema_version();
```

### 2. Configure object storage backends via `CREATE SECRET` (optional)

For local POSIX directories, no secret is needed. For `s3://` or `oci://` backends, configure credentials and endpoints using standard DuckDB [`CREATE SECRET`](https://duckdb.org/docs/stable/sql/statements/create_secret.html) — `fs_populate_cache`, `fs_stat`, `fs_list`, and the embedded Web UI all resolve the best matching secret automatically by URI scope:

```sql
-- Standard S3 (or S3-compatible MinIO / R2) via DuckDB's s3 secret type
CREATE SECRET my_s3 (
    TYPE s3,
    KEY_ID '...',
    SECRET '...',
    REGION 'us-east-1',
    ENDPOINT 's3.us-east-1.amazonaws.com',
    SCOPE 's3://training-lake'
);

-- OCI Object Storage (S3-compatible) via the extension's oci secret type
CREATE SECRET my_oci (
    TYPE oci,
    KEY_ID '...',
    SECRET '...',
    REGION 'us-ashburn-1',
    ENDPOINT '<namespace>.compat.objectstorage.us-ashburn-1.oraclecloud.com',
    SCOPE 'oci://training-lake'
);
```

### 3. Populate the directory metadata cache

#### Full scan (local directory or S3 / OCI bucket prefix)

```sql
-- Local directory (automatically initializes schema if needed)
SELECT * FROM fs_populate_cache('/mnt/ml-storage/datasets');

-- Object storage prefix (credentials & endpoint resolved from CREATE SECRET)
SELECT * FROM fs_populate_cache('s3://training-lake/raw-events', concurrency := 32);
```

#### Incremental single-subtree refresh

When only one subdirectory changes, pass `target_dir` to scan only that subtree and cascade-recompute stats (including KLL size percentiles) for every ancestor up to `root_path` in a single transaction:

```sql
SELECT * FROM fs_populate_cache(
    '/mnt/ml-storage/datasets',
    target_dir := '/mnt/ml-storage/datasets/token-cache-smallfiles'
);
```

### 4. Query metadata with SQL

```sql
-- Stat a file (live) or directory (cache-only lookup)
SELECT path, kind, is_cached, size_bytes, file_count, size_p50, size_p99, size_p100
FROM fs_stat('/mnt/ml-storage/datasets');

-- List immediate entries, enriching subdirectories with cached recursive stats
SELECT name, kind, is_cached, size_bytes, file_count, size_p50, modified_at
FROM fs_list('/mnt/ml-storage/datasets')
ORDER BY size_bytes DESC NULLS LAST;
```

You can also run ad-hoc analytics directly on `_fs_metadata.dir_metadata`:

```sql
-- Size-based attribution: top 10 largest directories
SELECT path, stats.size_bytes, stats.file_count, stats.size_p50, stats.size_p99
FROM _fs_metadata.dir_metadata
ORDER BY stats.size_bytes DESC
LIMIT 10;

-- Spot small-file RPS hotspots (many files with small median file size)
SELECT path, stats.file_count, stats.size_bytes, stats.size_p50, stats.size_p99
FROM _fs_metadata.dir_metadata
WHERE stats.file_count >= 100000 AND stats.size_p50 < 65536
ORDER BY stats.file_count DESC;
```

### 5. Browse interactively with the embedded Web UI

Start the built-in HTTP server directly from DuckDB. By default, `fs_ui_start()` binds to `127.0.0.1` on an **OS-assigned available free port** and returns the clickable `url`:

```sql
-- Start on an automatically chosen free port
SELECT * FROM fs_ui_start();
-- ┌─────────┬───────────┬───────┬────────────────────────┐
-- │ running │   host    │ port  │          url           │
-- ├─────────┼───────────┼───────┼────────────────────────┤
-- │ true    │ 127.0.0.1 │ 54321 │ http://127.0.0.1:54321 │
-- └─────────┴───────────┴───────┴────────────────────────┘

-- Optional: bind to a specific host and/or port
SELECT * FROM fs_ui_start(host := '127.0.0.1', port := 8080);

-- Inspect status or stop the server
SELECT * FROM fs_ui_status();
SELECT * FROM fs_ui_stop();
```

#### Locations & Cached Roots
Enter any local path or `s3://` / `oci://` URI (credentials are automatically resolved from DuckDB `CREATE SECRET`) or jump directly into any directory already cached in DuckDB:

![Locations and Cached Roots](docs/images/ui-locations.png)

#### Directory Browser
Navigate with breadcrumbs or path jump, sort by recursive size / timestamps, inspect cached file counts, trigger a full **Populate Cache**, or click **Refresh Subtree** on an individual subdirectory:

![Directory Browser](docs/images/ui-browser.png)

#### Directory Attributes & File Size Distribution
Click any cached directory's file-count pill to inspect its recursive summary, **P50 / P75 / P90 / P99 / P100** file size distribution cards (making small-file RPS hotspots immediately visible), and oldest/latest file modification timestamps:

![Directory Attributes Modal](docs/images/ui-dir-attributes.png)

---

## SQL Function Reference

| Function | Description | Key Parameters |
| --- | --- | --- |
| `fs_metadata_init()` | Creates or migrates `_fs_metadata.dir_metadata` via `duck_schema`. | `catalog_name` |
| `fs_metadata_schema_version()` | Returns current and target metadata schema version. | `catalog_name` |
| `fs_populate_cache(root_path)` | Scans `root_path` (full mode) or `target_dir` + ancestors (subtree mode) into `_fs_metadata.dir_metadata`. | `target_dir`, `concurrency`, `catalog_name` |
| `fs_stat(path)` | Live stat for files/objects; cache-only recursive stats lookup for directories. | `catalog_name` |
| `fs_list(dir_path)` | Lists immediate children and joins subdirectories with cached stats (chunked ART point lookups). | `limit`, `catalog_name` |
| `fs_ui_start()` | Starts the embedded Web UI server (defaults to `127.0.0.1` + OS-assigned free port). | `host`, `port` |
| `fs_ui_status()` | Returns whether the UI server is running along with its bound host, port, and URL. | — |
| `fs_ui_stop()` | Gracefully stops the embedded UI server. | — |
