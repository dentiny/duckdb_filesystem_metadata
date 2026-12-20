#include "schema_functions.hpp"

#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/function/table_function.hpp"
#include "metadata_schema.hpp"
#include "storage_config.hpp"

namespace duckdb {

namespace {

struct CatalogBindData : public TableFunctionData {
	string catalog_name;
};

unique_ptr<FunctionData> InitBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<Identifier> &names) {
	auto bind_data = make_uniq<CatalogBindData>();
	bind_data->catalog_name = ExtractOptionalStringParam(input.named_parameters, "catalog_name");

	names = {"catalog_name",     "schema_name",    "table_name",        "previous_version",
	         "current_version",  "target_version", "migrations_applied"};
	return_types = {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::BIGINT,
	                LogicalType::BIGINT,  LogicalType::BIGINT,  LogicalType::BIGINT};
	return std::move(bind_data);
}

void InitExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	if (!ConsumeSingleRow(data_p, output)) {
		return;
	}
	const auto &bind_data = data_p.bind_data->Cast<CatalogBindData>();
	auto status = MetadataSchemaManager::EnsureMigrated(context, bind_data.catalog_name);

	output.data[0].Append(Value(status.catalog_name));
	output.data[1].Append(Value(status.schema_name));
	output.data[2].Append(Value(status.table_name));
	output.data[3].Append(Value::BIGINT(status.previous_version));
	output.data[4].Append(Value::BIGINT(status.current_version));
	output.data[5].Append(Value::BIGINT(status.target_version));
	output.data[6].Append(Value::BIGINT(status.migrations_applied));
	output.CheckCardinality(1);
}

unique_ptr<FunctionData> VersionBind(ClientContext &context, TableFunctionBindInput &input,
                                     vector<LogicalType> &return_types, vector<Identifier> &names) {
	auto bind_data = make_uniq<CatalogBindData>();
	bind_data->catalog_name = ExtractOptionalStringParam(input.named_parameters, "catalog_name");

	names = {"catalog_name", "schema_name", "table_name", "current_version", "target_version", "up_to_date"};
	return_types = {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR,
	                LogicalType::BIGINT,  LogicalType::BIGINT,  LogicalType::BOOLEAN};
	return std::move(bind_data);
}

void VersionExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	if (!ConsumeSingleRow(data_p, output)) {
		return;
	}
	const auto &bind_data = data_p.bind_data->Cast<CatalogBindData>();
	const string resolved_catalog = MetadataSchemaManager::ResolveCatalogName(context, bind_data.catalog_name);
	const int64_t current_version = MetadataSchemaManager::GetCurrentVersion(context, resolved_catalog);
	const int64_t target_version = MetadataSchemaManager::TargetVersion();

	output.data[0].Append(Value(resolved_catalog));
	output.data[1].Append(Value(MetadataSchemaManager::SCHEMA_NAME));
	output.data[2].Append(Value(MetadataSchemaManager::DIR_METADATA_TABLE));
	output.data[3].Append(Value::BIGINT(current_version));
	output.data[4].Append(Value::BIGINT(target_version));
	output.data[5].Append(Value::BOOLEAN(current_version == target_version));
	output.CheckCardinality(1);
}

} // namespace

void RegisterSchemaFunctions(ExtensionLoader &loader) {
	TableFunction init_fn("fs_metadata_init", {}, InitExecute, InitBind, InitSingleRowState);
	init_fn.GetSignature().WithTypedKwargs(
	    "options", [](TypedKwargs &options) { options.Add("catalog_name", LogicalType::VARCHAR); });
	loader.RegisterFunction(init_fn);

	TableFunction version_fn("fs_metadata_schema_version", {}, VersionExecute, VersionBind, InitSingleRowState);
	version_fn.GetSignature().WithTypedKwargs(
	    "options", [](TypedKwargs &options) { options.Add("catalog_name", LogicalType::VARCHAR); });
	loader.RegisterFunction(version_fn);
}

} // namespace duckdb
