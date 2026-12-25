# With GSTACK_ONLY: ran/up;ran/sdap;ran/pdcp;ran/gtpu;ran/fakes;common/buffer;common/config;
# common/crypto;common/gtpu;common/log;common/metrics;common/rt;common/rt_guard;common/time;
# common/trace
set(network ${PROJECT_SOURCE_DIR}/tests/ran/gtpu/support.cpp)
gstack_add_test(ran_up_test
  DEPS gstack_ran_up gstack_ran_sdap gstack_ran_pdcp gstack_ran_fakes
  SOURCES parts_test.cpp commands_test.cpp turn_test.cpp run_test.cpp flood_test.cpp load_test.cpp
          handshake_test.cpp sim.cpp support.cpp ul_source.cpp ${network}
  SHARDS 8)
target_link_options(ran_up_test PRIVATE LINKER:--wrap=epoll_wait)
# These need unprivileged user namespaces.
gstack_add_test(ran_up_link_test
  DEPS gstack_ran_up gstack_ran_sdap gstack_ran_pdcp gstack_ran_gtpu gstack_ran_fakes
  REQUIRES fmt::fmt
  SOURCES link_test.cpp sim.cpp support.cpp ${network})
gstack_add_bench(ran_up_bench
  DEPS gstack_ran_up gstack_ran_sdap gstack_ran_pdcp gstack_ran_gtpu gstack_ran_fakes
  REQUIRES fmt::fmt
  SOURCES up_bench.cpp support.cpp ul_source.cpp ${network})
