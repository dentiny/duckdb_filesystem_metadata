#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/common/unique_ptr.hpp"

namespace duckdb {

class Connection;
class QueryResult;

bool IsBlank(const string &input);
string QuoteStringLiteral(const string &value);
string EscapeLikePattern(const string &value);
string QualifiedMetadataTable(const string &catalog_name);
unique_ptr<QueryResult> ExecuteSQLOrThrow(Connection &conn, const string &query, const string &error_prefix);

} // namespace duckdb
