#include "stat_functions.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/function/table_function.hpp"
#include "fs_metadata_ffi.h"
#include "metadata_cache.hpp"

namespace duckdb {

namespace {

struct StorageConfigParams {
	string catalog_name;
	string endpoint;
	string region;
	string access_key_id;
	string secret_access_key;

	FsMetaStorageConfig ToFFI() const {
		FsMetaStorageConfig cfg;
		cfg.endpoint = endpoint.empty() ? nullptr : endpoint.c_str();
		cfg.region = region.empty() ? nullptr : region.c_str();
		cfg.access_key_id = access_key_id.empty() ? nullptr : access_key_id.c_str();
		cfg.secret_access_key = secret_access_key.empty() ? nullptr : secret_access_key.c_str();
		return cfg;
	}
};

string ExtractOptionalStringParam(const named_argument_map_t &named_parameters, const char *name) {
	auto it = named_parameters.find(name);
	if (it == named_parameters.end() || it->second.IsNull()) {
		return "";
	}
	return it->second.GetValue<string>();
}

StorageConfigParams ExtractStorageConfig(const named_argument_map_t &named_parameters) {
	StorageConfigParams params;
	params.catalog_name = ExtractOptionalStringParam(named_parameters, "catalog_name");
	params.endpoint = ExtractOptionalStringParam(named_parameters, "endpoint");
	params.region = ExtractOptionalStringParam(named_parameters, "region");
	params.access_key_id = ExtractOptionalStringParam(named_parameters, "access_key_id");
	params.secret_access_key = ExtractOptionalStringParam(named_parameters, "secret_access_key");
	return params;
}

Value TimestampFromEpoch(int64_t sec, int64_t nsec) {
	return Value::TIMESTAMP(Timestamp::FromEpochMicroSeconds(sec * 1000000 + nsec / 1000));
}

struct StatResultGuard {
	FsMetaStatResult res;
	explicit StatResultGuard(FsMetaStatResult r) : res(r) {
	}
	~StatResultGuard() {
		fs_meta_free_stat_result(&res);
	}
	StatResultGuard(const StatResultGuard &) = delete;
	StatResultGuard &operator=(const StatResultGuard &) = delete;
};

struct StatRow {
	string path;
	string kind;
	bool is_cached = false;
	Value size_bytes = Value(LogicalType::UBIGINT);
	Value file_count = Value(LogicalType::UBIGINT);
	Value created_at = Value(LogicalType::TIMESTAMP);
	Value modified_at = Value(LogicalType::TIMESTAMP);
	Value oldest_file_modified_at = Value(LogicalType::TIMESTAMP);
	Value latest_file_modified_at = Value(LogicalType::TIMESTAMP);
	Value size_p50 = Value(LogicalType::UBIGINT);
	Value size_p75 = Value(LogicalType::UBIGINT);
	Value size_p90 = Value(LogicalType::UBIGINT);
	Value size_p99 = Value(LogicalType::UBIGINT);
	Value size_p100 = Value(LogicalType::UBIGINT);
};

StatRow RowFromFFIEntry(const FsMetaEntry &entry, const string &fallback_path) {
	StatRow row;
	row.path = entry.path ? string(entry.path) : fallback_path;
	row.kind = (entry.kind == FS_META_KIND_DIRECTORY) ? "directory" : "file";
	if (entry.kind == FS_META_KIND_FILE && entry.has_size) {
		row.size_bytes = Value::UBIGINT(entry.size_bytes);
	}
	if (entry.has_created_at) {
		row.created_at = TimestampFromEpoch(entry.created_at_sec, 0);
	}
	if (entry.has_modified_at) {
		row.modified_at = TimestampFromEpoch(entry.modified_at_sec, entry.modified_at_nsec);
	}
	return row;
}

void ApplyCachedStats(StatRow &row, const CachedDirStats &cached) {
	row.is_cached = true;
	row.size_bytes = Value::UBIGINT(cached.size_bytes);
	row.file_count = Value::UBIGINT(cached.file_count);
	if (cached.has_created_at) {
		row.created_at = TimestampFromEpoch(cached.created_at_sec, 0);
	}
	if (cached.has_mtime) {
		row.modified_at = TimestampFromEpoch(cached.mtime_sec, cached.mtime_nsec);
	}
	if (cached.has_oldest_file_mtime) {
		row.oldest_file_modified_at = TimestampFromEpoch(cached.oldest_file_mtime_sec, 0);
	}
	if (cached.has_latest_file_mtime) {
		row.latest_file_modified_at = TimestampFromEpoch(cached.latest_file_mtime_sec, 0);
	}
	if (cached.has_percentiles) {
		row.size_p50 = Value::UBIGINT(cached.size_p50);
		row.size_p75 = Value::UBIGINT(cached.size_p75);
		row.size_p90 = Value::UBIGINT(cached.size_p90);
		row.size_p99 = Value::UBIGINT(cached.size_p99);
		row.size_p100 = Value::UBIGINT(cached.size_p100);
	}
}

struct StatBindData : public TableFunctionData {
	string path;
	StorageConfigParams config;
};

struct StatGlobalState : public GlobalTableFunctionState {
	bool done = false;
};

unique_ptr<FunctionData> StatBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<string> &names) {
	if (input.inputs[0].IsNull()) {
		throw InvalidInputException("path cannot be NULL");
	}
	auto bind_data = make_uniq<StatBindData>();
	bind_data->path = input.inputs[0].GetValue<string>();
	bind_data->config = ExtractStorageConfig(input.named_parameters);

	names = {"path",
	         "kind",
	         "is_cached",
	         "size_bytes",
	         "file_count",
	         "created_at",
	         "modified_at",
	         "oldest_file_modified_at",
	         "latest_file_modified_at",
	         "size_p50",
	         "size_p75",
	         "size_p90",
	         "size_p99",
	         "size_p100"};
	return_types = {LogicalType::VARCHAR,   LogicalType::VARCHAR,   LogicalType::BOOLEAN,   LogicalType::UBIGINT,
	                LogicalType::UBIGINT,   LogicalType::TIMESTAMP, LogicalType::TIMESTAMP, LogicalType::TIMESTAMP,
	                LogicalType::TIMESTAMP, LogicalType::UBIGINT,   LogicalType::UBIGINT,   LogicalType::UBIGINT,
	                LogicalType::UBIGINT,   LogicalType::UBIGINT};
	return std::move(bind_data);
}

unique_ptr<GlobalTableFunctionState> StatInit(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<StatGlobalState>();
}

void StatExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<StatGlobalState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return;
	}
	gstate.done = true;

	const auto &bind_data = data_p.bind_data->Cast<StatBindData>();
	auto ffi_cfg = bind_data.config.ToFFI();
	StatResultGuard guard(fs_meta_stat(bind_data.path.c_str(), &ffi_cfg));

	if (guard.res.error_message != nullptr) {
		throw IOException("fs_stat failed: %s", guard.res.error_message);
	}
	if (guard.res.entry.kind == FS_META_KIND_NOT_FOUND) {
		throw IOException("Path not found: %s", bind_data.path);
	}

	StatRow row = RowFromFFIEntry(guard.res.entry, bind_data.path);
	if (guard.res.entry.kind == FS_META_KIND_DIRECTORY) {
		auto cached = LookupCachedDirStats(context, bind_data.config.catalog_name, {row.path});
		auto it = cached.find(row.path);
		if (it != cached.end()) {
			ApplyCachedStats(row, it->second);
		}
	}

	output.SetValue(0, 0, Value(row.path));
	output.SetValue(1, 0, Value(row.kind));
	output.SetValue(2, 0, Value::BOOLEAN(row.is_cached));
	output.SetValue(3, 0, row.size_bytes);
	output.SetValue(4, 0, row.file_count);
	output.SetValue(5, 0, row.created_at);
	output.SetValue(6, 0, row.modified_at);
	output.SetValue(7, 0, row.oldest_file_modified_at);
	output.SetValue(8, 0, row.latest_file_modified_at);
	output.SetValue(9, 0, row.size_p50);
	output.SetValue(10, 0, row.size_p75);
	output.SetValue(11, 0, row.size_p90);
	output.SetValue(12, 0, row.size_p99);
	output.SetValue(13, 0, row.size_p100);
	output.SetCardinality(1);
}

} // namespace

void RegisterStatFunctions(ExtensionLoader &loader) {
	TableFunction stat_fn("fs_stat", {LogicalType::VARCHAR}, StatExecute, StatBind, StatInit);
	stat_fn.named_parameters["catalog_name"] = LogicalType::VARCHAR;
	stat_fn.named_parameters["endpoint"] = LogicalType::VARCHAR;
	stat_fn.named_parameters["region"] = LogicalType::VARCHAR;
	stat_fn.named_parameters["access_key_id"] = LogicalType::VARCHAR;
	stat_fn.named_parameters["secret_access_key"] = LogicalType::VARCHAR;
	loader.RegisterFunction(stat_fn);
}

} // namespace duckdb
