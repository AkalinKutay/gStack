gstack_add_module(gstack_core_udm_store
  DEPS gstack_core_api
  REQUIRES SQLite::SQLite3 OpenSSL::Crypto)

# A cross build has neither library and skips the directory.
if(TARGET SQLite::SQLite3 AND TARGET OpenSSL::Crypto)
  set(schema ${CMAKE_CURRENT_SOURCE_DIR}/../schema.sql)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${schema})
  file(READ ${schema} schema_sql)
  set(generated ${CMAKE_CURRENT_BINARY_DIR}/schema_sql.cpp)
  file(CONFIGURE OUTPUT ${generated} @ONLY CONTENT [[
// Generated from src/core/udm/schema.sql
#include "core/udm/store/schema.h"

namespace gstack::core::store {
const char* const kSchemaSql = R"schema_sql(@schema_sql@)schema_sql";
}  // namespace gstack::core::store
]])
  target_sources(gstack_core_udm_store PRIVATE ${generated})
endif()
