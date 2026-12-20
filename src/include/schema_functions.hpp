#pragma once

#include "duckdb.hpp"

namespace duckdb {

class ExtensionLoader;

void RegisterSchemaFunctions(ExtensionLoader &loader);

} // namespace duckdb
