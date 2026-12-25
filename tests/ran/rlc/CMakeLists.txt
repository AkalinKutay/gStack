# With GSTACK_ONLY: ran/rlc;ran/fakes;common/buffer;common/time;common/rt;common/rt_guard
file(GLOB sources CONFIGURE_DEPENDS *_test.cpp *_auditor.cpp)
list(FILTER sources EXCLUDE REGEX "/am_link_test\\.cpp$")
gstack_add_test(ran_rlc_test DEPS gstack_ran_rlc gstack_ran_fakes SOURCES ${sources})
# A million SDUs with the auditor on both ends; the sanitizers make it several times slower.
gstack_add_test(ran_rlc_link_test DEPS gstack_ran_rlc gstack_ran_fakes TIMEOUT 900
  SOURCES am_link_test.cpp am_auditor.cpp)
gstack_add_bench(ran_rlc_bench DEPS gstack_ran_rlc)
