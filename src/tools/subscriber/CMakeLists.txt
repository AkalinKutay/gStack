# A cross build has no SQLite and no OpenSSL.
if(TARGET SQLite::SQLite3 AND TARGET OpenSSL::Crypto)
  add_executable(gstack-subscriber main.cpp arguments.cpp secret_input.cpp)
  target_link_libraries(gstack-subscriber PRIVATE gstack_core_udm_store)
endif()
