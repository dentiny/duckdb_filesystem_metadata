#include "metadata_cache.hpp"

#include "duckdb/common/string_util.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/connection.hpp"
#include "duckdb/main/query_result.hpp"
#include "metadata_schema.hpp"
#include "sql_utils.hpp"

#include <algorithm>

namespace duckdb {

namespace {

constexpr idx_t LOOKUP_CHUNK_SIZE = 4;

bool MetadataTableExists(Connection &conn, const string &catalog_name) {
	auto sql = StringUtil::Format(
	    "SELECT 1 FROM duckdb_tables() WHERE database_name = %s AND schema_name = %s AND table_name = %s LIMIT 1",
	    QuoteStringLiteral(catalog_name), QuoteStringLiteral(MetadataSchemaManager::SCHEMA_NAME),
	    QuoteStringLiteral(MetadataSchemaManager::DIR_METADATA_TABLE));
	auto res = conn.Query(sql);
	if (res->HasError()) {
		return false;
	}
	auto chunk = res->Fetch();
	return chunk && chunk->size() > 0;
}

} // namespace

FsMetaDirStats ExtractDirStatsFromChunk(DataChunk &chunk, idx_t row, idx_t col_offset, bool with_percentiles) {
	FsMetaDirStats stats {};
	stats.size_bytes = chunk.GetValue(col_offset + 0, row).GetValue<uint64_t>();
	stats.file_count = chunk.GetValue(col_offset + 1, row).GetValue<uint64_t>();

	auto mtime_sec = chunk.GetValue(col_offset + 2, row);
	auto mtime_nsec = chunk.GetValue(col_offset + 3, row);
	if (!mtime_sec.IsNull()) {
		stats.has_mtime = true;
		stats.mtime_sec = mtime_sec.GetValue<int64_t>();
		stats.mtime_nsec = mtime_nsec.IsNull() ? 0 : mtime_nsec.GetValue<int64_t>();
	}

	auto created_at = chunk.GetValue(col_offset + 4, row);
	if (!created_at.IsNull()) {
		stats.has_created_at = true;
		stats.created_at_sec = created_at.GetValue<int64_t>();
	}

	auto oldest = chunk.GetValue(col_offset + 5, row);
	if (!oldest.IsNull()) {
		stats.has_oldest_file_mtime = true;
		stats.oldest_file_mtime_sec = oldest.GetValue<int64_t>();
	}

	auto latest = chunk.GetValue(col_offset + 6, row);
	if (!latest.IsNull()) {
		stats.has_latest_file_mtime = true;
		stats.latest_file_mtime_sec = latest.GetValue<int64_t>();
	}

	if (with_percentiles) {
		auto p50 = chunk.GetValue(col_offset + 7, row);
		auto p75 = chunk.GetValue(col_offset + 8, row);
		auto p90 = chunk.GetValue(col_offset + 9, row);
		auto p99 = chunk.GetValue(col_offset + 10, row);
		auto p100 = chunk.GetValue(col_offset + 11, row);
		if (!p50.IsNull() && !p75.IsNull() && !p90.IsNull() && !p99.IsNull() && !p100.IsNull()) {
			stats.has_percentiles = true;
			stats.size_p50 = p50.GetValue<uint64_t>();
			stats.size_p75 = p75.GetValue<uint64_t>();
			stats.size_p90 = p90.GetValue<uint64_t>();
			stats.size_p99 = p99.GetValue<uint64_t>();
			stats.size_p100 = p100.GetValue<uint64_t>();
		}
	}

	return stats;
}

unordered_map<string, FsMetaDirStats> LookupCachedDirStats(ClientContext &context, const string &catalog_name,
                                                           const vector<string> &paths) {
	unordered_map<string, FsMetaDirStats> out;
	if (paths.empty()) {
		return out;
	}

	const string resolved_catalog = MetadataSchemaManager::ResolveCatalogName(context, catalog_name);
	Connection conn(*context.db);
	if (!MetadataTableExists(conn, resolved_catalog)) {
		return out;
	}

	vector<string> sorted = paths;
	std::sort(sorted.begin(), sorted.end());
	sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

	const string qualified_table = QualifiedMetadataTable(resolved_catalog);

	for (idx_t offset = 0; offset < sorted.size(); offset += LOOKUP_CHUNK_SIZE) {
		const idx_t end = std::min<idx_t>(offset + LOOKUP_CHUNK_SIZE, sorted.size());
		vector<string> quoted;
		quoted.reserve(end - offset);
		for (idx_t i = offset; i < end; i++) {
			quoted.push_back(QuoteStringLiteral(sorted[i]));
		}
		const string in_list = StringUtil::Join(quoted, ", ");

		auto sql = StringUtil::Format(
		    "SELECT path, stats.size_bytes, stats.file_count, stats.mtime_sec, stats.mtime_nsec, "
		    "stats.created_at_sec, stats.oldest_file_mtime_sec, stats.latest_file_mtime_sec, "
		    "stats.size_p50, stats.size_p75, stats.size_p90, stats.size_p99, stats.size_p100 "
		    "FROM %s WHERE path IN (%s)",
		    qualified_table, in_list);
		auto res = ExecuteSQLOrThrow(conn, sql, "Failed to query cached directory metadata");
		while (auto chunk = res->Fetch()) {
			for (idx_t r = 0; r < chunk->size(); r++) {
				auto key = chunk->GetValue(0, r).GetValue<string>();
				out.emplace(std::move(key), ExtractDirStatsFromChunk(*chunk, r, 1, true));
			}
		}
	}

	return out;
}

} // namespace duckdb
