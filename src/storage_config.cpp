#include "storage_config.hpp"

#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/main/secret/secret.hpp"
#include "duckdb/main/secret/secret_manager.hpp"

namespace duckdb {

namespace {

struct SingleRowGlobalState : public GlobalTableFunctionState {
	bool done = false;
};

unique_ptr<BaseSecret> CreateOciSecretFromConfig(ClientContext &context, CreateSecretInput &input) {
	auto scope = input.scope.empty() ? vector<string> {"oci://"} : input.scope;
	auto secret = make_uniq<KeyValueSecret>(std::move(scope), input.type, input.provider, input.name);

	secret->TrySetValue("key_id", input);
	secret->TrySetValue("secret", input);
	secret->TrySetValue("session_token", input);
	secret->TrySetValue("region", input);
	secret->TrySetValue("endpoint", input);
	secret->TrySetValue("use_ssl", input);
	secret->TrySetValue("url_style", input);
	secret->redact_keys = {"secret", "session_token"};

	return std::move(secret);
}

bool TryGetSecretString(const KeyValueSecret &kv, const char *key, string &out) {
	Value val;
	if (!kv.TryGetValue(key, val) || val.IsNull()) {
		return false;
	}
	out = val.ToString();
	return !out.empty();
}

} // namespace

void RegisterSecretFunctions(ExtensionLoader &loader) {
	SecretType oci_type;
	oci_type.name = "oci";
	oci_type.deserializer = KeyValueSecret::Deserialize<KeyValueSecret>;
	oci_type.default_provider = "config";
	loader.RegisterSecretType(oci_type);

	CreateSecretFunction oci_config_fn;
	oci_config_fn.secret_type = "oci";
	oci_config_fn.provider = "config";
	oci_config_fn.function = CreateOciSecretFromConfig;
	oci_config_fn.named_parameters["key_id"] = LogicalType::VARCHAR;
	oci_config_fn.named_parameters["secret"] = LogicalType::VARCHAR;
	oci_config_fn.named_parameters["session_token"] = LogicalType::VARCHAR;
	oci_config_fn.named_parameters["region"] = LogicalType::VARCHAR;
	oci_config_fn.named_parameters["endpoint"] = LogicalType::VARCHAR;
	oci_config_fn.named_parameters["use_ssl"] = LogicalType::BOOLEAN;
	oci_config_fn.named_parameters["url_style"] = LogicalType::VARCHAR;
	loader.RegisterFunction(oci_config_fn);
}

StorageConfigParams ResolveStorageConfig(ClientContext &context, const string &path) {
	StorageConfigParams params;
	const string lower = StringUtil::Lower(path);
	vector<const char *> secret_types;
	if (StringUtil::StartsWith(lower, "s3://")) {
		secret_types = {"s3"};
	} else if (StringUtil::StartsWith(lower, "oci://")) {
		secret_types = {"oci", "s3"};
	} else {
		return params;
	}

	auto &secret_manager = SecretManager::Get(context);
	auto transaction = CatalogTransaction::GetSystemCatalogTransaction(context);

	SecretMatch match;
	for (const char *type : secret_types) {
		match = secret_manager.LookupSecret(transaction, path, type);
		if (match.HasMatch()) {
			break;
		}
	}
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
		output.SetCardinality(0);
		return false;
	}
	gstate.done = true;
	return true;
}

} // namespace duckdb
