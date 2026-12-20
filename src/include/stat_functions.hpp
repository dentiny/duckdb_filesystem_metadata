#pragma once

#include "duckdb/main/extension/extension_loader.hpp"

namespace duckdb {

void RegisterStatFunctions(ExtensionLoader &loader);

} // namespace duckdb
