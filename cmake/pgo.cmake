# Profile-guided optimization (platform.md 6.2). Training load: gstack-sim, 40 MHz full load.
set(GSTACK_PGO "OFF" CACHE STRING "OFF, generate or use")
set_property(CACHE GSTACK_PGO PROPERTY STRINGS OFF generate use)
set(GSTACK_PGO_DIR "${PROJECT_SOURCE_DIR}/build/pgo" CACHE PATH "Profile data directory")

# The profile is found from another build directory only if object paths are stored relative to it.
if(GSTACK_PGO STREQUAL "generate")
  set(_pgo -fprofile-generate=${GSTACK_PGO_DIR} -fprofile-update=atomic
           -fprofile-prefix-path=${CMAKE_BINARY_DIR})
elseif(GSTACK_PGO STREQUAL "use")
  set(_pgo -fprofile-use=${GSTACK_PGO_DIR} -fprofile-prefix-path=${CMAKE_BINARY_DIR}
           -Wno-missing-profile)
elseif(GSTACK_PGO STREQUAL "OFF")
  set(_pgo)
else()
  message(FATAL_ERROR "GSTACK_PGO must be OFF, generate or use, got '${GSTACK_PGO}'")
endif()

if(_pgo)
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    message(FATAL_ERROR "GSTACK_PGO needs g++")
  endif()
  target_compile_options(gstack_options INTERFACE ${_pgo})
  target_link_options(gstack_options INTERFACE ${_pgo})
endif()
