# With GSTACK_ONLY: ran/mac;ran/sched;ran/grid;ran/fakes;common/buffer;common/time;common/rt;
# common/rt_guard
#
# gstack_ran_sched_testing: ClosedLoop, the scheduler with UEs and a channel
add_library(gstack_ran_sched_testing STATIC closed_loop.cpp)
target_link_libraries(gstack_ran_sched_testing PUBLIC gstack_ran_mac_testing)

gstack_add_test(ran_sched_test DEPS gstack_ran_sched_testing
                SOURCES link_test.cpp policy_test.cpp scheduler_test.cpp shape_test.cpp SHARDS 4)
# Minutes of cells with up to 32 UEs
gstack_add_test(ran_sched_sim_test DEPS gstack_ran_sched_testing SOURCES cell_sim_test.cpp
                TIMEOUT 1800)
gstack_add_bench(ran_sched_bench DEPS gstack_ran_sched_testing)
# Every PUSCH against the check of L1; only with phy in the build.
if(TARGET gstack_phy)
  gstack_add_test(ran_sched_l1_test DEPS gstack_ran_sched_testing gstack_phy
                  SOURCES pusch_grant_test.cpp)
endif()
