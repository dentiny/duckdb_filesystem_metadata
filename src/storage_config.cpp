#include "storage_config.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"

namespace duckdb {

namespace {

struct SingleRowGlobalState : public GlobalTableFunctionState {
	bool done = false;
};

} // namespace

string ExtractOptionalStringParam(const named_argument_map_t &named_parameters, const char *name,
                                  const string &default_val) {
	auto it = named_parameters.find(name);
	if (it == named_parameters.end() || it->second.IsNull()) {
		return default_val;
	}
	return it->second.GetValue<string>();
}

int64_t ExtractOptionalIntParam(const named_argument_map_t &named_parameters, const char *name, int64_t default_val,
                                int64_t min_val, int64_t max_val) {
	auto it = named_parameters.find(name);
	if (it == named_parameters.end() || it->second.IsNull()) {
		return default_val;
	}
	const int64_t val = it->second.GetValue<int64_t>();
	if (val < min_val || val > max_val) {
		if (max_val == std::numeric_limits<int64_t>::max() && min_val == 0) {
			throw InvalidInputException("%s must be non-negative", name);
		}
		throw InvalidInputException("%s must be between %lld and %lld", name, static_cast<long long>(min_val),
		                            static_cast<long long>(max_val));
	}
	return val;
}

FsMetaStorageConfig StorageConfigParams::ToFFI() const {
	FsMetaStorageConfig cfg;
	cfg.endpoint = endpoint.empty() ? nullptr : endpoint.c_str();
	cfg.region = region.empty() ? nullptr : region.c_str();
	cfg.access_key_id = access_key_id.empty() ? nullptr : access_key_id.c_str();
	cfg.secret_access_key = secret_access_key.empty() ? nullptr : secret_access_key.c_str();
	return cfg;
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

void AddStorageNamedParams(TableFunction &fn) {
	fn.named_parameters["catalog_name"] = LogicalType::VARCHAR;
	fn.named_parameters["endpoint"] = LogicalType::VARCHAR;
	fn.named_parameters["region"] = LogicalType::VARCHAR;
	fn.named_parameters["access_key_id"] = LogicalType::VARCHAR;
	fn.named_parameters["secret_access_key"] = LogicalType::VARCHAR;
}

unique_ptr<GlobalTableFunctionState> InitSingleRowState(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<SingleRowGlobalState>();
}

bool ConsumeSingleRow(TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<SingleRowGlobalState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return false;
	}
	gstate.done = true;
	return true;
}

} // namespace duckdb
