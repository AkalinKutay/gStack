# The common tests of the L1 back ends and of the LDPC decoders (docs/phy.md 8.2). Every row of that
# table is a function that takes the back end: test_ldpc_backend and test_l1_backend give it the real
# ones, the suite tests a simple one that can break each rule.

# In one piece the L1 tests would need an hour with TSan. The shards take minutes, but far more on a
# machine that is busy with other jobs: hence the long TIMEOUT.
set(l1_shards 16)

# Registers a test program once more:
#   _backend_test_variant(<name> <target> [SHARDS <n>] [LABEL <label>] [TIMEOUT <s>]
#                         [ENVIRONMENT <variable=value>...])
# As in gstack_add_test, shards are <name>.0 to <name>.<n-1>, and only the bare target name gets the
# emulator of a cross build.
function(_backend_test_variant name target)
  cmake_parse_arguments(PARSE_ARGV 2 arg "" "SHARDS;LABEL;TIMEOUT" "ENVIRONMENT")
  if(NOT arg_LABEL)
    set(arg_LABEL unit)
  endif()
  if(NOT arg_TIMEOUT)
    set(arg_TIMEOUT 2400)
  endif()
  if(NOT arg_SHARDS)
    set(arg_SHARDS 1)
  endif()
  math(EXPR last_shard "${arg_SHARDS} - 1")
  foreach(shard RANGE ${last_shard})
    set(test ${name})
    set(environment ${GSTACK_TEST_ENVIRONMENT} ${arg_ENVIRONMENT})
    if(arg_SHARDS GREATER 1)
      string(APPEND test .${shard})
      list(APPEND environment GTEST_TOTAL_SHARDS=${arg_SHARDS} GTEST_SHARD_INDEX=${shard})
    endif()
    if(GSTACK_TEST_LAUNCHER)
      add_test(NAME ${test} COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:${target}>)
    else()
      add_test(NAME ${test} COMMAND ${target})
    endif()
    set_tests_properties(${test} PROPERTIES LABELS ${arg_LABEL} TIMEOUT ${arg_TIMEOUT}
      ENVIRONMENT "${environment}" FAIL_REGULAR_EXPRESSION "Running 0 tests from")
    if(CMAKE_CROSSCOMPILING)
      set_tests_properties(${test} PROPERTIES WORKING_DIRECTORY /)
    endif()
  endforeach()
endfunction()

# --- LdpcDecoder -------------------------------------------------------------------------------

set(ldpc_suite ldpc_checks.cpp ldpc_cpu_backend.cpp)

# The best kernels of the machine, AVX2 or NEON, and once more the scalar ones.
gstack_add_test(test_ldpc_backend
  SOURCES ${ldpc_suite} test_ldpc_backend.cpp
  DEPS gstack_phy TIMEOUT 2400)
_backend_test_variant(test_ldpc_backend.scalar test_ldpc_backend SHARDS 4
  ENVIRONMENT GSTACK_SIMD=scalar)
file(GLOB ldpc_neon CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/phy/ldpc/cpu/*_neon.cpp)
target_compile_definitions(test_ldpc_backend PRIVATE GSTACK_LDPC_HAS_NEON=$<BOOL:${ldpc_neon}>)
if(NOT ldpc_neon)
  message(STATUS "test_ldpc_backend: no NEON kernels yet, aarch64 gets the scalar ones")
endif()

gstack_add_test(phy_ldpc_suite_test
  SOURCES ${ldpc_suite} ldpc_suite_test.cpp
  DEPS gstack_phy TIMEOUT 2400)

# --- L1 ----------------------------------------------------------------------------------------

# Compiled once for all programs. It is no test program, so it needs their settings itself.
add_library(phy_backend_l1_suite STATIC
  air.cpp bench.cpp checks.cpp downlink_cell.cpp downlink_checks.cpp downlink_contract_checks.cpp
  messages_from_vectors.cpp reference_l1.cpp reference_receiver.cpp signal.cpp uplink_checks.cpp
  uplink_contract_checks.cpp uplink_signals.cpp)
target_link_libraries(phy_backend_l1_suite PUBLIC
  gstack_options gstack_phy gstack_radio_loopback GTest::gtest)
target_include_directories(phy_backend_l1_suite PUBLIC ${PROJECT_SOURCE_DIR})
target_compile_definitions(phy_backend_l1_suite PRIVATE
  GSTACK_VECTORS_DIR="${PROJECT_SOURCE_DIR}/tests/vectors")

gstack_add_test(phy_l1_suite_test
  SOURCES l1_suite_test.cpp signal_test.cpp
  DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f SHARDS ${l1_shards} TIMEOUT 2400)
gstack_add_test(phy_l1_faults_test
  SOURCES l1_faults_test.cpp
  DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f SHARDS ${l1_shards} TIMEOUT 2400)

# make_l1() and CpuL1 come in two steps, DL and control first; the tests follow by themselves.
file(GLOB l1_factory CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/phy/l1_factory.cpp)
file(GLOB cpu_l1_uplink CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/phy/processor/ul*.cpp)
file(GLOB cuda_l1 CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/phy/cuda/cuda_l1.cpp)
if(l1_factory)
  gstack_add_test(test_l1_backend
    SOURCES test_l1_backend.cpp
    DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f SHARDS ${l1_shards} TIMEOUT 2400)
else()
  message(STATUS "test_l1_backend: no src/phy/l1_factory.cpp yet")
endif()
if(TARGET test_l1_backend)
  target_compile_definitions(test_l1_backend PRIVATE
    GSTACK_CPU_L1_HAS_UPLINK=$<BOOL:${cpu_l1_uplink}>)
  # The limits of docs/phy.md 8.4 with ten times as many trials (uplink_checks.cpp). Not in the
  # default presets: ctest -L soak -R test_l1_backend
  set(many_trials SHARDS 4 LABEL soak TIMEOUT 3600 ENVIRONMENT
    GSTACK_L1_TRIALS=10 "GTEST_FILTER=*UplinkP*Limits:*UplinkPuschA*:*TimingAdjustment:*PuschDtx")
  if(cpu_l1_uplink)
    _backend_test_variant(test_l1_backend.trials test_l1_backend ${many_trials})
  else()
    message(STATUS "test_l1_backend: CpuL1 has no UL yet, only the DL rows run")
  endif()
  set(cuda SHARDS ${l1_shards} ENVIRONMENT GSTACK_L1_BACKEND=cuda)
  if(cuda_l1 AND GSTACK_ENABLE_CUDA STREQUAL "HOST")
    # Without a GPU, in the modes of orin-nx.md 7.3; those with a random order twice.
    _backend_test_variant(test_l1_backend.cuda.ordered test_l1_backend
      ${cuda} GSTACK_HOST_GPU=ordered)
    foreach(mode IN ITEMS shuffled parallel)
      foreach(seed IN ITEMS 1 2)
        _backend_test_variant(test_l1_backend.cuda.${mode}.seed${seed} test_l1_backend
          ${cuda} GSTACK_HOST_GPU=${mode} GSTACK_HOST_GPU_SEED=${seed})
      endforeach()
    endforeach()
  elseif(cuda_l1 AND GSTACK_ENABLE_CUDA STREQUAL "ON")
    _backend_test_variant(test_l1_backend.cuda test_l1_backend ${cuda})
    _backend_test_variant(test_l1_backend.cuda.trials test_l1_backend
      ${many_trials} GSTACK_L1_BACKEND=cuda)
    # One process at a time on the only GPU.
    math(EXPR last_shard "${l1_shards} - 1")
    foreach(shard RANGE ${last_shard})
      set_tests_properties(test_l1_backend.cuda.${shard} PROPERTIES RESOURCE_LOCK gpu)
    endforeach()
    foreach(shard RANGE 3)
      set_tests_properties(test_l1_backend.cuda.trials.${shard} PROPERTIES RESOURCE_LOCK gpu)
    endforeach()
  endif()
endif()
