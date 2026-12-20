#include "metadata_schema.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/main/attached_database.hpp"
#include "duckdb/main/connection.hpp"
#include "duckdb/main/database.hpp"
#include "duckdb/main/database_manager.hpp"
#include "embedded_sql.hpp"

#include <algorithm>
#include <cctype>

namespace duckdb {

namespace {

bool IsBlank(const string &input) {
	return std::all_of(input.begin(), input.end(), [](unsigned char c) { return std::isspace(c) != 0; });
}

string QuoteStringLiteral(const string &value) {
	return "'" + StringUtil::Replace(value, "'", "''") + "'";
}

unique_ptr<QueryResult> ExecuteSQLOrThrow(Connection &conn, const string &query, const string &error_prefix) {
	auto res = conn.Query(query);
	if (res->HasError()) {
		throw InvalidInputException("%s: %s", error_prefix, res->GetError());
	}
	return res;
}

bool IsDuckSchemaLoaded(Connection &conn) {
	auto res = conn.Query(
	    "SELECT 1 FROM duckdb_functions() WHERE function_name IN ('duck_schema_evolve', 'duck_schema_version') LIMIT 1");
	if (res->HasError()) {
		return false;
	}
	auto chunk = res->Fetch();
	return chunk && chunk->size() > 0;
}

int64_t QueryCurrentVersionOnConn(Connection &conn, const string &catalog_name) {
	auto sql = StringUtil::Format("SELECT current_version FROM duck_schema_version(%s, catalog_name := %s, schema_name := %s)",
	                              QuoteStringLiteral(MetadataSchemaManager::DIR_METADATA_TABLE),
	                              QuoteStringLiteral(catalog_name),
	                              QuoteStringLiteral(MetadataSchemaManager::SCHEMA_NAME));
	auto res = ExecuteSQLOrThrow(conn, sql, "Failed to query metadata schema version via duck_schema_version");
	while (auto chunk = res->Fetch()) {
		if (chunk->size() > 0) {
			return chunk->GetValue(0, 0).GetValue<int64_t>();
		}
	}
	return 0;
}

} // namespace

const vector<MetadataSchemaMigration> &MetadataSchemaManager::GetMigrations() {
	static const vector<MetadataSchemaMigration> MIGRATIONS = {
	    {1, "create _fs_metadata.dir_metadata table", fs_metadata_sql::SCHEMA_0001_UP,
	     fs_metadata_sql::SCHEMA_0001_DOWN},
	};
	return MIGRATIONS;
}

int64_t MetadataSchemaManager::TargetVersion() {
	const auto &migrations = GetMigrations();
	return migrations.empty() ? 0 : migrations.back().version;
}

string MetadataSchemaManager::ResolveCatalogName(ClientContext &context, const string &catalog_name) {
	string requested = IsBlank(catalog_name) ? DatabaseManager::GetDefaultDatabase(context).GetIdentifierName()
	                                         : catalog_name;
	auto attached_db = DatabaseManager::Get(context).GetDatabase(Identifier(requested));
	if (!attached_db) {
		throw InvalidInputException("Catalog '%s' does not exist", requested);
	}
	return attached_db->GetName().GetIdentifierName();
}

void MetadataSchemaManager::EnsureDuckSchemaLoaded(Connection &conn) {
	if (IsDuckSchemaLoaded(conn)) {
		return;
	}
	auto load_res = conn.Query("LOAD duck_schema");
	if (load_res->HasError() || !IsDuckSchemaLoaded(conn)) {
		throw InvalidInputException(
		    "Extension 'duck_schema' is required for schema management. "
		    "Install and load it first with: INSTALL duck_schema FROM community; LOAD duck_schema;");
	}
}

int64_t MetadataSchemaManager::GetCurrentVersion(ClientContext &context, const string &catalog_name) {
	const string resolved_catalog = ResolveCatalogName(context, catalog_name);
	Connection conn(*context.db);
	EnsureDuckSchemaLoaded(conn);
	return QueryCurrentVersionOnConn(conn, resolved_catalog);
}

MetadataSchemaStatus MetadataSchemaManager::EnsureMigrated(ClientContext &context, const string &catalog_name) {
	const string resolved_catalog = ResolveCatalogName(context, catalog_name);
	Connection conn(*context.db);
	EnsureDuckSchemaLoaded(conn);

	const int64_t previous_version = QueryCurrentVersionOnConn(conn, resolved_catalog);
	const int64_t target_version = TargetVersion();
	if (previous_version > target_version) {
		throw InvalidInputException(
		    "Catalog '%s' has metadata schema version %lld which is newer than supported version %lld",
		    resolved_catalog, static_cast<long long>(previous_version), static_cast<long long>(target_version));
	}

	int64_t current_version = previous_version;
	int64_t applied = 0;
	for (const auto &migration : GetMigrations()) {
		if (migration.version <= current_version) {
			continue;
		}
		auto sql = StringUtil::Format(
		    "CALL duck_schema_evolve(%s, catalog_name := %s, schema_name := %s, roll_forward_sql := %s, "
		    "rollback_sql := %s, description := %s)",
		    QuoteStringLiteral(DIR_METADATA_TABLE), QuoteStringLiteral(resolved_catalog),
		    QuoteStringLiteral(SCHEMA_NAME), QuoteStringLiteral(migration.roll_forward_sql),
		    QuoteStringLiteral(migration.rollback_sql), QuoteStringLiteral(migration.description));
		ExecuteSQLOrThrow(
		    conn, sql,
		    StringUtil::Format("Failed to apply metadata schema migration v%lld",
		                       static_cast<long long>(migration.version)));
		current_version = migration.version;
		applied++;
	}

	MetadataSchemaStatus status;
	status.catalog_name = resolved_catalog;
	status.schema_name = SCHEMA_NAME;
	status.table_name = DIR_METADATA_TABLE;
	status.previous_version = previous_version;
	status.current_version = current_version;
	status.target_version = target_version;
	status.migrations_applied = applied;
	return status;
}

} // namespace duckdb
