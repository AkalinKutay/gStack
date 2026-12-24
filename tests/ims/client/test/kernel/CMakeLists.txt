# Runs itself inside "unshare -Urn"; needs iproute2 and unprivileged user namespaces.
gstack_add_test(ims_client_kernel_test DEPS ims_client_core)
target_compile_definitions(ims_client_kernel_test PRIVATE
  GSTACK_IMS_CLIENT="$<TARGET_FILE:ims_client>")
add_dependencies(ims_client_kernel_test ims_client)
