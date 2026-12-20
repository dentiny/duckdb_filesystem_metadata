#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/function/table_function.hpp"
#include "fs_metadata_ffi.h"

namespace duckdb {

struct StorageConfigParams {
	string catalog_name;
	string endpoint;
	string region;
	string access_key_id;
	string secret_access_key;

	FsMetaStorageConfig ToFFI() const;
};

StorageConfigParams ExtractStorageConfig(const named_argument_map_t &named_parameters);
void AddStorageNamedParams(TableFunction &fn);

} // namespace duckdb
