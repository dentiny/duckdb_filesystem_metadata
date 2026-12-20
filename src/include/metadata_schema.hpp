#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/common/vector.hpp"

#include <cstdint>

namespace duckdb {

class ClientContext;
class Connection;
class DatabaseInstance;

struct MetadataSchemaMigration {
	int64_t version;
	const char *description;
	const char *roll_forward_sql;
	const char *rollback_sql;
};

struct MetadataSchemaStatus {
	string catalog_name;
	string schema_name;
	string table_name;
	int64_t previous_version = 0;
	int64_t current_version = 0;
	int64_t target_version = 0;
	int64_t migrations_applied = 0;
};

class MetadataSchemaManager {
public:
	static constexpr const char *SCHEMA_NAME = "_fs_metadata";
	static constexpr const char *DIR_METADATA_TABLE = "dir_metadata";

	static const vector<MetadataSchemaMigration> &GetMigrations();
	static int64_t TargetVersion();

	static string ResolveCatalogName(ClientContext &context, const string &catalog_name);
	static void EnsureDuckSchemaLoaded(Connection &conn);

	static int64_t GetCurrentVersion(ClientContext &context, const string &catalog_name = "");
	static MetadataSchemaStatus EnsureMigrated(ClientContext &context, const string &catalog_name = "");
	static void EnsureMigratedOnLoad(DatabaseInstance &db);
};

} // namespace duckdb
