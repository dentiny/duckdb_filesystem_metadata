#include "populate_functions.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/connection.hpp"
#include "duckdb/main/prepared_statement.hpp"
#include "duckdb/main/query_result.hpp"
#include "fs_metadata_ffi.h"
#include "metadata_schema.hpp"
#include "sql_utils.hpp"
#include "storage_config.hpp"

#include <chrono>

namespace duckdb {

namespace {

constexpr const char *CREATE_STAGING_SQL = R"SQL(
CREATE OR REPLACE TEMP TABLE _fs_meta_staging (
    path VARCHAR NOT NULL,
    size_bytes UBIGINT NOT NULL,
    file_count UBIGINT NOT NULL,
    mtime_sec BIGINT,
    mtime_nsec BIGINT,
    created_at_sec BIGINT,
    oldest_file_mtime_sec BIGINT,
    latest_file_mtime_sec BIGINT,
    size_p50 UBIGINT,
    size_p75 UBIGINT,
    size_p90 UBIGINT,
    size_p99 UBIGINT,
    size_p100 UBIGINT,
    recursive_size_sketch BLOB,
    has_listing BOOLEAN NOT NULL,
    subdir_names VARCHAR,
    l_created_at_ns BIGINT,
    l_modified_at_ns BIGINT,
    l_file_size_bytes UBIGINT,
    l_file_count UBIGINT,
    l_file_created_at_ns BIGINT,
    l_file_modified_at_ns BIGINT,
    l_oldest_file_modified_at_ns BIGINT,
    l_latest_file_modified_at_ns BIGINT,
    l_size_sketch BLOB
)
)SQL";

constexpr const char *INSERT_STAGING_SQL =
    "INSERT INTO _fs_meta_staging VALUES ("
    "$1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14, "
    "$15, $16, $17, $18, $19, $20, $21, $22, $23, $24, $25)";

Value OptBigInt(bool present, int64_t val) {
	return present ? Value::BIGINT(val) : Value(LogicalType::BIGINT);
}

Value OptUBigInt(bool present, uint64_t val) {
	return present ? Value::UBIGINT(val) : Value(LogicalType::UBIGINT);
}

Value OptBlob(const uint8_t *data, size_t len) {
	if (!data || len == 0) {
		return Value(LogicalType::BLOB);
	}
	return Value::BLOB(data, static_cast<idx_t>(len));
}

struct ScanResultGuard {
	FsMetaScanResult res;
	explicit ScanResultGuard(FsMetaScanResult r) : res(r) {
	}
	~ScanResultGuard() {
		fs_meta_free_scan_result(&res);
	}
	ScanResultGuard(const ScanResultGuard &) = delete;
	ScanResultGuard &operator=(const ScanResultGuard &) = delete;
};

struct StagingCallbackContext {
	PreparedStatement *stmt = nullptr;
	string error;
};

bool StageRowCallback(const FsMetaScannedDir *dir, void *user_data) {
	auto *ctx = static_cast<StagingCallbackContext *>(user_data);
	const auto &s = dir->stats;
	const auto &l = dir->listing;

	vector<Value> params;
	params.reserve(25);
	params.emplace_back(dir->path ? string(dir->path) : "");
	params.emplace_back(Value::UBIGINT(s.size_bytes));
	params.emplace_back(Value::UBIGINT(s.file_count));
	params.emplace_back(OptBigInt(s.has_mtime, s.mtime_sec));
	params.emplace_back(OptBigInt(s.has_mtime, s.mtime_nsec));
	params.emplace_back(OptBigInt(s.has_created_at, s.created_at_sec));
	params.emplace_back(OptBigInt(s.has_oldest_file_mtime, s.oldest_file_mtime_sec));
	params.emplace_back(OptBigInt(s.has_latest_file_mtime, s.latest_file_mtime_sec));
	params.emplace_back(OptUBigInt(s.has_percentiles, s.size_p50));
	params.emplace_back(OptUBigInt(s.has_percentiles, s.size_p75));
	params.emplace_back(OptUBigInt(s.has_percentiles, s.size_p90));
	params.emplace_back(OptUBigInt(s.has_percentiles, s.size_p99));
	params.emplace_back(OptUBigInt(s.has_percentiles, s.size_p100));
	params.emplace_back(OptBlob(dir->recursive_size_sketch, dir->recursive_size_sketch_len));
	params.emplace_back(Value::BOOLEAN(dir->has_listing));
	if (dir->has_listing) {
		params.emplace_back(l.subdir_names ? string(l.subdir_names) : "");
		params.emplace_back(OptBigInt(l.has_created_at_ns, l.created_at_ns));
		params.emplace_back(OptBigInt(l.has_modified_at_ns, l.modified_at_ns));
		params.emplace_back(Value::UBIGINT(l.file_size_bytes));
		params.emplace_back(Value::UBIGINT(l.file_count));
		params.emplace_back(OptBigInt(l.has_file_created_at_ns, l.file_created_at_ns));
		params.emplace_back(OptBigInt(l.has_file_modified_at_ns, l.file_modified_at_ns));
		params.emplace_back(OptBigInt(l.has_oldest_file_modified_at_ns, l.oldest_file_modified_at_ns));
		params.emplace_back(OptBigInt(l.has_latest_file_modified_at_ns, l.latest_file_modified_at_ns));
		params.emplace_back(OptBlob(l.size_sketch, l.size_sketch_len));
	} else {
		params.emplace_back(Value(LogicalType::VARCHAR));
		params.emplace_back(Value(LogicalType::BIGINT));
		params.emplace_back(Value(LogicalType::BIGINT));
		params.emplace_back(Value(LogicalType::UBIGINT));
		params.emplace_back(Value(LogicalType::UBIGINT));
		params.emplace_back(Value(LogicalType::BIGINT));
		params.emplace_back(Value(LogicalType::BIGINT));
		params.emplace_back(Value(LogicalType::BIGINT));
		params.emplace_back(Value(LogicalType::BIGINT));
		params.emplace_back(Value(LogicalType::BLOB));
	}

	auto res = ctx->stmt->Execute(params);
	if (res->HasError()) {
		ctx->error = res->GetError();
		return false;
	}
	return true;
}

string BuildScopeDeletePredicate(const string &normalized_root) {
	if (normalized_root == "/") {
		return "path LIKE '/%'";
	}
	if (normalized_root == ".") {
		return "path NOT LIKE '/%' AND path NOT LIKE '%://%'";
	}
	const string prefix_pattern = StringUtil::Format("%s/%%", EscapeLikePattern(normalized_root));
	return StringUtil::Format("path = %s OR path LIKE %s ESCAPE '\\'", QuoteStringLiteral(normalized_root),
	                          QuoteStringLiteral(prefix_pattern));
}

void PublishStagedRows(Connection &conn, const string &catalog_name, const string &normalized_root, int64_t scan_id) {
	const string qualified_table = QualifiedMetadataTable(catalog_name);
	const string delete_where = BuildScopeDeletePredicate(normalized_root);

	ExecuteSQLOrThrow(conn, "BEGIN TRANSACTION", "Failed to start publish transaction");
	try {
		ExecuteSQLOrThrow(conn, StringUtil::Format("DELETE FROM %s WHERE %s", qualified_table, delete_where),
		                  "Failed to clear previous directory metadata");

		auto insert_sql = StringUtil::Format(
		    "INSERT INTO %s (path, stats, listing, recursive_size_sketch, scan_id) "
		    "SELECT path, "
		    "{'size_bytes': size_bytes, 'file_count': file_count, 'mtime_sec': mtime_sec, 'mtime_nsec': mtime_nsec, "
		    "'created_at_sec': created_at_sec, 'oldest_file_mtime_sec': oldest_file_mtime_sec, "
		    "'latest_file_mtime_sec': latest_file_mtime_sec, 'size_p50': size_p50, 'size_p75': size_p75, "
		    "'size_p90': size_p90, 'size_p99': size_p99, 'size_p100': size_p100}, "
		    "CASE WHEN has_listing THEN "
		    "{'subdir_names': subdir_names, 'created_at_ns': l_created_at_ns, 'modified_at_ns': l_modified_at_ns, "
		    "'file_size_bytes': l_file_size_bytes, 'file_count': l_file_count, "
		    "'file_created_at_ns': l_file_created_at_ns, 'file_modified_at_ns': l_file_modified_at_ns, "
		    "'oldest_file_modified_at_ns': l_oldest_file_modified_at_ns, "
		    "'latest_file_modified_at_ns': l_latest_file_modified_at_ns, 'size_sketch': l_size_sketch} "
		    "ELSE NULL END, "
		    "recursive_size_sketch, %lld "
		    "FROM temp.main._fs_meta_staging ORDER BY path",
		    qualified_table, static_cast<long long>(scan_id));
		ExecuteSQLOrThrow(conn, insert_sql, "Failed to insert scanned directory metadata");
		ExecuteSQLOrThrow(conn, "COMMIT", "Failed to commit directory metadata");
	} catch (...) {
		conn.Query("ROLLBACK");
		throw;
	}
}

struct PopulateBindData : public TableFunctionData {
	string root_path;
	size_t concurrency = 0;
	StorageConfigParams config;
};

struct PopulateGlobalState : public GlobalTableFunctionState {
	bool done = false;
};

unique_ptr<FunctionData> PopulateBind(ClientContext &context, TableFunctionBindInput &input,
                                      vector<LogicalType> &return_types, vector<string> &names) {
	if (input.inputs[0].IsNull()) {
		throw InvalidInputException("root_path cannot be NULL");
	}
	auto bind_data = make_uniq<PopulateBindData>();
	bind_data->root_path = input.inputs[0].GetValue<string>();
	bind_data->config = ExtractStorageConfig(input.named_parameters);

	auto conc_it = input.named_parameters.find("concurrency");
	if (conc_it != input.named_parameters.end() && !conc_it->second.IsNull()) {
		auto val = conc_it->second.GetValue<int64_t>();
		if (val < 0) {
			throw InvalidInputException("concurrency must be non-negative");
		}
		bind_data->concurrency = static_cast<size_t>(val);
	}

	names = {"root_path", "scan_id", "mode", "dirs_scanned", "files_scanned", "total_bytes", "duration_ms"};
	return_types = {LogicalType::VARCHAR, LogicalType::BIGINT,  LogicalType::VARCHAR, LogicalType::UBIGINT,
	                LogicalType::UBIGINT, LogicalType::UBIGINT, LogicalType::BIGINT};
	return std::move(bind_data);
}

unique_ptr<GlobalTableFunctionState> PopulateInit(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<PopulateGlobalState>();
}

void PopulateExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<PopulateGlobalState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return;
	}
	gstate.done = true;

	const auto &bind_data = data_p.bind_data->Cast<PopulateBindData>();
	const auto started = std::chrono::steady_clock::now();
	const int64_t scan_id = std::chrono::duration_cast<std::chrono::milliseconds>(
	                            std::chrono::system_clock::now().time_since_epoch())
	                            .count();

	auto schema_status = MetadataSchemaManager::EnsureMigrated(context, bind_data.config.catalog_name);

	Connection conn(*context.db);
	ExecuteSQLOrThrow(conn, CREATE_STAGING_SQL, "Failed to create temporary staging table");

	auto insert_stmt = conn.Prepare(INSERT_STAGING_SQL);
	if (insert_stmt->HasError()) {
		throw InvalidInputException("Failed to prepare staging insert: %s", insert_stmt->GetError());
	}

	StagingCallbackContext cb_ctx {insert_stmt.get(), ""};
	auto ffi_cfg = bind_data.config.ToFFI();

	ExecuteSQLOrThrow(conn, "BEGIN TRANSACTION", "Failed to start staging transaction");
	ScanResultGuard guard(
	    fs_meta_scan_dir(bind_data.root_path.c_str(), bind_data.concurrency, &ffi_cfg, StageRowCallback, &cb_ctx));
	if (guard.res.error_message != nullptr || !cb_ctx.error.empty()) {
		conn.Query("ROLLBACK");
		conn.Query("DROP TABLE IF EXISTS temp.main._fs_meta_staging");
		const string err = !cb_ctx.error.empty() ? cb_ctx.error : string(guard.res.error_message);
		throw IOException("fs_populate_cache failed: %s", err);
	}
	ExecuteSQLOrThrow(conn, "COMMIT", "Failed to commit staged scan rows");

	const string normalized_root = guard.res.normalized_root ? string(guard.res.normalized_root) : bind_data.root_path;
	try {
		PublishStagedRows(conn, schema_status.catalog_name, normalized_root, scan_id);
	} catch (...) {
		conn.Query("DROP TABLE IF EXISTS temp.main._fs_meta_staging");
		throw;
	}
	conn.Query("DROP TABLE IF EXISTS temp.main._fs_meta_staging");

	const int64_t duration_ms =
	    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();

	output.SetValue(0, 0, Value(normalized_root));
	output.SetValue(1, 0, Value::BIGINT(scan_id));
	output.SetValue(2, 0, Value("full"));
	output.SetValue(3, 0, Value::UBIGINT(guard.res.dirs_scanned));
	output.SetValue(4, 0, Value::UBIGINT(guard.res.files_scanned));
	output.SetValue(5, 0, Value::UBIGINT(guard.res.total_bytes));
	output.SetValue(6, 0, Value::BIGINT(duration_ms));
	output.SetCardinality(1);
}

} // namespace

void RegisterPopulateFunctions(ExtensionLoader &loader) {
	TableFunction populate_fn("fs_populate_cache", {LogicalType::VARCHAR}, PopulateExecute, PopulateBind, PopulateInit);
	populate_fn.named_parameters["concurrency"] = LogicalType::BIGINT;
	AddStorageNamedParams(populate_fn);
	loader.RegisterFunction(populate_fn);
}

} // namespace duckdb
