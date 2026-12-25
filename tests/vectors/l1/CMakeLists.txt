# The stored vectors against a fresh run of their generator, file by file: together they take
# minutes. As in tests/reference, the model runs on the host only.
if(NOT CMAKE_CROSSCOMPILING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  foreach(file IN ITEMS downlink uplink ldpc)
    add_test(NAME reference_l1_${file}_vectors
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/generate.py --check ${file}.vec)
    set_tests_properties(reference_l1_${file}_vectors PROPERTIES LABELS unit TIMEOUT 900)
  endforeach()
endif()
