#include "storage_config.hpp"

#include "duckdb/common/types/value.hpp"

namespace duckdb {

namespace {

string ExtractOptionalStringParam(const named_argument_map_t &named_parameters, const char *name) {
	auto it = named_parameters.find(name);
	if (it == named_parameters.end() || it->second.IsNull()) {
		return "";
	}
	return it->second.GetValue<string>();
}

} // namespace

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

} // namespace duckdb
