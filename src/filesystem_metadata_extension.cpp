#define DUCKDB_EXTENSION_MAIN

#include "filesystem_metadata_extension.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "metadata_schema.hpp"
#include "populate_functions.hpp"
#include "schema_functions.hpp"
#include "stat_functions.hpp"
#include "ui_functions.hpp"

namespace duckdb {

static void LoadInternal(ExtensionLoader &loader) {
	RegisterSchemaFunctions(loader);
	RegisterStatFunctions(loader);
	RegisterPopulateFunctions(loader);
	RegisterUiFunctions(loader);
	MetadataSchemaManager::EnsureMigratedOnLoad(loader.GetDatabaseInstance());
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
