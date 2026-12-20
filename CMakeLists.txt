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

# Embed all sql/**/*.sql files into a generated header at configure time
file(GLOB_RECURSE EMBEDDED_SQL_FILES CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/sql/*.sql")
list(SORT EMBEDDED_SQL_FILES)
set(EMBEDDED_SQL_ENTRIES "")
foreach(SQL_FILE ${EMBEDDED_SQL_FILES})
  set_property(
    DIRECTORY
    APPEND
    PROPERTY CMAKE_CONFIGURE_DEPENDS "${SQL_FILE}")
  file(RELATIVE_PATH SQL_REL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/sql" "${SQL_FILE}")
  string(REGEX REPLACE "\\.sql$" "" SQL_CONST_NAME "${SQL_REL_PATH}")
  string(REPLACE "/" "_" SQL_CONST_NAME "${SQL_CONST_NAME}")
  string(TOUPPER "${SQL_CONST_NAME}" SQL_CONST_NAME)
  file(READ "${SQL_FILE}" SQL_CONTENT)
  string(
    APPEND
    EMBEDDED_SQL_ENTRIES
    "constexpr const char *${SQL_CONST_NAME} = R\"FS_META_SQL(\n${SQL_CONTENT})FS_META_SQL\";\n\n"
  )
endforeach()

set(GENERATED_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/embedded_sql.hpp.in"
               "${GENERATED_INCLUDE_DIR}/embedded_sql.hpp" @ONLY)

include_directories(src/include rust/include "${GENERATED_INCLUDE_DIR}")

# ---------------------------------------------------------------------------
# Rust core staticlib (dir-metadata / opendal)
# ---------------------------------------------------------------------------
find_program(CARGO_EXECUTABLE cargo)
if(NOT CARGO_EXECUTABLE)
  message(FATAL_ERROR "cargo is required to build fs_metadata_core")
endif()

if(APPLE)
  set(PLATFORM_LIBS
      m
      c
      System
      resolv
      "-framework CoreFoundation"
      "-framework IOKit"
      "-framework SystemConfiguration"
      "-framework Security")
elseif(UNIX)
  set(PLATFORM_LIBS m c dl pthread resolv)
elseif(WIN32)
  set(PLATFORM_LIBS
      ntdll
      crypt32
      ncrypt
      secur32
      ws2_32
      userenv
      bcrypt
      advapi32)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(CARGO_PROFILE_FLAG "")
  set(CARGO_PROFILE_DIR "debug")
else()
  set(CARGO_PROFILE_FLAG "--release")
  set(CARGO_PROFILE_DIR "release")
endif()

set(RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/rust-fs-metadata-core")
if(DEFINED Rust_CARGO_TARGET AND NOT "${Rust_CARGO_TARGET}" STREQUAL "")
  set(RUST_CARGO_TARGET_FLAG "--target=${Rust_CARGO_TARGET}")
  set(FS_METADATA_RUST_LIB
      "${RUST_TARGET_DIR}/${Rust_CARGO_TARGET}/${CARGO_PROFILE_DIR}/${CMAKE_STATIC_LIBRARY_PREFIX}fs_metadata_core${CMAKE_STATIC_LIBRARY_SUFFIX}"
  )
else()
  set(RUST_CARGO_TARGET_FLAG "")
  set(FS_METADATA_RUST_LIB
      "${RUST_TARGET_DIR}/${CARGO_PROFILE_DIR}/${CMAKE_STATIC_LIBRARY_PREFIX}fs_metadata_core${CMAKE_STATIC_LIBRARY_SUFFIX}"
  )
endif()

file(
  GLOB_RECURSE
  FS_METADATA_RUST_SOURCES
  CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/rust/src/*.rs"
  "${CMAKE_CURRENT_SOURCE_DIR}/rust/include/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml"
  "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.lock"
  "${CMAKE_CURRENT_SOURCE_DIR}/ui/*")

add_custom_command(
  OUTPUT "${FS_METADATA_RUST_LIB}"
  COMMAND
    ${CMAKE_COMMAND} -E env --unset=CC --unset=CXX --unset=LD
    ${CARGO_EXECUTABLE} build --manifest-path
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml" --target-dir
    "${RUST_TARGET_DIR}" ${CARGO_PROFILE_FLAG} ${RUST_CARGO_TARGET_FLAG}
  DEPENDS ${FS_METADATA_RUST_SOURCES}
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/rust"
  COMMENT "Building fs_metadata_core Rust crate"
  VERBATIM)

add_custom_target(fs_metadata_rust DEPENDS "${FS_METADATA_RUST_LIB}")

set(EXTENSION_SOURCES
    src/filesystem_metadata_extension.cpp
    src/metadata_cache.cpp
    src/metadata_schema.cpp
    src/populate_functions.cpp
    src/schema_functions.cpp
    src/sql_utils.cpp
    src/stat_functions.cpp
    src/storage_config.cpp
    src/ui_functions.cpp)

build_static_extension(${TARGET_NAME} ${EXTENSION_SOURCES})
build_loadable_extension(${TARGET_NAME} " " ${EXTENSION_SOURCES})

foreach(target ${EXTENSION_NAME} ${LOADABLE_EXTENSION_NAME})
  target_link_libraries(${target} "${FS_METADATA_RUST_LIB}" ${PLATFORM_LIBS})
  add_dependencies(${target} fs_metadata_rust)
endforeach()

install(
  TARGETS ${EXTENSION_NAME}
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")
