#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/function/table_function.hpp"
#include "fs_metadata_ffi.h"

#include <cstdint>
#include <limits>

namespace duckdb {

class ClientContext;
class DataChunk;
class ExtensionLoader;

struct StorageConfigParams {
	string endpoint;
	string region;
	string access_key_id;
	string secret_access_key;
	string session_token;
	bool enable_virtual_host_style = false;

	FsMetaStorageConfig ToFFI() const;
};

// Registers the 'oci' secret type (S3-compatible config) with DuckDB's SecretManager.
// Standard 's3' secrets are provided by DuckDB's httpfs extension and resolved automatically.
void RegisterSecretFunctions(ExtensionLoader &loader);

// Resolves object-storage credentials and endpoint for `path` from DuckDB's SecretManager
// (matching 's3' secrets for s3:// paths, and 'oci' or 's3' secrets for oci:// paths).
StorageConfigParams ResolveStorageConfig(ClientContext &context, const string &path);

string ExtractOptionalStringParam(const named_argument_map_t &named_parameters, const char *name,
                                  const string &default_val = "");
int64_t ExtractOptionalIntParam(const named_argument_map_t &named_parameters, const char *name, int64_t default_val,
                                int64_t min_val = 0, int64_t max_val = std::numeric_limits<int64_t>::max());

unique_ptr<GlobalTableFunctionState> InitSingleRowState(ClientContext &context, TableFunctionInitInput &input);
bool ConsumeSingleRow(TableFunctionInput &data_p, DataChunk &output);

} // namespace duckdb
