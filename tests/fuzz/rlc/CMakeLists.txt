# With GSTACK_ONLY: ran/rlc;fuzz/rlc;common/buffer;common/time;common/rt
gstack_add_fuzz(fuzz_rlc_am DEPS gstack_ran_rlc SOURCES
  fuzz_rlc_am.cpp ${PROJECT_SOURCE_DIR}/tests/ran/rlc/am_auditor.cpp)
gstack_add_fuzz(fuzz_rlc_um DEPS gstack_ran_rlc SOURCES
  fuzz_rlc_um.cpp ${PROJECT_SOURCE_DIR}/tests/ran/rlc/um_auditor.cpp
  ${PROJECT_SOURCE_DIR}/tests/ran/rlc_um/checked_um.cpp)
