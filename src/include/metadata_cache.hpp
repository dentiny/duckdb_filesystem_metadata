#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/common/unordered_map.hpp"
#include "duckdb/common/vector.hpp"

#include <cstdint>

namespace duckdb {

class ClientContext;

struct CachedDirStats {
	uint64_t size_bytes = 0;
	uint64_t file_count = 0;
	bool has_mtime = false;
	int64_t mtime_sec = 0;
	int64_t mtime_nsec = 0;
	bool has_created_at = false;
	int64_t created_at_sec = 0;
	bool has_oldest_file_mtime = false;
	int64_t oldest_file_mtime_sec = 0;
	bool has_latest_file_mtime = false;
	int64_t latest_file_mtime_sec = 0;
	bool has_percentiles = false;
	uint64_t size_p50 = 0;
	uint64_t size_p75 = 0;
	uint64_t size_p90 = 0;
	uint64_t size_p99 = 0;
	uint64_t size_p100 = 0;
};

// Queries _fs_metadata.dir_metadata in batches of <= 4 keys so DuckDB pushes IN
// filters down to the ART primary-key index instead of rewriting to a hash join.
unordered_map<string, CachedDirStats> LookupCachedDirStats(ClientContext &context, const string &catalog_name,
                                                           const vector<string> &paths);

} // namespace duckdb
