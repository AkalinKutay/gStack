cmake_minimum_required(VERSION 3.22)
project(gStack LANGUAGES C CXX)

# A target cycle is a design error, also between static libraries (platform.md 6.1).
set_property(GLOBAL PROPERTY GLOBAL_DEPENDS_NO_CYCLES ON)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(options)
include(sanitizers)
include(pgo)
include(kernels)
include(dependencies)
include(modules)
include(testing)

enable_testing()
add_subdirectory(src)
if(GSTACK_BUILD_TESTS)
  add_subdirectory(tests)
endif()

gstack_check_layers()
gstack_check_kernels()
