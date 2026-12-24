# gstack_phy_api (api/): the L1-L2 interface, all that ran and gnb may see.
# gstack_phy: every other module, in one library. A module directory needs no CMakeLists.txt: its
# *.cpp files, kernels included, are found here. A module that needs a library (REQUIRES) or a
# target of its own (cuda/) brings one; a second gstack_add_module(gstack_phy) adds to this target.

# Module boundaries (phy.md 7). They hold for #include and are checked twice: here in a quick way
# when CMake configures, and by scripts/dev/check_arch.py, which reads these lists and also knows
# comments, macros and joined lines; keep one set() each. A module, the first directory below
# src/phy, may include
#   - everything of its own;
#   - what is below a path of its GSTACK_PHY_DEPS list, a directory or a single header;
#   - but nothing below a path of its GSTACK_PHY_HIDDEN list.
# A directory without a GSTACK_PHY_DEPS list is an error. Files in src/phy itself, which is
# l1_factory.cpp, may include everything.
set(GSTACK_PHY_DEPS_api "")
set(GSTACK_PHY_DEPS_common "")
set(GSTACK_PHY_DEPS_sequences common)
set(GSTACK_PHY_DEPS_crc common)
set(GSTACK_PHY_DEPS_modulation common)
set(GSTACK_PHY_DEPS_ofdm common)
set(GSTACK_PHY_DEPS_ldpc common crc)
set(GSTACK_PHY_DEPS_polar common crc)
set(GSTACK_PHY_DEPS_downlink api common sequences crc ldpc polar modulation)
set(GSTACK_PHY_DEPS_uplink api common sequences crc ldpc polar modulation ofdm)
set(GSTACK_PHY_DEPS_processor api common downlink uplink ofdm ldpc)
set(GSTACK_PHY_DEPS_cuda api common sequences crc ldpc/segmentation.h ldpc/rate_match.h
    ldpc/row_set.h ldpc/ul_plan.h ldpc/tables polar/tables)

# The decoder is used through decoder.h, not through a back end.
set(GSTACK_PHY_HIDDEN_uplink ldpc/cpu)

set(GSTACK_PHY_MODULES
    api common sequences crc modulation ofdm ldpc polar downlink uplink processor cuda)

function(_gstack_phy_covers out path)
  set(${out} FALSE PARENT_SCOPE)
  foreach(prefix IN LISTS ARGN)
    string(FIND "${path}/" "${prefix}/" at)
    if(at EQUAL 0)
      set(${out} TRUE PARENT_SCOPE)
      return()
    endif()
  endforeach()
endfunction()

# Runs when CMake configures; an #include added later is found by the next configure run.
function(_gstack_phy_check_includes)
  set(violations)
  file(GLOB_RECURSE files CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
       *.h *.cpp *.cu)
  foreach(file IN LISTS files)
    if(NOT file MATCHES "/")
      continue()  # l1_factory.cpp knows every back end
    endif()
    string(REGEX REPLACE "/.*" "" module ${file})
    if(NOT DEFINED GSTACK_PHY_DEPS_${module})
      list(APPEND violations "src/phy/${module}: not a module of phy.md 7")
      continue()
    endif()
    get_filename_component(dir ${CMAKE_CURRENT_SOURCE_DIR}/${file} DIRECTORY)
    file(READ ${file} text)
    # A single bracket, as in "// [0, n)", would join the elements of the list below.
    string(REGEX REPLACE "[][;]" " " text "\n${text}")
    string(REGEX MATCHALL "\n[ \t]*#[ \t]*include[ \t]*[\"<][^\">\n]*" lines "${text}")
    foreach(line IN LISTS lines)
      string(REGEX REPLACE "^[^\"<]*[\"<]" "" include "${line}")
      # As the compiler does: next to the file first, then below src/.
      get_filename_component(path "${include}" ABSOLUTE BASE_DIR ${dir})
      if(NOT EXISTS ${path})
        get_filename_component(path "${include}" ABSOLUTE BASE_DIR ${PROJECT_SOURCE_DIR}/src)
      endif()
      file(RELATIVE_PATH path ${CMAKE_CURRENT_SOURCE_DIR} ${path})
      if(path MATCHES "^\\.\\.")
        continue()  # other layers: scripts/dev/check_arch.py
      endif()
      _gstack_phy_covers(allowed ${path} ${module} ${GSTACK_PHY_DEPS_${module}})
      _gstack_phy_covers(hidden ${path} ${GSTACK_PHY_HIDDEN_${module}})
      if(hidden OR NOT allowed)
        list(APPEND violations "src/phy/${file}: must not include ${include}")
      endif()
    endforeach()
  endforeach()
  if(violations)
    list(REMOVE_DUPLICATES violations)
    list(JOIN violations "\n  " violations)
    message(FATAL_ERROR "Module boundaries of the PHY (phy.md 7):\n  ${violations}")
  endif()
endfunction()

_gstack_phy_check_includes()

_gstack_ensure_library(gstack_phy)
target_link_libraries(gstack_phy PUBLIC gstack_phy_api)

file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
foreach(module IN LISTS GSTACK_PHY_MODULES)
  _gstack_dir_enabled(${module} enabled)
  if(enabled AND NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${module}/CMakeLists.txt)
    file(GLOB_RECURSE found CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${module}/*.cpp)
    list(APPEND sources ${found})
  endif()
endforeach()
set(kernels ${sources})
list(FILTER kernels INCLUDE REGEX "${GSTACK_KERNEL_REGEX}")
list(FILTER sources EXCLUDE REGEX "${GSTACK_KERNEL_REGEX}")
target_sources(gstack_phy PRIVATE ${sources})
gstack_add_kernels(gstack_phy ${kernels})

gstack_add_subdirectories()
