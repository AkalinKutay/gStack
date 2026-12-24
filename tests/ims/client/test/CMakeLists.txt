gstack_add_test(ims_client_test DEPS ims_client_core)
target_compile_definitions(ims_client_test PRIVATE
  GSTACK_IMS_CLIENT_DIR="${PROJECT_SOURCE_DIR}/tests/ims/client")
add_subdirectory(kernel)
gstack_add_fuzz(ims_client_parser_fuzz DEPS ims_client_core)
gstack_add_fuzz(ims_client_state_fuzz DEPS ims_client_core)
