#pragma once

#include "duckdb/main/extension.hpp"

#include <string>

namespace duckdb {

class ExtensionLoader;

class FilesystemMetadataExtension : public Extension {
public:
	void Load(ExtensionLoader &db) override;
	std::string Name() override;
	std::string Version() const override;
};

} // namespace duckdb
