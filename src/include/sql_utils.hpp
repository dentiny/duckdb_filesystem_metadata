#pragma once

#include "duckdb.hpp"

#include <string>

namespace duckdb {

class Connection;
class QueryResult;

bool IsBlank(const string &input);
string QuoteStringLiteral(const string &value);
unique_ptr<QueryResult> ExecuteSQLOrThrow(Connection &conn, const string &query, const string &error_prefix);

} // namespace duckdb
