# AUSF and UDM (K6), with the database of core/udm_store and the test data of core/security. usim.h
# is the SIM side of every AKA test, also of the HSS function.
gstack_add_test(core_aka_test
  DEPS gstack_core_ausf gstack_core_udm_service gstack_core_fakes
  REQUIRES SQLite::SQLite3 OpenSSL::Crypto
  SOURCES usim_test.cpp sqn_test.cpp arpf_test.cpp udm_service_test.cpp ausf_test.cpp aka_test.cpp
          log_test.cpp usim.cpp
          ../security/reference.cpp ../security/support.cpp ../udm_store/support.cpp)
if(TARGET core_aka_test)
  target_compile_definitions(core_aka_test PRIVATE
    GSTACK_SECURITY_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/../security/vectors_3gpp.txt")
endif()
