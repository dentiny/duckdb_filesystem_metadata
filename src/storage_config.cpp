#include "storage_config.hpp"

#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/secret/secret.hpp"
#include "duckdb/main/secret/secret_manager.hpp"

namespace duckdb {

namespace {

struct SingleRowGlobalState : public GlobalTableFunctionState {
	bool done = false;
};

bool TryGetSecretString(const KeyValueSecret &kv, const char *key, string &out) {
	Value val;
	if (!kv.TryGetValue(key, val) || val.IsNull()) {
		return false;
	}
	out = val.ToString();
	return !out.empty();
}

} // namespace

StorageConfigParams ResolveStorageConfig(ClientContext &context, const string &path) {
	StorageConfigParams params;
	if (!StringUtil::StartsWith(StringUtil::Lower(path), "s3://")) {
		return params;
	}

	auto &secret_manager = SecretManager::Get(context);
	auto transaction = CatalogTransaction::GetSystemCatalogTransaction(context);
	auto match = secret_manager.LookupSecret(transaction, path, "s3");
	if (!match.HasMatch()) {
		return params;
	}

	const auto &kv = match.GetSecret().Cast<KeyValueSecret>();
	TryGetSecretString(kv, "key_id", params.access_key_id);
	TryGetSecretString(kv, "secret", params.secret_access_key);
	TryGetSecretString(kv, "session_token", params.session_token);
	TryGetSecretString(kv, "region", params.region);

	bool use_ssl = true;
	Value ssl_val;
	if (kv.TryGetValue("use_ssl", ssl_val) && !ssl_val.IsNull()) {
		use_ssl = ssl_val.type().id() == LogicalTypeId::BOOLEAN ? ssl_val.GetValue<bool>()
		                                                        : StringUtil::CIEquals(ssl_val.ToString(), "true");
	}

	string ep;
	if (TryGetSecretString(kv, "endpoint", ep)) {
		const string ep_lower = StringUtil::Lower(ep);
		if (!StringUtil::StartsWith(ep_lower, "http://") && !StringUtil::StartsWith(ep_lower, "https://")) {
			ep = StringUtil::Format("%s://%s", use_ssl ? "https" : "http", ep);
		}
		params.endpoint = std::move(ep);
	}

	string url_style;
	if (TryGetSecretString(kv, "url_style", url_style)) {
		params.enable_virtual_host_style = StringUtil::CIEquals(url_style, "vhost");
	}

	return params;
}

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
	cfg.session_token = session_token.empty() ? nullptr : session_token.c_str();
	cfg.enable_virtual_host_style = enable_virtual_host_style;
	return cfg;
}

unique_ptr<GlobalTableFunctionState> InitSingleRowState(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<SingleRowGlobalState>();
}

bool ConsumeSingleRow(TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<SingleRowGlobalState>();
	if (gstate.done) {
		output.CheckCardinality(0);
		return false;
	}
	gstate.done = true;
	return true;
}

} // namespace duckdb
