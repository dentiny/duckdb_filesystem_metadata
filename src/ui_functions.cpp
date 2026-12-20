#include "ui_functions.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/common/types/data_chunk.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/connection.hpp"
#include "duckdb/main/database.hpp"
#include "duckdb/main/query_result.hpp"
#include "fs_metadata_ffi.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

namespace duckdb {

namespace {

constexpr const char *DEFAULT_UI_HOST = "127.0.0.1";
// Port 0 lets the OS assign an available ephemeral port.
constexpr uint16_t DEFAULT_UI_PORT = 0;

struct UiDatabaseHolder {
	std::mutex mu;
	std::weak_ptr<DatabaseInstance> db;
};

UiDatabaseHolder &GetUiDbHolder() {
	static UiDatabaseHolder holder;
	return holder;
}

char *AllocCString(const string &s) {
	auto *buf = static_cast<char *>(std::malloc(s.size() + 1));
	if (!buf) {
		return nullptr;
	}
	std::memcpy(buf, s.data(), s.size());
	buf[s.size()] = '\0';
	return buf;
}

void FreeCString(char *ptr) {
	std::free(ptr);
}

string EscapeJsonString(const string &s) {
	string out;
	out.reserve(s.size() + 2);
	out.push_back('"');
	for (unsigned char c : s) {
		switch (c) {
		case '"':
			out.append("\\\"");
			break;
		case '\\':
			out.append("\\\\");
			break;
		case '\b':
			out.append("\\b");
			break;
		case '\f':
			out.append("\\f");
			break;
		case '\n':
			out.append("\\n");
			break;
		case '\r':
			out.append("\\r");
			break;
		case '\t':
			out.append("\\t");
			break;
		default:
			if (c < 0x20) {
				out.append(StringUtil::Format("\\u%04x", static_cast<unsigned int>(c)));
			} else {
				out.push_back(static_cast<char>(c));
			}
		}
	}
	out.push_back('"');
	return out;
}

string ValueToJson(const Value &val) {
	if (val.IsNull()) {
		return "null";
	}
	switch (val.type().id()) {
	case LogicalTypeId::BOOLEAN:
		return val.GetValue<bool>() ? "true" : "false";
	case LogicalTypeId::TINYINT:
	case LogicalTypeId::SMALLINT:
	case LogicalTypeId::INTEGER:
	case LogicalTypeId::BIGINT:
	case LogicalTypeId::UTINYINT:
	case LogicalTypeId::USMALLINT:
	case LogicalTypeId::UINTEGER:
	case LogicalTypeId::UBIGINT:
	case LogicalTypeId::FLOAT:
	case LogicalTypeId::DOUBLE:
		return val.ToString();
	default:
		return EscapeJsonString(val.ToString());
	}
}

string QueryResultToJson(QueryResult &res) {
	vector<string> rows_json;
	const auto &names = res.names;
	while (auto chunk = res.Fetch()) {
		for (idx_t r = 0; r < chunk->size(); r++) {
			vector<string> fields;
			fields.reserve(names.size());
			for (idx_t c = 0; c < names.size(); c++) {
				fields.push_back(StringUtil::Format("%s:%s", EscapeJsonString(names[c]),
				                                    ValueToJson(chunk->GetValue(c, r))));
			}
			rows_json.push_back(StringUtil::Format("{%s}", StringUtil::Join(fields, ",")));
		}
	}
	return StringUtil::Format("[%s]", StringUtil::Join(rows_json, ","));
}

char *UiQueryCallback(const char *sql, void * /*user_data*/, char **out_error) {
	try {
		std::shared_ptr<DatabaseInstance> db;
		{
			auto &holder = GetUiDbHolder();
			std::lock_guard<std::mutex> lock(holder.mu);
			db = holder.db.lock();
		}
		if (!db) {
			if (out_error) {
				*out_error = AllocCString("Database instance is no longer active");
			}
			return nullptr;
		}
		Connection conn(*db);
		auto res = conn.Query(sql ? string(sql) : "");
		if (res->HasError()) {
			if (out_error) {
				*out_error = AllocCString(res->GetError());
			}
			return nullptr;
		}
		return AllocCString(QueryResultToJson(*res));
	} catch (const std::exception &ex) {
		if (out_error) {
			*out_error = AllocCString(ex.what());
		}
		return nullptr;
	}
}

struct UiStatusGuard {
	FsMetaUiStatus status;
	explicit UiStatusGuard(FsMetaUiStatus s) : status(s) {
	}
	~UiStatusGuard() {
		fs_meta_free_ui_status(&status);
	}
	UiStatusGuard(const UiStatusGuard &) = delete;
	UiStatusGuard &operator=(const UiStatusGuard &) = delete;
};

struct UiStartBindData : public TableFunctionData {
	string host = DEFAULT_UI_HOST;
	uint16_t port = DEFAULT_UI_PORT;
};

struct SingleRowState : public GlobalTableFunctionState {
	bool done = false;
};

void SetUiStatusSchema(vector<string> &names, vector<LogicalType> &return_types) {
	names = {"running", "host", "port", "url"};
	return_types = {LogicalType::BOOLEAN, LogicalType::VARCHAR, LogicalType::USMALLINT, LogicalType::VARCHAR};
}

void WriteUiStatusRow(DataChunk &output, const FsMetaUiStatus &status) {
	output.SetValue(0, 0, Value::BOOLEAN(status.running));
	output.SetValue(1, 0, status.host ? Value(string(status.host)) : Value(LogicalType::VARCHAR));
	output.SetValue(2, 0, status.running ? Value::USMALLINT(status.port) : Value(LogicalType::USMALLINT));
	output.SetValue(3, 0, status.url ? Value(string(status.url)) : Value(LogicalType::VARCHAR));
	output.SetCardinality(1);
}

unique_ptr<GlobalTableFunctionState> SingleRowInit(ClientContext &context, TableFunctionInitInput &input) {
	return make_uniq<SingleRowState>();
}

unique_ptr<FunctionData> UiStartBind(ClientContext &context, TableFunctionBindInput &input,
                                     vector<LogicalType> &return_types, vector<string> &names) {
	auto bind_data = make_uniq<UiStartBindData>();
	auto host_it = input.named_parameters.find("host");
	if (host_it != input.named_parameters.end() && !host_it->second.IsNull()) {
		bind_data->host = host_it->second.GetValue<string>();
	}
	auto port_it = input.named_parameters.find("port");
	if (port_it != input.named_parameters.end() && !port_it->second.IsNull()) {
		auto p = port_it->second.GetValue<int64_t>();
		if (p < 0 || p > 65535) {
			throw InvalidInputException("port must be between 0 and 65535");
		}
		bind_data->port = static_cast<uint16_t>(p);
	}
	SetUiStatusSchema(names, return_types);
	return std::move(bind_data);
}

void UiStartExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<SingleRowState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return;
	}
	gstate.done = true;

	const auto &bind_data = data_p.bind_data->Cast<UiStartBindData>();
	std::weak_ptr<DatabaseInstance> prev_db;
	{
		auto &holder = GetUiDbHolder();
		std::lock_guard<std::mutex> lock(holder.mu);
		prev_db = holder.db;
		holder.db = context.db;
	}

	UiStatusGuard guard(
	    fs_meta_ui_start(bind_data.host.c_str(), bind_data.port, UiQueryCallback, FreeCString, nullptr));
	if (guard.status.error_message != nullptr) {
		auto &holder = GetUiDbHolder();
		std::lock_guard<std::mutex> lock(holder.mu);
		holder.db = prev_db;
		throw IOException("fs_ui_start failed: %s", guard.status.error_message);
	}
	WriteUiStatusRow(output, guard.status);
}

unique_ptr<FunctionData> UiNoArgBind(ClientContext &context, TableFunctionBindInput &input,
                                     vector<LogicalType> &return_types, vector<string> &names) {
	SetUiStatusSchema(names, return_types);
	return nullptr;
}

void UiStopExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<SingleRowState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return;
	}
	gstate.done = true;

	UiStatusGuard guard(fs_meta_ui_stop());
	{
		auto &holder = GetUiDbHolder();
		std::lock_guard<std::mutex> lock(holder.mu);
		holder.db.reset();
	}
	if (guard.status.error_message != nullptr) {
		throw IOException("fs_ui_stop failed: %s", guard.status.error_message);
	}
	WriteUiStatusRow(output, guard.status);
}

void UiStatusExecute(ClientContext &context, TableFunctionInput &data_p, DataChunk &output) {
	auto &gstate = data_p.global_state->Cast<SingleRowState>();
	if (gstate.done) {
		output.SetCardinality(0);
		return;
	}
	gstate.done = true;

	UiStatusGuard guard(fs_meta_ui_status());
	if (guard.status.error_message != nullptr) {
		throw IOException("fs_ui_status failed: %s", guard.status.error_message);
	}
	WriteUiStatusRow(output, guard.status);
}

} // namespace

void RegisterUiFunctions(ExtensionLoader &loader) {
	TableFunction start_fn("fs_ui_start", {}, UiStartExecute, UiStartBind, SingleRowInit);
	start_fn.named_parameters["host"] = LogicalType::VARCHAR;
	start_fn.named_parameters["port"] = LogicalType::BIGINT;
	loader.RegisterFunction(start_fn);

	TableFunction stop_fn("fs_ui_stop", {}, UiStopExecute, UiNoArgBind, SingleRowInit);
	loader.RegisterFunction(stop_fn);

	TableFunction status_fn("fs_ui_status", {}, UiStatusExecute, UiNoArgBind, SingleRowInit);
	loader.RegisterFunction(status_fn);
}

} // namespace duckdb
