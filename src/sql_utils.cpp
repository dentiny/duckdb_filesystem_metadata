#include "sql_utils.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/main/connection.hpp"
#include "duckdb/main/query_result.hpp"
#include "duckdb/parser/keyword_helper.hpp"
#include "metadata_schema.hpp"

#include <algorithm>
#include <cctype>

namespace duckdb {

bool IsBlank(const string &input) {
	return std::all_of(input.begin(), input.end(), [](unsigned char c) { return std::isspace(c) != 0; });
}

string QuoteStringLiteral(const string &value) {
	return KeywordHelper::WriteQuotedAndEscaped(value, '\'');
}

string QualifiedMetadataTable(const string &catalog_name) {
	return StringUtil::Format("%s.%s.%s", KeywordHelper::WriteQuotedAndEscaped(catalog_name, '"'),
	                          KeywordHelper::WriteQuotedAndEscaped(MetadataSchemaManager::SCHEMA_NAME, '"'),
	                          KeywordHelper::WriteQuotedAndEscaped(MetadataSchemaManager::DIR_METADATA_TABLE, '"'));
}

unique_ptr<QueryResult> ExecuteSQLOrThrow(Connection &conn, const string &query, const string &error_prefix) {
	auto res = conn.Query(query);
	if (res->HasError()) {
		throw InvalidInputException("%s: %s", error_prefix, res->GetError());
	}
	return res;
}

} // namespace duckdb
