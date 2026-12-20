#include "schema_functions.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/function/table_function.hpp"
#include "metadata_schema.hpp"

namespace duckdb {

namespace {

string ExtractOptionalCatalogParam(const named_argument_map_t &named_parameters) {
	auto it = named_parameters.find("catalog_name");
	if (it == named_parameters.end() || it->second.IsNull()) {
		return "";
	}
	return it->second.GetValue<string>();
}

struct CatalogBindData : public TableFunctionData {
	string catalog_name;
};

struct SingleRowGlobalState : public GlobalTableFunctionState {
	bool done = false;
};

unique_ptr<FunctionData> InitBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<string> &names) {
	auto bind_data = make_uniq<CatalogBindData>();
	bind_data->catalog_name = ExtractOptionalCatalogParam(input.named_parameters);

	names = {"catalog_name",     "schema_name",    "table_name",        "previous_version",
	         "current_version",  "target_version", "migrations_applied"};
	return_types = {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::BIGINT,
	                LogicalType::BIGINT,  LogicalType::BIGINT,  LogicalType::BIGINT};
	return std::move(bind_data);
}

unique_ptr<GlobalTableFunctionState> SingleRowInit(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<SingleRowGlobalState>();
}

void InitExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<SingleRowGlobalState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return;
	}
	gstate.done = true;

	const auto &bind_data = data_p.bind_data->Cast<CatalogBindData>();
	auto status = MetadataSchemaManager::EnsureMigrated(context, bind_data.catalog_name);

	output.SetValue(0, 0, Value(status.catalog_name));
	output.SetValue(1, 0, Value(status.schema_name));
	output.SetValue(2, 0, Value(status.table_name));
	output.SetValue(3, 0, Value::BIGINT(status.previous_version));
	output.SetValue(4, 0, Value::BIGINT(status.current_version));
	output.SetValue(5, 0, Value::BIGINT(status.target_version));
	output.SetValue(6, 0, Value::BIGINT(status.migrations_applied));
	output.SetCardinality(1);
}

unique_ptr<FunctionData> VersionBind(ClientContext &context, TableFunctionBindInput &input,
                                     vector<LogicalType> &return_types, vector<string> &names) {
	auto bind_data = make_uniq<CatalogBindData>();
	bind_data->catalog_name = ExtractOptionalCatalogParam(input.named_parameters);

	names = {"catalog_name", "schema_name", "table_name", "current_version", "target_version", "up_to_date"};
	return_types = {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR,
	                LogicalType::BIGINT,  LogicalType::BIGINT,  LogicalType::BOOLEAN};
	return std::move(bind_data);
}

void VersionExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<SingleRowGlobalState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return;
	}
	gstate.done = true;

	const auto &bind_data = data_p.bind_data->Cast<CatalogBindData>();
	const string resolved_catalog = MetadataSchemaManager::ResolveCatalogName(context, bind_data.catalog_name);
	const int64_t current_version = MetadataSchemaManager::GetCurrentVersion(context, resolved_catalog);
	const int64_t target_version = MetadataSchemaManager::TargetVersion();

	output.SetValue(0, 0, Value(resolved_catalog));
	output.SetValue(1, 0, Value(MetadataSchemaManager::SCHEMA_NAME));
	output.SetValue(2, 0, Value(MetadataSchemaManager::DIR_METADATA_TABLE));
	output.SetValue(3, 0, Value::BIGINT(current_version));
	output.SetValue(4, 0, Value::BIGINT(target_version));
	output.SetValue(5, 0, Value::BOOLEAN(current_version == target_version));
	output.SetCardinality(1);
}

} // namespace

void RegisterSchemaFunctions(ExtensionLoader &loader) {
	TableFunction init_fn("fs_metadata_init", {}, InitExecute, InitBind, SingleRowInit);
	init_fn.named_parameters["catalog_name"] = LogicalType::VARCHAR;
	loader.RegisterFunction(init_fn);

	TableFunction version_fn("fs_metadata_schema_version", {}, VersionExecute, VersionBind, SingleRowInit);
	version_fn.named_parameters["catalog_name"] = LogicalType::VARCHAR;
	loader.RegisterFunction(version_fn);
}

} // namespace duckdb
