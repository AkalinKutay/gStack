# With GSTACK_ONLY: ran/rlc;ran/rlc_um;ran/fakes;common/buffer;common/time;common/rt;common/rt_guard
set(model ${PROJECT_SOURCE_DIR}/tests/ran/rlc/um_auditor.cpp checked_um.cpp)
gstack_add_test(ran_rlc_um_test DEPS gstack_ran_rlc gstack_ran_fakes
  SOURCES um_pdu_test.cpp um_tx_test.cpp um_rx_test.cpp um_limits_test.cpp ${model})
# Hundreds of thousands of SDUs with the model beside both ends
gstack_add_test(ran_rlc_um_link_test DEPS gstack_ran_rlc gstack_ran_fakes TIMEOUT 900
  SOURCES um_link_test.cpp ${model})
gstack_add_bench(ran_rlc_um_bench DEPS gstack_ran_rlc)
