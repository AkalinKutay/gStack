# The IMS side of a phone (ims.md 10.1): library, program and tests.
gstack_add_module(ims_client_core DEPS gstack_common
  REQUIRES OpenSSL::Crypto fmt::fmt yaml-cpp::yaml-cpp)
target_include_directories(ims_client_core PUBLIC ${PROJECT_SOURCE_DIR})
# Cross builds have none of these libraries.
if(TARGET OpenSSL::Crypto)
  add_subdirectory(app)
  add_subdirectory(test)
endif()
