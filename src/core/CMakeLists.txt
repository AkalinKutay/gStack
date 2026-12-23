# Core network. Every module is a target of its own, gstack_core_<module> or
# gstack_core_<module>_<part>, added by the CMakeLists.txt in or below src/core/<module>/.
# gstack_core_api is types.h and the api.h headers.
#
# Module boundaries (core-network.md 8.2). The lists hold for the link, checked here, and for
# #include, checked by scripts/dev/check_arch.py, which reads them; keep one set() each. A module
# may include
#   - core/types.h and everything of its own;
#   - core/<module>/api.h of the modules in its two lists;
#   - every header of nas, which has no api.h, if nas is in GSTACK_CORE_DEPS;
#   - from its own api.h only core/types.h and other api.h files.
# app may include everything.
set(GSTACK_CORE_DEPS_nas "")
set(GSTACK_CORE_DEPS_security "")
set(GSTACK_CORE_DEPS_pcf "")
set(GSTACK_CORE_DEPS_upf "")
set(GSTACK_CORE_DEPS_udm security)
set(GSTACK_CORE_DEPS_ausf udm security)
set(GSTACK_CORE_DEPS_dia pcf udm)
set(GSTACK_CORE_DEPS_smf udm pcf upf nas)
set(GSTACK_CORE_DEPS_amf ausf smf udm nas security)
set(GSTACK_CORE_DEPS_app nas security pcf upf udm ausf dia smf amf)

# Calls against that direction (AmfN1N2, ImsDeregistration, ImsStateSink): api.h only, no link.
set(GSTACK_CORE_CALLBACKS_smf amf dia)
set(GSTACK_CORE_CALLBACKS_amf dia)
set(GSTACK_CORE_CALLBACKS_pcf dia)
set(GSTACK_CORE_CALLBACKS_udm dia)

function(_gstack_core_report message)
  set_property(GLOBAL APPEND PROPERTY GSTACK_CORE_VIOLATIONS "${message}")
endfunction()

# First directory below src/core; empty for files in src/core itself and outside of it.
function(_gstack_core_module path out)
  file(RELATIVE_PATH path ${CMAKE_CURRENT_SOURCE_DIR} ${path})
  set(${out} "" PARENT_SCOPE)
  if(NOT path MATCHES "^\\.\\." AND path MATCHES "^([^/]+)/")
    set(${out} ${CMAKE_MATCH_1} PARENT_SCOPE)
  endif()
endfunction()

function(_gstack_core_check_links dir)
  _gstack_core_module(${dir}/CMakeLists.txt from)
  get_property(targets DIRECTORY ${dir} PROPERTY BUILDSYSTEM_TARGETS)
  if(from STREQUAL "")
    set(targets)
  elseif(NOT DEFINED GSTACK_CORE_DEPS_${from})
    _gstack_core_report("src/core/${from}: not a module of core-network.md 8.1")
  endif()
  foreach(target IN LISTS targets)
    get_target_property(type ${target} TYPE)
    set(links)
    if(NOT type STREQUAL "INTERFACE_LIBRARY")
      get_target_property(links ${target} LINK_LIBRARIES)
    endif()
    get_target_property(interface ${target} INTERFACE_LINK_LIBRARIES)
    list(APPEND links ${interface})
    list(REMOVE_DUPLICATES links)
    foreach(link IN LISTS links)
      string(REGEX REPLACE "\\$<LINK_ONLY:|>" "" link "${link}")
      set(to "")
      if(TARGET "${link}")
        get_target_property(imported ${link} IMPORTED)
        if(NOT imported)
          get_target_property(source_dir ${link} SOURCE_DIR)
          _gstack_core_module(${source_dir}/CMakeLists.txt to)
        endif()
      elseif(link MATCHES "^gstack_core_([a-z]+)(_|$)")
        set(to ${CMAKE_MATCH_1})  # not configured (GSTACK_ONLY)
      endif()
      if(NOT to STREQUAL "" AND NOT to STREQUAL from AND NOT to IN_LIST GSTACK_CORE_DEPS_${from})
        _gstack_core_report("${target} (src/core/${from}) must not link ${link}")
      endif()
    endforeach()
  endforeach()
  get_property(subdirs DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
  foreach(subdir IN LISTS subdirs)
    _gstack_core_check_links(${subdir})
  endforeach()
endfunction()

# types.h needs the key types; GSTACK_ONLY may have left them out.
if(NOT TARGET gstack_crypto)
  add_subdirectory(${PROJECT_SOURCE_DIR}/src/common/crypto ${CMAKE_BINARY_DIR}/src/common/crypto)
endif()

add_library(gstack_core_api INTERFACE)
target_link_libraries(gstack_core_api INTERFACE gstack_common gstack_crypto)

gstack_add_subdirectories()

_gstack_core_check_links(${CMAKE_CURRENT_SOURCE_DIR})
get_property(violations GLOBAL PROPERTY GSTACK_CORE_VIOLATIONS)
if(violations)
  list(JOIN violations "\n  " violations)
  message(FATAL_ERROR "Module boundaries of the core (core-network.md 8.2):\n  ${violations}")
endif()
