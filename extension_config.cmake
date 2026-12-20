# This file is included by DuckDB's build system. It specifies which extension to load

# Extension from this repo
duckdb_extension_load(filesystem_metadata
    SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}
)

# Schema management dependency built alongside this extension for local dev/tests/CI
duckdb_extension_load(duck_schema
    GIT_URL https://github.com/dentiny/duckdb_schema_management
    GIT_TAG 4f4c148553fc345be760938fa3e8da5ac1153365
)
duckdb_extension_statically_link(duck_schema)