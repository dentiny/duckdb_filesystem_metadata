cmake_minimum_required(VERSION 3.5)

# Set extension name here
set(TARGET_NAME filesystem_metadata)

set(EXTENSION_NAME ${TARGET_NAME}_extension)
set(LOADABLE_EXTENSION_NAME ${TARGET_NAME}_loadable_extension)

project(${TARGET_NAME})

set(CMAKE_CXX_STANDARD
    "17"
    CACHE STRING "C++ standard to enforce")
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Embed all sql/schema/*.sql files into a generated header at configure time
file(GLOB EMBEDDED_SQL_FILES CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/sql/schema/*.sql")
list(SORT EMBEDDED_SQL_FILES)
set(EMBEDDED_SQL_ENTRIES "")
foreach(SQL_FILE ${EMBEDDED_SQL_FILES})
  set_property(
    DIRECTORY
    APPEND
    PROPERTY CMAKE_CONFIGURE_DEPENDS "${SQL_FILE}")
  get_filename_component(SQL_NAME "${SQL_FILE}" NAME_WE)
  string(TOUPPER "${SQL_NAME}" SQL_CONST_NAME)
  file(READ "${SQL_FILE}" SQL_CONTENT)
  string(
    APPEND
    EMBEDDED_SQL_ENTRIES
    "constexpr const char *SCHEMA_${SQL_CONST_NAME} = R\"FS_META_SQL(\n${SQL_CONTENT})FS_META_SQL\";\n\n"
  )
endforeach()

set(GENERATED_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/embedded_sql.hpp.in"
               "${GENERATED_INCLUDE_DIR}/embedded_sql.hpp" @ONLY)

include_directories(src/include "${GENERATED_INCLUDE_DIR}")

set(EXTENSION_SOURCES
    src/filesystem_metadata_extension.cpp
    src/metadata_schema.cpp
    src/schema_functions.cpp
    src/sql_utils.cpp)

build_static_extension(${TARGET_NAME} ${EXTENSION_SOURCES})
build_loadable_extension(${TARGET_NAME} " " ${EXTENSION_SOURCES})

install(
  TARGETS ${EXTENSION_NAME}
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")
