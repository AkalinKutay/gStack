# gstack_add_kernels(<target> <file>...)
# Kernel files are named <kernel>_<suffix>.cpp. "scalar" is always built; a suffix of the target
# architecture is built with its flags and defines GSTACK_HAVE_<SUFFIX>=1 on the target; a suffix of
# the other architecture is skipped; any other suffix is a configuration error (platform.md 6.1).
# If this build lacks the test, benchmark or fuzz target, its kernels are skipped as well.

set(GSTACK_ARCH_SUFFIXES ${GSTACK_ARCH_SUFFIXES_${GSTACK_ARCH}})
set(GSTACK_KERNEL_SUFFIXES scalar ${GSTACK_ARCH_SUFFIXES_x86_64} ${GSTACK_ARCH_SUFFIXES_aarch64})
list(JOIN GSTACK_KERNEL_SUFFIXES "|" _suffixes)
set(GSTACK_KERNEL_REGEX "_(${_suffixes})\\.cpp$")

function(gstack_add_kernels target)
  get_property(absent GLOBAL PROPERTY GSTACK_ABSENT_TARGETS)
  foreach(file IN LISTS ARGN)
    get_filename_component(path ${file} ABSOLUTE)
    if(NOT path MATCHES "${GSTACK_KERNEL_REGEX}")
      message(FATAL_ERROR
        "gstack_add_kernels: ${file}: suffix is not one of: ${GSTACK_KERNEL_SUFFIXES}")
    endif()
    set(suffix ${CMAKE_MATCH_1})
    if(NOT EXISTS ${path})
      message(FATAL_ERROR "gstack_add_kernels: ${path} does not exist")
    endif()
    set_property(GLOBAL APPEND PROPERTY GSTACK_LISTED_KERNELS ${path})
    if(target IN_LIST absent)
      continue()
    endif()
    if(suffix STREQUAL "scalar")
      set(flags)
    elseif(suffix IN_LIST GSTACK_ARCH_SUFFIXES)
      set(flags ${GSTACK_SUFFIX_FLAGS_${suffix}})
      string(TOUPPER ${suffix} upper)
      target_compile_definitions(${target} PRIVATE GSTACK_HAVE_${upper}=1)
    else()
      continue()
    endif()
    target_sources(${target} PRIVATE ${path})
    # The target may live in another directory; source properties are directory-scoped.
    set_property(SOURCE ${path} TARGET_DIRECTORY ${target}
                 APPEND PROPERTY COMPILE_OPTIONS -ffp-contract=fast ${flags})
  endforeach()
endfunction()

# A kernel file nobody lists would silently leave its table on the scalar path; in a test directory
# its tests would silently not run.
function(gstack_check_kernels)
  get_property(listed GLOBAL PROPERTY GSTACK_LISTED_KERNELS)
  foreach(kind KERNELS TEST_KERNELS)
    get_property(found GLOBAL PROPERTY GSTACK_FOUND_${kind})
    if(found AND listed)
      list(REMOVE_ITEM found ${listed})
    endif()
    list(REMOVE_DUPLICATES found)
    set(level WARNING)
    if(kind STREQUAL "TEST_KERNELS")
      set(level FATAL_ERROR)
    endif()
    foreach(file IN LISTS found)
      message(${level} "${file} is not built: list it in gstack_add_kernels()")
    endforeach()
  endforeach()
endfunction()
