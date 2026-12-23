# User-facing options and gstack_options, the INTERFACE target every gStack target links.

option(GSTACK_BUILD_TESTS "Build tests, benchmarks and fuzz targets" ON)
option(GSTACK_WERROR "Treat compiler warnings as errors" ON)
option(GSTACK_LTO "Link-time optimization" OFF)
option(GSTACK_ENABLE_UHD "Build the UHD radio driver" ON)
option(GSTACK_ENABLE_ZMQ "Build the ZMQ bridge to an external test UE" ON)
option(GSTACK_BUFFER_CHECK "Check buffer ownership rules at run time" OFF)

set(GSTACK_ENABLE_CUDA "OFF" CACHE STRING
    "CudaL1: OFF, HOST (no GPU, tests only) or ON (orin-nx.md 7.1)")
set_property(CACHE GSTACK_ENABLE_CUDA PROPERTY STRINGS OFF HOST ON)
if(NOT GSTACK_ENABLE_CUDA MATCHES "^(OFF|HOST|ON)$")
  message(FATAL_ERROR "GSTACK_ENABLE_CUDA must be OFF, HOST or ON, got '${GSTACK_ENABLE_CUDA}'")
endif()

get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT CMAKE_BUILD_TYPE AND NOT _multi_config)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_program(GSTACK_CCACHE ccache)
if(GSTACK_CCACHE)
  foreach(_lang C CXX)
    if(NOT CMAKE_${_lang}_COMPILER_LAUNCHER)
      set(CMAKE_${_lang}_COMPILER_LAUNCHER ${GSTACK_CCACHE})
    endif()
  endforeach()
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
  set(GSTACK_ARCH x86_64)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
  set(GSTACK_ARCH aarch64)
else()
  message(FATAL_ERROR "unsupported architecture: ${CMAKE_SYSTEM_PROCESSOR}")
endif()
include(arch_x86_64)
include(arch_aarch64)

add_library(gstack_options INTERFACE)
target_include_directories(gstack_options INTERFACE ${PROJECT_SOURCE_DIR}/src)
target_compile_options(gstack_options INTERFACE ${GSTACK_ARCH_FLAGS_${GSTACK_ARCH}} -fno-math-errno)
# It changes the layout of BufferRef, so every target must see the same value (platform.md 4.1).
target_compile_definitions(gstack_options INTERFACE
  GSTACK_BUFFER_CHECK=$<BOOL:${GSTACK_BUFFER_CHECK}>)

# Every program and library, not only the users of gstack_options. The first call of a lazily bound
# function lets the dynamic linker save all registers, and what they still hold of a key, on the
# stack. g++ on Ubuntu links this way by default, clang does not.
add_link_options(LINKER:-z,relro,-z,now)

set(_warnings
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast
    -Wnull-dereference -Wdouble-promotion -Wformat=2)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  list(APPEND _warnings -Wuseless-cast -Wduplicated-cond -Wlogical-op)
endif()
if(GSTACK_WERROR)
  list(APPEND _warnings -Werror)
endif()
# C is only used for generated third-party code (asn1c); its warnings are not ours.
target_compile_options(gstack_options INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:${_warnings}>")

if(GSTACK_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(LANGUAGES C CXX)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # CMake 3.22 passes plain -flto, which links serially.
    set(CMAKE_C_COMPILE_OPTIONS_IPO -flto=4 -fno-fat-lto-objects)
    set(CMAKE_CXX_COMPILE_OPTIONS_IPO -flto=4 -fno-fat-lto-objects)
  endif()
endif()

if(GSTACK_ENABLE_CUDA STREQUAL "ON")
  # g++ is the host compiler that builds the rest of gStack; nvcc must not pick another one.
  set(CMAKE_CUDA_HOST_COMPILER ${CMAKE_CXX_COMPILER})
  set(CMAKE_CUDA_STANDARD 20)
  set(CMAKE_CUDA_STANDARD_REQUIRED ON)
  set(CMAKE_CUDA_EXTENSIONS OFF)
  set(CMAKE_CUDA_ARCHITECTURES 87)
  enable_language(CUDA)
  target_compile_options(gstack_options INTERFACE
    "$<$<COMPILE_LANGUAGE:CUDA>:SHELL:--Werror all-warnings>")
endif()
