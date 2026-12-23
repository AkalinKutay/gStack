# Module helpers. A module directory needs one CMakeLists.txt:
#
#   gstack_add_module(<target> [DEPS <target>...] [REQUIRES <imported target>...])
#   gstack_add_kernels(<target> <kernel files>...)      # only if it has kernels
#
# gstack_add_module collects every *.cpp below the directory, except kernels, subdirectories with
# their own CMakeLists.txt and x86_64/ or aarch64/ directories of the other architecture. Several
# directories may add to one target: buffer/, exec/, log/ ... all use gstack_common.
#   DEPS      gStack targets, linked PUBLIC.
#   REQUIRES  external libraries, linked PUBLIC. Cross builds have no external libraries: there the
#             directory is skipped if one is missing.

# A directory that is half written (a listed file is missing, a source does not compile) stops the
# build of everybody, on purpose: skipping it would hide tests. While somebody else works on it,
# configure only what is needed:
#
#   cmake --preset dev "-DGSTACK_ONLY=common/log;common/buffer"      # -DGSTACK_ONLY= for all again
#
# Each entry is a path below src/ and tests/ alike: common/log selects src/common/log and
# tests/common/log with everything below them, "core" the whole core network. common/arch and
# common/simd are always built. Name the modules the selected ones link or call too; a missing one
# shows up as an unknown target or an undefined reference.

include(layers)

set(GSTACK_ONLY "" CACHE STRING
    "Configure only these paths below src/ and tests/, e.g. 'common/buffer;common/log'")

# Creates a static library without sources of its own; modules add to it.
function(_gstack_ensure_library target)
  if(TARGET ${target})
    return()
  endif()
  set(anchor ${CMAKE_BINARY_DIR}/gstack_anchor.cpp)
  if(NOT EXISTS ${anchor})
    file(WRITE ${anchor} "// Keeps static libraries without sources valid.\n")
  endif()
  add_library(${target} STATIC ${anchor})
  target_link_libraries(${target} PUBLIC gstack_options)
endfunction()

# Adds the topmost directories below the current one that have a CMakeLists.txt.
function(gstack_add_subdirectories)
  file(GLOB_RECURSE lists CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
       ${CMAKE_CURRENT_SOURCE_DIR}/*/CMakeLists.txt)
  set(dirs)
  foreach(list IN LISTS lists)
    get_filename_component(dir ${list} DIRECTORY)
    if(NOT dir STREQUAL "")
      list(APPEND dirs ${dir})
    endif()
  endforeach()
  list(SORT dirs)
  foreach(dir IN LISTS dirs)
    set(parent ${dir})
    set(nested FALSE)
    while(parent MATCHES "/")
      get_filename_component(parent ${parent} DIRECTORY)
      if(parent IN_LIST dirs)
        set(nested TRUE)
      endif()
    endwhile()
    if(NOT nested)
      _gstack_dir_enabled(${dir} enabled)
      if(enabled)
        add_subdirectory(${dir})
      endif()
    endif()
  endforeach()
endfunction()

# GSTACK_ONLY matches a directory, its parents and its children; arch and simd always build.
function(_gstack_dir_enabled dir out)
  set(${out} TRUE PARENT_SCOPE)
  if(NOT GSTACK_ONLY)
    return()
  endif()
  file(RELATIVE_PATH path ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/${dir})
  string(REGEX REPLACE "^(src|tests)/" "" path ${path})
  foreach(only IN LISTS GSTACK_ONLY ITEMS common/arch common/simd)
    string(FIND "${path}/" "${only}/" below)
    string(FIND "${only}/" "${path}/" above)
    if(below EQUAL 0 OR above EQUAL 0)
      return()
    endif()
  endforeach()
  set(${out} FALSE PARENT_SCOPE)
endfunction()

# Sets <out> to FALSE if an external library is missing in a cross build; native builds fail.
function(_gstack_requires what out)
  set(${out} TRUE PARENT_SCOPE)
  foreach(lib IN LISTS ARGN)
    if(NOT TARGET ${lib})
      if(NOT CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "${what} requires ${lib}; see cmake/dependencies.cmake")
      endif()
      message(STATUS "${what}: skipped, no ${lib} for ${GSTACK_ARCH}")
      set(${out} FALSE PARENT_SCOPE)
      return()
    endif()
  endforeach()
endfunction()

function(gstack_add_module target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "DEPS;REQUIRES")
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR
      "gstack_add_module(${target}): unknown arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  _gstack_ensure_library(${target})

  file(RELATIVE_PATH dir ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
  _gstack_requires(${dir} available ${arg_REQUIRES})
  if(NOT available)
    return()
  endif()
  target_link_libraries(${target} PUBLIC ${arg_DEPS} ${arg_REQUIRES})

  file(GLOB_RECURSE sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
  file(GLOB_RECURSE nested CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
       ${CMAKE_CURRENT_SOURCE_DIR}/*/CMakeLists.txt)
  foreach(list IN LISTS nested)
    get_filename_component(sub ${list} DIRECTORY)
    if(NOT sub STREQUAL "")
      list(FILTER sources EXCLUDE REGEX "^${CMAKE_CURRENT_SOURCE_DIR}/${sub}/")
    endif()
  endforeach()
  foreach(arch x86_64 aarch64)
    if(NOT arch STREQUAL GSTACK_ARCH)
      list(FILTER sources EXCLUDE REGEX "^${CMAKE_CURRENT_SOURCE_DIR}/(.*/)?${arch}/")
    endif()
  endforeach()

  set(kernels ${sources})
  list(FILTER kernels INCLUDE REGEX "${GSTACK_KERNEL_REGEX}")
  list(FILTER sources EXCLUDE REGEX "${GSTACK_KERNEL_REGEX}")
  set_property(GLOBAL APPEND PROPERTY GSTACK_FOUND_KERNELS ${kernels})
  target_sources(${target} PRIVATE ${sources})
endfunction()
