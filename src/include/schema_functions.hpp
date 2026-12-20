#pragma once

#include "duckdb/main/extension/extension_loader.hpp"

namespace duckdb {

void RegisterSchemaFunctions(ExtensionLoader &loader);

} // namespace duckdb
