#include "stat_functions.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/function/table_function.hpp"
#include "fs_metadata_ffi.h"
#include "metadata_cache.hpp"

#include <algorithm>

namespace duckdb {

namespace {

constexpr idx_t DEFAULT_LIST_LIMIT = 10000;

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

struct ListResultGuard {
	FsMetaListResult res;
	explicit ListResultGuard(FsMetaListResult r) : res(r) {
	}
	~ListResultGuard() {
		fs_meta_free_list_result(&res);
	}
	ListResultGuard(const ListResultGuard &) = delete;
	ListResultGuard &operator=(const ListResultGuard &) = delete;
};

struct StatRow {
	string name;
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

void WriteStatColumns(DataChunk &output, idx_t row_idx, idx_t col_offset, const StatRow &row) {
	output.SetValue(col_offset + 0, row_idx, Value(row.path));
	output.SetValue(col_offset + 1, row_idx, Value(row.kind));
	output.SetValue(col_offset + 2, row_idx, Value::BOOLEAN(row.is_cached));
	output.SetValue(col_offset + 3, row_idx, row.size_bytes);
	output.SetValue(col_offset + 4, row_idx, row.file_count);
	output.SetValue(col_offset + 5, row_idx, row.created_at);
	output.SetValue(col_offset + 6, row_idx, row.modified_at);
	output.SetValue(col_offset + 7, row_idx, row.oldest_file_modified_at);
	output.SetValue(col_offset + 8, row_idx, row.latest_file_modified_at);
	output.SetValue(col_offset + 9, row_idx, row.size_p50);
	output.SetValue(col_offset + 10, row_idx, row.size_p75);
	output.SetValue(col_offset + 11, row_idx, row.size_p90);
	output.SetValue(col_offset + 12, row_idx, row.size_p99);
	output.SetValue(col_offset + 13, row_idx, row.size_p100);
}

void AppendStatSchema(vector<string> &names, vector<LogicalType> &types) {
	names.insert(names.end(), {"path", "kind", "is_cached", "size_bytes", "file_count", "created_at", "modified_at",
	                           "oldest_file_modified_at", "latest_file_modified_at", "size_p50", "size_p75", "size_p90",
	                           "size_p99", "size_p100"});
	types.insert(types.end(), {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::BOOLEAN, LogicalType::UBIGINT,
	                           LogicalType::UBIGINT, LogicalType::TIMESTAMP, LogicalType::TIMESTAMP,
	                           LogicalType::TIMESTAMP, LogicalType::TIMESTAMP, LogicalType::UBIGINT,
	                           LogicalType::UBIGINT, LogicalType::UBIGINT, LogicalType::UBIGINT, LogicalType::UBIGINT});
}

// ---------------------------------------------------------------------------
// fs_stat(path, ...)
// ---------------------------------------------------------------------------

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
	AppendStatSchema(names, return_types);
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
	if (guard.res.kind == FS_META_KIND_NOT_FOUND) {
		throw IOException("Path not found: %s", bind_data.path);
	}

	StatRow row;
	row.path = guard.res.normalized_path ? string(guard.res.normalized_path) : bind_data.path;

	if (guard.res.kind == FS_META_KIND_FILE) {
		row.kind = "file";
		row.is_cached = false;
		if (guard.res.has_size) {
			row.size_bytes = Value::UBIGINT(guard.res.size_bytes);
		}
		if (guard.res.has_created_at) {
			row.created_at = TimestampFromEpoch(guard.res.created_at_sec, 0);
		}
		if (guard.res.has_modified_at) {
			row.modified_at = TimestampFromEpoch(guard.res.modified_at_sec, guard.res.modified_at_nsec);
		}
	} else {
		row.kind = "directory";
		if (guard.res.has_created_at) {
			row.created_at = TimestampFromEpoch(guard.res.created_at_sec, 0);
		}
		if (guard.res.has_modified_at) {
			row.modified_at = TimestampFromEpoch(guard.res.modified_at_sec, guard.res.modified_at_nsec);
		}
		auto cached_map = LookupCachedDirStats(context, bind_data.config.catalog_name, {row.path});
		auto it = cached_map.find(row.path);
		if (it != cached_map.end()) {
			ApplyCachedStats(row, it->second);
		}
	}

	WriteStatColumns(output, 0, 0, row);
	output.SetCardinality(1);
}

// ---------------------------------------------------------------------------
// fs_list(dir_path, ...)
// ---------------------------------------------------------------------------

struct ListBindData : public TableFunctionData {
	string dir_path;
	idx_t limit = DEFAULT_LIST_LIMIT;
	StorageConfigParams config;
};

struct ListGlobalState : public GlobalTableFunctionState {
	vector<StatRow> rows;
	idx_t offset = 0;
	bool initialized = false;
};

unique_ptr<FunctionData> ListBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<string> &names) {
	if (input.inputs[0].IsNull()) {
		throw InvalidInputException("dir_path cannot be NULL");
	}
	auto bind_data = make_uniq<ListBindData>();
	bind_data->dir_path = input.inputs[0].GetValue<string>();
	bind_data->config = ExtractStorageConfig(input.named_parameters);

	auto limit_it = input.named_parameters.find("limit");
	if (limit_it != input.named_parameters.end() && !limit_it->second.IsNull()) {
		auto val = limit_it->second.GetValue<int64_t>();
		if (val < 0) {
			throw InvalidInputException("limit must be non-negative");
		}
		bind_data->limit = static_cast<idx_t>(val);
	}

	names.push_back("name");
	return_types.push_back(LogicalType::VARCHAR);
	AppendStatSchema(names, return_types);
	return std::move(bind_data);
}

unique_ptr<GlobalTableFunctionState> ListInit(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<ListGlobalState>();
}

void ListExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<ListGlobalState>();
	const auto &bind_data = data_p.bind_data->Cast<ListBindData>();

	if (!gstate.initialized) {
		gstate.initialized = true;
		auto ffi_cfg = bind_data.config.ToFFI();
		ListResultGuard guard(fs_meta_list(bind_data.dir_path.c_str(), bind_data.limit, &ffi_cfg));
		if (guard.res.error_message != nullptr) {
			throw IOException("fs_list failed: %s", guard.res.error_message);
		}

		vector<string> dir_paths;
		gstate.rows.reserve(guard.res.count);
		for (size_t i = 0; i < guard.res.count; i++) {
			const auto &entry = guard.res.entries[i];
			StatRow row;
			row.name = entry.name ? string(entry.name) : "";
			row.path = entry.path ? string(entry.path) : "";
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
			if (entry.kind == FS_META_KIND_DIRECTORY) {
				dir_paths.push_back(row.path);
			}
			gstate.rows.push_back(std::move(row));
		}

		if (!dir_paths.empty()) {
			auto cached_map = LookupCachedDirStats(context, bind_data.config.catalog_name, dir_paths);
			for (auto &row : gstate.rows) {
				if (row.kind != "directory") {
					continue;
				}
				auto it = cached_map.find(row.path);
				if (it != cached_map.end()) {
					ApplyCachedStats(row, it->second);
				}
			}
		}
	}

	const idx_t remaining = gstate.rows.size() - gstate.offset;
	const idx_t count = std::min<idx_t>(remaining, STANDARD_VECTOR_SIZE);
	for (idx_t i = 0; i < count; i++) {
		const auto &row = gstate.rows[gstate.offset + i];
		output.SetValue(0, i, Value(row.name));
		WriteStatColumns(output, i, 1, row);
	}
	gstate.offset += count;
	output.SetCardinality(count);
}

void AddStorageNamedParams(TableFunction &fn) {
	fn.named_parameters["catalog_name"] = LogicalType::VARCHAR;
	fn.named_parameters["endpoint"] = LogicalType::VARCHAR;
	fn.named_parameters["region"] = LogicalType::VARCHAR;
	fn.named_parameters["access_key_id"] = LogicalType::VARCHAR;
	fn.named_parameters["secret_access_key"] = LogicalType::VARCHAR;
}

} // namespace

void RegisterStatFunctions(ExtensionLoader &loader) {
	TableFunction stat_fn("fs_stat", {LogicalType::VARCHAR}, StatExecute, StatBind, StatInit);
	AddStorageNamedParams(stat_fn);
	loader.RegisterFunction(stat_fn);

	TableFunction list_fn("fs_list", {LogicalType::VARCHAR}, ListExecute, ListBind, ListInit);
	list_fn.named_parameters["limit"] = LogicalType::BIGINT;
	AddStorageNamedParams(list_fn);
	loader.RegisterFunction(list_fn);
}

} // namespace duckdb
