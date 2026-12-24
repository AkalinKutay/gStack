# External libraries (platform.md 6.3), found once here so that every directory sees the same
# imported targets. Modules name them in REQUIRES:
#   Threads::Threads fmt::fmt yaml-cpp::yaml-cpp OpenSSL::Crypto SQLite::SQLite3 FFTW3f::fftw3f
#   SCTP::sctp UHD::uhd ZeroMQ::zmq
# Cross builds only have Threads, fmt and GTest; code that can do without a library tests
# if(TARGET ...).

# For libraries whose Ubuntu package has no CMake files.
function(_gstack_find_library target header library)
  find_path(${library}_INCLUDE_DIR ${header} REQUIRED)
  find_library(${library}_LIBRARY ${library} REQUIRED)
  mark_as_advanced(${library}_INCLUDE_DIR ${library}_LIBRARY)
  add_library(${target} UNKNOWN IMPORTED GLOBAL)
  set_target_properties(${target} PROPERTIES
    IMPORTED_LOCATION ${${library}_LIBRARY}
    INTERFACE_INCLUDE_DIRECTORIES ${${library}_INCLUDE_DIR})
endfunction()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

if(NOT CMAKE_CROSSCOMPILING)
  find_package(fmt REQUIRED)
  find_package(yaml-cpp REQUIRED)
  if(NOT TARGET yaml-cpp::yaml-cpp)  # the namespaced name came with 0.8
    add_library(yaml-cpp::yaml-cpp ALIAS yaml-cpp)
  endif()
  find_package(OpenSSL REQUIRED COMPONENTS Crypto)
  find_package(SQLite3 REQUIRED)
  find_package(FFTW3f REQUIRED)

  _gstack_find_library(SCTP::sctp netinet/sctp.h sctp)

  if(GSTACK_ENABLE_UHD)
    find_package(UHD 4.11 REQUIRED CONFIG)
  endif()
  if(GSTACK_ENABLE_ZMQ)
    _gstack_find_library(ZeroMQ::zmq zmq.h zmq)
  endif()
elseif(GSTACK_ENABLE_UHD OR GSTACK_ENABLE_ZMQ)
  message(FATAL_ERROR "cross builds need GSTACK_ENABLE_UHD=OFF and GSTACK_ENABLE_ZMQ=OFF")
else()
  # GSTACK_LOG needs fmt. Its headers are complete without the library and the same for every
  # architecture. The link keeps the other headers of the host out of the include path.
  find_path(GSTACK_FMT_HOST_DIR fmt/format.h PATHS /usr/include REQUIRED
            NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
  mark_as_advanced(GSTACK_FMT_HOST_DIR)
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/host_include)
  file(CREATE_LINK ${GSTACK_FMT_HOST_DIR}/fmt ${CMAKE_BINARY_DIR}/host_include/fmt SYMBOLIC)
  add_library(fmt::fmt INTERFACE IMPORTED GLOBAL)
  set_target_properties(fmt::fmt PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES ${CMAKE_BINARY_DIR}/host_include
    INTERFACE_COMPILE_DEFINITIONS FMT_HEADER_ONLY)
endif()

if(GSTACK_BUILD_TESTS)
  if(NOT CMAKE_CROSSCOMPILING)
    find_package(GTest REQUIRED)
    find_package(benchmark REQUIRED)
  else()
    # No arm64 package on the host; libgtest-dev installs the sources (orin-nx.md 7.2).
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    add_subdirectory(/usr/src/googletest ${CMAKE_BINARY_DIR}/googletest EXCLUDE_FROM_ALL)
    if(NOT TARGET GTest::gtest_main)
      add_library(GTest::gtest ALIAS gtest)
      add_library(GTest::gtest_main ALIAS gtest_main)
    endif()
  endif()
endif()
