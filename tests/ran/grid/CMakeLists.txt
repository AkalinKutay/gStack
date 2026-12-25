# With GSTACK_ONLY: ran/mac;ran/harq;ran/grid;ran/fakes;common/buffer;common/time;common/rt;
# common/rt_guard
#
# gstack_ran_mac_testing, for the tests of the MAC:
#   ReAuditor           collisions on resource elements, from the L1 requests alone
#   UeModel             a UE that answers by the standards
#   RandomMac           drives grid, PDCCH, PUCCH and HARQ without a policy
#   test_cell.h         the cell and UEs of ran-protocols.md 2.13 and 6.1
add_library(gstack_ran_mac_testing STATIC re_auditor.cpp ue_model.cpp random_mac.cpp test_cell.cpp)
target_link_libraries(gstack_ran_mac_testing PUBLIC gstack_ran_mac gstack_ran_fakes)
target_include_directories(gstack_ran_mac_testing PUBLIC ${PROJECT_SOURCE_DIR})

file(GLOB sources CONFIGURE_DEPENDS *_test.cpp)
list(FILTER sources EXCLUDE REGEX "_sim_test\\.cpp$")
gstack_add_test(ran_grid_test DEPS gstack_ran_mac_testing SOURCES ${sources})
gstack_add_test(ran_grid_special_sim_test DEPS gstack_ran_mac_testing
                SOURCES special_sim_test.cpp TIMEOUT 900)
# 10^6 slots for each bandwidth, in two programs
foreach(n_rb 51 106)
  foreach(first_part 0 5)
    set(name ran_grid_sim_${n_rb}_${first_part}_test)
    gstack_add_test(${name} DEPS gstack_ran_mac_testing SOURCES grid_sim_test.cpp TIMEOUT 1800)
    target_compile_definitions(${name} PRIVATE
      GSTACK_SIM_N_RB=${n_rb} GSTACK_SIM_FIRST_PART=${first_part})
  endforeach()
endforeach()
gstack_add_bench(ran_grid_bench DEPS gstack_ran_mac_testing)
