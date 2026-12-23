# RT functions of the lower modules inside an RtScope. Without the library below it still checks
# that they work, so it also runs in the sanitizer and cross builds.
gstack_add_test(common_rt_path_test DEPS gstack_common gstack_crypto Threads::Threads SIMD
  SOURCES rt_path_test.cpp)

# Sanitizer runtimes replace the same functions, and static cross binaries load no library.
if(GSTACK_SANITIZE OR CMAKE_CROSSCOMPILING)
  return()
endif()

add_library(gstack_rt_guard SHARED rt_guard.cpp)
target_link_libraries(gstack_rt_guard PRIVATE gstack_options ${CMAKE_DL_LIBS})
target_include_directories(gstack_rt_guard PRIVATE ${PROJECT_SOURCE_DIR})
# The compiler must not take these definitions for the malloc and free it knows.
target_compile_options(gstack_rt_guard PRIVATE -fno-builtin)
set_target_properties(gstack_rt_guard PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)

add_executable(common_rt_guard_violator violator.cpp)
target_link_libraries(common_rt_guard_violator PRIVATE gstack_options)

gstack_add_test(common_rt_guard_test DEPS gstack_common Threads::Threads
  SOURCES rt_guard_test.cpp)
target_compile_definitions(common_rt_guard_test PRIVATE
  GSTACK_RT_GUARD_LIBRARY="$<TARGET_FILE:gstack_rt_guard>"
  GSTACK_RT_GUARD_VIOLATOR="$<TARGET_FILE:common_rt_guard_violator>")
add_dependencies(common_rt_guard_test common_rt_guard_violator)

# The same program with and without rt_guard; both have to fail (required_test_program.cpp).
foreach(kind unused absent)
  set(program common_rt_guard_${kind})
  add_executable(${program} required_test_program.cpp)
  target_link_libraries(${program} PRIVATE gstack_options GTest::gtest_main)
  target_include_directories(${program} PRIVATE ${PROJECT_SOURCE_DIR})
  string(TOUPPER ${kind} upper)
  target_compile_definitions(common_rt_guard_test PRIVATE
    GSTACK_RT_GUARD_${upper}="$<TARGET_FILE:${program}>")
  add_dependencies(common_rt_guard_test ${program})
endforeach()
set_target_properties(common_rt_guard_absent PROPERTIES GSTACK_WITHOUT_RT_GUARD TRUE)

# Links rt_guard into every test program of the tree, so an RtScope in a test, and every SCHED_FIFO
# rt::Thread, is checked without further setup. It comes before libc in the search order and thus
# hides its functions exactly as with LD_PRELOAD, which remains the way for finished programs.
# --no-as-needed: a program that only allocates through libstdc++ names none of the functions.
function(_gstack_link_rt_guard dir)
  get_property(targets DIRECTORY ${dir} PROPERTY BUILDSYSTEM_TARGETS)
  foreach(target IN LISTS targets)
    get_target_property(type ${target} TYPE)
    get_target_property(libraries ${target} LINK_LIBRARIES)
    get_target_property(without ${target} GSTACK_WITHOUT_RT_GUARD)
    if(type STREQUAL "EXECUTABLE" AND "GTest::gtest_main" IN_LIST libraries AND NOT without)
      target_link_libraries(${target} PRIVATE
        -Wl,--push-state,--no-as-needed gstack_rt_guard -Wl,--pop-state)
    endif()
  endforeach()
  get_property(subdirs DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
  foreach(subdir IN LISTS subdirs)
    _gstack_link_rt_guard(${subdir})
  endforeach()
endfunction()
# At the end of the top-level directory, when all test programs exist.
cmake_language(DEFER DIRECTORY ${PROJECT_SOURCE_DIR}
  CALL _gstack_link_rt_guard ${PROJECT_SOURCE_DIR}/tests)
