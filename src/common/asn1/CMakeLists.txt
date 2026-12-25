# RRC and NGAP codecs (ran-protocols.md 8). The build downloads the ASN.1 compiler and the 3GPP
# modules, checks their digests and generates the C code into the build directory.
include(ExternalProject)

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
foreach(tool autoreconf make patch)
  find_program(GSTACK_ASN1_${tool} ${tool} REQUIRED)
endforeach()

set(GSTACK_ASN1_CACHE "${PROJECT_SOURCE_DIR}/build/cache/asn1" CACHE PATH
    "Verified downloads, shared by all build directories; offline builds need it filled")

set(fetch ${PROJECT_SOURCE_DIR}/scripts/fetch_asn1.py)
set(generate ${CMAKE_CURRENT_SOURCE_DIR}/generate.py)
set(changes ${CMAKE_CURRENT_SOURCE_DIR}/asn1c.patch)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${fetch} ${generate} ${changes})

# The pinned digests, the patch and the generator name the directories: a changed input changes
# every path, so no object that was built from the old headers survives.
file(STRINGS ${fetch} pins REGEX "\"[0-9a-f]+\"")
file(SHA256 ${changes} changes_hash)
file(SHA256 ${generate} generate_hash)
string(SHA256 tool_key "${pins}${changes_hash}")
string(SHA256 generated_key "${pins}${changes_hash}${generate_hash}")
string(SUBSTRING ${tool_key} 0 12 tool_key)
string(SUBSTRING ${generated_key} 0 12 generated_key)
set(tool_dir ${CMAKE_CURRENT_BINARY_DIR}/asn1c-${tool_key})
set(out_dir ${CMAKE_CURRENT_BINARY_DIR}/generated-${generated_key})

# asn1c runs on the build machine: with the compiler configure finds, never the cross compiler or
# the sanitizer flags of this build, nor what else configure and make take from the environment. The
# ceiling stops its version macro from describing the gStack repository.
set(tool_env ${CMAKE_COMMAND} -E env)
foreach(name CC CXX CFLAGS CPPFLAGS LDFLAGS LIBS CONFIG_SITE INSTALL DESTDIR MAKEFLAGS)
  list(APPEND tool_env --unset=${name})
endforeach()
list(APPEND tool_env GIT_CEILING_DIRECTORIES=${tool_dir})
set(asn1c ${tool_dir}/install/bin/asn1c)
ExternalProject_Add(gstack_asn1c
  PREFIX ${tool_dir}
  SOURCE_DIR ${tool_dir}/source
  BINARY_DIR ${tool_dir}/source
  INSTALL_DIR ${tool_dir}/install
  DOWNLOAD_COMMAND ${Python3_EXECUTABLE} -I ${fetch} asn1c
                   --cache ${GSTACK_ASN1_CACHE} --out <SOURCE_DIR>
  PATCH_COMMAND ${GSTACK_ASN1_patch} -p1 --fuzz=0 --forward --input=${changes}
  CONFIGURE_COMMAND ${tool_env} ${GSTACK_ASN1_autoreconf} -i <SOURCE_DIR>
            COMMAND ${tool_env} <SOURCE_DIR>/configure --prefix=<INSTALL_DIR> --disable-shared
  BUILD_COMMAND ${tool_env} ${GSTACK_ASN1_make} -j2
  INSTALL_COMMAND ${tool_env} ${GSTACK_ASN1_make} install
  BUILD_BYPRODUCTS ${asn1c}
  LOG_CONFIGURE ON
  LOG_BUILD ON
  LOG_INSTALL ON
  LOG_OUTPUT_ON_FAILURE ON)

foreach(module rrc ngap)
  add_custom_command(
    OUTPUT ${out_dir}/${module}.asn1
    COMMAND ${Python3_EXECUTABLE} -I ${fetch} ${module}
            --cache ${GSTACK_ASN1_CACHE} --out ${out_dir}/${module}.asn1
    COMMENT "Fetching the ${module} ASN.1 module"
    VERBATIM)
endforeach()

set(rrc_units 16)
set(ngap_units 8)
set(units)
foreach(module rrc ngap)
  math(EXPR last "${${module}_units} - 1")
  foreach(index RANGE ${last})
    if(index LESS 10)
      set(index 0${index})
    endif()
    list(APPEND units ${out_dir}/code/units/${module}_${index}.c)
  endforeach()
endforeach()
foreach(part base real uper aper)
  list(APPEND units ${out_dir}/code/units/runtime_${part}.c)
endforeach()

add_custom_command(
  OUTPUT ${units}
  COMMAND ${Python3_EXECUTABLE} -I ${generate} --asn1c ${asn1c}
          --rrc ${out_dir}/rrc.asn1 --ngap ${out_dir}/ngap.asn1 --out ${out_dir}/code
          --rrc-units ${rrc_units} --ngap-units ${ngap_units}
  DEPENDS gstack_asn1c ${asn1c} ${out_dir}/rrc.asn1 ${out_dir}/ngap.asn1
  COMMENT "Generating the RRC and NGAP codecs"
  VERBATIM)

add_library(gstack_asn1_generated STATIC ${units})
target_link_libraries(gstack_asn1_generated PRIVATE gstack_options)
target_include_directories(gstack_asn1_generated SYSTEM PUBLIC ${out_dir}/code/include)
# -w: warnings of generated code are not ours. The aliases are thousands of weak symbols that only
# older users of asn1c need. The path map keeps build paths out of constraint messages.
target_compile_options(gstack_asn1_generated PRIVATE
  -w -ffile-prefix-map=${out_dir}/code/include/=)
target_compile_definitions(gstack_asn1_generated PRIVATE
  ASN1C_NO_UNSUFFIXED_PDU_ALIAS ASN_CLEAR_FREED_MEMORY)

gstack_add_module(gstack_asn1 DEPS gstack_asn1_generated)
