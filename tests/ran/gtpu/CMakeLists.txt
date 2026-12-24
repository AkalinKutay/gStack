# With GSTACK_ONLY: ran/gtpu;common/buffer;common/config;common/gtpu;common/log;common/metrics;
# common/rt;common/rt_guard;common/time;common/trace
# The test runs itself inside "unshare -Urn"; benchmark and fuzz target do the same without a new
# process. All need unprivileged user namespaces.
file(GLOB tests CONFIGURE_DEPENDS *_test.cpp)
gstack_add_test(ran_gtpu_test DEPS gstack_ran_gtpu REQUIRES fmt::fmt SOURCES ${tests} support.cpp)
gstack_add_bench(ran_gtpu_bench DEPS gstack_ran_gtpu REQUIRES fmt::fmt
  SOURCES n3_port_bench.cpp support.cpp)
gstack_add_fuzz(ran_gtpu_fuzz DEPS gstack_ran_gtpu REQUIRES fmt::fmt
  SOURCES ran_gtpu_fuzz.cpp support.cpp)
