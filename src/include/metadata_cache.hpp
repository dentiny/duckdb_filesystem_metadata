#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/common/typedefs.hpp"
#include "duckdb/common/unordered_map.hpp"
#include "duckdb/common/vector.hpp"
#include "fs_metadata_ffi.h"

namespace duckdb {

class ClientContext;
class DataChunk;

// Reads FsMetaDirStats columns starting at col_offset:
// (size_bytes, file_count, mtime_sec, mtime_nsec, created_at_sec, oldest_file_mtime_sec, latest_file_mtime_sec
//  [, size_p50, size_p75, size_p90, size_p99, size_p100]).
FsMetaDirStats ExtractDirStatsFromChunk(DataChunk &chunk, idx_t row, idx_t col_offset, bool with_percentiles);

// Queries _fs_metadata.dir_metadata in batches of <= 4 keys so DuckDB pushes IN
// filters down to the ART primary-key index instead of rewriting to a hash join.
unordered_map<string, FsMetaDirStats> LookupCachedDirStats(ClientContext &context, const string &catalog_name,
                                                           const vector<string> &paths);

} // namespace duckdb
