#include "stat_functions.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/function/table_function.hpp"
#include "ffi_guard.hpp"
#include "fs_metadata_ffi.h"
#include "metadata_cache.hpp"
#include "storage_config.hpp"

#include <algorithm>

namespace duckdb {

namespace {

constexpr int64_t DEFAULT_LIST_LIMIT = 10000;

Value TimestampFromEpoch(int64_t sec, int64_t nsec) {
	return Value::TIMESTAMP(Timestamp::FromEpochMicroSeconds(sec * 1000000 + nsec / 1000));
}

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

StatRow RowFromFFIEntry(const FsMetaEntry &entry, const string &fallback_path) {
	StatRow row;
	row.name = entry.name ? string(entry.name) : "";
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

void ApplyCachedStats(StatRow &row, const FsMetaDirStats &cached) {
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

void AppendStatSchema(vector<Identifier> &names, vector<LogicalType> &types) {
	for (const char *col : {"path", "kind", "is_cached", "size_bytes", "file_count", "created_at", "modified_at",
	                        "oldest_file_modified_at", "latest_file_modified_at", "size_p50", "size_p75", "size_p90",
	                        "size_p99", "size_p100"}) {
		names.emplace_back(col);
	}
	types.insert(types.end(), {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::BOOLEAN, LogicalType::UBIGINT,
	                           LogicalType::UBIGINT, LogicalType::TIMESTAMP, LogicalType::TIMESTAMP,
	                           LogicalType::TIMESTAMP, LogicalType::TIMESTAMP, LogicalType::UBIGINT,
	                           LogicalType::UBIGINT, LogicalType::UBIGINT, LogicalType::UBIGINT, LogicalType::UBIGINT});
}

void AppendStatColumns(DataChunk &output, idx_t col_offset, const StatRow &row) {
	output.data[col_offset + 0].Append(Value(row.path));
	output.data[col_offset + 1].Append(Value(row.kind));
	output.data[col_offset + 2].Append(Value::BOOLEAN(row.is_cached));
	output.data[col_offset + 3].Append(row.size_bytes);
	output.data[col_offset + 4].Append(row.file_count);
	output.data[col_offset + 5].Append(row.created_at);
	output.data[col_offset + 6].Append(row.modified_at);
	output.data[col_offset + 7].Append(row.oldest_file_modified_at);
	output.data[col_offset + 8].Append(row.latest_file_modified_at);
	output.data[col_offset + 9].Append(row.size_p50);
	output.data[col_offset + 10].Append(row.size_p75);
	output.data[col_offset + 11].Append(row.size_p90);
	output.data[col_offset + 12].Append(row.size_p99);
	output.data[col_offset + 13].Append(row.size_p100);
}

// ---------------------------------------------------------------------------
// fs_stat(path, ...)
// ---------------------------------------------------------------------------

struct StatBindData : public TableFunctionData {
	string path;
	string catalog_name;
};

unique_ptr<FunctionData> StatBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<Identifier> &names) {
	if (input.inputs[0].IsNull()) {
		throw InvalidInputException("path cannot be NULL");
	}
	auto bind_data = make_uniq<StatBindData>();
	bind_data->path = input.inputs[0].GetValue<string>();
	bind_data->catalog_name = ExtractOptionalStringParam(input.named_parameters, "catalog_name");
	AppendStatSchema(names, return_types);
	return std::move(bind_data);
}

void StatExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	if (!ConsumeSingleRow(data_p, output)) {
		return;
	}
	const auto &bind_data = data_p.bind_data->Cast<StatBindData>();
	auto storage_cfg = ResolveStorageConfig(context, bind_data.path);
	auto ffi_cfg = storage_cfg.ToFFI();
	FfiGuard guard(fs_meta_stat(bind_data.path.c_str(), &ffi_cfg), fs_meta_free_stat_result);

	if (guard.res.error_message != nullptr) {
		throw IOException("fs_stat failed: %s", guard.res.error_message);
	}
	if (guard.res.entry.kind == FS_META_KIND_NOT_FOUND) {
		throw IOException("Path not found: %s", bind_data.path);
	}

	StatRow row = RowFromFFIEntry(guard.res.entry, bind_data.path);
	if (guard.res.entry.kind == FS_META_KIND_DIRECTORY) {
		auto cached = LookupCachedDirStats(context, bind_data.catalog_name, {row.path});
		auto it = cached.find(row.path);
		if (it != cached.end()) {
			ApplyCachedStats(row, it->second);
		}
	}

	AppendStatColumns(output, 0, row);
	output.CheckCardinality(1);
}

// ---------------------------------------------------------------------------
// fs_list(dir_path, ...)
// ---------------------------------------------------------------------------

struct ListBindData : public TableFunctionData {
	string dir_path;
	string catalog_name;
	idx_t limit = static_cast<idx_t>(DEFAULT_LIST_LIMIT);
};

struct ListGlobalState : public GlobalTableFunctionState {
	vector<StatRow> rows;
	idx_t offset = 0;
	bool initialized = false;
};

unique_ptr<FunctionData> ListBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<Identifier> &names) {
	if (input.inputs[0].IsNull()) {
		throw InvalidInputException("dir_path cannot be NULL");
	}
	auto bind_data = make_uniq<ListBindData>();
	bind_data->dir_path = input.inputs[0].GetValue<string>();
	bind_data->catalog_name = ExtractOptionalStringParam(input.named_parameters, "catalog_name");
	bind_data->limit = static_cast<idx_t>(ExtractOptionalIntParam(input.named_parameters, "limit", DEFAULT_LIST_LIMIT));

	names.emplace_back("name");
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
		auto storage_cfg = ResolveStorageConfig(context, bind_data.dir_path);
		auto ffi_cfg = storage_cfg.ToFFI();
		FfiGuard guard(fs_meta_list(bind_data.dir_path.c_str(), bind_data.limit, &ffi_cfg), fs_meta_free_list_result);
		if (guard.res.error_message != nullptr) {
			throw IOException("fs_list failed: %s", guard.res.error_message);
		}

		vector<string> dir_paths;
		gstate.rows.reserve(guard.res.count);
		for (size_t i = 0; i < guard.res.count; i++) {
			StatRow row = RowFromFFIEntry(guard.res.entries[i], "");
			if (row.kind == "directory") {
				dir_paths.push_back(row.path);
			}
			gstate.rows.push_back(std::move(row));
		}

		if (!dir_paths.empty()) {
			auto cached = LookupCachedDirStats(context, bind_data.catalog_name, dir_paths);
			for (auto &row : gstate.rows) {
				if (row.kind != "directory") {
					continue;
				}
				auto it = cached.find(row.path);
				if (it != cached.end()) {
					ApplyCachedStats(row, it->second);
				}
			}
		}
	}

	const idx_t remaining = gstate.rows.size() - gstate.offset;
	const idx_t count = std::min<idx_t>(remaining, STANDARD_VECTOR_SIZE);
	for (idx_t i = 0; i < count; i++) {
		const auto &row = gstate.rows[gstate.offset + i];
		output.data[0].Append(Value(row.name));
		AppendStatColumns(output, 1, row);
	}
	gstate.offset += count;
	output.CheckCardinality(count);
}

} // namespace

void RegisterStatFunctions(ExtensionLoader &loader) {
	TableFunction stat_fn("fs_stat", {LogicalType::VARCHAR}, StatExecute, StatBind, InitSingleRowState);
	stat_fn.GetSignature().WithTypedKwargs(
	    "options", [](TypedKwargs &options) { options.Add("catalog_name", LogicalType::VARCHAR); });
	loader.RegisterFunction(stat_fn);

	TableFunction list_fn("fs_list", {LogicalType::VARCHAR}, ListExecute, ListBind, ListInit);
	list_fn.GetSignature().WithTypedKwargs("options", [](TypedKwargs &options) {
		options.Add("limit", LogicalType::BIGINT).Add("catalog_name", LogicalType::VARCHAR);
	});
	loader.RegisterFunction(list_fn);
}

} // namespace duckdb
