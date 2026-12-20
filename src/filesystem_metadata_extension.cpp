#define DUCKDB_EXTENSION_MAIN

#include "filesystem_metadata_extension.hpp"
#include "duckdb.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/function/scalar_function.hpp"
#include <duckdb/parser/parsed_data/create_scalar_function_info.hpp>

// OpenSSL linked through vcpkg
#include <openssl/opensslv.h>

namespace duckdb {

inline void FilesystemMetadataScalarFun(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &name_vector = args.data[0];
	UnaryExecutor::Execute<string_t, string_t>(name_vector, result, args.size(), [&](string_t name) {
		return StringVector::AddString(result, "...........🦆 " + name.GetString());
	});
}

inline void FilesystemMetadataOpenSSLVersionScalarFun(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &name_vector = args.data[0];
	UnaryExecutor::Execute<string_t, string_t>(name_vector, result, args.size(), [&](string_t name) {
		return StringVector::AddString(result, "FilesystemMetadata " + name.GetString() +
		                                           ", my linked OpenSSL version is " + OPENSSL_VERSION_TEXT);
	});
}

static void LoadInternal(ExtensionLoader &loader) {
	// Register a scalar function
	auto filesystem_metadata_scalar_function = ScalarFunction("filesystem_metadata", {LogicalType::VARCHAR},
	                                                          LogicalType::VARCHAR, FilesystemMetadataScalarFun);

	loader.RegisterFunction(filesystem_metadata_scalar_function);

	// Register another scalar function
	auto filesystem_metadata_openssl_version_scalar_function =
	    ScalarFunction("filesystem_metadata_openssl_version", {LogicalType::VARCHAR}, LogicalType::VARCHAR,
	                   FilesystemMetadataOpenSSLVersionScalarFun);
	loader.RegisterFunction(filesystem_metadata_openssl_version_scalar_function);
}

void FilesystemMetadataExtension::Load(ExtensionLoader &loader) {
	LoadInternal(loader);
}
std::string FilesystemMetadataExtension::Name() {
	return "filesystem_metadata";
}

std::string FilesystemMetadataExtension::Version() const {
#ifdef EXT_VERSION_FILESYSTEM_METADATA
	return EXT_VERSION_FILESYSTEM_METADATA;
#else
	return "";
#endif
}

} // namespace duckdb

extern "C" {

DUCKDB_CPP_EXTENSION_ENTRY(filesystem_metadata, loader) {
	duckdb::LoadInternal(loader);
}
}
