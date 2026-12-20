#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/common/unordered_map.hpp"
#include "duckdb/common/vector.hpp"
#include "fs_metadata_ffi.h"

namespace duckdb {

class ClientContext;

// Queries _fs_metadata.dir_metadata in batches of <= 4 keys so DuckDB pushes IN
// filters down to the ART primary-key index instead of rewriting to a hash join.
unordered_map<string, FsMetaDirStats> LookupCachedDirStats(ClientContext &context, const string &catalog_name,
                                                           const vector<string> &paths);

} // namespace duckdb
