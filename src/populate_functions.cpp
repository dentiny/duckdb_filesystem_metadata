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
#include "embedded_sql.hpp"
#include "ffi_guard.hpp"
#include "fs_metadata_ffi.h"
#include "metadata_cache.hpp"
#include "metadata_schema.hpp"
#include "sql_utils.hpp"
#include "storage_config.hpp"

#include <chrono>

namespace duckdb {

namespace {

constexpr int64_t NS_PER_SEC = 1000000000LL;

Value OptBigInt(bool present, int64_t val) {
	return present ? Value::BIGINT(val) : Value(LogicalType::BIGINT);
}

Value OptUBigInt(bool present, uint64_t val) {
	return present ? Value::UBIGINT(val) : Value(LogicalType::UBIGINT);
}

Value OptBlob(const uint8_t *data, size_t len) {
	return (data && len > 0) ? Value::BLOB(data, static_cast<idx_t>(len)) : Value(LogicalType::BLOB);
}

void ReadOptNsToSec(const Value &val, bool &has_val, int64_t &sec) {
	if (!val.IsNull()) {
		has_val = true;
		sec = val.GetValue<int64_t>() / NS_PER_SEC;
	}
}

void ReadOptNsToSecNsec(const Value &val, bool &has_val, int64_t &sec, int64_t &nsec) {
	if (!val.IsNull()) {
		has_val = true;
		const int64_t ns = val.GetValue<int64_t>();
		sec = ns / NS_PER_SEC;
		nsec = ns % NS_PER_SEC;
	}
}

void AppendDirStatsParams(vector<Value> &params, const string &path, const FsMetaDirStats &s, const uint8_t *sketch,
                          size_t sketch_len) {
	params.emplace_back(path);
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
	params.emplace_back(OptBlob(sketch, sketch_len));
}

struct StagingCleanupGuard {
	Connection &conn;
	explicit StagingCleanupGuard(Connection &c) : conn(c) {
	}
	~StagingCleanupGuard() {
		conn.Query("DROP TABLE IF EXISTS temp.main._fs_meta_staging");
	}
	StagingCleanupGuard(const StagingCleanupGuard &) = delete;
	StagingCleanupGuard &operator=(const StagingCleanupGuard &) = delete;
};

struct StagingCallbackContext {
	PreparedStatement *stmt = nullptr;
	string error;
};

bool StageRowCallback(const FsMetaScannedDir *dir, void *user_data) {
	auto *ctx = static_cast<StagingCallbackContext *>(user_data);
	const auto &l = dir->listing;

	vector<Value> params;
	params.reserve(25);
	AppendDirStatsParams(params, dir->path ? string(dir->path) : "", dir->stats, dir->recursive_size_sketch,
	                     dir->recursive_size_sketch_len);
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
		for (LogicalTypeId type : {LogicalType::VARCHAR, LogicalType::BIGINT, LogicalType::BIGINT, LogicalType::UBIGINT,
		                           LogicalType::UBIGINT, LogicalType::BIGINT, LogicalType::BIGINT, LogicalType::BIGINT,
		                           LogicalType::BIGINT, LogicalType::BLOB}) {
			params.emplace_back(Value(LogicalType(type)));
		}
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
		return "starts_with(path, '/')";
	}
	if (normalized_root == ".") {
		return "NOT starts_with(path, '/') AND NOT contains(path, '://')";
	}
	const string prefix = StringUtil::Format("%s/", normalized_root);
	return StringUtil::Format("path = %s OR starts_with(path, %s)", QuoteStringLiteral(normalized_root),
	                          QuoteStringLiteral(prefix));
}

string BuildDirectChildrenPredicate(const string &parent_path) {
	if (parent_path == "/") {
		return "path <> '/' AND starts_with(path, '/') AND NOT contains(substr(path, 2), '/')";
	}
	if (parent_path == ".") {
		return "path <> '.' AND NOT starts_with(path, '/') AND NOT contains(path, '://') AND NOT contains(path, '/')";
	}
	const string prefix = StringUtil::Format("%s/", parent_path);
	return StringUtil::Format("starts_with(path, %s) AND NOT contains(substr(path, %llu), '/')",
	                          QuoteStringLiteral(prefix), static_cast<unsigned long long>(prefix.size() + 1));
}

// Returns ancestors from immediate parent of `target` up to `root` (inclusive).
vector<string> ComputeAncestors(const string &root, const string &target) {
	vector<string> ancestors;
	if (root == target) {
		return ancestors;
	}
	if (root == ".") {
		if (StringUtil::StartsWith(target, "/") || StringUtil::Contains(target, "://")) {
			throw InvalidInputException("target_dir '%s' is not under root_path '%s'", target, root);
		}
		string cur = target;
		while (true) {
			auto slash = cur.rfind('/');
			if (slash == string::npos) {
				ancestors.push_back(".");
				break;
			}
			cur = cur.substr(0, slash);
			ancestors.push_back(cur);
		}
		return ancestors;
	}

	const string required_prefix = (root == "/") ? "/" : StringUtil::Format("%s/", root);
	if (!StringUtil::StartsWith(target, required_prefix)) {
		throw InvalidInputException("target_dir '%s' is not under root_path '%s'", target, root);
	}

	string cur = target;
	while (cur != root) {
		auto slash = cur.rfind('/');
		if (slash == string::npos) {
			break;
		}
		cur = (slash == 0) ? "/" : cur.substr(0, slash);
		ancestors.push_back(cur);
	}
	return ancestors;
}

FsMetaScanResult StageDirectoryScan(Connection &conn, const string &scan_path, size_t concurrency,
                                    const FsMetaStorageConfig &ffi_cfg) {
	ExecuteSQLOrThrow(conn, fs_metadata_sql::CREATE_STAGING, "Failed to create temporary staging table");
	auto insert_stmt = conn.Prepare(fs_metadata_sql::INSERT_STAGING);
	if (insert_stmt->HasError()) {
		throw InvalidInputException("Failed to prepare staging insert: %s", insert_stmt->GetError());
	}

	StagingCallbackContext cb_ctx {insert_stmt.get(), ""};
	ExecuteSQLOrThrow(conn, "BEGIN TRANSACTION", "Failed to start staging transaction");
	FsMetaScanResult summary = fs_meta_scan_dir(scan_path.c_str(), concurrency, &ffi_cfg, StageRowCallback, &cb_ctx);
	if (summary.error_message != nullptr || !cb_ctx.error.empty()) {
		conn.Query("ROLLBACK");
		const string err = !cb_ctx.error.empty() ? cb_ctx.error : string(summary.error_message);
		fs_meta_free_scan_result(&summary);
		throw IOException("fs_populate_cache failed: %s", err);
	}
	ExecuteSQLOrThrow(conn, "COMMIT", "Failed to commit staged scan rows");
	return summary;
}

void PublishStagedScope(Connection &conn, const string &qualified_table, const string &scope_root, int64_t scan_id,
                        bool has_staged_rows) {
	const string delete_where = BuildScopeDeletePredicate(scope_root);
	ExecuteSQLOrThrow(conn, StringUtil::Format("DELETE FROM %s WHERE %s", qualified_table, delete_where),
	                  "Failed to clear previous directory metadata");
	if (has_staged_rows) {
		auto insert_sql = StringUtil::Format(fs_metadata_sql::PUBLISH_STAGED_ROWS, qualified_table,
		                                     static_cast<long long>(scan_id));
		ExecuteSQLOrThrow(conn, insert_sql, "Failed to insert scanned directory metadata");
	}
}

struct OwnedMergeInput {
	FsMetaDirStats stats {};
	string sketch;
};

void RecomputeAncestor(Connection &conn, const string &qualified_table, const string &ancestor_path, int64_t scan_id,
                       const FsMetaStorageConfig &ffi_cfg, PreparedStatement &upsert_stmt,
                       FsMetaDirStats &out_final_stats) {
	vector<OwnedMergeInput> owned_inputs;
	bool has_dir_created_at = false;
	int64_t dir_created_at_sec = 0;
	bool has_dir_mtime = false;
	int64_t dir_mtime_sec = 0;
	int64_t dir_mtime_nsec = 0;

	// 1. Load ancestor's direct file summary from cached listing, or fall back to one non-recursive listing.
	bool loaded_cached_listing = false;
	auto listing_res = ExecuteSQLOrThrow(
	    conn, StringUtil::Format(fs_metadata_sql::FETCH_PARENT_LISTING, qualified_table, QuoteStringLiteral(ancestor_path)),
	    "Failed to fetch parent directory listing");
	if (auto chunk = listing_res->Fetch(); chunk && chunk->size() > 0 && chunk->GetValue(0, 0).GetValue<bool>()) {
		loaded_cached_listing = true;
		ReadOptNsToSec(chunk->GetValue(1, 0), has_dir_created_at, dir_created_at_sec);
		ReadOptNsToSecNsec(chunk->GetValue(2, 0), has_dir_mtime, dir_mtime_sec, dir_mtime_nsec);

		OwnedMergeInput direct;
		direct.stats.size_bytes = chunk->GetValue(3, 0).GetValue<uint64_t>();
		direct.stats.file_count = chunk->GetValue(4, 0).GetValue<uint64_t>();
		ReadOptNsToSec(chunk->GetValue(5, 0), direct.stats.has_created_at, direct.stats.created_at_sec);
		ReadOptNsToSecNsec(chunk->GetValue(6, 0), direct.stats.has_mtime, direct.stats.mtime_sec,
		                   direct.stats.mtime_nsec);
		ReadOptNsToSec(chunk->GetValue(7, 0), direct.stats.has_oldest_file_mtime, direct.stats.oldest_file_mtime_sec);
		ReadOptNsToSec(chunk->GetValue(8, 0), direct.stats.has_latest_file_mtime, direct.stats.latest_file_mtime_sec);
		auto sketch_val = chunk->GetValue(9, 0);
		if (!sketch_val.IsNull()) {
			direct.sketch = StringValue::Get(sketch_val);
		}
		if (direct.stats.file_count > 0 || direct.stats.size_bytes > 0) {
			owned_inputs.push_back(std::move(direct));
		}
	}

	if (!loaded_cached_listing) {
		FfiGuard listing_guard(fs_meta_direct_listing(ancestor_path.c_str(), &ffi_cfg), fs_meta_free_direct_listing);
		if (listing_guard.res.error_message != nullptr) {
			throw IOException("Failed to list parent '%s': %s", ancestor_path, listing_guard.res.error_message);
		}
		has_dir_created_at = listing_guard.res.has_dir_created_at;
		dir_created_at_sec = listing_guard.res.dir_created_at_sec;
		has_dir_mtime = listing_guard.res.has_dir_mtime;
		dir_mtime_sec = listing_guard.res.dir_mtime_sec;
		dir_mtime_nsec = listing_guard.res.dir_mtime_nsec;

		OwnedMergeInput direct;
		direct.stats = listing_guard.res.direct_files;
		if (listing_guard.res.size_sketch && listing_guard.res.size_sketch_len > 0) {
			direct.sketch.assign(reinterpret_cast<const char *>(listing_guard.res.size_sketch),
			                     listing_guard.res.size_sketch_len);
		}
		if (direct.stats.file_count > 0 || direct.stats.size_bytes > 0) {
			owned_inputs.push_back(std::move(direct));
		}
	}

	// 2. Load recursive stats and sketches of all direct child subdirectories from cache.
	auto children_res = ExecuteSQLOrThrow(
	    conn,
	    StringUtil::Format(fs_metadata_sql::FETCH_DIRECT_CHILDREN, qualified_table,
	                       BuildDirectChildrenPredicate(ancestor_path)),
	    "Failed to fetch direct child directories");
	while (auto chunk = children_res->Fetch()) {
		for (idx_t r = 0; r < chunk->size(); r++) {
			OwnedMergeInput child;
			child.stats = ExtractDirStatsFromChunk(*chunk, r, 0, false);
			auto sketch_val = chunk->GetValue(7, r);
			if (!sketch_val.IsNull()) {
				child.sketch = StringValue::Get(sketch_val);
			}
			owned_inputs.push_back(std::move(child));
		}
	}

	// 3. Merge stats and KLL sketches in Rust (dir-metadata).
	vector<FsMetaMergeInput> ffi_inputs;
	ffi_inputs.reserve(owned_inputs.size());
	for (const auto &item : owned_inputs) {
		FsMetaMergeInput mi;
		mi.stats = item.stats;
		mi.size_sketch = item.sketch.empty() ? nullptr : reinterpret_cast<const uint8_t *>(item.sketch.data());
		mi.size_sketch_len = item.sketch.size();
		ffi_inputs.push_back(mi);
	}

	FfiGuard merged(fs_meta_merge_dir_stats(ffi_inputs.empty() ? nullptr : ffi_inputs.data(), ffi_inputs.size(),
	                                        has_dir_created_at, dir_created_at_sec, has_dir_mtime, dir_mtime_sec,
	                                        dir_mtime_nsec),
	                fs_meta_free_merged_stats);
	if (merged.res.error_message != nullptr) {
		throw IOException("Failed to merge parent stats for '%s': %s", ancestor_path, merged.res.error_message);
	}

	out_final_stats = merged.res.stats;

	vector<Value> params;
	params.reserve(15);
	AppendDirStatsParams(params, ancestor_path, merged.res.stats, merged.res.recursive_size_sketch,
	                     merged.res.recursive_size_sketch_len);
	params.emplace_back(Value::BIGINT(scan_id));

	auto res = upsert_stmt.Execute(params);
	if (res->HasError()) {
		throw InvalidInputException("Failed to update parent directory '%s': %s", ancestor_path, res->GetError());
	}
}

struct PopulateBindData : public TableFunctionData {
	string root_path;
	string target_dir;
	string catalog_name;
	size_t concurrency = 0;
};

unique_ptr<FunctionData> PopulateBind(ClientContext &context, TableFunctionBindInput &input,
                                      vector<LogicalType> &return_types, vector<Identifier> &names) {
	if (input.inputs[0].IsNull()) {
		throw InvalidInputException("root_path cannot be NULL");
	}
	auto bind_data = make_uniq<PopulateBindData>();
	bind_data->root_path = input.inputs[0].GetValue<string>();
	bind_data->catalog_name = ExtractOptionalStringParam(input.named_parameters, "catalog_name");
	bind_data->target_dir = ExtractOptionalStringParam(input.named_parameters, "target_dir");
	bind_data->concurrency = static_cast<size_t>(ExtractOptionalIntParam(input.named_parameters, "concurrency", 0));

	names = {"root_path", "scan_id", "mode", "dirs_scanned", "files_scanned", "total_bytes", "duration_ms"};
	return_types = {LogicalType::VARCHAR, LogicalType::BIGINT,  LogicalType::VARCHAR, LogicalType::UBIGINT,
	                LogicalType::UBIGINT, LogicalType::UBIGINT, LogicalType::BIGINT};
	return std::move(bind_data);
}

void PopulateExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	if (!ConsumeSingleRow(data_p, output)) {
		return;
	}

	const auto &bind_data = data_p.bind_data->Cast<PopulateBindData>();
	const auto started = std::chrono::steady_clock::now();
	const int64_t scan_id = std::chrono::duration_cast<std::chrono::milliseconds>(
	                            std::chrono::system_clock::now().time_since_epoch())
	                            .count();

	auto schema_status = MetadataSchemaManager::EnsureMigrated(context, bind_data.catalog_name);
	const string qualified_table = QualifiedMetadataTable(schema_status.catalog_name);
	auto storage_cfg = ResolveStorageConfig(context, bind_data.root_path);
	auto ffi_cfg = storage_cfg.ToFFI();
	Connection conn(*context.db);
	StagingCleanupGuard staging_cleanup(conn);

	string result_root = bind_data.root_path;
	string mode = "full";
	uint64_t dirs_scanned = 0;
	uint64_t files_scanned = 0;
	uint64_t total_bytes = 0;

	bool is_subtree = false;
	string normalized_root;
	string normalized_target;
	bool target_exists = true;

	if (!IsBlank(bind_data.target_dir)) {
		FfiGuard root_stat(fs_meta_stat(bind_data.root_path.c_str(), &ffi_cfg), fs_meta_free_stat_result);
		if (root_stat.res.error_message != nullptr) {
			throw IOException("fs_populate_cache failed to stat root_path: %s", root_stat.res.error_message);
		}
		normalized_root = root_stat.res.entry.path ? string(root_stat.res.entry.path) : bind_data.root_path;

		FfiGuard target_stat(fs_meta_stat(bind_data.target_dir.c_str(), &ffi_cfg), fs_meta_free_stat_result);
		if (target_stat.res.error_message != nullptr) {
			throw IOException("fs_populate_cache failed to stat target_dir: %s", target_stat.res.error_message);
		}
		normalized_target = target_stat.res.entry.path ? string(target_stat.res.entry.path) : bind_data.target_dir;
		target_exists = (target_stat.res.entry.kind == FS_META_KIND_DIRECTORY);
		if (target_stat.res.entry.kind == FS_META_KIND_FILE) {
			throw InvalidInputException("target_dir '%s' is a file, expected a directory", normalized_target);
		}
		is_subtree = (normalized_target != normalized_root);
	}

	if (!is_subtree) {
		FfiGuard guard(StageDirectoryScan(conn, bind_data.root_path, bind_data.concurrency, ffi_cfg),
		               fs_meta_free_scan_result);
		result_root = guard.res.normalized_root ? string(guard.res.normalized_root) : bind_data.root_path;
		dirs_scanned = guard.res.dirs_scanned;
		files_scanned = guard.res.files_scanned;
		total_bytes = guard.res.total_bytes;

		ExecuteSQLOrThrow(conn, "BEGIN TRANSACTION", "Failed to start publish transaction");
		try {
			PublishStagedScope(conn, qualified_table, result_root, scan_id, true);
			ExecuteSQLOrThrow(conn, "COMMIT", "Failed to commit directory metadata");
		} catch (...) {
			conn.Query("ROLLBACK");
			throw;
		}
	} else {
		mode = "subtree";
		result_root = normalized_root;
		auto ancestors = ComputeAncestors(normalized_root, normalized_target);

		if (target_exists) {
			FfiGuard guard(StageDirectoryScan(conn, normalized_target, bind_data.concurrency, ffi_cfg),
			               fs_meta_free_scan_result);
			dirs_scanned = guard.res.dirs_scanned;
		}

		auto upsert_stmt = conn.Prepare(StringUtil::Format(fs_metadata_sql::UPSERT_PARENT_DIR, qualified_table));
		if (upsert_stmt->HasError()) {
			throw InvalidInputException("Failed to prepare parent upsert: %s", upsert_stmt->GetError());
		}

		ExecuteSQLOrThrow(conn, "BEGIN TRANSACTION", "Failed to start subtree publish transaction");
		try {
			PublishStagedScope(conn, qualified_table, normalized_target, scan_id, target_exists);
			FsMetaDirStats root_stats {};
			for (const auto &ancestor : ancestors) {
				RecomputeAncestor(conn, qualified_table, ancestor, scan_id, ffi_cfg, *upsert_stmt, root_stats);
			}
			files_scanned = root_stats.file_count;
			total_bytes = root_stats.size_bytes;
			ExecuteSQLOrThrow(conn, "COMMIT", "Failed to commit subtree metadata update");
		} catch (...) {
			conn.Query("ROLLBACK");
			throw;
		}
	}

	const int64_t duration_ms =
	    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();

	output.data[0].Append(Value(result_root));
	output.data[1].Append(Value::BIGINT(scan_id));
	output.data[2].Append(Value(mode));
	output.data[3].Append(Value::UBIGINT(dirs_scanned));
	output.data[4].Append(Value::UBIGINT(files_scanned));
	output.data[5].Append(Value::UBIGINT(total_bytes));
	output.data[6].Append(Value::BIGINT(duration_ms));
	output.CheckCardinality(1);
}

} // namespace

void RegisterPopulateFunctions(ExtensionLoader &loader) {
	TableFunction populate_fn("fs_populate_cache", {LogicalType::VARCHAR}, PopulateExecute, PopulateBind,
	                          InitSingleRowState);
	populate_fn.GetSignature().WithTypedKwargs("options", [](TypedKwargs &options) {
		options.Add("target_dir", LogicalType::VARCHAR)
		    .Add("concurrency", LogicalType::BIGINT)
		    .Add("catalog_name", LogicalType::VARCHAR);
	});
	loader.RegisterFunction(populate_fn);
}

} // namespace duckdb
